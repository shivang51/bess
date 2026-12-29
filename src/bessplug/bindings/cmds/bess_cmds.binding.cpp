#include "../safe_py_callable.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/layout_ops.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "common/types.h"
#include "component_catalog.h"
#include "dig_sim_driver.h"
#include "plugin_manager.h"
#include "simulation_engine.h"
#include <atomic>
#include <exception>
#include <format>
#include <mutex>
#include <pybind11/eval.h>
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <thread>
#include <type_traits>
#include <utility>

namespace py = pybind11;

struct CmdResult {
    py::object result = py::none();
    std::string error;
};

struct AsyncScriptStatus {
    std::atomic<bool> isRunning{false};

    void reset() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_error.clear();
        m_log.clear();
    }

    void setOutput(std::string err, std::string logOut) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_error = std::move(err);
        m_log = std::move(logOut);
    }

    std::string getError() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_error;
    }

    std::string getLog() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_log;
    }

  private:
    mutable std::mutex m_mutex;
    std::string m_error;
    std::string m_log;
};

class ScriptLogger {
  public:
    void write(const std::string &text) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_output += text;
    }

    void flush() {
    }

    std::string popLogs() {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string out = std::move(m_output);
        m_output.clear();
        return out;
    }

    std::string getLogs() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_output;
    }

  private:
    std::string m_output;
    mutable std::mutex m_mutex;
};

namespace {
    std::mutex g_asyncScriptThreadMutex;
    std::thread g_asyncScriptThread;

    void joinAsyncScriptThread() {
        std::thread threadToJoin;
        {
            std::lock_guard<std::mutex> lock(g_asyncScriptThreadMutex);
            threadToJoin = std::move(g_asyncScriptThread);
        }
        if (!threadToJoin.joinable()) {
            return;
        }
        if (Bess::PyBindings::isPythonRuntimeAlive() && PyGILState_Check()) {
            py::gil_scoped_release release;
            threadToJoin.join();
        } else {
            threadToJoin.join();
        }
    }

    Bess::SimEngine::SimulationEngine *resolveSimEngine() {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::ProjectSession>()) {
            return nullptr;
        }
        auto session = appCtx.getSubSystem<Bess::ProjectSession>();
        return session ? &session->sim() : nullptr;
    }
} // namespace

const auto scriptLogger = std::make_shared<ScriptLogger>();
const auto status = std::make_shared<AsyncScriptStatus>();

std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigSimComp>
findUniqueDigCompByName(const std::string &compName);
std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigSimComp>
findDigCompBySceneId(uint64_t compId);
bool extractCompId(const py::object &idObj, uint64_t &outId);
Bess::UUID findSceneEntityIdBySimId(const Bess::UUID &simId);
bool tryDispatchSetInputState(const Bess::UUID &entityId,
                                int slotIdx,
                                const Bess::SimEngine::LogicState &state,
                                CmdResult &outResult);
void bind_cmd_results(py::module &m);
void bind_async_script_status(py::module &m);
void bind_script_logger(py::module &m);

template <typename... Args> auto collectArgs(Args... args) {
    return std::vector<std::common_type_t<Args...>>{args...};
}

