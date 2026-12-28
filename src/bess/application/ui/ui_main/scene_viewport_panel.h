#pragma once

#include "bess_core/renderer/texture.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene/scene_ui/layout.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/viewport.h"
#include "bess_core/viewport_client/viewport_client.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/class_helpers.h"
#include "common/types.h"
#include "imgui.h"
#include "string"
#include "ui/ui_panel.h"

namespace Bess {
    struct MouseButtonState;
    namespace Core::Canvas {
        class SchematicScene;
    }
} // namespace Bess

namespace Bess::UI {
    class BESS_API SceneViewportPanel : public Panel {
      public:
        SceneViewportPanel(const std::string &viewportName);

        void renderAttachedScene();

        void onBeforeDraw() override;
        void onDraw() override;
        void onAfterDraw() override;

        void init() override;
        void destroy() override;

        void update(TimeMs ts) override;

        const glm::vec2 &getViewportSize() const;
        const glm::vec2 &getViewportPos() const;
        bool isHovered() const;
        bool isFocused() const;
        bool
        isAttachedToScene(const std::shared_ptr<Canvas::Scene> &scene) const;
        void focusCameraOnSelected();

        std::shared_ptr<Camera> getCamera() const;
        glm::vec2 getSceneMousePos() const;

        MAKE_GETTER_SETTER_WC(std::shared_ptr<Canvas::Scene>,
                              AttachedScene,
                              m_attachedScene,
                              onSceneAttached);

        MAKE_GETTER_SETTER_WC(std::shared_ptr<Core::Canvas::ISceneBase>,
                              AttachedSceneV2,
                              m_attachedSceneV2,
                              onSceneV2Attached);

        MAKE_GETTER(size_t, ViewportId, m_viewportCtx->viewportId)
        MAKE_GETTER(PickingId, PickingId, m_viewportCtx->inputCtx.pickingId)
        MAKE_GETTER(std::shared_ptr<Core::Viewport::ViewportContext>,
                    ViewportContext,
                    m_viewportCtx)

        bool isSchematicMode() const;
        bool toggleSchematicMode();

        // Updates the attached scene with the given id, during update cycle
        void updateAttachedSceneId(const UUID &sceneId);

      private:
        void updateScene(TimeMs ts);

        void updatePickingIds(bool mouseMoved);

        void handleMouseMove(const glm::vec2 &mousePos);
        void releaseMouseButtonOutsideViewport(
            const MouseButtonState &mouseBtnState);
        void applySceneCursor();

        bool isInsideViewport(const glm::vec2 &pos) const;
        bool hasRenderableViewport() const;
        bool hasMouseCapture() const;

        void drawTopLeftControls();
        void drawBottomControls() const;

        void deleteSelected();
        void selectNets();

      private:
        struct PendingPickingReadback {
            uint32_t x = 0;
            uint32_t y = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            bool active = false;

            bool matches(uint32_t otherX,
                         uint32_t otherY,
                         uint32_t otherWidth,
                         uint32_t otherHeight) const {
                return active && x == otherX && y == otherY &&
                       width == otherWidth && height == otherHeight;
            }

            void clear() {
                *this = {};
            }
        };

        void onSceneAttached();
        void onSceneV2Attached();

        void updatePointer();
        void setEdgePanCursorHidden(bool hidden);

        void updateNets();

        static constexpr ImGuiWindowFlags NO_MOVE_FLAGS =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoDecoration;

      private:
        bool m_isfirstTimeDraw;
        bool m_isViewportHovered = false;
        bool m_ownsPointer = false;
        bool m_pointerCaptured = false;
        bool m_edgePanCursorHidden = false;
        ImVec2 m_localPos;
        std::string m_viewportName;
        bool m_isResized = false;
        UUID m_nextSceneId = UUID::null;
        std::shared_ptr<Canvas::Scene> m_attachedScene;
        std::shared_ptr<Core::Canvas::ISceneBase> m_attachedSceneV2;
        std::shared_ptr<Core::Canvas::SchematicScene> m_schematicSceneV2;
        std::shared_ptr<Core::Renderer::ITexture> m_sceneTexture = nullptr;
        std::shared_ptr<Core::Renderer::ITexture> m_pickingTexture = nullptr;
        std::shared_ptr<Camera> m_camera = nullptr;
        uint32_t m_gridShader = 0;
        std::shared_ptr<Core::Viewport::ViewportContext> m_viewportCtx;
        PendingPickingReadback m_pendingSelectionReadback;
        std::vector<const Canvas::SceneState *> m_rootToSceneStatePtrs;
        Core::ViewportClient m_client;
    };
} // namespace Bess::UI
