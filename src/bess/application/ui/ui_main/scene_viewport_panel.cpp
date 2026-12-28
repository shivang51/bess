#include "scene_viewport_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene/scene_draw_context.h"
#include "bess_core/scene_driver.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bess_wgpu/wgpu_texture.h"
#include "common/bess_uuid.h"
#include "common/helpers.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "pages/main_page/module_edit.h"
#include "pages/main_page/scene_components/sim_scene_component.h"
#include "sub_systems/renderer_context.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/icons/FontAwesomeIcons_Remapped.h"
#include "ui/project_api.h"
#include "ui/ui_main/component_explorer.h"
#include "ui/ui_main/ui_main.h"
#include "ui/ui_panel.h"
#include <limits>

namespace Bess::UI {
    SceneViewportPanel::SceneViewportPanel(const std::string &viewportName)
        : Panel(viewportName),
          m_viewportName(viewportName) {
        static size_t viewportCounter = 0;
        m_viewportCtx = std::make_shared<Core::Viewport::ViewportContext>();
        m_viewportCtx->viewportId = viewportCounter++;
    }

    void SceneViewportPanel::init() {
        m_defaultDock = Dock::top;
        m_showInMenuBar = false;
        m_visible = true;

        m_sceneTexture = std::make_shared<Wgpu::WgpuTexture>(
            Core::Renderer::TextureCreateInfo{});
        m_sceneTexture->setSize({800.f, 600.f});
        m_sceneTexture->init();

        m_pickingTexture = std::make_shared<Wgpu::WgpuTexture>(
            Core::Renderer::TextureCreateInfo{
                .format = Core::Renderer::Renderer2DTargetFormat::RG32Uint});
        m_pickingTexture->setSize({800.f, 600.f});
        m_pickingTexture->init();

        m_camera = std::make_shared<Camera>(800.f, 600.f);

        m_flags |=
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        m_client.init();

        auto ctx = GAppContext::getInstance().getSubSystem<ProjectSession>();
        auto driver = ctx->getSubSystem<Core::SceneDriverV2>();
        auto activeV2 = driver ? driver->getActiveScene() : nullptr;
        if (!activeV2) {
            activeV2 = std::make_shared<Core::Canvas::ComponentsScene>();
            activeV2->init();
            if (driver) {
                driver->registerScene(activeV2);
                driver->setRootSceneId(activeV2->getSceneId());
                driver->setActiveSceneId(activeV2->getSceneId());
            }
        }
        setAttachedSceneV2(activeV2);
    }

    void SceneViewportPanel::onSceneV2Attached() {
        if (m_attachedSceneV2) {
            m_client.attachScene(m_attachedSceneV2);
        }
    }