void bind_cmds(py::module &m) {
    if (Bess::Plugins::PluginManager::isInitialized) {
        Bess::Plugins::PluginManager::getInstance().addUnloadHook(
            "bess_cmds_async_script", [](const std::string &pluginName) {
                if (pluginName.empty()) {
                    joinAsyncScriptThread();
                }
            });
    }

    bind_cmd_results(m);
    bind_async_script_status(m);
    bind_script_logger(m);

    struct CmdDefs {
        std::string name;
        std::string desc;
        std::vector<py::arg> args;
        std::string _argsCache;
    };

    static std::vector<CmdDefs> cmdDefs;

    const auto addCmd = [&m](const std::string &name,
                             const auto &function,
                             const std::string &desc,
                             const auto &...args) {
        m.def(name.c_str(), function, desc.c_str(), args...);

        std::vector<py::arg> vec{args...};
        cmdDefs.push_back({name, desc, std::move(vec)});
    };

    auto addCompFn = [](const std::string &name) -> CmdResult {
        const auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
        const auto &def = catalog.findDefByName(name);

        if (!def) {
            return {py::none(), "Component definition not found"};
        }

        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::ProjectSession>() ||
            !appCtx.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
            return {py::none(), "Project session or action system unavailable"};
        }

        auto session = appCtx.getSubSystem<Bess::ProjectSession>();
        auto actionSys =
            appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
        const auto activeScene = session->scenes().getActiveScene();
        if (!activeScene || !activeScene->getSceneState()) {
            return {py::none(), "No active scene"};
        }

        const auto res = actionSys->executeAction(
            Bess::Core::ActionSystem::Actions::AddCompAction::Name,
            Bess::Core::ActionSystem::ActionExecCtx::forScene(
                session,
                activeScene->getSceneState().get(),
                activeScene->getSceneId()),
            Bess::Core::ActionSystem::Actions::AddCompAction::UserData{
                .pos = glm::vec3(0.f, 0.f, 0.f),
                .compDef = def,
            });
        const auto compId = res.valueOr(Bess::UUID::null);
        if (!res.ok || compId == Bess::UUID::null) {
            return {py::none(),
                    res.message.empty() ? "Failed to add component"
                                        : res.message};
        }

        return {py::cast(compId), ""};
    };

    addCmd("add",
           addCompFn,
           "Adds a component to the current circuit by definition name.",
           py::arg("comp_name"));

    // N stands for by name
    auto getInpStatesN = [](const std::string &compName) -> CmdResult {
        const auto &comp = findUniqueDigCompByName(compName);
        if (!comp) {
            return {py::none(), "Component not found"};
        }

        std::vector<Bess::SimEngine::LogicState> states;
        states.reserve(comp->getInputStates().size());
        for (const auto &state : comp->getInputStates()) {
            states.push_back(state.getLogicState());
        }
        return {py::cast(states), ""};
    };

    addCmd("get_inp_states_n",
           getInpStatesN,
           "Gets the states of any components input slots. "
           "For it work make sure component name is unique in your circuit",
           py::arg("comp_name"));

    auto getInpStates = [](const py::object &compIdObj) -> CmdResult {
        uint64_t compId = 0;
        if (!extractCompId(compIdObj, compId)) {
            return {py::none(), "Invalid component id"};
        }
        const auto &comp = findDigCompBySceneId(compId);
        if (!comp) {
            return {py::none(), "Component not found"};
        }

        std::vector<Bess::SimEngine::LogicState> states;
        states.reserve(comp->getInputStates().size());
        for (const auto &state : comp->getInputStates()) {
            states.push_back(state.getLogicState());
        }
        return {py::cast(states), ""};
    };

    addCmd("get_inp_states",
           getInpStates,
           "Gets the states of any components input slots.",
           py::arg("comp_id"));

    auto getOutStatesN = [](const std::string &compName) -> CmdResult {
        const auto &comp = findUniqueDigCompByName(compName);
        if (!comp) {
            return {py::none(), "Component not found"};
        }

        std::vector<Bess::SimEngine::LogicState> states;
        states.reserve(comp->getOutputStates().size());
        for (const auto &state : comp->getOutputStates()) {
            states.push_back(state.getLogicState());
        }
        return {py::cast(states), ""};
    };

    addCmd("get_out_states_n",
           getOutStatesN,
           "Gets the states of any components output slots. "
           "For it work make sure component name is unique in your circuit",
           py::arg("comp_name"));

    auto getOutStates = [](const py::object &compIdObj) -> CmdResult {
        uint64_t compId = 0;
        if (!extractCompId(compIdObj, compId)) {
            return {py::none(), "Invalid component id"};
        }
        const auto &comp = findDigCompBySceneId(compId);

        if (!comp) {
            return {py::none(), "Component not found"};
        }

        std::vector<Bess::SimEngine::LogicState> states;
        states.reserve(comp->getOutputStates().size());
        for (const auto &state : comp->getOutputStates()) {
            states.push_back(state.getLogicState());
        }
        return {py::cast(states), ""};
    };

    addCmd("get_out_states",
           getOutStates,
           "Gets the states of any components output slots.",
           py::arg("comp_id"));

    auto setInpStateNFn =
        [](const std::string &compName,
           int slotIdx,
           const Bess::SimEngine::LogicState &state) -> CmdResult {
        const auto &comp = findUniqueDigCompByName(compName);

        if (!comp) {
            return {py::none(), "Component not found"};
        }

        if (comp->getDefinition<Bess::SimEngine::Drivers::Digital::DigCompDef>()
                ->getBehaviorType() !=
            Bess::SimEngine::ComponentBehaviorType::input) {

            BESS_ERROR("Component '{}' is not an input component. "
                       "Only input components can have their input state set.",
                       compName);
            return {py::none(), "Component is not an input component"};
        }

        if (const Bess::UUID entityId =
                findSceneEntityIdBySimId(comp->getUuid());
            entityId != Bess::UUID::null) {
            CmdResult actionRes;
            if (tryDispatchSetInputState(entityId, slotIdx, state, actionRes)) {
                return actionRes;
            }
        }

        auto *simEngine = resolveSimEngine();
        if (!simEngine) {
            return {py::none(), "Project session unavailable"};
        }
        simEngine->setOutputPortState(comp->getUuid(), slotIdx, state);
        return {py::cast(true), ""};
    };

    // id is of scene component
    addCmd("set_inp_comp_state_n",
           setInpStateNFn,
           "Sets the state of input coponent slot. "
           "For it work make sure input names are unique in your circuit",
           py::arg("comp_name"),
           py::arg("slot_idx"),
           py::arg("state"));

    auto setInpStateFn =
        [](const py::object &compIdObj,
           int slotIdx,
           const Bess::SimEngine::LogicState &state) -> CmdResult {
        uint64_t compId = 0;
        if (!extractCompId(compIdObj, compId)) {
            return {py::none(), "Invalid component id"};
        }
        const auto &comp = findDigCompBySceneId(compId);
        if (!comp) {
            return {py::none(), "Component not found"};
        }

        if (comp->getDefinition<Bess::SimEngine::Drivers::Digital::DigCompDef>()
                ->getBehaviorType() !=
            Bess::SimEngine::ComponentBehaviorType::input) {

            BESS_ERROR("Component with id {} is not an input component. "
                       "Only input components can have their input state set.",
                       compId);
            return {py::none(), "Component is not an input component"};
        }

        CmdResult actionRes;
        if (tryDispatchSetInputState(
                Bess::UUID(compId), slotIdx, state, actionRes)) {
            return actionRes;
        }

        auto *simEngine = resolveSimEngine();
        if (!simEngine) {
            return {py::none(), "Project session unavailable"};
        }
        simEngine->setOutputPortState(comp->getUuid(), slotIdx, state);
        return {py::cast(true), ""};
    };

    auto connectWithDirs = [](const Bess::UUID &fromCompId,
                              Bess::SimEngine::PortDirection fromDirection,
                              int fromPortIdx,
                              const Bess::UUID &toCompId,
                              Bess::SimEngine::PortDirection toDirection,
                              int toPortIdx) -> CmdResult {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::ProjectSession>() ||
            !appCtx.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
            return {py::none(), "Project session or action system unavailable"};
        }

        auto session = appCtx.getSubSystem<Bess::ProjectSession>();
        auto actionSys =
            appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
        const auto activeScene = session->scenes().getActiveScene();
        if (!activeScene || !activeScene->getSceneState()) {
            return {py::none(), "No active scene"};
        }

        auto &sceneState = *activeScene->getSceneState();
        const auto &reg = sceneState.getRegistry();
        const entt::entity fromEnt = sceneState.findEntity(fromCompId);
        const entt::entity toEnt = sceneState.findEntity(toCompId);
        if (fromEnt == entt::null || toEnt == entt::null || fromPortIdx < 0 ||
            toPortIdx < 0) {
            return {py::none(), "Component or port index is invalid"};
        }

        const auto validDir = [](Bess::SimEngine::PortDirection direction) {
            return direction == Bess::SimEngine::PortDirection::input ||
                   direction == Bess::SimEngine::PortDirection::output;
        };
        if (!validDir(fromDirection) || !validDir(toDirection)) {
            return {py::none(), "Port direction is invalid"};
        }

        const auto portIdAt = [&](entt::entity owner,
                                  Bess::SimEngine::PortDirection dir,
                                  int idx) -> Bess::UUID {
            const auto ports = Bess::Core::Canvas::Slots::collectOrderedPorts(
                sceneState, reg, owner, dir);
            if (static_cast<size_t>(idx) >= ports.size()) {
                return Bess::UUID::null;
            }
            const auto *idComp =
                reg.try_get<Bess::Core::Canvas::ECS::Comps::Id>(
                    ports[static_cast<size_t>(idx)]);
            return idComp ? idComp->id : Bess::UUID::null;
        };

        const Bess::UUID fromPortId =
            portIdAt(fromEnt, fromDirection, fromPortIdx);
        const Bess::UUID toPortId = portIdAt(toEnt, toDirection, toPortIdx);
        if (fromPortId == Bess::UUID::null || toPortId == Bess::UUID::null) {
            return {py::none(), "Port index is out of range"};
        }

        const auto res = actionSys->executeAction(
            "scene.connect_ports",
            Bess::Core::ActionSystem::ActionExecCtx::forScene(
                session, &sceneState, activeScene->getSceneId()),
            Bess::Core::Canvas::Connections::ConnectPortsUserData{
                .portAId = fromPortId,
                .portBId = toPortId,
            });
        if (!res.ok) {
            return {py::none(), res.message};
        }
        return {py::cast(res.valueOr(Bess::UUID::null)), ""};
    };

    auto connectSlotsFn = [connectWithDirs](const Bess::UUID &fromCompId,
                                            const std::string &fromDir,
                                            int fromPortIdx,
                                            const Bess::UUID &toCompId,
                                            const std::string &toDir,
                                            int toPortIdx) -> CmdResult {
        if (fromDir != "inp" && fromDir != "out") {
            return {py::none(),
                    "Invalid slot direction. It should be either 'inp' or "
                    "'out'"};
        }
        if (toDir != "inp" && toDir != "out") {
            return {py::none(),
                    "Invalid slot direction. It should be either 'inp' or "
                    "'out'"};
        }
        const auto parseDir = [](const std::string &dir) {
            return dir == "inp" ? Bess::SimEngine::PortDirection::input
                                : Bess::SimEngine::PortDirection::output;
        };
        return connectWithDirs(fromCompId,
                               parseDir(fromDir),
                               fromPortIdx,
                               toCompId,
                               parseDir(toDir),
                               toPortIdx);
    };

    addCmd("connect",
           connectSlotsFn,
           "Connects two slots together. "
           "Use port directions and indices to specify the ports to connect.",
           py::arg("from_comp_id"),
           py::arg("from_direction"),
           py::arg("from_port_idx"),
           py::arg("to_comp_id"),
           py::arg("to_direction"),
           py::arg("to_port_idx"));

    m.def("connect",
          connectWithDirs,
          "Connects two slots together using PortDirection enums.",
          py::arg("from_comp_id"),
          py::arg("from_direction"),
          py::arg("from_port_idx"),
          py::arg("to_comp_id"),
          py::arg("to_direction"),
          py::arg("to_port_idx"));

    // organize components
    auto orgCompsFn = []() -> CmdResult {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::ProjectSession>() ||
            !appCtx.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
            return {py::none(), "Project session or action system unavailable"};
        }
        auto session = appCtx.getSubSystem<Bess::ProjectSession>();
        auto actionSys =
            appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
        const auto activeScene = session->scenes().getActiveScene();
        if (!activeScene || !activeScene->getSceneState()) {
            return {py::cast("Hierarchical layout skipped: no active scene"),
                    ""};
        }

        const auto actionRes = actionSys->executeAction(
            "scene.auto_layout",
            Bess::Core::ActionSystem::ActionExecCtx::forScene(
                session,
                activeScene->getSceneState().get(),
                activeScene->getSceneId()));
        if (!actionRes.ok) {
            return {py::cast("Hierarchical layout skipped"), ""};
        }
        const auto result = actionRes.valueOr(
            Bess::Core::Canvas::Layout::HierarchicalLayoutResult{});
        if (!result.applied) {
            if (result.laidOutNodes == 0) {
                return {py::cast(
                            "Hierarchical layout skipped: no scene components"),
                        ""};
            }
            return {py::cast("Hierarchical layout skipped"), ""};
        }
        return {
            py::cast(std::format("Applied hierarchical layout to {} components",
                                 result.laidOutNodes)),
            ""};
    };

    addCmd("org_comps",
           orgCompsFn,
           "Organizes components in the scene using a specified method."
           "Currently only 'hierarchical' method is supported.");

    addCmd("set_inp_comp_state",
           setInpStateFn,
           "Sets the state of input component slot.",
           py::arg("comp_id"),
           py::arg("slot_idx"),
           py::arg("state"));

    auto execCmdFn = [](const std::string &cmd) -> CmdResult {
        if (!cmd.starts_with("bessplug.cmds")) {
            BESS_ERROR("Invalid command '{}'", cmd);
            return {py::none(), "Invalid Command"};
        }

        py::gil_scoped_acquire lock{};

        try {
            py::exec("from bessplug.api.sim_engine import *");
            CmdResult result = py::eval(cmd).cast<CmdResult>();
            return {result.result, result.error};
        } catch (py::error_already_set &e) {
            BESS_ERROR(
                "Error executing Python command '{}': {}", cmd, e.what());
            return {py::none(), e.what()};
        }
    };

    addCmd(
        "clear",
        []() -> CmdResult {
            auto &appCtx = Bess::GAppContext::getInstance();
            if (!appCtx.hasSubSystem<Bess::ProjectSession>()) {
                return {py::none(), "Project session unavailable"};
            }
            auto session = appCtx.getSubSystem<Bess::ProjectSession>();
            const auto st = session->newProj();
            if (!st) {
                return {py::none(), st.msg()};
            }
            return CmdResult{py::cast(true), ""};
        },
        "Clears the current circuit, removing all components and connections.");

    addCmd("exec",
           execCmdFn,
           "Executes a single bessplug command.",
           py::arg("cmd"));

    auto execScriptFn = [](const std::string &script) -> CmdResult {
        py::gil_scoped_acquire lock{};

        auto sys = py::module_::import("sys");
        struct StdStreamRestoreGuard {
            py::module_ &sysMod;
            py::object oldStdout;
            py::object oldStderr;
            ~StdStreamRestoreGuard() {
                if (!Bess::PyBindings::isPythonRuntimeAlive()) {
                    return;
                }
                try {
                    sysMod.attr("stdout") = oldStdout;
                    sysMod.attr("stderr") = oldStderr;
                } catch (...) {
                }
            }
        } streamGuard{sys, sys.attr("stdout"), sys.attr("stderr")};

        try {
            scriptLogger->popLogs();

            sys.attr("stdout") = scriptLogger;
            sys.attr("stderr") = scriptLogger;

            py::exec(script);
            return {py::cast(true), ""};
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Error executing Python script: {}", e.what());
            scriptLogger->write(std::string(e.what()) + "\n");
            return {py::none(), e.what()};
        } catch (const std::exception &e) {
            BESS_ERROR("Error executing Python script: {}", e.what());
            scriptLogger->write(std::string(e.what()) + "\n");
            return {py::none(), e.what()};
        }
    };

    addCmd("exec_script",
           execScriptFn,
           "Executes a Python script containing multiple bessplug commands.",
           py::arg("script"));

    auto execAsyncScriptFn =
        [execScriptFn](const std::string &script) -> CmdResult {
        bool expected = false;
        if (!status->isRunning.compare_exchange_strong(expected, true)) {
            BESS_WARN("Attempted to execute a new script while another script "
                      "is still running.");
            return {py::none(), "Another script is already running"};
        }

        // Join any completed previous thread before launching a new one.
        joinAsyncScriptThread();
        status->reset();

        std::lock_guard<std::mutex> lock(g_asyncScriptThreadMutex);
        g_asyncScriptThread = std::thread([execScriptFn, script]() {
            auto &appCtx = Bess::GAppContext::getInstance();
            auto session = appCtx.hasSubSystem<Bess::ProjectSession>()
                               ? appCtx.getSubSystem<Bess::ProjectSession>()
                               : nullptr;
            if (session) {
                session->scenes().setIsPaused(true);
            }
            if (Bess::PyBindings::isPythonRuntimeAlive()) {
                py::gil_scoped_acquire gil{};
                std::string err = execScriptFn(script).error;
                std::string logs = scriptLogger->popLogs();
                status->setOutput(std::move(err), std::move(logs));
            }
            if (session) {
                session->scenes().setIsPaused(false);
            }
            status->isRunning.store(false);
        });

        return {py::cast(true), ""};
    };

    addCmd("exec_script_async",
           execAsyncScriptFn,
           "Executes a Python script asynchronously. Returns immediately with "
           "success status."
           "Use get_status() to check if the script is still running.",
           py::arg("script"));

    auto getAsyncScriptStatusFn = []() -> std::shared_ptr<AsyncScriptStatus> {
        return status;
    };

    addCmd("get_async_script_status",
           getAsyncScriptStatusFn,
           "Gets the status of the currently running asynchronous script.");

    /// KEEP THIS PRINT CMD AT THE END
    m.def(
        "print_cmds",
        []() {
            py::print("Available commands:");

            for (auto &cmd : cmdDefs) {
                if (cmd._argsCache.empty() && !cmd.args.empty()) {
                    std::string argsStr;
                    for (size_t i = 0; i < cmd.args.size(); ++i) {
                        argsStr += cmd.args[i].name;
                        if (i < cmd.args.size() - 1) {
                            argsStr += ", ";
                        }
                    }
                    cmd._argsCache = argsStr;
                }

                py::print("\t" + cmd.name + "(" + cmd._argsCache + "):\n\t\t" +
                          cmd.desc);
            }
        },
        "Prints all the cmds.");
}

