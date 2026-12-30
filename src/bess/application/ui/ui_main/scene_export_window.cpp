#include "ui/ui_main/scene_export_window.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/scene_driver.h"
#include "bess_core/scene/schematic_scene.h"
#include "bess_wgpu/wgpu_texture.h"
#include "common/logger.h"
#include "imgui.h"
#include "simulation_engine.h"
#include "sub_systems/renderer_context.h"
#include "ui/icons/FontAwesomeIcons_Remapped.h"
#include "ui/ui_main/dialogs.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"
#include "ui/widgets/m_widgets.h"

#include "png.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>

namespace Bess::UI {
    namespace {
        namespace ECS = Core::Canvas::ECS;

        void
        convertReadbackToRgba(Core::Renderer::TextureReadbackResult &readback) {
            if (readback.format !=
                Core::Renderer::Renderer2DTargetFormat::BGRA8Unorm) {
                return;
            }

            for (size_t i = 0; i + 3 < readback.pixels.size(); i += 4) {
                std::swap(readback.pixels[i], readback.pixels[i + 2]);
            }
        }

        void renderSceneToTexture(
            const std::shared_ptr<Core::Canvas::ISceneBase> &scene,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
            const std::shared_ptr<Core::Renderer::ITexture> &targetTexture,
            const std::shared_ptr<Core::Renderer::ITexture> &pickingTexture,
            const std::shared_ptr<Camera> &camera,
            const std::shared_ptr<SimEngine::SimulationEngine> &simEngine) {
            BESS_ASSERT(scene,
                        "[SceneExportWindow] Scene must be valid for export");
            BESS_ASSERT(
                renderer,
                "[SceneExportWindow] Renderer must be valid for export");
            BESS_ASSERT(targetTexture,
                        "[SceneExportWindow] Export target must be valid");
            BESS_ASSERT(
                pickingTexture,
                "[SceneExportWindow] Picking target must be valid for "
                "export (renderer was initialized with picking support)");
            BESS_ASSERT(camera,
                        "[SceneExportWindow] Export camera must be valid");

            Core::Canvas::View2D view{
                .camera = camera,
                .renderer = renderer,
                .drawRenderTarget = targetTexture->getHandle(),
                .pickingRenderTarget = pickingTexture->getHandle(),
                .viewportCtx = nullptr,
                .simEngine = simEngine,
            };
            scene->draw(view);
        }

        std::shared_ptr<Core::SceneDriver> getSceneDriver() {
            auto &appCtx = GAppContext::getInstance();
            if (!appCtx.hasSubSystem<ProjectSession>()) {
                return nullptr;
            }
            auto session = appCtx.getSubSystem<ProjectSession>();
            return session && session->hasSubSystem<Core::SceneDriver>()
                       ? session->getSubSystem<Core::SceneDriver>()
                       : nullptr;
        }
    } // namespace

    SceneExportWindow::SceneExportWindow()
        : Panel("Scene Export Window"),
          defaultExportPath("Pictures") {
#ifdef _WIN32
        const char *homeEnv = std::getenv("USERPROFILE");
#else
        const char *homeEnv = std::getenv("HOME");
#endif
        const std::filesystem::path homeDir =
            (homeEnv && homeEnv[0] != '\0') ? std::filesystem::path(homeEnv)
                                            : std::filesystem::current_path();

        defaultExportPath /= "bess";
        exportPath = (homeDir / defaultExportPath).string();
        m_showInMenuBar = false;
        m_defaultDock = Dock::none;
    }

