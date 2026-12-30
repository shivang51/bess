#include "pages/main_page/main_page_state.h"

#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/layout_ops.h"
#include "bess_core/scene/scene_driver.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bverilog/sim_engine_importer.h"
#include "common/bess_uuid.h"
#include "common/events.h"
#include "common/logger.h"
#include "event_dispatcher.h"
#include "pages/main_page/verilog_scene_import.h"
#include "simulation_engine.h"
#include "stb_image.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace Bess::Pages {
    namespace {
        ProjectSession &sess() {
            return *GAppContext::getInstance().getSubSystem<ProjectSession>();
        }

        std::vector<std::filesystem::path>
        toFilesystemPaths(const std::vector<std::string> &paths) {
            std::vector<std::filesystem::path> result;
            result.reserve(paths.size());
            for (const auto &path : paths) {
                result.emplace_back(path);
            }
            return result;
        }

        std::string primaryImportPath(const std::vector<std::string> &paths) {
            if (paths.empty()) {
                return {};
            }
            return paths.front();
        }

        struct StbiImageDeleter {
            void operator()(stbi_uc *pixels) const {
                stbi_image_free(pixels);
            }
        };

        struct DecodedImage {
            std::vector<uint8_t> rgba8;
            uint32_t width = 0;
            uint32_t height = 0;
        };

        std::string normalizedExtension(const std::string &path) {
            auto ext = std::filesystem::path(path).extension().string();
            std::ranges::transform(ext, ext.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            return ext;
        }

        bool isSupportedImageFile(const std::string &path) {
            const auto ext = normalizedExtension(path);
            return ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
                   ext == ".bmp" || ext == ".tga";
        }

        std::optional<size_t> rgbaByteCount(uint32_t width, uint32_t height) {
            if (width == 0u || height == 0u) {
                return std::nullopt;
            }

            const auto w = static_cast<size_t>(width);
            const auto h = static_cast<size_t>(height);
            if (w > std::numeric_limits<size_t>::max() / h) {
                return std::nullopt;
            }

            const auto pixels = w * h;
            if (pixels >
                std::numeric_limits<size_t>::max() / static_cast<size_t>(4u)) {
                return std::nullopt;
            }

            return pixels * 4u;
        }

        std::optional<DecodedImage> decodeImageFile(const std::string &path) {
            int width = 0;
            int height = 0;
            int channels = 0;
            std::unique_ptr<stbi_uc, StbiImageDeleter> pixels(
                stbi_load(path.c_str(), &width, &height, &channels, 4));
            (void)channels;

            if (!pixels || width <= 0 || height <= 0) {
                BESS_ERROR("[MainPageState] Failed to load image {}: {}",
                           path,
                           stbi_failure_reason());
                return std::nullopt;
            }

            DecodedImage image;
            image.width = static_cast<uint32_t>(width);
            image.height = static_cast<uint32_t>(height);
            const auto byteCount = rgbaByteCount(image.width, image.height);
            if (!byteCount.has_value()) {
                BESS_ERROR("[MainPageState] Dropped image {} has invalid "
                           "dimensions {}x{}",
                           path,
                           width,
                           height);
                return std::nullopt;
            }

            image.rgba8.assign(pixels.get(), pixels.get() + *byteCount);
            return image;
        }
    } // namespace

    struct MainPageState::VerilogImportSession {
        enum class Phase : uint8_t {
            resetProject,
            importSimulation,
            createScene,
            completed,
            failed,
        };

        std::vector<std::string> paths;
        float progress = 0.f;
        std::string stageMessage = "Select a Verilog file";
        bool importing = false;
        bool finished = false;
        bool failed = false;
        Phase phase = Phase::resetProject;
        std::optional<Verilog::SimEngineImportResult> stagedResult;
    };

    MainPageState::MainPageState() = default;
    MainPageState::~MainPageState() = default;

    Status MainPageState::resetProj() {
        const auto status = sess().newProj();
        if (!status) {
            BESS_ERROR("Could not reset project: {}", status.msg());
        }
        return status;
    }

    bool MainPageState::importVerilogFile(const std::string &path,
                                          std::string *errorMessage) {
        return importVerilogFiles(std::vector<std::string>{path}, errorMessage);
    }

    bool
    MainPageState::importVerilogFiles(const std::vector<std::string> &paths,
                                      std::string *errorMessage) {
        try {
            if (paths.empty()) {
                if (errorMessage) {
                    *errorMessage = "No Verilog files were selected";
                }
                return false;
            }

            const auto reset = resetProj();
            if (!reset) {
                if (errorMessage) {
                    *errorMessage = reset.msg();
                }
                return false;
            }

            auto &appCtx = Bess::GAppContext::getInstance();
            auto projectCtx = appCtx.getSubSystem<Bess::ProjectSession>();
            auto actionSys =
                appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>();
            if (!projectCtx || !actionSys) {
                if (errorMessage) {
                    *errorMessage =
                        "Project session or action subsystem unavailable";
                }
                return false;
            }

            auto &simEngine = projectCtx->sim();
            const auto result = Verilog::importVerilogFilesIntoSimulationEngine(
                toFilesystemPaths(paths), simEngine);
            populateSceneFromVerilogImportResult(
                result, projectCtx, *actionSys);
            (void)actionSys->executeAction(
                "scene.clear_history",
                Core::ActionSystem::ActionExecCtx::forProject(projectCtx),
                Core::ActionSystem::Actions::ClearHistoryPayload{
                    .markClean = false,
                });

            return true;
        } catch (const std::exception &ex) {
            if (errorMessage) {
                *errorMessage = ex.what();
            }
            BESS_ERROR("[MainPageState] Failed to import Verilog files "
                       "(primary {}): {}",
                       primaryImportPath(paths),
                       ex.what());
            return false;
        }
    }

    HierarchicalSceneLayoutResult
    MainPageState::applyHierarchicalLayoutToActiveScene() {
        HierarchicalSceneLayoutResult result;
        auto &appCtx = Bess::GAppContext::getInstance();
        auto projectCtx = appCtx.getSubSystem<Bess::ProjectSession>();
        if (!projectCtx) {
            return result;
        }

        auto activeScene = projectCtx->scenes().getActiveScene();
        if (!activeScene || !activeScene->getSceneState()) {
            return result;
        }

        auto &sceneState = *activeScene->getSceneState();
        Core::Canvas::Layout::HierarchicalLayoutResult layoutRes;
        if (appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()) {
            auto actionSys =
                appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>();
            const auto execCtx = Core::ActionSystem::ActionExecCtx::forScene(
                projectCtx, &sceneState, activeScene->getSceneId());
            const auto actionRes =
                actionSys->executeAction("scene.auto_layout", execCtx);
            if (actionRes.ok) {
                layoutRes = actionRes.valueOr(layoutRes);
            }
        } else if (auto txn = projectCtx->getSubSystem<ProjectTx>()) {
            auto txnScope = txn->beginScope(activeScene->getSceneId());
            layoutRes = Core::Canvas::Layout::applyHierarchicalLayout(
                sceneState, projectCtx->sim(), &txnScope.ctx());
            if (layoutRes.applied && !txnScope.ctx().currentChanges.empty()) {
                txnScope.commit();
            }
        } else {
            layoutRes = Core::Canvas::Layout::applyHierarchicalLayout(
                sceneState, projectCtx->sim(), nullptr);
        }

        result.laidOutNodes = layoutRes.laidOutNodes;
        result.uniqueEdges = layoutRes.uniqueEdges;
        result.applied = layoutRes.applied;
        return result;
    }

    void MainPageState::startVerilogImport(const std::string &path) {
        startVerilogImport(std::vector<std::string>{path});
    }

    void
    MainPageState::startVerilogImport(const std::vector<std::string> &paths) {
        m_verilogImportSession = std::make_unique<VerilogImportSession>();
        m_verilogImportSession->paths = paths;
        m_verilogImportSession->progress = 0.05f;
        m_verilogImportSession->stageMessage = "Clearing current project";
        m_verilogImportSession->importing = true;
        m_verilogImportSession->phase =
            VerilogImportSession::Phase::resetProject;
    }

    VerilogImportStatus
    MainPageState::advanceVerilogImport(std::string *errorMessage) {
        VerilogImportStatus status;
        if (!m_verilogImportSession) {
            status.stageMessage = "No active import";
            status.finished = true;
            status.failed = true;
            return status;
        }

        auto &session = *m_verilogImportSession;
        status.progress = session.progress;
        status.stageMessage = session.stageMessage;
        status.importing = session.importing;
        status.finished = session.finished;
        status.failed = session.failed;

        if (!session.importing || session.finished) {
            return status;
        }

        try {
            auto &appCtx = Bess::GAppContext::getInstance();
            auto projectCtx = appCtx.getSubSystem<Bess::ProjectSession>();
            auto actionSys =
                appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>();
            if (!projectCtx || !actionSys) {
                throw std::runtime_error(
                    "Project session or action subsystem unavailable");
            }
            auto &simEngine = projectCtx->sim();

            switch (session.phase) {
            case VerilogImportSession::Phase::resetProject:
                if (const auto reset = resetProj(); !reset) {
                    throw std::runtime_error(reset.msg());
                }
                session.progress = 0.2f;
                session.stageMessage = "Converting Verilog to simulation graph";
                session.phase = VerilogImportSession::Phase::importSimulation;
                break;
            case VerilogImportSession::Phase::importSimulation:
                session.stagedResult =
                    Verilog::importVerilogFilesIntoSimulationEngine(
                        toFilesystemPaths(session.paths), simEngine);
                session.progress = 0.7f;
                session.stageMessage = "Creating scene components";
                session.phase = VerilogImportSession::Phase::createScene;
                break;
            case VerilogImportSession::Phase::createScene: {
                auto res = session.stagedResult;
                if (!res.has_value()) {
                    throw std::runtime_error(
                        "No staged result available for scene population");
                }
                populateSceneFromVerilogImportResult(
                    res.value(), projectCtx, *actionSys);
                (void)actionSys->executeAction(
                    "scene.clear_history",
                    Core::ActionSystem::ActionExecCtx::forProject(projectCtx),
                    Core::ActionSystem::Actions::ClearHistoryPayload{
                        .markClean = false,
                    });
                session.progress = 1.f;
                session.stageMessage = "Import complete";
                session.phase = VerilogImportSession::Phase::completed;
                session.importing = false;
                session.finished = true;
                session.failed = false;
                session.stagedResult.reset();
            } break;
            case VerilogImportSession::Phase::completed:
            case VerilogImportSession::Phase::failed:
                break;
            }
        } catch (const std::exception &ex) {
            session.importing = false;
            session.finished = true;
            session.failed = true;
            session.phase = VerilogImportSession::Phase::failed;
            session.progress = 1.f;
            session.stageMessage = std::format("Import failed: {}", ex.what());
            session.stagedResult.reset();
            if (errorMessage) {
                *errorMessage = ex.what();
            }
        }

        status.progress = session.progress;
        status.stageMessage = session.stageMessage;
        status.importing = session.importing;
        status.finished = session.finished;
        status.failed = session.failed;
        return status;
    }

    void MainPageState::cancelVerilogImport() {
        m_verilogImportSession.reset();
    }

    void MainPageState::init() {
        auto &appCtx = GAppContext::getInstance();
        auto dispatcher = appCtx.getSubSystem<EventSystem::EventDispatcher>();
        dispatcher->sink<Events::WindowDropEvent>()
            .connect<&MainPageState::onWindowDropped>(this);
    }

    void MainPageState::onWindowDropped(const Events::WindowDropEvent &event) {
        if (!event.payload || event.payload->paths.empty()) {
            return;
        }

        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.getSubSystem<ProjectSession>();
        auto actionSys =
            appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                : nullptr;
        auto driver = session && session->hasSubSystem<Core::SceneDriver>()
                          ? session->getSubSystem<Core::SceneDriver>()
                          : nullptr;
        auto activeScene = driver ? driver->getActiveScene() : nullptr;

        if (!actionSys || !activeScene || !activeScene->getSceneState()) {
            BESS_ERROR("No active scene available for dropped files");
            return;
        }

        glm::vec2 basePos{0.f};
        if (auto targetPanel = UI::UIMain::getTargetSceneViewportPanel()) {
            if (auto cam = targetPanel->getCamera()) {
                basePos = cam->getPos();
            }
        }

        std::vector<UUID> addedIds;
        for (const auto &filePath : event.payload->paths) {
            if (!isSupportedImageFile(filePath)) {
                BESS_DEBUG("[MainPageState] Ignored dropped file with "
                           "unsupported type: {}",
                           filePath);
                continue;
            }
            auto decoded = decodeImageFile(filePath);
            if (!decoded.has_value()) {
                continue;
            }
            const float offset = static_cast<float>(addedIds.size()) * 24.f;
            const auto fileName =
                std::filesystem::path(filePath).filename().string();
            const auto res = actionSys->executeAction(
                "scene.add_image",
                Core::ActionSystem::ActionExecCtx::forScene(
                    session,
                    activeScene->getSceneState().get(),
                    activeScene->getSceneId()),
                Core::ActionSystem::Actions::AddImagePayload{
                    .pos = {basePos.x + offset, basePos.y + offset, 0.f},
                    .name = fileName.empty() ? "Image" : fileName,
                    .width = decoded->width,
                    .height = decoded->height,
                    .rgba8 = std::move(decoded->rgba8),
                    .maintainAspectRatio = true,
                });
            const UUID imgId = res.valueOr(UUID::null);
            if (res && imgId != UUID::null) {
                addedIds.push_back(imgId);
            }
        }

        if (!addedIds.empty()) {
            actionSys->executeAction(
                "scene.select_entities",
                Core::ActionSystem::ActionExecCtx::forScene(
                    session,
                    activeScene->getSceneState().get(),
                    activeScene->getSceneId()),
                Core::ActionSystem::Actions::SelectEntitiesPayload{
                    .entityIds = std::move(addedIds),
                    .clearExisting = true,
                    .toggle = false,
                });
        }
    }

    void MainPageState::update() {
    }
} // namespace Bess::Pages