    void SceneViewportPanel::update(TimeMs ts) {
        if (!m_wasRendered)
            return;

        auto session = GAppContext::getInstance()
                           .getSubSystem<Bess::ProjectSession>();
        auto sceneDriver = session->getSubSystem<SceneDriver>();
        auto driverV2 = session->getSubSystem<Core::SceneDriverV2>();
        if (driverV2) {
            const auto activeV2 = driverV2->getActiveScene();
            if (activeV2 && m_attachedSceneV2 != activeV2) {
                setAttachedSceneV2(activeV2);
                m_viewportCtx->inputCtx.pickingId = PickingId::invalid();
                m_viewportCtx->connDrawCtx.reset();
                m_viewportCtx->drawMode = Core::Viewport::ViewportDrawMode::none;
                m_viewportCtx->selBoxCtx.draw = false;
                m_viewportCtx->selBoxCtx.queueSelInNextFrame = false;
            }
        }
        const auto activeScene = sceneDriver->getActiveScene();
        if (!m_attachedScene ||
            sceneDriver->getSceneWithId(m_attachedScene->getSceneId()) !=
                m_attachedScene) {
            setAttachedScene(activeScene);
        }

        if (!m_camera) {
            m_camera =
                std::make_shared<Camera>(m_viewportCtx->transform.size.x,
                                         m_viewportCtx->transform.size.y);
        }

        if (m_viewportCtx->updateSceneId != UUID::null) {
            setAttachedScene(
                sceneDriver->getSceneWithId(m_viewportCtx->updateSceneId));
            m_viewportCtx->updateSceneId = UUID::null;
        }

        if (!m_attachedScene) {
            setAttachedScene(activeScene);
        }

        if (!m_attachedScene) {
            return;
        }

        if (m_isResized) {
            m_camera->resize(m_viewportCtx->transform.size.x,
                             m_viewportCtx->transform.size.y);
            if (m_sceneTexture) {
                m_sceneTexture->setSize(m_viewportCtx->transform.size);
                m_sceneTexture->destroy();
                m_sceneTexture->init();
            }
            if (m_pickingTexture) {
                m_pickingTexture->setSize(m_viewportCtx->transform.size);
                m_pickingTexture->destroy();
                m_pickingTexture->init();
            }
            m_pendingSelectionReadback.clear();
            m_isResized = false;
        }

        m_camera->update(ts);
        m_viewportCtx->isFocused = m_isViewportHovered;

        if (m_viewportCtx->isFocused && m_attachedScene &&
            m_attachedScene != sceneDriver->getActiveScene()) {
            sceneDriver->setActiveScene(m_attachedScene->getSceneId());
            m_viewportCtx->inputCtx.pickingId = PickingId::invalid();
        }

        Canvas::ViewportUpdateContext ctx{
            .isFocused = m_isViewportHovered && m_wasRendered && !m_isResized,
            .camera = m_camera,
            .viewportCtx = m_viewportCtx,
            .renderer = GAppContext::getInstance()
                            .getSubSystem<RendererContext>()
                            ->getRenderer(),
            .pickingTexture =
                m_pickingTexture ? m_pickingTexture->getHandle() : 0,
        };

        if (!sceneDriver->getIsPaused()) {
            const auto &mousePos = m_viewportCtx->inputCtx.mousePos;
            const auto &viewportSize = m_viewportCtx->transform.size;
            const bool mouseInside = mousePos.x >= 0.f && mousePos.y >= 0.f &&
                                     mousePos.x < viewportSize.x &&
                                     mousePos.y < viewportSize.y;

            bool requestedReadback = false;
            if (m_viewportCtx->selBoxCtx.queueSelInNextFrame && m_ownsPointer &&
                mouseInside && m_pickingTexture && ctx.renderer) {

                const uint32_t width =
                    viewportSize.x > 1.f ? static_cast<uint32_t>(viewportSize.x)
                                         : 1u;
                const uint32_t height =
                    viewportSize.y > 1.f ? static_cast<uint32_t>(viewportSize.y)
                                         : 1u;

                const auto &selCtx = m_viewportCtx->selBoxCtx;
                const float minX = std::min(selCtx.start.x, selCtx.end.x);
                const float minY = std::min(selCtx.start.y, selCtx.end.y);
                const float maxX = std::max(selCtx.start.x, selCtx.end.x);
                const float maxY = std::max(selCtx.start.y, selCtx.end.y);

                const auto x0 = static_cast<uint32_t>(std::clamp(
                    std::floor(minX), 0.f, static_cast<float>(width - 1u)));
                const auto y0 = static_cast<uint32_t>(std::clamp(
                    std::floor(minY), 0.f, static_cast<float>(height - 1u)));
                const auto x1 = static_cast<uint32_t>(
                    std::clamp(std::ceil(maxX),
                               static_cast<float>(x0 + 1u),
                               static_cast<float>(width)));
                const auto y1 = static_cast<uint32_t>(
                    std::clamp(std::ceil(maxY),
                               static_cast<float>(y0 + 1u),
                               static_cast<float>(height)));

                Core::Renderer::TextureReadbackRegion readbackRegion{
                    .texture = m_pickingTexture->getHandle(),
                    .x = x0,
                    .y = y0,
                    .width = x1 - x0,
                    .height = y1 - y0};

                ctx.renderer->requestPickingIds(readbackRegion);
                requestedReadback = true;
                m_viewportCtx->selBoxCtx.queueSelInNextFrame = false;
            }

            m_client.update(ts, ctx);

            if (!requestedReadback && m_ownsPointer && mouseInside &&
                m_pickingTexture && ctx.renderer) {
                ctx.renderer->requestPickingId(
                    m_pickingTexture->getHandle(),
                    static_cast<uint32_t>(mousePos.x),
                    static_cast<uint32_t>(mousePos.y));
            } else if (!m_ownsPointer) {
                m_viewportCtx->inputCtx.pickingId = PickingId::invalid();
                m_viewportCtx->selBoxCtx.queueSelInNextFrame = false;
            }
        }

        if (m_nextSceneId != UUID::null) {
            auto scene = GAppContext::getInstance()
                             .getSubSystem<Bess::ProjectSession>()
                             ->getSubSystem<SceneDriver>()
                             ->setActiveScene(m_nextSceneId);
            setAttachedScene(scene);
            m_nextSceneId = UUID::null;
        }
    }

