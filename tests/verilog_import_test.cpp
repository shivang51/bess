#include "application/pages/main_page/verilog_scene_import.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/components_scene.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bverilog/sim_engine_importer.h"
#include "bverilog/yosys_json_parser.h"
#include "bverilog/yosys_runner.h"
#include "common/types.h"
#include "dig_sim_driver.h"
#include "event_dispatcher.h"
#include "simulation_engine.h"
#include "gtest/gtest.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <json/value.h>
#include <limits>
#include <memory>
#include <thread>
#include <unordered_map>

namespace {
    using Bess::UUID;
    using namespace Bess::SimEngine;
    using namespace Bess::Verilog;

    bool waitUntil(
        const std::function<bool()> &predicate,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(250),
        std::chrono::milliseconds poll = std::chrono::milliseconds(2)) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) {
                return true;
            }
            std::this_thread::sleep_for(poll);
        }
        return predicate();
    }

    PortRef digitalPort(const UUID &uuid,
                        Bess::SimEngine::PortDirection direction,
                        int index) {
        return {.componentId = uuid,
                .direction = direction,
                .signalKind = SignalKind::digital,
                .index = index};
    }

    std::filesystem::path writeTempVerilogFile(const std::string &fileName,
                                               const std::string &source) {
        const auto path = std::filesystem::temp_directory_path() / fileName;
        std::ofstream stream(path);
        if (!stream.is_open()) {
            throw std::runtime_error(
                "Failed to create temporary Verilog test file");
        }
        stream << source;
        return path;
    }

    std::string buildUniqueTempVerilogFileName(const std::string &stem) {
        static std::atomic<uint64_t> counter{0};
        return std::format(
            "{}_{}_{}.v", stem,
            std::chrono::steady_clock::now().time_since_epoch().count(),
            counter.fetch_add(1));
    }

    namespace Comps = Bess::Core::Canvas::ECS::Comps;
    namespace Slots = Bess::Core::Canvas::Slots;

    std::shared_ptr<Bess::Core::Canvas::ISceneBase>
    resetFreshScene(const std::shared_ptr<Bess::ProjectSession> &session) {
        Comps::registerBuiltinComponents();
        auto &driver = session->scenes();
        driver.clearScenes();
        auto scene = std::make_shared<Bess::Core::Canvas::ComponentsScene>();
        scene->init();
        driver.registerScene(scene);
        driver.setRootSceneId(scene->getSceneId());
        driver.setActiveSceneId(scene->getSceneId());
        if (session->hasSubSystem<Bess::ProjectTx>()) {
            session->getSubSystem<Bess::ProjectTx>()->clear(true);
        }
        return scene;
    }

    std::shared_ptr<Bess::Core::ActionSystem::ActionSubSystem>
    ensureActionSubSystem() {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
            auto sys = appCtx.addSubSystem<
                Bess::Core::ActionSystem::ActionSubSystem>();
            sys->onInit();
        }
        return appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
    }

    entt::entity findRootEntityByName(Bess::Core::Canvas::ISceneState &state,
                                      const std::string &name,
                                      bool requireModule = false) {
        const auto &reg = state.getRegistry();
        auto view = reg.view<Comps::Id, Comps::Label>(
            entt::exclude<Comps::Parent>);
        for (const entt::entity ent : view) {
            if (requireModule && !reg.all_of<Comps::Module>(ent)) {
                continue;
            }
            if (!requireModule && reg.all_of<Comps::Module>(ent)) {
                continue;
            }
            if (view.get<Comps::Label>(ent).text == name) {
                return ent;
            }
        }
        return entt::null;
    }

    size_t countRealPorts(const Bess::Core::Canvas::ISceneState &state,
                            entt::entity nodeEnt,
                            Bess::SimEngine::PortDirection dir) {
        return Slots::collectOrderedPorts(
                   state, state.getRegistry(), nodeEnt, dir)
            .size();
    }

    UUID findNamedPort(const Bess::Core::Canvas::ISceneState &state,
                         entt::entity nodeEnt,
                         Bess::SimEngine::PortDirection dir,
                         const std::string &slotName) {
        const auto &reg = state.getRegistry();
        const auto ports =
            Slots::collectOrderedPorts(state, reg, nodeEnt, dir);
        for (const entt::entity pEnt : ports) {
            const auto *lbl = reg.try_get<Comps::Label>(pEnt);
            const auto *id = reg.try_get<Comps::Id>(pEnt);
            if (lbl && id && lbl->text == slotName) {
                return id->id;
            }
        }
        return UUID::null;
    }

    UUID firstRealPort(const Bess::Core::Canvas::ISceneState &state,
                         entt::entity nodeEnt,
                         Bess::SimEngine::PortDirection dir) {
        const auto &reg = state.getRegistry();
        const auto ports =
            Slots::collectOrderedPorts(state, reg, nodeEnt, dir);
        if (ports.empty()) {
            return UUID::null;
        }
        return reg.get<Comps::Id>(ports.front()).id;
    }

    bool hasSceneConnection(const Bess::Core::Canvas::ISceneState &state,
                              const UUID &startPortId,
                              const UUID &endPortId) {
        const auto &reg = state.getRegistry();
        for (const entt::entity ent : reg.view<Comps::Connection>()) {
            const auto &conn = reg.get<Comps::Connection>(ent);
            const UUID src = conn.sourcePortId != UUID::null
                                 ? conn.sourcePortId
                                 : conn.startPortId;
            if (src == startPortId && conn.endPortId == endPortId) {
                return true;
            }
        }
        return false;
    }
} // namespace

class VerilogImportTest : public testing::Test {
  protected:
    void SetUp() override {
        auto &appCtx = Bess::GAppContext::getInstance();
        if (!appCtx.hasSubSystem<Bess::EventSystem::EventDispatcher>()) {
            appCtx.addSubSystem<Bess::EventSystem::EventDispatcher>()->onInit();
        }
        if (appCtx.hasSubSystem<Bess::ProjectSession>()) {
            appCtx.getSubSystem<Bess::ProjectSession>()->onDestroy();
            appCtx.removeSubSystem<Bess::ProjectSession>();
        }
        auto projectCtx = appCtx.addSubSystem<Bess::ProjectSession>();
        projectCtx->onInit();
        engine = &projectCtx->sim();
        engine->setSimulationState(SimulationState::running);
        engine->clear();
    }

    void TearDown() override {
        if (engine) {
            engine->setSimulationState(SimulationState::paused);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            engine->clear();
            engine = nullptr;
        }
        auto &appCtx = Bess::GAppContext::getInstance();
        if (appCtx.hasSubSystem<Bess::ProjectSession>()) {
            appCtx.getSubSystem<Bess::ProjectSession>()->onDestroy();
            appCtx.removeSubSystem<Bess::ProjectSession>();
        }
    }

    Json::Value buildNestedModuleJson() {
        Json::Value root(Json::objectValue);
        root["modules"] = Json::Value(Json::objectValue);

        auto &child = root["modules"]["child"];
        child["attributes"]["top"] = "0";
        child["ports"]["a"]["direction"] = "input";
        child["ports"]["a"]["bits"].append(1);
        child["ports"]["b"]["direction"] = "input";
        child["ports"]["b"]["bits"].append(2);
        child["ports"]["y"]["direction"] = "output";
        child["ports"]["y"]["bits"].append(3);

        child["cells"]["invert"]["type"] = "$_NOT_";
        child["cells"]["invert"]["connections"]["A"].append(2);
        child["cells"]["invert"]["connections"]["Y"].append(4);
        child["cells"]["invert"]["port_directions"]["A"] = "input";
        child["cells"]["invert"]["port_directions"]["Y"] = "output";

        child["cells"]["combine"]["type"] = "$_AND_";
        child["cells"]["combine"]["connections"]["A"].append(1);
        child["cells"]["combine"]["connections"]["B"].append(4);
        child["cells"]["combine"]["connections"]["Y"].append(3);
        child["cells"]["combine"]["port_directions"]["A"] = "input";
        child["cells"]["combine"]["port_directions"]["B"] = "input";
        child["cells"]["combine"]["port_directions"]["Y"] = "output";

        auto &top = root["modules"]["top"];
        top["attributes"]["top"] = "1";
        top["ports"]["in0"]["direction"] = "input";
        top["ports"]["in0"]["bits"].append(10);
        top["ports"]["in1"]["direction"] = "input";
        top["ports"]["in1"]["bits"].append(11);
        top["ports"]["out0"]["direction"] = "output";
        top["ports"]["out0"]["bits"].append(12);

        top["cells"]["u_child"]["type"] = "child";
        top["cells"]["u_child"]["connections"]["a"].append(10);
        top["cells"]["u_child"]["connections"]["b"].append(11);
        top["cells"]["u_child"]["connections"]["y"].append(12);

        return root;
    }

    SimulationEngine *engine = nullptr;
};

TEST_F(VerilogImportTest, ParsesYosysJsonAndDetectsTopModule) {
    const auto design = parseDesignFromYosysJson(buildNestedModuleJson());
    ASSERT_EQ(design.topModuleName, "top");
    ASSERT_NE(design.findModule("child"), nullptr);
    ASSERT_NE(design.findModule("top"), nullptr);
}

TEST_F(VerilogImportTest, ImportsTopOutputWithConstantEncodedBit) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";
    top["ports"]["const_out"]["direction"] = "output";
    top["ports"]["const_out"]["bits"].append("0");

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    ASSERT_EQ(result.topModuleName, "top");
    ASSERT_TRUE(result.topOutputComponents.contains("const_out"));

    const auto constOut = result.topOutputComponents.at("const_out");
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(constOut, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::low;
    })) << "Constant-encoded top output did not resolve to low";
}

TEST_F(VerilogImportTest,
       ImportsNestedModulesIntoSimulationEngineAndPropagatesSignals) {
    const auto design = parseDesignFromYosysJson(buildNestedModuleJson());
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    ASSERT_EQ(result.topModuleName, "top");
    ASSERT_TRUE(result.instancesByPath.contains("top"));
    ASSERT_TRUE(result.instancesByPath.contains("top/u_child"));
    EXPECT_EQ(result.instancesByPath.at("top/u_child").parentInstancePath,
              "top");
    ASSERT_TRUE(result.topInputComponents.contains("in0"));
    ASSERT_TRUE(result.topInputComponents.contains("in1"));
    ASSERT_TRUE(result.topOutputComponents.contains("out0"));
    EXPECT_EQ(result.componentInstancePathById.at(
                  result.topInputComponents.at("in0")),
              "top");
    EXPECT_EQ(result.componentInstancePathById.at(
                  result.topOutputComponents.at("out0")),
              "top");

    bool foundChildOwnedPrimitive = false;
    for (const auto &[componentId, ownerPath] :
         result.componentInstancePathById) {
        (void)componentId;
        if (ownerPath == "top/u_child") {
            foundChildOwnedPrimitive = true;
            break;
        }
    }
    EXPECT_TRUE(foundChildOwnedPrimitive);

    const auto in0 = result.topInputComponents.at("in0");
    const auto in1 = result.topInputComponents.at("in1");
    const auto out0 = result.topOutputComponents.at("out0");

    engine->setOutputPortState(in0, 0, LogicState::high);
    engine->setOutputPortState(in1, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(out0, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::high;
    })) << "Expected output to resolve high for 1 & !0";

    engine->setOutputPortState(in1, 0, LogicState::high);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(out0, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::low;
    })) << "Expected output to resolve low for 1 & !1";
}

