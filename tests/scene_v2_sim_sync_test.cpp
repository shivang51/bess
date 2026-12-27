#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/entt_systems.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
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
