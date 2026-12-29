#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_archive_service.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/scene_ui/controls/dropdown_comp.h"
#include "bess_core/scene/scene_ui/controls/label_comp.h"
#include "bess_core/scene/scene_ui/controls/scalar_input_comp.h"
#include "bess_core/scene/scene_ui/controls/slider_comp.h"
#include "bess_core/scene/scene_ui/controls/text_box_comp.h"
#include "bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
#include "bess_core/scene/scene_ui/ui_view.h"
#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/components_scene.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/entt_systems.h"
#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/layout_ops.h"
#include "bess_core/scene/module_ops.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/node_ui_registry.h"
#include "bess_core/scene/scene_binary_serializer.h"
#include "bess_core/scene/scene_clipboard.h"
#include "bess_core/scene/scene_ui_system.h"
#include "bess_core/scene/schematic_scene.h"
#include "bess_core/scene/schematic_symbol_registry.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/style/bess_theme.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/viewport_client/viewport_client.h"
#include "common/events.h"
#include "component_catalog.h"
#include "dig_module_def.h"
#include "dig_sim_driver.h"
#include "event_dispatcher.h"
#include "math_sim_driver.h"
#include "plugin_manager.h"
#include "simulation_engine.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
    using Bess::UUID;
    namespace ECS = Bess::Core::Canvas::ECS;
    using namespace Bess::SimEngine;
    using namespace Bess::SimEngine::Drivers::Digital;

    std::shared_ptr<DigCompDef> makeDigitalDef(const std::string &name,
                                               size_t inCount = 1,
                                               size_t outCount = 1) {
        auto def = std::make_shared<DigCompDef>();
        def->setName(name);
        def->setInputSlotsInfo(
            {SlotsGroupType::input, false, inCount, {}, {}});
        def->setOutputSlotsInfo(
            {SlotsGroupType::output, false, outCount, {}, {}});
        def->setSimFn(
            [](const std::shared_ptr<DigCompSimData> &data) { return data; });
        return def;
    }

    class SceneSimSyncTest : public testing::Test {
      protected:
        void SetUp() override {
            auto &app = Bess::GAppContext::getInstance();
            if (!app.hasSubSystem<Bess::EventSystem::EventDispatcher>()) {
                app.addSubSystem<Bess::EventSystem::EventDispatcher>()
                    ->onInit();
            }
            if (app.hasSubSystem<Bess::ProjectSession>()) {
                app.getSubSystem<Bess::ProjectSession>()->onDestroy();
                app.removeSubSystem<Bess::ProjectSession>();
            }

            session = app.addSubSystem<Bess::ProjectSession>();
            session->onInit();

            scene = std::make_shared<Bess::Core::Canvas::ComponentsScene>();
            scene->init();
            session->scenes().registerScene(scene);
            session->scenes().setActiveSceneId(scene->getSceneId());

            txn = session->getSubSystem<Bess::ProjectTx>();
            ASSERT_NE(txn, nullptr);
        }

        void TearDown() override {
            scene.reset();
            txn.reset();
            if (session) {
                session->onDestroy();
                session.reset();
            }

            auto &app = Bess::GAppContext::getInstance();
            if (app.hasSubSystem<Bess::ProjectSession>()) {
                app.removeSubSystem<Bess::ProjectSession>();
            }
            if (app.hasSubSystem<Bess::EventSystem::EventDispatcher>()) {
                app.getSubSystem<Bess::EventSystem::EventDispatcher>()->clear();
            }
        }

        std::shared_ptr<Bess::ProjectSession> session;
        std::shared_ptr<Bess::ProjectTx> txn;
        std::shared_ptr<Bess::Core::Canvas::ComponentsScene> scene;
    };
} // namespace

TEST_F(SceneSimSyncTest, AddComponentWithIdPreservesUuidAndRejectsDuplicates) {
    auto &sim = session->sim();
    const uint64_t initialRev = sim.getLiveRevision();

    const UUID fixedId{};
    auto def = makeDigitalDef("FixedIdGate", 2, 1);

    ASSERT_TRUE(sim.addComponentWithId(fixedId, def));
    EXPECT_GT(sim.getLiveRevision(), initialRev);
    EXPECT_NE(sim.getComponentDefinition(fixedId), nullptr);

    const uint64_t afterAddRev = sim.getLiveRevision();
    EXPECT_FALSE(sim.addComponentWithId(fixedId, def));
    EXPECT_EQ(sim.getLiveRevision(), afterAddRev);

    sim.deleteComponent(fixedId);
    EXPECT_GT(sim.getLiveRevision(), afterAddRev);
    EXPECT_EQ(sim.getComponentDefinition(fixedId), nullptr);
}

TEST_F(SceneSimSyncTest, SimSyncSystemSkipsUnchangedRevisionAndUpdatesCache) {
    auto &sim = session->sim();
    auto &reg = scene->getSceneState()->getRegistry();

    auto def = makeDigitalDef("SyncGate", 1, 1);
    const UUID simId = sim.addComponent(def);
    ASSERT_NE(simId, UUID::null);

    const entt::entity nodeEnt = reg.create();
    reg.emplace<ECS::Comps::Id>(nodeEnt);
    reg.emplace<ECS::Comps::SimEngineHandle>(nodeEnt, simId, UUID::null, def);

    const entt::entity inPortEnt = reg.create();
    reg.emplace<ECS::Comps::Id>(inPortEnt);
    reg.emplace<ECS::Comps::Port>(
        inPortEnt, PortDirection::input, SignalKind::digital, simId, 0);

    ECS::Systems::SimSyncSystem syncSys;
    EXPECT_TRUE(syncSys.sync(reg, sim));
    ASSERT_TRUE(reg.all_of<ECS::Comps::PortStateCache>(inPortEnt));
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(inPortEnt).state.getLogicState(),
              LogicState::low);

    // No simulation change -> fast-path skip.
    EXPECT_FALSE(syncSys.sync(reg, sim));

    // Mutate port state -> revision bumps and next sync refreshes cache.
    sim.setInputPortState(simId, 0, LogicState::high);
    EXPECT_TRUE(syncSys.sync(reg, sim));
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(inPortEnt).state.getLogicState(),
              LogicState::high);

    // Explicit invalidate forces a refresh even without a new revision.
    syncSys.invalidate();
    EXPECT_TRUE(syncSys.sync(reg, sim));
}

TEST_F(SceneSimSyncTest, ProjectTxAddCompUndoRedoSyncsSimEngineAndDef) {
    auto &sim = session->sim();
    auto &reg = scene->getSceneState()->getRegistry();

    auto def = makeDigitalDef("TxAddGate", 1, 1);
    const UUID simId = sim.addComponent(def);
    ASSERT_NE(simId, UUID::null);

    auto ctx = txn->begin(scene->getSceneId());
    ctx.recordSimOp(Bess::SimTxnOp{
        .type = Bess::SimOpType::addComp,
        .compId = simId,
        .def = def->clone(),
    });

    const entt::entity ent = reg.create();
    const UUID entId = reg.emplace<ECS::Comps::Id>(ent).id;
    auto cId = ctx.initChange<ECS::Comps::Id>(entId, Bess::ChangeType::create);
    auto cHandle = ctx.initChange<ECS::Comps::SimEngineHandle>(
        entId, Bess::ChangeType::create);
    auto &handle =
        reg.emplace<ECS::Comps::SimEngineHandle>(ent, simId, UUID::null, def);
    cId.valPtr = reg.try_get<ECS::Comps::Id>(ent);
    cHandle.valPtr = &handle;
    ctx.submitChange(cId);
    ctx.submitChange(cHandle);
    txn->end(ctx);

    ASSERT_NE(sim.getComponentDefinition(simId), nullptr);

    txn->undo();
    EXPECT_EQ(sim.getComponentDefinition(simId), nullptr);
    EXPECT_EQ(reg.view<ECS::Comps::Id>().size(), 0u);

    txn->redo();
    EXPECT_NE(sim.getComponentDefinition(simId), nullptr);
    ASSERT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 1u);
    for (const auto e : reg.view<ECS::Comps::SimEngineHandle>()) {
        const auto &restored = reg.get<ECS::Comps::SimEngineHandle>(e);
        EXPECT_EQ(restored.simId, simId);
        EXPECT_NE(restored.def, nullptr);
    }
}

TEST_F(SceneSimSyncTest, ProjectTxRemoveWithConnectionUndoRedoRestoresAll) {
    auto &sim = session->sim();
    auto &reg = scene->getSceneState()->getRegistry();

    auto srcDef = makeDigitalDef("SrcGate", 1, 1);
    auto dstDef = makeDigitalDef("DstGate", 1, 1);
    const UUID srcSimId = sim.addComponent(srcDef);
    const UUID dstSimId = sim.addComponent(dstDef);
    ASSERT_NE(srcSimId, UUID::null);
    ASSERT_NE(dstSimId, UUID::null);

    const PortRef srcPort{srcSimId, PortDirection::output, SignalKind::digital, 0};
    const PortRef dstPort{dstSimId, PortDirection::input, SignalKind::digital, 0};
    ASSERT_TRUE(sim.connectPorts(srcPort, dstPort, true));

    const entt::entity dstEnt = reg.create();
    const UUID dstEntId = reg.emplace<ECS::Comps::Id>(dstEnt).id;
    reg.emplace<ECS::Comps::SimEngineHandle>(
        dstEnt, dstSimId, UUID::null, dstDef);

    auto ctx = txn->begin(scene->getSceneId());
    ctx.recordSimOp(Bess::SimTxnOp{
        .type = Bess::SimOpType::deleteConnection,
        .src = srcPort,
        .dst = dstPort,
    });
    ctx.recordSimOp(Bess::SimTxnOp{
        .type = Bess::SimOpType::removeComp,
        .compId = dstSimId,
        .def = dstDef->clone(),
    });

    auto cHandle = ctx.initChange<ECS::Comps::SimEngineHandle>(
        dstEntId, Bess::ChangeType::remove);
    ctx.submitChange(cHandle);
    reg.remove<ECS::Comps::SimEngineHandle>(dstEnt);

    auto cId = ctx.initChange<ECS::Comps::Id>(dstEntId, Bess::ChangeType::remove);
    ctx.submitChange(cId);
    reg.remove<ECS::Comps::Id>(dstEnt);
    reg.destroy(dstEnt);

    sim.deleteComponent(dstSimId);
    txn->end(ctx);

    EXPECT_EQ(sim.getComponentDefinition(dstSimId), nullptr);
    EXPECT_TRUE(sim.getConnections(srcSimId).outputs.at(0).empty());

    // Undo restores dstSimId, reconnects src->dst, restores ECS entity, and
    // rehydrates SimEngineHandle::def.
    txn->undo();
    EXPECT_NE(sim.getComponentDefinition(dstSimId), nullptr);
    ASSERT_EQ(sim.getConnections(srcSimId).outputs.at(0).size(), 1u);
    EXPECT_EQ(sim.getConnections(srcSimId).outputs.at(0).at(0).first, dstSimId);
    ASSERT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 1u);
    for (const auto e : reg.view<ECS::Comps::SimEngineHandle>()) {
        const auto &restored = reg.get<ECS::Comps::SimEngineHandle>(e);
        EXPECT_EQ(restored.simId, dstSimId);
        EXPECT_NE(restored.def, nullptr);
    }

    // Redo removes them cleanly again.
    txn->redo();
    EXPECT_EQ(sim.getComponentDefinition(dstSimId), nullptr);
    EXPECT_TRUE(sim.getConnections(srcSimId).outputs.at(0).empty());
    EXPECT_EQ(reg.view<ECS::Comps::Id>().size(), 0u);
}

TEST_F(SceneSimSyncTest, PortCountChangeQueueDrainsSafely) {
    ECS::Systems::SimSyncSystem syncSys;
    const UUID compId{};
    syncSys.enqueuePortCountChange(
        {compId, PortDirection::input, SignalKind::digital, 4});

    std::vector<ECS::Systems::PortCountChangeEvent> drained;
    syncSys.drainPortCountChanges(drained);
    ASSERT_EQ(drained.size(), 1u);
    EXPECT_EQ(drained[0].compId, compId);
    EXPECT_EQ(drained[0].newCount, 4);

    drained.clear();
    syncSys.drainPortCountChanges(drained);
    EXPECT_TRUE(drained.empty());
}

namespace {
    struct TestCustomMetaComp {
        int value = 0;
    };
} // namespace

namespace Bess::Core::Utils {
    REFLECT_BYTES(TestCustomMetaComp, value)
}

TEST_F(SceneSimSyncTest, SceneStateEntityIndexTracksLifecycleAndUndoRedo) {
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    const entt::entity ent = reg.create();
    const UUID id = reg.emplace<ECS::Comps::Id>(ent).id;
    EXPECT_EQ(state.findEntity(id), ent);
    EXPECT_EQ(state.getEntityIndex().size(), 1u);

    // Rewriting Id bytes in-place + reindexEntity replaces old key cleanly.
    const UUID replacement{};
    reg.get<ECS::Comps::Id>(ent).id = replacement;
    state.reindexEntity(ent);
    EXPECT_EQ(state.findEntity(id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(replacement), ent);
    EXPECT_EQ(state.getEntityIndex().size(), 1u);

    // Destroy clears index automatically.
    reg.destroy(ent);
    EXPECT_EQ(state.findEntity(replacement), entt::entity{entt::null});
    EXPECT_TRUE(state.getEntityIndex().empty());

    // Undo/redo of remove preserves exact index entry with zero temp UUID leaks.
    const entt::entity ent2 = reg.create();
    const UUID id2 = reg.emplace<ECS::Comps::Id>(ent2).id;
    EXPECT_EQ(state.findEntity(id2), ent2);

    auto ctx = txn->begin(scene->getSceneId());
    ASSERT_TRUE(ctx.captureRemoveByTId(
        ECS::Comps::getId<ECS::Comps::Id>(), id2, reg, ent2));
    reg.destroy(ent2);
    txn->end(ctx);
    EXPECT_EQ(state.findEntity(id2), entt::entity{entt::null});
    EXPECT_TRUE(state.getEntityIndex().empty());

    txn->undo();
    const entt::entity restored = state.findEntity(id2);
    ASSERT_NE(restored, entt::entity{entt::null});
    EXPECT_TRUE(reg.valid(restored));
    EXPECT_EQ(reg.get<ECS::Comps::Id>(restored).id, id2);
    EXPECT_EQ(state.getEntityIndex().size(), 1u);
}

TEST_F(SceneSimSyncTest,
       ComponentMetaRegistryDrivesDeleteAndUndoForCustomComponents) {
    ECS::Comps::registerBuiltinComponents();

    const auto *transformMeta = ECS::Comps::getMetaByName("core.Transform");
    ASSERT_NE(transformMeta, nullptr);
    EXPECT_TRUE(transformMeta->serializable);
    EXPECT_EQ(ECS::Comps::getMetaByTId(transformMeta->id), transformMeta);

    const auto *cacheMeta = ECS::Comps::getMetaByName("core.PortStateCache");
    ASSERT_NE(cacheMeta, nullptr);
    EXPECT_FALSE(cacheMeta->serializable);

    const uint32_t customTid =
        ECS::Comps::registerComponent<TestCustomMetaComp>("test.CustomMeta");
    ASSERT_NE(ECS::Comps::getMetaByName("test.CustomMeta"), nullptr);
    EXPECT_EQ(ECS::Comps::getMetaByTId(customTid)->id, customTid);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const entt::entity ent = reg.create();
    const UUID id = reg.emplace<ECS::Comps::Id>(ent).id;
    reg.emplace<ECS::Comps::Selected>(ent);
    reg.emplace<TestCustomMetaComp>(ent, 42);

    Bess::Core::ActionSystem::ActionSubSystem actions;
    actions.onInit();

    Bess::Core::ActionSystem::ActionExecCtx execCtx;
    execCtx.projCtx.projSession = session;
    execCtx.sceneCtx.state = &state;
    execCtx.sceneCtx.sceneId = scene->getSceneId();

    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));
    EXPECT_EQ(state.findEntity(id), entt::entity{entt::null});
    EXPECT_EQ(reg.view<ECS::Comps::Id>().size(), 0u);

    txn->undo();
    const entt::entity restored = state.findEntity(id);
    ASSERT_NE(restored, entt::entity{entt::null});
    ASSERT_TRUE(reg.all_of<TestCustomMetaComp>(restored));
    EXPECT_EQ(reg.get<TestCustomMetaComp>(restored).value, 42);

    txn->redo();
    EXPECT_EQ(state.findEntity(id), entt::entity{entt::null});
    EXPECT_EQ(reg.view<ECS::Comps::Id>().size(), 0u);
}

namespace {
    struct TestGateEntities {
        UUID simId = UUID::null;
        UUID gateId = UUID::null;
        UUID inPortId = UUID::null;
        UUID outPortId = UUID::null;
    };

    TestGateEntities createTestGate(Bess::Core::Canvas::ISceneState &state,
                                    SimulationEngine &sim,
                                    const std::string &name,
                                    const glm::vec3 &pos) {
        TestGateEntities out;
        auto def = makeDigitalDef(name, 1, 1);
        out.simId = sim.addComponent(def);
        EXPECT_NE(out.simId, UUID::null);

        auto &reg = state.getRegistry();
        const entt::entity gateEnt = reg.create();
        out.gateId = reg.emplace<ECS::Comps::Id>(gateEnt).id;
        reg.emplace<ECS::Comps::Transform>(
            gateEnt, glm::vec2(100.f, 60.f), pos);
        reg.emplace<ECS::Comps::Label>(gateEnt, name);
        reg.emplace<ECS::Comps::SimEngineHandle>(
            gateEnt, out.simId, UUID::null, def);
        auto &children = reg.emplace<ECS::Comps::Children>(gateEnt).children;

        const entt::entity inEnt = reg.create();
        out.inPortId = reg.emplace<ECS::Comps::Id>(inEnt).id;
        reg.emplace<ECS::Comps::Transform>(
            inEnt, glm::vec2(4.f, 4.f), glm::vec3(-45.f, 0.f, 0.001f));
        reg.emplace<ECS::Comps::Parent>(inEnt, out.gateId, gateEnt);
        reg.emplace<ECS::Comps::Port>(
            inEnt, PortDirection::input, SignalKind::digital, out.simId, 0);
        reg.emplace<ECS::Comps::PortConnections>(inEnt);
        children.insert(out.inPortId);

        const entt::entity outEnt = reg.create();
        out.outPortId = reg.emplace<ECS::Comps::Id>(outEnt).id;
        reg.emplace<ECS::Comps::Transform>(
            outEnt, glm::vec2(4.f, 4.f), glm::vec3(45.f, 0.f, 0.001f));
        reg.emplace<ECS::Comps::Parent>(outEnt, out.gateId, gateEnt);
        reg.emplace<ECS::Comps::Port>(
            outEnt, PortDirection::output, SignalKind::digital, out.simId, 0);
        reg.emplace<ECS::Comps::PortConnections>(outEnt);
        children.insert(out.outPortId);

        return out;
    }
} // namespace

TEST_F(SceneSimSyncTest,
       ConnectPortEntitiesNormalizesDirectionRejectsDuplicatesAndUndoRedoes) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "ConnSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "ConnDst", {220.f, 0.f, 0.f});

    // Same-direction connection must be rejected.
    EXPECT_FALSE(
        Conn::canConnectPortEntities(state, sim, gateA.outPortId, gateB.outPortId)
            .first);
    EXPECT_EQ(Conn::connectPortEntities(
                  *session, scene->getSceneId(), gateA.outPortId, gateB.outPortId),
              UUID::null);

    // Reverse click order (input -> output) must normalize to output -> input.
    const UUID connId = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateB.inPortId, gateA.outPortId);
    ASSERT_NE(connId, UUID::null);

    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_NE(connEnt, entt::entity{entt::null});
    const auto &connComp = reg.get<ECS::Comps::Connection>(connEnt);
    EXPECT_EQ(connComp.startPortId, gateA.outPortId);
    EXPECT_EQ(connComp.endPortId, gateB.inPortId);

    const auto &srcPC =
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId));
    const auto &dstPC =
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateB.inPortId));
    EXPECT_TRUE(srcPC.connections.contains(connId));
    EXPECT_TRUE(dstPC.connections.contains(connId));
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);
    EXPECT_EQ(sim.getConnections(gateA.simId).outputs.at(0).at(0).first,
              gateB.simId);

    // Duplicate edge must be rejected.
    EXPECT_FALSE(
        Conn::canConnectPortEntities(state, sim, gateA.outPortId, gateB.inPortId)
            .first);

    // Undo removes wire, clears adjacency, and disconnects SimulationEngine.
    txn->undo();
    EXPECT_EQ(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.empty());
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateB.inPortId))
            .connections.empty());
    EXPECT_TRUE(sim.getConnections(gateA.simId).outputs.at(0).empty());

    // Redo restores wire, adjacency, and SimulationEngine edge.
    txn->redo();
    ASSERT_NE(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.contains(connId));
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateB.inPortId))
            .connections.contains(connId));
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);
}

TEST_F(SceneSimSyncTest, DeleteSelectedConnectionAndGateCascadeUndoRedo) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "CascadeSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "CascadeDst", {220.f, 0.f, 0.f});

    const UUID connId = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(connId, UUID::null);

    Bess::Core::ActionSystem::ActionSubSystem actions;
    actions.onInit();
    Bess::Core::ActionSystem::ActionExecCtx execCtx;
    execCtx.projCtx.projSession = session;
    execCtx.sceneCtx.state = &state;
    execCtx.sceneCtx.sceneId = scene->getSceneId();

    // 1) Delete only the wire entity.
    reg.emplace_or_replace<ECS::Comps::Selected>(state.findEntity(connId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));
    EXPECT_EQ(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(gateA.gateId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(gateB.gateId), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.empty());
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateB.inPortId))
            .connections.empty());
    EXPECT_TRUE(sim.getConnections(gateA.simId).outputs.at(0).empty());

    txn->undo();
    ASSERT_NE(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.contains(connId));
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);

    txn->redo();
    EXPECT_EQ(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_TRUE(sim.getConnections(gateA.simId).outputs.at(0).empty());

    txn->undo();
    ASSERT_NE(state.findEntity(connId), entt::entity{entt::null});
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);

    // 2) Delete gateB -> cascades to its ports and the attached wire.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace_or_replace<ECS::Comps::Selected>(state.findEntity(gateB.gateId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));
    EXPECT_EQ(state.findEntity(gateB.gateId), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(gateB.inPortId), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_EQ(sim.getComponentDefinition(gateB.simId), nullptr);
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.empty());
    EXPECT_TRUE(sim.getConnections(gateA.simId).outputs.at(0).empty());

    // Undo restores gateB, its ports, the wire, adjacency, and sim wiring.
    txn->undo();
    EXPECT_NE(state.findEntity(gateB.gateId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(gateB.inPortId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(connId), entt::entity{entt::null});
    EXPECT_NE(sim.getComponentDefinition(gateB.simId), nullptr);
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateA.outPortId))
            .connections.contains(connId));
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortConnections>(state.findEntity(gateB.inPortId))
            .connections.contains(connId));
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);
}

TEST_F(SceneSimSyncTest, WireRouterForwardBackwardLoopAndBezier) {
    namespace Conn = Bess::Core::Canvas::Connections;
    std::vector<glm::vec2> pts;

    // Forward Z-route through midpoint X.
    Conn::WireRouteInput fwd;
    fwd.startPos = {0.f, 0.f};
    fwd.endPos = {200.f, 80.f};
    fwd.mode = ECS::Comps::WireRouteMode::orthogonal;
    Conn::computeWireRoute(fwd, pts);
    ASSERT_EQ(pts.size(), 4u);
    EXPECT_FLOAT_EQ(pts[1].x, 100.f);
    EXPECT_FLOAT_EQ(pts[2].x, 100.f);
    EXPECT_EQ(pts.front(), fwd.startPos);
    EXPECT_EQ(pts.back(), fwd.endPos);

    // Backward route must loop outside gate Y bounds.
    Conn::WireRouteInput back;
    back.startPos = {45.f, 0.f};
    back.endPos = {-45.f, 0.f};
    back.startParentPos = {0.f, 0.f};
    back.startParentSize = {100.f, 60.f};
    back.endParentPos = {0.f, 0.f};
    back.endParentSize = {100.f, 60.f};
    back.hasStartBounds = true;
    back.hasEndBounds = true;
    back.mode = ECS::Comps::WireRouteMode::orthogonal;
    Conn::computeWireRoute(back, pts);
    ASSERT_GE(pts.size(), 4u);
    bool corridorOutside = false;
    for (const auto &p : pts) {
        if (std::abs(p.y) >= 30.f + 19.f) {
            corridorOutside = true;
            break;
        }
    }
    EXPECT_TRUE(corridorOutside);

    // Bezier emits 4 control points.
    Conn::WireRouteInput bez = fwd;
    bez.mode = ECS::Comps::WireRouteMode::bezier;
    Conn::computeWireRoute(bez, pts);
    ASSERT_EQ(pts.size(), 4u);
    EXPECT_EQ(pts.front(), fwd.startPos);
    EXPECT_EQ(pts.back(), fwd.endPos);
}

TEST_F(SceneSimSyncTest, WireHeadInteriorTailSegmentDragAddsSegments) {
    namespace Conn = Bess::Core::Canvas::Connections;
    using Ori = ECS::Comps::WireSegOrientation;

    auto assertOrthogonal = [](const std::vector<glm::vec2> &pts,
                               const glm::vec2 &start,
                               const glm::vec2 &end) {
        ASSERT_GE(pts.size(), 2u);
        EXPECT_NEAR(pts.front().x, start.x, 1e-3f);
        EXPECT_NEAR(pts.front().y, start.y, 1e-3f);
        EXPECT_NEAR(pts.back().x, end.x, 1e-3f);
        EXPECT_NEAR(pts.back().y, end.y, 1e-3f);
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            const glm::vec2 d = pts[i + 1] - pts[i];
            const bool axisAligned =
                std::abs(d.x) < 1e-3f || std::abs(d.y) < 1e-3f;
            EXPECT_TRUE(axisAligned)
                << "Segment " << i << " not orthogonal: dx=" << d.x
                << " dy=" << d.y;
        }
    };

    const glm::vec2 start{0.f, 0.f};
    const glm::vec2 end{200.f, 80.f};

    // 1) Initial forward Z-route has 3 draggable orthogonal segments (0, 1, 2).
    Conn::WireRouteInput baseIn;
    baseIn.startPos = start;
    baseIn.endPos = end;
    baseIn.mode = ECS::Comps::WireRouteMode::orthogonal;
    std::vector<glm::vec2> pts;
    Conn::computeWireRoute(baseIn, pts);
    ASSERT_EQ(pts.size(), 4u);

    bool isVertical = false;
    ASSERT_TRUE(
        Conn::getWireSegmentOrientation(pts, baseIn.mode, 0, isVertical));
    EXPECT_FALSE(isVertical);
    ASSERT_TRUE(
        Conn::getWireSegmentOrientation(pts, baseIn.mode, 1, isVertical));
    EXPECT_TRUE(isVertical);
    ASSERT_TRUE(
        Conn::getWireSegmentOrientation(pts, baseIn.mode, 2, isVertical));
    EXPECT_FALSE(isVertical);
    EXPECT_FALSE(
        Conn::getWireSegmentOrientation(
            pts, ECS::Comps::WireRouteMode::bezier, 1, isVertical));

    // 2) Dragging HEAD (segIdx = 0) adds 2 segments preserving a horizontal
    // exit stub from the gate port.
    ECS::Comps::Connection headConn;
    const auto headPrep =
        Conn::prepareWireSegmentDrag(headConn, pts, 0, false);
    ASSERT_TRUE(headPrep.valid);
    EXPECT_EQ(headPrep.insertedAtFront, 2u);
    EXPECT_EQ(headPrep.activeSegIdx, 2u);
    EXPECT_FALSE(headPrep.isVerticalSeg);
    EXPECT_TRUE(headConn.hasCustomSegments);
    ASSERT_EQ(headConn.segments.size(), 4u);

    Conn::applyWireSegmentDragDelta(
        headConn, headPrep.activeSegIdx, 30.f, 0.f, 0.f, false);
    Conn::WireRouteInput customIn = baseIn;
    customIn.hasCustomSegments = true;
    customIn.segments = headConn.segments;
    Conn::computeWireRoute(customIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, start, end);
    EXPECT_GT(pts[1].x, start.x + 15.f);
    EXPECT_FLOAT_EQ(pts[1].y, start.y);
    EXPECT_FLOAT_EQ(pts[2].y, 30.f);
    EXPECT_FLOAT_EQ(pts[3].y, 30.f);

    // 3) Dragging TAIL (segIdx = 2) adds 2 segments preserving a horizontal
    // entry stub into the destination port.
    Conn::computeWireRoute(baseIn, pts);
    ECS::Comps::Connection tailConn;
    const auto tailPrep =
        Conn::prepareWireSegmentDrag(tailConn, pts, 2, false);
    ASSERT_TRUE(tailPrep.valid);
    EXPECT_EQ(tailPrep.insertedAtFront, 0u);
    EXPECT_EQ(tailPrep.activeSegIdx, 2u);
    EXPECT_FALSE(tailPrep.isVerticalSeg);
    ASSERT_EQ(tailConn.segments.size(), 4u);

    const float initTailPrev = tailConn.segments[tailPrep.activeSegIdx - 1].delta;
    Conn::applyWireSegmentDragDelta(
        tailConn, tailPrep.activeSegIdx, -25.f, initTailPrev, 0.f, false);
    customIn.segments = tailConn.segments;
    Conn::computeWireRoute(customIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, start, end);
    EXPECT_FLOAT_EQ(pts[2].y, 55.f);
    EXPECT_FLOAT_EQ(pts[3].y, 55.f);
    EXPECT_LT(pts[4].x, end.x - 15.f);
    EXPECT_FLOAT_EQ(pts[4].y, end.y);

    // 4) Dragging a straight 2-point horizontal wire materializes a clean
    // U-detour keeping stubs on both ends.
    Conn::WireRouteInput straightIn;
    straightIn.startPos = {0.f, 50.f};
    straightIn.endPos = {160.f, 50.f};
    straightIn.mode = ECS::Comps::WireRouteMode::orthogonal;
    Conn::computeWireRoute(straightIn, pts);
    ASSERT_EQ(pts.size(), 2u);

    ECS::Comps::Connection straightConn;
    const auto straightPrep =
        Conn::prepareWireSegmentDrag(straightConn, pts, 0, false);
    ASSERT_TRUE(straightPrep.valid);
    EXPECT_EQ(straightPrep.activeSegIdx, 2u);
    EXPECT_FALSE(straightPrep.isVerticalSeg);
    Conn::applyWireSegmentDragDelta(
        straightConn, straightPrep.activeSegIdx, -30.f, 0.f, 0.f, false);
    straightIn.hasCustomSegments = true;
    straightIn.segments = straightConn.segments;
    Conn::computeWireRoute(straightIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, straightIn.startPos, straightIn.endPos);
    EXPECT_FLOAT_EQ(pts[2].y, 20.f);
    EXPECT_FLOAT_EQ(pts[3].y, 20.f);
    EXPECT_EQ(straightConn.segments[0].orientation, Ori::horizontal);
}

TEST_F(SceneSimSyncTest, ToggleWireRouteActionUndoRedo) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "ToggleSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "ToggleDst", {220.f, 0.f, 0.f});
    const UUID connId = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(connId, UUID::null);

    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_NE(connEnt, entt::entity{entt::null});
    reg.emplace_or_replace<ECS::Comps::Selected>(connEnt);
    auto &connComp = reg.get<ECS::Comps::Connection>(connEnt);
    connComp.hasCustomSegments = true;
    connComp.segments = {
        {ECS::Comps::WireSegOrientation::horizontal, 90.f},
        {ECS::Comps::WireSegOrientation::vertical, 20.f},
    };

    Bess::Core::ActionSystem::ActionSubSystem actions;
    actions.onInit();
    Bess::Core::ActionSystem::ActionExecCtx execCtx;
    execCtx.projCtx.projSession = session;
    execCtx.sceneCtx.state = &state;
    execCtx.sceneCtx.sceneId = scene->getSceneId();

    ASSERT_TRUE(actions.executeAction("scene.toggle_wire_route", execCtx));
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(connEnt).routeMode,
              ECS::Comps::WireRouteMode::bezier);
    EXPECT_FALSE(reg.get<ECS::Comps::Connection>(connEnt).hasCustomSegments);
    EXPECT_TRUE(reg.get<ECS::Comps::Connection>(connEnt).segments.empty());

    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(connEnt).routeMode,
              ECS::Comps::WireRouteMode::orthogonal);
    EXPECT_TRUE(reg.get<ECS::Comps::Connection>(connEnt).hasCustomSegments);
    ASSERT_EQ(reg.get<ECS::Comps::Connection>(connEnt).segments.size(), 2u);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Connection>(connEnt).segments[0].delta,
                    90.f);

    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(connEnt).routeMode,
              ECS::Comps::WireRouteMode::bezier);
    EXPECT_FALSE(reg.get<ECS::Comps::Connection>(connEnt).hasCustomSegments);
    EXPECT_TRUE(reg.get<ECS::Comps::Connection>(connEnt).segments.empty());
}

TEST_F(SceneSimSyncTest, ConnectionJointCreateBranchNestedAndUndoRedo) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA = createTestGate(state, sim, "SrcA", {0.f, 0.f, 0.f});
    const auto gateB = createTestGate(state, sim, "DstB", {240.f, 0.f, 0.f});
    const auto gateC =
        createTestGate(state, sim, "DstC", {240.f, 120.f, 0.f});
    const auto gateD =
        createTestGate(state, sim, "DstD", {240.f, 240.f, 0.f});

    // Base Wire 1: gateA -> gateB.
    const UUID wire1Id = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(wire1Id, UUID::null);
    const entt::entity wire1Ent = state.findEntity(wire1Id);
    ASSERT_TRUE(Conn::ensureConnectionRoute(state, reg, wire1Ent));

    // Only input ports can tap off a wire.
    EXPECT_FALSE(Conn::canConnectPortToConnection(
                     state, sim, gateA.outPortId, wire1Id)
                     .first);
    EXPECT_TRUE(Conn::canConnectPortToConnection(
                    state, sim, gateC.inPortId, wire1Id)
                    .first);

    // 1) Create Joint 1 + branch Wire 2 (gateC) atomically.
    const auto [joint1Id, wire2Id] = Conn::createJointAndConnect(
        *session, scene->getSceneId(), wire1Id, 0, 0.5f, gateC.inPortId);
    ASSERT_NE(joint1Id, UUID::null);
    ASSERT_NE(wire2Id, UUID::null);

    const entt::entity joint1Ent = state.findEntity(joint1Id);
    const entt::entity wire2Ent = state.findEntity(wire2Id);
    ASSERT_NE(joint1Ent, entt::entity{entt::null});
    ASSERT_NE(wire2Ent, entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::Connection>(wire1Ent).joints.contains(joint1Id));
    EXPECT_TRUE(reg.get<ECS::Comps::ConnectionJoint>(joint1Ent)
                    .branchConnections.contains(wire2Id));
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(wire2Ent).sourcePortId,
              gateA.outPortId);
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 2u);

    // Duplicate logical connection to gateC (even via Joint 1) is rejected.
    EXPECT_FALSE(Conn::canConnectEndpoints(
                     state, sim, joint1Id, gateC.inPortId)
                     .first);

    // 2) Nested Joint 2 on branch Wire 2 -> branch Wire 3 (gateD).
    ASSERT_TRUE(Conn::ensureConnectionRoute(state, reg, wire2Ent));
    const auto [joint2Id, wire3Id] = Conn::createJointAndConnect(
        *session, scene->getSceneId(), wire2Id, 0, 0.5f, gateD.inPortId);
    ASSERT_NE(joint2Id, UUID::null);
    ASSERT_NE(wire3Id, UUID::null);
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 3u);

    // Nested joint world position evaluates cleanly without cycle/crash.
    const entt::entity joint2Ent = state.findEntity(joint2Id);
    const glm::vec3 j2Pos = Conn::getJointWorldPos(state, reg, joint2Ent);
    EXPECT_TRUE(std::isfinite(j2Pos.x) && std::isfinite(j2Pos.y));

    // 3) Deleting Joint 1 cascades to Wire 2, Joint 2, and Wire 3, while
    // keeping Wire 1 intact and detaching Joint 1 from Wire 1.
    Bess::Core::ActionSystem::ActionSubSystem actions;
    actions.onInit();
    Bess::Core::ActionSystem::ActionExecCtx execCtx;
    execCtx.projCtx.projSession = session;
    execCtx.sceneCtx.state = &state;
    execCtx.sceneCtx.sceneId = scene->getSceneId();

    reg.clear<ECS::Comps::Selected>();
    reg.emplace_or_replace<ECS::Comps::Selected>(joint1Ent);
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));

    EXPECT_NE(state.findEntity(wire1Id), entt::entity{entt::null});
    EXPECT_TRUE(reg.get<ECS::Comps::Connection>(wire1Ent).joints.empty());
    EXPECT_EQ(state.findEntity(joint1Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(wire2Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(joint2Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(wire3Id), entt::entity{entt::null});
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);

    // 4) Undo restores Joint 1, Wire 2, Joint 2, Wire 3, and all 3 sim edges.
    txn->undo();
    EXPECT_NE(state.findEntity(joint1Id), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(wire2Id), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(joint2Id), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(wire3Id), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::Connection>(wire1Ent).joints.contains(joint1Id));
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 3u);

    // 5) Redo removes them again cleanly.
    txn->redo();
    EXPECT_EQ(state.findEntity(joint1Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(wire2Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(joint2Id), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(wire3Id), entt::entity{entt::null});
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 1u);
}

TEST_F(SceneSimSyncTest, FindPortAtWorldPosSnapExcludeAndPreference) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA = createTestGate(state, sim, "HitA", {0.f, 0.f, 0.f});
    const auto gateB = createTestGate(state, sim, "HitB", {200.f, 0.f, 0.f});

    const entt::entity outAEnt = state.findEntity(gateA.outPortId);
    const entt::entity inBEnt = state.findEntity(gateB.inPortId);
    ASSERT_NE(outAEnt, entt::entity{entt::null});
    ASSERT_NE(inBEnt, entt::entity{entt::null});

    const glm::vec3 outAPos3 = Conn::getEntityWorldPos(state, reg, outAEnt);
    const glm::vec2 outAPos{outAPos3.x, outAPos3.y};
    const glm::vec3 inBPos3 = Conn::getEntityWorldPos(state, reg, inBEnt);
    const glm::vec2 inBPos{inBPos3.x, inBPos3.y};

    // 1) Exact hit returns the port entity.
    EXPECT_EQ(
        Conn::findPortAtWorldPos(state, reg, outAPos, UUID::null, 5.f),
        outAEnt);

    // 2) Within snap radius returns closest port; outside radius returns null.
    EXPECT_EQ(Conn::findPortAtWorldPos(
                  state, reg, outAPos + glm::vec2(6.f, 0.f), UUID::null, 8.f),
              outAEnt);
    EXPECT_EQ(Conn::findPortAtWorldPos(
                  state, reg, outAPos + glm::vec2(12.f, 0.f), UUID::null, 8.f),
              entt::entity{entt::null});

    // 3) Excluding a port skips it even at distance 0.
    EXPECT_EQ(
        Conn::findPortAtWorldPos(state, reg, outAPos, gateA.outPortId, 8.f),
        entt::entity{entt::null});

    // 4) Non-port entities (gate body center, connection entity) are ignored.
    const UUID connId = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(connId, UUID::null);
    EXPECT_EQ(Conn::findPortAtWorldPos(
                  state, reg, glm::vec2(0.f, 0.f), UUID::null, 5.f),
              entt::entity{entt::null});

    // 5) Overlapping opposite-direction ports: preferredDir selects the
    // matching direction even if the non-preferred port is slightly closer.
    const auto gateOverlap = createTestGate(
        state, sim, "HitOverlap", {outAPos.x - (inBPos.x - 200.f) + 2.f, 0.f, 0.f});
    const entt::entity overlapInEnt = state.findEntity(gateOverlap.inPortId);
    ASSERT_NE(overlapInEnt, entt::entity{entt::null});
    const glm::vec3 overlapInPos3 =
        Conn::getEntityWorldPos(state, reg, overlapInEnt);
    const glm::vec2 overlapInPos{overlapInPos3.x, overlapInPos3.y};
    ASSERT_LE(glm::length(overlapInPos - outAPos), 5.f);

    // Query right on top of outA (output): without preference -> outA.
    EXPECT_EQ(
        Conn::findPortAtWorldPos(state, reg, outAPos, UUID::null, 8.f),
        outAEnt);
    // With preference for input -> overlapInEnt wins inside hitRadius.
    EXPECT_EQ(
        Conn::findPortAtWorldPos(state,
                                   reg,
                                   outAPos,
                                   UUID::null,
                                   8.f,
                                   ::Bess::SimEngine::PortDirection::input),
        overlapInEnt);
    // With preference for output -> outAEnt wins.
    EXPECT_EQ(
        Conn::findPortAtWorldPos(state,
                                   reg,
                                   overlapInPos,
                                   UUID::null,
                                   8.f,
                                   ::Bess::SimEngine::PortDirection::output),
        outAEnt);
}

TEST_F(SceneSimSyncTest,
       DeleteSelectedSkipsTransientComponentsAndDetachesSurvivingParent) {
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    Bess::Core::ActionSystem::ActionSubSystem actions;
    actions.onInit();
    Bess::Core::ActionSystem::ActionExecCtx execCtx;
    execCtx.projCtx.projSession = session;
    execCtx.sceneCtx.state = &state;
    execCtx.sceneCtx.sceneId = scene->getSceneId();

    // 1) Transient EntityHovered must NOT be restored on Undo after delete.
    const auto gate = createTestGate(state, sim, "HoverGate", {0.f, 0.f, 0.f});
    const entt::entity gateEnt = state.findEntity(gate.gateId);
    ASSERT_NE(gateEnt, entt::entity{entt::null});
    reg.emplace_or_replace<ECS::Comps::EntityHovered>(
        gateEnt, scene->getSceneId(), 0u);
    reg.emplace_or_replace<ECS::Comps::Selected>(gateEnt);

    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));
    EXPECT_EQ(state.findEntity(gate.gateId), entt::entity{entt::null});

    txn->undo();
    const entt::entity restoredGate = state.findEntity(gate.gateId);
    ASSERT_NE(restoredGate, entt::entity{entt::null});
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityHovered>(restoredGate));

    // 2) Deleting a child without its parent cleanly detaches from parent's
    // Children (regression for missing change.valPtr) and round-trips Undo/Redo.
    const entt::entity parentEnt = reg.create();
    const UUID parentId = reg.emplace<ECS::Comps::Id>(parentEnt).id;
    auto &parentChildren = reg.emplace<ECS::Comps::Children>(parentEnt);

    const entt::entity childEnt = reg.create();
    const UUID childId = reg.emplace<ECS::Comps::Id>(childEnt).id;
    reg.emplace<ECS::Comps::Parent>(childEnt, parentId, parentEnt);
    reg.emplace<ECS::Comps::Label>(childEnt, "StandaloneChild");
    parentChildren.children.insert(childId);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace_or_replace<ECS::Comps::Selected>(childEnt);
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx));

    EXPECT_EQ(state.findEntity(childId), entt::entity{entt::null});
    EXPECT_FALSE(
        reg.get<ECS::Comps::Children>(parentEnt).children.contains(childId));

    txn->undo();
    EXPECT_NE(state.findEntity(childId), entt::entity{entt::null});
    EXPECT_TRUE(
        reg.get<ECS::Comps::Children>(parentEnt).children.contains(childId));

    txn->redo();
    EXPECT_EQ(state.findEntity(childId), entt::entity{entt::null});
    EXPECT_FALSE(
        reg.get<ECS::Comps::Children>(parentEnt).children.contains(childId));
}

TEST_F(SceneSimSyncTest, HeadSplitReprojectsJointOnSegmentZero) {
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA = createTestGate(state, sim, "SplitSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "SplitDst", {260.f, 80.f, 0.f});

    const UUID wireId = Conn::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(wireId, UUID::null);

    const UUID jointId = Conn::createJointOnConnection(
        *session, scene->getSceneId(), wireId, 0, 0.5f);
    ASSERT_NE(jointId, UUID::null);

    const entt::entity wireEnt = state.findEntity(wireId);
    const entt::entity jointEnt = state.findEntity(jointId);
    ASSERT_TRUE(Conn::ensureConnectionRoute(state, reg, wireEnt));

    const glm::vec3 beforePos3 = Conn::getJointWorldPos(state, reg, jointEnt);
    const glm::vec2 beforePos{beforePos3.x, beforePos3.y};
    const auto cachePts =
        reg.get<ECS::Comps::ConnectionRouteCache>(wireEnt).points;

    auto &conn = reg.get<ECS::Comps::Connection>(wireEnt);
    const auto prep = Conn::prepareWireSegmentDrag(conn, cachePts, 0, false);
    ASSERT_TRUE(prep.valid);
    EXPECT_EQ(prep.insertedAtFront, 2u);

    Conn::reprojectConnectionJoints(
        state, reg, wireEnt, {{jointId, beforePos}}, nullptr);

    const glm::vec3 afterPos3 = Conn::getJointWorldPos(state, reg, jointEnt);
    EXPECT_NEAR(afterPos3.x, beforePos.x, 0.1f);
    EXPECT_NEAR(afterPos3.y, beforePos.y, 0.1f);
}

TEST_F(SceneSimSyncTest, ActionSubSystemTypedPayloadResultAndCanExecute) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    // Missing or wrong payload types should be rejected.
    EXPECT_FALSE(actions.canExecute(ActionSys::Actions::AddCompAction::Name,
                                    baseCtx));
    EXPECT_FALSE(static_cast<bool>(actions.executeAction(
        ActionSys::Actions::AddCompAction::Name, baseCtx)));

    ActionSys::ActionExecCtx wrongPayloadCtx = baseCtx;
    wrongPayloadCtx.withPayload(42);
    EXPECT_FALSE(actions.canExecute(ActionSys::Actions::AddCompAction::Name,
                                    wrongPayloadCtx));
    EXPECT_FALSE(static_cast<bool>(actions.executeAction(
        ActionSys::Actions::AddCompAction::Name, wrongPayloadCtx)));

    ActionSys::Actions::AddCompAction::UserData addA{
        .pos = glm::vec3(0.f, 0.f, 0.f),
        .compDef = makeDigitalDef("ActGateA"),
    };
    ActionSys::ActionExecCtx addACtx = baseCtx;
    addACtx.withPayload(addA);
    EXPECT_TRUE(actions.canExecute(ActionSys::Actions::AddCompAction::Name,
                                   addACtx));
    const auto addARes = actions.executeAction(
        ActionSys::Actions::AddCompAction::Name, std::move(addACtx));
    ASSERT_TRUE(static_cast<bool>(addARes));
    const UUID gateAId = addARes.valueOr(UUID::null);
    ASSERT_NE(gateAId, UUID::null);
    ASSERT_NE(state.findEntity(gateAId), entt::entity{entt::null});

    const auto addBRes = actions.executeAction(
        ActionSys::Actions::AddCompAction::Name,
        baseCtx,
        ActionSys::Actions::AddCompAction::UserData{
            .pos = glm::vec3(260.f, 0.f, 0.f),
            .compDef = makeDigitalDef("ActGateB"),
        });
    ASSERT_TRUE(static_cast<bool>(addBRes));
    const UUID gateBId = addBRes.valueOr(UUID::null);
    ASSERT_NE(gateBId, UUID::null);

    const auto addCRes = actions.executeAction(
        ActionSys::Actions::AddCompAction::Name,
        baseCtx,
        ActionSys::Actions::AddCompAction::UserData{
            .pos = glm::vec3(260.f, 140.f, 0.f),
            .compDef = makeDigitalDef("ActGateC"),
        });
    ASSERT_TRUE(static_cast<bool>(addCRes));
    const UUID gateCId = addCRes.valueOr(UUID::null);
    ASSERT_NE(gateCId, UUID::null);

    auto findPortId = [&](const UUID &gateId, PortDirection dir) -> UUID {
        const entt::entity gateEnt = state.findEntity(gateId);
        if (gateEnt == entt::null) {
            return UUID::null;
        }
        const auto *children = reg.try_get<ECS::Comps::Children>(gateEnt);
        if (!children) {
            return UUID::null;
        }
        for (const UUID &childId : children->children) {
            const entt::entity childEnt = state.findEntity(childId);
            if (childEnt == entt::null) {
                continue;
            }
            if (const auto *port = reg.try_get<ECS::Comps::Port>(childEnt);
                port && port->dir == dir) {
                return childId;
            }
        }
        return UUID::null;
    };

    const UUID outA = findPortId(gateAId, PortDirection::output);
    const UUID inB = findPortId(gateBId, PortDirection::input);
    const UUID inC = findPortId(gateCId, PortDirection::input);
    ASSERT_NE(outA, UUID::null);
    ASSERT_NE(inB, UUID::null);
    ASSERT_NE(inC, UUID::null);

    // Delete should only be enabled when something is selected.
    EXPECT_FALSE(actions.canExecute("scene.del_sel", baseCtx));
    reg.emplace_or_replace<ECS::Comps::Selected>(state.findEntity(gateAId));
    EXPECT_TRUE(actions.canExecute("scene.del_sel", baseCtx));
    reg.clear<ECS::Comps::Selected>();
    EXPECT_FALSE(actions.canExecute("scene.del_sel", baseCtx));

    const auto connRes = actions.executeAction(
        "scene.connect_ports",
        baseCtx,
        Conn::ConnectPortsUserData{.portAId = outA, .portBId = inB});
    ASSERT_TRUE(static_cast<bool>(connRes));
    const UUID wireId = connRes.valueOr(UUID::null);
    ASSERT_NE(wireId, UUID::null);
    ASSERT_NE(state.findEntity(wireId), entt::entity{entt::null});

    const auto jointRes =
        actions.executeAction("scene.create_joint",
                              baseCtx,
                              Conn::CreateJointUserData{
                                  .hostConnId = wireId,
                                  .segIdx = 0,
                                  .t = 0.25f,
                              });
    ASSERT_TRUE(static_cast<bool>(jointRes));
    const UUID jointId = jointRes.valueOr(UUID::null);
    ASSERT_NE(jointId, UUID::null);
    ASSERT_NE(state.findEntity(jointId), entt::entity{entt::null});

    const auto branchRes =
        actions.executeAction("scene.create_joint_and_connect",
                              baseCtx,
                              Conn::CreateJointUserData{
                                  .hostConnId = wireId,
                                  .segIdx = 0,
                                  .t = 0.75f,
                                  .inputPortId = inC,
                              });
    ASSERT_TRUE(static_cast<bool>(branchRes));
    const auto *branchVal =
        branchRes.getValue<Conn::CreateJointAndConnectResult>();
    ASSERT_NE(branchVal, nullptr);
    EXPECT_NE(branchVal->jointId, UUID::null);
    EXPECT_NE(branchVal->connectionId, UUID::null);
    EXPECT_NE(state.findEntity(branchVal->jointId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(branchVal->connectionId),
              entt::entity{entt::null});
}

TEST_F(SceneSimSyncTest, ActionSubSystemKeymapMultiBindRebindAndConflict) {
    namespace ActionSys = Bess::Core::ActionSystem;

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    // Delete and Backspace are both bound by default.
    const auto &delTriggers = actions.getTriggers("scene.del_sel");
    ASSERT_EQ(delTriggers.size(), 2u);

    const uint64_t delHash =
        ActionSys::ActionTrigger::newTrigger()
            .withKey(Bess::KeyCode::del)
            .withScope(ActionSys::ActionScope::scene)
            .toUint64();
    const uint64_t bsHash =
        ActionSys::ActionTrigger::newTrigger()
            .withKey(Bess::KeyCode::backspace)
            .withScope(ActionSys::ActionScope::scene)
            .toUint64();
    ASSERT_NE(actions.findActionByTrigger(delHash), nullptr);
    EXPECT_EQ(*actions.findActionByTrigger(delHash), "scene.del_sel");
    ASSERT_NE(actions.findActionByTrigger(bsHash), nullptr);
    EXPECT_EQ(*actions.findActionByTrigger(bsHash), "scene.del_sel");

    int countA = 0;
    int countB = 0;
    ASSERT_TRUE(actions.registerAction(ActionSys::ActionDesc{
        .name = "scene.test_a",
        .description = "Test A",
        .scope = ActionSys::ActionScope::scene,
        .defaultTriggers =
            {
                ActionSys::ActionTrigger::newTrigger().withKey(
                    Bess::KeyCode::f1),
            },
        .executeCB =
            [&](ActionSys::ActionExecCtx) {
                ++countA;
                return ActionSys::ActionResult::success();
            },
    }));
    ASSERT_TRUE(actions.registerAction(ActionSys::ActionDesc{
        .name = "scene.test_b",
        .description = "Test B",
        .scope = ActionSys::ActionScope::scene,
        .defaultTriggers = {},
        .executeCB =
            [&](ActionSys::ActionExecCtx) {
                ++countB;
                return ActionSys::ActionResult::success();
            },
    }));

    const auto f1 = ActionSys::ActionTrigger::newTrigger()
                        .withKey(Bess::KeyCode::f1)
                        .withScope(ActionSys::ActionScope::scene);
    const auto f2 = ActionSys::ActionTrigger::newTrigger()
                        .withKey(Bess::KeyCode::f2)
                        .withScope(ActionSys::ActionScope::scene);
    const auto f3 = ActionSys::ActionTrigger::newTrigger()
                        .withKey(Bess::KeyCode::f3)
                        .withScope(ActionSys::ActionScope::scene);

    EXPECT_TRUE(actions.bindTrigger("scene.test_a", f2));
    EXPECT_EQ(actions.getTriggers("scene.test_a").size(), 2u);

    // Without replaceConflict, binding an already-owned key fails without
    // touching the current owner.
    EXPECT_FALSE(actions.bindTrigger("scene.test_b", f1, false));
    EXPECT_EQ(*actions.findActionByTrigger(f1.toUint64()), "scene.test_a");

    EXPECT_TRUE(actions.bindTrigger("scene.test_b", f1, true));
    EXPECT_EQ(*actions.findActionByTrigger(f1.toUint64()), "scene.test_b");
    EXPECT_EQ(actions.getTriggers("scene.test_a").size(), 1u);
    EXPECT_EQ(actions.getTriggers("scene.test_b").size(), 1u);

    EXPECT_TRUE(static_cast<bool>(
        actions.executeAction(f1.toUint64(), ActionSys::ActionExecCtx{})));
    EXPECT_TRUE(static_cast<bool>(
        actions.executeAction(f2.toUint64(), ActionSys::ActionExecCtx{})));
    EXPECT_EQ(countA, 1);
    EXPECT_EQ(countB, 1);

    // A failed rebind should keep existing bindings intact.
    EXPECT_FALSE(actions.rebindAction("scene.test_a", {f3, f1}, false));
    EXPECT_EQ(*actions.findActionByTrigger(f2.toUint64()), "scene.test_a");
    EXPECT_EQ(actions.findActionByTrigger(f3.toUint64()), nullptr);

    EXPECT_TRUE(actions.rebindAction("scene.test_a", {f3}, false));
    EXPECT_EQ(actions.findActionByTrigger(f2.toUint64()), nullptr);
    ASSERT_NE(actions.findActionByTrigger(f3.toUint64()), nullptr);
    EXPECT_EQ(*actions.findActionByTrigger(f3.toUint64()), "scene.test_a");

    EXPECT_TRUE(actions.unbindTrigger(f3.toUint64()));
    EXPECT_FALSE(actions.hasAction(f3.toUint64()));
    EXPECT_TRUE(actions.getTriggers("scene.test_a").empty());

    EXPECT_TRUE(actions.unregisterAction("scene.test_b"));
    EXPECT_FALSE(actions.hasAction("scene.test_b"));
    EXPECT_FALSE(actions.hasAction(f1.toUint64()));
    EXPECT_EQ(actions.findActionByTrigger(f1.toUint64()), nullptr);
}

TEST_F(SceneSimSyncTest, ProjectTxScopedTxnComposesNestedActionsIntoSingleUndo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Conn = Bess::Core::Canvas::Connections;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto findPortId = [&](const UUID &gateId, PortDirection dir) -> UUID {
        const entt::entity gateEnt = state.findEntity(gateId);
        if (gateEnt == entt::null) {
            return UUID::null;
        }
        const auto *children = reg.try_get<ECS::Comps::Children>(gateEnt);
        if (!children) {
            return UUID::null;
        }
        for (const UUID &childId : children->children) {
            const entt::entity childEnt = state.findEntity(childId);
            if (childEnt == entt::null) {
                continue;
            }
            if (const auto *port = reg.try_get<ECS::Comps::Port>(childEnt);
                port && port->dir == dir) {
                return childId;
            }
        }
        return UUID::null;
    };

    UUID gateAId = UUID::null;
    UUID gateBId = UUID::null;
    UUID simAId = UUID::null;
    UUID simBId = UUID::null;
    UUID wireId = UUID::null;
    UUID jointId = UUID::null;

    {
        auto scope = txn->beginScope(scene->getSceneId());
        EXPECT_TRUE(txn->inTransaction());
        EXPECT_EQ(txn->scopeDepth(), 1u);

        gateAId = actions
                      .executeAction(
                          ActionSys::Actions::AddCompAction::Name,
                          baseCtx,
                          ActionSys::Actions::AddCompAction::UserData{
                              .pos = glm::vec3(0.f, 0.f, 0.f),
                              .compDef = makeDigitalDef("CompSrc"),
                          })
                      .valueOr(UUID::null);
        ASSERT_NE(gateAId, UUID::null);
        simAId = reg.get<ECS::Comps::SimEngineHandle>(state.findEntity(gateAId))
                     .simId;

        gateBId = actions
                      .executeAction(
                          ActionSys::Actions::AddCompAction::Name,
                          baseCtx,
                          ActionSys::Actions::AddCompAction::UserData{
                              .pos = glm::vec3(260.f, 40.f, 0.f),
                              .compDef = makeDigitalDef("CompDst"),
                          })
                      .valueOr(UUID::null);
        ASSERT_NE(gateBId, UUID::null);
        simBId = reg.get<ECS::Comps::SimEngineHandle>(state.findEntity(gateBId))
                     .simId;

        const UUID outA = findPortId(gateAId, PortDirection::output);
        const UUID inB = findPortId(gateBId, PortDirection::input);
        ASSERT_NE(outA, UUID::null);
        ASSERT_NE(inB, UUID::null);

        wireId = actions
                     .executeAction("scene.connect_ports",
                                    baseCtx,
                                    Conn::ConnectPortsUserData{
                                        .portAId = outA,
                                        .portBId = inB,
                                    })
                     .valueOr(UUID::null);
        ASSERT_NE(wireId, UUID::null);

        jointId = actions
                      .executeAction("scene.create_joint",
                                     baseCtx,
                                     Conn::CreateJointUserData{
                                         .hostConnId = wireId,
                                         .segIdx = 0,
                                         .t = 0.5f,
                                     })
                      .valueOr(UUID::null);
        ASSERT_NE(jointId, UUID::null);

        // Inner cancel should only drop its own recorded changes.
        {
            auto inner = txn->beginScope(scene->getSceneId());
            EXPECT_EQ(txn->scopeDepth(), 2u);
            auto &lbl =
                reg.get<ECS::Comps::Label>(state.findEntity(gateAId));
            auto ch = inner->initChange<ECS::Comps::Label>(
                gateAId, Bess::ChangeType::update);
            const std::string origLabel = lbl.text;
            lbl.text = "CancelledLabel";
            ch.valPtr = &lbl;
            inner->submitChange(ch);
            lbl.text = origLabel;
            inner.cancel();
            EXPECT_EQ(txn->scopeDepth(), 1u);
        }

        // Undo is ignored while a transaction scope is still open.
        EXPECT_FALSE(txn->canUndo());
        txn->undo();
        EXPECT_NE(state.findEntity(jointId), entt::entity{entt::null});

        scope.commit();
        EXPECT_FALSE(txn->inTransaction());
        EXPECT_EQ(txn->scopeDepth(), 0u);
    }

    ASSERT_TRUE(txn->canUndo());
    EXPECT_NE(sim.getComponentDefinition(simAId), nullptr);
    EXPECT_NE(sim.getComponentDefinition(simBId), nullptr);

    // One undo/redo should cover the whole batch.
    txn->undo();
    EXPECT_FALSE(txn->canUndo());
    EXPECT_TRUE(txn->canRedo());
    EXPECT_EQ(state.findEntity(jointId), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(wireId), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(gateAId), entt::entity{entt::null});
    EXPECT_EQ(state.findEntity(gateBId), entt::entity{entt::null});
    EXPECT_EQ(sim.getComponentDefinition(simAId), nullptr);
    EXPECT_EQ(sim.getComponentDefinition(simBId), nullptr);

    txn->redo();
    EXPECT_TRUE(txn->canUndo());
    EXPECT_FALSE(txn->canRedo());
    EXPECT_NE(sim.getComponentDefinition(simAId), nullptr);
    EXPECT_NE(sim.getComponentDefinition(simBId), nullptr);
    EXPECT_NE(state.findEntity(gateAId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(gateBId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(wireId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(jointId), entt::entity{entt::null});
}

TEST_F(SceneSimSyncTest, SimInputActionsToggleAndSetStateSyncToPortCache) {
    namespace ActionSys = Bess::Core::ActionSystem;
    using Bess::SimEngine::Drivers::Math::MathCompDef;
    using Bess::SimEngine::Drivers::Math::MathCompSimData;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto digInputDef = makeDigitalDef("DigIn", 0, 2);
    digInputDef->setBehaviorType(ComponentBehaviorType::input);

    auto normalGateDef = makeDigitalDef("AndGate", 2, 1);

    auto scalarInputDef = std::make_shared<MathCompDef>();
    scalarInputDef->setName("ScalarIn");
    scalarInputDef->setBehaviorType(ComponentBehaviorType::input);
    scalarInputDef->setInputPortDescriptor({
        .direction = PortDirection::input,
        .signalKind = SignalKind::scalar,
        .quantityKind = QuantityKind::dimensionless,
        .count = 0,
        .isResizeable = false,
    });
    scalarInputDef->setOutputPortDescriptor({
        .direction = PortDirection::output,
        .signalKind = SignalKind::scalar,
        .quantityKind = QuantityKind::dimensionless,
        .count = 1,
        .isResizeable = false,
    });
    scalarInputDef->setSimFn(
        [](const std::shared_ptr<MathCompSimData> &data) { return data; });

    const UUID digInId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInputDef,
                           })
            .valueOr(UUID::null);
    const UUID normalGateId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(150.f, 0.f, 0.f),
                               .compDef = normalGateDef,
                           })
            .valueOr(UUID::null);
    const UUID scalarInId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 120.f, 0.f),
                               .compDef = scalarInputDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digInId, UUID::null);
    ASSERT_NE(normalGateId, UUID::null);
    ASSERT_NE(scalarInId, UUID::null);

    auto findOutputPortEnt = [&](const UUID &compId, int idx) -> entt::entity {
        const entt::entity parentEnt = state.findEntity(compId);
        if (parentEnt == entt::null) {
            return entt::null;
        }
        const auto *children = reg.try_get<ECS::Comps::Children>(parentEnt);
        if (!children) {
            return entt::null;
        }
        for (const UUID &childId : children->children) {
            const entt::entity childEnt = state.findEntity(childId);
            if (childEnt == entt::null) {
                continue;
            }
            if (const auto *port = reg.try_get<ECS::Comps::Port>(childEnt);
                port && port->dir == PortDirection::output &&
                port->idx == idx) {
                return childEnt;
            }
        }
        return entt::null;
    };

    const entt::entity port0Ent = findOutputPortEnt(digInId, 0);
    const entt::entity port1Ent = findOutputPortEnt(digInId, 1);
    const entt::entity scalarPortEnt = findOutputPortEnt(scalarInId, 0);
    ASSERT_NE(port0Ent, entt::entity{entt::null});
    ASSERT_NE(port1Ent, entt::entity{entt::null});
    ASSERT_NE(scalarPortEnt, entt::entity{entt::null});

    // Non-input gates and out-of-range port indices should be rejected.
    ActionSys::ActionExecCtx nonInputCtx = baseCtx;
    nonInputCtx.withPayload(
        ActionSys::Actions::ToggleInputPayload{normalGateId, 0});
    EXPECT_FALSE(actions.canExecute("sim.toggle_input", nonInputCtx));

    ActionSys::ActionExecCtx oobCtx = baseCtx;
    oobCtx.withPayload(ActionSys::Actions::ToggleInputPayload{digInId, 5});
    EXPECT_FALSE(actions.canExecute("sim.toggle_input", oobCtx));

    ECS::Systems::SimSyncSystem syncSys;
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(port0Ent).state.getLogicState(),
              LogicState::low);
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(port1Ent).state.getLogicState(),
              LogicState::low);

    // Toggle port 1 independently of port 0.
    const auto toggleRes = actions.executeAction(
        "sim.toggle_input",
        baseCtx,
        ActionSys::Actions::ToggleInputPayload{digInId, 1});
    ASSERT_TRUE(static_cast<bool>(toggleRes));
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(port0Ent).state.getLogicState(),
              LogicState::low);
    EXPECT_EQ(reg.get<ECS::Comps::PortStateCache>(port1Ent).state.getLogicState(),
              LogicState::high);

    // Set an explicit scalar value on the math input component.
    const auto setRes = actions.executeAction(
        "sim.set_input_state",
        baseCtx,
        ActionSys::Actions::SetInputStatePayload{
            .entityId = scalarInId,
            .portIdx = 0,
            .state = PortState::scalar(3.5),
        });
    ASSERT_TRUE(static_cast<bool>(setRes));
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));
    EXPECT_DOUBLE_EQ(
        reg.get<ECS::Comps::PortStateCache>(scalarPortEnt).state.scalarValue,
        3.5);
}

TEST_F(SceneSimSyncTest, PortProbeActionsAttachHistoryAndUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto digInputDef = makeDigitalDef("ProbeSrc", 0, 1);
    digInputDef->setBehaviorType(ComponentBehaviorType::input);

    const UUID inputId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInputDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inputId, UUID::null);

    UUID outPortId = UUID::null;
    const auto &children =
        reg.get<ECS::Comps::Children>(state.findEntity(inputId)).children;
    for (const UUID &childId : children) {
        const entt::entity ent = state.findEntity(childId);
        if (ent != entt::null && reg.all_of<ECS::Comps::Port>(ent)) {
            outPortId = childId;
            break;
        }
    }
    ASSERT_NE(outPortId, UUID::null);

    ECS::Systems::SimSyncSystem syncSys;
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));

    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           baseCtx,
                           ActionSys::Actions::AddProbePayload{
                               .pos = glm::vec3(120.f, 20.f, 0.f),
                               .name = "OutProbe",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);
    const entt::entity probeEnt = state.findEntity(probeId);
    ASSERT_NE(probeEnt, entt::entity{entt::null});
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId,
              UUID::null);

    ASSERT_TRUE(static_cast<bool>(actions.executeAction(
        "scene.attach_probe",
        baseCtx,
        ActionSys::Actions::AttachProbePayload{probeId, outPortId})));
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId, outPortId);

    // Initial sample should be seeded immediately even before the sim ticks.
    const auto &hist = reg.get<ECS::Comps::PortProbeHistory>(probeEnt);
    ASSERT_EQ(hist.samples.size(), 1u);
    EXPECT_EQ(hist.samples.back().state.getLogicState(), LogicState::low);

    // Toggling the input appends transitions to the probe history on sync.
    ASSERT_TRUE(static_cast<bool>(actions.executeAction(
        "sim.toggle_input",
        baseCtx,
        ActionSys::Actions::ToggleInputPayload{inputId, 0})));
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));
    ASSERT_EQ(hist.samples.size(), 2u);
    EXPECT_EQ(hist.samples.back().state.getLogicState(), LogicState::high);

    ASSERT_TRUE(static_cast<bool>(actions.executeAction(
        "sim.toggle_input",
        baseCtx,
        ActionSys::Actions::ToggleInputPayload{inputId, 0})));
    EXPECT_TRUE(syncSys.sync(reg, sim, &state));
    ASSERT_EQ(hist.samples.size(), 3u);
    EXPECT_EQ(hist.samples.back().state.getLogicState(), LogicState::low);

    // Undo detaches, second undo removes the probe; redo restores both.
    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId,
              UUID::null);

    txn->undo();
    EXPECT_EQ(state.findEntity(probeId), entt::entity{entt::null});

    txn->redo();
    const entt::entity restoredProbe = state.findEntity(probeId);
    ASSERT_NE(restoredProbe, entt::entity{entt::null});
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(restoredProbe).probedPortId,
              UUID::null);

    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(restoredProbe).probedPortId,
              outPortId);
}

TEST_F(SceneSimSyncTest,
       DeletingProbedGateDetachesSurvivingProbeAndUndoRestores) {
    namespace ActionSys = Bess::Core::ActionSystem;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto gateDef = makeDigitalDef("WatchedGate", 1, 1);
    const UUID gateId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(gateId, UUID::null);

    UUID watchedPortId = UUID::null;
    const auto &children =
        reg.get<ECS::Comps::Children>(state.findEntity(gateId)).children;
    for (const UUID &childId : children) {
        const entt::entity ent = state.findEntity(childId);
        if (ent != entt::null && reg.all_of<ECS::Comps::Port>(ent)) {
            watchedPortId = childId;
            break;
        }
    }
    ASSERT_NE(watchedPortId, UUID::null);

    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           baseCtx,
                           ActionSys::Actions::AddProbePayload{
                               .pos = glm::vec3(140.f, 0.f, 0.f),
                               .name = "SurvivingProbe",
                               .probedPortId = watchedPortId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);
    const entt::entity probeEnt = state.findEntity(probeId);
    ASSERT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId,
              watchedPortId);

    // Delete only the gate; the surviving probe should detach cleanly.
    reg.emplace_or_replace<ECS::Comps::Selected>(state.findEntity(gateId));
    ASSERT_TRUE(static_cast<bool>(actions.executeAction("scene.del_sel", baseCtx)));
    EXPECT_EQ(state.findEntity(gateId), entt::entity{entt::null});
    ASSERT_NE(state.findEntity(probeId), entt::entity{entt::null});
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId,
              UUID::null);

    // Undo restores the gate and re-attaches the probe.
    txn->undo();
    EXPECT_NE(state.findEntity(gateId), entt::entity{entt::null});
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(probeEnt).probedPortId,
              watchedPortId);
}

TEST_F(SceneSimSyncTest,
       SceneUISystemMountsInputControlsSyncsAndCleansUpOnDelete) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace UI = Bess::Canvas::UI;
    using Bess::SimEngine::Drivers::Math::MathCompDef;
    using Bess::SimEngine::Drivers::Math::MathCompSimData;

    auto &app = Bess::GAppContext::getInstance();
    const bool hadActions = app.hasSubSystem<ActionSys::ActionSubSystem>();
    auto actions = hadActions
                       ? app.getSubSystem<ActionSys::ActionSubSystem>()
                       : app.addSubSystem<ActionSys::ActionSubSystem>();
    if (!hadActions) {
        actions->onInit();
    }

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();
    auto *uiSys = scene->getUISystem();
    ASSERT_NE(uiSys, nullptr);

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto digInputDef = makeDigitalDef("UIDigIn", 0, 1);
    digInputDef->setBehaviorType(ComponentBehaviorType::input);

    auto scalarInputDef = std::make_shared<MathCompDef>();
    scalarInputDef->setName("UIScalarIn");
    scalarInputDef->setBehaviorType(ComponentBehaviorType::input);
    scalarInputDef->setInputPortDescriptor({
        .direction = PortDirection::input,
        .signalKind = SignalKind::scalar,
        .quantityKind = QuantityKind::dimensionless,
        .count = 0,
        .isResizeable = false,
    });
    scalarInputDef->setOutputPortDescriptor({
        .direction = PortDirection::output,
        .signalKind = SignalKind::scalar,
        .quantityKind = QuantityKind::dimensionless,
        .count = 1,
        .isResizeable = false,
    });
    scalarInputDef->setSimFn(
        [](const std::shared_ptr<MathCompSimData> &data) { return data; });

    const UUID digId =
        actions
            ->executeAction(ActionSys::Actions::AddCompAction::Name,
                            baseCtx,
                            ActionSys::Actions::AddCompAction::UserData{
                                .pos = glm::vec3(0.f, 0.f, 0.f),
                                .compDef = digInputDef,
                            })
            .valueOr(UUID::null);
    const UUID scalarId =
        actions
            ->executeAction(ActionSys::Actions::AddCompAction::Name,
                            baseCtx,
                            ActionSys::Actions::AddCompAction::UserData{
                                .pos = glm::vec3(0.f, 120.f, 0.f),
                                .compDef = scalarInputDef,
                            })
            .valueOr(UUID::null);
    ASSERT_NE(digId, UUID::null);
    ASSERT_NE(scalarId, UUID::null);

    ECS::Systems::SimSyncSystem syncSys;
    syncSys.sync(reg, sim, &state);
    uiSys->syncEntities(
        state, scene->getSceneId(), syncSys.getLastSyncedRevision());

    const entt::entity digEnt = state.findEntity(digId);
    const entt::entity scalarEnt = state.findEntity(scalarId);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(digEnt));
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(scalarEnt));

    const auto &digUI = reg.get<ECS::Comps::EntityUI>(digEnt);
    const auto &scalarUI = reg.get<ECS::Comps::EntityUI>(scalarEnt);
    EXPECT_EQ(digUI.providerId, "core.sim_input");
    EXPECT_EQ(scalarUI.providerId, "core.sim_input");

    auto &hostState = uiSys->getUIHostState();
    auto *digRoot = hostState.getComponentByUuid(digUI.rootWidgetId);
    auto *scalarRoot = hostState.getComponentByUuid(scalarUI.rootWidgetId);
    ASSERT_NE(digRoot, nullptr);
    ASSERT_NE(scalarRoot, nullptr);

    // Hosted widgets must stay in the disjoint runtime ID range.
    EXPECT_GE(digRoot->getRuntimeId(),
              Bess::Core::Canvas::SceneUISystem::kUIRuntimeIdBase);
    EXPECT_TRUE(uiSys->isUIPickingId({digRoot->getRuntimeId(), 0}));
    EXPECT_FALSE(
        uiSys->isUIPickingId({static_cast<uint32_t>(digEnt), 0}));

    // Find the mounted ToggleBtnComp and trigger its callback like a click.
    ASSERT_FALSE(digRoot->getChildComponents().empty());
    auto *digRow =
        hostState.getComponentByUuid(*digRoot->getChildComponents().begin());
    ASSERT_NE(digRow, nullptr);
    ASSERT_FALSE(digRow->getChildComponents().empty());
    auto *toggle = dynamic_cast<UI::ToggleBtnComp *>(
        hostState.getComponentByUuid(*digRow->getChildComponents().begin()));
    ASSERT_NE(toggle, nullptr);
    EXPECT_FALSE(toggle->getToggled());

    const bool clickHandled = toggle->onMouseButton({
        .mousePos = {0.f, 0.f},
        .button = Bess::Canvas::Events::MouseButton::left,
        .action = Bess::Canvas::Events::MouseClickAction::press,
        .details = 1,
        .sceneState = &hostState,
    });
    EXPECT_TRUE(clickHandled);
    EXPECT_TRUE(toggle->getToggled());

    // SimEngine should now hold HIGH, and syncing keeps the toggle in sync.
    const UUID digSimId = reg.get<ECS::Comps::SimEngineHandle>(digEnt).simId;
    EXPECT_EQ(sim.getPortState({digSimId, PortDirection::output,
                                SignalKind::digital, 0})
                  .getLogicState(),
              LogicState::high);

    // Find the mounted ScalarInputComp and verify focused edits aren't clobbered.
    ASSERT_FALSE(scalarRoot->getChildComponents().empty());
    auto *scalarRow =
        hostState.getComponentByUuid(*scalarRoot->getChildComponents().begin());
    ASSERT_NE(scalarRow, nullptr);
    auto *scalarInput = dynamic_cast<UI::ScalarInputComp *>(
        hostState.getComponentByUuid(*scalarRow->getChildComponents().begin()));
    ASSERT_NE(scalarInput, nullptr);

    const UUID scalarSimId =
        reg.get<ECS::Comps::SimEngineHandle>(scalarEnt).simId;
    sim.setOutputPortState(scalarSimId, 0, PortState::scalar(4.25));
    syncSys.sync(reg, sim, &state);
    uiSys->syncEntities(
        state, scene->getSceneId(), syncSys.getLastSyncedRevision());
    EXPECT_DOUBLE_EQ(scalarInput->getValue(), 4.25);

    // Deleting the entity must tear down its mounted UI widgets, and Undo
    // should remount cleanly on the next sync.
    const UUID oldDigRootId = digUI.rootWidgetId;
    reg.emplace_or_replace<ECS::Comps::Selected>(digEnt);
    ASSERT_TRUE(
        static_cast<bool>(actions->executeAction("scene.del_sel", baseCtx)));
    EXPECT_FALSE(hostState.isComponentValid(oldDigRootId));

    txn->undo();
    const entt::entity restoredDig = state.findEntity(digId);
    ASSERT_NE(restoredDig, entt::entity{entt::null});
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityUI>(restoredDig));
    uiSys->syncEntities(
        state, scene->getSceneId(), syncSys.getLastSyncedRevision());
    EXPECT_TRUE(reg.all_of<ECS::Comps::EntityUI>(restoredDig));

    if (!hadActions) {
        actions->onDestroy();
        app.removeSubSystem<ActionSys::ActionSubSystem>();
    }
}

TEST_F(SceneSimSyncTest, NodeUIRegistryPluginPriorityOverrideAndUnload) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace UI = Bess::Canvas::UI;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto *uiSys = scene->getUISystem();
    ASSERT_NE(uiSys, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto inputDef = makeDigitalDef("PluginTestInput", 0, 1);
    inputDef->setBehaviorType(ComponentBehaviorType::input);
    const UUID entId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inputDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(entId, UUID::null);
    const entt::entity ent = state.findEntity(entId);

    // Built-in provider mounts first.
    uiSys->syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).providerId, "core.sim_input");
    const UUID builtinRootId = reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId;

    // Register a higher-priority plugin provider for the same CompDef name.
    auto &uiReg = Bess::Core::Canvas::NodeUIRegistry::instance();
    ASSERT_TRUE(uiReg.registerForCompDefName(
        "PluginTestInput",
        [](const Bess::Core::Canvas::NodeUICtx &ctx) {
            UI::View ui{*ctx.uiHostState};
            return ui.label("CustomPluginWidget");
        },
        nullptr,
        100));

    uiSys->syncEntities(state, scene->getSceneId(), 2);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).providerId,
              "comp_def.PluginTestInput");
    EXPECT_FALSE(uiSys->getUIHostState().isComponentValid(builtinRootId));
    const UUID pluginRootId = reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId;
    auto *pluginLbl = dynamic_cast<UI::LabelComp *>(
        uiSys->getUIHostState().getComponentByUuid(pluginRootId));
    ASSERT_NE(pluginLbl, nullptr);
    EXPECT_EQ(pluginLbl->getName(), "CustomPluginWidget");

    // Unloading the plugin provider cleanly falls back to the built-in UI.
    ASSERT_TRUE(uiReg.unregisterProvider("comp_def.PluginTestInput"));
    uiSys->syncEntities(state, scene->getSceneId(), 3);
    EXPECT_FALSE(uiSys->getUIHostState().isComponentValid(pluginRootId));
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).providerId, "core.sim_input");
}

TEST_F(SceneSimSyncTest, UISceneComponentDestructionSafeOnThemeChange) {
    {
        auto toggle = std::make_shared<Bess::Canvas::UI::ToggleBtnComp>();
        EXPECT_NE(toggle, nullptr);
    }

    auto disp = Bess::GAppContext::getInstance()
                    .getSubSystem<Bess::EventSystem::EventDispatcher>();
    ASSERT_NE(disp, nullptr);
    disp->dispatch(Bess::Events::ThemeChangeEvent{
        .theme = Bess::Core::Style::BessTheme::defaultTheme(),
    });
    SUCCEED();
}

TEST_F(SceneSimSyncTest, PortAndControlRowVerticalAlignment) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace UI = Bess::Canvas::UI;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto *uiSys = scene->getUISystem();
    ASSERT_NE(uiSys, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto inputDef = makeDigitalDef("Digital Input", 0, 1);
    inputDef->setBehaviorType(ComponentBehaviorType::input);
    const UUID entId =
        actions
            .executeAction(ActionSys::Actions::AddCompAction::Name,
                           baseCtx,
                           ActionSys::Actions::AddCompAction::UserData{
                               .pos = glm::vec3(120.f, 40.f, 0.f),
                               .compDef = inputDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(entId, UUID::null);

    const entt::entity ent = state.findEntity(entId);
    ASSERT_TRUE(ent != entt::null);

    const auto &nodeTf = reg.get<ECS::Comps::Transform>(ent);
    const auto &styles = Bess::Canvas::Styles::componentStyles;
    const float expectedPortLocalY =
        (-nodeTf.scale.y * 0.5f) + styles.headerHeight + styles.paddingY +
        (Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE * 0.5f);

    const auto &children = reg.get<ECS::Comps::Children>(ent);
    ASSERT_EQ(children.children.size(), 1u);
    const entt::entity portEnt = state.findEntity(*children.children.begin());
    ASSERT_TRUE(portEnt != entt::null);
    const auto &portTf = reg.get<ECS::Comps::Transform>(portEnt);
    EXPECT_NEAR(portTf.position.y, expectedPortLocalY, 0.01f);

    uiSys->syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    const auto &entityUI = reg.get<ECS::Comps::EntityUI>(ent);
    auto *rootComp = dynamic_cast<UI::UISceneComponent *>(
        uiSys->getUIHostState().getComponentByUuid(entityUI.rootWidgetId));
    ASSERT_NE(rootComp, nullptr);
    ASSERT_EQ(rootComp->getChildComponents().size(), 1u);

    auto *rowComp = uiSys->getUIHostState().getComponentByUuid(
        *rootComp->getChildComponents().begin());
    ASSERT_NE(rowComp, nullptr);
    ASSERT_EQ(rowComp->getChildComponents().size(), 1u);

    auto *toggle = dynamic_cast<UI::ToggleBtnComp *>(
        uiSys->getUIHostState().getComponentByUuid(
            *rowComp->getChildComponents().begin()));
    ASSERT_NE(toggle, nullptr);
    EXPECT_EQ(toggle->getTrackSize(), glm::vec2(28.f, 14.f));
    EXPECT_EQ(toggle->getThumbSize(), glm::vec2(10.f, 10.f));
    ASSERT_TRUE(toggle->getStyle().borderRadius.has_value());
    EXPECT_EQ(toggle->getStyle().borderRadius.value(), glm::vec4(7.f));

    const auto provider =
        Bess::Core::Canvas::NodeUIRegistry::instance().resolve(reg, ent);
    ASSERT_NE(provider, nullptr);
    ASSERT_TRUE(provider->computeAnchorPos != nullptr);

    Bess::Core::Canvas::NodeUICtx uiCtx{
        .sceneState = &state,
        .sceneId = scene->getSceneId(),
        .entity = ent,
        .entityId = entId,
        .uiHostState = &uiSys->getUIHostState(),
    };
    const glm::vec3 anchorTop = provider->computeAnchorPos(uiCtx, *rootComp);
    const float rowCenterWorldY =
        anchorTop.y + (Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE * 0.5f);
    const float portWorldY = nodeTf.position.y + portTf.position.y;
    EXPECT_NEAR(rowCenterWorldY, portWorldY, 0.01f);
}

TEST_F(SceneSimSyncTest, RenameSetTransformConnectionStyleAndSelectActions) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto inDef = makeDigitalDef("InGate", 0, 1);
    inDef->setBehaviorType(ComponentBehaviorType::input);
    auto outDef = makeDigitalDef("OutGate", 1, 0);
    outDef->setBehaviorType(ComponentBehaviorType::output);

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    const entt::entity inEnt = state.findEntity(inId);
    const entt::entity outEnt = state.findEntity(outId);

    // Rename entity and verify undo/redo.
    const auto renameRes = actions.executeAction(
        "scene.rename_entity",
        baseCtx,
        Actions::RenameEntityPayload{.entityId = inId, .name = "ClockIn"});
    ASSERT_TRUE(renameRes.ok);
    EXPECT_EQ(reg.get<ECS::Comps::Label>(inEnt).text, "ClockIn");

    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::Label>(inEnt).text, "InGate");
    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::Label>(inEnt).text, "ClockIn");

    // Set transform and verify undo/redo.
    const auto tfRes = actions.executeAction(
        "scene.set_transform",
        baseCtx,
        Actions::SetTransformPayload{
            .entityId = inId,
            .position = glm::vec3(42.f, -18.f, 0.f),
        });
    ASSERT_TRUE(tfRes.ok);
    EXPECT_EQ(reg.get<ECS::Comps::Transform>(inEnt).position,
              glm::vec3(42.f, -18.f, 0.f));

    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::Transform>(inEnt).position,
              glm::vec3(0.f, 0.f, 0.f));
    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::Transform>(inEnt).position,
              glm::vec3(42.f, -18.f, 0.f));

    // Create connection and test style update + segment reset + undo/redo.
    const UUID outPortId = *reg.get<ECS::Comps::Children>(inEnt).children.begin();
    const UUID inPortId = *reg.get<ECS::Comps::Children>(outEnt).children.begin();
    const UUID connId =
        actions
            .executeAction("scene.connect_ports",
                           baseCtx,
                           Bess::Core::Canvas::Connections::ConnectPortsUserData{
                               .portAId = outPortId,
                               .portBId = inPortId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(connId, UUID::null);
    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_TRUE(connEnt != entt::null);

    {
        auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
        conn.hasCustomSegments = true;
        conn.segments.push_back(ECS::Comps::WireSegment{
            .orientation = ECS::Comps::WireSegOrientation::horizontal,
            .delta = 50.f,
        });
        auto &cache =
            reg.get_or_emplace<ECS::Comps::ConnectionRouteCache>(connEnt);
        cache.valid = true;
    }

    const glm::vec4 customCol{0.9f, 0.3f, 0.2f, 1.f};
    const auto styleRes = actions.executeAction(
        "scene.set_connection_style",
        baseCtx,
        Actions::SetConnectionStylePayload{
            .connectionId = connId,
            .routeMode = ECS::Comps::WireRouteMode::bezier,
            .useCustomColor = true,
            .customColor = customCol,
            .resetCustomSegments = true,
        });
    ASSERT_TRUE(styleRes.ok);
    {
        const auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
        EXPECT_EQ(conn.routeMode, ECS::Comps::WireRouteMode::bezier);
        EXPECT_TRUE(conn.useCustomColor);
        EXPECT_EQ(conn.customColor, customCol);
        EXPECT_FALSE(conn.hasCustomSegments);
        EXPECT_TRUE(conn.segments.empty());
        EXPECT_FALSE(reg.get<ECS::Comps::ConnectionRouteCache>(connEnt).valid);
    }

    txn->undo();
    {
        const auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
        EXPECT_EQ(conn.routeMode, ECS::Comps::WireRouteMode::orthogonal);
        EXPECT_FALSE(conn.useCustomColor);
        EXPECT_TRUE(conn.hasCustomSegments);
        EXPECT_EQ(conn.segments.size(), 1u);
    }
    txn->redo();
    {
        const auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
        EXPECT_EQ(conn.routeMode, ECS::Comps::WireRouteMode::bezier);
        EXPECT_TRUE(conn.useCustomColor);
        EXPECT_EQ(conn.customColor, customCol);
        EXPECT_FALSE(conn.hasCustomSegments);
    }

    // Test selection action: single select, toggle add/remove, and clear.
    ASSERT_TRUE(actions
                    .executeAction("scene.select_entities",
                                   baseCtx,
                                   Actions::SelectEntitiesPayload{
                                       .entityIds = {inId},
                                       .clearExisting = true,
                                       .toggle = false,
                                   })
                    .ok);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(inEnt));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(outEnt));

    ASSERT_TRUE(actions
                    .executeAction("scene.select_entities",
                                   baseCtx,
                                   Actions::SelectEntitiesPayload{
                                       .entityIds = {outId},
                                       .clearExisting = false,
                                       .toggle = true,
                                   })
                    .ok);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(inEnt));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(outEnt));

    ASSERT_TRUE(actions
                    .executeAction("scene.select_entities",
                                   baseCtx,
                                   Actions::SelectEntitiesPayload{
                                       .entityIds = {inId},
                                       .clearExisting = false,
                                       .toggle = true,
                                   })
                    .ok);
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(inEnt));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(outEnt));

    ASSERT_TRUE(actions
                    .executeAction("scene.select_entities",
                                   baseCtx,
                                   Actions::SelectEntitiesPayload{
                                       .entityIds = {},
                                       .clearExisting = true,
                                       .toggle = false,
                                   })
                    .ok);
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(inEnt));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(outEnt));
}

TEST_F(SceneSimSyncTest, ResizableSlotsConnectGrowAndUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Slots = Bess::Core::Canvas::Slots;
    namespace Conn = Bess::Core::Canvas::Connections;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto inDef = makeDigitalDef("ResizableInput", 0, 1);
    inDef->setBehaviorType(ComponentBehaviorType::input);
    inDef->setOutputSlotsInfo({SlotsGroupType::output, true, 1, {}, {}});

    auto gateDef = makeDigitalDef("ResizableAnd", 2, 1);
    gateDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inDef,
                           })
            .valueOr(UUID::null);
    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(220.f, 0.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);
    ASSERT_NE(gateId, UUID::null);

    const entt::entity inEnt = state.findEntity(inId);
    const entt::entity gateEnt = state.findEntity(gateId);
    const UUID gateSimId = reg.get<ECS::Comps::SimEngineHandle>(gateEnt).simId;

    auto countRealPorts = [&](entt::entity nodeEnt, PortDirection dir) {
        size_t n = 0;
        for (const UUID &cid : reg.get<ECS::Comps::Children>(nodeEnt).children) {
            const entt::entity cEnt = state.findEntity(cid);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
            if (p && !p->isResizeTrigger && p->dir == dir && p->idx >= 0) {
                ++n;
            }
        }
        return n;
    };

    auto findTrigger = [&](entt::entity nodeEnt, PortDirection dir) -> UUID {
        for (const UUID &cid : reg.get<ECS::Comps::Children>(nodeEnt).children) {
            const entt::entity cEnt = state.findEntity(cid);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
            if (p && p->isResizeTrigger && p->dir == dir) {
                return cid;
            }
        }
        return UUID::null;
    };

    auto findRealPort = [&](entt::entity nodeEnt,
                            PortDirection dir,
                            int idx) -> UUID {
        for (const UUID &cid : reg.get<ECS::Comps::Children>(nodeEnt).children) {
            const entt::entity cEnt = state.findEntity(cid);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
            if (p && !p->isResizeTrigger && p->dir == dir && p->idx == idx) {
                return cid;
            }
        }
        return UUID::null;
    };

    const UUID outPort0 = findRealPort(inEnt, PortDirection::output, 0);
    const UUID outTrigger = findTrigger(inEnt, PortDirection::output);
    const UUID gateInTrigger = findTrigger(gateEnt, PortDirection::input);
    ASSERT_NE(outPort0, UUID::null);
    ASSERT_NE(outTrigger, UUID::null);
    ASSERT_NE(gateInTrigger, UUID::null);
    EXPECT_EQ(countRealPorts(gateEnt, PortDirection::input), 2u);

    const float initialGateHeight =
        reg.get<ECS::Comps::Transform>(gateEnt).scale.y;
    const float initialTriggerY =
        reg.get<ECS::Comps::Transform>(state.findEntity(gateInTrigger))
            .position.y;

    // Connecting to the input resize trigger grows the gate and connects in one
    // atomic undo step.
    const UUID wireId =
        actions
            .executeAction("scene.connect_ports",
                           baseCtx,
                           Conn::ConnectPortsUserData{
                               .portAId = outPort0,
                               .portBId = gateInTrigger,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(wireId, UUID::null);

    const entt::entity wireEnt = state.findEntity(wireId);
    ASSERT_TRUE(wireEnt != entt::null);
    EXPECT_EQ(countRealPorts(gateEnt, PortDirection::input), 3u);
    EXPECT_EQ(
        session->sim().getComponentDefinition(gateSimId)
            ->getInputPortDescriptor()
            .portCount(),
        3u);

    const UUID newInPort2 = findRealPort(gateEnt, PortDirection::input, 2);
    ASSERT_NE(newInPort2, UUID::null);
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(wireEnt).endPortId, newInPort2);
    EXPECT_GT(reg.get<ECS::Comps::Transform>(gateEnt).scale.y,
              initialGateHeight);
    EXPECT_GT(reg.get<ECS::Comps::Transform>(state.findEntity(gateInTrigger))
                  .position.y,
              initialTriggerY);

    // Undo restores 2 real inputs, removes the wire, and restores node height.
    txn->undo();
    EXPECT_TRUE(state.findEntity(wireId) == entt::null);
    EXPECT_EQ(countRealPorts(gateEnt, PortDirection::input), 2u);
    EXPECT_EQ(
        session->sim().getComponentDefinition(gateSimId)
            ->getInputPortDescriptor()
            .portCount(),
        2u);
    EXPECT_NEAR(reg.get<ECS::Comps::Transform>(gateEnt).scale.y,
                initialGateHeight,
                0.01f);

    // Redo restores the 3rd input and wire cleanly.
    txn->redo();
    EXPECT_TRUE(state.findEntity(wireId) != entt::null);
    EXPECT_EQ(countRealPorts(gateEnt, PortDirection::input), 3u);
    EXPECT_EQ(
        session->sim().getComponentDefinition(gateSimId)
            ->getInputPortDescriptor()
            .portCount(),
        3u);
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(state.findEntity(wireId)).endPortId,
              newInPort2);
}

TEST_F(SceneSimSyncTest, ResizableSlotsAutoShrinkOnWireDeleteAndProbedGuard) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conn = Bess::Core::Canvas::Connections;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto inDef = makeDigitalDef("SrcIn", 0, 1);
    inDef->setBehaviorType(ComponentBehaviorType::input);

    auto gateDef = makeDigitalDef("ShrinkGate", 2, 1);
    gateDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inDef,
                           })
            .valueOr(UUID::null);
    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);
    ASSERT_NE(gateId, UUID::null);

    const entt::entity inEnt = state.findEntity(inId);
    const entt::entity gateEnt = state.findEntity(gateId);
    const UUID gateSimId = reg.get<ECS::Comps::SimEngineHandle>(gateEnt).simId;

    auto findPort = [&](entt::entity nodeEnt,
                        PortDirection dir,
                        bool trigger,
                        int idx) -> UUID {
        for (const UUID &cid : reg.get<ECS::Comps::Children>(nodeEnt).children) {
            const entt::entity cEnt = state.findEntity(cid);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
            if (p && p->dir == dir && p->isResizeTrigger == trigger &&
                (trigger || p->idx == idx)) {
                return cid;
            }
        }
        return UUID::null;
    };

    const UUID out0 = findPort(inEnt, PortDirection::output, false, 0);
    const UUID gateTrigger = findPort(gateEnt, PortDirection::input, true, -1);
    ASSERT_NE(out0, UUID::null);
    ASSERT_NE(gateTrigger, UUID::null);

    // Probes must refuse attaching to a resize trigger.
    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           baseCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(100.f, 80.f, 0.f),
                               .name = "P1",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);
    EXPECT_FALSE(actions
                     .executeAction("scene.attach_probe",
                                    baseCtx,
                                    Actions::AttachProbePayload{
                                        .probeId = probeId,
                                        .portId = gateTrigger,
                                    })
                     .ok);

    // Grow gate from 2 -> 3 inputs by connecting a wire to the resize trigger.
    const UUID wireId =
        actions
            .executeAction("scene.connect_ports",
                           baseCtx,
                           Conn::ConnectPortsUserData{
                               .portAId = out0,
                               .portBId = gateTrigger,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(wireId, UUID::null);
    ASSERT_EQ(session->sim()
                  .getComponentDefinition(gateSimId)
                  ->getInputPortDescriptor()
                  .portCount(),
              3u);

    const UUID inPort2 = findPort(gateEnt, PortDirection::input, false, 2);
    ASSERT_NE(inPort2, UUID::null);

    // Attaching a probe to trailing port 2 protects it from auto-shrinking.
    ASSERT_TRUE(actions
                    .executeAction("scene.attach_probe",
                                   baseCtx,
                                   Actions::AttachProbePayload{
                                       .probeId = probeId,
                                       .portId = inPort2,
                                   })
                    .ok);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(wireId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", baseCtx).ok);
    EXPECT_EQ(session->sim()
                  .getComponentDefinition(gateSimId)
                  ->getInputPortDescriptor()
                  .portCount(),
              3u);

    // Undo wire deletion, detach probe, then delete wire -> auto-shrinks!
    txn->undo();
    ASSERT_TRUE(state.findEntity(wireId) != entt::null);
    ASSERT_TRUE(actions
                    .executeAction("scene.attach_probe",
                                   baseCtx,
                                   Actions::AttachProbePayload{
                                       .probeId = probeId,
                                       .portId = UUID::null,
                                   })
                    .ok);

    // Keep port 1 connected so auto-shrink stops cleanly after port 2.
    const UUID inPort1 = findPort(gateEnt, PortDirection::input, false, 1);
    ASSERT_NE(inPort1, UUID::null);
    const UUID wire1Id =
        actions
            .executeAction("scene.connect_ports",
                           baseCtx,
                           Conn::ConnectPortsUserData{
                               .portAId = out0,
                               .portBId = inPort1,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(wire1Id, UUID::null);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(wireId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", baseCtx).ok);
    EXPECT_EQ(session->sim()
                  .getComponentDefinition(gateSimId)
                  ->getInputPortDescriptor()
                  .portCount(),
              2u);
    EXPECT_TRUE(state.findEntity(inPort2) == entt::null);

    // Undo restores both the shrunken port and its wire in one step.
    txn->undo();
    EXPECT_EQ(session->sim()
                  .getComponentDefinition(gateSimId)
                  ->getInputPortDescriptor()
                  .portCount(),
              3u);
    EXPECT_TRUE(state.findEntity(inPort2) != entt::null);
    EXPECT_TRUE(state.findEntity(wireId) != entt::null);
}

TEST_F(SceneSimSyncTest, ResizableSlotsPairedIOAndActionResizeWithUISync) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Slots = Bess::Core::Canvas::Slots;
    namespace Conn = Bess::Core::Canvas::Connections;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto *uiSys = scene->getUISystem();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(uiSys, nullptr);
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    // 1. Digital Input UI rebuilds automatically when resized and undone.
    auto digInDef = makeDigitalDef("ResizeUIInput", 0, 1);
    digInDef->setBehaviorType(ComponentBehaviorType::input);
    digInDef->setOutputSlotsInfo({SlotsGroupType::output, true, 1, {}, {}});

    const UUID digInId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digInId, UUID::null);
    const entt::entity digInEnt = state.findEntity(digInId);

    uiSys->syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(digInEnt));
    auto countUIRows = [&](entt::entity ent) -> size_t {
        const auto &ui = reg.get<ECS::Comps::EntityUI>(ent);
        auto *root = uiSys->getUIHostState().getComponentByUuid(ui.rootWidgetId);
        return root ? root->getChildComponents().size() : 0u;
    };
    EXPECT_EQ(countUIRows(digInEnt), 1u);

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   baseCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = digInId,
                                       .direction = PortDirection::output,
                                       .delta = 1,
                                   })
                    .ok);
    uiSys->syncEntities(state, scene->getSceneId(), 2);
    EXPECT_EQ(countUIRows(digInEnt), 2u);

    txn->undo();
    uiSys->syncEntities(state, scene->getSceneId(), 3);
    EXPECT_EQ(countUIRows(digInEnt), 1u);

    // 2. Paired IO (keepIOCountEq) grows and shrinks both sides together,
    // including cascade wire deletion with allowDisconnect = true + undo.
    auto pairedDef = makeDigitalDef("PairedBus", 1, 1);
    pairedDef->setInputSlotsInfo({SlotsGroupType::input, true, 1, {}, {}});
    pairedDef->setOutputSlotsInfo({SlotsGroupType::output, true, 1, {}, {}});
    pairedDef->setKeepIOCountEq(true);

    const UUID pairedId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = pairedDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(pairedId, UUID::null);
    const entt::entity pairedEnt = state.findEntity(pairedId);
    const UUID pairedSimId =
        reg.get<ECS::Comps::SimEngineHandle>(pairedEnt).simId;

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   baseCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = pairedId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);
    const auto livePairedDef = session->sim().getComponentDefinition(pairedSimId);
    ASSERT_NE(livePairedDef, nullptr);
    EXPECT_EQ(livePairedDef->getInputPortDescriptor().portCount(), 2u);
    EXPECT_EQ(livePairedDef->getOutputPortDescriptor().portCount(), 2u);

    // Connect Digital Input out 0 to PairedBus input 1, then shrink with
    // allowDisconnect = true.
    UUID digOut0 = UUID::null;
    for (const UUID &cid : reg.get<ECS::Comps::Children>(digInEnt).children) {
        const entt::entity cEnt = state.findEntity(cid);
        const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
        if (p && !p->isResizeTrigger && p->idx == 0) {
            digOut0 = cid;
            break;
        }
    }
    UUID pairedIn1 = UUID::null;
    for (const UUID &cid : reg.get<ECS::Comps::Children>(pairedEnt).children) {
        const entt::entity cEnt = state.findEntity(cid);
        const auto *p = reg.try_get<ECS::Comps::Port>(cEnt);
        if (p && !p->isResizeTrigger && p->dir == PortDirection::input &&
            p->idx == 1) {
            pairedIn1 = cid;
            break;
        }
    }
    ASSERT_NE(digOut0, UUID::null);
    ASSERT_NE(pairedIn1, UUID::null);

    const UUID wireId =
        actions
            .executeAction("scene.connect_ports",
                           baseCtx,
                           Conn::ConnectPortsUserData{
                               .portAId = digOut0,
                               .portBId = pairedIn1,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(wireId, UUID::null);

    // Without allowDisconnect, shrinking a connected pin is rejected.
    EXPECT_FALSE(actions
                     .executeAction("scene.resize_port_side",
                                    baseCtx,
                                    Actions::ResizePortSidePayload{
                                        .entityId = pairedId,
                                        .direction = PortDirection::input,
                                        .delta = -1,
                                        .allowDisconnect = false,
                                    })
                     .ok);

    // With allowDisconnect = true, both paired pins and the wire are removed.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   baseCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = pairedId,
                                       .direction = PortDirection::input,
                                       .delta = -1,
                                       .allowDisconnect = true,
                                   })
                    .ok);
    EXPECT_EQ(livePairedDef->getInputPortDescriptor().portCount(), 1u);
    EXPECT_EQ(livePairedDef->getOutputPortDescriptor().portCount(), 1u);
    EXPECT_TRUE(state.findEntity(wireId) == entt::null);

    // Undo restores both paired pins and the connected wire.
    txn->undo();
    EXPECT_EQ(livePairedDef->getInputPortDescriptor().portCount(), 2u);
    EXPECT_EQ(livePairedDef->getOutputPortDescriptor().portCount(), 2u);
    EXPECT_TRUE(state.findEntity(wireId) != entt::null);
    EXPECT_TRUE(state.findEntity(pairedIn1) != entt::null);

    // 3. Hard security cap prevents growing beyond kMaxResizablePorts.
    auto cappedDef = makeDigitalDef("CappedGate", Slots::kMaxResizablePorts, 1);
    cappedDef->setInputSlotsInfo(
        {SlotsGroupType::input, true, Slots::kMaxResizablePorts, {}, {}});
    EXPECT_FALSE(Slots::canGrowSide(*cappedDef, PortDirection::input));
}

TEST_F(SceneSimSyncTest,
       HoverAnimationNeverCorruptsResizedGateScaleAndPortsStayInside) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &app = Bess::GAppContext::getInstance();
    const bool addedAnimator = !app.hasSubSystem<Bess::Core::Animator>();
    auto animator = addedAnimator ? app.addSubSystem<Bess::Core::Animator>()
                                  : app.getSubSystem<Bess::Core::Animator>();
    ASSERT_NE(animator, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    ECS::Systems::AnimationSystem animSystem;
    animSystem.attachToScene(scene);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    ActionSys::ActionExecCtx baseCtx;
    baseCtx.projCtx.projSession = session;
    baseCtx.sceneCtx.state = &state;
    baseCtx.sceneCtx.sceneId = scene->getSceneId();

    auto gateDef = makeDigitalDef("HoverResizeGate", 2, 1);
    gateDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});

    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           baseCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(100.f, 50.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(gateId, UUID::null);
    const entt::entity gateEnt = state.findEntity(gateId);
    ASSERT_TRUE(gateEnt != entt::null);

    const auto initialTf = reg.get<ECS::Comps::Transform>(gateEnt);
    const float initialTopY = initialTf.position.y - (initialTf.scale.y * 0.5f);

    // Hover enter animates VisualEffect::scaleOffset without touching Transform.
    reg.emplace<ECS::Comps::EntityHovered>(gateEnt, scene->getSceneId(), 0u);
    animator->onUpdate(Bess::TimeMs(250));
    EXPECT_EQ(reg.get<ECS::Comps::Transform>(gateEnt).scale, initialTf.scale);
    ASSERT_TRUE(reg.all_of<ECS::Comps::VisualEffect>(gateEnt));
    EXPECT_NEAR(reg.get<ECS::Comps::VisualEffect>(gateEnt).scaleOffset.x,
                6.f,
                0.01f);
    EXPECT_NEAR(reg.get<ECS::Comps::VisualEffect>(gateEnt).scaleOffset.y,
                6.f,
                0.01f);

    // Start hover leave, tick partially, then grow gate 2 -> 4 inputs mid-flight.
    reg.remove<ECS::Comps::EntityHovered>(gateEnt);
    animator->onUpdate(Bess::TimeMs(50));

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   baseCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = gateId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   baseCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = gateId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);

    // Finish hover leave and cycle hover enter/leave again.
    animator->onUpdate(Bess::TimeMs(300));
    reg.emplace<ECS::Comps::EntityHovered>(gateEnt, scene->getSceneId(), 0u);
    animator->onUpdate(Bess::TimeMs(300));
    reg.remove<ECS::Comps::EntityHovered>(gateEnt);
    animator->onUpdate(Bess::TimeMs(300));

    const auto &grownTf = reg.get<ECS::Comps::Transform>(gateEnt);
    const float expectedHeight = Slots::computeNodeHeightForRows(5);
    EXPECT_NEAR(grownTf.scale.y, expectedHeight, 0.01f);
    EXPECT_NEAR(grownTf.position.y - (grownTf.scale.y * 0.5f),
                initialTopY,
                0.01f);
    EXPECT_NEAR(reg.get<ECS::Comps::VisualEffect>(gateEnt).scaleOffset.x,
                0.f,
                0.01f);
    EXPECT_NEAR(reg.get<ECS::Comps::VisualEffect>(gateEnt).scaleOffset.y,
                0.f,
                0.01f);

    // Every child port and resize trigger must sit strictly inside the node body.
    const auto &styles = Bess::Canvas::Styles::componentStyles;
    const float bodyTopLocal = (-grownTf.scale.y * 0.5f) + styles.headerHeight;
    const float bodyBottomLocal = grownTf.scale.y * 0.5f;
    for (const UUID &cid : reg.get<ECS::Comps::Children>(gateEnt).children) {
        const entt::entity cEnt = state.findEntity(cid);
        ASSERT_TRUE(cEnt != entt::null && reg.valid(cEnt));
        const auto &cTf = reg.get<ECS::Comps::Transform>(cEnt);
        EXPECT_GE(cTf.position.y - styles.slotRadius, bodyTopLocal);
        EXPECT_LE(cTf.position.y + styles.slotRadius, bodyBottomLocal);
    }

    // Deleting the gate cleans up its animator clips safely.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(gateEnt);
    ASSERT_TRUE(actions.executeAction("scene.del_sel", baseCtx).ok);
    animator->onUpdate(Bess::TimeMs(50));

    animSystem.detachFromScene(scene);
    if (addedAnimator) {
        animator->onDestroy();
        app.removeSubSystem<Bess::Core::Animator>();
    }
}

TEST_F(SceneSimSyncTest, ResizePortSideShrinkAndUndoLeavesNoZombies) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto inpDef = makeDigitalDef("ResizableInp", 0, 2);
    inpDef->setBehaviorType(Bess::SimEngine::ComponentBehaviorType::input);
    inpDef->setOutputSlotsInfo({SlotsGroupType::output, true, 2, {}, {}});

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    const entt::entity inpEnt = state.findEntity(inpId);
    ASSERT_TRUE(inpEnt != entt::null);

    const size_t entitiesWith2Ports = reg.storage<entt::entity>().free_list();

    // Grow 2 -> 3, then shrink 3 -> 2 -> 1 (simulating PropertiesPanel [-] clicks).
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   execCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = inpId,
                                       .direction = PortDirection::output,
                                       .delta = 1,
                                   })
                    .ok);
    EXPECT_EQ(
        Slots::collectOrderedPorts(state, reg, inpEnt, PortDirection::output)
            .size(),
        3u);

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   execCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = inpId,
                                       .direction = PortDirection::output,
                                       .delta = -1,
                                       .allowDisconnect = true,
                                   })
                    .ok);
    const auto portsAfterShrink =
        Slots::collectOrderedPorts(state, reg, inpEnt, PortDirection::output);
    ASSERT_EQ(portsAfterShrink.size(), 2u);
    for (const entt::entity pEnt : portsAfterShrink) {
        ASSERT_TRUE(reg.valid(pEnt));
        EXPECT_TRUE(reg.all_of<ECS::Comps::Port>(pEnt));
    }
    EXPECT_EQ(reg.storage<entt::entity>().free_list(), entitiesWith2Ports);

    // Undo shrink -> back to 3 ports; Redo shrink -> back to 2 with no zombies.
    txn->undo();
    EXPECT_EQ(
        Slots::collectOrderedPorts(state, reg, inpEnt, PortDirection::output)
            .size(),
        3u);

    txn->redo();
    EXPECT_EQ(
        Slots::collectOrderedPorts(state, reg, inpEnt, PortDirection::output)
            .size(),
        2u);
    EXPECT_EQ(reg.storage<entt::entity>().free_list(), entitiesWith2Ports);
}

TEST_F(SceneSimSyncTest,
       SetConnectionStyleReprojectsJointsAndClearsCustomSegments) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto srcDef = makeDigitalDef("StyleSrc", 0, 1);
    srcDef->setBehaviorType(Bess::SimEngine::ComponentBehaviorType::input);
    auto dstDef = makeDigitalDef("StyleDst", 1, 0);
    dstDef->setBehaviorType(Bess::SimEngine::ComponentBehaviorType::output);

    const UUID srcId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = srcDef,
                           })
            .valueOr(UUID::null);
    const UUID dstId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(260.f, 80.f, 0.f),
                               .compDef = dstDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(srcId, UUID::null);
    ASSERT_NE(dstId, UUID::null);

    const auto srcPorts = Bess::Core::Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(srcId), PortDirection::output);
    const auto dstPorts = Bess::Core::Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(dstId), PortDirection::input);
    ASSERT_EQ(srcPorts.size(), 1u);
    ASSERT_EQ(dstPorts.size(), 1u);

    const UUID srcPortId = reg.get<ECS::Comps::Id>(srcPorts[0]).id;
    const UUID dstPortId = reg.get<ECS::Comps::Id>(dstPorts[0]).id;

    const UUID connId = Conns::connectPortEntities(
        *session, scene->getSceneId(), srcPortId, dstPortId);
    ASSERT_NE(connId, UUID::null);
    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_TRUE(connEnt != entt::null);

    // Give the orthogonal wire custom segments and place a joint on segment 2.
    auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
    conn.hasCustomSegments = true;
    conn.segments = {
        {ECS::Comps::WireSegOrientation::horizontal, 60.f},
        {ECS::Comps::WireSegOrientation::vertical, 80.f},
        {ECS::Comps::WireSegOrientation::horizontal, 120.f},
    };
    ASSERT_TRUE(Conns::ensureConnectionRoute(state, reg, connEnt));

    const UUID jointId = Conns::createJointOnConnection(
        *session, scene->getSceneId(), connId, 2u, 0.5f);
    ASSERT_NE(jointId, UUID::null);
    const entt::entity jointEnt = state.findEntity(jointId);
    ASSERT_TRUE(jointEnt != entt::null);
    EXPECT_EQ(reg.get<ECS::Comps::ConnectionJoint>(jointEnt).segIdx, 2u);

    // Switching Orthogonal -> Bezier via scene.set_connection_style must clear
    // custom segments and reproject the joint onto Bezier segment 0.
    ASSERT_TRUE(actions
                    .executeAction("scene.set_connection_style",
                                   execCtx,
                                   Actions::SetConnectionStylePayload{
                                       .connectionId = connId,
                                       .routeMode =
                                           ECS::Comps::WireRouteMode::bezier,
                                   })
                    .ok);

    const auto &afterConn = reg.get<ECS::Comps::Connection>(connEnt);
    EXPECT_EQ(afterConn.routeMode, ECS::Comps::WireRouteMode::bezier);
    EXPECT_FALSE(afterConn.hasCustomSegments);
    EXPECT_TRUE(afterConn.segments.empty());
    EXPECT_EQ(reg.get<ECS::Comps::ConnectionJoint>(jointEnt).segIdx, 0u);

    // Undo restores orthogonal mode, custom segments, and joint segIdx == 2.
    txn->undo();
    const auto &undoneConn = reg.get<ECS::Comps::Connection>(connEnt);
    EXPECT_EQ(undoneConn.routeMode, ECS::Comps::WireRouteMode::orthogonal);
    EXPECT_TRUE(undoneConn.hasCustomSegments);
    EXPECT_EQ(undoneConn.segments.size(), 3u);
    EXPECT_EQ(reg.get<ECS::Comps::ConnectionJoint>(jointEnt).segIdx, 2u);

    // Redo reapplies bezier mode and joint reprojection.
    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::Connection>(connEnt).routeMode,
              ECS::Comps::WireRouteMode::bezier);
    EXPECT_EQ(reg.get<ECS::Comps::ConnectionJoint>(jointEnt).segIdx, 0u);
}

TEST_F(SceneSimSyncTest, UndoCreateCompAndWireCleansTransientComps) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();

    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto srcDef = makeDigitalDef("TransientSrc", 0, 1);
    srcDef->setBehaviorType(Bess::SimEngine::ComponentBehaviorType::input);
    auto dstDef = makeDigitalDef("TransientDst", 1, 0);
    dstDef->setBehaviorType(Bess::SimEngine::ComponentBehaviorType::output);

    const UUID srcId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = srcDef,
                           })
            .valueOr(UUID::null);
    const UUID dstId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = dstDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(srcId, UUID::null);
    ASSERT_NE(dstId, UUID::null);

    const entt::entity srcEnt = state.findEntity(srcId);
    const auto srcPorts = Bess::Core::Canvas::Slots::collectOrderedPorts(
        state, reg, srcEnt, PortDirection::output);
    const auto dstPorts = Bess::Core::Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(dstId), PortDirection::input);
    ASSERT_EQ(srcPorts.size(), 1u);
    ASSERT_EQ(dstPorts.size(), 1u);

    // Attach non-serializable transient components before undoing creation.
    reg.emplace_or_replace<ECS::Comps::Selected>(srcEnt);
    reg.emplace_or_replace<ECS::Comps::PortStateCache>(srcPorts[0]);

    const UUID connId = Conns::connectPortEntities(
        *session,
        scene->getSceneId(),
        reg.get<ECS::Comps::Id>(srcPorts[0]).id,
        reg.get<ECS::Comps::Id>(dstPorts[0]).id);
    ASSERT_NE(connId, UUID::null);
    ASSERT_TRUE(
        reg.all_of<ECS::Comps::ConnectionRouteCache>(state.findEntity(connId)));

    // Undo wire creation, then dst creation, then src creation.
    txn->undo();
    txn->undo();
    txn->undo();

    // No zombie entities may remain despite Selected, PortStateCache, and
    // ConnectionRouteCache being non-serializable.
    EXPECT_EQ(reg.storage<entt::entity>().free_list(), 0u);
}

TEST_F(SceneSimSyncTest, FormatPortStateModes) {
    using Bess::Core::Canvas::formatPortState;
    using Bess::Core::Canvas::PortStateFormat;
    using Bess::SimEngine::LogicState;
    using Bess::SimEngine::PortState;

    const auto high = PortState::digital(LogicState::high);
    EXPECT_EQ(formatPortState(high, PortStateFormat::badge), "1");
    EXPECT_EQ(formatPortState(high, PortStateFormat::compact), "1");
    EXPECT_EQ(formatPortState(high, PortStateFormat::verbose), "High (1)");

    const auto highZ = PortState::digital(LogicState::high_z);
    EXPECT_EQ(formatPortState(highZ, PortStateFormat::badge), "Z");
    EXPECT_EQ(formatPortState(highZ, PortStateFormat::verbose), "High-Z (Z)");

    const auto longStr = PortState::string("abcdefghij");
    EXPECT_EQ(formatPortState(longStr, PortStateFormat::badge), "abcdef..");
    EXPECT_EQ(formatPortState(longStr, PortStateFormat::compact), "abcdefghij");
    EXPECT_EQ(formatPortState(longStr, PortStateFormat::verbose), "abcdefghij");

    const auto emptyStr = PortState::string("");
    EXPECT_EQ(formatPortState(emptyStr, PortStateFormat::compact), "\"\"");

    const auto vec = PortState::vector({1.0, 2.0, 3.0});
    EXPECT_EQ(formatPortState(vec, PortStateFormat::compact), "[3]");
    EXPECT_EQ(formatPortState(vec, PortStateFormat::verbose), "[3 items]");

    PortState none{};
    none.signalKind = Bess::SimEngine::SignalKind::none;
    EXPECT_EQ(formatPortState(none, PortStateFormat::verbose), "--");
}

namespace {
    struct ArchiveTestTempDir {
        std::filesystem::path path;
        ArchiveTestTempDir() {
            path = std::filesystem::temp_directory_path() /
                   ("bess_archive_test_" +
                    std::to_string(static_cast<uint64_t>(Bess::UUID{})));
            std::filesystem::create_directories(path);
        }
        ~ArchiveTestTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    struct TestMigratableComp {
        int32_t value = 0;
        std::string tag;
    };

    REFLECT_BYTES(TestMigratableComp, value, tag)
} // namespace

TEST_F(SceneSimSyncTest,
       BinaryArchiveSaveLoadRoundTripPreservesSceneAndSimulation) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    ArchiveTestTempDir tmp;
    const auto filePath = tmp.path / "circuit.bproj";

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto andDef = catalog.getComponentDefinition("TestArchiveAndGate");
    if (!andDef) {
        auto regDef = makeDigitalDef("TestArchiveAndGate", 2, 1);
        regDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});
        regDef->setSimFn([](const std::shared_ptr<DigCompSimData> &state) {
            bool allHigh = !state->inputStates.empty();
            for (const auto &in : state->inputStates) {
                if (in.getLogicState() != LogicState::high) {
                    allHigh = false;
                    break;
                }
            }
            if (state->outputStates.empty()) {
                state->outputStates.resize(1);
            }
            state->outputStates[0] = PortState::digital(
                allHigh ? LogicState::high : LogicState::low);
            state->simDependants = true;
            return state;
        });
        catalog.registerComponent(regDef);
        andDef = regDef;
    }

    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    auto archive =
        session->getSubSystem<Bess::Core::ProjectArchiveService>();
    ASSERT_NE(txn, nullptr);
    ASSERT_NE(archive, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(220.f, 40.f, 0.f),
                               .compDef = andDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(460.f, 40.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_NE(gateId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    // Rename gate, grow AND gate 2 -> 3 inputs, and toggle Digital Input HIGH.
    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   execCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = gateId,
                                       .name = "MainAND3",
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   execCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = gateId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   execCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpId,
                                       .portIdx = 0,
                                   })
                    .ok);

    const auto inpOuts = Slots::collectOrderedPorts(
        state, reg, state.findEntity(inpId), PortDirection::output);
    const auto gateIns = Slots::collectOrderedPorts(
        state, reg, state.findEntity(gateId), PortDirection::input);
    const auto gateOuts = Slots::collectOrderedPorts(
        state, reg, state.findEntity(gateId), PortDirection::output);
    const auto outIns = Slots::collectOrderedPorts(
        state, reg, state.findEntity(outId), PortDirection::input);
    ASSERT_EQ(inpOuts.size(), 1u);
    ASSERT_EQ(gateIns.size(), 3u);
    ASSERT_EQ(gateOuts.size(), 1u);
    ASSERT_EQ(outIns.size(), 1u);

    const UUID inpOutId = reg.get<ECS::Comps::Id>(inpOuts[0]).id;
    const UUID gateIn0 = reg.get<ECS::Comps::Id>(gateIns[0]).id;
    const UUID gateIn1 = reg.get<ECS::Comps::Id>(gateIns[1]).id;
    const UUID gateIn2 = reg.get<ECS::Comps::Id>(gateIns[2]).id;
    const UUID gateOutId = reg.get<ECS::Comps::Id>(gateOuts[0]).id;
    const UUID outInId = reg.get<ECS::Comps::Id>(outIns[0]).id;

    // Connect Input -> Gate in0 (with custom segments), branch via nested joints
    // to Gate in1 and in2, and connect Gate out -> Output.
    const UUID mainWireId = Conns::connectPortEntities(
        *session, scene->getSceneId(), inpOutId, gateIn0);
    ASSERT_NE(mainWireId, UUID::null);
    auto &mainConn = reg.get<ECS::Comps::Connection>(state.findEntity(mainWireId));
    mainConn.hasCustomSegments = true;
    mainConn.segments = {
        {ECS::Comps::WireSegOrientation::horizontal, 55.f},
        {ECS::Comps::WireSegOrientation::vertical, 30.f},
        {ECS::Comps::WireSegOrientation::horizontal, 90.f},
    };
    mainConn.useCustomColor = true;
    mainConn.customColor = {0.2f, 0.8f, 0.4f, 1.f};
    ASSERT_TRUE(Conns::ensureConnectionRoute(
        state, reg, state.findEntity(mainWireId)));

    const auto [joint1Id, branch1Id] = Conns::createJointAndConnect(
        *session, scene->getSceneId(), mainWireId, 0u, 0.5f, gateIn1);
    ASSERT_NE(joint1Id, UUID::null);
    ASSERT_NE(branch1Id, UUID::null);

    const auto [joint2Id, branch2Id] = Conns::createJointAndConnect(
        *session, scene->getSceneId(), branch1Id, 0u, 0.5f, gateIn2);
    ASSERT_NE(joint2Id, UUID::null);
    ASSERT_NE(branch2Id, UUID::null);

    const UUID outWireId = Conns::connectPortEntities(
        *session, scene->getSceneId(), gateOutId, outInId);
    ASSERT_NE(outWireId, UUID::null);

    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(500.f, 120.f, 0.f),
                               .name = "OutProbe",
                               .probedPortId = outInId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);

    // Save project as versioned binary archive.
    EXPECT_TRUE(session->dirty());
    ASSERT_TRUE(session->saveAs(filePath));
    EXPECT_FALSE(session->dirty());
    EXPECT_TRUE(archive->isBinaryArchiveFile(filePath));

    // Editing marks the project dirty; undoing back to the save point clears
    // it, while clearing history on a dirty project keeps it dirty.
    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   execCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = gateId,
                                       .name = "TempName",
                                   })
                    .ok);
    EXPECT_TRUE(session->dirty());
    txn->undo();
    EXPECT_FALSE(session->dirty());
    txn->redo();
    EXPECT_TRUE(session->dirty());
    session->clearHist();
    EXPECT_TRUE(session->dirty());

    // Starting a new project should clear Scene back to an empty registry.
    ASSERT_TRUE(session->newProj("Fresh"));
    auto freshScene = session->scenes().getActiveScene();
    ASSERT_NE(freshScene, nullptr);
    EXPECT_EQ(freshScene->getSceneState()->getRegistry().storage<entt::entity>().free_list(),
              0u);

    // Load binary archive back and verify full Scene + SimEngine fidelity.
    ASSERT_TRUE(session->load(filePath));
    EXPECT_FALSE(session->dirty());
    EXPECT_FALSE(txn->canUndo());

    auto loadedScene = session->scenes().getActiveScene();
    ASSERT_NE(loadedScene, nullptr);
    ASSERT_NE(loadedScene->getSceneState(), nullptr);
    auto &loadedState = *loadedScene->getSceneState();
    auto &loadedReg = loadedState.getRegistry();

    const entt::entity loadedGate = loadedState.findEntity(gateId);
    ASSERT_TRUE(loadedGate != entt::null && loadedReg.valid(loadedGate));
    EXPECT_EQ(loadedReg.get<ECS::Comps::Label>(loadedGate).text, "MainAND3");

    const auto &loadedGateHandle =
        loadedReg.get<ECS::Comps::SimEngineHandle>(loadedGate);
    ASSERT_NE(loadedGateHandle.def, nullptr);
    EXPECT_EQ(loadedGateHandle.def->getInputPortDescriptor().portCount(), 3u);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  loadedState, loadedReg, loadedGate, PortDirection::input)
                  .size(),
              3u);

    const entt::entity loadedWire = loadedState.findEntity(mainWireId);
    ASSERT_TRUE(loadedWire != entt::null);
    const auto &loadedConn = loadedReg.get<ECS::Comps::Connection>(loadedWire);
    EXPECT_TRUE(loadedConn.hasCustomSegments);
    EXPECT_EQ(loadedConn.segments.size(), 3u);
    EXPECT_TRUE(loadedConn.useCustomColor);
    EXPECT_NEAR(loadedConn.customColor.g, 0.8f, 0.001f);
    EXPECT_TRUE(loadedConn.joints.contains(joint1Id));

    const entt::entity loadedJoint2 = loadedState.findEntity(joint2Id);
    ASSERT_TRUE(loadedJoint2 != entt::null);
    EXPECT_EQ(
        loadedReg.get<ECS::Comps::ConnectionJoint>(loadedJoint2).hostConnectionId,
        branch1Id);

    const entt::entity loadedProbe = loadedState.findEntity(probeId);
    ASSERT_TRUE(loadedProbe != entt::null);
    EXPECT_EQ(loadedReg.get<ECS::Comps::PortProbe>(loadedProbe).probedPortId,
              outInId);

    // Verify simulation starts stopped on load, and once started propagates
    // HIGH from the loaded Digital Input through the 3-input AND gate to
    // Digital Output.
    EXPECT_EQ(session->sim().getSimulationState(), SimulationState::stopped);
    session->sim().setSimulationState(SimulationState::running);

    ECS::Systems::SimSyncSystem syncSys;
    const entt::entity loadedOutPort = loadedState.findEntity(outInId);
    ASSERT_TRUE(loadedOutPort != entt::null);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    LogicState observed = LogicState::unknown;
    while (std::chrono::steady_clock::now() < deadline) {
        syncSys.sync(loadedReg, session->sim(), &loadedState);
        if (const auto *outCache =
                loadedReg.try_get<ECS::Comps::PortStateCache>(loadedOutPort)) {
            observed = outCache->state.getLogicState();
            if (observed == LogicState::high) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    session->sim().setSimulationState(SimulationState::stopped);
    EXPECT_EQ(observed, LogicState::high);
}

TEST_F(SceneSimSyncTest,
       BinaryArchiveDetectsCorruptionSkipsUnknownsAndRunsMigrators) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    ArchiveTestTempDir tmp;
    const auto validPath = tmp.path / "valid.bproj";
    const auto corruptPath = tmp.path / "corrupt.bproj";

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto archive =
        session->getSubSystem<Bess::Core::ProjectArchiveService>();
    ASSERT_NE(archive, nullptr);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    ASSERT_NE(inpDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(10.f, 20.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_TRUE(session->saveAs(validPath));

    // Corrupted payload bytes should fail CRC32 and leave the live scene intact.
    Bess::Core::Utils::Buffer raw;
    ASSERT_TRUE(archive->readFile(validPath, raw, 1024 * 1024));
    ASSERT_GT(raw.size(), Bess::Core::ProjectArchiveService::kHeaderSize + 4);
    raw.bytes()[raw.size() - 1] ^= 0xFF;
    ASSERT_TRUE(archive->writeFile(corruptPath, raw, 1024 * 1024));

    const auto badStatus = session->load(corruptPath);
    EXPECT_FALSE(badStatus);
    EXPECT_EQ(badStatus.err(), Bess::Err::parse);
    EXPECT_TRUE(session->scenes()
                    .getActiveScene()
                    ->getSceneState()
                    ->findEntity(inpId) != entt::null);

    // Unknown components (e.g. from an unloaded plugin) are skipped while
    // surrounding known components on the same entity still load.
    Bess::Core::Utils::Buffer customSceneBuf;
    const uint64_t sceneUuid = static_cast<uint64_t>(Bess::UUID{});
    const uint64_t entUuid = static_cast<uint64_t>(Bess::UUID{});
    Bess::Core::Utils::writeBytes(customSceneBuf, sceneUuid);
    Bess::Core::Utils::writeBytes(customSceneBuf, std::string("components"));
    Bess::Core::Utils::writeBytes(customSceneBuf, uint64_t{0});
    Bess::Core::Utils::writeBytes(customSceneBuf, uint64_t{0});
    Bess::Core::Utils::writeBytes(customSceneBuf, uint32_t{1});
    Bess::Core::Utils::writeBytes(customSceneBuf, entUuid);
    Bess::Core::Utils::writeBytes(customSceneBuf, uint16_t{3});

    // core.Id
    {
        Bess::Core::Utils::Buffer idBuf;
        ECS::Comps::Id idComp{Bess::UUID(entUuid)};
        ECS::Comps::writeBytes(idBuf, idComp);
        Bess::Core::Utils::writeBytes(customSceneBuf, std::string("core.Id"));
        Bess::Core::Utils::writeBytes(customSceneBuf, uint16_t{1});
        Bess::Core::Utils::writeBytes(
            customSceneBuf, static_cast<uint32_t>(idBuf.size()));
        customSceneBuf.write(idBuf.bytes(), idBuf.size());
    }
    // Unloaded plugin component (must be skipped cleanly).
    {
        const std::array<char, 7> dummyPayload{'P', 'L', 'U', 'G', 'I', 'N', '!'};
        Bess::Core::Utils::writeBytes(
            customSceneBuf, std::string("unloaded_plugin.FutureData"));
        Bess::Core::Utils::writeBytes(customSceneBuf, uint16_t{9});
        Bess::Core::Utils::writeBytes(
            customSceneBuf, static_cast<uint32_t>(dummyPayload.size()));
        customSceneBuf.write(dummyPayload.data(), dummyPayload.size());
    }
    // core.Label
    {
        Bess::Core::Utils::Buffer lblBuf;
        ECS::Comps::Label lblComp{"SurvivedUnknownComp"};
        ECS::Comps::writeBytes(lblBuf, lblComp);
        Bess::Core::Utils::writeBytes(customSceneBuf,
                                      std::string("core.Label"));
        Bess::Core::Utils::writeBytes(customSceneBuf, uint16_t{1});
        Bess::Core::Utils::writeBytes(
            customSceneBuf, static_cast<uint32_t>(lblBuf.size()));
        customSceneBuf.write(lblBuf.bytes(), lblBuf.size());
    }

    auto scratchScene = std::make_shared<Bess::Core::Canvas::ComponentsScene>();
    scratchScene->init();
    ASSERT_TRUE(Bess::Core::Canvas::SceneBinarySerializer::decodeScene(
        customSceneBuf, *scratchScene, nullptr));
    const entt::entity decodedEnt =
        scratchScene->getSceneState()->findEntity(Bess::UUID(entUuid));
    ASSERT_TRUE(decodedEnt != entt::null);
    EXPECT_EQ(scratchScene->getSceneState()
                  ->getRegistry()
                  .get<ECS::Comps::Label>(decodedEnt)
                  .text,
              "SurvivedUnknownComp");
    scratchScene->destroy();

    // Schema migrators upgrade older component payloads in place.
    const uint32_t migTid = ECS::Comps::registerComponent<TestMigratableComp>(
        "test.MigratableComp", true, 1, true);
    ASSERT_TRUE(ECS::Comps::setComponentMigrationFn(
        "test.MigratableComp",
        2,
        [](Bess::Core::Utils::Buffer &buf, uint16_t storedVer, void *ptr) {
            if (storedVer != 1) {
                return false;
            }
            auto *comp = static_cast<TestMigratableComp *>(ptr);
            Bess::Core::Utils::readBytes(buf, comp->value);
            comp->tag = "migrated-from-v1";
            return true;
        }));

    Bess::Core::Utils::Buffer v1Payload;
    Bess::Core::Utils::writeBytes(v1Payload, int32_t{42});
    TestMigratableComp migrated{};
    EXPECT_TRUE(
        ECS::Comps::readBytesVersionedByTId(migTid, v1Payload, 1, &migrated));
    EXPECT_EQ(migrated.value, 42);
    EXPECT_EQ(migrated.tag, "migrated-from-v1");
    EXPECT_EQ(v1Payload.remaining(), 0u);
}

TEST_F(SceneSimSyncTest,
       CopyPasteCutDuplicatePreservesInternalTopologyAndIsUndoable) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto inpDef = makeDigitalDef("ClipInp", 0, 1);
    inpDef->setBehaviorType(ComponentBehaviorType::input);
    auto gateDef = makeDigitalDef("ClipGate", 2, 1);
    gateDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});
    auto outDef = makeDigitalDef("ClipOut", 1, 0);
    outDef->setBehaviorType(ComponentBehaviorType::output);

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(420.f, 0.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_NE(gateId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    // Grow gate to 3 inputs and set input HIGH.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   execCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = gateId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   execCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpId,
                                       .portIdx = 0,
                                   })
                    .ok);

    const auto inpOuts = Slots::collectOrderedPorts(
        state, reg, state.findEntity(inpId), PortDirection::output);
    const auto gateIns = Slots::collectOrderedPorts(
        state, reg, state.findEntity(gateId), PortDirection::input);
    const auto gateOuts = Slots::collectOrderedPorts(
        state, reg, state.findEntity(gateId), PortDirection::output);
    const auto outIns = Slots::collectOrderedPorts(
        state, reg, state.findEntity(outId), PortDirection::input);

    const UUID inpOutId = reg.get<ECS::Comps::Id>(inpOuts[0]).id;
    const UUID gateIn0 = reg.get<ECS::Comps::Id>(gateIns[0]).id;
    const UUID gateIn1 = reg.get<ECS::Comps::Id>(gateIns[1]).id;
    const UUID gateOutId = reg.get<ECS::Comps::Id>(gateOuts[0]).id;
    const UUID outInId = reg.get<ECS::Comps::Id>(outIns[0]).id;

    // Internal wire + joint branch between Input and Gate, plus external wire
    // from Gate -> Output (Output will remain unselected!).
    const UUID internalWire = Conns::connectPortEntities(
        *session, scene->getSceneId(), inpOutId, gateIn0);
    ASSERT_NE(internalWire, UUID::null);
    const auto [jointId, branchWire] = Conns::createJointAndConnect(
        *session, scene->getSceneId(), internalWire, 0u, 0.5f, gateIn1);
    ASSERT_NE(jointId, UUID::null);
    ASSERT_NE(branchWire, UUID::null);

    const UUID externalWire = Conns::connectPortEntities(
        *session, scene->getSceneId(), gateOutId, outInId);
    ASSERT_NE(externalWire, UUID::null);

    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(100.f, 80.f, 0.f),
                               .name = "ClipProbe",
                               .probedPortId = gateOutId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);

    // Select Input, Gate, and Probe (leaving Output unselected).
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(inpId));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(gateId));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(probeId));

    // Copy, then delete originals to prove clipboard is self-contained.
    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx).ok);
    EXPECT_TRUE(state.findEntity(inpId) == entt::null);
    EXPECT_TRUE(state.findEntity(gateId) == entt::null);

    const size_t entitiesBeforePaste =
        reg.storage<entt::entity>().free_list();

    // Paste into the scene.
    const auto pasteRes = actions.executeAction("scene.paste", execCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedRoots = pasteRes.valueOr(std::vector<UUID>{});
    // Input + Gate + Probe + internalWire + branchWire + joint = 6 root ents.
    EXPECT_EQ(pastedRoots.size(), 6u);

    entt::entity pastedInp = entt::null;
    entt::entity pastedGate = entt::null;
    entt::entity pastedProbe = entt::null;
    size_t pastedConns = 0;
    size_t pastedJoints = 0;
    for (const UUID &rid : pastedRoots) {
        EXPECT_NE(rid, inpId);
        EXPECT_NE(rid, gateId);
        EXPECT_NE(rid, probeId);
        const entt::entity e = state.findEntity(rid);
        ASSERT_TRUE(e != entt::null && reg.valid(e));
        EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(e));
        if (const auto *h = reg.try_get<ECS::Comps::SimEngineHandle>(e);
            h && h->def) {
            if (h->def->getName() == "ClipInp") {
                pastedInp = e;
            } else if (h->def->getName() == "ClipGate") {
                pastedGate = e;
            }
        } else if (reg.all_of<ECS::Comps::PortProbe>(e)) {
            pastedProbe = e;
        } else if (reg.all_of<ECS::Comps::Connection>(e)) {
            ++pastedConns;
        } else if (reg.all_of<ECS::Comps::ConnectionJoint>(e)) {
            ++pastedJoints;
        }
    }

    ASSERT_TRUE(pastedInp != entt::null);
    ASSERT_TRUE(pastedGate != entt::null);
    ASSERT_TRUE(pastedProbe != entt::null);
    EXPECT_EQ(pastedConns, 2u);  // internalWire + branchWire (external stripped)
    EXPECT_EQ(pastedJoints, 1u); // joint preserved

    // Verify resized 3-input gate, HIGH input state, probe attachment, and
    // stripped external wire on gate's output port.
    const auto &pastedGateHandle =
        reg.get<ECS::Comps::SimEngineHandle>(pastedGate);
    ASSERT_NE(pastedGateHandle.def, nullptr);
    EXPECT_EQ(pastedGateHandle.def->getInputPortDescriptor().portCount(), 3u);

    const auto pastedGateOuts = Slots::collectOrderedPorts(
        state, reg, pastedGate, PortDirection::output);
    ASSERT_EQ(pastedGateOuts.size(), 1u);
    const UUID pastedGateOutId = reg.get<ECS::Comps::Id>(pastedGateOuts[0]).id;
    EXPECT_TRUE(reg.get<ECS::Comps::PortConnections>(pastedGateOuts[0])
                    .connections.empty());
    EXPECT_EQ(reg.get<ECS::Comps::PortProbe>(pastedProbe).probedPortId,
              pastedGateOutId);

    const auto &pastedInpHandle =
        reg.get<ECS::Comps::SimEngineHandle>(pastedInp);
    const PortRef pastedInpRef{
        .componentId = pastedInpHandle.simId,
        .direction = PortDirection::output,
        .signalKind = SignalKind::digital,
        .index = 0,
    };
    EXPECT_EQ(session->sim().getPortState(pastedInpRef).getLogicState(),
              LogicState::high);
    EXPECT_NEAR(reg.get<ECS::Comps::Transform>(pastedInp).position.x,
                28.f,
                0.01f);

    const UUID pastedInpId = reg.get<ECS::Comps::Id>(pastedInp).id;
    const UUID pastedGateId = reg.get<ECS::Comps::Id>(pastedGate).id;

    // Ctrl+D should use its own local clipboard instead of wiping Ctrl+C.
    const size_t clipCountBeforeDup =
        Bess::Core::Canvas::SceneClipboard::instance().entityCount();
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(pastedInp);
    const auto dupRes = actions.executeAction("scene.duplicate", execCtx);
    ASSERT_TRUE(dupRes.ok);
    EXPECT_EQ(Bess::Core::Canvas::SceneClipboard::instance().entityCount(),
              clipCountBeforeDup);

    // Undo duplicate, then undo paste -> back to exact entity count before paste.
    txn->undo();
    txn->undo();
    EXPECT_EQ(reg.storage<entt::entity>().free_list(), entitiesBeforePaste);

    // Redo paste and verify restored sim input state, parent handles, and caches.
    txn->redo();
    EXPECT_GT(reg.storage<entt::entity>().free_list(), entitiesBeforePaste);
    const entt::entity redoneInp = state.findEntity(pastedInpId);
    const entt::entity redoneGate = state.findEntity(pastedGateId);
    ASSERT_TRUE(redoneInp != entt::null && reg.valid(redoneInp));
    ASSERT_TRUE(redoneGate != entt::null && reg.valid(redoneGate));
    EXPECT_EQ(
        session->sim()
            .getPortState(PortRef{
                .componentId =
                    reg.get<ECS::Comps::SimEngineHandle>(redoneInp).simId,
                .direction = PortDirection::output,
                .signalKind = SignalKind::digital,
                .index = 0,
            })
            .getLogicState(),
        LogicState::high);
    const auto redoneGateIns = Slots::collectOrderedPorts(
        state, reg, redoneGate, PortDirection::input);
    ASSERT_EQ(redoneGateIns.size(), 3u);
    EXPECT_EQ(reg.get<ECS::Comps::Parent>(redoneGateIns[0]).entId, redoneGate);
    EXPECT_TRUE(reg.all_of<ECS::Comps::PortStateCache>(redoneGateIns[0]));

    // Copying a bare wire without its endpoint nodes is refused and leaves the
    // existing clipboard intact.
    entt::entity loneWire = entt::null;
    for (const UUID &rid : pastedRoots) {
        const entt::entity e = state.findEntity(rid);
        if (e != entt::null && reg.all_of<ECS::Comps::Connection>(e)) {
            loneWire = e;
            break;
        }
    }
    ASSERT_TRUE(loneWire != entt::null);
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(loneWire);
    EXPECT_FALSE(actions.executeAction("scene.copy", execCtx).ok);
    EXPECT_EQ(Bess::Core::Canvas::SceneClipboard::instance().entityCount(),
              clipCountBeforeDup);

    reg.clear<ECS::Comps::Selected>();
    for (const UUID &rid : pastedRoots) {
        const entt::entity e = state.findEntity(rid);
        if (e != entt::null && reg.valid(e)) {
            reg.emplace<ECS::Comps::Selected>(e);
        }
    }
    ASSERT_TRUE(actions.executeAction("scene.cut", execCtx).ok);
    EXPECT_EQ(reg.storage<entt::entity>().free_list(), entitiesBeforePaste);
    ASSERT_TRUE(actions.executeAction("scene.paste", execCtx).ok);
    EXPECT_GT(reg.storage<entt::entity>().free_list(), entitiesBeforePaste);
}

namespace {
    std::shared_ptr<Bess::SimEngine::Drivers::CompDef> getOrRegisterTestNotDef() {
        auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
        if (auto def = catalog.getComponentDefinition("TestModuleNotGate")) {
            return def;
        }
        auto regDef = makeDigitalDef("TestModuleNotGate", 1, 1);
        regDef->setSimFn([](const std::shared_ptr<DigCompSimData> &state) {
            const bool isHigh = !state->inputStates.empty() &&
                                state->inputStates[0].getLogicState() ==
                                    LogicState::high;
            if (state->outputStates.empty()) {
                state->outputStates.resize(1);
            }
            state->outputStates[0] = PortState::digital(
                isHigh ? LogicState::low : LogicState::high);
            state->simDependants = true;
            return state;
        });
        catalog.registerComponent(regDef);
        return regDef;
    }

    std::shared_ptr<Bess::SimEngine::Drivers::CompDef> getOrRegisterTestAndDef() {
        auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
        if (auto def = catalog.getComponentDefinition("TestModuleAndGate")) {
            return def;
        }
        auto regDef = makeDigitalDef("TestModuleAndGate", 2, 1);
        regDef->setInputSlotsInfo({SlotsGroupType::input, true, 2, {}, {}});
        regDef->setSimFn([](const std::shared_ptr<DigCompSimData> &state) {
            bool allHigh = !state->inputStates.empty();
            for (const auto &in : state->inputStates) {
                if (in.getLogicState() != LogicState::high) {
                    allHigh = false;
                    break;
                }
            }
            if (state->outputStates.empty()) {
                state->outputStates.resize(1);
            }
            state->outputStates[0] = PortState::digital(
                allHigh ? LogicState::high : LogicState::low);
            state->simDependants = true;
            return state;
        });
        catalog.registerComponent(regDef);
        return regDef;
    }

    LogicState waitForPortLogicState(Bess::ProjectSession &session,
                                     Bess::Core::Canvas::ISceneState &state,
                                     const UUID &portEntityId,
                                     LogicState expected,
                                     int timeoutMs = 500) {
        auto &sim = session.sim();
        auto &reg = state.getRegistry();
        const bool wasRunning =
            sim.getSimulationState() == SimulationState::running;
        if (!wasRunning) {
            sim.setSimulationState(SimulationState::running);
        }

        ECS::Systems::SimSyncSystem syncSys;
        const entt::entity portEnt = state.findEntity(portEntityId);
        LogicState observed = LogicState::unknown;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            syncSys.invalidate();
            syncSys.sync(reg, sim, &state);
            if (portEnt != entt::null && reg.valid(portEnt)) {
                if (const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(portEnt)) {
                    observed = cache->state.getLogicState();
                    if (observed == expected) {
                        break;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        if (!wasRunning) {
            sim.setSimulationState(SimulationState::stopped);
        }
        return observed;
    }
} // namespace

TEST_F(SceneSimSyncTest, ModuleCreateNavigateResizeAndPropagateSignalEndToEnd) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    auto notDef = getOrRegisterTestNotDef();
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);
    ASSERT_NE(notDef, nullptr);

    auto &rootState = *scene->getSceneState();
    auto &rootReg = rootState.getRegistry();
    const UUID rootSceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto rootCtx =
        ActionSys::ActionExecCtx::forScene(session, &rootState, rootSceneId);

    // Create empty module and verify scene hierarchy metadata.
    const UUID modId =
        actions
            .executeAction("scene.create_module",
                           rootCtx,
                           Actions::CreateModulePayload{
                               .pos = glm::vec3(120.f, 40.f, 0.f),
                               .name = "InverterMod",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(modId, UUID::null);

    const entt::entity modEnt = rootState.findEntity(modId);
    ASSERT_TRUE(modEnt != entt::null && rootReg.valid(modEnt));
    ASSERT_TRUE(rootReg.all_of<ECS::Comps::Module>(modEnt));
    const auto modComp = rootReg.get<ECS::Comps::Module>(modEnt);
    ASSERT_NE(modComp.innerSceneId, UUID::null);
    ASSERT_NE(modComp.inputEntityId, UUID::null);
    ASSERT_NE(modComp.outputEntityId, UUID::null);

    auto innerScene = session->scenes().getSceneForModule(modId);
    ASSERT_NE(innerScene, nullptr);
    EXPECT_EQ(innerScene->getSceneId(), modComp.innerSceneId);
    EXPECT_EQ(innerScene->getParentSceneId(), rootSceneId);
    EXPECT_EQ(innerScene->getModuleEntityId(), modId);
    EXPECT_FALSE(innerScene->isRootScene());

    // Enter -> verify breadcrumb path -> Exit -> Re-enter via open_scene.
    ASSERT_TRUE(actions
                    .executeAction("scene.enter_module",
                                   rootCtx,
                                   Actions::EnterModulePayload{
                                       .moduleEntityId = modId,
                                   })
                    .ok);
    EXPECT_EQ(session->scenes().getActiveSceneId(), modComp.innerSceneId);
    const auto breadcrumb =
        session->scenes().getScenePathToRoot(modComp.innerSceneId);
    ASSERT_EQ(breadcrumb.size(), 2u);
    EXPECT_EQ(breadcrumb[0], rootSceneId);
    EXPECT_EQ(breadcrumb[1], modComp.innerSceneId);

    auto &innerState = *innerScene->getSceneState();
    auto &innerReg = innerState.getRegistry();
    auto innerCtx = ActionSys::ActionExecCtx::forScene(
        session, &innerState, modComp.innerSceneId);

    ASSERT_TRUE(actions.executeAction("scene.exit_module", innerCtx).ok);
    EXPECT_EQ(session->scenes().getActiveSceneId(), rootSceneId);
    ASSERT_TRUE(actions
                    .executeAction("scene.open_scene",
                                   rootCtx,
                                   Actions::OpenScenePayload{
                                       .sceneId = modComp.innerSceneId,
                                   })
                    .ok);
    EXPECT_EQ(session->scenes().getActiveSceneId(), modComp.innerSceneId);

    // Module boundaries cannot be deleted or copied.
    const entt::entity bndInEnt = innerState.findEntity(modComp.inputEntityId);
    const entt::entity bndOutEnt = innerState.findEntity(modComp.outputEntityId);
    ASSERT_TRUE(bndInEnt != entt::null && bndOutEnt != entt::null);
    innerReg.clear<ECS::Comps::Selected>();
    innerReg.emplace<ECS::Comps::Selected>(bndInEnt);
    innerReg.emplace<ECS::Comps::Selected>(bndOutEnt);
    EXPECT_FALSE(actions.executeAction("scene.copy", innerCtx).ok);
    (void)actions.executeAction("scene.del_sel", innerCtx);
    EXPECT_TRUE(innerState.findEntity(modComp.inputEntityId) != entt::null);
    EXPECT_TRUE(innerState.findEntity(modComp.outputEntityId) != entt::null);

    // Growing inner Module Input / Output mirrors onto the enclosing Module.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.inputEntityId,
                                       .direction = PortDirection::output,
                                       .delta = 1,
                                   })
                    .ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  innerState, innerReg, bndInEnt, PortDirection::output)
                  .size(),
              2u);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              2u);
    EXPECT_EQ(session->sim()
                  .getComponentDefinition(
                      rootReg.get<ECS::Comps::SimEngineHandle>(modEnt).simId)
                  ->getInputPortDescriptor()
                  .portCount(),
              2u);

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.outputEntityId,
                                       .direction = PortDirection::input,
                                       .delta = 1,
                                   })
                    .ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::output)
                  .size(),
              2u);

    // Renaming a boundary port updates the matching outer Module port and is
    // undoable across both scenes.
    const auto bndInPorts = Slots::collectOrderedPorts(
        innerState, innerReg, bndInEnt, PortDirection::output);
    const auto outerModInPorts = Slots::collectOrderedPorts(
        rootState, rootReg, modEnt, PortDirection::input);
    const UUID bndInPort0Id = innerReg.get<ECS::Comps::Id>(bndInPorts[0]).id;
    const std::string origOuterLbl =
        rootReg.get<ECS::Comps::Label>(outerModInPorts[0]).text;

    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   innerCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = bndInPort0Id,
                                       .name = "CLK",
                                   })
                    .ok);
    EXPECT_EQ(rootReg.get<ECS::Comps::Label>(outerModInPorts[0]).text, "CLK");
    txn->undo();
    EXPECT_EQ(rootReg.get<ECS::Comps::Label>(outerModInPorts[0]).text,
              origOuterLbl);
    txn->redo();
    EXPECT_EQ(rootReg.get<ECS::Comps::Label>(outerModInPorts[0]).text, "CLK");

    // Shrinking mirrors onto outer Module and supports Undo/Redo.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.inputEntityId,
                                       .direction = PortDirection::output,
                                       .delta = -1,
                                   })
                    .ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              1u);
    txn->undo();
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              2u);
    txn->redo();
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              1u);

    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.outputEntityId,
                                       .direction = PortDirection::input,
                                       .delta = -1,
                                   })
                    .ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::output)
                  .size(),
              1u);

    // Wire Module Input -> NOT -> Module Output inside innerScene.
    const UUID notId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           innerCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = notDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(notId, UUID::null);
    const entt::entity notEnt = innerState.findEntity(notId);
    const UUID notInId =
        innerReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                innerState, innerReg, notEnt, PortDirection::input)[0])
            .id;
    const UUID notOutId =
        innerReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                innerState, innerReg, notEnt, PortDirection::output)[0])
            .id;
    const UUID bndOutPort0Id =
        innerReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                innerState, innerReg, bndOutEnt, PortDirection::input)[0])
            .id;

    ASSERT_NE(Conns::connectPortEntities(
                  *session, modComp.innerSceneId, bndInPort0Id, notInId),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session, modComp.innerSceneId, notOutId, bndOutPort0Id),
              UUID::null);

    // Wire Digital Input -> InverterMod -> Digital Output in rootScene.
    const UUID extInpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(-120.f, 40.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID extOutId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(360.f, 40.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(extInpId, UUID::null);
    ASSERT_NE(extOutId, UUID::null);

    const UUID extInpPortId =
        rootReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                rootState, rootReg, rootState.findEntity(extInpId), PortDirection::output)[0])
            .id;
    const UUID modIn0Id =
        rootReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                rootState, rootReg, modEnt, PortDirection::input)[0])
            .id;
    const UUID modOut0Id =
        rootReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                rootState, rootReg, modEnt, PortDirection::output)[0])
            .id;
    const UUID extOutPortId =
        rootReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                rootState, rootReg, rootState.findEntity(extOutId), PortDirection::input)[0])
            .id;

    ASSERT_NE(Conns::connectPortEntities(
                  *session, rootSceneId, extInpPortId, modIn0Id),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session, rootSceneId, modOut0Id, extOutPortId),
              UUID::null);

    // Input LOW -> NOT -> Output HIGH; toggle Input HIGH -> Output LOW.
    EXPECT_EQ(waitForPortLogicState(
                  *session, rootState, extOutPortId, LogicState::high),
              LogicState::high);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = extInpId,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(
                  *session, rootState, extOutPortId, LogicState::low),
              LogicState::low);

    // Deleting an internal wire attached to Module Input must never auto-shrink
    // the module's public pin count, and shrinking without allowDisconnect must
    // refuse when the outer Module pin is still wired.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.inputEntityId,
                                       .direction = PortDirection::output,
                                       .delta = 1,
                                   })
                    .ok);
    const UUID bndInPort1Id =
        innerReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                innerState, innerReg, bndInEnt, PortDirection::output)[1])
            .id;
    const UUID modIn1Id =
        rootReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                rootState, rootReg, modEnt, PortDirection::input)[1])
            .id;
    const UUID extraNotId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           innerCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 80.f, 0.f),
                               .compDef = notDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(extraNotId, UUID::null);
    const UUID extraNotInId =
        innerReg
            .get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                innerState, innerReg, innerState.findEntity(extraNotId), PortDirection::input)[0])
            .id;
    const UUID innerPin1Wire = Conns::connectPortEntities(
        *session, modComp.innerSceneId, bndInPort1Id, extraNotInId);
    ASSERT_NE(innerPin1Wire, UUID::null);
    const UUID outerPin1Wire = Conns::connectPortEntities(
        *session, rootSceneId, extInpPortId, modIn1Id);
    ASSERT_NE(outerPin1Wire, UUID::null);

    // Delete inner wire -> pin 1 must stay on both Module Input and outer Module.
    innerReg.clear<ECS::Comps::Selected>();
    innerReg.emplace<ECS::Comps::Selected>(innerState.findEntity(innerPin1Wire));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", innerCtx).ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  innerState, innerReg, bndInEnt, PortDirection::output)
                  .size(),
              2u);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              2u);
    EXPECT_TRUE(rootState.findEntity(outerPin1Wire) != entt::null);

    // Non-forced shrink must refuse while outer Module pin 1 is wired.
    EXPECT_FALSE(actions
                     .executeAction("scene.resize_port_side",
                                    innerCtx,
                                    Actions::ResizePortSidePayload{
                                        .entityId = modComp.inputEntityId,
                                        .direction = PortDirection::output,
                                        .delta = -1,
                                        .allowDisconnect = false,
                                    })
                     .ok);
    EXPECT_TRUE(rootState.findEntity(outerPin1Wire) != entt::null);

    // Forced shrink removes pin 1 + outer wire, and Undo restores both cleanly.
    ASSERT_TRUE(actions
                    .executeAction("scene.resize_port_side",
                                   innerCtx,
                                   Actions::ResizePortSidePayload{
                                       .entityId = modComp.inputEntityId,
                                       .direction = PortDirection::output,
                                       .delta = -1,
                                       .allowDisconnect = true,
                                   })
                    .ok);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              1u);
    EXPECT_TRUE(rootState.findEntity(outerPin1Wire) == entt::null);
    txn->undo();
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              2u);
    EXPECT_TRUE(rootState.findEntity(outerPin1Wire) != entt::null);
}

TEST_F(SceneSimSyncTest,
       ConvertSelectionToModulePreservesBoundaryWiresAndIsUndoable) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    auto andDef = getOrRegisterTestAndDef();
    auto notDef = getOrRegisterTestNotDef();
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);
    ASSERT_NE(andDef, nullptr);
    ASSERT_NE(notDef, nullptr);

    auto &rootState = *scene->getSceneState();
    auto &rootReg = rootState.getRegistry();
    const UUID rootSceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto rootCtx =
        ActionSys::ActionExecCtx::forScene(session, &rootState, rootSceneId);

    auto addNode = [&](const std::shared_ptr<Bess::SimEngine::Drivers::CompDef> &def,
                       float x,
                       float y) {
        return actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(x, y, 0.f),
                               .compDef = def,
                           })
            .valueOr(UUID::null);
    };

    const UUID inpAId = addNode(inpDef, -220.f, -60.f);
    const UUID inpBId = addNode(inpDef, -220.f, 60.f);
    const UUID andId = addNode(andDef, 0.f, 0.f);
    const UUID notId = addNode(notDef, 160.f, 0.f);
    const UUID out1Id = addNode(outDef, 360.f, -50.f);
    const UUID out2Id = addNode(outDef, 360.f, 50.f);
    ASSERT_NE(inpAId, UUID::null);
    ASSERT_NE(inpBId, UUID::null);
    ASSERT_NE(andId, UUID::null);
    ASSERT_NE(notId, UUID::null);
    ASSERT_NE(out1Id, UUID::null);
    ASSERT_NE(out2Id, UUID::null);

    auto portId = [&](const UUID &nodeId, PortDirection dir, size_t idx) {
        const auto ports = Slots::collectOrderedPorts(
            rootState, rootReg, rootState.findEntity(nodeId), dir);
        return rootReg.get<ECS::Comps::Id>(ports.at(idx)).id;
    };

    const UUID inpAPort = portId(inpAId, PortDirection::output, 0);
    const UUID inpBPort = portId(inpBId, PortDirection::output, 0);
    const UUID andIn0 = portId(andId, PortDirection::input, 0);
    const UUID andIn1 = portId(andId, PortDirection::input, 1);
    const UUID andOut0 = portId(andId, PortDirection::output, 0);
    const UUID notIn0 = portId(notId, PortDirection::input, 0);
    const UUID notOut0 = portId(notId, PortDirection::output, 0);
    const UUID out1In0 = portId(out1Id, PortDirection::input, 0);
    const UUID out2In0 = portId(out2Id, PortDirection::input, 0);

    ASSERT_NE(Conns::connectPortEntities(*session, rootSceneId, inpAPort, andIn0),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(*session, rootSceneId, inpBPort, andIn1),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(*session, rootSceneId, andOut0, notIn0),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(*session, rootSceneId, notOut0, out1In0),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(*session, rootSceneId, notOut0, out2In0),
              UUID::null);

    // Drive A=1, B=1 -> NAND outputs LOW on both fan-out outputs.
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpAId,
                                       .portIdx = 0,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpBId,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::low),
              LogicState::low);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out2In0, LogicState::low),
              LogicState::low);

    // Select AND + NOT and convert into a module.
    rootReg.clear<ECS::Comps::Selected>();
    rootReg.emplace<ECS::Comps::Selected>(rootState.findEntity(andId));
    rootReg.emplace<ECS::Comps::Selected>(rootState.findEntity(notId));

    const UUID modId =
        actions
            .executeAction("scene.create_module_from_selection",
                           rootCtx,
                           Actions::CreateModuleFromSelectionPayload{
                               .name = "NANDMod",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(modId, UUID::null);

    EXPECT_TRUE(rootState.findEntity(andId) == entt::null);
    EXPECT_TRUE(rootState.findEntity(notId) == entt::null);
    const entt::entity modEnt = rootState.findEntity(modId);
    ASSERT_TRUE(modEnt != entt::null && rootReg.valid(modEnt));
    EXPECT_TRUE(rootReg.all_of<ECS::Comps::Selected>(modEnt));

    // Fan-out on NOT.out0 -> {out1, out2} should collapse into 1 output pin;
    // two distinct drivers A, B produce 2 input pins.
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::input)
                  .size(),
              2u);
    EXPECT_EQ(Slots::collectOrderedPorts(
                  rootState, rootReg, modEnt, PortDirection::output)
                  .size(),
              1u);

    const UUID innerSceneId = rootReg.get<ECS::Comps::Module>(modEnt).innerSceneId;
    auto innerScene = session->scenes().getSceneWithId(innerSceneId);
    ASSERT_NE(innerScene, nullptr);
    EXPECT_TRUE(innerScene->getSceneState()->findEntity(andId) != entt::null);
    EXPECT_TRUE(innerScene->getSceneState()->findEntity(notId) != entt::null);

    // Verify NAND behavior through the wrapped module.
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::low),
              LogicState::low);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpAId,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out2In0, LogicState::high),
              LogicState::high);

    // Restore inpA HIGH (toggle_input is live-sim, not a transaction), then
    // undo create_module_from_selection in a single undo step.
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inpAId,
                                       .portIdx = 0,
                                   })
                    .ok);
    txn->undo();

    EXPECT_TRUE(rootState.findEntity(modId) == entt::null);
    EXPECT_EQ(session->scenes().getSceneWithId(innerSceneId), nullptr);
    EXPECT_TRUE(rootState.findEntity(andId) != entt::null);
    EXPECT_TRUE(rootState.findEntity(notId) != entt::null);

    // Verify original restored wires simulate properly (A=1,B=1 -> LOW; toggle A -> HIGH).
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::low),
              LogicState::low);
    session->sim().setOutputPortState(
        rootReg.get<ECS::Comps::SimEngineHandle>(rootState.findEntity(inpAId)).simId,
        0,
        PortState::digital(LogicState::low));
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);
    session->sim().setOutputPortState(
        rootReg.get<ECS::Comps::SimEngineHandle>(rootState.findEntity(inpAId)).simId,
        0,
        PortState::digital(LogicState::high));
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::low),
              LogicState::low);

    // Redo create_module_from_selection and confirm wrapped simulation works again.
    txn->redo();
    EXPECT_TRUE(rootState.findEntity(modId) != entt::null);
    EXPECT_NE(session->scenes().getSceneWithId(innerSceneId), nullptr);
    EXPECT_TRUE(rootState.findEntity(andId) == entt::null);
    session->sim().setOutputPortState(
        rootReg.get<ECS::Comps::SimEngineHandle>(rootState.findEntity(inpAId)).simId,
        0,
        PortState::digital(LogicState::low));
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out2In0, LogicState::high),
              LogicState::high);
}

TEST_F(SceneSimSyncTest, NestedModulesCloneSaveLoadAndDeleteUndo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    ArchiveTestTempDir tmp;
    const auto filePath = tmp.path / "nested_modules.bproj";

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    auto notDef = getOrRegisterTestNotDef();
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);
    ASSERT_NE(notDef, nullptr);

    auto &rootState = *scene->getSceneState();
    auto &rootReg = rootState.getRegistry();
    const UUID rootSceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto rootCtx =
        ActionSys::ActionExecCtx::forScene(session, &rootState, rootSceneId);

    // Level 1: OuterMod in rootScene.
    const UUID outerModId =
        actions
            .executeAction("scene.create_module",
                           rootCtx,
                           Actions::CreateModulePayload{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .name = "OuterMod",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(outerModId, UUID::null);
    const auto outerModComp =
        rootReg.get<ECS::Comps::Module>(rootState.findEntity(outerModId));
    auto outerInnerScene =
        session->scenes().getSceneWithId(outerModComp.innerSceneId);
    ASSERT_NE(outerInnerScene, nullptr);
    auto &outerInnerState = *outerInnerScene->getSceneState();
    auto &outerInnerReg = outerInnerState.getRegistry();
    auto outerInnerCtx = ActionSys::ActionExecCtx::forScene(
        session, &outerInnerState, outerModComp.innerSceneId);

    // Level 2: InnerMod inside OuterMod.
    const UUID innerModId =
        actions
            .executeAction("scene.create_module",
                           outerInnerCtx,
                           Actions::CreateModulePayload{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .name = "InnerMod",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(innerModId, UUID::null);
    const auto innerModComp = outerInnerReg.get<ECS::Comps::Module>(
        outerInnerState.findEntity(innerModId));
    auto deepScene =
        session->scenes().getSceneWithId(innerModComp.innerSceneId);
    ASSERT_NE(deepScene, nullptr);
    auto &deepState = *deepScene->getSceneState();
    auto &deepReg = deepState.getRegistry();
    auto deepCtx = ActionSys::ActionExecCtx::forScene(
        session, &deepState, innerModComp.innerSceneId);

    // Verify 3-level breadcrumb path: root -> outerInner -> deep.
    const auto path =
        session->scenes().getScenePathToRoot(innerModComp.innerSceneId);
    ASSERT_EQ(path.size(), 3u);
    EXPECT_EQ(path[0], rootSceneId);
    EXPECT_EQ(path[1], outerModComp.innerSceneId);
    EXPECT_EQ(path[2], innerModComp.innerSceneId);

    auto firstPort = [](Bess::Core::Canvas::ISceneState &st,
                        const UUID &nodeId,
                        PortDirection dir) {
        auto &r = st.getRegistry();
        const auto ports = Slots::collectOrderedPorts(
            st, r, st.findEntity(nodeId), dir);
        return r.get<ECS::Comps::Id>(ports.at(0)).id;
    };

    // Deep level: Module Input -> NOT -> Module Output.
    const UUID notId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           deepCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = notDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(notId, UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  innerModComp.innerSceneId,
                  firstPort(deepState, innerModComp.inputEntityId, PortDirection::output),
                  firstPort(deepState, notId, PortDirection::input)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  innerModComp.innerSceneId,
                  firstPort(deepState, notId, PortDirection::output),
                  firstPort(deepState, innerModComp.outputEntityId, PortDirection::input)),
              UUID::null);

    // Middle level: Outer Module Input -> InnerMod -> Outer Module Output.
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  outerModComp.innerSceneId,
                  firstPort(outerInnerState, outerModComp.inputEntityId, PortDirection::output),
                  firstPort(outerInnerState, innerModId, PortDirection::input)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  outerModComp.innerSceneId,
                  firstPort(outerInnerState, innerModId, PortDirection::output),
                  firstPort(outerInnerState, outerModComp.outputEntityId, PortDirection::input)),
              UUID::null);

    // Root level: Digital Input -> OuterMod -> Digital Output.
    const UUID inp1Id =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(-200.f, 0.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID out1Id =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    const UUID out1In0 = firstPort(rootState, out1Id, PortDirection::input);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  firstPort(rootState, inp1Id, PortDirection::output),
                  firstPort(rootState, outerModId, PortDirection::input)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  firstPort(rootState, outerModId, PortDirection::output),
                  out1In0),
              UUID::null);

    // Nested module propagates signal end-to-end.
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inp1Id,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::low),
              LogicState::low);

    // Copy OuterMod, delete it (tearing down both nested scenes), then undo
    // deletion and verify nested simulation still works.
    rootReg.clear<ECS::Comps::Selected>();
    rootReg.emplace<ECS::Comps::Selected>(rootState.findEntity(outerModId));
    ASSERT_TRUE(actions.executeAction("scene.copy", rootCtx).ok);

    ASSERT_TRUE(actions.executeAction("scene.del_sel", rootCtx).ok);
    EXPECT_TRUE(rootState.findEntity(outerModId) == entt::null);
    EXPECT_EQ(session->scenes().getSceneWithId(outerModComp.innerSceneId),
              nullptr);
    EXPECT_EQ(session->scenes().getSceneWithId(innerModComp.innerSceneId),
              nullptr);

    txn->undo();
    EXPECT_TRUE(rootState.findEntity(outerModId) != entt::null);
    EXPECT_NE(session->scenes().getSceneWithId(outerModComp.innerSceneId),
              nullptr);
    EXPECT_NE(session->scenes().getSceneWithId(innerModComp.innerSceneId),
              nullptr);

    // Toggle inp1 LOW -> restored OuterMod propagates HIGH.
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inp1Id,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);

    // Paste deep-cloned nested module and verify independent simulation.
    const auto pasteRes = actions.executeAction("scene.paste", rootCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedIds = pasteRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(pastedIds.size(), 1u);
    const UUID clonedModId = pastedIds[0];
    EXPECT_NE(clonedModId, outerModId);
    const auto clonedModComp =
        rootReg.get<ECS::Comps::Module>(rootState.findEntity(clonedModId));
    EXPECT_NE(clonedModComp.innerSceneId, outerModComp.innerSceneId);
    EXPECT_NE(session->scenes().getSceneWithId(clonedModComp.innerSceneId),
              nullptr);

    const UUID inp2Id =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(-200.f, 180.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID out2Id =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 180.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    const UUID out2In0 = firstPort(rootState, out2Id, PortDirection::input);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  firstPort(rootState, inp2Id, PortDirection::output),
                  firstPort(rootState, clonedModId, PortDirection::input)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  firstPort(rootState, clonedModId, PortDirection::output),
                  out2In0),
              UUID::null);

    // Drive inp2 HIGH while inp1 stays LOW -> out1 HIGH, out2 LOW!
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   rootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inp2Id,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out1In0, LogicState::high),
              LogicState::high);
    EXPECT_EQ(waitForPortLogicState(*session, rootState, out2In0, LogicState::low),
              LogicState::low);

    // Save project to binary archive, reset, reload, and verify both nested
    // modules still simulate independently.
    ASSERT_TRUE(session->saveAs(filePath));
    ASSERT_TRUE(session->newProj("ResetBeforeLoad"));
    ASSERT_TRUE(session->load(filePath));

    auto loadedRoot = session->scenes().getActiveScene();
    ASSERT_NE(loadedRoot, nullptr);
    EXPECT_EQ(session->scenes().getScenes().size(), 5u);
    auto &loadedRootState = *loadedRoot->getSceneState();
    auto &loadedRootReg = loadedRootState.getRegistry();

    const entt::entity loadedOuterMod = loadedRootState.findEntity(outerModId);
    const entt::entity loadedClonedMod = loadedRootState.findEntity(clonedModId);
    ASSERT_TRUE(loadedOuterMod != entt::null);
    ASSERT_TRUE(loadedClonedMod != entt::null);

    const auto loadedOuterInnerId =
        loadedRootReg.get<ECS::Comps::Module>(loadedOuterMod).innerSceneId;
    EXPECT_EQ(session->scenes().getScenePathToRoot(innerModComp.innerSceneId).size(),
              3u);
    EXPECT_EQ(session->scenes().getSceneWithId(loadedOuterInnerId)->getParentSceneId(),
              loadedRoot->getSceneId());

    EXPECT_EQ(waitForPortLogicState(
                  *session, loadedRootState, out1In0, LogicState::high),
              LogicState::high);
    EXPECT_EQ(waitForPortLogicState(
                  *session, loadedRootState, out2In0, LogicState::low),
              LogicState::low);

    // Toggle inp1 HIGH on loaded scene -> out1 flips LOW, proving callbacks
    // were rebound through both nested levels on load.
    auto loadedRootCtx = ActionSys::ActionExecCtx::forScene(
        session, &loadedRootState, loadedRoot->getSceneId());
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   loadedRootCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = inp1Id,
                                       .portIdx = 0,
                                   })
                    .ok);
    EXPECT_EQ(waitForPortLogicState(
                  *session, loadedRootState, out1In0, LogicState::low),
              LogicState::low);
}

TEST_F(SceneSimSyncTest,
       InlineScalarAndStringInputBoxesSyncWithWiringAndPersistence) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;
    namespace UI = Bess::Canvas::UI;

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto scalarInpDef = catalog.getComponentDefinition("Scalar Input");
    auto addDef = catalog.getComponentDefinition("Add");
    auto varDef = catalog.getComponentDefinition("Variable");
    ASSERT_NE(scalarInpDef, nullptr);
    ASSERT_NE(addDef, nullptr);
    ASSERT_NE(varDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();
    auto *uiSys = scene->getUISystem();
    ASSERT_NE(uiSys, nullptr);

    auto &app = Bess::GAppContext::getInstance();
    if (app.hasSubSystem<ActionSys::ActionSubSystem>()) {
        app.removeSubSystem<ActionSys::ActionSubSystem>();
    }
    auto actions = app.addSubSystem<ActionSys::ActionSubSystem>();
    actions->onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID inpId =
        actions
            ->executeAction(Actions::AddCompAction::Name,
                            execCtx,
                            Actions::AddCompAction::UserData{
                                .pos = glm::vec3(-220.f, 0.f, 0.f),
                                .compDef = scalarInpDef,
                            })
            .valueOr(UUID::null);
    const UUID addId =
        actions
            ->executeAction(Actions::AddCompAction::Name,
                            execCtx,
                            Actions::AddCompAction::UserData{
                                .pos = glm::vec3(0.f, 0.f, 0.f),
                                .compDef = addDef,
                            })
            .valueOr(UUID::null);
    const UUID varId =
        actions
            ->executeAction(Actions::AddCompAction::Name,
                            execCtx,
                            Actions::AddCompAction::UserData{
                                .pos = glm::vec3(0.f, 160.f, 0.f),
                                .compDef = varDef,
                            })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_NE(addId, UUID::null);
    ASSERT_NE(varId, UUID::null);

    const entt::entity inpEnt = state.findEntity(inpId);
    const entt::entity addEnt = state.findEntity(addId);
    const entt::entity varEnt = state.findEntity(varId);

    // Sync simulation cache and mount built-in node UIs.
    ECS::Systems::SimSyncSystem syncSys;
    syncSys.invalidate();
    syncSys.sync(reg, session->sim(), &state);
    uiSys->syncEntities(state, sceneId, session->sim().getLiveRevision(), nullptr);

    auto countInlineBoxes = [&](entt::entity ent,
                                size_t &scalarCount,
                                size_t &textCount) {
        scalarCount = 0;
        textCount = 0;
        const auto *uiComp = reg.try_get<ECS::Comps::EntityUI>(ent);
        if (!uiComp) {
            return;
        }
        auto *root = uiSys->getUIHostState().getComponentByUuid(
            uiComp->rootWidgetId);
        if (!root) {
            return;
        }
        for (const UUID &rowId : root->getChildComponents()) {
            auto *row = uiSys->getUIHostState().getComponentByUuid(rowId);
            if (!row || row->getChildComponents().empty()) {
                continue;
            }
            auto *ctrl = uiSys->getUIHostState().getComponentByUuid(
                *row->getChildComponents().begin());
            if (dynamic_cast<UI::ScalarInputComp *>(ctrl)) {
                ++scalarCount;
            } else if (dynamic_cast<UI::TextBoxComp *>(ctrl)) {
                ++textCount;
            }
        }
    };

    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(addEnt));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(addEnt).providerId,
              "core.unconnected_input_boxes");
    size_t addScalars = 0, addTexts = 0;
    countInlineBoxes(addEnt, addScalars, addTexts);
    EXPECT_EQ(addScalars, 2u);
    EXPECT_EQ(addTexts, 0u);

    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(varEnt));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(varEnt).providerId,
              "core.unconnected_input_boxes");
    size_t varScalars = 0, varTexts = 0;
    countInlineBoxes(varEnt, varScalars, varTexts);
    EXPECT_EQ(varScalars, 1u);
    EXPECT_EQ(varTexts, 1u);

    // Edit Add.in[0] via mounted ScalarInputComp callback and Add.in[1] via
    // sim.set_input_port_value action, then verify live MathSimDriver output.
    {
        auto *addRoot = uiSys->getUIHostState().getComponentByUuid(
            reg.get<ECS::Comps::EntityUI>(addEnt).rootWidgetId);
        ASSERT_NE(addRoot, nullptr);
        auto *row0 = uiSys->getUIHostState().getComponentByUuid(
            *addRoot->getChildComponents().begin());
        ASSERT_NE(row0, nullptr);
        auto *scalar0 = dynamic_cast<UI::ScalarInputComp *>(
            uiSys->getUIHostState().getComponentByUuid(
                *row0->getChildComponents().begin()));
        ASSERT_NE(scalar0, nullptr);
        ASSERT_TRUE(static_cast<bool>(scalar0->getChangedCallback()));
        scalar0->getChangedCallback()(3.5);
    }

    ASSERT_TRUE(actions
                    ->executeAction("sim.set_input_port_value",
                                    execCtx,
                                    Actions::SetInputPortValuePayload{
                                        .entityId = addId,
                                        .portIdx = 1,
                                        .state = PortState::scalar(2.0),
                                    })
                    .ok);

    ASSERT_TRUE(actions
                    ->executeAction("sim.set_input_port_value",
                                    execCtx,
                                    Actions::SetInputPortValuePayload{
                                        .entityId = varId,
                                        .portIdx = 0,
                                        .state = PortState::string("theta"),
                                    })
                    .ok);
    ASSERT_TRUE(actions
                    ->executeAction("sim.set_input_port_value",
                                    execCtx,
                                    Actions::SetInputPortValuePayload{
                                        .entityId = varId,
                                        .portIdx = 1,
                                        .state = PortState::scalar(4.25),
                                    })
                    .ok);

    const auto addSimId = reg.get<ECS::Comps::SimEngineHandle>(addEnt).simId;
    const auto varSimId = reg.get<ECS::Comps::SimEngineHandle>(varEnt).simId;
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{addSimId, PortDirection::input, SignalKind::scalar, 0})
            .scalarValue,
        3.5);
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{addSimId, PortDirection::input, SignalKind::scalar, 1})
            .scalarValue,
        2.0);
    EXPECT_EQ(
        session->sim()
            .getPortState(PortRef{varSimId, PortDirection::input, SignalKind::string, 0})
            .stringValue,
        "theta");

    // Run simulation briefly and verify Add computes 3.5 + 2.0 = 5.5.
    session->sim().setSimulationState(SimulationState::running);
    double addOutVal = 0.0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < deadline) {
        addOutVal = session->sim()
                        .getPortState(PortRef{addSimId,
                                              PortDirection::output,
                                              SignalKind::scalar,
                                              0})
                        .scalarValue;
        if (std::abs(addOutVal - 5.5) < 1e-6) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    session->sim().setSimulationState(SimulationState::stopped);
    EXPECT_NEAR(addOutVal, 5.5, 1e-6);

    // Copy + delete + undo + paste must preserve unconnected scalar input values.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(addEnt);
    ASSERT_TRUE(actions->executeAction("scene.copy", execCtx).ok);
    ASSERT_TRUE(actions->executeAction("scene.del_sel", execCtx).ok);
    EXPECT_TRUE(state.findEntity(addId) == entt::null);

    txn->undo();
    const entt::entity restoredAddEnt = state.findEntity(addId);
    ASSERT_TRUE(restoredAddEnt != entt::null);
    const UUID restoredAddSimId =
        reg.get<ECS::Comps::SimEngineHandle>(restoredAddEnt).simId;
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{restoredAddSimId, PortDirection::input, SignalKind::scalar, 0})
            .scalarValue,
        3.5);
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{restoredAddSimId, PortDirection::input, SignalKind::scalar, 1})
            .scalarValue,
        2.0);

    const auto pasteRes = actions->executeAction("scene.paste", execCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedIds = pasteRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(pastedIds.size(), 1u);
    const UUID pastedAddSimId =
        reg.get<ECS::Comps::SimEngineHandle>(state.findEntity(pastedIds[0])).simId;
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{pastedAddSimId, PortDirection::input, SignalKind::scalar, 0})
            .scalarValue,
        3.5);
    EXPECT_DOUBLE_EQ(
        session->sim()
            .getPortState(PortRef{pastedAddSimId, PortDirection::input, SignalKind::scalar, 1})
            .scalarValue,
        2.0);

    // Wiring input 0 hides only box 0; wiring input 1 unmounts EntityUI;
    // disconnecting restores both boxes cleanly.
    const UUID inpOut0 =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, inpEnt, PortDirection::output)[0])
            .id;
    const auto addIns = Slots::collectOrderedPorts(
        state, reg, restoredAddEnt, PortDirection::input);
    ASSERT_EQ(addIns.size(), 2u);
    const UUID addIn0 = reg.get<ECS::Comps::Id>(addIns[0]).id;
    const UUID addIn1 = reg.get<ECS::Comps::Id>(addIns[1]).id;

    const UUID wire0 = Conns::connectPortEntities(*session, sceneId, inpOut0, addIn0);
    ASSERT_NE(wire0, UUID::null);
    uiSys->syncEntities(state, sceneId, session->sim().getLiveRevision(), nullptr);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(restoredAddEnt));
    countInlineBoxes(restoredAddEnt, addScalars, addTexts);
    EXPECT_EQ(addScalars, 1u);

    const UUID wire1 = Conns::connectPortEntities(*session, sceneId, inpOut0, addIn1);
    ASSERT_NE(wire1, UUID::null);
    uiSys->syncEntities(state, sceneId, session->sim().getLiveRevision(), nullptr);
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityUI>(restoredAddEnt));

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(wire0));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(wire1));
    ASSERT_TRUE(actions->executeAction("scene.del_sel", execCtx).ok);
    uiSys->syncEntities(state, sceneId, session->sim().getLiveRevision(), nullptr);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(restoredAddEnt));
    countInlineBoxes(restoredAddEnt, addScalars, addTexts);
    EXPECT_EQ(addScalars, 2u);

    app.removeSubSystem<ActionSys::ActionSubSystem>();
}

TEST_F(SceneSimSyncTest,
       ProbeHistoryRecordsDigitalAndScalarSamplesAndResetsOnTimeWrap) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto scalarInpDef = catalog.getComponentDefinition("Scalar Input");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(scalarInpDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID digId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID sclId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 100.f, 0.f),
                               .compDef = scalarInpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digId, UUID::null);
    ASSERT_NE(sclId, UUID::null);

    const UUID digPortId =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(digId), PortDirection::output)[0])
            .id;
    const UUID sclPortId =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(sclId), PortDirection::output)[0])
            .id;

    const UUID digProbeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(150.f, 0.f, 0.f),
                               .name = "DigProbe",
                               .probedPortId = digPortId,
                           })
            .valueOr(UUID::null);
    const UUID sclProbeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(150.f, 100.f, 0.f),
                               .name = "SclProbe",
                               .probedPortId = sclPortId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digProbeId, UUID::null);
    ASSERT_NE(sclProbeId, UUID::null);

    ECS::Systems::SimSyncSystem syncSys;
    syncSys.invalidate();
    syncSys.sync(reg, session->sim(), &state);

    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   execCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = digId,
                                       .portIdx = 0,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("sim.set_input_state",
                                   execCtx,
                                   Actions::SetInputStatePayload{
                                       .entityId = sclId,
                                       .portIdx = 0,
                                       .state = PortState::scalar(7.25),
                                   })
                    .ok);
    syncSys.sync(reg, session->sim(), &state);

    ASSERT_TRUE(actions
                    .executeAction("sim.set_input_state",
                                   execCtx,
                                   Actions::SetInputStatePayload{
                                       .entityId = sclId,
                                       .portIdx = 0,
                                       .state = PortState::scalar(-2.5),
                                   })
                    .ok);
    syncSys.sync(reg, session->sim(), &state);

    const entt::entity digProbeEnt = state.findEntity(digProbeId);
    const entt::entity sclProbeEnt = state.findEntity(sclProbeId);
    const auto &digHist = reg.get<ECS::Comps::PortProbeHistory>(digProbeEnt);
    const auto &sclHist = reg.get<ECS::Comps::PortProbeHistory>(sclProbeEnt);

    ASSERT_GE(digHist.samples.size(), 2u);
    EXPECT_EQ(digHist.samples.back().state.getLogicState(), LogicState::high);
    ASSERT_GE(sclHist.samples.size(), 3u);
    EXPECT_DOUBLE_EQ(sclHist.samples.back().state.scalarValue, -2.5);

    // Simulate a backwards time jump (e.g. simulation restart to t=0) and
    // verify probe history resets monotonically rather than drawing backwards.
    auto &mutSclHist = reg.get<ECS::Comps::PortProbeHistory>(sclProbeEnt);
    mutSclHist.samples.back().time = Bess::TimeNs(5'000'000'000.0);
    ASSERT_TRUE(actions
                    .executeAction("sim.set_input_state",
                                   execCtx,
                                   Actions::SetInputStatePayload{
                                       .entityId = sclId,
                                       .portIdx = 0,
                                       .state = PortState::scalar(1.0),
                                   })
                    .ok);
    syncSys.sync(reg, session->sim(), &state);
    ASSERT_EQ(mutSclHist.samples.size(), 1u);
    EXPECT_DOUBLE_EQ(mutSclHist.samples.front().state.scalarValue, 1.0);
}

TEST_F(SceneSimSyncTest,
       SelectNetSelectsConnectedNodesWiresAndJointsAcrossDigitalAndMath) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    auto scalarInpDef = catalog.getComponentDefinition("Scalar Input");
    auto addDef = catalog.getComponentDefinition("Add");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);
    ASSERT_NE(scalarInpDef, nullptr);
    ASSERT_NE(addDef, nullptr);

    auto gateDef = makeDigitalDef("NetTestGate", 2, 1);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    // Digital net: Input -> Gate -> Out1, plus joint branching to Gate in1,
    // and an unrelated disconnected gate.
    const UUID digInpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID gateId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 0.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    const UUID digOutId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(400.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    const UUID strayDigId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 250.f, 0.f),
                               .compDef = gateDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digInpId, UUID::null);
    ASSERT_NE(gateId, UUID::null);
    ASSERT_NE(digOutId, UUID::null);
    ASSERT_NE(strayDigId, UUID::null);

    const UUID inpOutPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(digInpId), PortDirection::output)[0])
            .id;
    const auto gateIns = Slots::collectOrderedPorts(
        state, reg, state.findEntity(gateId), PortDirection::input);
    const UUID gateIn0 = reg.get<ECS::Comps::Id>(gateIns[0]).id;
    const UUID gateIn1 = reg.get<ECS::Comps::Id>(gateIns[1]).id;
    const UUID gateOutPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(gateId), PortDirection::output)[0])
            .id;
    const UUID outInPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(digOutId), PortDirection::input)[0])
            .id;

    const UUID wire1 = Conns::connectPortEntities(
        *session, sceneId, inpOutPort, gateIn0);
    ASSERT_NE(wire1, UUID::null);
    ASSERT_TRUE(Conns::ensureConnectionRoute(
        state, reg, state.findEntity(wire1)));
    const auto [jointId, branchWire] = Conns::createJointAndConnect(
        *session, sceneId, wire1, 0u, 0.5f, gateIn1);
    ASSERT_NE(jointId, UUID::null);
    ASSERT_NE(branchWire, UUID::null);
    const UUID wire2 = Conns::connectPortEntities(
        *session, sceneId, gateOutPort, outInPort);
    ASSERT_NE(wire2, UUID::null);

    // Select only the Digital Input and expand to the entire net.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(digInpId));
    ASSERT_TRUE(actions.executeAction("scene.select_net", execCtx).ok);

    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(digInpId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(gateId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(digOutId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(wire1)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(branchWire)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(wire2)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(jointId)));
    EXPECT_FALSE(
        reg.all_of<ECS::Comps::Selected>(state.findEntity(strayDigId)));

    // Delete Net (select_net + del_sel) and undo cleanly.
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx).ok);
    EXPECT_TRUE(state.findEntity(digInpId) == entt::null);
    EXPECT_TRUE(state.findEntity(gateId) == entt::null);
    EXPECT_TRUE(state.findEntity(digOutId) == entt::null);
    EXPECT_TRUE(state.findEntity(wire1) == entt::null);
    EXPECT_TRUE(state.findEntity(jointId) == entt::null);
    EXPECT_TRUE(state.findEntity(strayDigId) != entt::null);

    txn->undo();
    EXPECT_TRUE(state.findEntity(digInpId) != entt::null);
    EXPECT_TRUE(state.findEntity(gateId) != entt::null);
    EXPECT_TRUE(state.findEntity(digOutId) != entt::null);
    EXPECT_TRUE(state.findEntity(wire1) != entt::null);
    EXPECT_TRUE(state.findEntity(jointId) != entt::null);

    // Math net with simulation stopped: Scalar Input -> Add, plus disconnected Add.
    session->sim().setSimulationState(SimulationState::stopped);
    const UUID sclId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 450.f, 0.f),
                               .compDef = scalarInpDef,
                           })
            .valueOr(UUID::null);
    const UUID addId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 450.f, 0.f),
                               .compDef = addDef,
                           })
            .valueOr(UUID::null);
    const UUID strayAddId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(450.f, 450.f, 0.f),
                               .compDef = addDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(sclId, UUID::null);
    ASSERT_NE(addId, UUID::null);
    ASSERT_NE(strayAddId, UUID::null);

    const UUID sclOut =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(sclId), PortDirection::output)[0])
            .id;
    const UUID addIn =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(addId), PortDirection::input)[0])
            .id;
    const UUID mathWire =
        Conns::connectPortEntities(*session, sceneId, sclOut, addIn);
    ASSERT_NE(mathWire, UUID::null);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(addId));
    ASSERT_TRUE(actions.executeAction("scene.select_net", execCtx).ok);

    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(sclId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(addId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(mathWire)));
    EXPECT_FALSE(
        reg.all_of<ECS::Comps::Selected>(state.findEntity(strayAddId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(digInpId)));
}

TEST_F(SceneSimSyncTest,
       NonSimTextGroupAndImageActionsUndoClipboardAndBinaryRoundTrip) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    Bess::Core::Canvas::SceneClipboard::instance().clear();
    ArchiveTestTempDir tmp;
    const auto filePath = tmp.path / "non_sim_roundtrip.bproj";

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    ASSERT_NE(digInpDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    // 1. TextNode add, style edit, undo/redo.
    const UUID textId =
        actions
            .executeAction("scene.add_text",
                           execCtx,
                           Actions::AddTextPayload{
                               .pos = glm::vec3(10.f, 20.f, 0.f),
                               .text = "Hello Scene",
                               .fontSize = 18.f,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(textId, UUID::null);
    ASSERT_TRUE(
        actions
            .executeAction("scene.set_text_style",
                           execCtx,
                           Actions::SetTextStylePayload{
                               .entityId = textId,
                               .text = std::string("Updated Label"),
                               .fontSize = 24.f,
                               .useThemeColor = false,
                               .color = glm::vec4(0.9f, 0.4f, 0.1f, 1.f),
                           })
            .ok);
    {
        const auto &tn = reg.get<ECS::Comps::TextNode>(state.findEntity(textId));
        EXPECT_EQ(tn.text, "Updated Label");
        EXPECT_FLOAT_EQ(tn.fontSize, 24.f);
        EXPECT_FALSE(tn.useThemeColor);
        EXPECT_NEAR(tn.color.r, 0.9f, 0.001f);
    }
    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::TextNode>(state.findEntity(textId)).text,
              "Hello Scene");
    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::TextNode>(state.findEntity(textId)).text,
              "Updated Label");

    // 2. GroupNode wrapping selection, member pruning on member delete, and
    // member preservation when deleting the GroupNode itself.
    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(100.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(260.f, 40.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));

    const UUID groupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .name = "InputsGroup",
                               .wrapSelectionIfEmpty = true,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(groupId, UUID::null);
    {
        const auto &grp =
            reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId));
        EXPECT_EQ(grp.memberIds.size(), 2u);
        EXPECT_TRUE(grp.memberIds.contains(compA));
        EXPECT_TRUE(grp.memberIds.contains(compB));
    }

    ASSERT_TRUE(
        actions
            .executeAction("scene.set_group_style",
                           execCtx,
                           Actions::SetGroupStylePayload{
                               .entityId = groupId,
                               .color = glm::vec4(0.1f, 0.2f, 0.5f, 0.25f),
                               .borderColor = glm::vec4(0.3f, 0.6f, 1.f, 0.9f),
                               .padding = 32.f,
                           })
            .ok);
    EXPECT_FLOAT_EQ(
        reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId)).padding,
        32.f);

    // Deleting a member prunes it from GroupNode::memberIds and undoes cleanly.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx).ok);
    EXPECT_TRUE(state.findEntity(compB) == entt::null);
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId))
                  .memberIds.size(),
              1u);
    EXPECT_FALSE(reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId))
                     .memberIds.contains(compB));

    txn->undo();
    EXPECT_TRUE(state.findEntity(compB) != entt::null);
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId))
                  .memberIds.size(),
              2u);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId))
                    .memberIds.contains(compB));

    // Deleting the GroupNode itself preserves both members.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(groupId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx).ok);
    EXPECT_TRUE(state.findEntity(groupId) == entt::null);
    EXPECT_TRUE(state.findEntity(compA) != entt::null);
    EXPECT_TRUE(state.findEntity(compB) != entt::null);
    txn->undo();
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);

    // 3. ImageNode + ImagePixels add, set data, set style, undo/redo.
    const std::vector<uint8_t> pixels4x2 = {
        255, 0,   0,   255, 0,   255, 0,   255,
        0,   0,   255, 255, 255, 255, 0,   255,
        12,  34,  56,  255, 78,  90,  123, 255,
        200, 150, 100, 255, 10,  20,  30,  255,
    };
    const UUID imageId =
        actions
            .executeAction("scene.add_image",
                           execCtx,
                           Actions::AddImagePayload{
                               .pos = glm::vec3(400.f, 120.f, 0.f),
                               .name = "PlaceholderImg",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(imageId, UUID::null);
    ASSERT_TRUE(actions
                    .executeAction("scene.set_image_data",
                                   execCtx,
                                   Actions::SetImageDataPayload{
                                       .entityId = imageId,
                                       .width = 4,
                                       .height = 2,
                                       .rgba8 = pixels4x2,
                                       .name = std::string("Logo.png"),
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("scene.set_image_style",
                                   execCtx,
                                   Actions::SetImageStylePayload{
                                       .entityId = imageId,
                                       .maintainAspectRatio = false,
                                       .scale = glm::vec2(240.f, 120.f),
                                   })
                    .ok);
    {
        const entt::entity imgEnt = state.findEntity(imageId);
        const auto &img = reg.get<ECS::Comps::ImageNode>(imgEnt);
        const auto &px = reg.get<ECS::Comps::ImagePixels>(imgEnt);
        const auto &tf = reg.get<ECS::Comps::Transform>(imgEnt);
        EXPECT_EQ(img.width, 4u);
        EXPECT_EQ(img.height, 2u);
        EXPECT_FALSE(img.maintainAspectRatio);
        EXPECT_EQ(px.rgba8, pixels4x2);
        EXPECT_FLOAT_EQ(tf.scale.x, 240.f);
        EXPECT_FLOAT_EQ(tf.scale.y, 120.f);
    }

    // 4. Copy & paste remaps GroupNode::memberIds to the newly pasted members.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(textId));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(groupId));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(imageId));

    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    const auto pasteRes = actions.executeAction("scene.paste", execCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedIds = pasteRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(pastedIds.size(), 5u);

    UUID pastedGroupId = UUID::null;
    Bess::OrderedSet<UUID> pastedSimIds;
    for (const UUID &pid : pastedIds) {
        const entt::entity pe = state.findEntity(pid);
        ASSERT_TRUE(pe != entt::null && reg.valid(pe));
        if (reg.all_of<ECS::Comps::GroupNode>(pe)) {
            pastedGroupId = pid;
        } else if (reg.all_of<ECS::Comps::SimEngineHandle>(pe)) {
            pastedSimIds.insert(pid);
        }
    }
    ASSERT_NE(pastedGroupId, UUID::null);
    ASSERT_EQ(pastedSimIds.size(), 2u);
    {
        const auto &pastedGrp =
            reg.get<ECS::Comps::GroupNode>(state.findEntity(pastedGroupId));
        EXPECT_EQ(pastedGrp.memberIds.size(), 2u);
        for (const UUID &mid : pastedGrp.memberIds) {
            EXPECT_NE(mid, compA);
            EXPECT_NE(mid, compB);
            EXPECT_TRUE(pastedSimIds.contains(mid));
        }
    }

    // 5. Binary archive save & reload preserves TextNode, GroupNode, ImageNode,
    // and ImagePixels bit-for-bit.
    ASSERT_TRUE(session->saveAs(filePath));
    ASSERT_TRUE(session->newProj("Fresh"));
    ASSERT_TRUE(session->load(filePath));

    auto loadedScene = session->scenes().getActiveScene();
    ASSERT_NE(loadedScene, nullptr);
    auto &loadedState = *loadedScene->getSceneState();
    auto &loadedReg = loadedState.getRegistry();

    const entt::entity lText = loadedState.findEntity(textId);
    ASSERT_TRUE(lText != entt::null);
    EXPECT_EQ(loadedReg.get<ECS::Comps::TextNode>(lText).text, "Updated Label");
    EXPECT_FLOAT_EQ(loadedReg.get<ECS::Comps::TextNode>(lText).fontSize, 24.f);
    EXPECT_FALSE(loadedReg.get<ECS::Comps::TextNode>(lText).useThemeColor);

    const entt::entity lGroup = loadedState.findEntity(groupId);
    ASSERT_TRUE(lGroup != entt::null);
    const auto &lGrpComp = loadedReg.get<ECS::Comps::GroupNode>(lGroup);
    EXPECT_EQ(lGrpComp.memberIds.size(), 2u);
    EXPECT_TRUE(lGrpComp.memberIds.contains(compA));
    EXPECT_TRUE(lGrpComp.memberIds.contains(compB));
    EXPECT_FLOAT_EQ(lGrpComp.padding, 32.f);

    const entt::entity lImg = loadedState.findEntity(imageId);
    ASSERT_TRUE(lImg != entt::null);
    const auto &lImgComp = loadedReg.get<ECS::Comps::ImageNode>(lImg);
    const auto &lImgPx = loadedReg.get<ECS::Comps::ImagePixels>(lImg);
    EXPECT_EQ(lImgComp.width, 4u);
    EXPECT_EQ(lImgComp.height, 2u);
    EXPECT_FALSE(lImgComp.maintainAspectRatio);
    EXPECT_EQ(lImgPx.rgba8, pixels4x2);
}

TEST_F(SceneSimSyncTest,
       GroupAndModuleShortcutTriggersAndSingleGroupMembership) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const uint64_t ctrlGHash =
        ActionSys::ActionTrigger::newTrigger()
            .withMetaKey(ActionSys::MetaKey::ctrl)
            .withKey(Bess::KeyCode::g)
            .withScope(ActionSys::ActionScope::scene)
            .toUint64();
    const uint64_t ctrlMHash =
        ActionSys::ActionTrigger::newTrigger()
            .withMetaKey(ActionSys::MetaKey::ctrl)
            .withKey(Bess::KeyCode::m)
            .withScope(ActionSys::ActionScope::scene)
            .toUint64();

    ASSERT_TRUE(actions.hasAction(ctrlGHash));
    ASSERT_TRUE(actions.hasAction(ctrlMHash));

    // Ctrl+G should not execute when nothing is selected.
    reg.clear<ECS::Comps::Selected>();
    EXPECT_FALSE(actions.canExecute("scene.add_group", execCtx));

    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(180.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);

    // Ctrl+G groups selected components.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    ASSERT_TRUE(actions.canExecute("scene.add_group", execCtx));
    const UUID group1Id =
        actions.executeAction(ctrlGHash, execCtx).valueOr(UUID::null);
    ASSERT_NE(group1Id, UUID::null);
    const entt::entity g1Ent = state.findEntity(group1Id);
    ASSERT_TRUE(g1Ent != entt::null && reg.all_of<ECS::Comps::GroupNode>(g1Ent));
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.size(), 2u);

    // Grouping compB inside group1 creates a nested sub-group group2 inside
    // group1 while keeping single-parent membership for compB.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    const UUID group2Id =
        actions.executeAction(ctrlGHash, execCtx).valueOr(UUID::null);
    ASSERT_NE(group2Id, UUID::null);
    const entt::entity g2Ent = state.findEntity(group2Id);
    ASSERT_TRUE(g2Ent != entt::null);
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.size(), 2u);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(compA));
    EXPECT_TRUE(
        reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(group2Id));
    EXPECT_FALSE(
        reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(compB));
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.size(), 1u);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.contains(compB));

    // Moving compA into group2 via set_group_style(addMembers) moves it out of
    // group1 atomically (leaving group1 holding only group2); undo restores it.
    ASSERT_TRUE(actions
                    .executeAction("scene.set_group_style",
                                   execCtx,
                                   Actions::SetGroupStylePayload{
                                       .entityId = group2Id,
                                       .addMembers = std::vector<UUID>{compA},
                                   })
                    .ok);
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.size(), 1u);
    EXPECT_TRUE(
        reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(group2Id));
    EXPECT_FALSE(
        reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(compA));
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.size(), 2u);
    txn->undo();
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(compA));
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.size(), 2u);
    EXPECT_EQ(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.size(), 1u);

    // Removing compB from group2 via set_group_style(removeMembers) ungroups it.
    ASSERT_TRUE(actions
                    .executeAction("scene.set_group_style",
                                   execCtx,
                                   Actions::SetGroupStylePayload{
                                       .entityId = group2Id,
                                       .removeMembers =
                                           std::vector<UUID>{compB},
                                   })
                    .ok);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.empty());
    txn->undo();
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.contains(compB));

    // Ctrl+M wraps selected components into a Module.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    const UUID modId =
        actions.executeAction(ctrlMHash, execCtx).valueOr(UUID::null);
    ASSERT_NE(modId, UUID::null);
    const entt::entity modEnt = state.findEntity(modId);
    ASSERT_TRUE(modEnt != entt::null && reg.all_of<ECS::Comps::Module>(modEnt));
}

TEST_F(SceneSimSyncTest,
       MarqueeWorldBoxSelectsNodesWiresJointsAndRespectsGroupInterior) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;
    using Bess::Core::ViewportClient;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(300.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    const UUID farOutId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(900.f, 500.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    const UUID textId =
        actions
            .executeAction("scene.add_text",
                           execCtx,
                           Actions::AddTextPayload{
                               .pos = glm::vec3(0.f, 200.f, 0.f),
                               .text = "BoxText",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_NE(outId, UUID::null);
    ASSERT_NE(farOutId, UUID::null);
    ASSERT_NE(textId, UUID::null);

    const UUID inpOutPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(inpId), PortDirection::output)[0])
            .id;
    const UUID outInPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(outId), PortDirection::input)[0])
            .id;
    const UUID farInPort =
        reg.get<ECS::Comps::Id>(Slots::collectOrderedPorts(
                                    state, reg, state.findEntity(farOutId), PortDirection::input)[0])
            .id;

    const UUID wireId =
        Conns::connectPortEntities(*session, sceneId, inpOutPort, outInPort);
    ASSERT_NE(wireId, UUID::null);
    ASSERT_TRUE(
        Conns::ensureConnectionRoute(state, reg, state.findEntity(wireId)));

    const auto [jointId, branchWireId] = Conns::createJointAndConnect(
        *session, sceneId, wireId, 0u, 0.5f, farInPort);
    ASSERT_NE(jointId, UUID::null);
    ASSERT_NE(branchWireId, UUID::null);

    // 1. Single-component marquee box selects that single node reliably.
    const size_t hit1 = ViewportClient::selectEntitiesInBox(
        state, {-40.f, -40.f}, {40.f, 40.f}, false);
    EXPECT_GE(hit1, 1u);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(inpId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(outId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(farOutId)));

    // 2. Additive marquee box keeps prior selection and adds TextNode.
    const size_t hitAdd = ViewportClient::selectEntitiesInBox(
        state, {-50.f, 170.f}, {50.f, 230.f}, true);
    EXPECT_EQ(hitAdd, 1u);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(inpId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(textId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(outId)));

    // 3. Multi-entity box across wire & joint selects nodes, wire, and joint,
    // excluding farOutId.
    const glm::vec3 jointPos =
        Conns::getJointWorldPos(state, reg, state.findEntity(jointId));
    const size_t hitMid = ViewportClient::selectEntitiesInBox(
        state,
        {jointPos.x - 15.f, jointPos.y - 15.f},
        {jointPos.x + 15.f, jointPos.y + 15.f},
        false);
    EXPECT_GE(hitMid, 2u);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(wireId)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(jointId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(farOutId)));

    // 4. Bezier wire intersection works cleanly too.
    reg.get<ECS::Comps::Connection>(state.findEntity(wireId)).routeMode =
        ECS::Comps::WireRouteMode::bezier;
    reg.get<ECS::Comps::ConnectionRouteCache>(state.findEntity(wireId)).valid =
        false;
    ViewportClient::selectEntitiesInBox(
        state, {120.f, -80.f}, {180.f, 80.f}, false);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(wireId)));

    // 5. GroupNode: box strictly inside group body selects inner node only;
    // box crossing group header selects the GroupNode as well.
    const UUID groupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .name = "WrapGroup",
                               .memberIds = {inpId, outId},
                               .wrapSelectionIfEmpty = false,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(groupId, UUID::null);
    auto &grpTf = reg.get<ECS::Comps::Transform>(state.findEntity(groupId));
    grpTf.position = {150.f, 0.f, -0.70f};
    grpTf.scale = {520.f, 220.f};

    // Strictly inside body (x in [-110..410], y in [-110..110], header [-110..-88]):
    ViewportClient::selectEntitiesInBox(
        state, {-40.f, -40.f}, {40.f, 40.f}, false);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(inpId)));
    EXPECT_FALSE(reg.all_of<ECS::Comps::Selected>(state.findEntity(groupId)));

    // Crossing the top header bar selects the GroupNode.
    ViewportClient::selectEntitiesInBox(
        state, {100.f, -120.f}, {200.f, -95.f}, false);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(groupId)));
}

TEST_F(SceneSimSyncTest,
       PasteAndDuplicatePlaceSelectionRelativeToMousePosition) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(100.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));

    // Copy both (center = (50, 0)), then paste at mouseWorldPos = (500, 300).
    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    auto pasteCtx = execCtx;
    pasteCtx.sceneCtx.mouseWorldPos = glm::vec2(500.f, 300.f);
    const auto pasteRes = actions.executeAction("scene.paste", pasteCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedIds = pasteRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(pastedIds.size(), 2u);

    std::vector<glm::vec2> pastedPositions;
    for (const UUID &pid : pastedIds) {
        const auto &tf = reg.get<ECS::Comps::Transform>(state.findEntity(pid));
        pastedPositions.emplace_back(tf.position.x, tf.position.y);
    }
    std::ranges::sort(pastedPositions, [](const glm::vec2 &a, const glm::vec2 &b) {
        return a.x < b.x;
    });
    EXPECT_NEAR(pastedPositions[0].x, 450.f, 0.01f);
    EXPECT_NEAR(pastedPositions[0].y, 300.f, 0.01f);
    EXPECT_NEAR(pastedPositions[1].x, 550.f, 0.01f);
    EXPECT_NEAR(pastedPositions[1].y, 300.f, 0.01f);

    // Duplicate the newly selected pasted pair at mouseWorldPos = (-200, 150).
    auto dupCtx = execCtx;
    dupCtx.sceneCtx.mouseWorldPos = glm::vec2(-200.f, 150.f);
    const auto dupRes = actions.executeAction("scene.duplicate", dupCtx);
    ASSERT_TRUE(dupRes.ok);
    const auto dupIds = dupRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(dupIds.size(), 2u);

    std::vector<glm::vec2> dupPositions;
    for (const UUID &did : dupIds) {
        const auto &tf = reg.get<ECS::Comps::Transform>(state.findEntity(did));
        dupPositions.emplace_back(tf.position.x, tf.position.y);
    }
    std::ranges::sort(dupPositions, [](const glm::vec2 &a, const glm::vec2 &b) {
        return a.x < b.x;
    });
    EXPECT_NEAR(dupPositions[0].x, -250.f, 0.01f);
    EXPECT_NEAR(dupPositions[0].y, 150.f, 0.01f);
    EXPECT_NEAR(dupPositions[1].x, -150.f, 0.01f);
    EXPECT_NEAR(dupPositions[1].y, 150.f, 0.01f);
}

TEST_F(SceneSimSyncTest, UngroupActionShortcutMembersAutoPruneAndUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const uint64_t ctrlShiftGHash =
        ActionSys::ActionTrigger::newTrigger()
            .withMetaKey(ActionSys::MetaKey::ctrl | ActionSys::MetaKey::shift)
            .withKey(Bess::KeyCode::g)
            .withScope(ActionSys::ActionScope::scene)
            .toUint64();
    ASSERT_TRUE(actions.hasAction(ctrlShiftGHash));

    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(140.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);

    // Ungrouping ungrouped components is disabled.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    EXPECT_FALSE(actions.canExecute("scene.ungroup", execCtx));

    // Group both components, leaving the new GroupNode selected.
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    const UUID groupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .name = "Stage",
                               .wrapSelectionIfEmpty = true,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(groupId, UUID::null);
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);
    ASSERT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(groupId)));

    // Case 1: Ctrl+Shift+G on a selected GroupNode dissolves it and selects
    // its members while preserving them.
    ASSERT_TRUE(actions.canExecute("scene.ungroup", execCtx));
    ASSERT_TRUE(actions.executeAction(ctrlShiftGHash, execCtx).ok);
    EXPECT_TRUE(state.findEntity(groupId) == entt::null);
    EXPECT_TRUE(state.findEntity(compA) != entt::null);
    EXPECT_TRUE(state.findEntity(compB) != entt::null);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(compA)));
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(compB)));

    // Undo restores the GroupNode and its membership; redo dissolves again.
    txn->undo();
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);
    {
        const auto &grp =
            reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId));
        EXPECT_EQ(grp.memberIds.size(), 2u);
        EXPECT_TRUE(grp.memberIds.contains(compA));
        EXPECT_TRUE(grp.memberIds.contains(compB));
    }
    txn->redo();
    EXPECT_TRUE(state.findEntity(groupId) == entt::null);
    EXPECT_TRUE(state.findEntity(compA) != entt::null);
    EXPECT_TRUE(state.findEntity(compB) != entt::null);

    // Restore group to test ungrouping individual members.
    txn->undo();
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);

    // Case 2a: Ungrouping one member removes it and keeps the group alive.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    ASSERT_TRUE(actions.canExecute("scene.ungroup", execCtx));
    ASSERT_TRUE(actions.executeAction("scene.ungroup", execCtx).ok);
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);
    {
        const auto &grp =
            reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId));
        EXPECT_EQ(grp.memberIds.size(), 1u);
        EXPECT_FALSE(grp.memberIds.contains(compA));
        EXPECT_TRUE(grp.memberIds.contains(compB));
    }
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(compA)));
    EXPECT_FALSE(actions.canExecute("scene.ungroup", execCtx));

    // Case 2b: Ungrouping the final remaining member auto-prunes the empty
    // group inside the same undoable transaction.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compB));
    ASSERT_TRUE(actions.canExecute("scene.ungroup", execCtx));
    ASSERT_TRUE(actions.executeAction("scene.ungroup", execCtx).ok);
    EXPECT_TRUE(state.findEntity(groupId) == entt::null);
    EXPECT_TRUE(state.findEntity(compB) != entt::null);
    EXPECT_TRUE(reg.all_of<ECS::Comps::Selected>(state.findEntity(compB)));

    txn->undo();
    ASSERT_TRUE(state.findEntity(groupId) != entt::null);
    {
        const auto &grp =
            reg.get<ECS::Comps::GroupNode>(state.findEntity(groupId));
        EXPECT_EQ(grp.memberIds.size(), 1u);
        EXPECT_TRUE(grp.memberIds.contains(compB));
    }

    // Case 3: Ungrouped member alone cannot be ungrouped.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(compA));
    EXPECT_FALSE(actions.canExecute("scene.ungroup", execCtx));
}

TEST_F(SceneSimSyncTest,
       ComponentsSceneDrawOrderAssignsDisjointZSlicesAndPromotesSelection) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using Bess::Core::Canvas::ComponentsScene;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(20.f, 10.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(30.f, 10.f, 0.f),
                               .name = "ProbeA",
                           })
            .valueOr(UUID::null);
    const UUID textId =
        actions
            .executeAction("scene.add_text",
                           execCtx,
                           Actions::AddTextPayload{
                               .pos = glm::vec3(40.f, 10.f, 0.f),
                               .text = "Note",
                               .fontSize = 14.f,
                           })
            .valueOr(UUID::null);
    const UUID imageId =
        actions
            .executeAction("scene.add_image",
                           execCtx,
                           Actions::AddImagePayload{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .name = "RefDiagram",
                           })
            .valueOr(UUID::null);
    const UUID groupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .name = "Backdrop",
                               .memberIds = {compA, compB},
                               .wrapSelectionIfEmpty = false,
                           })
            .valueOr(UUID::null);

    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);
    ASSERT_NE(probeId, UUID::null);
    ASSERT_NE(textId, UUID::null);
    ASSERT_NE(imageId, UUID::null);
    ASSERT_NE(groupId, UUID::null);

    const entt::entity entA = state.findEntity(compA);
    const entt::entity entB = state.findEntity(compB);
    const entt::entity entProbe = state.findEntity(probeId);
    const entt::entity entText = state.findEntity(textId);
    const entt::entity entImage = state.findEntity(imageId);
    const entt::entity entGroup = state.findEntity(groupId);

    const float origZA = reg.get<ECS::Comps::Transform>(entA).position.z;
    const float origZB = reg.get<ECS::Comps::Transform>(entB).position.z;
    const float origZProbe =
        reg.get<ECS::Comps::Transform>(entProbe).position.z;
    const float origZText = reg.get<ECS::Comps::Transform>(entText).position.z;
    const float origZImage =
        reg.get<ECS::Comps::Transform>(entImage).position.z;
    const float origZGroup =
        reg.get<ECS::Comps::Transform>(entGroup).position.z;

    reg.clear<ECS::Comps::Selected>();
    scene->updateDrawOrder(true);

    const float zGroup = scene->getEntityDrawZ(entGroup);
    const float zImage = scene->getEntityDrawZ(entImage);
    const std::array<float, 4> fgZ{
        scene->getEntityDrawZ(entA),
        scene->getEntityDrawZ(entB),
        scene->getEntityDrawZ(entProbe),
        scene->getEntityDrawZ(entText),
    };

    // Strict back-to-front layer bands: Group < Image < Foreground entities.
    EXPECT_LT(zGroup, -5.0f);
    EXPECT_GT(zImage, -5.0f);
    EXPECT_LT(zImage, -1.5f);
    for (float z : fgZ) {
        EXPECT_GE(z, ComponentsScene::kNodeZBase);
    }

    // Every foreground entity must own an exclusive non-overlapping slice.
    for (size_t i = 0; i < fgZ.size(); ++i) {
        for (size_t j = i + 1; j < fgZ.size(); ++j) {
            EXPECT_GE(std::abs(fgZ[i] - fgZ[j]),
                      ComponentsScene::kEntityZStride - 1e-4f);
        }
    }

    // Selecting the back component promotes it cleanly above the front one.
    const entt::entity lowerEnt =
        scene->getEntityDrawZ(entA) < scene->getEntityDrawZ(entB) ? entA : entB;
    const entt::entity higherEnt = lowerEnt == entA ? entB : entA;

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(lowerEnt);
    scene->updateDrawOrder(true);
    EXPECT_GT(scene->getEntityDrawZ(lowerEnt),
              scene->getEntityDrawZ(higherEnt));

    // Deselecting preserves the promoted order without popping back behind.
    reg.clear<ECS::Comps::Selected>();
    scene->updateDrawOrder(true);
    EXPECT_GT(scene->getEntityDrawZ(lowerEnt),
              scene->getEntityDrawZ(higherEnt));

    // Selecting the other component then brings it to the front.
    reg.emplace<ECS::Comps::Selected>(higherEnt);
    scene->updateDrawOrder(true);
    EXPECT_GT(scene->getEntityDrawZ(higherEnt),
              scene->getEntityDrawZ(lowerEnt));

    // Draw ordering never mutates persisted Transform::position.z values.
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entA).position.z, origZA);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entB).position.z, origZB);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entProbe).position.z,
                    origZProbe);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entText).position.z,
                    origZText);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entImage).position.z,
                    origZImage);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entGroup).position.z,
                    origZGroup);
}

TEST_F(SceneSimSyncTest,
       HierarchicalAutoLayoutOrdersRanksHandlesCyclesClearsBendsAndUndoes) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;
    namespace Layout = Bess::Core::Canvas::Layout;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto notDef = getOrRegisterTestNotDef();
    auto orDef = getOrRegisterTestAndDef();
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(notDef, nullptr);
    ASSERT_NE(orDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto addNode = [&](const std::shared_ptr<Bess::SimEngine::Drivers::CompDef> &def,
                       float x,
                       float y,
                       float z = 0.f) {
        return actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(x, y, z),
                               .compDef = def,
                           })
            .valueOr(UUID::null);
    };
    auto portId = [&](const UUID &nodeId, PortDirection dir, size_t idx) {
        const auto ports = Slots::collectOrderedPorts(
            state, reg, state.findEntity(nodeId), dir);
        return reg.get<ECS::Comps::Id>(ports.at(idx)).id;
    };

    const UUID inpId = addNode(inpDef, 400.f, 100.f, 0.25f);
    const UUID outId = addNode(outDef, -400.f, 200.f, 0.f);
    ASSERT_NE(inpId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    // Disconnected graph: auto-layout reports applied=false and leaves nodes.
    ASSERT_TRUE(actions.canExecute("scene.auto_layout", execCtx));
    const auto disconnectedAct =
        actions.executeAction("scene.auto_layout", execCtx);
    ASSERT_TRUE(disconnectedAct.ok);
    const auto disconnectedRes =
        disconnectedAct.valueOr(Layout::HierarchicalLayoutResult{});
    EXPECT_FALSE(disconnectedRes.applied);
    EXPECT_EQ(disconnectedRes.laidOutNodes, 2u);
    EXPECT_EQ(disconnectedRes.uniqueEdges, 0u);
    EXPECT_FLOAT_EQ(
        reg.get<ECS::Comps::Transform>(state.findEntity(inpId)).position.x,
        400.f);

    // Build a scrambled 3-stage pipeline: Digital Input -> NOT -> Digital Output.
    const UUID notId = addNode(notDef, 0.f, -50.f, 0.10f);
    ASSERT_NE(notId, UUID::null);

    const UUID conn1Id = Conns::connectPortEntities(
        *session,
        sceneId,
        portId(inpId, PortDirection::output, 0),
        portId(notId, PortDirection::input, 0));
    const UUID conn2Id = Conns::connectPortEntities(
        *session,
        sceneId,
        portId(notId, PortDirection::output, 0),
        portId(outId, PortDirection::input, 0));
    ASSERT_NE(conn1Id, UUID::null);
    ASSERT_NE(conn2Id, UUID::null);

    // Add a manual bend on conn1 to verify auto-layout clears and undoes it.
    {
        auto &conn1 =
            reg.get<ECS::Comps::Connection>(state.findEntity(conn1Id));
        conn1.hasCustomSegments = true;
        conn1.segments = {ECS::Comps::WireSegment{
            .orientation = ECS::Comps::WireSegOrientation::horizontal,
            .delta = 40.f}};
    }

    const auto actRes = actions.executeAction("scene.auto_layout", execCtx);
    ASSERT_TRUE(actRes.ok);
    const auto layoutRes = actRes.valueOr(Layout::HierarchicalLayoutResult{});
    EXPECT_TRUE(layoutRes.applied);
    EXPECT_EQ(layoutRes.laidOutNodes, 3u);
    EXPECT_EQ(layoutRes.uniqueEdges, 2u);

    const auto &inpTf =
        reg.get<ECS::Comps::Transform>(state.findEntity(inpId));
    const auto &notTf =
        reg.get<ECS::Comps::Transform>(state.findEntity(notId));
    const auto &outTf =
        reg.get<ECS::Comps::Transform>(state.findEntity(outId));
    EXPECT_LT(inpTf.position.x, notTf.position.x);
    EXPECT_LT(notTf.position.x, outTf.position.x);
    EXPECT_FLOAT_EQ(inpTf.position.z, 0.25f);
    EXPECT_FLOAT_EQ(notTf.position.z, 0.10f);
    EXPECT_FLOAT_EQ(outTf.position.z, 0.f);
    {
        const auto &conn1 =
            reg.get<ECS::Comps::Connection>(state.findEntity(conn1Id));
        EXPECT_FALSE(conn1.hasCustomSegments);
        EXPECT_TRUE(conn1.segments.empty());
    }

    // Single Undo restores original scrambled coordinates and custom bend.
    txn->undo();
    EXPECT_FLOAT_EQ(
        reg.get<ECS::Comps::Transform>(state.findEntity(inpId)).position.x,
        400.f);
    EXPECT_FLOAT_EQ(
        reg.get<ECS::Comps::Transform>(state.findEntity(notId)).position.x,
        0.f);
    EXPECT_FLOAT_EQ(
        reg.get<ECS::Comps::Transform>(state.findEntity(outId)).position.x,
        -400.f);
    {
        const auto &conn1 =
            reg.get<ECS::Comps::Connection>(state.findEntity(conn1Id));
        EXPECT_TRUE(conn1.hasCustomSegments);
        EXPECT_EQ(conn1.segments.size(), 1u);
    }

    // Redo reapplies the ranked layout cleanly.
    txn->redo();
    EXPECT_LT(
        reg.get<ECS::Comps::Transform>(state.findEntity(inpId)).position.x,
        reg.get<ECS::Comps::Transform>(state.findEntity(notId)).position.x);
    EXPECT_LT(
        reg.get<ECS::Comps::Transform>(state.findEntity(notId)).position.x,
        reg.get<ECS::Comps::Transform>(state.findEntity(outId)).position.x);
    EXPECT_FALSE(
        reg.get<ECS::Comps::Connection>(state.findEntity(conn1Id))
            .hasCustomSegments);

    // Cyclic feedback loop (OR <-> NOT driven by an input placed to the right).
    const UUID cycInp = addNode(inpDef, 900.f, 0.f);
    const UUID cycOr = addNode(orDef, -100.f, 0.f);
    const UUID cycNot = addNode(notDef, -300.f, 0.f);
    ASSERT_NE(cycInp, UUID::null);
    ASSERT_NE(cycOr, UUID::null);
    ASSERT_NE(cycNot, UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  sceneId,
                  portId(cycInp, PortDirection::output, 0),
                  portId(cycOr, PortDirection::input, 0)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  sceneId,
                  portId(cycOr, PortDirection::output, 0),
                  portId(cycNot, PortDirection::input, 0)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  sceneId,
                  portId(cycNot, PortDirection::output, 0),
                  portId(cycOr, PortDirection::input, 1)),
              UUID::null);

    const auto cycAct = actions.executeAction("scene.auto_layout", execCtx);
    ASSERT_TRUE(cycAct.ok);
    const auto cycRes = cycAct.valueOr(Layout::HierarchicalLayoutResult{});
    EXPECT_TRUE(cycRes.applied);
    EXPECT_LT(
        reg.get<ECS::Comps::Transform>(state.findEntity(cycInp)).position.x,
        reg.get<ECS::Comps::Transform>(state.findEntity(cycOr)).position.x);
    EXPECT_LT(
        reg.get<ECS::Comps::Transform>(state.findEntity(cycInp)).position.x,
        reg.get<ECS::Comps::Transform>(state.findEntity(cycNot)).position.x);
}

TEST_F(SceneSimSyncTest, HierarchicalAutoLayoutInsideModulePinsBoundaryNodes) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conns = Bess::Core::Canvas::Connections;
    namespace Slots = Bess::Core::Canvas::Slots;
    namespace Layout = Bess::Core::Canvas::Layout;

    auto &rootState = *scene->getSceneState();
    auto &rootReg = rootState.getRegistry();
    const UUID rootSceneId = scene->getSceneId();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto notDef = getOrRegisterTestNotDef();
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(notDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto rootCtx =
        ActionSys::ActionExecCtx::forScene(session, &rootState, rootSceneId);

    auto addNode = [&](const std::shared_ptr<Bess::SimEngine::Drivers::CompDef> &def,
                       float x,
                       float y) {
        return actions
            .executeAction(Actions::AddCompAction::Name,
                           rootCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(x, y, 0.f),
                               .compDef = def,
                           })
            .valueOr(UUID::null);
    };
    auto portId = [&](const UUID &nodeId, PortDirection dir, size_t idx) {
        const auto ports = Slots::collectOrderedPorts(
            rootState, rootReg, rootState.findEntity(nodeId), dir);
        return rootReg.get<ECS::Comps::Id>(ports.at(idx)).id;
    };

    const UUID inpId = addNode(inpDef, -200.f, 0.f);
    const UUID notId = addNode(notDef, 0.f, 0.f);
    const UUID outId = addNode(outDef, 200.f, 0.f);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  portId(inpId, PortDirection::output, 0),
                  portId(notId, PortDirection::input, 0)),
              UUID::null);
    ASSERT_NE(Conns::connectPortEntities(
                  *session,
                  rootSceneId,
                  portId(notId, PortDirection::output, 0),
                  portId(outId, PortDirection::input, 0)),
              UUID::null);

    rootReg.clear<ECS::Comps::Selected>();
    rootReg.emplace<ECS::Comps::Selected>(rootState.findEntity(notId));
    const UUID modId =
        actions
            .executeAction("scene.create_module_from_selection",
                           rootCtx,
                           Actions::CreateModuleFromSelectionPayload{
                               .name = "InvMod",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(modId, UUID::null);

    const UUID innerSceneId =
        rootReg.get<ECS::Comps::Module>(rootState.findEntity(modId))
            .innerSceneId;
    auto innerScene = session->scenes().getSceneWithId(innerSceneId);
    ASSERT_NE(innerScene, nullptr);
    ASSERT_NE(innerScene->getSceneState(), nullptr);

    auto &innerState = *innerScene->getSceneState();
    auto &innerReg = innerState.getRegistry();

    entt::entity bndInEnt = entt::null;
    entt::entity bndOutEnt = entt::null;
    const entt::entity innerNotEnt = innerState.findEntity(notId);
    ASSERT_TRUE(innerNotEnt != entt::null);

    innerReg.view<ECS::Comps::ModuleBoundary>().each(
        [&](entt::entity ent, const ECS::Comps::ModuleBoundary &bnd) {
            if (bnd.role == ECS::Comps::ModuleBoundaryRole::input) {
                bndInEnt = ent;
            } else {
                bndOutEnt = ent;
            }
        });
    ASSERT_TRUE(bndInEnt != entt::null);
    ASSERT_TRUE(bndOutEnt != entt::null);

    // Scramble boundary and inner node X positions backwards.
    innerReg.get<ECS::Comps::Transform>(bndOutEnt).position = {-300.f, 0.f, 0.f};
    innerReg.get<ECS::Comps::Transform>(innerNotEnt).position = {0.f, 0.f, 0.f};
    innerReg.get<ECS::Comps::Transform>(bndInEnt).position = {300.f, 0.f, 0.f};

    auto innerCtx =
        ActionSys::ActionExecCtx::forScene(session, &innerState, innerSceneId);
    const auto res = actions.executeAction("scene.auto_layout", innerCtx);
    ASSERT_TRUE(res.ok);
    const auto layoutRes = res.valueOr(Layout::HierarchicalLayoutResult{});
    EXPECT_TRUE(layoutRes.applied);

    const float xIn = innerReg.get<ECS::Comps::Transform>(bndInEnt).position.x;
    const float xNot =
        innerReg.get<ECS::Comps::Transform>(innerNotEnt).position.x;
    const float xOut =
        innerReg.get<ECS::Comps::Transform>(bndOutEnt).position.x;
    EXPECT_LT(xIn, xNot);
    EXPECT_LT(xNot, xOut);
}

TEST_F(SceneSimSyncTest, SchematicSymbolRegistryBuiltinsAndCustomRegistration) {
    using Bess::Core::Canvas::SchematicSymbolDesc;
    using Bess::Core::Canvas::SchematicSymbolRegistry;

    auto &reg = SchematicSymbolRegistry::instance();
    reg.registerBuiltinSymbols();

    const std::array<const char *, 8> builtinNames{
        "AND Gate",
        "NAND Gate",
        "OR Gate",
        "NOR Gate",
        "XOR Gate",
        "XNOR Gate",
        "NOT Gate",
        "Buffer",
    };
    for (const char *name : builtinNames) {
        const auto sym = reg.findSymbol(name);
        ASSERT_NE(sym, nullptr) << "Missing built-in symbol: " << name;
        ASSERT_FALSE(sym->diagram.getPaths().empty());
        for (const auto &path : sym->diagram.getPaths()) {
            const auto b = path.bounds();
            ASSERT_TRUE(b.valid);
            EXPECT_GE(b.min.x, -0.2f);
            EXPECT_GE(b.min.y, -0.2f);
            EXPECT_LE(b.max.x, 1.2f);
            EXPECT_LE(b.max.y, 1.2f);
        }
    }

    // Case-insensitive, alias lookup, and full-width AND extent.
    EXPECT_NE(reg.findSymbol("  and gate  "), nullptr);
    EXPECT_NE(reg.findSymbol("xor"), nullptr);
    EXPECT_NE(reg.findSymbol("NOT"), nullptr);
    EXPECT_GT(reg.findSymbol("OR Gate")->leftPinInset, 0.f);
    EXPECT_GE(reg.findSymbol("AND Gate")->diagram.getPaths().front().bounds().max.x,
              0.99f);

    // Custom plugin symbol registration and cleanup.
    const uint64_t verBefore = reg.version();
    SchematicSymbolDesc custom;
    Bess::Core::Renderer::Path2D p;
    p.moveTo({0.f, 0.f});
    p.lineTo({50.f, 0.f});
    p.lineTo({50.f, 50.f});
    p.lineTo({0.f, 50.f});
    p.close();
    custom.diagram.setSize({50.f, 50.f});
    custom.diagram.addPath(p);
    custom.showName = true;

    reg.registerSymbol("Plugin Custom Block", custom);
    EXPECT_GT(reg.version(), verBefore);
    const auto found = reg.findSymbol("plugin custom block");
    ASSERT_NE(found, nullptr);
    EXPECT_TRUE(found->showName);
    ASSERT_EQ(found->diagram.getPaths().size(), 1u);

    reg.unregisterSymbol("Plugin Custom Block");
    EXPECT_EQ(reg.findSymbol("Plugin Custom Block"), nullptr);
}

TEST_F(SceneSimSyncTest,
       SchematicSceneSharesSceneStateAndMaintainsDisjointZSlices) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using Bess::Core::Canvas::SchematicScene;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID compA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID compB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(30.f, 10.f, 0.f),
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = glm::vec3(40.f, 10.f, 0.f),
                               .name = "TP1",
                           })
            .valueOr(UUID::null);
    const UUID textId =
        actions
            .executeAction("scene.add_text",
                           execCtx,
                           Actions::AddTextPayload{
                               .pos = glm::vec3(50.f, 10.f, 0.f),
                               .text = "Schematic Note",
                               .fontSize = 14.f,
                           })
            .valueOr(UUID::null);
    const UUID imageId =
        actions
            .executeAction("scene.add_image",
                           execCtx,
                           Actions::AddImagePayload{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .name = "Sheet",
                           })
            .valueOr(UUID::null);
    const UUID groupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .name = "Subblock",
                               .memberIds = {compA, compB},
                               .wrapSelectionIfEmpty = false,
                           })
            .valueOr(UUID::null);

    ASSERT_NE(compA, UUID::null);
    ASSERT_NE(compB, UUID::null);
    ASSERT_NE(probeId, UUID::null);
    ASSERT_NE(textId, UUID::null);
    ASSERT_NE(imageId, UUID::null);
    ASSERT_NE(groupId, UUID::null);

    const entt::entity entA = state.findEntity(compA);
    const entt::entity entB = state.findEntity(compB);
    const entt::entity entProbe = state.findEntity(probeId);
    const entt::entity entText = state.findEntity(textId);
    const entt::entity entImage = state.findEntity(imageId);
    const entt::entity entGroup = state.findEntity(groupId);

    const float origZA = reg.get<ECS::Comps::Transform>(entA).position.z;
    const float origZB = reg.get<ECS::Comps::Transform>(entB).position.z;

    // Attach SchematicScene directly to the shared ISceneState.
    SchematicScene schemScene;
    schemScene.setSceneState(scene->getSceneState());
    schemScene.setSceneId(sceneId);
    schemScene.init();

    EXPECT_EQ(schemScene.getSceneState(), scene->getSceneState());
    EXPECT_EQ(schemScene.getUISystem(), nullptr);

    reg.clear<ECS::Comps::Selected>();
    schemScene.updateDrawOrder(true);

    const float zGroup = schemScene.getEntityDrawZ(entGroup);
    const float zImage = schemScene.getEntityDrawZ(entImage);
    const std::array<float, 4> fgZ{
        schemScene.getEntityDrawZ(entA),
        schemScene.getEntityDrawZ(entB),
        schemScene.getEntityDrawZ(entProbe),
        schemScene.getEntityDrawZ(entText),
    };

    EXPECT_LT(zGroup, -5.0f);
    EXPECT_GT(zImage, -5.0f);
    EXPECT_LT(zImage, -1.5f);
    for (float z : fgZ) {
        EXPECT_GE(z, SchematicScene::kNodeZBase);
    }
    for (size_t i = 0; i < fgZ.size(); ++i) {
        for (size_t j = i + 1; j < fgZ.size(); ++j) {
            EXPECT_GE(std::abs(fgZ[i] - fgZ[j]),
                      SchematicScene::kEntityZStride - 1e-4f);
        }
    }

    // Selection promotes the back node and remains sticky after deselection.
    const entt::entity lowerEnt =
        schemScene.getEntityDrawZ(entA) < schemScene.getEntityDrawZ(entB)
            ? entA
            : entB;
    const entt::entity higherEnt = lowerEnt == entA ? entB : entA;

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(lowerEnt);
    schemScene.updateDrawOrder(true);
    EXPECT_GT(schemScene.getEntityDrawZ(lowerEnt),
              schemScene.getEntityDrawZ(higherEnt));

    reg.clear<ECS::Comps::Selected>();
    schemScene.updateDrawOrder(true);
    EXPECT_GT(schemScene.getEntityDrawZ(lowerEnt),
              schemScene.getEntityDrawZ(higherEnt));

    // Body rect insets horizontally only on sides that have pins.
    const auto bothBody =
        SchematicScene::computeBodyRect({100.f, 50.f}, {120.f, 80.f}, true, true);
    EXPECT_GT(bothBody.leftEdge, 40.f);
    EXPECT_LT(bothBody.rightEdge, 160.f);
    EXPECT_NEAR(bothBody.center.x, 100.f, 1e-3f);

    const auto outOnlyBody = SchematicScene::computeBodyRect(
        {100.f, 50.f}, {120.f, 80.f}, false, true);
    EXPECT_NEAR(outOnlyBody.leftEdge, 40.f, 1e-3f);
    EXPECT_LT(outOnlyBody.rightEdge, 160.f);

    // Symmetric schematic pin placement on a 2-input, 1-output AND gate.
    auto andDef = getOrRegisterTestAndDef();
    ASSERT_NE(andDef, nullptr);
    const UUID andId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(200.f, 80.f, 0.f),
                               .compDef = andDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(andId, UUID::null);
    const auto andLayout =
        SchematicScene::computeNodeLayout(state, reg, state.findEntity(andId));
    ASSERT_EQ(andLayout.ports.size(), 3u);
    std::vector<SchematicScene::SchematicPortGeom> andInputs;
    std::vector<SchematicScene::SchematicPortGeom> andOutputs;
    for (const auto &p : andLayout.ports) {
        if (p.isInput) {
            andInputs.push_back(p);
        } else {
            andOutputs.push_back(p);
        }
    }
    ASSERT_EQ(andInputs.size(), 2u);
    ASSERT_EQ(andOutputs.size(), 1u);
    EXPECT_NEAR((andInputs[0].tipPos.y + andInputs[1].tipPos.y) * 0.5f,
                andLayout.body.center.y,
                1e-3f);
    EXPECT_NEAR(andOutputs[0].tipPos.y, andLayout.body.center.y, 1e-3f);
    EXPECT_NEAR(andLayout.body.leftEdge - andInputs[0].tipPos.x,
                SchematicScene::kPinLeadLength,
                1e-3f);
    EXPECT_NEAR(andOutputs[0].tipPos.x - andLayout.body.rightEdge,
                SchematicScene::kPinLeadLength,
                1e-3f);

    // Destroying SchematicScene must not disturb the shared ISceneState.
    schemScene.destroy();
    EXPECT_TRUE(state.findEntity(compA) != entt::null);
    EXPECT_TRUE(state.findEntity(compB) != entt::null);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entA).position.z, origZA);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(entB).position.z, origZB);
}

TEST_F(SceneSimSyncTest,
       SchematicDiagramNormalizeIsIdempotentAndPluginSymbolsOverrideBuiltins) {
    using namespace Bess::Core::Canvas;

    Bess::Canvas::SchematicDiagram diag;
    Bess::Core::Renderer::Path2D path;
    path.moveTo({0.f, 0.f});
    path.lineTo({100.f, 50.f});
    path.lineTo({0.f, 100.f});
    path.close();
    diag.addPath(path);
    diag.setSize({100.f, 100.f});

    EXPECT_FALSE(diag.isNormalized());
    diag.normalizePaths();
    EXPECT_TRUE(diag.isNormalized());
    ASSERT_EQ(diag.getPaths().size(), 1u);
    const auto firstMaxX = diag.getPaths()[0].bounds().max.x;
    EXPECT_NEAR(firstMaxX, 1.0f, 1e-3f);

    // Calling normalizePaths a second time must be a no-op.
    diag.normalizePaths();
    EXPECT_NEAR(diag.getPaths()[0].bounds().max.x, firstMaxX, 1e-4f);

    // Mutating paths via getPathsMut() invalidates the normalized flag.
    (void)diag.getPathsMut();
    EXPECT_FALSE(diag.isNormalized());

    // Zero-sized diagrams safely skip normalization instead of dividing by zero.
    Bess::Canvas::SchematicDiagram emptySized;
    emptySized.addPath(path);
    emptySized.setSize({0.f, 0.f});
    emptySized.normalizePaths();
    EXPECT_FALSE(emptySized.isNormalized());

    // Plugin symbol overrides built-in AND Gate and survives registerBuiltinSymbols().
    auto &symReg = SchematicSymbolRegistry::instance();
    SchematicSymbolDesc customAnd;
    customAnd.diagram = diag;
    customAnd.leftPinInset = 0.21f;
    customAnd.ownerPlugin = "UnitTestPlugin";
    symReg.registerSymbol("AND Gate", customAnd);
    symReg.registerBuiltinSymbols();

    const auto resolved = symReg.findSymbol("AND Gate");
    ASSERT_NE(resolved, nullptr);
    EXPECT_EQ(resolved->ownerPlugin, "UnitTestPlugin");
    EXPECT_NEAR(resolved->leftPinInset, 0.21f, 1e-4f);

    // Unregistering by owner restores the built-in fallback.
    symReg.unregisterByOwner("UnitTestPlugin");
    const auto fallback = symReg.findSymbol("AND Gate");
    ASSERT_NE(fallback, nullptr);
    EXPECT_TRUE(fallback->ownerPlugin.empty());
    EXPECT_NEAR(fallback->leftPinInset, 0.f, 1e-4f);
}

TEST_F(SceneSimSyncTest, ComponentExtensionRegistryAndNodeUIOwnerCleanup) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using namespace Bess::Core::Canvas;

    auto &extReg = ComponentExtensionRegistry::instance();
    int cleanupCount = 0;

    ComponentExtension ext1;
    ext1.compDefName = "TestExtComp";
    ext1.ownerPlugin = "OwnerA";
    ext1.icon = "IC";
    ext1.minBodySize = {48.f, 36.f};
    ext1.onCleanup = [&cleanupCount]() { ++cleanupCount; };
    ASSERT_TRUE(extReg.registerExtension(ext1));

    const auto found = extReg.findForCompDef("  testextcomp ");
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->icon, "IC");
    EXPECT_FLOAT_EQ(found->minBodySize.x, 48.f);

    // Replacing an extension invokes the prior onCleanup hook.
    ComponentExtension ext2 = ext1;
    ext2.icon = "IC2";
    ext2.onCleanup = [&cleanupCount]() { ++cleanupCount; };
    ASSERT_TRUE(extReg.registerExtension(ext2));
    EXPECT_EQ(cleanupCount, 1);
    EXPECT_EQ(extReg.findForCompDef("TestExtComp")->icon, "IC2");

    extReg.unregisterByOwner("OwnerA");
    EXPECT_EQ(cleanupCount, 2);
    EXPECT_EQ(extReg.findForCompDef("TestExtComp"), nullptr);

    // Verify NodeUIRegistry owner cleanup causes SceneUISystem to strip EntityUI.
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto customDef = makeDigitalDef("TestPluginUINode", 0, 1);
    const UUID entId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = customDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(entId, UUID::null);
    const entt::entity ent = state.findEntity(entId);
    ASSERT_TRUE(ent != entt::null);

    auto &uiReg = NodeUIRegistry::instance();
    ASSERT_TRUE(uiReg.registerForCompDefName(
        "TestPluginUINode",
        [](const NodeUICtx &ctx) {
            Bess::Canvas::UI::View ui{*ctx.uiHostState};
            return ui.label("HelloPlugin");
        },
        nullptr,
        100,
        true,
        "OwnerA",
        false));

    SceneUISystem uiSys;
    uiSys.init(scene->getSceneState());
    uiSys.syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).providerId,
              "comp_def.TestPluginUINode");

    uiReg.unregisterByOwner("OwnerA");
    uiSys.syncEntities(state, scene->getSceneId(), 2);
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityUI>(ent));
    uiSys.destroy();
}

TEST_F(SceneSimSyncTest,
       SurgicalNodeUIProviderVersionInvalidationAndCaseInsensitiveMatch) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using namespace Bess::Core::Canvas;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    auto customDef = makeDigitalDef("MixedCasePluginNode", 0, 1);
    const UUID entId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = customDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(entId, UUID::null);
    const entt::entity ent = state.findEntity(entId);
    ASSERT_TRUE(ent != entt::null);

    auto &uiReg = NodeUIRegistry::instance();
    auto &extReg = ComponentExtensionRegistry::instance();
    auto &symReg = SchematicSymbolRegistry::instance();

    int buildCount = 0;
    auto registerPrimary = [&](const std::string &text) {
        ASSERT_TRUE(uiReg.registerForCompDefName(
            "  mixedcasepluginnode  ",
            [&buildCount, text](const NodeUICtx &ctx) {
                ++buildCount;
                Bess::Canvas::UI::View ui{*ctx.uiHostState};
                return ui.label(text);
            },
            nullptr,
            100,
            true,
            "SurgicalOwnerA",
            false));
    };

    registerPrimary("V1");

    ComponentExtension ext;
    ext.compDefName = "MixedCasePluginNode";
    ext.ownerPlugin = "SurgicalOwnerA";
    ext.icon = "X";
    ASSERT_TRUE(extReg.registerExtension(ext));

    SchematicSymbolDesc sym;
    sym.ownerPlugin = "SurgicalOwnerA";
    symReg.registerSymbol("MixedCasePluginNode", sym);

    SceneUISystem uiSys;
    uiSys.init(scene->getSceneState());
    uiSys.syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    const UUID initialRootId = reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId;
    const uint64_t initialProviderVer =
        reg.get<ECS::Comps::EntityUI>(ent).providerVersion;
    EXPECT_EQ(buildCount, 1);
    EXPECT_GT(initialProviderVer, 0u);

    // Registering and removing an unrelated plugin provider must not rebuild ent.
    ASSERT_TRUE(uiReg.registerForCompDefName(
        "UnrelatedNodeType",
        [](const NodeUICtx &ctx) {
            Bess::Canvas::UI::View ui{*ctx.uiHostState};
            return ui.label("Other");
        },
        nullptr,
        100,
        true,
        "SurgicalOwnerB",
        false));
    uiSys.syncEntities(state, scene->getSceneId(), 2);
    EXPECT_EQ(buildCount, 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId, initialRootId);

    uiReg.unregisterByOwner("SurgicalOwnerB");
    uiSys.syncEntities(state, scene->getSceneId(), 3);
    EXPECT_EQ(buildCount, 1);
    EXPECT_EQ(reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId, initialRootId);

    // Re-registering ent's own provider bumps providerVersion and rebuilds UI.
    registerPrimary("V2");
    uiSys.syncEntities(state, scene->getSceneId(), 4);
    EXPECT_EQ(buildCount, 2);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(ent));
    EXPECT_NE(reg.get<ECS::Comps::EntityUI>(ent).rootWidgetId, initialRootId);
    EXPECT_GT(reg.get<ECS::Comps::EntityUI>(ent).providerVersion,
              initialProviderVer);

    // Unified clear helper cleans all 3 Scene registries for the owner.
    clearPluginSceneRegistries("SurgicalOwnerA");
    EXPECT_EQ(extReg.findForCompDef("MixedCasePluginNode"), nullptr);
    EXPECT_EQ(symReg.findSymbol("MixedCasePluginNode"), nullptr);
    uiSys.syncEntities(state, scene->getSceneId(), 5);
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityUI>(ent));
    uiSys.destroy();
}

TEST_F(SceneSimSyncTest, SceneRegistriesAreThreadSafeUnderConcurrentReload) {
    using namespace Bess::Core::Canvas;

    auto &extReg = ComponentExtensionRegistry::instance();
    auto &symReg = SchematicSymbolRegistry::instance();
    auto &uiReg = NodeUIRegistry::instance();
    symReg.registerBuiltinSymbols();
    uiReg.registerBuiltinProviders();

    entt::registry mockReg;
    const entt::entity mockEnt = mockReg.create();
    auto mockDef = makeDigitalDef("ConcurrentHotReloadNode", 0, 1);
    mockReg.emplace<ECS::Comps::SimEngineHandle>(
        mockEnt, ECS::Comps::SimEngineHandle{.def = mockDef});

    std::atomic<bool> stop{false};
    std::atomic<int> readHits{0};

    std::thread writer([&]() {
        for (int i = 0; i < 150; ++i) {
            ComponentExtension ext;
            ext.compDefName = "ConcurrentHotReloadNode";
            ext.ownerPlugin = "ConcurrentTestPlugin";
            ext.icon = "I" + std::to_string(i);
            extReg.registerExtension(ext);

            SchematicSymbolDesc sym;
            sym.ownerPlugin = "ConcurrentTestPlugin";
            sym.leftPinInset = 0.1f;
            symReg.registerSymbol("ConcurrentHotReloadNode", sym);

            uiReg.registerForCompDefName(
                "ConcurrentHotReloadNode",
                [](const NodeUICtx &)
                    -> std::shared_ptr<Bess::Canvas::UI::UISceneComponent> {
                    return nullptr;
                },
                nullptr,
                100,
                true,
                "ConcurrentTestPlugin",
                false);

            if (i % 3 == 0) {
                clearPluginSceneRegistries("ConcurrentTestPlugin");
            }
        }
        clearPluginSceneRegistries("ConcurrentTestPlugin");
        stop.store(true, std::memory_order_release);
    });

    std::thread reader([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            if (const auto ext =
                    extReg.findForCompDef("ConcurrentHotReloadNode")) {
                if (!ext->icon.empty()) {
                    readHits.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (const auto sym = symReg.findSymbol("ConcurrentHotReloadNode")) {
                if (sym->ownerPlugin == "ConcurrentTestPlugin") {
                    readHits.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (const auto prov = uiReg.resolve(mockReg, mockEnt)) {
                if (!prov->id.empty()) {
                    readHits.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    });

    writer.join();
    reader.join();

    EXPECT_EQ(extReg.findForCompDef("ConcurrentHotReloadNode"), nullptr);
    EXPECT_EQ(symReg.findSymbol("ConcurrentHotReloadNode"), nullptr);
    EXPECT_GE(readHits.load(), 0);
}

TEST_F(SceneSimSyncTest, BessPluginRegistersSceneSymbolsExtensionsAndClockUI) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using namespace Bess::Core::Canvas;

    const std::filesystem::path pluginPath = "plugins/bess-plugin/main.py";
    if (!std::filesystem::exists(pluginPath)) {
        GTEST_SKIP() << "plugins/bess-plugin/main.py not found in working dir";
    }

    auto &pm = Bess::Plugins::PluginManager::getInstance();
    const bool alreadyLoaded = pm.isPluginLoaded("BESS Plugin");
    if (!alreadyLoaded) {
        ASSERT_TRUE(pm.loadPlugin(pluginPath.string(), false));
    }

    auto handle = pm.getPlugin("BESS Plugin");
    ASSERT_NE(handle, nullptr);

    auto &symReg = SchematicSymbolRegistry::instance();
    symReg.registerBuiltinSymbols();
    for (const char *gateName : {"AND Gate",
                                 "NAND Gate",
                                 "OR Gate",
                                 "NOR Gate",
                                 "XOR Gate",
                                 "XNOR Gate",
                                 "NOT Gate",
                                 "Buffer Gate"}) {
        const auto sym = symReg.findSymbol(gateName);
        ASSERT_NE(sym, nullptr) << "Missing schematic symbol for " << gateName;
        EXPECT_EQ(sym->ownerPlugin, "BESS Plugin")
            << "Expected plugin-owned symbol for " << gateName;
        EXPECT_FALSE(sym->diagram.getPaths().empty());
        EXPECT_TRUE(sym->diagram.isNormalized());
    }

    auto &extReg = ComponentExtensionRegistry::instance();
    const auto clockExt = extReg.findForCompDef("Clock");
    ASSERT_NE(clockExt, nullptr);
    EXPECT_TRUE(static_cast<bool>(clockExt->drawProperties));

    const auto outExt = extReg.findForCompDef("Digital Output");
    ASSERT_NE(outExt, nullptr);
    EXPECT_TRUE(static_cast<bool>(outExt->drawBody));

    const auto segExt = extReg.findForCompDef("Seven Segment Display");
    ASSERT_NE(segExt, nullptr);
    EXPECT_TRUE(static_cast<bool>(segExt->drawBody));
    EXPECT_GT(segExt->minBodySize.y, 100.f);

    const auto andExt = extReg.findForCompDef("AND Gate");
    ASSERT_NE(andExt, nullptr);
    EXPECT_FALSE(andExt->icon.empty());

    // Find Clock CompDef from the plugin and verify SceneUISystem mounts its UI.
    std::shared_ptr<Bess::SimEngine::Drivers::CompDef> clockDef;
    for (const auto &def : handle->onCompCatalogLoad()) {
        if (def && def->getName() == "Clock") {
            clockDef = def;
            break;
        }
    }
    ASSERT_NE(clockDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID clockId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(40.f, 40.f, 0.f),
                               .compDef = clockDef->clone(),
                           })
            .valueOr(UUID::null);
    ASSERT_NE(clockId, UUID::null);

    const entt::entity clockEnt = state.findEntity(clockId);
    ASSERT_TRUE(clockEnt != entt::null);

    SceneUISystem uiSys;
    uiSys.init(scene->getSceneState());
    uiSys.syncEntities(state, scene->getSceneId(), 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(clockEnt));
    const auto &mounted = reg.get<ECS::Comps::EntityUI>(clockEnt);
    EXPECT_EQ(mounted.providerId, "comp_def.Clock");
    EXPECT_NE(mounted.rootWidgetId, UUID::null);
    EXPECT_TRUE(uiSys.getUIHostState().isComponentValid(mounted.rootWidgetId));

    // Verify ctx.find_widget syncs mutated Clock parameters back to mounted UI
    // controls and that ClockDefinition guards extreme duty/frequency values.
    {
        pybind11::gil_scoped_acquire gil;
        auto instDef = reg.get<ECS::Comps::SimEngineHandle>(clockEnt).def;
        ASSERT_NE(instDef, nullptr);
        pybind11::object pyClock = pybind11::cast(instDef);
        pyClock.attr("frequency") = 42.5;
        pyClock.attr("duty_cycle") = 0.75;

        // Verify extreme duty/frequency clamping never produces TimeNS(0).
        auto scratchClock =
            std::dynamic_pointer_cast<DigCompDef>(clockDef->clone());
        ASSERT_NE(scratchClock, nullptr);
        pybind11::object pyScratch = pybind11::cast(scratchClock);
        pyScratch.attr("duty_cycle") = 0.0;
        EXPECT_GE(scratchClock->getInitialSimDelay().count(), 1);
        EXPECT_GE(scratchClock->getSelfSimDelay().count(), 1);
        pyScratch.attr("duty_cycle") = 1.0;
        EXPECT_GE(scratchClock->getInitialSimDelay().count(), 1);
        EXPECT_GE(scratchClock->getSelfSimDelay().count(), 1);
        pyScratch.attr("frequency") = 1e12;
        EXPECT_GE(scratchClock->getInitialSimDelay().count(), 1);
        pyScratch.attr("frequency") = std::numeric_limits<double>::infinity();
        EXPECT_THROW((void)scratchClock->getInitialSimDelay(),
                     pybind11::error_already_set);
    }

    uiSys.syncEntities(state, scene->getSceneId(), 2);

    // Inspect mounted controls to confirm _sync_clock_ui updated them via find_widget.
    Bess::Canvas::UI::TextBoxComp *freqTb = nullptr;
    Bess::Canvas::UI::SliderComp *dutySlider = nullptr;
    for (const auto &[id, comp] : uiSys.getUIHostState().getAllComponents()) {
        (void)id;
        if (auto *tb = dynamic_cast<Bess::Canvas::UI::TextBoxComp *>(comp.get());
            tb && tb->getName() == "clock_freq") {
            freqTb = tb;
        }
        if (auto *sl = dynamic_cast<Bess::Canvas::UI::SliderComp *>(comp.get());
            sl && sl->getName() == "Duty") {
            dutySlider = sl;
        }
    }
    ASSERT_NE(freqTb, nullptr);
    ASSERT_NE(dutySlider, nullptr);
    EXPECT_EQ(freqTb->getValue(), "42.5");
    EXPECT_NEAR(dutySlider->getValue(), 0.75f, 1e-3f);

    // Unload plugin (never finalize interpreter inside a test) and confirm clean
    // teardown + fallback to built-in schematic symbols.
    uiSys.destroy();
    ASSERT_TRUE(pm.unloadPlugin("BESS Plugin"));
    EXPECT_EQ(extReg.findForCompDef("Clock"), nullptr);
    EXPECT_EQ(extReg.findForCompDef("Digital Output"), nullptr);
    EXPECT_EQ(extReg.findForCompDef("Seven Segment Display"), nullptr);
    const auto fallbackAnd = symReg.findSymbol("AND Gate");
    ASSERT_NE(fallbackAnd, nullptr);
    EXPECT_TRUE(fallbackAnd->ownerPlugin.empty());
}

TEST_F(SceneSimSyncTest, ClockCompDefBinarySaveLoadCopyPasteAndUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    const std::filesystem::path pluginPath = "plugins/bess-plugin/main.py";
    if (!std::filesystem::exists(pluginPath)) {
        GTEST_SKIP() << "plugins/bess-plugin/main.py not found in working dir";
    }

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    auto &pm = Bess::Plugins::PluginManager::getInstance();
    const bool alreadyLoaded = pm.isPluginLoaded("BESS Plugin");
    if (!alreadyLoaded) {
        ASSERT_TRUE(pm.loadPlugin(pluginPath.string(), false));
    }

    auto handle = pm.getPlugin("BESS Plugin");
    ASSERT_NE(handle, nullptr);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    std::shared_ptr<Bess::SimEngine::Drivers::CompDef> clockDef =
        catalog.getComponentDefinition("Clock");
    if (!clockDef) {
        for (const auto &def : handle->onCompCatalogLoad()) {
            if (def) {
                catalog.registerComponent(def);
                if (def->getName() == "Clock") {
                    clockDef = def;
                }
            }
        }
    }
    ASSERT_NE(clockDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID clockId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(80.f, 60.f, 0.f),
                               .compDef = clockDef->clone(),
                           })
            .valueOr(UUID::null);
    ASSERT_NE(clockId, UUID::null);

    const entt::entity clockEnt = state.findEntity(clockId);
    ASSERT_TRUE(clockEnt != entt::null);
    const UUID clockSimId =
        reg.get<ECS::Comps::SimEngineHandle>(clockEnt).simId;
    ASSERT_NE(clockSimId, UUID::null);

    auto serializeCompact = [](const Json::Value &val) {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        return Json::writeString(writer, val);
    };

    auto liveClockJson = [&](const UUID &simId) {
        auto def = session->sim().getComponentDefinition(simId);
        EXPECT_NE(def, nullptr);
        return def ? def->toJson() : Json::Value{};
    };

    const Json::Value initialJson = liveClockJson(clockSimId);
    const double initFreq = initialJson["frequency"].asDouble();
    const double initDuty = initialJson["duty_cycle"].asDouble();
    const std::string initUnit = initialJson["unit"].asString();

    Json::Value edit1 = initialJson;
    edit1["frequency"] = 12.5;
    edit1["duty_cycle"] = 0.35;
    edit1["unit"] = "kHz";

    Json::Value edit2 = edit1;
    edit2["duty_cycle"] = 0.65;

    // Attach a mock EntityUI to confirm sim.update_comp_def and undo/redo
    // mark forceSync so non-every-frame UIs refresh immediately.
    auto &clockUi = reg.emplace<ECS::Comps::EntityUI>(clockEnt);
    clockUi.forceSync = false;

    // Two rapid edits with the same mergeKey coalesce into one undo entry.
    ASSERT_TRUE(actions
                    .executeAction(
                        "sim.update_comp_def",
                        execCtx,
                        Actions::UpdateCompDefPayload{
                            .entityId = clockId,
                            .beforeDefJson = serializeCompact(initialJson),
                            .afterDefJson = serializeCompact(edit1),
                            .applyAfter = true,
                            .mergeKey = "clock.test.coalesce",
                        })
                    .ok);
    EXPECT_TRUE(reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync);
    reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync = false;

    ASSERT_TRUE(actions
                    .executeAction(
                        "sim.update_comp_def",
                        execCtx,
                        Actions::UpdateCompDefPayload{
                            .entityId = clockId,
                            .beforeDefJson = serializeCompact(edit1),
                            .afterDefJson = serializeCompact(edit2),
                            .applyAfter = true,
                            .mergeKey = "clock.test.coalesce",
                        })
                    .ok);

    {
        const Json::Value cur = liveClockJson(clockSimId);
        EXPECT_DOUBLE_EQ(cur["frequency"].asDouble(), 12.5);
        EXPECT_DOUBLE_EQ(cur["duty_cycle"].asDouble(), 0.65);
        EXPECT_EQ(cur["unit"].asString(), "kHz");
    }

    // Single Undo reverts both coalesced edits back to initial defaults.
    reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync = false;
    txn->undo();
    EXPECT_TRUE(reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync);
    {
        const Json::Value cur = liveClockJson(clockSimId);
        EXPECT_DOUBLE_EQ(cur["frequency"].asDouble(), initFreq);
        EXPECT_DOUBLE_EQ(cur["duty_cycle"].asDouble(), initDuty);
        EXPECT_EQ(cur["unit"].asString(), initUnit);
    }

    // Single Redo restores the final coalesced state.
    reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync = false;
    txn->redo();
    EXPECT_TRUE(reg.get<ECS::Comps::EntityUI>(clockEnt).forceSync);
    reg.remove<ECS::Comps::EntityUI>(clockEnt);
    {
        const Json::Value cur = liveClockJson(clockSimId);
        EXPECT_DOUBLE_EQ(cur["frequency"].asDouble(), 12.5);
        EXPECT_DOUBLE_EQ(cur["duty_cycle"].asDouble(), 0.65);
        EXPECT_EQ(cur["unit"].asString(), "kHz");
    }

    // Copy & paste preserves custom Clock parameters.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(clockEnt);
    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    const auto pasteRes = actions.executeAction("scene.paste", execCtx);
    ASSERT_TRUE(pasteRes.ok);
    const auto pastedIds = pasteRes.valueOr(std::vector<UUID>{});
    ASSERT_EQ(pastedIds.size(), 1u);
    const UUID pastedClockId = pastedIds[0];
    ASSERT_NE(pastedClockId, clockId);
    const entt::entity pastedClockEnt = state.findEntity(pastedClockId);
    ASSERT_TRUE(pastedClockEnt != entt::null);
    const UUID pastedClockSimId =
        reg.get<ECS::Comps::SimEngineHandle>(pastedClockEnt).simId;
    {
        const Json::Value pastedJson = liveClockJson(pastedClockSimId);
        EXPECT_DOUBLE_EQ(pastedJson["frequency"].asDouble(), 12.5);
        EXPECT_DOUBLE_EQ(pastedJson["duty_cycle"].asDouble(), 0.65);
        EXPECT_EQ(pastedJson["unit"].asString(), "kHz");
    }

    // Binary project archive save & reload preserves both Clocks' parameters.
    ArchiveTestTempDir tmp;
    const auto filePath = tmp.path / "clock_compdef_roundtrip.bproj";
    ASSERT_TRUE(session->saveAs(filePath));
    ASSERT_TRUE(session->newProj("ResetBeforeClockLoad"));
    ASSERT_TRUE(session->load(filePath));

    auto loadedScene = session->scenes().getActiveScene();
    ASSERT_NE(loadedScene, nullptr);
    auto &loadedState = *loadedScene->getSceneState();
    auto &loadedReg = loadedState.getRegistry();

    for (const UUID &id : {clockId, pastedClockId}) {
        const entt::entity loadedEnt = loadedState.findEntity(id);
        ASSERT_TRUE(loadedEnt != entt::null);
        const UUID loadedSimId =
            loadedReg.get<ECS::Comps::SimEngineHandle>(loadedEnt).simId;
        const Json::Value loadedJson = liveClockJson(loadedSimId);
        EXPECT_DOUBLE_EQ(loadedJson["frequency"].asDouble(), 12.5);
        EXPECT_DOUBLE_EQ(loadedJson["duty_cycle"].asDouble(), 0.65);
        EXPECT_EQ(loadedJson["unit"].asString(), "kHz");
    }

    if (!alreadyLoaded) {
        ASSERT_TRUE(pm.unloadPlugin("BESS Plugin"));
    }
}

TEST_F(SceneSimSyncTest,
       MonitorNodeLifecycleSyncActionsSerializationClipboardAndUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace MonOps = Bess::Core::Canvas::MonitorOps;
    namespace Slots = Bess::Core::Canvas::Slots;

    Bess::Core::Canvas::SceneClipboard::instance().clear();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto scalarInpDef = catalog.getComponentDefinition("Scalar Input");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(scalarInpDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID digId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(-220.f, -40.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID scalarId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(-220.f, 80.f, 0.f),
                               .compDef = scalarInpDef,
                           })
            .valueOr(UUID::null);
    const UUID monId =
        actions
            .executeAction("scene.add_monitor",
                           execCtx,
                           Actions::AddMonitorPayload{
                               .pos = glm::vec3(180.f, 20.f, 0.f),
                               .scale = glm::vec2(400.f, 240.f),
                               .name = "Scope A",
                           })
            .valueOr(UUID::null);
    ASSERT_NE(digId, UUID::null);
    ASSERT_NE(scalarId, UUID::null);
    ASSERT_NE(monId, UUID::null);

    auto firstOutPort = [&](const UUID &nodeId) {
        const auto ports = Slots::collectOrderedPorts(
            state, reg, state.findEntity(nodeId), PortDirection::output);
        EXPECT_FALSE(ports.empty());
        return reg.get<ECS::Comps::Id>(ports.at(0)).id;
    };
    const UUID digPortId = firstOutPort(digId);
    const UUID scalarPortId = firstOutPort(scalarId);
    const entt::entity monEnt = state.findEntity(monId);
    ASSERT_TRUE(monEnt != entt::null);
    ASSERT_TRUE(reg.all_of<ECS::Comps::MonitorNode>(monEnt));
    ASSERT_TRUE(reg.all_of<ECS::Comps::MonitorTraceCache>(monEnt));

    // Attach digital and scalar ports via action.
    ASSERT_TRUE(actions
                    .executeAction("scene.monitor_add_port",
                                   execCtx,
                                   Actions::MonitorPortPayload{
                                       .monitorId = monId,
                                       .portId = digPortId,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("scene.monitor_add_port",
                                   execCtx,
                                   Actions::MonitorPortPayload{
                                       .monitorId = monId,
                                       .portId = scalarPortId,
                                   })
                    .ok);
    EXPECT_EQ(reg.get<ECS::Comps::MonitorNode>(monEnt).probedPortIds.size(),
              2u);

    // Drive inputs before starting the run so run-start stamping captures both
    // updated port states into driver stamp history.
    ASSERT_TRUE(actions
                    .executeAction("sim.toggle_input",
                                   execCtx,
                                   Actions::ToggleInputPayload{
                                       .entityId = digId,
                                       .portIdx = 0,
                                   })
                    .ok);
    ASSERT_TRUE(actions
                    .executeAction("sim.set_input_state",
                                   execCtx,
                                   Actions::SetInputStatePayload{
                                       .entityId = scalarId,
                                       .portIdx = 0,
                                       .state = PortState::scalar(3.75),
                                   })
                    .ok);
    session->sim().setSimulationState(SimulationState::running);

    ECS::Systems::SimSyncSystem syncSys;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < deadline) {
        syncSys.invalidate();
        syncSys.sync(reg, session->sim(), &state);
        MonOps::syncMonitors(state, session->sim());
        const auto &cache = reg.get<ECS::Comps::MonitorTraceCache>(monEnt);
        if (cache.traces.contains(digPortId) &&
            cache.traces.contains(scalarPortId) &&
            !cache.traces.at(digPortId).samples.empty() &&
            !cache.traces.at(scalarPortId).samples.empty() &&
            std::abs(cache.traces.at(digPortId).samples.back().second - 1.f) <
                1e-4f &&
            std::abs(cache.traces.at(scalarPortId).samples.back().second -
                     3.75f) < 1e-4f) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    session->sim().setSimulationState(SimulationState::stopped);

    {
        const auto &cache = reg.get<ECS::Comps::MonitorTraceCache>(monEnt);
        ASSERT_TRUE(cache.traces.contains(digPortId));
        ASSERT_TRUE(cache.traces.contains(scalarPortId));
        EXPECT_TRUE(cache.traces.at(digPortId).isDigital);
        EXPECT_FALSE(cache.traces.at(scalarPortId).isDigital);
        ASSERT_FALSE(cache.traces.at(digPortId).samples.empty());
        ASSERT_FALSE(cache.traces.at(scalarPortId).samples.empty());
        EXPECT_NEAR(
            cache.traces.at(digPortId).samples.back().second, 1.f, 1e-4f);
        EXPECT_NEAR(
            cache.traces.at(scalarPortId).samples.back().second, 3.75f, 1e-4f);

        // Single-timestamp layout must never produce a negative timeStartSec,
        // and zooming at kMaxTimeScale must not keep mutating viewTimeSpanSeconds.
        const auto &tf = reg.get<ECS::Comps::Transform>(monEnt);
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        const auto layout = MonOps::computePlotLayout(tf, mon, &cache);
        EXPECT_TRUE(layout.hasData);
        EXPECT_GE(layout.timeStartSec, 0.0);
        EXPECT_GT(layout.timeEndSec, layout.timeStartSec);

        ECS::Comps::MonitorNode clampedMon = mon;
        clampedMon.followLatest = false;
        clampedMon.timeScale = MonOps::kMaxTimeScale;
        clampedMon.viewTimeSpanSeconds = 0.25;
        EXPECT_FALSE(MonOps::zoomTimeAtPlot(clampedMon, tf, &cache, 3.f));
        EXPECT_DOUBLE_EQ(clampedMon.viewTimeSpanSeconds, 0.25);
    }

    // Switching LIVE->HOLD without explicit window bounds freezes the view.
    ASSERT_TRUE(actions
                    .executeAction("scene.monitor_update",
                                   execCtx,
                                   Actions::UpdateMonitorPayload{
                                       .monitorId = monId,
                                       .followLatest = false,
                                   })
                    .ok);
    EXPECT_FALSE(reg.get<ECS::Comps::MonitorNode>(monEnt).followLatest);
    EXPECT_GT(reg.get<ECS::Comps::MonitorNode>(monEnt).viewTimeSpanSeconds, 0.0);
    txn->undo();
    EXPECT_TRUE(reg.get<ECS::Comps::MonitorNode>(monEnt).followLatest);

    // Update settings + hidden toggle, then test Undo/Redo and resetView.
    ASSERT_TRUE(actions
                    .executeAction("scene.monitor_update",
                                   execCtx,
                                   Actions::UpdateMonitorPayload{
                                       .monitorId = monId,
                                       .timeScale = 2.5f,
                                       .voltageScale = 1.5f,
                                       .followLatest = false,
                                       .viewEndTimeSeconds = 1.0,
                                       .viewTimeSpanSeconds = 0.5,
                                       .showGrid = false,
                                       .showLegend = false,
                                       .showProbeLinks = false,
                                       .toggleHiddenPortId = digPortId,
                                   })
                    .ok);
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_FLOAT_EQ(mon.timeScale, 2.5f);
        EXPECT_FLOAT_EQ(mon.voltageScale, 1.5f);
        EXPECT_FALSE(mon.followLatest);
        EXPECT_DOUBLE_EQ(mon.viewEndTimeSeconds, 1.0);
        EXPECT_DOUBLE_EQ(mon.viewTimeSpanSeconds, 0.5);
        EXPECT_FALSE(mon.showGrid);
        EXPECT_FALSE(mon.showLegend);
        EXPECT_FALSE(mon.showProbeLinks);
        EXPECT_TRUE(mon.hiddenPortIds.contains(digPortId));
    }

    txn->undo();
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_FLOAT_EQ(mon.timeScale, 1.f);
        EXPECT_FLOAT_EQ(mon.voltageScale, 1.f);
        EXPECT_TRUE(mon.followLatest);
        EXPECT_TRUE(mon.showGrid);
        EXPECT_FALSE(mon.hiddenPortIds.contains(digPortId));
    }

    txn->redo();
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_FLOAT_EQ(mon.timeScale, 2.5f);
        EXPECT_FALSE(mon.followLatest);
        EXPECT_TRUE(mon.hiddenPortIds.contains(digPortId));
    }

    ASSERT_TRUE(actions
                    .executeAction("scene.monitor_update",
                                   execCtx,
                                   Actions::UpdateMonitorPayload{
                                       .monitorId = monId,
                                       .resetView = true,
                                   })
                    .ok);
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_FLOAT_EQ(mon.timeScale, 1.f);
        EXPECT_FLOAT_EQ(mon.voltageScale, 1.f);
        EXPECT_TRUE(mon.followLatest);
    }

    // Deleting a probed component prunes its port from MonitorNode; Undo restores it.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(digId));
    ASSERT_TRUE(actions.executeAction("scene.del_sel", execCtx).ok);
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_FALSE(mon.probedPortIds.contains(digPortId));
        EXPECT_FALSE(mon.hiddenPortIds.contains(digPortId));
        EXPECT_TRUE(mon.probedPortIds.contains(scalarPortId));
    }

    txn->undo();
    {
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(monEnt);
        EXPECT_TRUE(mon.probedPortIds.contains(digPortId));
        EXPECT_TRUE(mon.hiddenPortIds.contains(digPortId));
        EXPECT_TRUE(mon.probedPortIds.contains(scalarPortId));
    }

    // SceneBinarySerializer round-trip preserves MonitorNode and rehydrates cache.
    {
        Bess::Core::Utils::Buffer buf;
        Bess::Core::Canvas::SceneBinarySerializer::encodeScene(*scene, buf);
        buf.resetReadHead();

        Bess::Core::Canvas::ComponentsScene decodedScene;
        decodedScene.init();
        const auto st = Bess::Core::Canvas::SceneBinarySerializer::decodeScene(
            buf, decodedScene, &session->sim());
        ASSERT_TRUE(st.ok());

        auto &decState = *decodedScene.getSceneState();
        auto &decReg = decState.getRegistry();
        const entt::entity decMonEnt = decState.findEntity(monId);
        ASSERT_TRUE(decMonEnt != entt::null);
        ASSERT_TRUE(decReg.all_of<ECS::Comps::MonitorNode>(decMonEnt));
        ASSERT_TRUE(decReg.all_of<ECS::Comps::MonitorTraceCache>(decMonEnt));
        const auto &decMon = decReg.get<ECS::Comps::MonitorNode>(decMonEnt);
        EXPECT_EQ(decMon.probedPortIds.size(), 2u);
        EXPECT_TRUE(decMon.probedPortIds.contains(digPortId));
        EXPECT_TRUE(decMon.probedPortIds.contains(scalarPortId));
        EXPECT_TRUE(decMon.hiddenPortIds.contains(digPortId));
        EXPECT_FALSE(decMon.showGrid);
        EXPECT_FALSE(decMon.showLegend);
        EXPECT_FALSE(decMon.showProbeLinks);
    }

    // Clipboard standalone copy drops uncopied port references.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(monEnt);
    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    {
        const auto pasteRes = actions.executeAction("scene.paste", execCtx);
        ASSERT_TRUE(pasteRes.ok);
        const auto ids = pasteRes.valueOr(std::vector<UUID>{});
        ASSERT_EQ(ids.size(), 1u);
        const entt::entity pastedMonEnt = state.findEntity(ids[0]);
        ASSERT_TRUE(pastedMonEnt != entt::null);
        ASSERT_TRUE(reg.all_of<ECS::Comps::MonitorTraceCache>(pastedMonEnt));
        EXPECT_TRUE(
            reg.get<ECS::Comps::MonitorNode>(pastedMonEnt).probedPortIds.empty());
    }

    // Clipboard coupled copy (MonitorNode + Scalar Input) remaps probedPortIds.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(monEnt);
    reg.emplace<ECS::Comps::Selected>(state.findEntity(scalarId));
    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    {
        const auto pasteRes = actions.executeAction("scene.paste", execCtx);
        ASSERT_TRUE(pasteRes.ok);
        const auto ids = pasteRes.valueOr(std::vector<UUID>{});
        ASSERT_EQ(ids.size(), 2u);

        entt::entity pastedMonEnt = entt::null;
        UUID pastedScalarId = UUID::null;
        for (const UUID &id : ids) {
            const entt::entity ent = state.findEntity(id);
            ASSERT_TRUE(ent != entt::null);
            if (reg.all_of<ECS::Comps::MonitorNode>(ent)) {
                pastedMonEnt = ent;
            } else if (reg.all_of<ECS::Comps::SimEngineHandle>(ent)) {
                pastedScalarId = id;
            }
        }
        ASSERT_TRUE(pastedMonEnt != entt::null);
        ASSERT_NE(pastedScalarId, UUID::null);
        const UUID pastedScalarOutPort = firstOutPort(pastedScalarId);
        const auto &pastedMon = reg.get<ECS::Comps::MonitorNode>(pastedMonEnt);
        ASSERT_EQ(pastedMon.probedPortIds.size(), 1u);
        EXPECT_TRUE(pastedMon.probedPortIds.contains(pastedScalarOutPort));
        EXPECT_FALSE(pastedMon.probedPortIds.contains(scalarPortId));
    }
}

TEST_F(SceneSimSyncTest,
       NonOverlappingNodesShareZLayerAndWireRouteCacheMaintainsBounds) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Connections = Bess::Core::Canvas::Connections;
    namespace ECS = Bess::Core::Canvas::ECS;
    using Bess::Core::Canvas::ComponentsScene;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    // Three widely spaced gates must share base layer 0 for GPU batching.
    const UUID idA =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(0.f, 0.f, 0.f),
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    const UUID idB =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(400.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    const UUID idC =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = glm::vec3(800.f, 0.f, 0.f),
                               .compDef = digOutDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(idA, UUID::null);
    ASSERT_NE(idB, UUID::null);
    ASSERT_NE(idC, UUID::null);

    const entt::entity entA = state.findEntity(idA);
    const entt::entity entB = state.findEntity(idB);
    const entt::entity entC = state.findEntity(idC);
    reg.clear<ECS::Comps::Selected>();

    scene->updateDrawOrder(true);
    EXPECT_FLOAT_EQ(scene->getEntityDrawZ(entA), ComponentsScene::kNodeZBase);
    EXPECT_FLOAT_EQ(scene->getEntityDrawZ(entB), ComponentsScene::kNodeZBase);
    EXPECT_FLOAT_EQ(scene->getEntityDrawZ(entC), ComponentsScene::kNodeZBase);

    // Moving B onto A triggers automatic fingerprint invalidation and separates
    // only the overlapping pair while keeping C batched on layer 0.
    reg.get<ECS::Comps::Transform>(entB).position = {10.f, 5.f, 0.f};
    scene->updateDrawOrder(true);
    EXPECT_GE(
        std::abs(scene->getEntityDrawZ(entA) - scene->getEntityDrawZ(entB)),
        ComponentsScene::kEntityZStride - 1e-4f);
    EXPECT_FLOAT_EQ(scene->getEntityDrawZ(entC), ComponentsScene::kNodeZBase);

    // Selecting C elevates it above unselected entities even without overlap.
    reg.emplace<ECS::Comps::Selected>(entC);
    scene->updateDrawOrder(true);
    EXPECT_GT(scene->getEntityDrawZ(entC), scene->getEntityDrawZ(entA));
    EXPECT_GT(scene->getEntityDrawZ(entC), scene->getEntityDrawZ(entB));

    // Verify ConnectionRouteCache maintains valid world AABB and routeVersion.
    UUID outPortId = UUID::null;
    UUID inPortId = UUID::null;
    for (const UUID &cId : reg.get<ECS::Comps::Children>(entA).children) {
        const entt::entity pEnt = state.findEntity(cId);
        if (const auto *p = reg.try_get<ECS::Comps::Port>(pEnt);
            p && !p->isResizeTrigger &&
            p->dir == Bess::SimEngine::PortDirection::output) {
            outPortId = cId;
            break;
        }
    }
    for (const UUID &cId : reg.get<ECS::Comps::Children>(entC).children) {
        const entt::entity pEnt = state.findEntity(cId);
        if (const auto *p = reg.try_get<ECS::Comps::Port>(pEnt);
            p && !p->isResizeTrigger &&
            p->dir == Bess::SimEngine::PortDirection::input) {
            inPortId = cId;
            break;
        }
    }
    ASSERT_NE(outPortId, UUID::null);
    ASSERT_NE(inPortId, UUID::null);

    const UUID connId = Connections::connectPortEntities(
        *session, sceneId, outPortId, inPortId);
    ASSERT_NE(connId, UUID::null);
    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_TRUE(Connections::ensureConnectionRoute(state, reg, connEnt));

    const auto &cache = reg.get<ECS::Comps::ConnectionRouteCache>(connEnt);
    EXPECT_GE(cache.points.size(), 2u);
    EXPECT_LT(cache.boundsMin.x, cache.boundsMax.x);
    EXPECT_LT(cache.boundsMin.y, cache.boundsMax.y);
    const uint64_t initialVersion = cache.routeVersion;
    EXPECT_GT(initialVersion, 0u);

    // Unchanged endpoints keep routeVersion stable across repeated ensures.
    ASSERT_TRUE(Connections::ensureConnectionRoute(state, reg, connEnt));
    EXPECT_EQ(reg.get<ECS::Comps::ConnectionRouteCache>(connEnt).routeVersion,
              initialVersion);

    // Moving destination node bumps routeVersion and expands bounds.
    reg.get<ECS::Comps::Transform>(entC).position.x += 200.f;
    ASSERT_TRUE(Connections::ensureConnectionRoute(state, reg, connEnt));
    EXPECT_GT(reg.get<ECS::Comps::ConnectionRouteCache>(connEnt).routeVersion,
              initialVersion);
}

TEST_F(SceneSimSyncTest,
       GroupOnNetsCreatesDeterministicNetGroupsAndSupportsUndoRedo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Conn = Bess::Core::Canvas::Connections;
    namespace ECS = Bess::Core::Canvas::ECS;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto txn = session->getSubSystem<Bess::ProjectTx>();
    ASSERT_NE(txn, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    auto digOutDef = catalog.getComponentDefinition("Digital Output");
    auto andDef = makeDigitalDef("AND", 2, 1);
    ASSERT_NE(digInpDef, nullptr);
    ASSERT_NE(digOutDef, nullptr);
    ASSERT_NE(andDef, nullptr);

    auto spawn = [&](const auto &def, const glm::vec3 &pos) -> UUID {
        return actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = pos,
                               .compDef = def,
                           })
            .valueOr(UUID::null);
    };

    auto findPort = [&](UUID nodeId,
                        Bess::SimEngine::PortDirection dir,
                        int idx = 0) -> UUID {
        const entt::entity ent = state.findEntity(nodeId);
        if (ent == entt::null || !reg.all_of<ECS::Comps::Children>(ent)) {
            return UUID::null;
        }
        for (const UUID &cId : reg.get<ECS::Comps::Children>(ent).children) {
            const entt::entity pEnt = state.findEntity(cId);
            if (pEnt == entt::null || !reg.valid(pEnt)) {
                continue;
            }
            if (const auto *p = reg.try_get<ECS::Comps::Port>(pEnt);
                p && !p->isResizeTrigger && p->dir == dir && p->idx == idx) {
                return cId;
            }
        }
        return UUID::null;
    };

    // Net A: in1 -> out1 (2 nodes)
    const UUID in1 = spawn(digInpDef, {0.f, 0.f, 0.f});
    const UUID out1 = spawn(digOutDef, {220.f, 0.f, 0.f});
    // Net B: in2 -> gate -> out2 (3 nodes)
    const UUID in2 = spawn(digInpDef, {0.f, 260.f, 0.f});
    const UUID gate = spawn(andDef, {220.f, 260.f, 0.f});
    const UUID out2 = spawn(digOutDef, {460.f, 260.f, 0.f});
    // Unconnected singleton
    const UUID singleton = spawn(digInpDef, {700.f, 0.f, 0.f});

    ASSERT_NE(in1, UUID::null);
    ASSERT_NE(out1, UUID::null);
    ASSERT_NE(in2, UUID::null);
    ASSERT_NE(gate, UUID::null);
    ASSERT_NE(out2, UUID::null);
    ASSERT_NE(singleton, UUID::null);

    // No connections yet -> cannot group by nets.
    EXPECT_FALSE(actions.canExecute("scene.group_on_nets", execCtx));

    // Wire Net A and Net B.
    ASSERT_NE(
        actions
            .executeAction(
                "scene.connect_ports",
                execCtx,
                Conn::ConnectPortsUserData{
                    .portAId =
                        findPort(in1, Bess::SimEngine::PortDirection::output),
                    .portBId =
                        findPort(out1, Bess::SimEngine::PortDirection::input),
                })
            .valueOr(UUID::null),
        UUID::null);
    ASSERT_NE(
        actions
            .executeAction(
                "scene.connect_ports",
                execCtx,
                Conn::ConnectPortsUserData{
                    .portAId =
                        findPort(in2, Bess::SimEngine::PortDirection::output),
                    .portBId =
                        findPort(gate, Bess::SimEngine::PortDirection::input, 0),
                })
            .valueOr(UUID::null),
        UUID::null);
    ASSERT_NE(
        actions
            .executeAction(
                "scene.connect_ports",
                execCtx,
                Conn::ConnectPortsUserData{
                    .portAId =
                        findPort(gate, Bess::SimEngine::PortDirection::output),
                    .portBId =
                        findPort(out2, Bess::SimEngine::PortDirection::input),
                })
            .valueOr(UUID::null),
        UUID::null);

    // Pre-existing group holding {in1, singleton} plus an empty stale group.
    const UUID mixedGroupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .pos = {0.f, 0.f, 0.f},
                               .name = "Mixed",
                               .memberIds = {in1, singleton},
                               .wrapSelectionIfEmpty = false,
                           })
            .valueOr(UUID::null);
    const UUID emptyGroupId =
        actions
            .executeAction("scene.add_group",
                           execCtx,
                           Actions::AddGroupPayload{
                               .pos = {-200.f, -200.f, 0.f},
                               .name = "EmptyStale",
                               .memberIds = {},
                               .wrapSelectionIfEmpty = false,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(mixedGroupId, UUID::null);
    ASSERT_NE(emptyGroupId, UUID::null);

    EXPECT_TRUE(actions.canExecute("scene.group_on_nets", execCtx));

    const auto groupRes = actions.executeAction("scene.group_on_nets", execCtx);
    ASSERT_TRUE(groupRes.ok);

    auto collectGroups = [&]() {
        std::unordered_map<std::string, std::unordered_set<UUID>> byName;
        auto view = reg.view<ECS::Comps::GroupNode, ECS::Comps::Label>();
        for (const entt::entity gEnt : view) {
            const auto &grp = view.get<ECS::Comps::GroupNode>(gEnt);
            const auto &lbl = view.get<ECS::Comps::Label>(gEnt);
            byName[lbl.text] = {grp.memberIds.begin(), grp.memberIds.end()};
        }
        return byName;
    };

    const auto afterGroups = collectGroups();
    // Mixed (retains only singleton), Net 1 (reuses EmptyStale), Net 2 (new).
    EXPECT_EQ(afterGroups.size(), 3u);
    ASSERT_TRUE(afterGroups.contains("Mixed"));
    ASSERT_TRUE(afterGroups.contains("Net 1"));
    ASSERT_TRUE(afterGroups.contains("Net 2"));
    EXPECT_FALSE(afterGroups.contains("EmptyStale"));

    // Single-folder membership: in1 was stripped from Mixed; singleton stays.
    EXPECT_EQ(afterGroups.at("Mixed"), (std::unordered_set<UUID>{singleton}));

    const std::unordered_set<UUID> expectedNetA{in1, out1};
    const std::unordered_set<UUID> expectedNetB{in2, gate, out2};
    const bool matchesOrder1 = afterGroups.at("Net 1") == expectedNetA &&
                               afterGroups.at("Net 2") == expectedNetB;
    const bool matchesOrder2 = afterGroups.at("Net 1") == expectedNetB &&
                               afterGroups.at("Net 2") == expectedNetA;
    EXPECT_TRUE(matchesOrder1 || matchesOrder2);

    // Every net group must have non-trivial bounds enclosing its members.
    for (const entt::entity gEnt :
         reg.view<ECS::Comps::GroupNode, ECS::Comps::Transform>()) {
        const auto &tf = reg.get<ECS::Comps::Transform>(gEnt);
        EXPECT_GT(tf.scale.x, 100.f);
        EXPECT_GT(tf.scale.y, 40.f);
    }

    // Calling group_on_nets again immediately is idempotent and must not push
    // a duplicate undo snapshot.
    ASSERT_TRUE(actions.executeAction("scene.group_on_nets", execCtx).ok);

    // Single atomic undo restores Mixed({in1, singleton}) and EmptyStale({}).
    txn->undo();
    const auto undoneGroups = collectGroups();
    EXPECT_EQ(undoneGroups.size(), 2u);
    ASSERT_TRUE(undoneGroups.contains("Mixed"));
    ASSERT_TRUE(undoneGroups.contains("EmptyStale"));
    EXPECT_EQ(undoneGroups.at("Mixed"),
              (std::unordered_set<UUID>{in1, singleton}));
    EXPECT_TRUE(undoneGroups.at("EmptyStale").empty());

    // Single redo reapplies Net 1 and Net 2 cleanly.
    txn->redo();
    const auto redoneGroups = collectGroups();
    EXPECT_EQ(redoneGroups.size(), 3u);
    ASSERT_TRUE(redoneGroups.contains("Mixed"));
    ASSERT_TRUE(redoneGroups.contains("Net 1"));
    ASSERT_TRUE(redoneGroups.contains("Net 2"));
    EXPECT_EQ(redoneGroups.at("Mixed"), (std::unordered_set<UUID>{singleton}));

    // Merging Net A and Net B into one connected net and re-running
    // group_on_nets removes the surplus newly-emptied group instead of leaving
    // an orphan empty frame behind, and undo restores both prior net groups.
    ASSERT_NE(
        actions
            .executeAction(
                "scene.connect_ports",
                execCtx,
                Conn::ConnectPortsUserData{
                    .portAId =
                        findPort(in1, Bess::SimEngine::PortDirection::output),
                    .portBId =
                        findPort(gate, Bess::SimEngine::PortDirection::input, 1),
                })
            .valueOr(UUID::null),
        UUID::null);

    ASSERT_TRUE(actions.executeAction("scene.group_on_nets", execCtx).ok);
    const auto mergedGroups = collectGroups();
    EXPECT_EQ(mergedGroups.size(), 2u);
    ASSERT_TRUE(mergedGroups.contains("Mixed"));
    ASSERT_TRUE(mergedGroups.contains("Net 1"));
    EXPECT_FALSE(mergedGroups.contains("Net 2"));
    EXPECT_EQ(mergedGroups.at("Mixed"), (std::unordered_set<UUID>{singleton}));
    EXPECT_EQ(mergedGroups.at("Net 1"),
              (std::unordered_set<UUID>{in1, out1, in2, gate, out2}));

    txn->undo();
    const auto postMergeUndoGroups = collectGroups();
    EXPECT_EQ(postMergeUndoGroups.size(), 3u);
    ASSERT_TRUE(postMergeUndoGroups.contains("Mixed"));
    ASSERT_TRUE(postMergeUndoGroups.contains("Net 1"));
    ASSERT_TRUE(postMergeUndoGroups.contains("Net 2"));
}

TEST_F(SceneSimSyncTest,
       ViewportClientCursorRequestsResetOnUnhoverAndPersistOnStationaryUIHover) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace ECS = Bess::Core::Canvas::ECS;
    namespace UI = Bess::Canvas::UI;
    using Bess::Core::Viewport::SceneCursor;

    auto &app = Bess::GAppContext::getInstance();
    if (!app.hasSubSystem<Bess::InputSubSystem>()) {
        app.addSubSystem<Bess::InputSubSystem>()->onInit();
    }
    auto inpSub = app.getSubSystem<Bess::InputSubSystem>();
    ASSERT_NE(inpSub, nullptr);
    inpSub->onBeginFrame();

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto *uiSys = scene->getUISystem();
    ASSERT_NE(uiSys, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    const UUID sceneId = scene->getSceneId();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    ASSERT_NE(digInpDef, nullptr);

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {0.f, 0.f, 0.f},
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);

    const entt::entity inEnt = state.findEntity(inId);
    ASSERT_TRUE(inEnt != entt::null);

    entt::entity outPortEnt = entt::null;
    for (const UUID &cId : reg.get<ECS::Comps::Children>(inEnt).children) {
        const entt::entity pEnt = state.findEntity(cId);
        if (pEnt != entt::null && reg.all_of<ECS::Comps::Port>(pEnt)) {
            outPortEnt = pEnt;
            break;
        }
    }
    ASSERT_TRUE(outPortEnt != entt::null);

    uiSys->syncEntities(state, sceneId, 1);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityUI>(inEnt));
    const UUID rootWidgetId = reg.get<ECS::Comps::EntityUI>(inEnt).rootWidgetId;
    auto *rootComp = dynamic_cast<UI::UISceneComponent *>(
        uiSys->getUIHostState().getComponentByUuid(rootWidgetId));
    ASSERT_NE(rootComp, nullptr);
    ASSERT_FALSE(rootComp->getChildComponents().empty());
    auto *rowComp = uiSys->getUIHostState().getComponentByUuid(
        *rootComp->getChildComponents().begin());
    ASSERT_NE(rowComp, nullptr);
    ASSERT_FALSE(rowComp->getChildComponents().empty());
    auto *toggle = dynamic_cast<UI::ToggleBtnComp *>(
        uiSys->getUIHostState().getComponentByUuid(
            *rowComp->getChildComponents().begin()));
    ASSERT_NE(toggle, nullptr);
    ASSERT_GE(toggle->getRuntimeId(), Bess::Core::Canvas::SceneUISystem::kUIRuntimeIdBase);

    auto vpCtx = std::make_shared<Bess::Core::Viewport::ViewportContext>();
    vpCtx->transform.size = {800.f, 600.f};
    vpCtx->inputCtx.mousePos = {400.f, 300.f};
    auto camera = std::make_shared<Bess::Camera>(800.f, 600.f);

    Bess::Core::ViewportClient client;
    client.init();
    client.attachScene(scene);

    Bess::Canvas::ViewportUpdateContext updCtx{
        .isFocused = true,
        .camera = camera,
        .viewportCtx = vpCtx,
        .renderer = nullptr,
        .pickingTexture = 0,
    };

    // Frame 1: hovering a port requests pointer cursor.
    vpCtx->inputCtx.pickingId =
        Bess::PickingId{static_cast<uint32_t>(outPortEnt), 0u};
    client.update(Bess::TimeMs(16.0), updCtx);
    EXPECT_EQ(vpCtx->inputCtx.cursorRequest.cursor, SceneCursor::pointer);
    EXPECT_TRUE(reg.all_of<ECS::Comps::EntityHovered>(outPortEnt));

    // Frame 2: moving off the port onto empty canvas leaves cursorRequest at
    // inherit (which SceneViewportPanel::applySceneCursor resolves to normal).
    vpCtx->inputCtx.resetCursorRequest();
    vpCtx->inputCtx.pickingId = Bess::PickingId::invalid();
    client.update(Bess::TimeMs(16.0), updCtx);
    EXPECT_EQ(vpCtx->inputCtx.cursorRequest.cursor, SceneCursor::inherit);
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityHovered>(outPortEnt));

    // Frame 3: stationary hover (hasMouseMoved == false) over a mounted UI
    // widget still requests the widget's pointer cursor.
    vpCtx->inputCtx.resetCursorRequest();
    vpCtx->inputCtx.pickingId = Bess::PickingId{toggle->getRuntimeId(), 0u};
    client.update(Bess::TimeMs(16.0), updCtx);
    EXPECT_EQ(vpCtx->inputCtx.cursorRequest.cursor, SceneCursor::pointer);

    // Frame 4: unfocusing clears hovered entities cleanly.
    vpCtx->inputCtx.resetCursorRequest();
    vpCtx->inputCtx.pickingId =
        Bess::PickingId{static_cast<uint32_t>(outPortEnt), 0u};
    client.update(Bess::TimeMs(16.0), updCtx);
    ASSERT_TRUE(reg.all_of<ECS::Comps::EntityHovered>(outPortEnt));

    updCtx.isFocused = false;
    client.update(Bess::TimeMs(16.0), updCtx);
    EXPECT_FALSE(reg.all_of<ECS::Comps::EntityHovered>(outPortEnt));
}

TEST_F(SceneSimSyncTest, ModulePortLabelSyncBidirectionalAndAtomicUndo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Canvas = Bess::Core::Canvas;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto outerCtx =
        ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    const UUID modId = Canvas::Modules::createEmptyModule(
        *session, sceneId, {0.f, 0.f, 0.f}, "ALU");
    ASSERT_NE(modId, UUID::null);
    const entt::entity modEnt = state.findEntity(modId);
    ASSERT_TRUE(modEnt != entt::null);
    const auto &modComp = reg.get<ECS::Comps::Module>(modEnt);
    ASSERT_NE(modComp.innerSceneId, UUID::null);

    auto innerScene = session->scenes().getSceneWithId(modComp.innerSceneId);
    ASSERT_NE(innerScene, nullptr);
    auto &innerState = *innerScene->getSceneState();
    auto &innerReg = innerState.getRegistry();
    auto innerCtx = ActionSys::ActionExecCtx::forScene(
        session, &innerState, modComp.innerSceneId);

    const entt::entity modInBndEnt =
        innerState.findEntity(modComp.inputEntityId);
    const entt::entity modOutBndEnt =
        innerState.findEntity(modComp.outputEntityId);
    ASSERT_TRUE(modInBndEnt != entt::null);
    ASSERT_TRUE(modOutBndEnt != entt::null);

    const auto outerInPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, modEnt, PortDirection::input);
    const auto outerOutPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, modEnt, PortDirection::output);
    const auto innerInPorts = Canvas::Slots::collectOrderedPorts(
        innerState, innerReg, modInBndEnt, PortDirection::output);
    const auto innerOutPorts = Canvas::Slots::collectOrderedPorts(
        innerState, innerReg, modOutBndEnt, PortDirection::input);
    ASSERT_FALSE(outerInPorts.empty());
    ASSERT_FALSE(outerOutPorts.empty());
    ASSERT_EQ(outerInPorts.size(), innerInPorts.size());
    ASSERT_EQ(outerOutPorts.size(), innerOutPorts.size());

    const UUID outerInPortId = reg.get<ECS::Comps::Id>(outerInPorts[0]).id;
    const UUID outerOutPortId = reg.get<ECS::Comps::Id>(outerOutPorts[0]).id;
    const UUID innerInPortId =
        innerReg.get<ECS::Comps::Id>(innerInPorts[0]).id;
    const UUID innerOutPortId =
        innerReg.get<ECS::Comps::Id>(innerOutPorts[0]).id;

    const std::string origInName =
        reg.get<ECS::Comps::Label>(outerInPorts[0]).text;
    const std::string origOutName =
        reg.get<ECS::Comps::Label>(outerOutPorts[0]).text;

    // 1. Rename outer Module input port -> inner ModuleInput output port syncs.
    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   outerCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = outerInPortId,
                                       .name = "CLK",
                                   })
                    .ok);
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerInPorts[0]).text, "CLK");
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerInPorts[0]).text, "CLK");

    // A single undo reverts BOTH scenes atomically.
    txn->undo();
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerInPorts[0]).text, origInName);
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerInPorts[0]).text,
              origInName);

    txn->redo();
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerInPorts[0]).text, "CLK");
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerInPorts[0]).text, "CLK");

    // 2. Rename outer Module output port -> inner ModuleOutput input port syncs.
    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   outerCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = outerOutPortId,
                                       .name = "SUM",
                                   })
                    .ok);
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerOutPorts[0]).text, "SUM");
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerOutPorts[0]).text, "SUM");

    // 3. Rename inner ModuleInput & ModuleOutput ports -> outer Module syncs.
    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   innerCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = innerInPortId,
                                       .name = "DATA_IN",
                                   })
                    .ok);
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerInPorts[0]).text, "DATA_IN");
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerInPorts[0]).text, "DATA_IN");

    ASSERT_TRUE(actions
                    .executeAction("scene.rename_entity",
                                   innerCtx,
                                   Actions::RenameEntityPayload{
                                       .entityId = innerOutPortId,
                                       .name = "CARRY",
                                   })
                    .ok);
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerOutPorts[0]).text, "CARRY");
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerOutPorts[0]).text, "CARRY");

    // Undo inner rename reverts both sides back to "SUM".
    txn->undo();
    EXPECT_EQ(innerReg.get<ECS::Comps::Label>(innerOutPorts[0]).text, "SUM");
    EXPECT_EQ(reg.get<ECS::Comps::Label>(outerOutPorts[0]).text, "SUM");
    EXPECT_NE(origOutName, "SUM");
}

TEST_F(SceneSimSyncTest,
       GroupCopyPasteAndDuplicateIncludesMembersAndInternalWires) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Canvas = Bess::Core::Canvas;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {0.f, 0.f, 0.f},
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {200.f, 0.f, 0.f},
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    const auto inOutPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(inId), PortDirection::output);
    const auto outInPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(outId), PortDirection::input);
    ASSERT_FALSE(inOutPorts.empty());
    ASSERT_FALSE(outInPorts.empty());

    const UUID srcPortId = reg.get<ECS::Comps::Id>(inOutPorts[0]).id;
    const UUID dstPortId = reg.get<ECS::Comps::Id>(outInPorts[0]).id;
    ASSERT_TRUE(actions
                    .executeAction("scene.connect_ports",
                                   execCtx,
                                   Canvas::Connections::ConnectPortsUserData{
                                       .portAId = srcPortId,
                                       .portBId = dstPortId,
                                   })
                    .ok);

    // Group the two connected nodes.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(inId));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(outId));
    const UUID innerGroupId =
        actions.executeAction("scene.add_group", execCtx).valueOr(UUID::null);
    ASSERT_NE(innerGroupId, UUID::null);

    // Also add a third node and wrap innerGroup + third node in an outer group
    // to exercise nested group copying.
    const UUID extraId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {100.f, 160.f, 0.f},
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(extraId, UUID::null);

    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(extraId));
    const UUID outerGroupId =
        actions.executeAction("scene.add_group", execCtx).valueOr(UUID::null);
    ASSERT_NE(outerGroupId, UUID::null);
    reg.get<ECS::Comps::GroupNode>(state.findEntity(outerGroupId))
        .memberIds.insert(innerGroupId);

    ASSERT_EQ(reg.view<ECS::Comps::GroupNode>().size(), 2u);
    ASSERT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 3u);
    ASSERT_EQ(reg.view<ECS::Comps::Connection>().size(), 1u);

    // Select ONLY the outer group and copy + paste.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(outerGroupId));

    ASSERT_TRUE(actions.executeAction("scene.copy", execCtx).ok);
    ASSERT_TRUE(actions
                    .executeAction("scene.paste",
                                   execCtx,
                                   Actions::PasteEntitiesPayload{
                                       .targetPos = glm::vec2{500.f, 500.f},
                                   })
                    .ok);

    // Both groups, all 3 sim nodes, and the internal wire must be cloned.
    EXPECT_EQ(reg.view<ECS::Comps::GroupNode>().size(), 4u);
    EXPECT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 6u);
    EXPECT_EQ(reg.view<ECS::Comps::Connection>().size(), 2u);

    // Original groups must remain untouched and cloned groups must reference
    // only cloned members.
    const auto &origOuterMembers =
        reg.get<ECS::Comps::GroupNode>(state.findEntity(outerGroupId))
            .memberIds;
    EXPECT_TRUE(origOuterMembers.contains(innerGroupId));
    EXPECT_TRUE(origOuterMembers.contains(extraId));

    size_t clonedGroupsChecked = 0;
    reg.view<ECS::Comps::Id, ECS::Comps::GroupNode>().each(
        [&](entt::entity,
            const ECS::Comps::Id &id,
            const ECS::Comps::GroupNode &grp) {
            if (id.id == innerGroupId || id.id == outerGroupId) {
                return;
            }
            ++clonedGroupsChecked;
            EXPECT_EQ(grp.memberIds.size(), 2u);
            for (const UUID &mId : grp.memberIds) {
                EXPECT_NE(mId, inId);
                EXPECT_NE(mId, outId);
                EXPECT_NE(mId, extraId);
                EXPECT_NE(mId, innerGroupId);
                EXPECT_NE(mId, outerGroupId);
                EXPECT_TRUE(state.findEntity(mId) != entt::null);
            }
        });
    EXPECT_EQ(clonedGroupsChecked, 2u);

    // Verify cloned wire also created a valid simulation connection.
    size_t connectedSimOutputs = 0;
    reg.view<ECS::Comps::SimEngineHandle>().each(
        [&](const ECS::Comps::SimEngineHandle &h) {
            if (h.simId == UUID::null) {
                return;
            }
            const auto bundle = session->sim().getConnections(h.simId);
            for (const auto &edges : bundle.outputs) {
                connectedSimOutputs += edges.size();
            }
        });
    EXPECT_EQ(connectedSimOutputs, 2u);

    // Undo cleanly removes the entire pasted nested group and its members.
    txn->undo();
    EXPECT_EQ(reg.view<ECS::Comps::GroupNode>().size(), 2u);
    EXPECT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 3u);
    EXPECT_EQ(reg.view<ECS::Comps::Connection>().size(), 1u);

    // Duplicate (Ctrl+D) with only innerGroup selected clones inner group +
    // its 2 members + internal wire cleanly.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(innerGroupId));
    ASSERT_TRUE(actions
                    .executeAction("scene.duplicate",
                                   execCtx,
                                   Actions::PasteEntitiesPayload{
                                       .targetPos = glm::vec2{-300.f, 0.f},
                                   })
                    .ok);
    EXPECT_EQ(reg.view<ECS::Comps::GroupNode>().size(), 3u);
    EXPECT_EQ(reg.view<ECS::Comps::SimEngineHandle>().size(), 5u);
    EXPECT_EQ(reg.view<ECS::Comps::Connection>().size(), 2u);
}

TEST_F(SceneSimSyncTest, SchematicWireSegmentDragAndHoverUseSchematicRoute) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Canvas = Bess::Core::Canvas;
    using Bess::Core::Viewport::SceneCursor;
    using Bess::Core::Viewport::ViewportMode;

    auto &app = Bess::GAppContext::getInstance();
    if (!app.hasSubSystem<Bess::InputSubSystem>()) {
        app.addSubSystem<Bess::InputSubSystem>()->onInit();
    }
    auto inpSub = app.getSubSystem<Bess::InputSubSystem>();
    ASSERT_NE(inpSub, nullptr);
    inpSub->onBeginFrame();

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    auto outDef = catalog.getComponentDefinition("Digital Output");
    ASSERT_NE(inpDef, nullptr);
    ASSERT_NE(outDef, nullptr);

    const UUID inId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {0.f, 0.f, 0.f},
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    const UUID outId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {300.f, 120.f, 0.f},
                               .compDef = outDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inId, UUID::null);
    ASSERT_NE(outId, UUID::null);

    const auto inOutPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(inId), PortDirection::output);
    const auto outInPorts = Canvas::Slots::collectOrderedPorts(
        state, reg, state.findEntity(outId), PortDirection::input);
    ASSERT_FALSE(inOutPorts.empty());
    ASSERT_FALSE(outInPorts.empty());

    const UUID connId =
        actions
            .executeAction("scene.connect_ports",
                           execCtx,
                           Canvas::Connections::ConnectPortsUserData{
                               .portAId =
                                   reg.get<ECS::Comps::Id>(inOutPorts[0]).id,
                               .portBId =
                                   reg.get<ECS::Comps::Id>(outInPorts[0]).id,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(connId, UUID::null);
    const entt::entity connEnt = state.findEntity(connId);
    ASSERT_TRUE(connEnt != entt::null);

    // Clear any normal-view ConnectionRouteCache so schematic hover/drag must
    // rely solely on SchematicScene's route.
    if (reg.all_of<ECS::Comps::ConnectionRouteCache>(connEnt)) {
        reg.remove<ECS::Comps::ConnectionRouteCache>(connEnt);
    }

    std::vector<glm::vec2> schemPts;
    ASSERT_TRUE(Canvas::SchematicScene::computeConnectionRoute(
        state, reg, connEnt, schemPts));
    ASSERT_GE(schemPts.size(), 4u);

    auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
    bool midIsVert = false;
    ASSERT_TRUE(Canvas::Connections::getWireSegmentOrientation(
        schemPts, conn.routeMode, 1u, midIsVert));
    EXPECT_TRUE(midIsVert);

    // Hovering segment 1 (vertical) in schematic mode requests resizeHorizontal
    // cursor even without a normal-view ConnectionRouteCache.
    auto vpCtx = std::make_shared<Bess::Core::Viewport::ViewportContext>();
    vpCtx->mode = ViewportMode::schematic;
    vpCtx->transform.size = {800.f, 600.f};
    vpCtx->inputCtx.mousePos = {400.f, 300.f};
    vpCtx->inputCtx.pickingId =
        Bess::PickingId{static_cast<uint32_t>(connEnt), 1u};
    auto camera = std::make_shared<Bess::Camera>(800.f, 600.f);

    Bess::Core::ViewportClient client;
    client.init();
    client.attachScene(scene);

    Bess::Canvas::ViewportUpdateContext updCtx{
        .isFocused = true,
        .camera = camera,
        .viewportCtx = vpCtx,
        .renderer = nullptr,
        .pickingTexture = 0,
    };
    client.update(Bess::TimeMs(16.0), updCtx);
    EXPECT_EQ(vpCtx->inputCtx.cursorRequest.cursor,
              SceneCursor::resizeHorizontal);

    // Drag the middle vertical segment by +35px in X and verify schematic route
    // reflects the shift.
    const float origMidX = schemPts[1].x;
    const auto prepMid = Canvas::Connections::prepareWireSegmentDrag(
        conn, schemPts, 1u, false);
    ASSERT_TRUE(prepMid.valid);
    EXPECT_TRUE(prepMid.isVerticalSeg);
    const float initPrev = conn.segments[prepMid.activeSegIdx - 1].delta;
    const bool hasNext =
        static_cast<size_t>(prepMid.activeSegIdx + 1) + 1 < conn.segments.size();
    const float initNext =
        hasNext ? conn.segments[prepMid.activeSegIdx + 1].delta : 0.f;
    Canvas::Connections::applyWireSegmentDragDelta(
        conn, prepMid.activeSegIdx, 35.f, initPrev, initNext, hasNext);

    std::vector<glm::vec2> draggedPts;
    ASSERT_TRUE(Canvas::SchematicScene::computeConnectionRoute(
        state, reg, connEnt, draggedPts));
    ASSERT_GE(draggedPts.size(), 4u);
    EXPECT_NEAR(draggedPts[1].x, origMidX + 35.f, 0.5f);
    EXPECT_NEAR(draggedPts[2].x, origMidX + 35.f, 0.5f);

    // Also test dragging the head segment (segIdx = 0 -> splits head and shifts Y).
    const auto prepHead = Canvas::Connections::prepareWireSegmentDrag(
        conn, draggedPts, 0u, false);
    ASSERT_TRUE(prepHead.valid);
    EXPECT_FALSE(prepHead.isVerticalSeg);
    const float initHeadPrev = conn.segments[prepHead.activeSegIdx - 1].delta;
    const bool hasHeadNext =
        static_cast<size_t>(prepHead.activeSegIdx + 1) + 1 <
        conn.segments.size();
    const float initHeadNext =
        hasHeadNext ? conn.segments[prepHead.activeSegIdx + 1].delta : 0.f;
    Canvas::Connections::applyWireSegmentDragDelta(conn,
                                                   prepHead.activeSegIdx,
                                                   -25.f,
                                                   initHeadPrev,
                                                   initHeadNext,
                                                   hasHeadNext);

    std::vector<glm::vec2> splitPts;
    ASSERT_TRUE(Canvas::SchematicScene::computeConnectionRoute(
        state, reg, connEnt, splitPts));
    EXPECT_GT(splitPts.size(), draggedPts.size());
    EXPECT_NEAR(splitPts[prepHead.activeSegIdx].y,
                draggedPts[0].y - 25.f,
                0.5f);
}

TEST_F(SceneSimSyncTest,
       NestedGroupsCreateDragBoundsZOrderUngroupAndCycleGuard) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    namespace Canvas = Bess::Core::Canvas;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    const UUID sceneId = scene->getSceneId();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(session, &state, sceneId);

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto inpDef = catalog.getComponentDefinition("Digital Input");
    ASSERT_NE(inpDef, nullptr);

    auto addNode = [&](glm::vec3 pos) -> UUID {
        return actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = pos,
                               .compDef = inpDef,
                           })
            .valueOr(UUID::null);
    };

    const UUID idA = addNode({0.f, 0.f, 0.f});
    const UUID idB = addNode({160.f, 0.f, 0.f});
    const UUID idC = addNode({360.f, 0.f, 0.f});
    ASSERT_NE(idA, UUID::null);
    ASSERT_NE(idB, UUID::null);
    ASSERT_NE(idC, UUID::null);

    // 1. Group A and B into G1.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idB));
    ASSERT_TRUE(actions.canExecute("scene.add_group", execCtx));
    const UUID g1Id =
        actions.executeAction("scene.add_group", execCtx).valueOr(UUID::null);
    ASSERT_NE(g1Id, UUID::null);

    // 2. Select G1, A, B, and C (simulating box selection) -> scene.add_group
    // creates outer group G2 containing {G1, C} while keeping G1 = {A, B}.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(g1Id));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idB));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idC));
    ASSERT_TRUE(actions.canExecute("scene.add_group", execCtx));
    const UUID g2Id =
        actions.executeAction("scene.add_group", execCtx).valueOr(UUID::null);
    ASSERT_NE(g2Id, UUID::null);

    const entt::entity g1Ent = state.findEntity(g1Id);
    const entt::entity g2Ent = state.findEntity(g2Id);
    const auto &g1 = reg.get<ECS::Comps::GroupNode>(g1Ent);
    const auto &g2 = reg.get<ECS::Comps::GroupNode>(g2Ent);
    EXPECT_EQ(g1.memberIds.size(), 2u);
    EXPECT_TRUE(g1.memberIds.contains(idA));
    EXPECT_TRUE(g1.memberIds.contains(idB));
    EXPECT_EQ(g2.memberIds.size(), 2u);
    EXPECT_TRUE(g2.memberIds.contains(g1Id));
    EXPECT_TRUE(g2.memberIds.contains(idC));

    EXPECT_EQ(Canvas::Groups::computeGroupDepth(state, reg, g2Id), 0);
    EXPECT_EQ(Canvas::Groups::computeGroupDepth(state, reg, g1Id), 1);

    // 3. Cycle guard: trying to nest G2 inside G1 (or G1 inside G1) must be
    // rejected without mutating G1 or G2.
    ASSERT_TRUE(actions
                    .executeAction("scene.set_group_style",
                                   execCtx,
                                   Actions::SetGroupStylePayload{
                                       .entityId = g1Id,
                                       .addMembers = std::vector<UUID>{g2Id,
                                                                       g1Id},
                                   })
                    .ok);
    EXPECT_FALSE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(g2Id));
    EXPECT_FALSE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(g1Id));
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.contains(g1Id));

    // 4. Bottom-up bounds update: move A far left and run updateAllGroupBounds
    // once -> G2 strictly encloses G1's updated bounds in the same pass.
    reg.get<ECS::Comps::Transform>(state.findEntity(idA)).position.x = -200.f;
    Canvas::Groups::updateAllGroupBounds(state, reg);
    const auto &g1Tf = reg.get<ECS::Comps::Transform>(g1Ent);
    const auto &g2Tf = reg.get<ECS::Comps::Transform>(g2Ent);
    EXPECT_LT(g2Tf.position.x - (g2Tf.scale.x * 0.5f),
              g1Tf.position.x - (g1Tf.scale.x * 0.5f));
    EXPECT_GT(g2Tf.position.x + (g2Tf.scale.x * 0.5f),
              g1Tf.position.x + (g1Tf.scale.x * 0.5f));
    EXPECT_LT(g2Tf.position.y - (g2Tf.scale.y * 0.5f),
              g1Tf.position.y - (g1Tf.scale.y * 0.5f));
    EXPECT_GT(g2Tf.position.y + (g2Tf.scale.y * 0.5f),
              g1Tf.position.y + (g1Tf.scale.y * 0.5f));

    // 5. Z-order: outer group G2 stays strictly behind inner group G1 EVEN when
    // G2 is selected and G1 is not.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(g2Ent);
    scene->updateDrawOrder(true);
    EXPECT_LT(scene->getEntityDrawZ(g2Ent), scene->getEntityDrawZ(g1Ent));

    // 6. Transitive members of G2 includes G1, A, B, and C (for nested drag).
    Bess::OrderedSet<UUID> transitive;
    Canvas::Groups::collectTransitiveMembers(state, reg, g2Id, transitive);
    EXPECT_EQ(transitive.size(), 4u);
    EXPECT_TRUE(transitive.contains(g1Id));
    EXPECT_TRUE(transitive.contains(idA));
    EXPECT_TRUE(transitive.contains(idB));
    EXPECT_TRUE(transitive.contains(idC));

    // 7. Sub-grouping inside an existing group: select {A, B} inside G1 without
    // selecting G1 -> creates G0 nested inside G1 (depth 2).
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idA));
    reg.emplace<ECS::Comps::Selected>(state.findEntity(idB));
    const UUID g0Id =
        actions.executeAction("scene.add_group", execCtx).valueOr(UUID::null);
    ASSERT_NE(g0Id, UUID::null);
    EXPECT_EQ(Canvas::Groups::computeGroupDepth(state, reg, g0Id), 2);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(g0Id));
    EXPECT_FALSE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(idA));
    EXPECT_FALSE(reg.get<ECS::Comps::GroupNode>(g1Ent).memberIds.contains(idB));

    // 8. Ungrouping middle group G1 promotes G0 up into G2 and removes G1 from
    // G2 cleanly, and Undo restores the exact 3-level hierarchy.
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(g1Ent);
    ASSERT_TRUE(actions.executeAction("scene.ungroup", execCtx).ok);
    EXPECT_TRUE(state.findEntity(g1Id) == entt::null);
    const auto &g2AfterUngroup = reg.get<ECS::Comps::GroupNode>(g2Ent);
    EXPECT_FALSE(g2AfterUngroup.memberIds.contains(g1Id));
    EXPECT_TRUE(g2AfterUngroup.memberIds.contains(g0Id));
    EXPECT_TRUE(g2AfterUngroup.memberIds.contains(idC));
    EXPECT_EQ(Canvas::Groups::computeGroupDepth(state, reg, g0Id), 1);

    txn->undo();
    const entt::entity g1Restored = state.findEntity(g1Id);
    ASSERT_TRUE(g1Restored != entt::null);
    EXPECT_TRUE(reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.contains(g1Id));
    EXPECT_FALSE(
        reg.get<ECS::Comps::GroupNode>(g2Ent).memberIds.contains(g0Id));
    EXPECT_EQ(Canvas::Groups::computeGroupDepth(state, reg, g0Id), 2);
}

TEST_F(SceneSimSyncTest, ConnectionPreviewDoesNotAutoAlignOrLoopOnStartSlot) {
    namespace Connections = Bess::Core::Canvas::Connections;

    Connections::WireRouteInput routeIn;
    routeIn.mode = ECS::Comps::WireRouteMode::orthogonal;
    routeIn.startPos = {100.f, 50.f};
    routeIn.startParentPos = {60.f, 50.f};
    routeIn.startParentSize = {80.f, 50.f};
    routeIn.hasStartBounds = true;

    std::vector<glm::vec2> pts;

    // 1. Cursor sitting on the start slot (< 2px) draws no preview wire.
    routeIn.endPos = {100.8f, 50.4f};
    EXPECT_FALSE(Connections::computeConnectionPreviewRoute(
        routeIn, false, routeIn.startPos, routeIn.endPos, pts));
    EXPECT_TRUE(pts.empty());

    // 2. Free cursor near or behind the start slot (no hovered target) draws a
    // direct 2-point line straight to the cursor without looping around the
    // start gate or auto-aligning a horizontal stub.
    for (const glm::vec2 cursor : {glm::vec2{112.f, 58.f},
                                   glm::vec2{85.f, 65.f},
                                   glm::vec2{100.f, 90.f}}) {
        routeIn.endPos = cursor;
        ASSERT_TRUE(Connections::computeConnectionPreviewRoute(
            routeIn, false, routeIn.startPos, cursor, pts));
        ASSERT_EQ(pts.size(), 2u);
        EXPECT_FLOAT_EQ(pts[0].x, routeIn.startPos.x);
        EXPECT_FLOAT_EQ(pts[0].y, routeIn.startPos.y);
        EXPECT_FLOAT_EQ(pts[1].x, cursor.x);
        EXPECT_FLOAT_EQ(pts[1].y, cursor.y);
    }

    // 3. Once snapped to a real target endpoint, preview shows the full routed
    // orthogonal wire path.
    routeIn.endPos = {260.f, 130.f};
    routeIn.endParentPos = {300.f, 130.f};
    routeIn.endParentSize = {80.f, 50.f};
    routeIn.hasEndBounds = true;
    ASSERT_TRUE(Connections::computeConnectionPreviewRoute(
        routeIn, true, routeIn.startPos, routeIn.endPos, pts));
    EXPECT_GE(pts.size(), 4u);
    EXPECT_FLOAT_EQ(pts.front().x, routeIn.startPos.x);
    EXPECT_FLOAT_EQ(pts.front().y, routeIn.startPos.y);
    EXPECT_FLOAT_EQ(pts.back().x, routeIn.endPos.x);
    EXPECT_FLOAT_EQ(pts.back().y, routeIn.endPos.y);
}

TEST_F(SceneSimSyncTest, SceneClipboardClearedOnSessionDestroyAndPluginUnload) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using Bess::Core::Canvas::SceneClipboard;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto sentinel = std::make_shared<int>(42);
    std::weak_ptr<int> weakSentinel = sentinel;

    auto def = std::make_shared<DigCompDef>();
    def->setName("ShutdownSentinelGate");
    def->setInputSlotsInfo({SlotsGroupType::input, false, 1, {}, {}});
    def->setOutputSlotsInfo({SlotsGroupType::output, false, 1, {}, {}});
    def->setSimFn([sentinel](const std::shared_ptr<DigCompSimData> &data) {
        (void)sentinel;
        return data;
    });
    sentinel.reset();

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID entId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {10.f, 20.f, 0.f},
                               .compDef = def,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(entId, UUID::null);
    def.reset();

    const entt::entity ent = state.findEntity(entId);
    ASSERT_TRUE(ent != entt::null);
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(ent);

    ASSERT_GT(SceneClipboard::instance().copySelection(*session, state), 0u);
    EXPECT_TRUE(SceneClipboard::isAlive());
    EXPECT_FALSE(SceneClipboard::instance().empty());

    // Plugin unload clears SceneClipboard immediately.
    Bess::Core::Canvas::clearPluginSceneRegistries("test_plugin");
    EXPECT_TRUE(SceneClipboard::instance().empty());

    // Re-copy, then destroy the session and confirm clipboard + all CompDef
    // simFn captures are released.
    ASSERT_GT(SceneClipboard::instance().copySelection(*session, state), 0u);
    EXPECT_FALSE(SceneClipboard::instance().empty());

    execCtx = {};
    txn.reset();
    scene.reset();
    session->onDestroy();
    session.reset();

    EXPECT_TRUE(SceneClipboard::instance().empty());
    EXPECT_TRUE(weakSentinel.expired());
}

TEST_F(SceneSimSyncTest,
       ComponentsSceneDestroyAndCacheInvalidationReleaseExtensionsAndDefs) {
    using Bess::Core::Canvas::ComponentExtension;
    using Bess::Core::Canvas::ComponentExtensionRegistry;
    using Bess::Core::Canvas::ComponentsScene;
    using Bess::Core::Canvas::SchematicScene;

    auto &extReg = ComponentExtensionRegistry::instance();
    auto extSentinel = std::make_shared<int>(7);
    std::weak_ptr<int> weakExtSentinel = extSentinel;

    ComponentExtension ext;
    ext.id = "test.shutdown_gate";
    ext.compDefName = "ShutdownTestGate";
    ext.ownerPlugin = "test_plugin";
    ext.onCleanup = [extSentinel]() { (void)extSentinel; };
    extSentinel.reset();
    ASSERT_TRUE(extReg.registerExtension(std::move(ext)));

    auto testScene = std::make_shared<ComponentsScene>();
    testScene->init();

    auto testSchem = std::make_shared<SchematicScene>();
    testSchem->setSceneState(testScene->getSceneState());
    testSchem->setSceneId(testScene->getSceneId());
    testSchem->init();

    auto simSentinel = std::make_shared<int>(99);
    std::weak_ptr<int> weakSimSentinel = simSentinel;

    auto def = std::make_shared<DigCompDef>();
    def->setName("ShutdownTestGate");
    def->setInputSlotsInfo({SlotsGroupType::input, false, 1, {}, {}});
    def->setOutputSlotsInfo({SlotsGroupType::output, false, 1, {}, {}});
    def->setSimFn([simSentinel](const std::shared_ptr<DigCompSimData> &data) {
        (void)simSentinel;
        return data;
    });
    simSentinel.reset();

    {
        auto &reg = testScene->getSceneState()->getRegistry();
        const entt::entity e = reg.create();
        reg.emplace<ECS::Comps::Id>(e, UUID{});
        reg.emplace<ECS::Comps::Label>(e, "ShutdownTestGate");
        reg.emplace<ECS::Comps::Transform>(e);
        reg.emplace<ECS::Comps::SimEngineHandle>(
            e, ECS::Comps::SimEngineHandle{.simId = UUID{}, .def = def});
    }
    def.reset();
    EXPECT_FALSE(weakSimSentinel.expired());

    // SchematicScene::destroy drops its shared_ptr without destroying the
    // backing ComponentsScene's state.
    testSchem->destroy();
    EXPECT_EQ(testSchem->getSceneState(), nullptr);
    ASSERT_NE(testScene->getSceneState(), nullptr);
    EXPECT_EQ(testScene->getSceneState()
                  ->getRegistry()
                  .view<ECS::Comps::SimEngineHandle>()
                  .size(),
              1u);

    // invalidateExtensionCaches preserves scene entities while clearing caches.
    testScene->invalidateExtensionCaches();
    ASSERT_NE(testScene->getSceneState(), nullptr);
    EXPECT_EQ(testScene->getSceneState()
                  ->getRegistry()
                  .view<ECS::Comps::SimEngineHandle>()
                  .size(),
              1u);

    // ComponentsScene::destroy releases its state and all CompDef refs even
    // while testScene itself is still held alive by a shared_ptr.
    testScene->destroy();
    EXPECT_EQ(testScene->getSceneState(), nullptr);
    EXPECT_TRUE(weakSimSentinel.expired());

    EXPECT_TRUE(extReg.unregisterExtension("ShutdownTestGate"));
    EXPECT_TRUE(weakExtSentinel.expired());
}

TEST_F(SceneSimSyncTest, CopiedPluginCompDefReleasedOnPluginUnload) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;
    using Bess::Core::Canvas::SceneClipboard;

    const std::filesystem::path pluginPath = "plugins/bess-plugin/main.py";
    if (!std::filesystem::exists(pluginPath)) {
        GTEST_SKIP() << "plugins/bess-plugin/main.py not found in working dir";
    }

    auto &pm = Bess::Plugins::PluginManager::getInstance();
    if (!pm.isPluginLoaded("BESS Plugin")) {
        ASSERT_TRUE(pm.loadPlugin(pluginPath.string(), false));
    }
    auto handle = pm.getPlugin("BESS Plugin");
    ASSERT_NE(handle, nullptr);

    std::shared_ptr<Bess::SimEngine::Drivers::CompDef> clockDef;
    for (const auto &def : handle->onCompCatalogLoad()) {
        if (def && def->getName() == "Clock") {
            clockDef = def;
            break;
        }
    }
    ASSERT_NE(clockDef, nullptr);

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID clockId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {20.f, 20.f, 0.f},
                               .compDef = clockDef->clone(),
                           })
            .valueOr(UUID::null);
    ASSERT_NE(clockId, UUID::null);
    clockDef.reset();

    const entt::entity clockEnt = state.findEntity(clockId);
    ASSERT_TRUE(clockEnt != entt::null);
    reg.clear<ECS::Comps::Selected>();
    reg.emplace<ECS::Comps::Selected>(clockEnt);

    ASSERT_GT(SceneClipboard::instance().copySelection(*session, state), 0u);
    EXPECT_FALSE(SceneClipboard::instance().empty());

    // Unloading the plugin must clear SceneClipboard via unload hooks while
    // Python is still initialized, releasing copied Python CompDef subclasses.
    ASSERT_TRUE(pm.unloadPlugin("BESS Plugin"));
    EXPECT_TRUE(SceneClipboard::instance().empty());
}

TEST_F(SceneSimSyncTest, ComponentCatalogOwnerUnregisterAndReplace) {
    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    ASSERT_TRUE(Bess::SimEngine::ComponentCatalog::isAlive());

    auto defA1 = makeDigitalDef("CatalogTestGateA", 2, 1);
    auto defA2 = makeDigitalDef("CatalogTestGateA", 3, 1);
    auto defForeign = makeDigitalDef("CatalogTestGateA", 4, 1);
    auto defB = makeDigitalDef("CatalogTestGateB", 1, 1);
    auto defBuiltin = makeDigitalDef("CatalogTestBuiltin", 1, 1);

    catalog.registerComponent(defBuiltin);
    catalog.registerComponent(defA1, "PluginA");
    catalog.registerComponent(defB, "PluginB");

    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateA"), defA1);
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateB"), defB);
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestBuiltin"), defBuiltin);

    // Different owner must not overwrite PluginA's definition.
    catalog.registerComponent(defForeign, "PluginB");
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateA"), defA1);

    // Same plugin owner replaces its definition cleanly (hot-reload).
    catalog.registerComponent(defA2, "PluginA");
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateA"), defA2);

    // Unregistering PluginA removes only PluginA's definitions.
    catalog.unregisterByOwner("PluginA");
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateA"), nullptr);
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateB"), defB);
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestBuiltin"), defBuiltin);

    catalog.unregisterByOwner("PluginB");
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestGateB"), nullptr);
    EXPECT_EQ(catalog.getComponentDefinition("CatalogTestBuiltin"), defBuiltin);
}

TEST_F(SceneSimSyncTest, SimSyncSystemProbeSampleAndClearHistory) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace Actions = ActionSys::Actions;

    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();

    auto &catalog = Bess::SimEngine::ComponentCatalog::instance();
    auto digInpDef = catalog.getComponentDefinition("Digital Input");
    ASSERT_NE(digInpDef, nullptr);

    ActionSys::ActionSubSystem actions;
    actions.onInit();
    auto execCtx = ActionSys::ActionExecCtx::forScene(
        session, &state, scene->getSceneId());

    const UUID inpId =
        actions
            .executeAction(Actions::AddCompAction::Name,
                           execCtx,
                           Actions::AddCompAction::UserData{
                               .pos = {0.f, 0.f, 0.f},
                               .compDef = digInpDef,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(inpId, UUID::null);

    const entt::entity inpEnt = state.findEntity(inpId);
    ASSERT_TRUE(inpEnt != entt::null);
    UUID outPortId = UUID::null;
    for (const UUID &cId : reg.get<ECS::Comps::Children>(inpEnt).children) {
        const entt::entity pEnt = state.findEntity(cId);
        if (const auto *p = reg.try_get<ECS::Comps::Port>(pEnt);
            p && !p->isResizeTrigger &&
            p->dir == PortDirection::output) {
            outPortId = cId;
            break;
        }
    }
    ASSERT_NE(outPortId, UUID::null);

    const UUID probeId =
        actions
            .executeAction("scene.add_probe",
                           execCtx,
                           Actions::AddProbePayload{
                               .pos = {80.f, 0.f, 0.f},
                               .probedPortId = outPortId,
                           })
            .valueOr(UUID::null);
    ASSERT_NE(probeId, UUID::null);
    const entt::entity probeEnt = state.findEntity(probeId);
    ASSERT_TRUE(probeEnt != entt::null);

    ECS::Systems::SimSyncSystem::sampleProbeFromSim(
        state, probeEnt, session->sim());
    ASSERT_TRUE(reg.all_of<ECS::Comps::PortProbeHistory>(probeEnt));
    EXPECT_FALSE(
        reg.get<ECS::Comps::PortProbeHistory>(probeEnt).samples.empty());

    ECS::Systems::SimSyncSystem::clearProbeHistory(state, probeId);
    EXPECT_TRUE(
        reg.get<ECS::Comps::PortProbeHistory>(probeEnt).samples.empty());
}
