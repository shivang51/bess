#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/entt_systems.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "dig_sim_driver.h"
#include "event_dispatcher.h"
#include "simulation_engine.h"

#include <gtest/gtest.h>

#include <memory>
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

    class SceneV2SimSyncTest : public testing::Test {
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
            session->scenesV2().registerScene(scene);
            session->scenesV2().setActiveSceneId(scene->getSceneId());

            txn = session->getSubSystem<Bess::ProjectTxV2>();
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
        std::shared_ptr<Bess::ProjectTxV2> txn;
        std::shared_ptr<Bess::Core::Canvas::ComponentsScene> scene;
    };
} // namespace

TEST_F(SceneV2SimSyncTest, AddComponentWithIdPreservesUuidAndRejectsDuplicates) {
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

TEST_F(SceneV2SimSyncTest, SimSyncSystemSkipsUnchangedRevisionAndUpdatesCache) {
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

TEST_F(SceneV2SimSyncTest, ProjectTxV2AddCompUndoRedoSyncsSimEngineAndDef) {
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

TEST_F(SceneV2SimSyncTest, ProjectTxV2RemoveWithConnectionUndoRedoRestoresAll) {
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

TEST_F(SceneV2SimSyncTest, PortCountChangeQueueDrainsSafely) {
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

TEST_F(SceneV2SimSyncTest, SceneStateEntityIndexTracksLifecycleAndUndoRedo) {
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

TEST_F(SceneV2SimSyncTest,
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

TEST_F(SceneV2SimSyncTest,
       ConnectPortEntitiesNormalizesDirectionRejectsDuplicatesAndUndoRedoes) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "ConnSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "ConnDst", {220.f, 0.f, 0.f});

    // Same-direction connection must be rejected.
    EXPECT_FALSE(
        ConnV2::canConnectPortEntities(state, sim, gateA.outPortId, gateB.outPortId)
            .first);
    EXPECT_EQ(ConnV2::connectPortEntities(
                  *session, scene->getSceneId(), gateA.outPortId, gateB.outPortId),
              UUID::null);

    // Reverse click order (input -> output) must normalize to output -> input.
    const UUID connId = ConnV2::connectPortEntities(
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
        ConnV2::canConnectPortEntities(state, sim, gateA.outPortId, gateB.inPortId)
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

TEST_F(SceneV2SimSyncTest, DeleteSelectedConnectionAndGateCascadeUndoRedo) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "CascadeSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "CascadeDst", {220.f, 0.f, 0.f});

    const UUID connId = ConnV2::connectPortEntities(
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

TEST_F(SceneV2SimSyncTest, WireRouterForwardBackwardLoopAndBezier) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    std::vector<glm::vec2> pts;

    // Forward Z-route through midpoint X.
    ConnV2::WireRouteInput fwd;
    fwd.startPos = {0.f, 0.f};
    fwd.endPos = {200.f, 80.f};
    fwd.mode = ECS::Comps::WireRouteMode::orthogonal;
    ConnV2::computeWireRoute(fwd, pts);
    ASSERT_EQ(pts.size(), 4u);
    EXPECT_FLOAT_EQ(pts[1].x, 100.f);
    EXPECT_FLOAT_EQ(pts[2].x, 100.f);
    EXPECT_EQ(pts.front(), fwd.startPos);
    EXPECT_EQ(pts.back(), fwd.endPos);

    // Backward route must loop outside gate Y bounds.
    ConnV2::WireRouteInput back;
    back.startPos = {45.f, 0.f};
    back.endPos = {-45.f, 0.f};
    back.startParentPos = {0.f, 0.f};
    back.startParentSize = {100.f, 60.f};
    back.endParentPos = {0.f, 0.f};
    back.endParentSize = {100.f, 60.f};
    back.hasStartBounds = true;
    back.hasEndBounds = true;
    back.mode = ECS::Comps::WireRouteMode::orthogonal;
    ConnV2::computeWireRoute(back, pts);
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
    ConnV2::WireRouteInput bez = fwd;
    bez.mode = ECS::Comps::WireRouteMode::bezier;
    ConnV2::computeWireRoute(bez, pts);
    ASSERT_EQ(pts.size(), 4u);
    EXPECT_EQ(pts.front(), fwd.startPos);
    EXPECT_EQ(pts.back(), fwd.endPos);
}

TEST_F(SceneV2SimSyncTest, WireHeadInteriorTailSegmentDragAddsSegments) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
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
    ConnV2::WireRouteInput baseIn;
    baseIn.startPos = start;
    baseIn.endPos = end;
    baseIn.mode = ECS::Comps::WireRouteMode::orthogonal;
    std::vector<glm::vec2> pts;
    ConnV2::computeWireRoute(baseIn, pts);
    ASSERT_EQ(pts.size(), 4u);

    bool isVertical = false;
    ASSERT_TRUE(
        ConnV2::getWireSegmentOrientation(pts, baseIn.mode, 0, isVertical));
    EXPECT_FALSE(isVertical);
    ASSERT_TRUE(
        ConnV2::getWireSegmentOrientation(pts, baseIn.mode, 1, isVertical));
    EXPECT_TRUE(isVertical);
    ASSERT_TRUE(
        ConnV2::getWireSegmentOrientation(pts, baseIn.mode, 2, isVertical));
    EXPECT_FALSE(isVertical);
    EXPECT_FALSE(
        ConnV2::getWireSegmentOrientation(
            pts, ECS::Comps::WireRouteMode::bezier, 1, isVertical));

    // 2) Dragging HEAD (segIdx = 0) adds 2 segments preserving a horizontal
    // exit stub from the gate port.
    ECS::Comps::Connection headConn;
    const auto headPrep =
        ConnV2::prepareWireSegmentDrag(headConn, pts, 0, false);
    ASSERT_TRUE(headPrep.valid);
    EXPECT_EQ(headPrep.insertedAtFront, 2u);
    EXPECT_EQ(headPrep.activeSegIdx, 2u);
    EXPECT_FALSE(headPrep.isVerticalSeg);
    EXPECT_TRUE(headConn.hasCustomSegments);
    ASSERT_EQ(headConn.segments.size(), 4u);

    ConnV2::applyWireSegmentDragDelta(
        headConn, headPrep.activeSegIdx, 30.f, 0.f, 0.f, false);
    ConnV2::WireRouteInput customIn = baseIn;
    customIn.hasCustomSegments = true;
    customIn.segments = headConn.segments;
    ConnV2::computeWireRoute(customIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, start, end);
    EXPECT_GT(pts[1].x, start.x + 15.f);
    EXPECT_FLOAT_EQ(pts[1].y, start.y);
    EXPECT_FLOAT_EQ(pts[2].y, 30.f);
    EXPECT_FLOAT_EQ(pts[3].y, 30.f);

    // 3) Dragging TAIL (segIdx = 2) adds 2 segments preserving a horizontal
    // entry stub into the destination port.
    ConnV2::computeWireRoute(baseIn, pts);
    ECS::Comps::Connection tailConn;
    const auto tailPrep =
        ConnV2::prepareWireSegmentDrag(tailConn, pts, 2, false);
    ASSERT_TRUE(tailPrep.valid);
    EXPECT_EQ(tailPrep.insertedAtFront, 0u);
    EXPECT_EQ(tailPrep.activeSegIdx, 2u);
    EXPECT_FALSE(tailPrep.isVerticalSeg);
    ASSERT_EQ(tailConn.segments.size(), 4u);

    const float initTailPrev = tailConn.segments[tailPrep.activeSegIdx - 1].delta;
    ConnV2::applyWireSegmentDragDelta(
        tailConn, tailPrep.activeSegIdx, -25.f, initTailPrev, 0.f, false);
    customIn.segments = tailConn.segments;
    ConnV2::computeWireRoute(customIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, start, end);
    EXPECT_FLOAT_EQ(pts[2].y, 55.f);
    EXPECT_FLOAT_EQ(pts[3].y, 55.f);
    EXPECT_LT(pts[4].x, end.x - 15.f);
    EXPECT_FLOAT_EQ(pts[4].y, end.y);

    // 4) Dragging a straight 2-point horizontal wire materializes a clean
    // U-detour keeping stubs on both ends.
    ConnV2::WireRouteInput straightIn;
    straightIn.startPos = {0.f, 50.f};
    straightIn.endPos = {160.f, 50.f};
    straightIn.mode = ECS::Comps::WireRouteMode::orthogonal;
    ConnV2::computeWireRoute(straightIn, pts);
    ASSERT_EQ(pts.size(), 2u);

    ECS::Comps::Connection straightConn;
    const auto straightPrep =
        ConnV2::prepareWireSegmentDrag(straightConn, pts, 0, false);
    ASSERT_TRUE(straightPrep.valid);
    EXPECT_EQ(straightPrep.activeSegIdx, 2u);
    EXPECT_FALSE(straightPrep.isVerticalSeg);
    ConnV2::applyWireSegmentDragDelta(
        straightConn, straightPrep.activeSegIdx, -30.f, 0.f, 0.f, false);
    straightIn.hasCustomSegments = true;
    straightIn.segments = straightConn.segments;
    ConnV2::computeWireRoute(straightIn, pts);
    ASSERT_EQ(pts.size(), 6u);
    assertOrthogonal(pts, straightIn.startPos, straightIn.endPos);
    EXPECT_FLOAT_EQ(pts[2].y, 20.f);
    EXPECT_FLOAT_EQ(pts[3].y, 20.f);
    EXPECT_EQ(straightConn.segments[0].orientation, Ori::horizontal);
}

TEST_F(SceneV2SimSyncTest, ToggleWireRouteActionUndoRedo) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA =
        createTestGate(state, sim, "ToggleSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "ToggleDst", {220.f, 0.f, 0.f});
    const UUID connId = ConnV2::connectPortEntities(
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

TEST_F(SceneV2SimSyncTest, ConnectionJointCreateBranchNestedAndUndoRedo) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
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
    const UUID wire1Id = ConnV2::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(wire1Id, UUID::null);
    const entt::entity wire1Ent = state.findEntity(wire1Id);
    ASSERT_TRUE(ConnV2::ensureConnectionRoute(state, reg, wire1Ent));

    // Only input ports can tap off a wire.
    EXPECT_FALSE(ConnV2::canConnectPortToConnection(
                     state, sim, gateA.outPortId, wire1Id)
                     .first);
    EXPECT_TRUE(ConnV2::canConnectPortToConnection(
                    state, sim, gateC.inPortId, wire1Id)
                    .first);

    // 1) Create Joint 1 + branch Wire 2 (gateC) atomically.
    const auto [joint1Id, wire2Id] = ConnV2::createJointAndConnect(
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
    EXPECT_FALSE(ConnV2::canConnectEndpoints(
                     state, sim, joint1Id, gateC.inPortId)
                     .first);

    // 2) Nested Joint 2 on branch Wire 2 -> branch Wire 3 (gateD).
    ASSERT_TRUE(ConnV2::ensureConnectionRoute(state, reg, wire2Ent));
    const auto [joint2Id, wire3Id] = ConnV2::createJointAndConnect(
        *session, scene->getSceneId(), wire2Id, 0, 0.5f, gateD.inPortId);
    ASSERT_NE(joint2Id, UUID::null);
    ASSERT_NE(wire3Id, UUID::null);
    ASSERT_EQ(sim.getConnections(gateA.simId).outputs.at(0).size(), 3u);

    // Nested joint world position evaluates cleanly without cycle/crash.
    const entt::entity joint2Ent = state.findEntity(joint2Id);
    const glm::vec3 j2Pos = ConnV2::getJointWorldPos(state, reg, joint2Ent);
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

TEST_F(SceneV2SimSyncTest, FindPortAtWorldPosSnapExcludeAndPreference) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA = createTestGate(state, sim, "HitA", {0.f, 0.f, 0.f});
    const auto gateB = createTestGate(state, sim, "HitB", {200.f, 0.f, 0.f});

    const entt::entity outAEnt = state.findEntity(gateA.outPortId);
    const entt::entity inBEnt = state.findEntity(gateB.inPortId);
    ASSERT_NE(outAEnt, entt::entity{entt::null});
    ASSERT_NE(inBEnt, entt::entity{entt::null});

    const glm::vec3 outAPos3 = ConnV2::getEntityWorldPos(state, reg, outAEnt);
    const glm::vec2 outAPos{outAPos3.x, outAPos3.y};
    const glm::vec3 inBPos3 = ConnV2::getEntityWorldPos(state, reg, inBEnt);
    const glm::vec2 inBPos{inBPos3.x, inBPos3.y};

    // 1) Exact hit returns the port entity.
    EXPECT_EQ(
        ConnV2::findPortAtWorldPos(state, reg, outAPos, UUID::null, 5.f),
        outAEnt);

    // 2) Within snap radius returns closest port; outside radius returns null.
    EXPECT_EQ(ConnV2::findPortAtWorldPos(
                  state, reg, outAPos + glm::vec2(6.f, 0.f), UUID::null, 8.f),
              outAEnt);
    EXPECT_EQ(ConnV2::findPortAtWorldPos(
                  state, reg, outAPos + glm::vec2(12.f, 0.f), UUID::null, 8.f),
              entt::entity{entt::null});

    // 3) Excluding a port skips it even at distance 0.
    EXPECT_EQ(
        ConnV2::findPortAtWorldPos(state, reg, outAPos, gateA.outPortId, 8.f),
        entt::entity{entt::null});

    // 4) Non-port entities (gate body center, connection entity) are ignored.
    const UUID connId = ConnV2::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(connId, UUID::null);
    EXPECT_EQ(ConnV2::findPortAtWorldPos(
                  state, reg, glm::vec2(0.f, 0.f), UUID::null, 5.f),
              entt::entity{entt::null});

    // 5) Overlapping opposite-direction ports: preferredDir selects the
    // matching direction even if the non-preferred port is slightly closer.
    const auto gateOverlap = createTestGate(
        state, sim, "HitOverlap", {outAPos.x - (inBPos.x - 200.f) + 2.f, 0.f, 0.f});
    const entt::entity overlapInEnt = state.findEntity(gateOverlap.inPortId);
    ASSERT_NE(overlapInEnt, entt::entity{entt::null});
    const glm::vec3 overlapInPos3 =
        ConnV2::getEntityWorldPos(state, reg, overlapInEnt);
    const glm::vec2 overlapInPos{overlapInPos3.x, overlapInPos3.y};
    ASSERT_LE(glm::length(overlapInPos - outAPos), 5.f);

    // Query right on top of outA (output): without preference -> outA.
    EXPECT_EQ(
        ConnV2::findPortAtWorldPos(state, reg, outAPos, UUID::null, 8.f),
        outAEnt);
    // With preference for input -> overlapInEnt wins inside hitRadius.
    EXPECT_EQ(
        ConnV2::findPortAtWorldPos(state,
                                   reg,
                                   outAPos,
                                   UUID::null,
                                   8.f,
                                   ::Bess::SimEngine::PortDirection::input),
        overlapInEnt);
    // With preference for output -> outAEnt wins.
    EXPECT_EQ(
        ConnV2::findPortAtWorldPos(state,
                                   reg,
                                   overlapInPos,
                                   UUID::null,
                                   8.f,
                                   ::Bess::SimEngine::PortDirection::output),
        outAEnt);
}

TEST_F(SceneV2SimSyncTest,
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

TEST_F(SceneV2SimSyncTest, HeadSplitReprojectsJointOnSegmentZero) {
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
    auto &state = *scene->getSceneState();
    auto &reg = state.getRegistry();
    auto &sim = session->sim();

    const auto gateA = createTestGate(state, sim, "SplitSrc", {0.f, 0.f, 0.f});
    const auto gateB =
        createTestGate(state, sim, "SplitDst", {260.f, 80.f, 0.f});

    const UUID wireId = ConnV2::connectPortEntities(
        *session, scene->getSceneId(), gateA.outPortId, gateB.inPortId);
    ASSERT_NE(wireId, UUID::null);

    const UUID jointId = ConnV2::createJointOnConnection(
        *session, scene->getSceneId(), wireId, 0, 0.5f);
    ASSERT_NE(jointId, UUID::null);

    const entt::entity wireEnt = state.findEntity(wireId);
    const entt::entity jointEnt = state.findEntity(jointId);
    ASSERT_TRUE(ConnV2::ensureConnectionRoute(state, reg, wireEnt));

    const glm::vec3 beforePos3 = ConnV2::getJointWorldPos(state, reg, jointEnt);
    const glm::vec2 beforePos{beforePos3.x, beforePos3.y};
    const auto cachePts =
        reg.get<ECS::Comps::ConnectionRouteCache>(wireEnt).points;

    auto &conn = reg.get<ECS::Comps::Connection>(wireEnt);
    const auto prep = ConnV2::prepareWireSegmentDrag(conn, cachePts, 0, false);
    ASSERT_TRUE(prep.valid);
    EXPECT_EQ(prep.insertedAtFront, 2u);

    ConnV2::reprojectConnectionJoints(
        state, reg, wireEnt, {{jointId, beforePos}}, nullptr);

    const glm::vec3 afterPos3 = ConnV2::getJointWorldPos(state, reg, jointEnt);
    EXPECT_NEAR(afterPos3.x, beforePos.x, 0.1f);
    EXPECT_NEAR(afterPos3.y, beforePos.y, 0.1f);
}

TEST_F(SceneV2SimSyncTest, ActionSubSystemTypedPayloadResultAndCanExecute) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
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
        ConnV2::ConnectPortsUserData{.portAId = outA, .portBId = inB});
    ASSERT_TRUE(static_cast<bool>(connRes));
    const UUID wireId = connRes.valueOr(UUID::null);
    ASSERT_NE(wireId, UUID::null);
    ASSERT_NE(state.findEntity(wireId), entt::entity{entt::null});

    const auto jointRes =
        actions.executeAction("scene.create_joint",
                              baseCtx,
                              ConnV2::CreateJointUserData{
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
                              ConnV2::CreateJointUserData{
                                  .hostConnId = wireId,
                                  .segIdx = 0,
                                  .t = 0.75f,
                                  .inputPortId = inC,
                              });
    ASSERT_TRUE(static_cast<bool>(branchRes));
    const auto *branchVal =
        branchRes.getValue<ConnV2::CreateJointAndConnectResult>();
    ASSERT_NE(branchVal, nullptr);
    EXPECT_NE(branchVal->jointId, UUID::null);
    EXPECT_NE(branchVal->connectionId, UUID::null);
    EXPECT_NE(state.findEntity(branchVal->jointId), entt::entity{entt::null});
    EXPECT_NE(state.findEntity(branchVal->connectionId),
              entt::entity{entt::null});
}

TEST_F(SceneV2SimSyncTest, ActionSubSystemKeymapMultiBindRebindAndConflict) {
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

TEST_F(SceneV2SimSyncTest, ProjectTxV2ScopedTxnComposesNestedActionsIntoSingleUndo) {
    namespace ActionSys = Bess::Core::ActionSystem;
    namespace ConnV2 = Bess::Core::Canvas::ConnectionsV2;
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
                                    ConnV2::ConnectPortsUserData{
                                        .portAId = outA,
                                        .portBId = inB,
                                    })
                     .valueOr(UUID::null);
        ASSERT_NE(wireId, UUID::null);

        jointId = actions
                      .executeAction("scene.create_joint",
                                     baseCtx,
                                     ConnV2::CreateJointUserData{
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