void bind_cmd_results(py::module &m) {
    py::class_<CmdResult>(m, "CmdResult")
        .def_property_readonly(
            "result", [](const CmdResult &self) { return self.result; })
        .def_property_readonly("error",
                               [](const CmdResult &self) { return self.error; })
        .def("reset",
             [](CmdResult &self) {
                 self.result = py::none();
                 self.error = "";
             })
        .def("__repr__", [](const CmdResult &self) {
            if (self.error.empty()) {
                return "<CmdResult: success - " +
                       py::repr(self.result).cast<std::string>() + ">";
            } else {
                return "<CmdResult: error - " + self.error + ">";
            }
        });
}

void bind_async_script_status(py::module &m) {
    py::class_<AsyncScriptStatus, std::shared_ptr<AsyncScriptStatus>>(
        m, "AsyncScriptStatus")
        .def_property_readonly(
            "is_running",
            [](const AsyncScriptStatus &self) { return self.isRunning.load(); })
        .def_property_readonly(
            "log",
            [](const AsyncScriptStatus &self) -> std::string {
                return self.getLog();
            })
        .def_property_readonly(
            "error",
            [](const AsyncScriptStatus &self) -> std::string {
                return self.getError();
            })
        .def("__repr__", [](const AsyncScriptStatus &self) -> std::string {
            if (self.isRunning.load()) {
                return "<AsyncScriptStatus: running>";
            }
            const std::string err = self.getError();
            if (!err.empty()) {
                return "<AsyncScriptStatus: error - " + err + ">";
            }
            return "<AsyncScriptStatus: completed successfully - " +
                   self.getLog() + ">";
        });
}

