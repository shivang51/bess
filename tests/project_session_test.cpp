#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_archive_service.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "component_catalog.h"
#include "event_dispatcher.h"
#include "simulation_engine.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

static_assert(!std::is_copy_constructible_v<Bess::ProjectSession>);
static_assert(!std::is_copy_assignable_v<Bess::ProjectSession>);
static_assert(!std::is_move_constructible_v<Bess::ProjectSession>);
static_assert(!std::is_move_assignable_v<Bess::ProjectSession>);
static_assert(!std::is_copy_constructible_v<Bess::ProjectDoc>);
static_assert(!std::is_copy_assignable_v<Bess::ProjectDoc>);
static_assert(!std::is_move_constructible_v<Bess::ProjectDoc>);
static_assert(!std::is_move_assignable_v<Bess::ProjectDoc>);

namespace {
    using Bess::Err;
    using Bess::UUID;
    namespace ECS = Bess::Core::Canvas::ECS;

    class TmpDir {
      public:
        TmpDir() {
            path = std::filesystem::temp_directory_path() /
                   ("bess_session_v2_test_" +
                    std::to_string(static_cast<std::uint64_t>(UUID{})));
            std::filesystem::create_directories(path);
        }

        ~TmpDir() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }

        std::filesystem::path path;
    };

    std::filesystem::path normalizePath(const std::filesystem::path &path) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(path, ec);
        return (ec ? path : abs).lexically_normal();
    }
} // namespace

class ProjectSessionTest : public testing::Test {
  protected:
    void SetUp() override {
        resetSession({});
    }

    void resetSession(Bess::SessOpts opts) {
        auto &app = Bess::GAppContext::getInstance();
        if (!app.hasSubSystem<Bess::EventSystem::EventDispatcher>()) {
            app.addSubSystem<Bess::EventSystem::EventDispatcher>()->onInit();
        }
        if (app.hasSubSystem<Bess::ProjectSession>()) {
            app.getSubSystem<Bess::ProjectSession>()->onDestroy();
            app.removeSubSystem<Bess::ProjectSession>();
        }
        if (!app.hasSubSystem<Bess::Core::ActionSystem::ActionSubSystem>()) {
            actionSys =
                app.addSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
            actionSys->onInit();
        } else {
            actionSys =
                app.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
        }

        session = app.addSubSystem<Bess::ProjectSession>(std::move(opts));
        session->onInit();

        auto rootScene = std::make_shared<Bess::Core::Canvas::ComponentsScene>();
        rootScene->init();
        session->scenesV2().registerScene(rootScene);
        session->scenesV2().setRootSceneId(rootScene->getSceneId());
        session->scenesV2().setActiveSceneId(rootScene->getSceneId());

        txn = session->getSubSystem<Bess::ProjectTxV2>();
        ASSERT_NE(txn, nullptr);
    }

    void TearDown() override {
        txn.reset();
        if (session) {
            session->onDestroy();
            session.reset();
        }
        actionSys.reset();

        auto &app = Bess::GAppContext::getInstance();
        if (app.hasSubSystem<Bess::ProjectSession>()) {
            app.removeSubSystem<Bess::ProjectSession>();
        }
        if (app.hasSubSystem<Bess::EventSystem::EventDispatcher>()) {
            app.getSubSystem<Bess::EventSystem::EventDispatcher>()->clear();
        }
    }

    UUID addGateToActiveScene(const std::string &name, const glm::vec3 &pos) {
        auto active = session->scenesV2().getActiveScene();
        EXPECT_NE(active, nullptr);
        if (!active || !active->getSceneState()) {
            return UUID::null;
        }
        const auto def =
            Bess::SimEngine::ComponentCatalog::instance().findDefByName(
                "Digital Input");
        EXPECT_NE(def, nullptr);
        if (!def) {
            return UUID::null;
        }
        const auto res = actionSys->executeAction(
            Bess::Core::ActionSystem::Actions::AddCompAction::Name,
            Bess::Core::ActionSystem::ActionExecCtx::forScene(
                session, active->getSceneState().get(), active->getSceneId()),
            Bess::Core::ActionSystem::Actions::AddCompAction::UserData{
                .pos = pos,
                .compDef = def,
                .nameOverride = name,
            });
        EXPECT_TRUE(res.ok) << res.message;
        return res.valueOr(UUID::null);
    }

