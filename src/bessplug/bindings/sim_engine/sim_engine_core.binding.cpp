#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "net/net.h"
#include "sim_driver/sim_driver.h"
#include "simulation_engine.h"

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <stdexcept>

namespace py = pybind11;

namespace {
    Bess::SimEngine::SimulationEngine &requireSimEngine() {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::ProjectSession>()) {
            throw std::runtime_error("No active project session");
        }
        auto session = appCtx.getSubSystem<Bess::ProjectSession>();
        if (!session) {
            throw std::runtime_error("No active project session");
        }
        return session->sim();
    }
} // namespace

std::unordered_map<Bess::UUID, Bess::SimEngine::Net>
getNetsMap(bool update = true) {
    return requireSimEngine().getNetsMap(update);
}

void pauseSimEngine() {
    requireSimEngine().setSimulationState(
        Bess::SimEngine::SimulationState::paused);
}

void resumeSimEngine() {
    requireSimEngine().setSimulationState(
        Bess::SimEngine::SimulationState::running);
}

std::shared_ptr<Bess::SimEngine::Drivers::SimComponent>
getComp(const Bess::UUID &id) {
    return requireSimEngine()
        .getComponentSP<Bess::SimEngine::Drivers::SimComponent>(id);
}

bool isSimStable() {
    return requireSimEngine().isSimStable();
}

void setOutPortState(const Bess::UUID &compId,
                     const int portIdx,
                     const Bess::SimEngine::PortState &state) {
    requireSimEngine().setOutputPortState(compId, portIdx, state);
}

void setOutPortLogicState(const Bess::UUID &compId,
                          const int portIdx,
                          const Bess::SimEngine::LogicState &state) {
    setOutPortState(
        compId, portIdx, Bess::SimEngine::PortState::digital(state));
}

std::vector<Bess::SimEngine::PortState>
getInputPortStates(const Bess::UUID &compId) {
    return requireSimEngine().getInputPortStates(compId);
}

bool hasSimDriver(const std::string &name) {
    for (const auto &driver : requireSimEngine().getDrivers()) {
        if (driver->getName() == name)
            return true;
    }
    return false;
}

void bind_sim_engine_core(py::module_ &m) {
    auto coreMod = m.def_submodule("core", "Core simulation engine bindings");

    // A simulation callback can need the GIL while the scheduler owns its
    // execution barrier. Python callers must therefore release the GIL before
    // entering any engine operation that can wait on that barrier.
    coreMod.def("get_nets",
                &getNetsMap,
                py::arg("update") = true,
                py::call_guard<py::gil_scoped_release>(),
                "Get all nets in the simulation engine");

    coreMod.def("pause",
                &pauseSimEngine,
                py::call_guard<py::gil_scoped_release>(),
                "Pause the simulation engine");

    coreMod.def("resume",
                &resumeSimEngine,
                py::call_guard<py::gil_scoped_release>(),
                "Resume the simulation engine");

    coreMod.def("get_comp",
                &getComp,
                py::arg("uuid"),
                py::call_guard<py::gil_scoped_release>(),
                "Get sim comp with id");

    coreMod.def("is_sim_stable",
                &isSimStable,
                py::call_guard<py::gil_scoped_release>(),
                "Check if the simulation engine is in a stable state");

    coreMod.def("set_output_port_state",
                &setOutPortState,
                py::arg("comp_id"),
                py::arg("port_idx"),
                py::arg("state"),
                py::call_guard<py::gil_scoped_release>(),
                "Set the state of an output port for a component");
    coreMod.def(
        "set_output_port_state",
        &setOutPortLogicState,
        py::arg("comp_id"),
        py::arg("port_idx"),
        py::arg("state"),
        py::call_guard<py::gil_scoped_release>(),
        "Set the digital logic state of an output port for a component");

    coreMod.def("get_input_port_states",
                &getInputPortStates,
                py::arg("comp_id"),
                py::call_guard<py::gil_scoped_release>(),
                "Get the states of all input ports for a component");

    coreMod.def("has_sim_driver",
                &hasSimDriver,
                py::arg("name"),
                py::call_guard<py::gil_scoped_release>(),
                "Returns true if sim driver with name is present");
}