TEST_F(VerilogImportTest,
       PreservesHierarchicalHalfAdderInstanceInterfacesForSceneImport) {
    const auto verilogPath =
        writeTempVerilogFile("bess_hierarchical_full_adder_test.v",
                             R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule : full_add

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule :half_add
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    ASSERT_TRUE(result.instancesByPath.contains("full_add/h1"));
    ASSERT_TRUE(result.instancesByPath.contains("full_add/h2"));

    const auto &h1 = result.instancesByPath.at("full_add/h1");
    const auto &h2 = result.instancesByPath.at("full_add/h2");

    EXPECT_EQ(h1.definitionName, "half_add");
    EXPECT_EQ(h2.definitionName, "half_add");
    EXPECT_EQ(h1.parentInstancePath, "full_add");
    EXPECT_EQ(h2.parentInstancePath, "full_add");
    EXPECT_EQ(h1.inputSlotNames, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(h2.inputSlotNames, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(h1.outputSlotNames, (std::vector<std::string>{"s", "c"}));
    EXPECT_EQ(h2.outputSlotNames, (std::vector<std::string>{"s", "c"}));
    ASSERT_EQ(h1.internalInputSinks.size(), 2u);
    ASSERT_EQ(h1.internalOutputDrivers.size(), 2u);
    ASSERT_EQ(h2.internalInputSinks.size(), 2u);
    ASSERT_EQ(h2.internalOutputDrivers.size(), 2u);
    EXPECT_FALSE(h1.internalInputSinks[0].empty());
    EXPECT_FALSE(h1.internalInputSinks[1].empty());
    EXPECT_FALSE(h1.internalOutputDrivers[0].empty());
    EXPECT_FALSE(h1.internalOutputDrivers[1].empty());
    EXPECT_FALSE(h2.internalInputSinks[0].empty());
    EXPECT_FALSE(h2.internalInputSinks[1].empty());
    EXPECT_FALSE(h2.internalOutputDrivers[0].empty());
    EXPECT_FALSE(h2.internalOutputDrivers[1].empty());

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, ImportsVerilogFullAdderViaYosysAndMatchesTruthTable) {
    const auto verilogPath = writeTempVerilogFile("bess_full_adder_test.v",
                                                  R"verilog(
module full_adder(
    input a,
    input b,
    input cin,
    output sum,
    output cout
);
    wire axb;
    wire ab;
    wire cin_axb;

    assign axb = a ^ b;
    assign sum = axb ^ cin;
    assign ab = a & b;
    assign cin_axb = cin & axb;
    assign cout = ab | cin_axb;
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_adder"),
        });

    ASSERT_EQ(result.topModuleName, "full_adder");
    ASSERT_TRUE(result.topInputComponents.contains("a"));
    ASSERT_TRUE(result.topInputComponents.contains("b"));
    ASSERT_TRUE(result.topInputComponents.contains("cin"));
    ASSERT_TRUE(result.topOutputComponents.contains("sum"));
    ASSERT_TRUE(result.topOutputComponents.contains("cout"));

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto cin = result.topInputComponents.at("cin");
    const auto sum = result.topOutputComponents.at("sum");
    const auto cout = result.topOutputComponents.at("cout");

    const std::array<std::array<int, 5>, 8> truthTable = {{
        {0, 0, 0, 0, 0},
        {0, 0, 1, 1, 0},
        {0, 1, 0, 1, 0},
        {0, 1, 1, 0, 1},
        {1, 0, 0, 1, 0},
        {1, 0, 1, 0, 1},
        {1, 1, 0, 0, 1},
        {1, 1, 1, 1, 1},
    }};

    auto asLogic = [](int bit) {
        return bit ? LogicState::high : LogicState::low;
    };

    for (const auto &row : truthTable) {
        engine->setOutputPortState(a, 0, asLogic(row[0]));
        engine->setOutputPortState(b, 0, asLogic(row[1]));
        engine->setOutputPortState(cin, 0, asLogic(row[2]));

        ASSERT_TRUE(waitUntil([&] {
            return engine->getPortState(digitalPort(sum, Bess::SimEngine::PortDirection::input, 0))
                           .state == asLogic(row[3]) &&
                   engine->getPortState(digitalPort(cout, Bess::SimEngine::PortDirection::input, 0))
                           .state == asLogic(row[4]);
        })) << "Full adder outputs did not settle for inputs "
            << row[0] << row[1] << row[2];
    }

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       ImportedBoundaryInputCanDriveRecordedInternalPrimitiveSinks) {
    const auto verilogPath =
        writeTempVerilogFile("bess_hierarchical_bridge_test.v",
                             R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule : full_add

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule :half_add
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    const auto &h1 = result.instancesByPath.at("full_add/h1");
    ASSERT_EQ(h1.inputSlotNames, (std::vector<std::string>{"a", "b"}));
    ASSERT_EQ(h1.internalInputSinks.size(), 2u);

    auto resizeOutputs =
        [](Drivers::Digital::DigSimComp *component, size_t count) {
            ASSERT_NE(component, nullptr);
            auto def = component->getDefinition<Drivers::Digital::DigCompDef>();
            ASSERT_NE(def, nullptr);

            auto outInfo = def->getOutputSlotsInfo();
            if (outInfo.count < count) {
                outInfo.count = count;
                def->setOutputSlotsInfo(outInfo);
            }

            component->getOutputStates().resize(count);
            component->getOutputConnections().resize(count);
            component->getIsOutputConnected().resize(count, false);
        };

    const auto topA = result.topInputComponents.at("a");
    const auto inputDefinition = engine->getComponentDefinition(topA);
    const auto bridgeInputId = engine->addComponent(inputDefinition);
    const auto bridgeInput =
        engine->getComponent<Drivers::Digital::DigSimComp>(bridgeInputId);
    resizeOutputs(bridgeInput, h1.inputSlotNames.size());

    for (const auto &sink : h1.internalInputSinks[0]) {
        const auto connections = engine->getConnections(sink.componentId);
        ASSERT_LT(sink.portIndex, static_cast<int>(connections.inputs.size()));
        for (const auto &[srcId, srcSlot] :
             connections.inputs[sink.portIndex]) {
            if (srcId == topA) {
                engine->deleteConnection(digitalPort(topA, Bess::SimEngine::PortDirection::output, srcSlot), digitalPort(sink.componentId, sink.direction, sink.portIndex));
            }
        }

        ASSERT_TRUE(engine->connectPorts(digitalPort(bridgeInputId, Bess::SimEngine::PortDirection::output, 0), digitalPort(sink.componentId, sink.direction, sink.portIndex)));
    }

    engine->setOutputPortState(bridgeInputId, 0, LogicState::high);

    ASSERT_TRUE(waitUntil([&] {
        for (const auto &sink : h1.internalInputSinks[0]) {
            const auto aggregatedInputs =
                engine->getInputPortStates(sink.componentId);
            if (static_cast<size_t>(sink.portIndex) >=
                    aggregatedInputs.size() ||
                aggregatedInputs[sink.portIndex].state != LogicState::high) {
                return false;
            }
        }
        return true;
    })) << "Recorded internal primitive sinks did not resolve high from the "
           "bridged module input";

    ASSERT_TRUE(waitUntil([&] {
        for (const auto &sink : h1.internalInputSinks[0]) {
            if (engine->getPortState(digitalPort(sink.componentId, Bess::SimEngine::PortDirection::input, sink.portIndex))
                    .state != LogicState::high) {
                return false;
            }
        }
        return true;
    })) << "Internal primitive sinks did not receive bridged module input "
           "state";

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, ImportsVectorPortsAndCarryOutputFromAluVerilog) {
    const auto verilogPath = writeTempVerilogFile("bess_alu_test.v",
                                                  R"verilog(
module alu(
    input [7:0] A,
    input [7:0] B,
    input [3:0] ALU_Sel,
    output [7:0] ALU_Out,
    output CarryOut
);
    reg [7:0] ALU_Result;
    wire [8:0] tmp;

    assign ALU_Out = ALU_Result;
    assign tmp = {1'b0, A} + {1'b0, B};
    assign CarryOut = tmp[8];

    always @(*) begin
        case (ALU_Sel)
            4'b0000: ALU_Result = A + B;
            4'b1000: ALU_Result = A & B;
            default: ALU_Result = 8'h00;
        endcase
    end
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("alu"),
        });

    ASSERT_EQ(result.topModuleName, "alu");
    ASSERT_TRUE(result.topInputComponents.contains("A"));
    ASSERT_TRUE(result.topInputComponents.contains("B"));
    ASSERT_TRUE(result.topInputComponents.contains("ALU_Sel"));
    ASSERT_TRUE(result.topOutputComponents.contains("ALU_Out"));
    ASSERT_TRUE(result.topOutputComponents.contains("CarryOut"));

    const auto a = result.topInputComponents.at("A");
    const auto b = result.topInputComponents.at("B");
    const auto aluSel = result.topInputComponents.at("ALU_Sel");
    const auto aluOut = result.topOutputComponents.at("ALU_Out");
    const auto carryOut = result.topOutputComponents.at("CarryOut");

    EXPECT_EQ(engine->getComponent<Drivers::Digital::DigSimComp>(a)
                  ->getDefinition<Drivers::Digital::DigCompDef>()
                  ->getOutputSlotsInfo()
                  .count,
              8);
    EXPECT_EQ(engine->getComponent<Drivers::Digital::DigSimComp>(b)
                  ->getDefinition<Drivers::Digital::DigCompDef>()
                  ->getOutputSlotsInfo()
                  .count,
              8);
    EXPECT_EQ(engine->getComponent<Drivers::Digital::DigSimComp>(aluSel)
                  ->getDefinition<Drivers::Digital::DigCompDef>()
                  ->getOutputSlotsInfo()
                  .count,
              4);
    EXPECT_EQ(engine->getComponent<Drivers::Digital::DigSimComp>(aluOut)
                  ->getDefinition<Drivers::Digital::DigCompDef>()
                  ->getInputSlotsInfo()
                  .count,
              8);
    EXPECT_EQ(engine->getComponent<Drivers::Digital::DigSimComp>(carryOut)
                  ->getDefinition<Drivers::Digital::DigCompDef>()
                  ->getInputSlotsInfo()
                  .count,
              1);

    auto writeBus = [&](const UUID &componentId, uint32_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            const auto bit =
                ((value >> i) & 1U) != 0U ? LogicState::high : LogicState::low;
            engine->setOutputPortState(componentId, static_cast<int>(i), bit);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint32_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= (1U << i);
            }
        }
        return value;
    };

    writeBus(a, 0xFF, 8);
    writeBus(b, 0x01, 8);
    writeBus(aluSel, 0x0, 4);
    ASSERT_TRUE(waitUntil([&] {
        return readBus(aluOut, 8) == 0x00 &&
               engine->getPortState(digitalPort(carryOut, Bess::SimEngine::PortDirection::input, 0))
                       .state == LogicState::high;
    })) << "ALU add mode did not produce expected overflow output";

    writeBus(a, 0xAA, 8);
    writeBus(b, 0xCC, 8);
    writeBus(aluSel, 0x8, 4);
    ASSERT_TRUE(waitUntil([&] {
        return readBus(aluOut, 8) == 0x88 &&
               engine->getPortState(digitalPort(carryOut, Bess::SimEngine::PortDirection::input, 0))
                       .state == LogicState::high;
    })) << "ALU and mode did not preserve carry output wiring";

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, PopulatesSceneWithBothAluOutputsIncludingCarryOut) {
    const auto verilogPath = writeTempVerilogFile("bess_alu_scene_test.v",
                                                  R"verilog(
module alu(
    input [7:0] A,
    input [7:0] B,
    input [3:0] ALU_Sel,
    output [7:0] ALU_Out,
    output CarryOut
);
    reg [7:0] ALU_Result;
    wire [8:0] tmp;

    assign ALU_Out = ALU_Result;
    assign tmp = {1'b0, A} + {1'b0, B};
    assign CarryOut = tmp[8];

    always @(*) begin
        case (ALU_Sel)
            4'b0000: ALU_Result = A + B;
            default: ALU_Result = 8'h00;
        endcase
    end
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("alu"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &sceneState = *rootScene->getSceneState();
    const entt::entity aluOutEnt = findRootEntityByName(sceneState, "ALU_Out");
    const entt::entity carryOutEnt =
        findRootEntityByName(sceneState, "CarryOut");

    ASSERT_TRUE(aluOutEnt != entt::null);
    ASSERT_TRUE(carryOutEnt != entt::null);
    EXPECT_EQ(countRealPorts(sceneState,
                               aluOutEnt,
                               Bess::SimEngine::PortDirection::input),
              8u);
    EXPECT_EQ(countRealPorts(sceneState,
                               carryOutEnt,
                               Bess::SimEngine::PortDirection::input),
              1u);

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       AppliesHierarchicalLayoutToImportedRootAndModuleScenes) {
    const auto verilogPath =
        writeTempVerilogFile("bess_hierarchical_layout_scene_test.v",
                             R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule : full_add

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule :half_add
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();

    const entt::entity topModule =
        findRootEntityByName(rootState, "full_add", true);
    ASSERT_TRUE(topModule != entt::null);

    std::vector<entt::entity> rootInputs;
    for (const char *name : {"a", "b", "cin"}) {
        const entt::entity ent = findRootEntityByName(rootState, name);
        ASSERT_TRUE(ent != entt::null);
        rootInputs.push_back(ent);
    }
    std::vector<entt::entity> rootOutputs;
    for (const char *name : {"sum", "cout"}) {
        const entt::entity ent = findRootEntityByName(rootState, name);
        ASSERT_TRUE(ent != entt::null);
        rootOutputs.push_back(ent);
    }

    float maxInputX = std::numeric_limits<float>::lowest();
    for (const entt::entity input : rootInputs) {
        maxInputX =
            std::max(maxInputX, rootReg.get<Comps::Transform>(input).position.x);
    }

    const float topModuleX =
        rootReg.get<Comps::Transform>(topModule).position.x;

    float minOutputX = std::numeric_limits<float>::max();
    for (const entt::entity output : rootOutputs) {
        minOutputX = std::min(
            minOutputX, rootReg.get<Comps::Transform>(output).position.x);
    }

    EXPECT_LE(maxInputX, topModuleX);
    EXPECT_LT(topModuleX, minOutputX);

    const auto &topModComp = rootReg.get<Comps::Module>(topModule);
    const auto topModuleScene =
        session->scenes().getSceneWithId(topModComp.innerSceneId);
    ASSERT_NE(topModuleScene, nullptr);
    auto &innerState = *topModuleScene->getSceneState();
    const auto &innerReg = innerState.getRegistry();

    entt::entity moduleInput = entt::null;
    entt::entity moduleOutput = entt::null;
    std::vector<entt::entity> childModules;
    float minInternalX = std::numeric_limits<float>::max();
    float maxInternalX = std::numeric_limits<float>::lowest();
    size_t internalCount = 0;

    auto innerView = innerReg.view<Comps::SimEngineHandle,
                                   Comps::Transform,
                                   Comps::Label>(
        entt::exclude<Comps::Parent>);
    for (const entt::entity ent : innerView) {
        const std::string &name = innerView.get<Comps::Label>(ent).text;
        if (innerReg.all_of<Comps::Module>(ent)) {
            if (name == "h1" || name == "h2") {
                childModules.push_back(ent);
            }
            continue;
        }
        if (const auto *bnd = innerReg.try_get<Comps::ModuleBoundary>(ent)) {
            if (bnd->role == Comps::ModuleBoundaryRole::input) {
                moduleInput = ent;
            } else {
                moduleOutput = ent;
            }
            continue;
        }
        const float x = innerView.get<Comps::Transform>(ent).position.x;
        minInternalX = std::min(minInternalX, x);
        maxInternalX = std::max(maxInternalX, x);
        ++internalCount;
    }

    ASSERT_TRUE(moduleInput != entt::null);
    ASSERT_TRUE(moduleOutput != entt::null);
    ASSERT_EQ(childModules.size(), 2u);
    ASSERT_GT(internalCount, 0u);
    EXPECT_LT(innerReg.get<Comps::Transform>(moduleInput).position.x,
              minInternalX);
    EXPECT_LT(maxInternalX,
              innerReg.get<Comps::Transform>(moduleOutput).position.x);

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       SetsParentSceneAndModuleOwnershipForImportedSubmodules) {
    const auto verilogPath =
        writeTempVerilogFile("bess_hierarchical_parent_scene_test.v",
                             R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule : full_add

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule :half_add
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();

    const entt::entity topModule =
        findRootEntityByName(rootState, "full_add", true);
    ASSERT_TRUE(topModule != entt::null);
    EXPECT_FALSE(rootReg.all_of<Comps::Parent>(topModule));

    const UUID topModEntityId = rootReg.get<Comps::Id>(topModule).id;
    const auto &topModComp = rootReg.get<Comps::Module>(topModule);
    const auto topModuleScene =
        session->scenes().getSceneWithId(topModComp.innerSceneId);
    ASSERT_NE(topModuleScene, nullptr);
    EXPECT_FALSE(topModuleScene->isRootScene());
    EXPECT_EQ(topModuleScene->getParentSceneId(), rootScene->getSceneId());
    EXPECT_EQ(topModuleScene->getModuleEntityId(), topModEntityId);

    auto &topModuleState = *topModuleScene->getSceneState();
    const auto &topModuleReg = topModuleState.getRegistry();
    const entt::entity h1 = findRootEntityByName(topModuleState, "h1", true);
    const entt::entity h2 = findRootEntityByName(topModuleState, "h2", true);
    ASSERT_TRUE(h1 != entt::null);
    ASSERT_TRUE(h2 != entt::null);

    for (const entt::entity childModule : {h1, h2}) {
        EXPECT_FALSE(topModuleReg.all_of<Comps::Parent>(childModule));
        const UUID childEntityId = topModuleReg.get<Comps::Id>(childModule).id;
        const auto &childModComp = topModuleReg.get<Comps::Module>(childModule);
        const auto childScene =
            session->scenes().getSceneWithId(childModComp.innerSceneId);
        ASSERT_NE(childScene, nullptr);
        EXPECT_FALSE(childScene->isRootScene());
        EXPECT_EQ(childScene->getParentSceneId(), topModuleScene->getSceneId());
        EXPECT_EQ(childScene->getModuleEntityId(), childEntityId);
    }

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       RoutesTopBoundaryViaModuleBridgeAndBuildsBoundarySceneConnections) {
    const auto verilogPath =
        writeTempVerilogFile("bess_hierarchical_boundary_routing_test.v",
                             R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule : full_add

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule :half_add
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();

    const entt::entity topModule =
        findRootEntityByName(rootState, "full_add", true);
    ASSERT_TRUE(topModule != entt::null);

    std::unordered_map<UUID, entt::entity> rootEntBySimId;
    rootReg.view<Comps::SimEngineHandle>(entt::exclude<Comps::Parent>)
        .each([&](entt::entity ent, const Comps::SimEngineHandle &handle) {
            if (!rootReg.all_of<Comps::Module>(ent)) {
                rootEntBySimId[handle.simId] = ent;
            }
        });

    ASSERT_TRUE(result.topInputComponents.contains("a"));
    ASSERT_TRUE(result.topInputComponents.contains("b"));
    ASSERT_TRUE(result.topInputComponents.contains("cin"));
    ASSERT_TRUE(result.topOutputComponents.contains("sum"));
    ASSERT_TRUE(result.topOutputComponents.contains("cout"));

    const auto topA = result.topInputComponents.at("a");
    const auto topB = result.topInputComponents.at("b");
    const auto topCin = result.topInputComponents.at("cin");
    const auto topSum = result.topOutputComponents.at("sum");
    const auto topCout = result.topOutputComponents.at("cout");
    const auto topWrapperId =
        rootReg.get<Comps::SimEngineHandle>(topModule).simId;

    const auto &topModComp = rootReg.get<Comps::Module>(topModule);
    const auto topModuleScene =
        session->scenes().getSceneWithId(topModComp.innerSceneId);
    ASSERT_NE(topModuleScene, nullptr);
    auto &topModuleState = *topModuleScene->getSceneState();
    const auto &topModuleReg = topModuleState.getRegistry();

    const entt::entity moduleInputEnt =
        topModuleState.findEntity(topModComp.inputEntityId);
    const entt::entity moduleOutputEnt =
        topModuleState.findEntity(topModComp.outputEntityId);
    const entt::entity h1Ent =
        findRootEntityByName(topModuleState, "h1", true);
    const entt::entity h2Ent =
        findRootEntityByName(topModuleState, "h2", true);

    ASSERT_TRUE(moduleInputEnt != entt::null);
    ASSERT_TRUE(moduleOutputEnt != entt::null);
    ASSERT_TRUE(h1Ent != entt::null);
    ASSERT_TRUE(h2Ent != entt::null);

    const auto moduleInputId =
        topModuleReg.get<Comps::SimEngineHandle>(moduleInputEnt).simId;
    const auto moduleOutputId =
        topModuleReg.get<Comps::SimEngineHandle>(moduleOutputEnt).simId;
    const auto h1Id = topModuleReg.get<Comps::SimEngineHandle>(h1Ent).simId;
    const auto h2Id = topModuleReg.get<Comps::SimEngineHandle>(h2Ent).simId;

    auto hasEdge =
        [&](const std::vector<std::vector<std::pair<UUID, int>>> &buckets,
            int bucketIndex, UUID nodeId, int nodeSlot) {
            if (bucketIndex < 0 ||
                bucketIndex >= static_cast<int>(buckets.size())) {
                return false;
            }
            for (const auto &[id, slot] : buckets[bucketIndex]) {
                if (id == nodeId && slot == nodeSlot) {
                    return true;
                }
            }
            return false;
        };

    auto isInternalToTopModule = [&](UUID simId) {
        if (simId == h1Id || simId == h2Id) {
            return true;
        }
        if (simId == topA || simId == topB || simId == topCin ||
            simId == topSum || simId == topCout) {
            return false;
        }
        const auto it = result.componentInstancePathById.find(simId);
        if (it == result.componentInstancePathById.end()) {
            return false;
        }
        return it->second == "full_add" || it->second.starts_with("full_add/");
    };

    const auto aConnections = engine->getConnections(topA);
    ASSERT_EQ(aConnections.outputs.size(), 1u);
    EXPECT_TRUE(hasEdge(aConnections.outputs, 0, topWrapperId, 0));
    for (const auto &[dstId, dstSlot] : aConnections.outputs[0]) {
        EXPECT_EQ(dstId, topWrapperId);
        EXPECT_EQ(dstSlot, 0);
    }

    const auto bConnections = engine->getConnections(topB);
    ASSERT_EQ(bConnections.outputs.size(), 1u);
    EXPECT_TRUE(hasEdge(bConnections.outputs, 0, topWrapperId, 1));
    for (const auto &[dstId, dstSlot] : bConnections.outputs[0]) {
        EXPECT_EQ(dstId, topWrapperId);
        EXPECT_EQ(dstSlot, 1);
    }

    const auto cinConnections = engine->getConnections(topCin);
    ASSERT_EQ(cinConnections.outputs.size(), 1u);
    EXPECT_TRUE(hasEdge(cinConnections.outputs, 0, topWrapperId, 2));
    for (const auto &[dstId, dstSlot] : cinConnections.outputs[0]) {
        EXPECT_EQ(dstId, topWrapperId);
        EXPECT_EQ(dstSlot, 2);
    }

    const auto sumConnections = engine->getConnections(topSum);
    ASSERT_EQ(sumConnections.inputs.size(), 1u);
    EXPECT_TRUE(hasEdge(sumConnections.inputs, 0, topWrapperId, 0));
    for (const auto &[srcId, srcSlot] : sumConnections.inputs[0]) {
        EXPECT_EQ(srcId, topWrapperId);
        EXPECT_EQ(srcSlot, 0);
    }

    const auto coutConnections = engine->getConnections(topCout);
    ASSERT_EQ(coutConnections.inputs.size(), 1u);
    EXPECT_TRUE(hasEdge(coutConnections.inputs, 0, topWrapperId, 1));
    for (const auto &[srcId, srcSlot] : coutConnections.inputs[0]) {
        EXPECT_EQ(srcId, topWrapperId);
        EXPECT_EQ(srcSlot, 1);
    }

    const auto moduleInputConnections = engine->getConnections(moduleInputId);
    ASSERT_GE(moduleInputConnections.outputs.size(), 3u);
    EXPECT_TRUE(hasEdge(moduleInputConnections.outputs, 0, h1Id, 0));
    EXPECT_TRUE(hasEdge(moduleInputConnections.outputs, 1, h1Id, 1));
    EXPECT_TRUE(hasEdge(moduleInputConnections.outputs, 2, h2Id, 1));

    const auto moduleOutputConnections = engine->getConnections(moduleOutputId);
    ASSERT_GE(moduleOutputConnections.inputs.size(), 2u);
    ASSERT_FALSE(moduleOutputConnections.inputs[0].empty());
    ASSERT_FALSE(moduleOutputConnections.inputs[1].empty());
    EXPECT_TRUE(hasEdge(moduleOutputConnections.inputs, 0, h2Id, 0));

    for (const auto &[srcId, srcSlot] : moduleOutputConnections.inputs[0]) {
        (void)srcSlot;
        EXPECT_TRUE(isInternalToTopModule(srcId));
    }
    for (const auto &[srcId, srcSlot] : moduleOutputConnections.inputs[1]) {
        (void)srcSlot;
        EXPECT_TRUE(isInternalToTopModule(srcId));
    }

    using SimDir = Bess::SimEngine::PortDirection;
    const UUID rootAOut =
        firstRealPort(rootState, rootEntBySimId.at(topA), SimDir::output);
    const UUID rootBOut =
        firstRealPort(rootState, rootEntBySimId.at(topB), SimDir::output);
    const UUID rootCinOut =
        firstRealPort(rootState, rootEntBySimId.at(topCin), SimDir::output);
    const UUID rootSumIn =
        firstRealPort(rootState, rootEntBySimId.at(topSum), SimDir::input);
    const UUID rootCoutIn =
        firstRealPort(rootState, rootEntBySimId.at(topCout), SimDir::input);

    const UUID topAIn = findNamedPort(rootState, topModule, SimDir::input, "a");
    const UUID topBIn = findNamedPort(rootState, topModule, SimDir::input, "b");
    const UUID topCinIn =
        findNamedPort(rootState, topModule, SimDir::input, "cin");
    const UUID topSumOut =
        findNamedPort(rootState, topModule, SimDir::output, "sum");
    const UUID topCoutOut =
        findNamedPort(rootState, topModule, SimDir::output, "cout");

    ASSERT_NE(rootAOut, UUID::null);
    ASSERT_NE(rootBOut, UUID::null);
    ASSERT_NE(rootCinOut, UUID::null);
    ASSERT_NE(rootSumIn, UUID::null);
    ASSERT_NE(rootCoutIn, UUID::null);
    ASSERT_NE(topAIn, UUID::null);
    ASSERT_NE(topBIn, UUID::null);
    ASSERT_NE(topCinIn, UUID::null);
    ASSERT_NE(topSumOut, UUID::null);
    ASSERT_NE(topCoutOut, UUID::null);

    EXPECT_TRUE(hasSceneConnection(rootState, rootAOut, topAIn));
    EXPECT_TRUE(hasSceneConnection(rootState, rootBOut, topBIn));
    EXPECT_TRUE(hasSceneConnection(rootState, rootCinOut, topCinIn));
    EXPECT_TRUE(hasSceneConnection(rootState, topSumOut, rootSumIn));
    EXPECT_TRUE(hasSceneConnection(rootState, topCoutOut, rootCoutIn));

    const UUID h1AIn =
        findNamedPort(topModuleState, h1Ent, SimDir::input, "a");
    const UUID h1BIn =
        findNamedPort(topModuleState, h1Ent, SimDir::input, "b");
    const UUID h2BIn =
        findNamedPort(topModuleState, h2Ent, SimDir::input, "b");
    const UUID h2SOut =
        findNamedPort(topModuleState, h2Ent, SimDir::output, "s");
    const UUID moduleAOut =
        findNamedPort(topModuleState, moduleInputEnt, SimDir::output, "a");
    const UUID moduleBOut =
        findNamedPort(topModuleState, moduleInputEnt, SimDir::output, "b");
    const UUID moduleCinOut =
        findNamedPort(topModuleState, moduleInputEnt, SimDir::output, "cin");
    const UUID moduleSumIn =
        findNamedPort(topModuleState, moduleOutputEnt, SimDir::input, "sum");
    const UUID moduleCoutIn =
        findNamedPort(topModuleState, moduleOutputEnt, SimDir::input, "cout");

    ASSERT_NE(h1AIn, UUID::null);
    ASSERT_NE(h1BIn, UUID::null);
    ASSERT_NE(h2BIn, UUID::null);
    ASSERT_NE(h2SOut, UUID::null);
    ASSERT_NE(moduleAOut, UUID::null);
    ASSERT_NE(moduleBOut, UUID::null);
    ASSERT_NE(moduleCinOut, UUID::null);
    ASSERT_NE(moduleSumIn, UUID::null);
    ASSERT_NE(moduleCoutIn, UUID::null);

    EXPECT_TRUE(hasSceneConnection(topModuleState, moduleAOut, h1AIn));
    EXPECT_TRUE(hasSceneConnection(topModuleState, moduleBOut, h1BIn));
    EXPECT_TRUE(hasSceneConnection(topModuleState, moduleCinOut, h2BIn));
    EXPECT_TRUE(hasSceneConnection(topModuleState, h2SOut, moduleSumIn));

    bool hasDriverForModuleCout = false;
    for (const entt::entity ent : topModuleReg.view<Comps::Connection>()) {
        if (topModuleReg.get<Comps::Connection>(ent).endPortId ==
            moduleCoutIn) {
            hasDriverForModuleCout = true;
            break;
        }
    }
    EXPECT_TRUE(hasDriverForModuleCout);

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, ComputesScalesBeforeApplyingHierarchicalLayout) {
    const std::string topModuleName =
        "very_long_named_top_module_for_layout_check";
    const std::string longInputName =
        "very_long_input_name_for_layout_spacing_validation_signal";
    const std::string longOutputName =
        "very_long_output_name_for_layout_spacing_validation_signal";

    const auto verilogPath =
        writeTempVerilogFile("bess_layout_scale_precompute_test.v",
                             R"verilog(
module child_mod(in_sig,out_sig);
  input in_sig;
  output out_sig;
  buf b1(out_sig,in_sig);
endmodule

module very_long_named_top_module_for_layout_check(
    input very_long_input_name_for_layout_spacing_validation_signal,
    output very_long_output_name_for_layout_spacing_validation_signal
);
    child_mod u_child(
        .in_sig(very_long_input_name_for_layout_spacing_validation_signal),
        .out_sig(very_long_output_name_for_layout_spacing_validation_signal)
    );
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = topModuleName,
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();

    const entt::entity rootInput =
        findRootEntityByName(rootState, longInputName);
    const entt::entity rootOutput =
        findRootEntityByName(rootState, longOutputName);
    const entt::entity topModule =
        findRootEntityByName(rootState, topModuleName, true);

    ASSERT_TRUE(rootInput != entt::null);
    ASSERT_TRUE(rootOutput != entt::null);
    ASSERT_TRUE(topModule != entt::null);

    // Long IO names should force wider components before layout runs.
    EXPECT_GT(rootReg.get<Comps::Transform>(rootInput).scale.x, 100.f);
    EXPECT_GT(rootReg.get<Comps::Transform>(rootOutput).scale.x, 100.f);
    EXPECT_GT(rootReg.get<Comps::Transform>(topModule).scale.x, 100.f);

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       KeepsVectorTopOutputSlotMappingWhenDriverIsSharedConstant) {
    const auto verilogPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_shared_const_output_mapping_test"),
        R"verilog(
module cpu(
    output [15:0] address
);
    assign address = 16'h0000;
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("cpu"),
        });

    ASSERT_TRUE(result.topOutputComponents.contains("address"));
    const auto addressOut = result.topOutputComponents.at("address");

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootScene->getSceneId());

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();
    const entt::entity topModule = findRootEntityByName(rootState, "cpu", true);
    ASSERT_TRUE(topModule != entt::null);
    const auto wrapperId =
        rootReg.get<Comps::SimEngineHandle>(topModule).simId;

    const auto addressConnections = engine->getConnections(addressOut);
    ASSERT_EQ(addressConnections.inputs.size(), 16u);

    for (int dstSlot = 0; dstSlot < 16; ++dstSlot) {
        bool foundExpectedSource = false;
        for (const auto &[srcId, srcSlot] :
             addressConnections.inputs[dstSlot]) {
            if (srcId == wrapperId && srcSlot == dstSlot) {
                foundExpectedSource = true;
                break;
            }
        }

        EXPECT_TRUE(foundExpectedSource)
            << "Expected wrapper slot " << dstSlot
            << " to drive address output slot " << dstSlot;
    }

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       ImportedHierarchicalVerilogSimulatesEndToEndAndSupportsAtomicUndoRedo) {
    const auto verilogPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_action_sim_undo_test"),
        R"verilog(
module full_add(a,b,cin,sum,cout);
  input a,b,cin;
  output sum,cout;
  wire x,y,z;

  half_add h1(.a(a),.b(b),.s(x),.c(y));
  half_add h2(.a(x),.b(cin),.s(sum),.c(z));
  or o1(cout,y,z);
endmodule

module half_add(a,b,s,c);
  input a,b;
  output s,c;

  xor x1(s,a,b);
  and a1(c,a,b);
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("full_add"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    const UUID rootSceneId = rootScene->getSceneId();

    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootSceneId);

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();

    const entt::entity aEnt = findRootEntityByName(rootState, "a");
    const entt::entity bEnt = findRootEntityByName(rootState, "b");
    const entt::entity cinEnt = findRootEntityByName(rootState, "cin");
    ASSERT_TRUE(aEnt != entt::null);
    ASSERT_TRUE(bEnt != entt::null);
    ASSERT_TRUE(cinEnt != entt::null);

    const UUID aId = rootReg.get<Comps::Id>(aEnt).id;
    const UUID bId = rootReg.get<Comps::Id>(bEnt).id;
    const UUID cinId = rootReg.get<Comps::Id>(cinEnt).id;
    const UUID sumSimId = result.topOutputComponents.at("sum");
    const UUID coutSimId = result.topOutputComponents.at("cout");

    auto verifyFullAdderTruthTable = [&]() {
        namespace Act = Bess::Core::ActionSystem;
        namespace ActP = Bess::Core::ActionSystem::Actions;
        auto setBit = [&](const UUID &entId, bool high) {
            PortState st{};
            st.signalKind = SignalKind::digital;
            st.state = high ? LogicState::high : LogicState::low;
            const auto res = actionSys->executeAction(
                "sim.set_input_state",
                Act::ActionExecCtx::forSceneId(session, rootSceneId),
                ActP::SetInputStatePayload{
                    .entityId = entId,
                    .portIdx = 0,
                    .state = st,
                });
            ASSERT_TRUE(res.ok) << res.message;
        };

        for (int a = 0; a <= 1; ++a) {
            for (int b = 0; b <= 1; ++b) {
                for (int cin = 0; cin <= 1; ++cin) {
                    setBit(aId, a != 0);
                    setBit(bId, b != 0);
                    setBit(cinId, cin != 0);

                    const LogicState expectedSum =
                        ((a ^ b ^ cin) != 0) ? LogicState::high
                                             : LogicState::low;
                    const LogicState expectedCout =
                        (((a & b) | (cin & (a ^ b))) != 0) ? LogicState::high
                                                           : LogicState::low;
                    EXPECT_TRUE(waitUntil([&]() {
                        const auto sumSt = engine->getPortState(digitalPort(
                            sumSimId,
                            Bess::SimEngine::PortDirection::input,
                            0));
                        const auto coutSt = engine->getPortState(digitalPort(
                            coutSimId,
                            Bess::SimEngine::PortDirection::input,
                            0));
                        return sumSt.getLogicState() == expectedSum &&
                               coutSt.getLogicState() == expectedCout;
                    })) << "Failed for a=" << a << " b=" << b
                        << " cin=" << cin;
                }
            }
        }
    };

    verifyFullAdderTruthTable();

    // Verify single-step atomic Undo clears all imported scenes/entities and
    // Redo restores the full hierarchy with working live simulation.
    if (session->hasSubSystem<Bess::ProjectTx>()) {
        auto txn = session->getSubSystem<Bess::ProjectTx>();
        ASSERT_TRUE(txn->canUndo());
        const size_t scenesBeforeUndo = session->scenes().getScenes().size();
        EXPECT_EQ(scenesBeforeUndo, 4u); // root + full_add + h1 + h2

        txn->undo();
        EXPECT_EQ(session->scenes().getScenes().size(), 1u);
        EXPECT_TRUE(findRootEntityByName(rootState, "full_add", true) ==
                    entt::null);
        EXPECT_TRUE(txn->canRedo());

        txn->redo();
        EXPECT_EQ(session->scenes().getScenes().size(), 4u);
        const entt::entity redoneTopMod =
            findRootEntityByName(rootState, "full_add", true);
        ASSERT_TRUE(redoneTopMod != entt::null);
        const UUID redoneTopWrapperSimId =
            rootReg.get<Comps::SimEngineHandle>(redoneTopMod).simId;

        // Verify chronological sim-op replay left zero phantom edges from topA
        // directly to inner child wrappers (h1/h2).
        const auto redoneAConns =
            engine->getConnections(result.topInputComponents.at("a"));
        ASSERT_EQ(redoneAConns.outputs.size(), 1u);
        ASSERT_EQ(redoneAConns.outputs[0].size(), 1u);
        EXPECT_EQ(redoneAConns.outputs[0][0].first, redoneTopWrapperSimId);
        EXPECT_EQ(redoneAConns.outputs[0][0].second, 0);

        const auto redoneSumConns = engine->getConnections(sumSimId);
        ASSERT_EQ(redoneSumConns.inputs.size(), 1u);
        ASSERT_EQ(redoneSumConns.inputs[0].size(), 1u);
        EXPECT_EQ(redoneSumConns.inputs[0][0].first, redoneTopWrapperSimId);
        EXPECT_EQ(redoneSumConns.inputs[0][0].second, 0);

        verifyFullAdderTruthTable();
    }

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest,
       ImportsThreeLevelHierarchyWithBatchedPortsAndCleanUndoRedo) {
    const auto verilogPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_three_level_hierarchy_test"),
        R"verilog(
module leaf(input x, input y, output z);
    assign z = x ^ y;
endmodule

module mid(input a, input b, input c, output out0, output out1);
    wire w;
    leaf u_leaf(.x(a), .y(b), .z(w));
    assign out0 = w;
    assign out1 = w & c;
endmodule

module top3(input p, input q, input r, output y0, output y1);
    mid u_mid(.a(p), .b(q), .c(r), .out0(y0), .out1(y1));
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("top3"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    const UUID rootSceneId = rootScene->getSceneId();

    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootSceneId);

    // root + top3 + u_mid + u_leaf = 4 scenes
    ASSERT_EQ(session->scenes().getScenes().size(), 4u);

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();
    const entt::entity topMod = findRootEntityByName(rootState, "top3", true);
    ASSERT_TRUE(topMod != entt::null);
    EXPECT_EQ(countRealPorts(rootState,
                               topMod,
                               Bess::SimEngine::PortDirection::input),
              3u);
    EXPECT_EQ(countRealPorts(rootState,
                               topMod,
                               Bess::SimEngine::PortDirection::output),
              2u);

    const auto topScene = session->scenes().getSceneWithId(
        rootReg.get<Comps::Module>(topMod).innerSceneId);
    ASSERT_NE(topScene, nullptr);
    const entt::entity midMod =
        findRootEntityByName(*topScene->getSceneState(), "u_mid", true);
    ASSERT_TRUE(midMod != entt::null);

    const auto midScene = session->scenes().getSceneWithId(
        topScene->getSceneState()
            ->getRegistry()
            .get<Comps::Module>(midMod)
            .innerSceneId);
    ASSERT_NE(midScene, nullptr);
    const entt::entity leafMod =
        findRootEntityByName(*midScene->getSceneState(), "u_leaf", true);
    ASSERT_TRUE(leafMod != entt::null);

    const entt::entity pEnt = findRootEntityByName(rootState, "p");
    const entt::entity qEnt = findRootEntityByName(rootState, "q");
    const entt::entity rEnt = findRootEntityByName(rootState, "r");
    ASSERT_TRUE(pEnt != entt::null);
    ASSERT_TRUE(qEnt != entt::null);
    ASSERT_TRUE(rEnt != entt::null);

    const UUID pId = rootReg.get<Comps::Id>(pEnt).id;
    const UUID qId = rootReg.get<Comps::Id>(qEnt).id;
    const UUID rId = rootReg.get<Comps::Id>(rEnt).id;
    const UUID y0SimId = result.topOutputComponents.at("y0");
    const UUID y1SimId = result.topOutputComponents.at("y1");

    auto checkSignals = [&]() {
        namespace Act = Bess::Core::ActionSystem;
        namespace ActP = Bess::Core::ActionSystem::Actions;
        auto setBit = [&](const UUID &entId, bool high) {
            PortState st{};
            st.signalKind = SignalKind::digital;
            st.state = high ? LogicState::high : LogicState::low;
            ASSERT_TRUE(actionSys
                            ->executeAction(
                                "sim.set_input_state",
                                Act::ActionExecCtx::forSceneId(session,
                                                               rootSceneId),
                                ActP::SetInputStatePayload{
                                    .entityId = entId,
                                    .portIdx = 0,
                                    .state = st,
                                })
                            .ok);
        };

        setBit(pId, true);
        setBit(qId, false);
        setBit(rId, true);
        EXPECT_TRUE(waitUntil([&]() {
            const auto y0 = engine->getPortState(
                digitalPort(y0SimId, Bess::SimEngine::PortDirection::input, 0));
            const auto y1 = engine->getPortState(
                digitalPort(y1SimId, Bess::SimEngine::PortDirection::input, 0));
            return y0.getLogicState() == LogicState::high &&
                   y1.getLogicState() == LogicState::high;
        }));

        setBit(qId, true);
        EXPECT_TRUE(waitUntil([&]() {
            const auto y0 = engine->getPortState(
                digitalPort(y0SimId, Bess::SimEngine::PortDirection::input, 0));
            const auto y1 = engine->getPortState(
                digitalPort(y1SimId, Bess::SimEngine::PortDirection::input, 0));
            return y0.getLogicState() == LogicState::low &&
                   y1.getLogicState() == LogicState::low;
        }));
    };

    checkSignals();

    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);
    ASSERT_TRUE(txn->canUndo());
    txn->undo();
    EXPECT_EQ(session->scenes().getScenes().size(), 1u);
    txn->redo();
    EXPECT_EQ(session->scenes().getScenes().size(), 4u);
    checkSignals();

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, ImportsSingleTopFileWithIncludeFromSameDirectory) {
    const auto helperFileName =
        buildUniqueTempVerilogFileName("bess_include_helper_test");
    const auto topFileName =
        buildUniqueTempVerilogFileName("bess_include_top_test");

    const auto helperPath = writeTempVerilogFile(helperFileName,
                                                 R"verilog(
module include_helper(input a, input b, output y);
    assign y = a & b;
endmodule
)verilog");

    const auto topPath =
        writeTempVerilogFile(topFileName, std::format(R"verilog(
`include "{}"

module include_top(input a, input b, output y);
    include_helper u0(.a(a), .b(b), .y(y));
endmodule
)verilog",
                                                      helperFileName));

    const auto result = importVerilogFileIntoSimulationEngine(
        topPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("include_top"),
        });

    ASSERT_EQ(result.topModuleName, "include_top");
    ASSERT_TRUE(result.topInputComponents.contains("a"));
    ASSERT_TRUE(result.topInputComponents.contains("b"));
    ASSERT_TRUE(result.topOutputComponents.contains("y"));

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto y = result.topOutputComponents.at("y");

    engine->setOutputPortState(a, 0, LogicState::high);
    engine->setOutputPortState(b, 0, LogicState::high);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(y, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::high;
    })) << "Include-based helper module did not propagate expected output";

    engine->setOutputPortState(b, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(y, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::low;
    })) << "Include-based helper module did not update output after input "
           "change";

    std::filesystem::remove(topPath);
    std::filesystem::remove(helperPath);
}

TEST_F(VerilogImportTest, ImportsDesignFromExplicitMultipleVerilogSourceFiles) {
    const auto childPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_multifile_child_test"),
        R"verilog(
module child_and(input a, input b, output y);
    assign y = a & b;
endmodule
)verilog");

    const auto topPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_multifile_top_test"),
        R"verilog(
module multi_top(input a, input b, output y);
    child_and u0(.a(a), .b(b), .y(y));
endmodule
)verilog");

    const auto result = importVerilogFilesIntoSimulationEngine(
        std::vector<std::filesystem::path>{topPath, childPath}, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("multi_top"),
        });

    ASSERT_EQ(result.topModuleName, "multi_top");
    ASSERT_TRUE(result.topInputComponents.contains("a"));
    ASSERT_TRUE(result.topInputComponents.contains("b"));
    ASSERT_TRUE(result.topOutputComponents.contains("y"));

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto y = result.topOutputComponents.at("y");

    engine->setOutputPortState(a, 0, LogicState::high);
    engine->setOutputPortState(b, 0, LogicState::high);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(y, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::high;
    })) << "Multi-file design output did not resolve high for 1 & 1";

    engine->setOutputPortState(a, 0, LogicState::high);
    engine->setOutputPortState(b, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(y, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::low;
    })) << "Multi-file design output did not resolve low for 1 & 0";

    std::filesystem::remove(topPath);
    std::filesystem::remove(childPath);
}

TEST_F(VerilogImportTest, ImportsTriStateDesignWithTopLevelInoutPort) {
    const auto verilogPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("bess_tristate_inout_test"),
        R"verilog(
module tri_top(
    input en,
    input d,
    inout bus,
    output q
);
    assign bus = en ? d : 1'bz;
    assign q = bus;
endmodule
)verilog");

    const auto yosysJson = runYosysForJson(
        verilogPath, YosysRunnerConfig{
                         .executablePath = "yosys",
                         .topModuleName = std::string("tri_top"),
                     });

    ASSERT_TRUE(yosysJson.isMember("modules"));
    ASSERT_TRUE(yosysJson["modules"].isMember("tri_top"));

    const auto &ports = yosysJson["modules"]["tri_top"]["ports"];
    ASSERT_TRUE(ports.isObject());
    ASSERT_TRUE(ports.isMember("bus"));
    ASSERT_EQ(ports["bus"]["direction"].asString(), "inout");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("tri_top"),
        });

    ASSERT_EQ(result.topModuleName, "tri_top");
    ASSERT_TRUE(result.topInputComponents.contains("en"));
    ASSERT_TRUE(result.topInputComponents.contains("d"));
    ASSERT_TRUE(result.topInputComponents.contains("bus"));
    ASSERT_TRUE(result.topOutputComponents.contains("bus"));
    ASSERT_TRUE(result.topOutputComponents.contains("q"));

    std::filesystem::remove(verilogPath);
}

TEST_F(VerilogImportTest, ImportsCoarseAddCellFromYosysJson) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";

    top["ports"]["a"]["direction"] = "input";
    top["ports"]["a"]["bits"].append(1);
    top["ports"]["a"]["bits"].append(2);
    top["ports"]["a"]["bits"].append(3);
    top["ports"]["a"]["bits"].append(4);

    top["ports"]["b"]["direction"] = "input";
    top["ports"]["b"]["bits"].append(5);
    top["ports"]["b"]["bits"].append(6);
    top["ports"]["b"]["bits"].append(7);
    top["ports"]["b"]["bits"].append(8);

    top["ports"]["y"]["direction"] = "output";
    top["ports"]["y"]["bits"].append(9);
    top["ports"]["y"]["bits"].append(10);
    top["ports"]["y"]["bits"].append(11);
    top["ports"]["y"]["bits"].append(12);

    auto &add = top["cells"]["u_add"];
    add["type"] = "$add";
    add["connections"]["A"].append(1);
    add["connections"]["A"].append(2);
    add["connections"]["A"].append(3);
    add["connections"]["A"].append(4);
    add["connections"]["B"].append(5);
    add["connections"]["B"].append(6);
    add["connections"]["B"].append(7);
    add["connections"]["B"].append(8);
    add["connections"]["Y"].append(9);
    add["connections"]["Y"].append(10);
    add["connections"]["Y"].append(11);
    add["connections"]["Y"].append(12);
    add["parameters"]["A_SIGNED"] = "0";
    add["parameters"]["B_SIGNED"] = "0";

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto y = result.topOutputComponents.at("y");

    auto writeBus = [&](const UUID &componentId, uint32_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            engine->setOutputPortState(componentId, static_cast<int>(i),
                                       ((value >> i) & 1U) ? LogicState::high
                                                           : LogicState::low);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint32_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= (1U << i);
            }
        }
        return value;
    };

    writeBus(a, 3, 4);
    writeBus(b, 5, 4);
    ASSERT_TRUE(waitUntil([&] { return readBus(y, 4) == 8; }));

    writeBus(a, 9, 4);
    writeBus(b, 8, 4);
    ASSERT_TRUE(waitUntil([&] { return readBus(y, 4) == 1; }));
}

TEST_F(VerilogImportTest, ImportsComparatorAndShiftCellsFromYosysJson) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";

    top["ports"]["a"]["direction"] = "input";
    top["ports"]["a"]["bits"].append(1);
    top["ports"]["a"]["bits"].append(2);
    top["ports"]["a"]["bits"].append(3);
    top["ports"]["a"]["bits"].append(4);

    top["ports"]["b"]["direction"] = "input";
    top["ports"]["b"]["bits"].append(5);
    top["ports"]["b"]["bits"].append(6);
    top["ports"]["b"]["bits"].append(7);
    top["ports"]["b"]["bits"].append(8);

    top["ports"]["s"]["direction"] = "input";
    top["ports"]["s"]["bits"].append(9);
    top["ports"]["s"]["bits"].append(10);

    top["ports"]["lt"]["direction"] = "output";
    top["ports"]["lt"]["bits"].append(11);

    top["ports"]["sh"]["direction"] = "output";
    top["ports"]["sh"]["bits"].append(12);
    top["ports"]["sh"]["bits"].append(13);
    top["ports"]["sh"]["bits"].append(14);
    top["ports"]["sh"]["bits"].append(15);

    auto &lt = top["cells"]["u_lt"];
    lt["type"] = "$lt";
    lt["connections"]["A"].append(1);
    lt["connections"]["A"].append(2);
    lt["connections"]["A"].append(3);
    lt["connections"]["A"].append(4);
    lt["connections"]["B"].append(5);
    lt["connections"]["B"].append(6);
    lt["connections"]["B"].append(7);
    lt["connections"]["B"].append(8);
    lt["connections"]["Y"].append(11);
    lt["parameters"]["A_SIGNED"] = "0";
    lt["parameters"]["B_SIGNED"] = "0";

    auto &shl = top["cells"]["u_shl"];
    shl["type"] = "$shl";
    shl["connections"]["A"].append(1);
    shl["connections"]["A"].append(2);
    shl["connections"]["A"].append(3);
    shl["connections"]["A"].append(4);
    shl["connections"]["B"].append(9);
    shl["connections"]["B"].append(10);
    shl["connections"]["Y"].append(12);
    shl["connections"]["Y"].append(13);
    shl["connections"]["Y"].append(14);
    shl["connections"]["Y"].append(15);
    shl["parameters"]["A_SIGNED"] = "0";

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto s = result.topInputComponents.at("s");
    const auto ltOut = result.topOutputComponents.at("lt");
    const auto shOut = result.topOutputComponents.at("sh");

    auto writeBus = [&](const UUID &componentId, uint32_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            engine->setOutputPortState(componentId, static_cast<int>(i),
                                       ((value >> i) & 1U) ? LogicState::high
                                                           : LogicState::low);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint32_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= (1U << i);
            }
        }
        return value;
    };

    writeBus(a, 3, 4);
    writeBus(b, 5, 4);
    writeBus(s, 1, 2);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(ltOut, Bess::SimEngine::PortDirection::input, 0))
                       .state == LogicState::high &&
               readBus(shOut, 4) == 6;
    }));

    writeBus(s, 2, 2);
    ASSERT_TRUE(waitUntil([&] { return readBus(shOut, 4) == 12; }));
}

TEST_F(VerilogImportTest, ImportsDlatchCellFromYosysJson) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";
    top["ports"]["d"]["direction"] = "input";
    top["ports"]["d"]["bits"].append(1);
    top["ports"]["en"]["direction"] = "input";
    top["ports"]["en"]["bits"].append(2);
    top["ports"]["q"]["direction"] = "output";
    top["ports"]["q"]["bits"].append(3);

    auto &latch = top["cells"]["u_latch"];
    latch["type"] = "$dlatch";
    latch["connections"]["D"].append(1);
    latch["connections"]["EN"].append(2);
    latch["connections"]["Q"].append(3);
    latch["parameters"]["EN_POLARITY"] = "1";

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    const auto d = result.topInputComponents.at("d");
    const auto en = result.topInputComponents.at("en");
    const auto q = result.topOutputComponents.at("q");

    engine->setOutputPortState(en, 0, LogicState::high);
    engine->setOutputPortState(d, 0, LogicState::high);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(q, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::high;
    }));

    engine->setOutputPortState(en, 0, LogicState::low);
    engine->setOutputPortState(d, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(q, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::high;
    })) << "Latch did not hold value while disabled";

    engine->setOutputPortState(en, 0, LogicState::high);
    ASSERT_TRUE(waitUntil([&] {
        return engine->getPortState(digitalPort(q, Bess::SimEngine::PortDirection::input, 0))
                   .state == LogicState::low;
    }));
}

TEST_F(VerilogImportTest, ImportsPmuxCellFromYosysJson) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";

    top["ports"]["a"]["direction"] = "input";
    top["ports"]["a"]["bits"].append(1);
    top["ports"]["a"]["bits"].append(2);
    top["ports"]["b"]["direction"] = "input";
    top["ports"]["b"]["bits"].append(3);
    top["ports"]["b"]["bits"].append(4);
    top["ports"]["c"]["direction"] = "input";
    top["ports"]["c"]["bits"].append(5);
    top["ports"]["c"]["bits"].append(6);
    top["ports"]["s"]["direction"] = "input";
    top["ports"]["s"]["bits"].append(7);
    top["ports"]["s"]["bits"].append(8);
    top["ports"]["y"]["direction"] = "output";
    top["ports"]["y"]["bits"].append(9);
    top["ports"]["y"]["bits"].append(10);

    auto &pmux = top["cells"]["u_pmux"];
    pmux["type"] = "$pmux";
    pmux["connections"]["A"].append(1);
    pmux["connections"]["A"].append(2);
    pmux["connections"]["B"].append(3);
    pmux["connections"]["B"].append(4);
    pmux["connections"]["B"].append(5);
    pmux["connections"]["B"].append(6);
    pmux["connections"]["S"].append(7);
    pmux["connections"]["S"].append(8);
    pmux["connections"]["Y"].append(9);
    pmux["connections"]["Y"].append(10);

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    const auto a = result.topInputComponents.at("a");
    const auto b = result.topInputComponents.at("b");
    const auto c = result.topInputComponents.at("c");
    const auto s = result.topInputComponents.at("s");
    const auto y = result.topOutputComponents.at("y");

    auto writeBus = [&](const UUID &componentId, uint32_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            engine->setOutputPortState(componentId, static_cast<int>(i),
                                       ((value >> i) & 1U) ? LogicState::high
                                                           : LogicState::low);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint32_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= (1U << i);
            }
        }
        return value;
    };

    writeBus(a, 1, 2);
    writeBus(b, 2, 2);
    writeBus(c, 3, 2);

    writeBus(s, 0, 2);
    ASSERT_TRUE(waitUntil([&] { return readBus(y, 2) == 1; }));

    writeBus(s, 1, 2);
    ASSERT_TRUE(waitUntil([&] { return readBus(y, 2) == 2; }));

    writeBus(s, 2, 2);
    ASSERT_TRUE(waitUntil([&] { return readBus(y, 2) == 3; }));
}

TEST_F(VerilogImportTest, ImportsMemoryReadWriteCellsFromYosysJson) {
    Json::Value root(Json::objectValue);
    root["modules"] = Json::Value(Json::objectValue);

    auto &top = root["modules"]["top"];
    top["attributes"]["top"] = "1";

    top["ports"]["clk"]["direction"] = "input";
    top["ports"]["clk"]["bits"].append(1);
    top["ports"]["we"]["direction"] = "input";
    top["ports"]["we"]["bits"].append(2);
    top["ports"]["addr"]["direction"] = "input";
    top["ports"]["addr"]["bits"].append(3);
    top["ports"]["din"]["direction"] = "input";
    top["ports"]["din"]["bits"].append(4);
    top["ports"]["din"]["bits"].append(5);
    top["ports"]["din"]["bits"].append(6);
    top["ports"]["din"]["bits"].append(7);
    top["ports"]["dout"]["direction"] = "output";
    top["ports"]["dout"]["bits"].append(8);
    top["ports"]["dout"]["bits"].append(9);
    top["ports"]["dout"]["bits"].append(10);
    top["ports"]["dout"]["bits"].append(11);

    auto &memwr = top["cells"]["u_memwr"];
    memwr["type"] = "$memwr_v2";
    memwr["connections"]["ADDR"].append(3);
    memwr["connections"]["CLK"].append(1);
    memwr["connections"]["DATA"].append(4);
    memwr["connections"]["DATA"].append(5);
    memwr["connections"]["DATA"].append(6);
    memwr["connections"]["DATA"].append(7);
    memwr["connections"]["EN"].append(2);
    memwr["connections"]["EN"].append(2);
    memwr["connections"]["EN"].append(2);
    memwr["connections"]["EN"].append(2);
    memwr["parameters"]["ABITS"] = "1";
    memwr["parameters"]["CLK_ENABLE"] = "1";
    memwr["parameters"]["CLK_POLARITY"] = "1";
    memwr["parameters"]["MEMID"] = "\\mem0";
    memwr["parameters"]["WIDTH"] = "4";
    memwr["parameters"]["PORTID"] = "0";
    memwr["parameters"]["PRIORITY_MASK"] = "";

    auto &memrd = top["cells"]["u_memrd"];
    memrd["type"] = "$memrd";
    memrd["connections"]["ADDR"].append(3);
    memrd["connections"]["CLK"].append("x");
    memrd["connections"]["DATA"].append(8);
    memrd["connections"]["DATA"].append(9);
    memrd["connections"]["DATA"].append(10);
    memrd["connections"]["DATA"].append(11);
    memrd["connections"]["EN"].append("x");
    memrd["parameters"]["ABITS"] = "1";
    memrd["parameters"]["CLK_ENABLE"] = "0";
    memrd["parameters"]["CLK_POLARITY"] = "0";
    memrd["parameters"]["MEMID"] = "\\mem0";
    memrd["parameters"]["TRANSPARENT"] = "0";
    memrd["parameters"]["WIDTH"] = "4";

    const auto design = parseDesignFromYosysJson(root);
    const auto result = importDesignIntoSimulationEngine(design, *engine);

    const auto clk = result.topInputComponents.at("clk");
    const auto we = result.topInputComponents.at("we");
    const auto addr = result.topInputComponents.at("addr");
    const auto din = result.topInputComponents.at("din");
    const auto dout = result.topOutputComponents.at("dout");

    auto writeBus = [&](const UUID &componentId, uint32_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            engine->setOutputPortState(componentId, static_cast<int>(i),
                                       ((value >> i) & 1U) ? LogicState::high
                                                           : LogicState::low);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint32_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= (1U << i);
            }
        }
        return value;
    };

    engine->setOutputPortState(clk, 0, LogicState::low);
    engine->setOutputPortState(we, 0, LogicState::low);

    auto pulseClock = [&]() {
        engine->setOutputPortState(clk, 0, LogicState::high);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        engine->setOutputPortState(clk, 0, LogicState::low);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };

    writeBus(addr, 0, 1);
    writeBus(din, 0xA, 4);
    engine->setOutputPortState(we, 0, LogicState::high);
    pulseClock();
    engine->setOutputPortState(we, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] { return readBus(dout, 4) == 0xA; }));

    writeBus(addr, 1, 1);
    writeBus(din, 0x3, 4);
    engine->setOutputPortState(we, 0, LogicState::high);
    pulseClock();
    engine->setOutputPortState(we, 0, LogicState::low);
    ASSERT_TRUE(waitUntil([&] { return readBus(dout, 4) == 0x3; }));

    writeBus(addr, 0, 1);
    ASSERT_TRUE(waitUntil([&] { return readBus(dout, 4) == 0xA; }));
}

TEST_F(VerilogImportTest, TemporaryHarvardCpuSmokeExecutesBasicInstructions) {
    const std::filesystem::path cpuDir =
        "Verilog-Harvard-CPU/01. Single-cycle CPU";

    if (!std::filesystem::exists(cpuDir)) {
        GTEST_SKIP() << "Temporary Harvard CPU folder not found: "
                     << cpuDir.string();
    }

    const std::vector<std::filesystem::path> verilogFiles = {
        cpuDir / "cpu.v", cpuDir / "ALU.v",     cpuDir / "Control.v",
        cpuDir / "RF.v",  cpuDir / "opcodes.v",
    };

    for (const auto &path : verilogFiles) {
        if (!std::filesystem::exists(path)) {
            GTEST_SKIP() << "Missing Harvard CPU source file: "
                         << path.string();
        }
    }

    const auto result = importVerilogFilesIntoSimulationEngine(
        verilogFiles, *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("cpu"),
        });

    ASSERT_TRUE(result.topInputComponents.contains("clk"));
    ASSERT_TRUE(result.topInputComponents.contains("reset_n"));
    ASSERT_TRUE(result.topInputComponents.contains("inputReady"));
    ASSERT_TRUE(result.topInputComponents.contains("data"));
    ASSERT_TRUE(result.topOutputComponents.contains("readM"));
    ASSERT_TRUE(result.topOutputComponents.contains("address"));
    ASSERT_TRUE(result.topOutputComponents.contains("num_inst"));
    ASSERT_TRUE(result.topOutputComponents.contains("output_port"));

    const auto clk = result.topInputComponents.at("clk");
    const auto resetN = result.topInputComponents.at("reset_n");
    const auto inputReady = result.topInputComponents.at("inputReady");
    const auto dataIn = result.topInputComponents.at("data");

    const auto readM = result.topOutputComponents.at("readM");
    const auto address = result.topOutputComponents.at("address");
    const auto numInst = result.topOutputComponents.at("num_inst");
    const auto outputPort = result.topOutputComponents.at("output_port");

    auto writeBus = [&](const UUID &componentId, uint16_t value, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            const auto bit =
                ((value >> i) & 1U) ? LogicState::high : LogicState::low;
            engine->setOutputPortState(componentId, static_cast<int>(i), bit);
        }
    };

    auto readBus = [&](const UUID &componentId, size_t width) {
        uint16_t value = 0;
        for (size_t i = 0; i < width; ++i) {
            if (engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, static_cast<int>(i)))
                    .state == LogicState::high) {
                value |= static_cast<uint16_t>(1U << i);
            }
        }
        return value;
    };

    auto readBit = [&](const UUID &componentId) {
        return engine->getPortState(digitalPort(componentId, Bess::SimEngine::PortDirection::input, 0))
            .state;
    };

    auto pulseInputReady = [&]() {
        engine->setOutputPortState(inputReady, 0, LogicState::high);
        ASSERT_TRUE(waitUntil([&] {
            return readBit(readM) == LogicState::low;
        })) << "CPU did not acknowledge memory response (readM stayed high)";
        engine->setOutputPortState(inputReady, 0, LogicState::low);
    };

    auto clockTick = [&]() {
        const auto before = readBus(numInst, 16);
        engine->setOutputPortState(clk, 0, LogicState::high);
        ASSERT_TRUE(waitUntil([&] { return readBus(numInst, 16) != before; }))
            << "CPU did not react to clock rising edge";
        engine->setOutputPortState(clk, 0, LogicState::low);
    };

    auto fetchInstruction = [&](uint16_t expectedAddress,
                                uint16_t instructionWord) {
        ASSERT_TRUE(waitUntil([&] {
            return readBit(readM) == LogicState::high;
        })) << "CPU did not request instruction fetch";

        ASSERT_EQ(readBus(address, 16), expectedAddress)
            << "Unexpected instruction fetch address";

        writeBus(dataIn, instructionWord, 16);
        pulseInputReady();
    };

    // Initialize external inputs and reset sequence.
    engine->setOutputPortState(clk, 0, LogicState::low);
    engine->setOutputPortState(inputReady, 0, LogicState::low);
    writeBus(dataIn, 0, 16);
    engine->setOutputPortState(resetN, 0, LogicState::low);
    engine->setOutputPortState(resetN, 0, LogicState::high);

    // Program:
    //   0x6034: LHI r0, 0x34   -> r0 = 0x3400
    //   0xF01C: WWD r0         -> output_port should expose r0
    fetchInstruction(0x0000, 0x6034);
    clockTick();

    fetchInstruction(0x0001, 0xF01C);
    ASSERT_TRUE(waitUntil([&] { return readBus(outputPort, 16) == 0x3400; }))
        << "WWD did not expose expected register value on output_port";

    clockTick();
    EXPECT_GE(readBus(numInst, 16), static_cast<uint16_t>(3));
}

TEST_F(VerilogImportTest,
       MultiBitTopInputsRemainToggleableAndStableAcrossSimRestart) {
    engine->setSimulationState(SimulationState::stopped);

    const auto verilogPath = writeTempVerilogFile(
        buildUniqueTempVerilogFileName("multi_bit_top_inputs"),
        R"verilog(
module bus_xor (
    input wire [15:0] data_a,
    input wire [15:0] data_b,
    output wire [15:0] out_y
);
    assign out_y = data_a ^ data_b;
endmodule
)verilog");

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath,
        *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("bus_xor"),
        });

    std::error_code removeEc;
    std::filesystem::remove(verilogPath, removeEc);

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    const UUID rootSceneId = rootScene->getSceneId();

    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootSceneId);

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();
    const entt::entity dataAEnt = findRootEntityByName(rootState, "data_a");
    const entt::entity dataBEnt = findRootEntityByName(rootState, "data_b");
    ASSERT_TRUE(dataAEnt != entt::null);
    ASSERT_TRUE(dataBEnt != entt::null);

    const UUID dataAId = rootReg.get<Comps::Id>(dataAEnt).id;
    const UUID dataBId = rootReg.get<Comps::Id>(dataBEnt).id;
    const UUID dataASimId = result.topInputComponents.at("data_a");
    const UUID dataBSimId = result.topInputComponents.at("data_b");
    const UUID outYSimId = result.topOutputComponents.at("out_y");

    namespace Act = Bess::Core::ActionSystem;
    namespace ActP = Bess::Core::ActionSystem::Actions;

    auto setInputBit = [&](const UUID &entId, int bitIdx, bool high) {
        ASSERT_TRUE(actionSys
                        ->executeAction(
                            "sim.set_input_state",
                            Act::ActionExecCtx::forSceneId(session,
                                                           rootSceneId),
                            ActP::SetInputStatePayload{
                                .entityId = entId,
                                .portIdx = bitIdx,
                                .state = PortState::digital(
                                    high ? LogicState::high : LogicState::low),
                            })
                        .ok);
    };

    auto readOutputBus = [&](const UUID &compId) {
        uint16_t value = 0;
        for (int i = 0; i < 16; ++i) {
            if (engine->getPortState(
                          digitalPort(compId,
                                      Bess::SimEngine::PortDirection::input,
                                      i))
                    .getLogicState() == LogicState::high) {
                value |= static_cast<uint16_t>(1U << i);
            }
        }
        return value;
    };

    auto readInputBus = [&](const UUID &compId) {
        uint16_t value = 0;
        for (int i = 0; i < 16; ++i) {
            if (engine->getPortState(
                          digitalPort(compId,
                                      Bess::SimEngine::PortDirection::output,
                                      i))
                    .getLogicState() == LogicState::high) {
                value |= static_cast<uint16_t>(1U << i);
            }
        }
        return value;
    };

    // Toggle bits 0, 1, and 15 while simulation is stopped.
    setInputBit(dataAId, 0, true);
    setInputBit(dataAId, 1, true);
    setInputBit(dataAId, 15, true);

    engine->setSimulationState(SimulationState::running);
    ASSERT_EQ(engine->getComponentState(dataASimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(dataBSimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(outYSimId).inputStates.size(), 16u);
    EXPECT_EQ(readInputBus(dataASimId), static_cast<uint16_t>(0x8003));
    ASSERT_TRUE(waitUntil([&] {
        return readOutputBus(outYSimId) == static_cast<uint16_t>(0x8003);
    }));

    // Toggle all 16 bits across data_a and data_b while simulation is running.
    const uint16_t patternA = 0xA55A;
    const uint16_t patternB = 0x0FF1;
    for (int i = 0; i < 16; ++i) {
        setInputBit(dataAId, i, ((patternA >> i) & 1U) != 0U);
        setInputBit(dataBId, i, ((patternB >> i) & 1U) != 0U);
    }
    EXPECT_EQ(readInputBus(dataASimId), patternA);
    EXPECT_EQ(readInputBus(dataBSimId), patternB);
    ASSERT_TRUE(waitUntil([&] {
        return readOutputBus(outYSimId) ==
               static_cast<uint16_t>(patternA ^ patternB);
    }));

    // Stopping and starting simulation must keep manually toggled inputs
    // (including bit 0 and bits 1..15) intact and still toggleable.
    engine->setSimulationState(SimulationState::stopped);
    engine->setSimulationState(SimulationState::running);
    ASSERT_EQ(engine->getComponentState(dataASimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(dataBSimId).outputStates.size(), 16u);
    EXPECT_EQ(readInputBus(dataASimId), patternA);
    EXPECT_EQ(readInputBus(dataBSimId), patternB);
    ASSERT_TRUE(waitUntil([&] {
        return readOutputBus(outYSimId) ==
               static_cast<uint16_t>(patternA ^ patternB);
    }));

    setInputBit(dataAId, 0, true);
    setInputBit(dataBId, 0, false);
    setInputBit(dataBId, 7, false);
    const uint16_t updatedA = static_cast<uint16_t>(patternA | 0x0001);
    const uint16_t updatedB = static_cast<uint16_t>(patternB & ~0x0081);
    ASSERT_TRUE(waitUntil([&] {
        return readOutputBus(outYSimId) ==
               static_cast<uint16_t>(updatedA ^ updatedB);
    }));
}

TEST_F(VerilogImportTest,
       SampleGcdEngineMultiBitInputsWorkBeforeDuringAndAfterSim) {
    const std::filesystem::path verilogPath = "sample_projects/test_verilog.v";
    if (!std::filesystem::exists(verilogPath)) {
        GTEST_SKIP() << "Sample Verilog file not found: "
                     << verilogPath.string();
    }

    engine->setSimulationState(SimulationState::stopped);

    const auto result = importVerilogFileIntoSimulationEngine(
        verilogPath,
        *engine,
        YosysRunnerConfig{
            .executablePath = "yosys",
            .topModuleName = std::string("gcd_engine"),
        });

    auto session =
        Bess::GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
    auto actionSys = ensureActionSubSystem();
    auto rootScene = resetFreshScene(session);
    ASSERT_NE(rootScene, nullptr);
    const UUID rootSceneId = rootScene->getSceneId();

    Bess::Pages::populateSceneFromVerilogImportResult(
        result, session, *actionSys, rootSceneId);

    auto &rootState = *rootScene->getSceneState();
    const auto &rootReg = rootState.getRegistry();
    const entt::entity clkEnt = findRootEntityByName(rootState, "clk");
    const entt::entity rstNEnt = findRootEntityByName(rootState, "rst_n");
    const entt::entity startEnt = findRootEntityByName(rootState, "start");
    const entt::entity dataAEnt = findRootEntityByName(rootState, "data_a");
    const entt::entity dataBEnt = findRootEntityByName(rootState, "data_b");
    ASSERT_TRUE(clkEnt != entt::null);
    ASSERT_TRUE(rstNEnt != entt::null);
    ASSERT_TRUE(startEnt != entt::null);
    ASSERT_TRUE(dataAEnt != entt::null);
    ASSERT_TRUE(dataBEnt != entt::null);

    const UUID clkId = rootReg.get<Comps::Id>(clkEnt).id;
    const UUID rstNId = rootReg.get<Comps::Id>(rstNEnt).id;
    const UUID startId = rootReg.get<Comps::Id>(startEnt).id;
    const UUID dataAId = rootReg.get<Comps::Id>(dataAEnt).id;
    const UUID dataBId = rootReg.get<Comps::Id>(dataBEnt).id;

    const UUID dataASimId = result.topInputComponents.at("data_a");
    const UUID dataBSimId = result.topInputComponents.at("data_b");
    const UUID gcdOutSimId = result.topOutputComponents.at("gcd_out");
    const UUID doneSimId = result.topOutputComponents.at("done");

    namespace Act = Bess::Core::ActionSystem;
    namespace ActP = Bess::Core::ActionSystem::Actions;

    auto setInputBit = [&](const UUID &entId, int bitIdx, bool high) {
        ASSERT_TRUE(actionSys
                        ->executeAction(
                            "sim.set_input_state",
                            Act::ActionExecCtx::forSceneId(session,
                                                           rootSceneId),
                            ActP::SetInputStatePayload{
                                .entityId = entId,
                                .portIdx = bitIdx,
                                .state = PortState::digital(
                                    high ? LogicState::high : LogicState::low),
                            })
                        .ok);
    };

    auto setInputBus = [&](const UUID &entId, uint16_t value) {
        for (int i = 0; i < 16; ++i) {
            setInputBit(entId, i, ((value >> i) & 1U) != 0U);
        }
    };

    auto readInputBus = [&](const UUID &compId) {
        uint16_t value = 0;
        for (int i = 0; i < 16; ++i) {
            if (engine->getPortState(
                          digitalPort(compId,
                                      Bess::SimEngine::PortDirection::output,
                                      i))
                    .getLogicState() == LogicState::high) {
                value |= static_cast<uint16_t>(1U << i);
            }
        }
        return value;
    };

    auto readOutputBus = [&](const UUID &compId) {
        uint16_t value = 0;
        for (int i = 0; i < 16; ++i) {
            if (engine->getPortState(
                          digitalPort(compId,
                                      Bess::SimEngine::PortDirection::input,
                                      i))
                    .getLogicState() == LogicState::high) {
                value |= static_cast<uint16_t>(1U << i);
            }
        }
        return value;
    };

    auto isDoneHigh = [&]() {
        return engine->getPortState(
                         digitalPort(doneSimId,
                                     Bess::SimEngine::PortDirection::input,
                                     0))
                   .getLogicState() == LogicState::high;
    };

    auto settle = [&]() {
        ASSERT_TRUE(waitUntil([&] { return engine->isSimStable(); },
                              std::chrono::milliseconds(500)));
    };

    auto pulseClock = [&]() {
        setInputBit(clkId, 0, true);
        settle();
        setInputBit(clkId, 0, false);
        settle();
    };

    auto runGcdToDone = [&](int maxCycles) {
        setInputBit(startId, 0, true);
        settle();
        pulseClock();
        setInputBit(startId, 0, false);
        settle();
        for (int cycle = 0; cycle < maxCycles && !isDoneHigh(); ++cycle) {
            pulseClock();
        }
        ASSERT_TRUE(isDoneHigh());
    };

    // Start simulation first, then drive multi-bit inputs data_a=48, data_b=18.
    engine->setSimulationState(SimulationState::running);
    ASSERT_EQ(engine->getComponentState(dataASimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(dataBSimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(gcdOutSimId).inputStates.size(), 16u);

    setInputBit(clkId, 0, false);
    setInputBit(startId, 0, false);
    setInputBit(rstNId, 0, false);
    settle();
    setInputBit(rstNId, 0, true);
    settle();

    setInputBus(dataAId, 48);
    setInputBus(dataBId, 18);
    settle();
    EXPECT_EQ(readInputBus(dataASimId), static_cast<uint16_t>(48));
    EXPECT_EQ(readInputBus(dataBSimId), static_cast<uint16_t>(18));

    runGcdToDone(40);
    EXPECT_EQ(readOutputBus(gcdOutSimId), static_cast<uint16_t>(6));

    // Stop simulation after running once, toggle bits 1..15 while stopped, then
    // restart and verify those multi-bit values survive and compute gcd(1071,
    // 462) == 21.
    engine->setSimulationState(SimulationState::stopped);
    ASSERT_EQ(engine->getComponentState(dataASimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(dataBSimId).outputStates.size(), 16u);

    setInputBit(clkId, 0, false);
    setInputBit(startId, 0, false);
    setInputBit(rstNId, 0, false);
    setInputBus(dataAId, 1071);
    setInputBus(dataBId, 462);
    EXPECT_EQ(readInputBus(dataASimId), static_cast<uint16_t>(1071));
    EXPECT_EQ(readInputBus(dataBSimId), static_cast<uint16_t>(462));

    engine->setSimulationState(SimulationState::running);
    ASSERT_EQ(engine->getComponentState(dataASimId).outputStates.size(), 16u);
    ASSERT_EQ(engine->getComponentState(dataBSimId).outputStates.size(), 16u);
    EXPECT_EQ(readInputBus(dataASimId), static_cast<uint16_t>(1071));
    EXPECT_EQ(readInputBus(dataBSimId), static_cast<uint16_t>(462));

    settle();
    setInputBit(rstNId, 0, true);
    settle();

    runGcdToDone(60);
    EXPECT_EQ(readOutputBus(gcdOutSimId), static_cast<uint16_t>(21));
}