    std::shared_ptr<Bess::ProjectSession> session;
    std::shared_ptr<Bess::ProjectTxV2> txn;
    std::shared_ptr<Bess::Core::ActionSystem::ActionSubSystem> actionSys;
};

TEST_F(ProjectSessionTest, SetNameUpdatesDocumentAndDirtyState) {
    TmpDir dir;
    const auto file = dir.path / "rename.bess";

    EXPECT_TRUE(session->dirty());
    ASSERT_TRUE(session->saveAs(file));
    EXPECT_FALSE(session->dirty());

    const auto rename = session->setName("Adder");
    ASSERT_TRUE(rename) << rename.msg();
    EXPECT_EQ(session->doc().name(), "Adder");
    EXPECT_TRUE(session->dirty());

    ASSERT_TRUE(session->save());
    EXPECT_FALSE(session->dirty());

    // Setting the same name again should be a clean no-op.
    ASSERT_TRUE(session->setName("Adder"));
    EXPECT_FALSE(session->dirty());

    // Empty name normalizes to "Unnamed".
    ASSERT_TRUE(session->setName(""));
    EXPECT_EQ(session->doc().name(), "Unnamed");
    EXPECT_TRUE(session->dirty());
}

TEST_F(ProjectSessionTest, SaveAsSaveAndLoadRoundTripSceneV2AndSimulation) {
    TmpDir dir;
    const auto file = dir.path / "circuit.bess";

    const UUID gateId = addGateToActiveScene("AND_1", {120.f, -45.f, 0.f});
    ASSERT_NE(gateId, UUID::null);
    ASSERT_TRUE(session->setName("BinaryRoundTrip"));

    UUID simId = UUID::null;
    {
        const auto active = session->scenesV2().getActiveScene();
        ASSERT_NE(active, nullptr);
        const auto &state = *active->getSceneState();
        const entt::entity ent = state.findEntity(gateId);
        ASSERT_TRUE(ent != entt::null);
        const auto *handle =
            state.getRegistry().try_get<ECS::Comps::SimEngineHandle>(ent);
        ASSERT_NE(handle, nullptr);
        simId = handle->simId;
        ASSERT_NE(simId, UUID::null);
    }

    const auto saved = session->saveAs(file);
    ASSERT_TRUE(saved) << saved.msg();
    EXPECT_FALSE(session->dirty());
    EXPECT_TRUE(session->doc().hasPath());
    EXPECT_EQ(session->doc().path(), normalizePath(file));
    EXPECT_GT(session->doc().info().bytes, 0U);

    const auto archive =
        session->getSubSystem<Bess::Core::ProjectArchiveService>();
    ASSERT_NE(archive, nullptr);
    EXPECT_TRUE(archive->isBinaryArchiveFile(file));

    // Reset to an empty project before loading back from disk.
    ASSERT_TRUE(session->newProj("Scratch"));
    EXPECT_EQ(session->doc().name(), "Scratch");
    EXPECT_FALSE(session->doc().hasPath());
    EXPECT_TRUE(session->dirty());
    EXPECT_EQ(session->sim().getComponentDefinition(simId), nullptr);
    {
        const auto active = session->scenesV2().getActiveScene();
        ASSERT_NE(active, nullptr);
        EXPECT_TRUE(active->getSceneState()->findEntity(gateId) == entt::null);
    }

    const auto loaded = session->load(file);
    ASSERT_TRUE(loaded) << loaded.msg();
    EXPECT_EQ(session->doc().name(), "BinaryRoundTrip");
    EXPECT_EQ(session->doc().path(), normalizePath(file));
    EXPECT_FALSE(session->dirty());
    EXPECT_FALSE(txn->canUndo());
    EXPECT_FALSE(txn->canRedo());

    const auto restoredScene = session->scenesV2().getActiveScene();
    ASSERT_NE(restoredScene, nullptr);
    const auto &restoredState = *restoredScene->getSceneState();
    const entt::entity restoredEnt = restoredState.findEntity(gateId);
    ASSERT_TRUE(restoredEnt != entt::null);

    const auto *label =
        restoredState.getRegistry().try_get<ECS::Comps::Label>(restoredEnt);
    const auto *transform =
        restoredState.getRegistry().try_get<ECS::Comps::Transform>(restoredEnt);
    const auto *handle =
        restoredState.getRegistry().try_get<ECS::Comps::SimEngineHandle>(
            restoredEnt);
    ASSERT_NE(label, nullptr);
    ASSERT_NE(transform, nullptr);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(label->text, "AND_1");
    EXPECT_FLOAT_EQ(transform->position.x, 120.f);
    EXPECT_FLOAT_EQ(transform->position.y, -45.f);
    EXPECT_EQ(handle->simId, simId);
    EXPECT_NE(session->sim().getComponentDefinition(simId), nullptr);
}

