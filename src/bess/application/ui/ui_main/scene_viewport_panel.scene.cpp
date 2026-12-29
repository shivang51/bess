#include "scene_viewport_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/schematic_scene.h"
#include "imgui_internal.h"
#include "pages/main_page/main_page.h"
#include "sub_systems/renderer_context.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cstdint>

namespace Bess::UI {
    namespace {
        constexpr float kViewportInsetPx = 1.f;
        constexpr float kEdgePanStep = 10.f;

        bool isValidExtent(const glm::vec2 &size) {
            return size.x > kViewportInsetPx * 2.f &&
                   size.y > kViewportInsetPx * 2.f;
        }

        Core::Renderer::TextureHandle textureHandle(
            const std::shared_ptr<Core::Renderer::ITexture> &texture) {
            return texture ? texture->getHandle() : 0;
        }
    } // namespace

    bool SceneViewportPanel::isSchematicMode() const {
        return m_viewportCtx->mode == Core::Viewport::ViewportMode::schematic;
    }

    bool SceneViewportPanel::toggleSchematicMode() {
        m_viewportCtx->mode = isSchematicMode()
                                  ? Core::Viewport::ViewportMode::normal
                                  : Core::Viewport::ViewportMode::schematic;
        return m_viewportCtx->mode == Core::Viewport::ViewportMode::schematic;
    }

    bool SceneViewportPanel::isInsideViewport(const glm::vec2 &pos) const {
        if (!hasRenderableViewport()) {
            return false;
        }

        const auto &vpSize = m_viewportCtx->transform.size;
        const auto &vpPos = m_viewportCtx->transform.pos;

        return pos.x >= vpPos.x && pos.x < vpPos.x + vpSize.x &&
               pos.y >= vpPos.y && pos.y < vpPos.y + vpSize.y;
    }

    bool SceneViewportPanel::hasRenderableViewport() const {
        return isValidExtent(m_viewportCtx->transform.size) && m_sceneTexture &&
               m_pickingTexture;
    }

    bool SceneViewportPanel::hasMouseCapture() const {
        return m_pointerCaptured || m_viewportCtx->selBoxCtx.draw;
    }

    void SceneViewportPanel::setEdgePanCursorHidden(bool hidden) {
        if (m_edgePanCursorHidden == hidden) {
            return;
        }

        ImGuiViewport *viewport = ImGui::GetWindowViewport();
        if (viewport == nullptr || viewport->PlatformHandle == nullptr) {
            return;
        }

        glfwSetInputMode(static_cast<GLFWwindow *>(viewport->PlatformHandle),
                         GLFW_CURSOR,
                         hidden ? GLFW_CURSOR_HIDDEN : GLFW_CURSOR_NORMAL);
        m_edgePanCursorHidden = hidden;
    }