void bind_script_logger(py::module &m) {
    py::class_<ScriptLogger, std::shared_ptr<ScriptLogger>>(m, "ScriptLogger")
        .def("write", &ScriptLogger::write)
        .def("flush", &ScriptLogger::flush)
        .def("pop_logs",
             &ScriptLogger::popLogs,
             "Retrieves and clears the current logs captured from script "
             "execution.")
        .def("get_logs",
             &ScriptLogger::getLogs,
             "Retrieves the current logs captured from script execution "
             "without clearing them.");
}

bool extractCompId(const py::object &idObj, uint64_t &outId) {
    if (py::isinstance<Bess::UUID>(idObj)) {
        outId = static_cast<uint64_t>(idObj.cast<Bess::UUID>());
        return true;
    }
    if (py::isinstance<py::int_>(idObj)) {
        try {
            outId = idObj.cast<uint64_t>();
            return true;
        } catch (const py::cast_error &) {
            return false;
        }
    }
    return false;
}

Bess::UUID findSceneEntityIdBySimId(const Bess::UUID &simId) {
    if (simId == Bess::UUID::null) {
        return Bess::UUID::null;
    }
    auto &appCtx = Bess::GAppContext::getInstance();
    if (!appCtx.hasSubSystem<Bess::ProjectSession>()) {
        return Bess::UUID::null;
    }
    auto session = appCtx.getSubSystem<Bess::ProjectSession>();
    const auto activeScene = session->scenes().getActiveScene();
    if (!activeScene || !activeScene->getSceneState()) {
        return Bess::UUID::null;
    }
    const auto &reg = activeScene->getSceneState()->getRegistry();
    auto view = reg.view<Bess::Core::Canvas::ECS::Comps::Id,
                         Bess::Core::Canvas::ECS::Comps::SimEngineHandle>();
    for (const auto ent : view) {
        if (view.get<Bess::Core::Canvas::ECS::Comps::SimEngineHandle>(ent)
                .simId == simId) {
            return view.get<Bess::Core::Canvas::ECS::Comps::Id>(ent).id;
        }
    }
    return Bess::UUID::null;
}