    void SceneViewportPanel::destroy() {
        if (m_gridShader != 0) {
            const auto renderer = GAppContext::getInstance()
                                      .getSubSystem<RendererContext>()
                                      ->getRenderer();
            if (renderer != nullptr) {
                if (m_gridShader != 0) {
                    renderer->destroyCustomQuadShader(m_gridShader);
                }
            }
            m_gridShader = 0;
        }
        if (m_sceneTexture != nullptr) {
            m_sceneTexture->destroy();
            m_sceneTexture = nullptr;
        }
        if (m_pickingTexture != nullptr) {
            m_pickingTexture->destroy();
            m_pickingTexture = nullptr;
        }

        m_viewportCtx->reset();
    }

    void SceneViewportPanel::onBeforeDraw() {

        auto sceneDriver = GAppContext::getInstance()
                               .getSubSystem<Bess::ProjectSession>()
                               ->getSubSystem<SceneDriver>();
        if (!sceneDriver->getIsPaused()) {
            renderAttachedScene();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::SetNextWindowSizeConstraints({400.f, 400.f}, {-1.f, -1.f});
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    }

    void SceneViewportPanel::onDraw() {
        if (!m_wasRendered)
            return;

        auto sceneDriver = GAppContext::getInstance()
                               .getSubSystem<Bess::ProjectSession>()
                               ->getSubSystem<SceneDriver>();

        const auto scene = sceneDriver->getActiveScene();

        const auto viewportPanelSizeRaw = ImGui::GetContentRegionAvail();
        const glm::vec2 viewportPanelSize = {
            std::max(1.0f, viewportPanelSizeRaw.x),
            std::max(1.0f, viewportPanelSizeRaw.y)};
        if (viewportPanelSize.x != m_viewportCtx->transform.size.x ||
            viewportPanelSize.y != m_viewportCtx->transform.size.y) {
            m_isResized = true;
            m_viewportCtx->isResized = true;
            m_viewportCtx->transform.size = {viewportPanelSize.x,
                                             viewportPanelSize.y};
        }

        if (m_sceneTexture) {
            ImGui::Image((ImTextureRef)m_sceneTexture->getView(),
                         ImVec2(viewportPanelSize.x, viewportPanelSize.y));
            const ImVec2 imageMin = ImGui::GetItemRectMin();
            m_isViewportHovered = ImGui::IsItemHovered();
            m_localPos = imageMin;
            m_viewportCtx->transform.pos = {imageMin.x, imageMin.y};
            updatePointer();
        } else {
            m_isViewportHovered = false;
            m_ownsPointer = false;
            m_pointerCaptured = false;
            ImGui::SetCursorPos({100, 100});
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.f, 0.f, 1.f));
            ImGui::Text("No valid scene texture attached.");
            ImGui::PopStyleColor();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
        if (m_viewportCtx->drawMode !=
                Core::Viewport::ViewportDrawMode::connection &&
            ImGui::BeginPopupContextWindow(
                "ViewportContextMenu", ImGuiPopupFlags_MouseButtonRight)) {
            static glm::vec2 popupWorldPos{0.f};
            if (ImGui::IsWindowAppearing() && m_camera) {
                popupWorldPos = getSceneMousePos();
            }

            auto &appCtx = GAppContext::getInstance();
            auto session = appCtx.getSubSystem<ProjectSession>();
            auto actionSys =
                appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                    ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                    : nullptr;
            auto *v2State =
                m_attachedSceneV2 ? m_attachedSceneV2->getSceneState().get()
                                  : nullptr;
            const UUID v2SceneId =
                m_attachedSceneV2 ? m_attachedSceneV2->getSceneId()
                                  : UUID::null;

            size_t selItems = 0;
            if (v2State) {
                selItems =
                    v2State->getRegistry()
                        .view<Core::Canvas::ECS::Comps::Selected>()
                        .size();
            } else if (m_attachedScene) {
                selItems =
                    m_attachedScene->getState().getSelectedComponents().size();
            }

            auto makeCtx = [&]() {
                return Core::ActionSystem::ActionExecCtx::forScene(
                    session, v2State, v2SceneId);
            };

            if (ImGui::MenuItemEx("Add Component",
                                  Icons::FontAwesomeIcons::FA_PLUS,
                                  "Shift-A")) {
                UI::UIMain::getPanel<ComponentExplorer>()->show();
            }

            ImGui::Separator();

            if (ImGui::MenuItem("Select Net", "", false, selItems != 0)) {
                selectNets();
            }

            if (ImGui::MenuItemEx("Group Selection",
                                  Icons::FontAwesomeIcons::FA_OBJECT_GROUP,
                                  "Ctrl-G",
                                  false,
                                  selItems != 0 && actionSys && v2State)) {
                actionSys->executeAction(
                    "scene.add_group",
                    makeCtx(),
                    Core::ActionSystem::Actions::AddGroupPayload{
                        .pos = glm::vec3(popupWorldPos.x, popupWorldPos.y, 0.f),
                        .name = "Group",
                        .wrapSelectionIfEmpty = true,
                    });
            }

            const bool canCreateModule =
                actionSys && v2State &&
                actionSys->canExecute("scene.create_module_from_selection",
                                      makeCtx());
            if (ImGui::MenuItemEx("Convert to Module",
                                  Icons::FontAwesomeIcons::FA_CUBES,
                                  "Ctrl-M",
                                  false,
                                  canCreateModule)) {
                actionSys->executeAction(
                    "scene.create_module_from_selection", makeCtx());
            }

            ImGui::Separator();

            if (ImGui::MenuItemEx("Copy",
                                  Icons::FontAwesomeIcons::FA_COPY,
                                  "Ctrl-C",
                                  false,
                                  selItems != 0 && actionSys && v2State)) {
                actionSys->executeAction("scene.copy", makeCtx());
            }

            if (ImGui::MenuItemEx("Cut",
                                  Icons::FontAwesomeIcons::FA_SCISSORS,
                                  "Ctrl-X",
                                  false,
                                  selItems != 0 && actionSys && v2State)) {
                actionSys->executeAction("scene.cut", makeCtx());
            }

            const bool canPaste =
                actionSys && v2State &&
                actionSys->canExecute("scene.paste", makeCtx());
            if (ImGui::MenuItemEx("Paste",
                                  Icons::FontAwesomeIcons::FA_PASTE,
                                  "Ctrl-V",
                                  false,
                                  canPaste)) {
                actionSys->executeAction(
                    "scene.paste",
                    makeCtx(),
                    Core::ActionSystem::Actions::PasteEntitiesPayload{
                        .targetPos = popupWorldPos,
                    });
            }

            if (ImGui::MenuItemEx("Duplicate",
                                  Icons::FontAwesomeIcons::FA_CLONE,
                                  "Ctrl-D",
                                  false,
                                  selItems != 0 && actionSys && v2State)) {
                actionSys->executeAction("scene.duplicate", makeCtx());
            }

            ImGui::Separator();

            if (ImGui::MenuItemEx("Focus Selected",
                                  Icons::FontAwesomeIcons::FA_EXPAND,
                                  "F")) {
                focusCameraOnSelected();
            }

            ImGui::Separator();

            if (ImGui::MenuItemEx("Delete",
                                  Icons::FontAwesomeIcons::FA_TRASH,
                                  "Del",
                                  false,
                                  selItems != 0)) {
                deleteSelComps();
            }

            if (ImGui::MenuItemEx("Delete Net",
                                  Icons::FontAwesomeIcons::FA_TRASH,
                                  "Ctrl-Del",
                                  false,
                                  selItems != 0)) {
                selectNets();
                deleteSelComps();
            }

            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();

        drawTopLeftControls();
        drawBottomControls();
    }

    void SceneViewportPanel::onAfterDraw() {
        ImGui::PopStyleVar();
        ImGui::PopItemFlag();
        ImGui::PopItemFlag();
    }

    void SceneViewportPanel::drawTopLeftControls() {
        constexpr float windowR = 8.f;

        const auto *g = ImGui::GetCurrentContext();

        static float checkboxWidth =
            ImGui::CalcTextSize("W").x + g->Style.FramePadding.x + 2.f;
        static const auto textSize = ImGui::CalcTextSize("   Schematic Mode");
        static float size = textSize.x + checkboxWidth + (windowR * 2) +
                            (g->Style.FramePadding.x);

        const auto colors = g->Style.Colors;

        const ImVec2 windowPos = {
            m_viewportCtx->transform.pos.x + g->Style.FramePadding.x,
            m_viewportCtx->transform.pos.y + g->Style.FramePadding.y,
        };

        // Is schematic mode
        ImGui::SetNextWindowPos(windowPos);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(windowR, 2));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, windowR);