    void SceneExportWindow::onDraw() {
        const float buttonHeight = ImGui::GetFrameHeight();
        const float textHeight = ImGui::CalcTextSize("ajP").y;
        const float verticalOffset = (buttonHeight - textHeight) / 2.0f;
        refreshSelectedScene();
        const auto selectedScene = getSelectedScene();

        if (ImGui::BeginCombo("Scene",
                              selectedScene
                                  ? getSceneLabel(selectedScene).c_str()
                                  : "No Scene")) {
            if (const auto sceneDriver = getSceneDriver()) {
                for (const auto &scene : sceneDriver->getScenes()) {
                    if (!scene) {
                        continue;
                    }

                    const bool isSelected =
                        scene->getSceneId() == m_selectedSceneId;
                    const auto label = getSceneLabel(scene);
                    if (ImGui::Selectable(label.c_str(), isSelected)) {
                        m_selectedSceneId = scene->getSceneId();
                        sceneBounds = computeSceneBounds(scene);
                        imgSize = getSceneExportInfo(scene,
                                                     sceneBounds,
                                                     static_cast<float>(zoom))
                                      .imgSize;
                    }
                    if (isSelected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + verticalOffset);
        ImGui::Text("File Name");
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - verticalOffset);
        Widgets::TextBox("##File Name", fileName);
        ImGui::SameLine();
        ImGui::TextDisabled(".png");

        ImGui::Spacing();
        {
            Widgets::TextBox("##Export Path", exportPath);
            ImGui::SameLine();
            if (ImGui::SmallButton(
                    UI::Icons::FontAwesomeIcons::FA_FOLDER_OPEN)) {
                const auto sel = Dialogs::showSelectPathDialog("Path to save");
                if (!sel.empty())
                    exportPath = sel;
            }
        }

        ImGui::Spacing();
        if (ImGui::SliderInt("Scale", &zoom, 1, 4)) {
            if (selectedScene) {
                imgSize = getSceneExportInfo(selectedScene,
                                             sceneBounds,
                                             static_cast<float>(zoom))
                              .imgSize;
            }
        }

        ImGui::TextDisabled(
            "Image Size %lux%lu px.", (uint64_t)imgSize.x, (uint64_t)imgSize.y);

        ImGui::Spacing();
        ImGui::Checkbox("Schematic View", &m_exportSchematic);

        ImGui::Spacing();
        ImGui::Spacing();

        if (ImGui::Button("Start Export")) {
            if (!selectedScene) {
                BESS_ERROR("[SceneExportWindow] No scene selected for export");
                return;
            }

            sceneBounds = computeSceneBounds(selectedScene);
            auto info = getSceneExportInfo(
                selectedScene, sceneBounds, static_cast<float>(zoom));
            imgSize = info.imgSize;
            info.path = exportPath;
            info.path /= fileName + ".png";
            info.schematicMode = m_exportSchematic;
            exportScene(selectedScene, info);
        }
    }

    void SceneExportWindow::onShow() {
        std::error_code ec;
        const auto absPath = std::filesystem::absolute(exportPath, ec);
        if (!ec) {
            if (!std::filesystem::exists(absPath, ec)) {
                std::filesystem::create_directories(absPath, ec);
            }
            exportPath = absPath.string();
        }

        auto &appCtx = GAppContext::getInstance();
        const auto session = appCtx.hasSubSystem<ProjectSession>()
                                 ? appCtx.getSubSystem<ProjectSession>()
                                 : nullptr;
        const std::string docName = session ? session->doc().name() : "scene";

        const auto now = std::chrono::system_clock::now();
        const std::chrono::zoned_time localTime{std::chrono::current_zone(),
                                                now};

        fileName = std::format("{}_{:%Y-%m-%d_%H:%M:%S}", docName, localTime);

        if (const auto vp = UIMain::getTargetSceneViewportPanel()) {
            m_exportSchematic = vp->isSchematicMode();
        }

        refreshSelectedScene();
        if (const auto scene = getSelectedScene()) {
            sceneBounds = computeSceneBounds(scene);
            imgSize =
                getSceneExportInfo(scene, sceneBounds, static_cast<float>(zoom))
                    .imgSize;
        } else {
            sceneBounds = {};
            imgSize = {};
        }
    }

    void SceneExportWindow::onBeforeDraw() {
        ImGui::SetNextWindowSize(ImVec2(600, 400), ImGuiCond_FirstUseEver);
    }

    void SceneExportWindow::refreshSelectedScene() {
        const auto sceneDriver = getSceneDriver();
        if (!sceneDriver) {
            m_selectedSceneId = UUID::null;
            return;
        }
        if (m_selectedSceneId != UUID::null &&
            sceneDriver->getSceneWithId(m_selectedSceneId)) {
            return;
        }

        const auto activeScene = sceneDriver->getActiveScene();
        m_selectedSceneId =
            activeScene ? activeScene->getSceneId() : UUID::null;
    }

    std::shared_ptr<Core::Canvas::ISceneBase>
    SceneExportWindow::getSelectedScene() const {
        const auto sceneDriver = getSceneDriver();
        if (!sceneDriver || m_selectedSceneId == UUID::null) {
            return nullptr;
        }
        return sceneDriver->getSceneWithId(m_selectedSceneId);
    }

    std::string SceneExportWindow::getSceneLabel(
        const std::shared_ptr<Core::Canvas::ISceneBase> &scene) const {
        if (!scene) {
            return "No Scene";
        }

        if (scene->isRootScene()) {
            return "Root";
        }

        const auto sceneDriver = getSceneDriver();
        if (!sceneDriver) {
            return std::format("Scene {}",
                               static_cast<uint64_t>(scene->getSceneId()));
        }

        const auto pathIds =
            sceneDriver->getScenePathToRoot(scene->getSceneId());
        std::string breadcrumb;
        for (const UUID &id : pathIds) {
            const auto nodeScene = sceneDriver->getSceneWithId(id);
            if (!nodeScene || nodeScene->isRootScene()) {
                continue;
            }
            std::string part;
            if (const auto parentScene =
                    sceneDriver->getSceneWithId(nodeScene->getParentSceneId());
                parentScene && parentScene->getSceneState()) {
                const auto &pState = *parentScene->getSceneState();
                const entt::entity modEnt =
                    pState.findEntity(nodeScene->getModuleEntityId());
                if (modEnt != entt::null &&
                    pState.getRegistry().valid(modEnt)) {
                    if (const auto *lbl =
                            pState.getRegistry().try_get<ECS::Comps::Label>(
                                modEnt);
                        lbl && !lbl->text.empty()) {
                        part = lbl->text;
                    }
                }
            }
            if (part.empty()) {
                part = std::format("Scene {}", static_cast<uint64_t>(id));
            }
            if (!breadcrumb.empty()) {
                breadcrumb += " / ";
            }
            breadcrumb += part;
        }

        return breadcrumb.empty()
                   ? std::format("Scene {}",
                                 static_cast<uint64_t>(scene->getSceneId()))
                   : breadcrumb;
    }

    SceneBounds SceneExportWindow::computeSceneBounds(
        const std::shared_ptr<Core::Canvas::ISceneBase> &scene) {
        BESS_ASSERT(
            scene,
            "[SceneExportWindow] Scene must be valid while computing bounds");

        glm::vec2 min{std::numeric_limits<float>::max()};
        glm::vec2 max{std::numeric_limits<float>::lowest()};
        bool hasContent = false;

        auto expandPoint = [&](const glm::vec2 &pt) {
            min = glm::min(min, pt);
            max = glm::max(max, pt);
            hasContent = true;
        };

        if (const auto state = scene->getSceneState()) {
            const auto &reg = state->getRegistry();

            auto rootView = reg.view<ECS::Comps::Transform>(
                entt::exclude<ECS::Comps::Parent, ECS::Comps::ConnectionJoint>);
            for (const auto ent : rootView) {
                const auto &tf = rootView.get<ECS::Comps::Transform>(ent);
                const glm::vec2 center{tf.position.x, tf.position.y};
                const glm::vec2 half =
                    glm::abs(glm::vec2(tf.scale.x, tf.scale.y)) * 0.5f;
                expandPoint(center - half);
                expandPoint(center + half);
            }

            auto routeView = reg.view<ECS::Comps::ConnectionRouteCache>();
            for (const auto ent : routeView) {
                const auto &cache =
                    routeView.get<ECS::Comps::ConnectionRouteCache>(ent);
                for (const auto &pt : cache.points) {
                    expandPoint(pt);
                }
            }
        }

        if (!hasContent) {
            return {{-400.f, -300.f}, {400.f, 300.f}};
        }

        constexpr float exportMargin = 64.f;
        return {min - glm::vec2(exportMargin), max + glm::vec2(exportMargin)};
    }

    SceneExportInfo SceneExportWindow::getSceneExportInfo(
        const std::shared_ptr<Core::Canvas::ISceneBase> &scene,
        const SceneBounds &bounds,
        float zoom) {
        BESS_ASSERT(scene,
                    "[SceneExportWindow] Scene must be valid while "
                    "preparing export info");

        constexpr glm::vec2 tileSize{1024.f, 1024.f};
        auto camera = std::make_shared<Camera>(tileSize.x, tileSize.y);
        camera->setPos(bounds.min);
        camera->setZoom(std::max(0.25f, zoom));
        const glm::vec2 snapSize = glm::max(camera->getSpan(), glm::vec2(1.f));

        const glm::vec2 dist =
            glm::max(bounds.max - bounds.min, glm::vec2(1.f));
        const glm::ivec2 snaps{
            std::max(1, static_cast<int>(std::ceil(dist.x / snapSize.x))),
            std::max(1, static_cast<int>(std::ceil(dist.y / snapSize.y))),
        };
        const glm::vec2 totalSpan = glm::vec2(snaps) * snapSize;
        const glm::vec2 center = (bounds.min + bounds.max) * 0.5f;
        const glm::vec2 min = center - (totalSpan * 0.5f);
        const glm::vec2 max = center + (totalSpan * 0.5f);

        SceneExportInfo info;
        info.sceneBounds = {min, max};
        info.snapsInfo = {.count = snaps, .span = snapSize, .size = tileSize};
        info.imgSize = {snaps.x * static_cast<int>(tileSize.x),
                        snaps.y * static_cast<int>(tileSize.y)};
        info.scale = std::max(0.25f, zoom);
        info.sceneId = scene->getSceneId();

        return info;
    }

    void SceneExportWindow::exportScene(
        const std::shared_ptr<Core::Canvas::ISceneBase> &scene,
        const SceneExportInfo &info) {
        BESS_ASSERT(scene,
                    "[SceneExportWindow] Scene must be valid while exporting");

        const auto &size = info.snapsInfo.size;
        const auto &sceneBounds = info.sceneBounds;
        const auto &min = sceneBounds.min;

        const auto &snapSpan = info.snapsInfo.span;
        const glm::ivec2 &snaps = info.snapsInfo.count;
        const int finalWidth = info.imgSize.x;
        const int finalHeight = info.imgSize.y;

        BESS_INFO("[ExportSceneView] Snaps = {}, {} with size per snap {}, {}",
                  snaps.x,
                  snaps.y,
                  size.x,
                  size.y);
        BESS_INFO("[ExportSceneView] Generating image of size {}x{}",
                  finalWidth,
                  finalHeight);

        const auto &path = info.path;
        if (!path.parent_path().empty()) {
            std::error_code ec;
            if (!std::filesystem::exists(path.parent_path(), ec)) {
                std::filesystem::create_directories(path.parent_path(), ec);
                if (ec) {
                    BESS_ERROR("[ExportSceneView] Failed to create directory "
                               "{}: {}",
                               path.parent_path().string(),
                               ec.message());
                    return;
                }
            }
        }

        std::ofstream imgFile = std::ofstream(path, std::ios::binary);
        if (!imgFile.is_open()) {
            BESS_ERROR("[ExportSceneView] Failed to open file for writing: {}",
                       path.string());
            return;
        }

        png_structp pngPtr =
            png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
        if (!pngPtr) {
            BESS_ERROR("[ExportSceneView] png_create_write_struct failed.");
            return;
        }

        png_infop pngInfoPtr = png_create_info_struct(pngPtr);
        if (!pngInfoPtr) {
            BESS_ERROR("[ExportSceneView] png_create_info_struct failed.");
            png_destroy_write_struct(&pngPtr, NULL);
            return;
        }

        if (setjmp(png_jmpbuf(pngPtr))) {
            BESS_ERROR("[ExportSceneView] Error during png creation.");
            png_destroy_write_struct(&pngPtr, &pngInfoPtr);
            return;
        }

        png_set_write_fn(
            pngPtr,
            &imgFile,
            [](const png_structp png_ptr,
               const png_bytep data,
               const png_size_t length) {
                auto &stream =
                    *static_cast<std::ostream *>(png_get_io_ptr(png_ptr));
                stream.write(reinterpret_cast<const char *>(data), length);
            },
            [](const png_structp png_ptr) {
                auto &stream =
                    *static_cast<std::ostream *>(png_get_io_ptr(png_ptr));
                stream.flush();
            });

        png_set_IHDR(pngPtr,
                     pngInfoPtr,
                     finalWidth,
                     finalHeight,
                     8,
                     PNG_COLOR_TYPE_RGBA,
                     PNG_INTERLACE_NONE,
                     PNG_COMPRESSION_TYPE_DEFAULT,
                     PNG_FILTER_TYPE_DEFAULT);

        png_write_info(pngPtr, pngInfoPtr);

        std::vector<unsigned char> imgRowBuffer(finalWidth * 4);
        const size_t snapRowSize = static_cast<size_t>(size.x) * 4u;
        auto &appCtx = Bess::GAppContext::getInstance();
        const auto renderer =
            appCtx.getSubSystem<RendererContext>()->getRenderer();
        if (!renderer) {
            BESS_ERROR("[ExportSceneView] Renderer is not initialized");
            png_destroy_write_struct(&pngPtr, &pngInfoPtr);
            return;
        }

        std::shared_ptr<SimEngine::SimulationEngine> simEngine;
        if (appCtx.hasSubSystem<ProjectSession>()) {
            if (auto session = appCtx.getSubSystem<ProjectSession>()) {
                simEngine =
                    session->getSubSystem<SimEngine::SimulationEngine>();
            }
        }

        auto renderTarget = std::make_shared<Wgpu::WgpuTexture>(
            Core::Renderer::TextureCreateInfo{});
        renderTarget->setSize(size);
        renderTarget->init();

        auto pickingTarget = std::make_shared<Wgpu::WgpuTexture>(
            Core::Renderer::TextureCreateInfo{
                .format = Core::Renderer::Renderer2DTargetFormat::RG32Uint});
        pickingTarget->setSize(size);
        pickingTarget->init();

        auto camera = std::make_shared<Camera>(size.x, size.y);
        auto pos = min + snapSpan / 2.f;
        camera->setPos(pos);
        camera->setZoom(info.scale);

        std::shared_ptr<Core::Canvas::ISceneBase> renderScene = scene;
        std::shared_ptr<Core::Canvas::SchematicScene> tempSchematic;
        if (info.schematicMode) {
            tempSchematic = std::make_shared<Core::Canvas::SchematicScene>();
            tempSchematic->setSceneState(scene->getSceneState());
            tempSchematic->setSceneId(scene->getSceneId());
            tempSchematic->init();
            renderScene = tempSchematic;
        }

        for (int i = 0; i < snaps.y; i++) {
            pos.x = min.x + (snapSpan.x / 2.f);
            std::vector<std::vector<unsigned char>> snapsData;
            snapsData.reserve(snaps.x);
            for (int j = 0; j < snaps.x; j++) {
                camera->setPos(pos);
                renderSceneToTexture(renderScene,
                                     renderer,
                                     renderTarget,
                                     pickingTarget,
                                     camera,
                                     simEngine);

                auto snapPixels =
                    renderer->readTexture(renderTarget->getHandle(),
                                          0,
                                          0,
                                          static_cast<uint32_t>(size.x),
                                          static_cast<uint32_t>(size.y));
                convertReadbackToRgba(snapPixels);
                if (snapPixels.empty()) {
                    BESS_ERROR("[ExportSceneView] Failed to read export snap");
                    if (tempSchematic) {
                        tempSchematic->destroy();
                    }
                    renderTarget->destroy();
                    pickingTarget->destroy();
                    png_destroy_write_struct(&pngPtr, &pngInfoPtr);
                    return;
                }
                snapsData.emplace_back(std::move(snapPixels.pixels));

                pos.x += snapSpan.x;
            }

            for (int imgRow = 0; imgRow < static_cast<int>(size.y); imgRow++) {
                for (int j = 0; j < snaps.x; j++) {
                    const auto &snapData = snapsData[j];
                    const unsigned char *srcPtr =
                        snapData.data() + imgRow * snapRowSize;
                    unsigned char *destPtr =
                        imgRowBuffer.data() + j * snapRowSize;
                    memcpy(destPtr, srcPtr, snapRowSize);
                }
                png_write_row(pngPtr, imgRowBuffer.data());
            }
            pos.y += snapSpan.y;
        }

        if (tempSchematic) {
            tempSchematic->destroy();
        }
        renderTarget->destroy();
        pickingTarget->destroy();

        png_write_end(pngPtr, NULL);
        png_destroy_write_struct(&pngPtr, &pngInfoPtr);

        BESS_INFO("[ExportSceneView] Successfully saved file to {}",
                  path.string());
    }
} // namespace Bess::UI
