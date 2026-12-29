#include "pages/main_page/main_page_state.h"

#include "bess_core/g_app_context.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene_driver.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/layout_ops.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bverilog/sim_engine_importer.h"
#include "common/bess_uuid.h"
#include "common/events.h"
#include "common/logger.h"
#include "event_dispatcher.h"
#include "pages/main_page/main_page.h"
#include "pages/main_page/scene_components/image_scene_component.h"
#include "pages/main_page/scene_components/scene_comp_types.h"
#include "pages/main_page/scene_components/sim_scene_component.h"
#include "pages/main_page/scene_components/slot_probe_scene_component.h"
#include "pages/main_page/scene_components/slot_scene_component.h"
#include "pages/main_page/verilog_scene_import.h"
#include "bess_core/project_session/project_session.h"
#include "simulation_engine.h"
#include "stb_image.h"
#include "ui/project_api.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace Bess::Pages {
    namespace {
        ProjectSession &sess() {
            return *GAppContext::getInstance().getSubSystem<ProjectSession>();
        }

        std::string fallbackSlotName(size_t index, bool isInput) {
            const char base = isInput ? 'A' : 'a';
            return {static_cast<char>(base + (index % 26))};
        }

        std::pair<std::shared_ptr<Canvas::Scene>,
                  std::shared_ptr<Canvas::SimulationSceneComponent>>
        findSimComp(UUID simId) {
            for (const auto &scene : sess().scenes().getScenes()) {
                if (!scene) {
                    continue;
                }
                for (const auto &[_, comp] :
                     scene->getState().getAllComponents()) {
                    const auto sim = std::dynamic_pointer_cast<
                        Canvas::SimulationSceneComponent>(comp);
                    if (sim && sim->getSimEngineId() == simId) {
                        return {scene, sim};
                    }
                }
            }
            return {};
        }

        void syncSceneComponentSlots(
            Canvas::SceneState &sceneState,
            const std::shared_ptr<Canvas::SimulationSceneComponent> &comp,
            const SimEngine::PortDescriptor &portDescriptor,
            bool isInput) {
            if (!comp) {
                return;
            }

            const auto &slotIds =
                isInput ? comp->getInputSlots() : comp->getOutputSlots();
            const auto direction = isInput ? SimEngine::PortDirection::input
                                           : SimEngine::PortDirection::output;
            const auto portCount = portDescriptor.portCount();
            const auto resizeKind = portDescriptor.resizePortSpec().signalKind;

            std::vector<UUID> realSlots;
            realSlots.reserve(slotIds.size());
            UUID resizeSlotId = UUID::null;

            for (const auto &slotId : slotIds) {
                const auto slot =
                    sceneState.getComponentByUuid<Canvas::SlotSceneComponent>(
                        slotId);
                if (!slot) {
                    continue;
                }

                if (slot->isResizeSlot()) {
                    resizeSlotId = slotId;
                    continue;
                }

                realSlots.push_back(slotId);
            }

            while (realSlots.size() > portCount) {
                const auto slotId = realSlots.back();
                realSlots.pop_back();
                comp->removeChildComponent(slotId);
                sceneState.removeComponent(slotId, UUID::master);
            }

            while (realSlots.size() < portCount) {
                auto newSlot = std::make_shared<Canvas::SlotSceneComponent>();
                newSlot->setPortDirection(direction);
                newSlot->setSignalKind(
                    portDescriptor.signalKindAt(realSlots.size()));
                newSlot->setResizeTrigger(false);
                sceneState.addComponent<Canvas::SlotSceneComponent>(newSlot);
                sceneState.attachChild(
                    comp->getUuid(), newSlot->getUuid(), false);
                realSlots.push_back(newSlot->getUuid());
            }

            if (portDescriptor.isResizeable) {
                if (resizeSlotId == UUID::null) {
                    auto resizeSlot =
                        std::make_shared<Canvas::SlotSceneComponent>();
                    resizeSlot->setPortDirection(direction);
                    resizeSlot->setSignalKind(resizeKind);
                    resizeSlot->setResizeTrigger(true);
                    resizeSlot->setIndex(-1);
                    sceneState.addComponent<Canvas::SlotSceneComponent>(
                        resizeSlot);
                    sceneState.attachChild(
                        comp->getUuid(), resizeSlot->getUuid(), false);
                    resizeSlotId = resizeSlot->getUuid();
                }
            } else if (resizeSlotId != UUID::null) {
                comp->removeChildComponent(resizeSlotId);
                sceneState.removeComponent(resizeSlotId, UUID::master);
                resizeSlotId = UUID::null;
            }

            std::vector<UUID> nextSlotIds;
            nextSlotIds.reserve(realSlots.size() +
                                (resizeSlotId != UUID::null ? 1 : 0));
            nextSlotIds.insert(
                nextSlotIds.end(), realSlots.begin(), realSlots.end());
            if (resizeSlotId != UUID::null) {
                nextSlotIds.push_back(resizeSlotId);
            }

            if (isInput) {
                comp->setInputSlots(nextSlotIds);
            } else {
                comp->setOutputSlots(nextSlotIds);
            }

            for (size_t i = 0; i < realSlots.size(); ++i) {
                const auto slot =
                    sceneState.getComponentByUuid<Canvas::SlotSceneComponent>(
                        realSlots[i]);
                if (!slot) {
                    continue;
                }

                slot->setPortDirection(direction);
                slot->setSignalKind(portDescriptor.signalKindAt(i));
                slot->setResizeTrigger(false);
                slot->setIndex(static_cast<int>(i));
                const auto name = portDescriptor.nameAt(i);
                if (!name.empty()) {
                    slot->setName(name);
                } else {
                    slot->setName(fallbackSlotName(i, isInput));
                }
            }

            if (resizeSlotId != UUID::null) {
                const auto resizeSlot =
                    sceneState.getComponentByUuid<Canvas::SlotSceneComponent>(
                        resizeSlotId);
                if (resizeSlot) {
                    resizeSlot->setPortDirection(direction);
                    resizeSlot->setSignalKind(resizeKind);
                    resizeSlot->setResizeTrigger(true);
                    resizeSlot->setIndex(-1);
                    resizeSlot->setName("");
                }
            }

            comp->setScaleDirty();
            comp->setSchematicScaleDirty();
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

        struct FileDropContext {
            ProjectTx *tx = nullptr;
            UUID scene = UUID::null;
            glm::vec2 basePos{0.f};
            std::vector<UUID> addedComponentIds;
            Status status;

            void addComponent(
                const std::shared_ptr<Canvas::SceneComponent> &component) {
                if (!tx || !status || component == nullptr) {
                    return;
                }

                const auto offset =
                    static_cast<float>(addedComponentIds.size()) * 24.f;
                component->setPosition(
                    {basePos.x + offset, basePos.y + offset, 0.f});
                status = tx->addComp(component, {}, scene);
                if (!status) {
                    return;
                }
                addedComponentIds.push_back(component->getUuid());
            }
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

        glm::vec2 initialImageSceneScale(uint32_t width, uint32_t height) {
            constexpr float maxInitialSide = 360.f;
            glm::vec2 scale{static_cast<float>(width),
                            static_cast<float>(height)};
            const float largestSide = std::max(scale.x, scale.y);
            if (largestSide > maxInitialSide) {
                scale *= maxInitialSide / largestSide;
            }
            scale.x = std::max(16.f, scale.x);
            scale.y = std::max(16.f, scale.y);
            return scale;
        }

        bool handleDroppedImageFile(const std::string &path,
                                    FileDropContext &ctx) {
            if (!isSupportedImageFile(path)) {
                return false;
            }

            auto decodedImage = decodeImageFile(path);
            if (!decodedImage.has_value()) {
                return true;
            }

            auto imageComponent =
                std::make_shared<Canvas::ImageSceneComponent>();
            const auto fileName =
                std::filesystem::path(path).filename().string();
            imageComponent->setName(fileName.empty() ? "Image" : fileName);
            imageComponent->setImageWidth(decodedImage->width);
            imageComponent->setImageHeight(decodedImage->height);
            imageComponent->setData(std::move(decodedImage->rgba8));
            imageComponent->setMaintainAspectRatio(true);
            imageComponent->setScale(initialImageSceneScale(
                decodedImage->width, decodedImage->height));
            ctx.addComponent(imageComponent);
            return true;
        }

        bool handleDroppedFile(const std::string &path, FileDropContext &ctx) {
            using DropHandler =
                bool (*)(const std::string &, FileDropContext &);
            static constexpr std::array<DropHandler, 1> handlers{
                handleDroppedImageFile,
            };

            for (const auto handler : handlers) {
                if (handler(path, ctx)) {
                    return true;
                }
            }

            return false;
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

        if (auto activeV2 = projectCtx->scenesV2().getActiveScene();
            activeV2 && activeV2->getSceneState()) {
            auto &v2State = *activeV2->getSceneState();
            const auto &v2Reg = v2State.getRegistry();
            auto simView =
                v2Reg.view<Core::Canvas::ECS::Comps::SimEngineHandle,
                           Core::Canvas::ECS::Comps::Transform,
                           Core::Canvas::ECS::Comps::Id>(
                    entt::exclude<Core::Canvas::ECS::Comps::Parent>);
            const bool v2HasSimNodes = simView.begin() != simView.end();

            const auto v1Active = projectCtx->scenes().getActiveScene();
            const bool v1HasComps =
                v1Active && !v1Active->getState().getAllComponents().empty();

            if (v2HasSimNodes || !v1HasComps) {
                Core::Canvas::LayoutV2::HierarchicalLayoutResult v2Res;
                if (appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()) {
                    auto actionSys =
                        appCtx
                            .getSubSystem<Core::ActionSystem::ActionSubSystem>();
                    const auto execCtx =
                        Core::ActionSystem::ActionExecCtx::forScene(
                            projectCtx, &v2State, activeV2->getSceneId());
                    const auto actionRes =
                        actionSys->executeAction("scene.auto_layout", execCtx);
                    if (actionRes.ok) {
                        v2Res = actionRes.valueOr(v2Res);
                    }
                } else if (auto txn =
                               projectCtx->getSubSystem<ProjectTxV2>()) {
                    auto txnScope = txn->beginScope(activeV2->getSceneId());
                    v2Res = Core::Canvas::LayoutV2::applyHierarchicalLayout(
                        v2State, projectCtx->sim(), &txnScope.ctx());
                    if (v2Res.applied &&
                        !txnScope.ctx().currentChanges.empty()) {
                        txnScope.commit();
                    }
                } else {
                    v2Res = Core::Canvas::LayoutV2::applyHierarchicalLayout(
                        v2State, projectCtx->sim(), nullptr);
                }

                result.laidOutNodes = v2Res.laidOutNodes;
                result.uniqueEdges = v2Res.uniqueEdges;
                result.applied = v2Res.applied;
                return result;
            }
        }

        const auto activeScene = sess().scenes().getActiveScene();
        if (!activeScene) {
            return result;
        }

        auto &state = activeScene->getState();
        std::unordered_map<UUID, glm::vec3> before;
        before.reserve(state.getAllComponents().size());
        for (const auto &[id, comp] : state.getAllComponents()) {
            if (comp) {
                before.emplace(id, comp->getTransform().position);
            }
        }

        result = applyHierarchicalSceneLayout(*activeScene, projectCtx->sim());
        if (!result.applied) {
            return result;
        }

        auto tx = projectCtx->tx("Apply hierarchical layout");
        for (const auto &[id, pos] : before) {
            const auto comp = state.getComponentByUuid(id);
            if (!comp || comp->getTransform().position == pos) {
                continue;
            }
            const auto status = tx.trackMove(id,
                                             pos,
                                             comp->getTransform().position,
                                             activeScene->getSceneId());
            if (!status) {
                tx.cancel();
                for (const auto &[restoreId, restorePos] : before) {
                    if (const auto restore =
                            state.getComponentByUuid(restoreId)) {
                        restore->setPosition(restorePos);
                    }
                }
                result.applied = false;
                BESS_WARN("Could not prepare layout transaction: {}",
                          status.msg());
                return result;
            }
        }

        if (tx.isEmpty()) {
            tx.cancel();
            return result;
        }
        const auto commit = tx.commit();
        if (!commit) {
            for (const auto &[id, pos] : before) {
                if (const auto comp = state.getComponentByUuid(id)) {
                    comp->setPosition(pos);
                }
            }
            result.applied = false;
            BESS_WARN("Could not record layout transaction: {}",
                      commit.status.msg());
        }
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
        dispatcher->sink<Canvas::Events::EntityMovedEvent>()
            .connect<&MainPageState::onEntityMoved>(this);
        dispatcher->sink<SimEngine::Events::CompDefOutputsResizedEvent>()
            .connect<&MainPageState::onCompDefOutputsResized>(this);
        dispatcher->sink<SimEngine::Events::CompDefInputsResizedEvent>()
            .connect<&MainPageState::onCompDefInputsResized>(this);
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
        auto driverV2 =
            session && session->hasSubSystem<Core::SceneDriverV2>()
                ? session->getSubSystem<Core::SceneDriverV2>()
                : nullptr;
        auto activeSceneV2 = driverV2 ? driverV2->getActiveScene() : nullptr;

        if (actionSys && activeSceneV2 && activeSceneV2->getSceneState()) {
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
                        activeSceneV2->getSceneState().get(),
                        activeSceneV2->getSceneId()),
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
                        activeSceneV2->getSceneState().get(),
                        activeSceneV2->getSceneId()),
                    Core::ActionSystem::Actions::SelectEntitiesPayload{
                        .entityIds = std::move(addedIds),
                        .clearExisting = true,
                        .toggle = false,
                    });
            }
            return;
        }

        auto activeScene = sess().scenes().getActiveScene();
        if (!activeScene) {
            BESS_ERROR("No active scene available for dropped files");
            return;
        }

        auto &sceneState = activeScene->getState();
        auto tx = sess().tx("Add dropped files");
        FileDropContext dropCtx{
            .tx = &tx,
            .scene = activeScene->getSceneId(),
            .basePos = sceneState.getMousePos(),
        };
        size_t handledCount = 0;

        for (const auto &filePath : event.payload->paths) {
            if (handleDroppedFile(filePath, dropCtx)) {
                ++handledCount;
                continue;
            }

            BESS_DEBUG("[MainPageState] Ignored dropped file with unsupported "
                       "type: {}",
                       filePath);
        }

        if (handledCount == 0) {
            BESS_DEBUG("[MainPageState] No supported files found in drop");
        }

        if (!dropCtx.status) {
            tx.cancel();
            BESS_ERROR("Could not add dropped files: {}", dropCtx.status.msg());
            return;
        }
        if (dropCtx.addedComponentIds.empty()) {
            tx.cancel();
            return;
        }

        const auto result = tx.commit();
        if (!result) {
            BESS_ERROR("Could not add dropped files: {}", result.status.msg());
            return;
        }

        sceneState.clearSelectedComponents();
        for (const auto &componentId : dropCtx.addedComponentIds) {
            sceneState.addSelectedComponent(componentId);
        }
    }

    void
    MainPageState::onEntityMoved(const Canvas::Events::EntityMovedEvent &e) {
        if (!e.state || e.oldPos == e.newPos) {
            return;
        }
        auto entity = e.state->getComponentByUuid(e.entityUuid);
        if (!entity) {
            return;
        }

        const auto result = sess().trackMove(e.entityUuid,
                                             e.oldPos,
                                             e.newPos,
                                             e.state->getSceneId(),
                                             e.schematic);
        if (!result) {
            BESS_WARN("Could not track component move: {}",
                      result.status.msg());
        }
    }

    void MainPageState::update() {
        m_releasedKeysFrame.clear();
        m_pressedKeysFrame.clear();
    }

    void MainPageState::onCompDefOutputsResized(
        const SimEngine::Events::CompDefOutputsResizedEvent &e) {
        const auto [scene, comp] = findSimComp(e.componentId);
        if (!scene || !comp) {
            BESS_WARN("Ignoring CompDefOutputsResizedEvent for unknown "
                      "componentId: {}",
                      (uint64_t)e.componentId);
            return;
        }

        auto &sceneState = scene->getState();

        auto &appCtx = Bess::GAppContext::getInstance();
        auto projectCtx = appCtx.getSubSystem<Bess::ProjectSession>();
        const auto &def =
            projectCtx->sim().getComponentDefinition(e.componentId);
        if (!def) {
            return;
        }

        syncSceneComponentSlots(
            sceneState, comp, def->getOutputPortDescriptor(), false);
    }

    void MainPageState::onCompDefInputsResized(
        const SimEngine::Events::CompDefInputsResizedEvent &e) {
        const auto [scene, comp] = findSimComp(e.componentId);
        if (!scene || !comp) {
            BESS_WARN("Ignoring CompDefInputsResizedEvent for unknown "
                      "componentId: {}",
                      (uint64_t)e.componentId);
            return;
        }

        auto &sceneState = scene->getState();

        auto &appCtx = Bess::GAppContext::getInstance();
        auto projectCtx = appCtx.getSubSystem<Bess::ProjectSession>();
        const auto &def =
            projectCtx->sim().getComponentDefinition(e.componentId);
        if (!def) {
            return;
        }

        syncSceneComponentSlots(
            sceneState, comp, def->getInputPortDescriptor(), true);
    }

    void
    MainPageState::updateNets(const std::shared_ptr<Canvas::Scene> &scene) {
        auto &simEngine = UI::Proj::sim();

        if (!simEngine.isNetUpdated())
            return;

        auto &sceneState = scene->getState();

        std::unordered_map<UUID,
                           std::shared_ptr<Canvas::SimulationSceneComponent>>
            simIdToComp;

        for (const auto &[compId, comp] : sceneState.getAllComponents()) {
            if (comp->getType() == Canvas::SceneComponentType::group ||
                comp->getType() == Canvas::SceneComponentType::simulation) {
                const auto simComp =
                    comp->cast<Canvas::SimulationSceneComponent>();
                simIdToComp[simComp->getSimEngineId()] = simComp;
            }
        }

        const auto &nets = simEngine.getNetsMap();
        for (const auto &[netId, net] : nets) {
            for (const auto &simId : net.getComponents()) {
                if (simIdToComp.contains(simId)) {
                    const auto &comp = simIdToComp[simId];
                    comp->setNetId(netId);
                }
            }
        }
    }
} // namespace Bess::Pages