bool tryDispatchSetInputState(const Bess::UUID &entityId,
                                int slotIdx,
                                const Bess::SimEngine::LogicState &state,
                                CmdResult &outResult) {
    auto &appCtx = Bess::GAppContext::getInstance();
    if (!appCtx.hasSubSystem<Bess::ProjectSession>() ||
        !appCtx.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
        return false;
    }
    auto session = appCtx.getSubSystem<Bess::ProjectSession>();
    auto actionSys =
        appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
    auto activeScene = session->scenes().getActiveScene();
    if (!activeScene || !activeScene->getSceneState() ||
        activeScene->getSceneState()->findEntity(entityId) == entt::null) {
        return false;
    }
    const auto res = actionSys->executeAction(
        "sim.set_input_state",
        Bess::Core::ActionSystem::ActionExecCtx::forScene(
            session,
            activeScene->getSceneState().get(),
            activeScene->getSceneId()),
        Bess::Core::ActionSystem::Actions::SetInputStatePayload{
            .entityId = entityId,
            .portIdx = slotIdx,
            .state = Bess::SimEngine::PortState::digital(state),
        });
    outResult = res.ok ? CmdResult{py::cast(true), ""}
                       : CmdResult{py::none(), res.message};
    return true;
}

std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigSimComp>
findUniqueDigCompByName(const std::string &compName) {
    auto *simEngine = resolveSimEngine();
    if (!simEngine) {
        return nullptr;
    }

    std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigSimComp> found;
    for (const auto &driver : simEngine->getDrivers()) {
        for (const auto &[uuid, comp] : driver->getComponentsMap()) {
            if (comp && comp->getName() == compName) {
                if (found) {
                    BESS_ERROR("Multiple components found with name '{}'. Make "
                               "sure component names are unique.",
                               compName);
                    return nullptr;
                }

                auto digComp = std::dynamic_pointer_cast<
                    Bess::SimEngine::Drivers::Digital::DigSimComp>(comp);
                BESS_ASSERT(
                    digComp,
                    "Component with name '{}' is not a digital component",
                    compName);
                found = std::make_shared<
                    Bess::SimEngine::Drivers::Digital::DigSimComp>(
                    *digComp.get());
            }
        }
    }

    if (!found) {
        BESS_ERROR("No component found with name '{}'", compName);
    }

    return found;
}