    void SceneViewportPanel::updatePointer() {
        const bool leftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const bool middleDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        const bool rightDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        const bool anyDown = leftDown || middleDown || rightDown;
        if (m_isViewportHovered &&
            (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
             ImGui::IsMouseClicked(ImGuiMouseButton_Middle) ||
             ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
            m_pointerCaptured = true;
        }
        if (!anyDown) {
            m_pointerCaptured = false;
        }

        m_ownsPointer = m_isViewportHovered || m_pointerCaptured;
        if (!m_ownsPointer) {
            m_viewportCtx->inputCtx.dMousePos = {0.f, 0.f};
            setEdgePanCursorHidden(false);
            return;
        }

        const ImVec2 screenMouse = ImGui::GetMousePos();
        const glm::vec2 screen = {screenMouse.x, screenMouse.y};
        const glm::vec2 previous = m_viewportCtx->inputCtx.mousePos;
        glm::vec2 local = {screen.x - m_viewportCtx->transform.pos.x,
                           screen.y - m_viewportCtx->transform.pos.y};
        const bool inside = isInsideViewport(screen);
        if (m_pointerCaptured && leftDown && !inside) {
            handleMouseMove(screen);
            local = m_viewportCtx->inputCtx.mousePos;
        } else {
            setEdgePanCursorHidden(false);
        }

        if (m_camera) {
            m_viewportCtx->inputCtx.dMousePos =
                m_camera->toWorldPos(local) - m_camera->toWorldPos(previous);
        }
        m_viewportCtx->inputCtx.mousePos = local;
    }

    void SceneViewportPanel::handleMouseMove(const glm::vec2 &mousePos) {
        if (!m_camera || isInsideViewport(mousePos)) {
            setEdgePanCursorHidden(false);
            return;
        }

        const auto &origin = m_viewportCtx->transform.pos;
        const auto &size = m_viewportCtx->transform.size;
        glm::vec2 velocity = {0.f, 0.f};
        if (mousePos.x < origin.x) {
            velocity.x = -kEdgePanStep;
        } else if (mousePos.x > origin.x + size.x) {
            velocity.x = kEdgePanStep;
        }
        if (mousePos.y < origin.y) {
            velocity.y = -kEdgePanStep;
        } else if (mousePos.y > origin.y + size.y) {
            velocity.y = kEdgePanStep;
        }

        const glm::vec2 clampedScreen = {
            std::clamp(mousePos.x,
                       origin.x + kViewportInsetPx,
                       origin.x + size.x - kViewportInsetPx),
            std::clamp(mousePos.y,
                       origin.y + kViewportInsetPx,
                       origin.y + size.y - kViewportInsetPx),
        };
        m_camera->incrementPos(velocity);

        ImGuiViewport *viewport = ImGui::GetWindowViewport();
        if (viewport != nullptr && viewport->PlatformHandle != nullptr) {
            glfwSetCursorPos(
                static_cast<GLFWwindow *>(viewport->PlatformHandle),
                static_cast<double>(clampedScreen.x - viewport->Pos.x),
                static_cast<double>(clampedScreen.y - viewport->Pos.y));
            setEdgePanCursorHidden(true);
        }

        m_viewportCtx->inputCtx.mousePos = {clampedScreen.x - origin.x,
                                            clampedScreen.y - origin.y};
    }

    void SceneViewportPanel::resetSceneCursor() {
        auto &inputCtx = m_viewportCtx->inputCtx;
        inputCtx.resetCursorRequest();

        if (inputCtx.lastAppliedCursor !=
                Core::Viewport::SceneCursor::inherit &&
            inputCtx.lastAppliedCursor != Core::Viewport::SceneCursor::normal) {
            if (auto window =
                    Pages::MainPage::getInstance()->getParentWindow()) {
                window->getui().setCursorNormal();
            }
        }
        inputCtx.lastAppliedCursor = Core::Viewport::SceneCursor::inherit;
    }

    void SceneViewportPanel::applySceneCursor() {
        if (!m_attachedSceneV2) {
            resetSceneCursor();
            return;
        }

        const auto &mousePos = m_viewportCtx->inputCtx.mousePos;
        const bool outOfBounds = mousePos.x < 0.f || mousePos.y < 0.f ||
                                 mousePos.x >= m_viewportCtx->transform.size.x ||
                                 mousePos.y >= m_viewportCtx->transform.size.y;
        if (outOfBounds && !hasMouseCapture()) {
            resetSceneCursor();
            return;
        }

        auto window = Pages::MainPage::getInstance()->getParentWindow();
        if (!window) {
            m_viewportCtx->inputCtx.resetCursorRequest();
            return;
        }

        auto &inputCtx = m_viewportCtx->inputCtx;
        const auto effectiveCursor =
            inputCtx.cursorRequest.cursor == Core::Viewport::SceneCursor::inherit
                ? Core::Viewport::SceneCursor::normal
                : inputCtx.cursorRequest.cursor;

        if (effectiveCursor == inputCtx.lastAppliedCursor) {
            inputCtx.resetCursorRequest();
            return;
        }

        switch (effectiveCursor) {
        case Core::Viewport::SceneCursor::inherit:
            break;
        case Core::Viewport::SceneCursor::pointer:
            window->getui().setCursorPointer();
            break;
        case Core::Viewport::SceneCursor::move:
            window->getui().setCursorMove();
            break;
        case Core::Viewport::SceneCursor::text:
            window->getui().setCursorText();
            break;
        case Core::Viewport::SceneCursor::resizeHorizontal:
            window->getui().setCursorResizeHorizontal();
            break;
        case Core::Viewport::SceneCursor::resizeVertical:
            window->getui().setCursorResizeVertical();
            break;
        case Core::Viewport::SceneCursor::resizeDiagonalNWSE:
            window->getui().setCursorResizeDiagonalNWSE();
            break;
        case Core::Viewport::SceneCursor::resizeDiagonalNESW:
            window->getui().setCursorResizeDiagonalNESW();
            break;
        case Core::Viewport::SceneCursor::normal:
            window->getui().setCursorNormal();
            break;
        }

        inputCtx.lastAppliedCursor = effectiveCursor;
        inputCtx.resetCursorRequest();
    }

    void SceneViewportPanel::renderAttachedScene() {
        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.hasSubSystem<Bess::ProjectSession>()
                           ? appCtx.getSubSystem<Bess::ProjectSession>()
                           : nullptr;

        if (!m_attachedSceneV2 || !m_sceneTexture || !m_pickingTexture ||
            !hasRenderableViewport()) {
            return;
        }

        const auto sceneHandle = textureHandle(m_sceneTexture);
        const auto pickingHandle = textureHandle(m_pickingTexture);
        if (sceneHandle == 0 || pickingHandle == 0) {
            return;
        }

        const auto &renderCtx = appCtx.getSubSystem<RendererContext>();
        const auto &renderer = renderCtx ? renderCtx->getRenderer() : nullptr;
        if (!renderer) {
            return;
        }

        Canvas::View2D view{
            .camera = m_camera,
            .renderer = renderer,
            .drawRenderTarget = sceneHandle,
            .pickingRenderTarget = pickingHandle,
            .viewportCtx = m_viewportCtx,
            .simEngine =
                session ? session->getSubSystem<SimEngine::SimulationEngine>()
                        : nullptr,
        };

        if (isSchematicMode() && m_schematicSceneV2) {
            if (m_schematicSceneV2->getSceneState() !=
                m_attachedSceneV2->getSceneState()) {
                m_schematicSceneV2->setSceneState(
                    m_attachedSceneV2->getSceneState());
                m_schematicSceneV2->setSceneId(m_attachedSceneV2->getSceneId());
            }
            m_schematicSceneV2->draw(view);
            return;
        }

        m_attachedSceneV2->draw(view);
    }
} // namespace Bess::UI