TEST_F(ProjectSessionTest, DirtyTracksProjectTxV2UndoRedoAndSave) {
    TmpDir dir;
    const auto file = dir.path / "dirty_tracking.bess";

    const UUID gateId = addGateToActiveScene("OR_1", {10.f, 20.f, 0.f});
    ASSERT_NE(gateId, UUID::null);
    ASSERT_TRUE(session->saveAs(file));
    EXPECT_FALSE(session->dirty());

    auto active = session->scenesV2().getActiveScene();
    ASSERT_NE(active, nullptr);
    auto &state = *active->getSceneState();
    auto &reg = state.getRegistry();
    const entt::entity ent = state.findEntity(gateId);
    ASSERT_TRUE(ent != entt::null);

    {
        auto scope = txn->beginScope(active->getSceneId());
        auto change =
            scope->initChange<ECS::Comps::Transform>(gateId, Bess::ChangeType::update);
        auto &tf = reg.get<ECS::Comps::Transform>(ent);
        tf.position = {300.f, 400.f, 0.f};
        change.valPtr = &tf;
        scope->submitChange(change);
        scope.commit();
    }

    EXPECT_TRUE(session->dirty());
    EXPECT_TRUE(session->view().dirty);
    EXPECT_TRUE(session->view().undo);
    EXPECT_FALSE(session->view().redo);

    txn->undo();
    EXPECT_FALSE(session->dirty());
    EXPECT_FALSE(session->view().dirty);
    EXPECT_TRUE(session->view().redo);
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(ent).position.x, 10.f);

    txn->redo();
    EXPECT_TRUE(session->dirty());
    EXPECT_FLOAT_EQ(reg.get<ECS::Comps::Transform>(ent).position.x, 300.f);

    ASSERT_TRUE(session->save());
    EXPECT_FALSE(session->dirty());

    txn->undo();
    EXPECT_TRUE(session->dirty());
}

TEST_F(ProjectSessionTest, ClearHistDropsUndoRedoAndPreservesDirtyState) {
    TmpDir dir;
    const auto file = dir.path / "clear_hist.bess";
    ASSERT_TRUE(session->saveAs(file));
    EXPECT_FALSE(session->dirty());

    ASSERT_NE(addGateToActiveScene("XOR_1", {0.f, 0.f, 0.f}), UUID::null);
    EXPECT_TRUE(txn->canUndo());
    EXPECT_TRUE(session->dirty());

    session->clearHist();
    EXPECT_FALSE(txn->canUndo());
    EXPECT_FALSE(txn->canRedo());
    EXPECT_TRUE(session->dirty());
}

TEST_F(ProjectSessionTest, NewProjClearsScenesSimulationAndHistory) {
    TmpDir dir;
    const auto file = dir.path / "existing.bess";

    const UUID gateId = addGateToActiveScene("NAND_1", {50.f, 60.f, 0.f});
    ASSERT_NE(gateId, UUID::null);
    ASSERT_TRUE(session->setName("OldProject"));
    ASSERT_TRUE(session->saveAs(file));
    EXPECT_FALSE(session->dirty());

    const auto status = session->newProj("FreshProject");
    ASSERT_TRUE(status) << status.msg();
    EXPECT_EQ(session->doc().name(), "FreshProject");
    EXPECT_FALSE(session->doc().hasPath());
    EXPECT_TRUE(session->dirty());
    EXPECT_FALSE(txn->canUndo());
    EXPECT_FALSE(txn->canRedo());
    EXPECT_EQ(session->scenesV2().getSceneCount(), 1U);

    const auto active = session->scenesV2().getActiveScene();
    ASSERT_NE(active, nullptr);
    EXPECT_TRUE(active->getSceneState()->findEntity(gateId) == entt::null);

    ASSERT_TRUE(session->newProj(""));
    EXPECT_EQ(session->doc().name(), "Unnamed");
}