std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigSimComp>
findDigCompBySceneId(uint64_t compId) {
    auto &appCtx = Bess::GAppContext::getInstance();
    if (!appCtx.hasSubSystem<Bess::ProjectSession>()) {
        return nullptr;
    }

    auto session = appCtx.getSubSystem<Bess::ProjectSession>();
    const auto activeScene = session->scenes().getActiveScene();
    if (!activeScene || !activeScene->getSceneState()) {
        return nullptr;
    }

    const auto &sceneState = *activeScene->getSceneState();
    const auto &reg = sceneState.getRegistry();
    const entt::entity ent = sceneState.findEntity(Bess::UUID(compId));
    if (ent == entt::null || !reg.valid(ent)) {
        return nullptr;
    }

    const auto *handle =
        reg.try_get<Bess::Core::Canvas::ECS::Comps::SimEngineHandle>(ent);
    if (!handle || handle->simId == Bess::UUID::null) {
        return nullptr;
    }

    auto &simEngine = session->sim();
    const auto &comp =
        simEngine.getComponent<Bess::SimEngine::Drivers::Digital::DigSimComp>(
            handle->simId);

    if (!comp) {
        return nullptr;
    }

    auto snapshot =
        std::make_shared<Bess::SimEngine::Drivers::Digital::DigSimComp>(*comp);
    return snapshot;
}