        auto col = colors[ImGuiCol_ButtonActive];
        col.w = 0.2f;
        ImGui::PushStyleColor(ImGuiCol_WindowBg, col);
        ImGui::BeginChild(
            std::format("TopLeftViewportActions{}", m_viewportCtx->viewportId)
                .c_str(),
            ImVec2(size, 0),
            ImGuiChildFlags_AlwaysUseWindowPadding,
            NO_MOVE_FLAGS | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoNav);

        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s Schematic Mode",
                    Icons::FontAwesomeIcons::FA_WAVE_SQUARE);
        ImGui::SameLine();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));

        const auto &sceneDriver = Proj::scenes();

        const auto &rootScene =
            sceneDriver.getSceneWithId(sceneDriver.getRootSceneId());

        bool isSchematicMode = m_viewportCtx->isSchematicMode();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.f);
        if (ImGui::Checkbox("##CheckBoxSchematicMode", &isSchematicMode)) {
            m_viewportCtx->mode = isSchematicMode
                                      ? Core::Viewport::ViewportMode::schematic
                                      : Core::Viewport::ViewportMode::normal;
        }

        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleColor(1);

        // Scene path (root > module ...)
        ImGui::SetNextWindowPos({windowPos.x + size + 8.f, windowPos.y});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild(
            std::format("TopLeftViewportActions{}1", m_viewportCtx->viewportId)
                .c_str(),
            ImVec2(0, 0),
            ImGuiChildFlags_AlwaysUseWindowPadding |
                ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_AutoResizeY,
            NO_MOVE_FLAGS | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoNav);

        constexpr auto rootIcon =
            Common::Helpers::concat(Icons::CodIcons::RECORD, " Root");

        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.hasSubSystem<ProjectSession>()
                           ? appCtx.getSubSystem<ProjectSession>()
                           : nullptr;
        auto actionSys =
            appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                : nullptr;
        auto driverV2 =
            (session && session->hasSubSystem<Core::SceneDriverV2>())
                ? session->getSubSystem<Core::SceneDriverV2>()
                : nullptr;

        const std::vector<UUID> v2Path =
            (driverV2 && m_attachedSceneV2)
                ? driverV2->getScenePathToRoot(m_attachedSceneV2->getSceneId())
                : std::vector<UUID>{};

        if (v2Path.size() <= 1) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", rootIcon.data());
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));

            for (size_t i = 0; i < v2Path.size(); ++i) {
                const UUID crumbSceneId = v2Path[i];
                if (i == 0) {
                    if (ImGui::Button(rootIcon.data()) && actionSys) {
                        actionSys->executeAction(
                            "scene.open_scene",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session,
                                m_attachedSceneV2->getSceneState().get(),
                                m_attachedSceneV2->getSceneId()),
                            Core::ActionSystem::Actions::OpenScenePayload{
                                .sceneId = crumbSceneId,
                            });
                    }
                    continue;
                }

                const auto crumbScene = driverV2->getSceneWithId(crumbSceneId);
                const auto parentScene = driverV2->getSceneWithId(v2Path[i - 1]);
                std::string crumbName = "Module";
                if (crumbScene && parentScene &&
                    parentScene->getSceneState()) {
                    const auto &pState = *parentScene->getSceneState();
                    const auto &pReg = pState.getRegistry();
                    const entt::entity modEnt =
                        pState.findEntity(crumbScene->getModuleEntityId());
                    if (modEnt != entt::null && pReg.valid(modEnt)) {
                        if (const auto *lbl =
                                pReg.try_get<Core::Canvas::ECS::Comps::Label>(
                                    modEnt);
                            lbl && !lbl->text.empty()) {
                            crumbName = lbl->text;
                        }
                    }
                }

                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled(Icons::FontAwesomeIcons::FA_CHEVRON_RIGHT);
                ImGui::SameLine();

                if (i + 1 == v2Path.size()) {
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled(" %s", crumbName.c_str());
                } else {
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::Button(crumbName.c_str()) && actionSys) {
                        actionSys->executeAction(
                            "scene.open_scene",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session,
                                m_attachedSceneV2->getSceneState().get(),
                                m_attachedSceneV2->getSceneId()),
                            Core::ActionSystem::Actions::OpenScenePayload{
                                .sceneId = crumbSceneId,
                            });
                    }
                    ImGui::PopID();
                }
            }
            ImGui::PopStyleColor(1);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(1);

        ImGui::PopStyleVar(3);
    }

    bool SceneViewportPanel::isHovered() const {
        return m_isViewportHovered;
    }

    const glm::vec2 &SceneViewportPanel::getViewportPos() const {
        return m_viewportCtx->transform.pos;
    }

    const glm::vec2 &SceneViewportPanel::getViewportSize() const {
        return m_viewportCtx->transform.size;
    }

    namespace {
        std::string fmtPosX(float x) {
            return std::format(
                "{} {:>12.2f} ", Icons::FontAwesomeIcons::FA_X, x);
        }

        std::string fmtPosY(float x) {
            return std::format(
                "{} {:>12.2f} ", Icons::FontAwesomeIcons::FA_Y, x);
        }

        std::string fmtPos(float x, float y) {
            return std::format("{} {:>12.2f}   {} {:>12.2f}",
                               Icons::FontAwesomeIcons::FA_X,
                               x,
                               Icons::FontAwesomeIcons::FA_Y,
                               y);
        }
    } // namespace

    void SceneViewportPanel::drawBottomControls() const {
        const auto &vpMousePos = m_viewportCtx->inputCtx.mousePos;
        const auto mousePos = m_camera->toWorldPos(vpMousePos);

        static const auto fixedPosLabelSize =
            ImGui::CalcTextSize(fmtPos(99999.f, 99999.f).c_str());
        static const float fixedWinWidth = fixedPosLabelSize.x +
                                           ImGui::GetStyle().ItemSpacing.x +
                                           150.0f + 50.f;

        const ImVec2 windowPos = {
            m_viewportCtx->transform.pos.x + m_viewportCtx->transform.size.x -
                fixedWinWidth - 10.f,
            m_viewportCtx->transform.pos.y + m_viewportCtx->transform.size.y -
                44.f,
        };

        ImGui::SetNextWindowPos(windowPos);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8);

        // Force height 34
        ImGui::BeginChild(
            std::format("SceneBottomRightControls{}", m_viewportCtx->viewportId)
                .c_str(),
            ImVec2(0, 34),
            ImGuiChildFlags_AlwaysUseWindowPadding |
                ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_AutoResizeX,
            NO_MOVE_FLAGS | ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoNav);

        const float windowHeight = 34.0f;
        const float sliderHeight = ImGui::GetFrameHeight();

        ImGui::SetCursorPosY((windowHeight - sliderHeight) * 0.5f);

        // Camera Icon
        {
            ImGui::AlignTextToFramePadding();
            ImGui::Text(" %s", Icons::FontAwesomeIcons::FA_CAMERA);
            ImGui::SameLine();
        }

        ImGui::SameLine();

        const auto zoomSliderX = ImGui::GetCursorPosX() + fixedPosLabelSize.x +
                                 ImGui::GetStyle().ItemSpacing.x;

        // Mouse Pos Text
        {
            ImGui::AlignTextToFramePadding();
            const auto posLabelX = fmtPosX(mousePos.x);
            ImGui::Text(" %s", posLabelX.c_str());
            // Recenter on click
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                m_camera->focusAtPoint({0.f, 0.f}, false);
            }

            ImGui::SameLine();

            ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
            // Recenter on click
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                m_camera->focusAtPoint({0.f, 0.f}, false);
            }

            ImGui::SameLine();

            ImGui::AlignTextToFramePadding();
            const auto posLabelY = fmtPosY(mousePos.y);
            ImGui::Text(" %s", posLabelY.c_str());

            // Recenter on click
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                m_camera->focusAtPoint({0.f, 0.f}, false);
            }
        }

        ImGui::SameLine();

        ImGui::SetCursorPosX(zoomSliderX);

        // Zoom Slider
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8);
            ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, 8);

            ImGui::SetNextItemWidth(150.0f);
            if (ImGui::SliderFloat("##Zoom",
                                   &m_camera->getZoomRef(),
                                   Camera::zoomMin,
                                   Camera::zoomMax,
                                   "%.1fx",
                                   ImGuiSliderFlags_AlwaysClamp)) {
                const float stepSize = 0.1f;
                const float val =
                    roundf(m_camera->getZoom() / stepSize) * stepSize;
                m_camera->setZoom(val);
            }
            ImGui::PopStyleVar(2);
        }

        ImGui::EndChild();
        ImGui::PopStyleVar(3);
    }

    void SceneViewportPanel::deleteSelComps() {
        auto &appCtx = GAppContext::getInstance();
        auto sess = appCtx.getSubSystem<ProjectSession>();
        if (m_attachedSceneV2 && m_attachedSceneV2->getSceneState()) {
            if (auto actionSys =
                    appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                        ? appCtx.getSubSystem<
                              Core::ActionSystem::ActionSubSystem>()
                        : nullptr) {
                actionSys->executeAction(
                    "scene.del_sel",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        sess,
                        m_attachedSceneV2->getSceneState().get(),
                        m_attachedSceneV2->getSceneId()));
            }
            return;
        }

        const auto targetScene = m_attachedScene;
        if (!targetScene) {
            return;
        }

        const auto &sceneState = targetScene->getState();
        auto selectedIds = sceneState.getSelectedComponents() |
                           std::ranges::views::keys |
                           std::ranges::to<std::vector<UUID>>();
        std::erase_if(selectedIds, [&](const UUID &id) {
            const auto component = sceneState.getComponentByUuid(id);
            return !component ||
                   component->getType() == Canvas::SceneComponentType::ui;
        });

        std::unordered_set<UUID> moduleCoveredIds;
        std::vector<UUID> moduleIds;
        std::vector<UUID> regularIds;

        std::function<void(const UUID &)> collectCoveredIds =
            [&](const UUID &uuid) {
                if (moduleCoveredIds.contains(uuid)) {
                    return;
                }

                const auto component = sceneState.getComponentByUuid(uuid);
                if (!component) {
                    return;
                }

                moduleCoveredIds.insert(uuid);
                for (const auto &dependantUuid :
                     component->getDependants(sceneState)) {
                    collectCoveredIds(dependantUuid);
                }
            };

        for (const auto &id : selectedIds) {
            const auto component = sceneState.getComponentByUuid(id);
            if (!component) {
                continue;
            }

            if (component->getType() == Canvas::SceneComponentType::module) {
                moduleIds.push_back(id);
                collectCoveredIds(id);
            }
        }

        for (const auto &id : selectedIds) {
            if (!moduleCoveredIds.contains(id)) {
                regularIds.push_back(id);
            }
        }

        if (moduleIds.empty() && regularIds.empty()) {
            return;
        }

        auto tx = sess->tx("Delete selection");
        Status status = Status::ok();
        for (const auto &moduleId : moduleIds) {
            status = Edit::rmModule(tx, targetScene, moduleId);
            if (!status) {
                break;
            }
        }

        if (status && !regularIds.empty()) {
            status = tx.rmComp(regularIds, targetScene->getSceneId());
        }

        if (status) {
            const auto result = tx.commit();
            if (!result) {
                BESS_WARN("Could not delete selection: {}",
                          result.status.msg());
            }
        } else {
            tx.cancel();
            BESS_WARN("Could not prepare selection delete: {}", status.msg());
        }
    }

    void SceneViewportPanel::selectNets() {
        auto &appCtx = GAppContext::getInstance();
        if (m_attachedSceneV2 && m_attachedSceneV2->getSceneState()) {
            if (auto actionSys =
                    appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                        ? appCtx.getSubSystem<
                              Core::ActionSystem::ActionSubSystem>()
                        : nullptr) {
                actionSys->executeAction(
                    "scene.select_net",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        appCtx.getSubSystem<ProjectSession>(),
                        m_attachedSceneV2->getSceneState().get(),
                        m_attachedSceneV2->getSceneId()));
            }
            return;
        }

        if (!m_attachedScene) {
            return;
        }

        auto &sceneState = m_attachedScene->getState();
        const auto selectedIds = sceneState.getSelectedComponents() |
                                 std::views::keys |
                                 std::ranges::to<std::vector<UUID>>();

        std::unordered_set<UUID> processedNetIds;

        // Sync nets
        updateNets();

        // Collect the nets
        for (const auto &compId : selectedIds) {
            const auto &comp = sceneState.getComponentByUuid(compId);
            if (!comp ||
                comp->getType() != Canvas::SceneComponentType::simulation)
                continue;

            const auto netId =
                comp->cast<Canvas::SimulationSceneComponent>()->getNetId();
            if (netId == UUID::null || processedNetIds.contains(netId)) {
                continue;
            }

            processedNetIds.insert(netId);
        }

        // Select the components belonging to those nets
        for (const auto &[id, comp] : sceneState.getAllComponents()) {
            if (!comp ||
                comp->getType() != Canvas::SceneComponentType::simulation)
                continue;

            const auto netId =
                comp->cast<Canvas::SimulationSceneComponent>()->getNetId();

            if (!processedNetIds.contains(netId)) {
                continue;
            }

            sceneState.addSelectedComponent(comp->getUuid());
        }
    }

    void SceneViewportPanel::onSceneAttached() {
        m_viewportCtx->reset();
        m_pendingSelectionReadback.clear();
        m_rootToSceneStatePtrs.clear();

        const auto &sceneDriver = Proj::scenes();

        UUID sceneId = m_attachedScene->getSceneId();

        while (sceneId != UUID::null) {
            const auto &scene = sceneDriver.getSceneWithId(sceneId);
            if (!scene) {
                BESS_ERROR(
                    "[SceneVewportPanel] Scene with id {} not found while "
                    "traversing parent scenes during scene attach.",
                    (uint64_t)sceneId);
                break;
            }
            m_rootToSceneStatePtrs.push_back(&scene->getState());
            sceneId = scene->getState().getParentSceneId();
            if (sceneDriver.getRootSceneId() != scene->getSceneId()) {
                BESS_ASSERT(sceneId != UUID::null,
                            "Non-root scene has null parent scene id.");
            }
        }

        std::ranges::reverse(m_rootToSceneStatePtrs);

        BESS_DEBUG(
            "[SceneVewportPanel] Scene {} attached to viewport panel '{}'",
            (uint64_t)m_attachedScene->getState().getSceneId(),
            m_viewportName);
    }

    void SceneViewportPanel::updateNets() {
        auto &simEngine = Proj::sim();

        if (!simEngine.isNetUpdated())
            return;

        auto &sceneState = m_attachedScene->getState();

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

    glm::vec2 SceneViewportPanel::getSceneMousePos() {
        return m_camera->toWorldPos(m_viewportCtx->inputCtx.mousePos);
    }

    bool SceneViewportPanel::isFocused() const {
        return m_isViewportHovered;
    }

    bool SceneViewportPanel::isAttachedToScene(
        const std::shared_ptr<Canvas::Scene> &scene) const {
        return scene && m_attachedScene &&
               scene->getSceneId() == m_attachedScene->getSceneId();
    }

    void SceneViewportPanel::focusCameraOnSelected() {
        if (!m_camera) {
            return;
        }

        if (m_attachedSceneV2 && m_attachedSceneV2->getSceneState()) {
            auto &reg = m_attachedSceneV2->getSceneState()->getRegistry();
            glm::vec2 minPt{std::numeric_limits<float>::max()};
            glm::vec2 maxPt{std::numeric_limits<float>::lowest()};
            bool hasBounds = false;

            auto includePoint = [&](const glm::vec2 &pt) {
                minPt = glm::min(minPt, pt);
                maxPt = glm::max(maxPt, pt);
                hasBounds = true;
            };

            auto includeEntity = [&](entt::entity ent) {
                if (const auto *tf =
                        reg.try_get<Core::Canvas::ECS::Comps::Transform>(ent)) {
                    const glm::vec2 half =
                        glm::abs(glm::vec2(tf->scale.x, tf->scale.y)) * 0.5f;
                    const glm::vec2 center{tf->position.x, tf->position.y};
                    includePoint(center - half);
                    includePoint(center + half);
                }
                if (const auto *cache = reg.try_get<
                        Core::Canvas::ECS::Comps::ConnectionRouteCache>(ent)) {
                    for (const auto &pt : cache->points) {
                        includePoint(pt);
                    }
                }
            };

            auto selView = reg.view<Core::Canvas::ECS::Comps::Selected>();
            for (const auto ent : selView) {
                includeEntity(ent);
            }

            // Fall back to framing all root entities when nothing is selected.
            if (!hasBounds) {
                auto rootView = reg.view<Core::Canvas::ECS::Comps::Id>(
                    entt::exclude<Core::Canvas::ECS::Comps::Parent,
                                  Core::Canvas::ECS::Comps::ConnectionJoint>);
                for (const auto ent : rootView) {
                    includeEntity(ent);
                }
            }

            if (hasBounds) {
                m_camera->focusAtPoint((minPt + maxPt) * 0.5f);
            }
            return;
        }

        if (m_attachedScene) {
            m_attachedScene->focusCameraOnSelected(m_camera);
        }
    }

    std::shared_ptr<Camera> SceneViewportPanel::getCamera() const {
        return m_camera;
    }

    void SceneViewportPanel::updateAttachedSceneId(const UUID &sceneId) {
        m_viewportCtx->updateSceneId = sceneId;
    }

} // namespace Bess::UI