TEST_F(ProjectSessionTest, LoadFailuresKeepCurrentProjectIntact) {
    TmpDir dir;
    const auto originalFile = dir.path / "original.bess";

    const UUID gateId = addGateToActiveScene("KEEP_ME", {75.f, 85.f, 0.f});
    ASSERT_NE(gateId, UUID::null);
    ASSERT_TRUE(session->setName("OriginalProject"));
    ASSERT_TRUE(session->saveAs(originalFile));

    auto expectOriginalIntact = [&]() {
        EXPECT_FALSE(session->faulted());
        EXPECT_FALSE(session->busy());
        EXPECT_EQ(session->doc().name(), "OriginalProject");
        EXPECT_EQ(session->doc().path(), normalizePath(originalFile));
        const auto active = session->scenesV2().getActiveScene();
        ASSERT_NE(active, nullptr);
        EXPECT_TRUE(active->getSceneState()->findEntity(gateId) != entt::null);
    };

    // Empty path
    {
        const auto status = session->load({});
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::noPath);
        expectOriginalIntact();
    }

    // Missing file
    {
        const auto status = session->load(dir.path / "does_not_exist.bess");
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::notFound);
        expectOriginalIntact();
    }

    // Directory path
    {
        const auto status = session->load(dir.path);
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::notFile);
        expectOriginalIntact();
    }

    // Non-binary / plain JSON file is rejected cleanly
    {
        const auto jsonFile = dir.path / "legacy.json";
        std::ofstream out(jsonFile, std::ios::binary);
        out << R"({"name":"Legacy","scene_data":{"scenes":[]}})";
        out.close();

        const auto status = session->load(jsonFile);
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::parse);
        expectOriginalIntact();
    }

    // Corrupted checksum in binary archive
    {
        const auto corruptFile = dir.path / "corrupt.bess";
        std::ifstream in(originalFile, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        ASSERT_GT(bytes.size(), 24U);
        bytes.back() ^= 0x5A;

        std::ofstream out(corruptFile, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();

        const auto status = session->load(corruptFile);
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::parse);
        expectOriginalIntact();
    }
}

TEST_F(ProjectSessionTest, SaveErrorsAndSizeLimitsAreEnforced) {
    TmpDir dir;

    // Unsaved project cannot save without a path
    {
        const auto status = session->save();
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::noPath);
    }

    // Empty path rejected
    {
        const auto status = session->saveAs({});
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::noPath);
    }

    // Missing parent directory fails when mkDirs is false
    {
        const auto status =
            session->saveAs(dir.path / "missing_dir" / "proj.bess");
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::notFound);
    }

    // Target path that is a directory fails
    {
        const auto status = session->saveAs(dir.path);
        EXPECT_FALSE(status);
        EXPECT_EQ(status.err(), Err::notFile);
    }

    // Save a valid file first so we can test maxBytes on load as well
    const auto validFile = dir.path / "valid.bess";
    ASSERT_TRUE(session->saveAs(validFile));

    // Tiny size limit blocks both saveAs and load
    resetSession(Bess::SessOpts{.doc = {.maxBytes = 8U, .mkDirs = false}});
    {
        const auto saveStatus = session->saveAs(dir.path / "too_big.bess");
        EXPECT_FALSE(saveStatus);
        EXPECT_EQ(saveStatus.err(), Err::tooLarge);

        const auto loadStatus = session->load(validFile);
        EXPECT_FALSE(loadStatus);
        EXPECT_EQ(loadStatus.err(), Err::tooLarge);
    }

    // mkDirs = true creates nested directories on saveAs
    resetSession(Bess::SessOpts{.doc = {.mkDirs = true}});
    {
        const auto nestedFile = dir.path / "nested" / "sub" / "proj.bess";
        const auto status = session->saveAs(nestedFile);
        ASSERT_TRUE(status) << status.msg();
        EXPECT_TRUE(std::filesystem::exists(nestedFile));
        EXPECT_FALSE(session->dirty());
    }
}
