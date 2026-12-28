#pragma once

#include "common/bess_api.h"

#include "bess_core/renderer/renderer_types.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/layers/screen_space_overlay_layer.h"
#include "bess_core/scene/scene_events.h"
#include "bess_core/scene/scene_layer.h"
#include "bess_core/scene/scene_state/components/scene_component.h"
#include "bess_core/scene/scene_state/scene_state.h"
#include "bess_core/scene/scene_types.h"
#include "bess_core/viewport.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include <algorithm>
#include <memory>

namespace Bess::Canvas {

    struct BESS_API View2D {
        std::shared_ptr<Camera> camera;
        std::shared_ptr<Core::Renderer::IRenderer2D> renderer;
        Core::Renderer::TextureHandle drawRenderTarget;
        Core::Renderer::TextureHandle pickingRenderTarget;
        std::shared_ptr<Core::Viewport::ViewportContext> viewportCtx;
        std::shared_ptr<SimEngine::SimulationEngine> simEngine;

        void beginFrame(Core::Renderer::Color clearColor) const {
            BESS_ASSERT(camera, "Camera is required to draw the scene");
            BESS_ASSERT(renderer, "Renderer is required to draw the scene");
            BESS_ASSERT(drawRenderTarget,
                        "Draw render target is required to draw the scene");
            BESS_ASSERT(pickingRenderTarget,
                        "Picking render target is required to draw the scene");

            const glm::vec2 extent =
                viewportCtx ? viewportCtx->transform.size : camera->getSize();
            renderer->beginFrame({
                .extent = {static_cast<uint32_t>(std::max(1.f, extent.x)),
                           static_cast<uint32_t>(std::max(1.f, extent.y))},
                .clearColor = clearColor,
                .shouldClear = true,
                .targetTexture = drawRenderTarget,
                .pickingTexture = pickingRenderTarget,
                .cameraTransform = glm::value_ptr(camera->getTransform()),
            });
        }

        void endFrame() const {
            BESS_ASSERT(renderer, "Renderer is required to draw the scene");
            renderer->endFrame();
        }
    };

    struct BESS_API ViewportUpdateContext {
        bool isFocused;
        std::shared_ptr<Camera> camera;
        std::shared_ptr<Core::Viewport::ViewportContext> viewportCtx;
        std::shared_ptr<Core::Renderer::IRenderer2D> renderer;
        Core::Renderer::TextureHandle pickingTexture = 0;
    };

    class BESS_API Scene {
      public:
        Scene();
        explicit Scene(bool initializeLayers);
        ~Scene();

        Scene(const Scene &) = delete;
        Scene &operator=(const Scene &) = delete;

      public:
        using ScreenOverlayDrawCallback = ScreenSpaceOverlayLayer::DrawCallback;

        void destroy();

        void reset();
        void clear();
        void update(TimeMs ts, bool isFocused);
        void viewportUpdate(TimeMs ts, const ViewportUpdateContext &ctx);
        void draw(const View2D &view);
        void addScreenOverlayDrawCallback(ScreenOverlayDrawCallback callback);
        void clearScreenOverlayDrawCallbacks();

        const SceneState &getState() const;
        SceneState &getState();

        MAKE_GETTER_SETTER(bool, IsFirstFrame, m_isFirstFrame)

      public:
        const UUID &getSceneId() const;

        void addComponent(const std::shared_ptr<SceneComponent> &comp,
                          bool setZ = true);

        void setSceneMode(SceneMode mode);
        SceneMode getSceneMode() const;

        void resize(const glm::vec2 &size);
        const glm::vec2 &getSize() const;

        bool deleteSceneEntity(const UUID &entUuid);
        void deleteSelectedSceneEntities();

        void setZCoord(float val);

        void selectAllEntities();
        void focusCameraOnSelected(const std::shared_ptr<Camera> &camera);
        glm::vec2 toScenePos(const glm::vec2 &mousePos,
                             const std::shared_ptr<Camera> &camera) const;

        float getNextZCoord();

        bool
        dispatchEvent(SceneEvent &evt,
                      const std::shared_ptr<Camera> &camera,
                      const std::shared_ptr<Core::Viewport::ViewportContext>
                          &viewportCtx);

        void onLeftMouse(bool isPressed,
                         const std::shared_ptr<Camera> &camera,
                         const std::shared_ptr<Core::Viewport::ViewportContext>
                             &viewportCtx);

        void
        onMiddleMouse(bool isPressed,
                      const std::shared_ptr<Camera> &camera,
                      const std::shared_ptr<Core::Viewport::ViewportContext>
                          &viewportCtx);

        void onMouseMove(const glm::vec2 &pos,
                         const std::shared_ptr<Camera> &camera,
                         const std::shared_ptr<Core::Viewport::ViewportContext>
                             &viewportCtx);

      private:
        void initLayers(const View2D &view);

        glm::vec2 getViewportMousePos(const glm::vec2 &mousePos,
                                      const glm::vec2 &viewportPos) const;

      private:
        glm::vec2 m_size;
        std::shared_ptr<Camera> m_camera = nullptr;

        SceneState m_state;

        SceneMode m_sceneMode = SceneMode::general;

        static constexpr float m_zIncrement = 0.001f;
        float m_compZCoord = m_zIncrement;

        TimeMs m_frameTimeStep = {};

        bool m_isDestroyed = false;
        bool m_isFirstFrame = true;
        bool m_layersInited = false;

        std::vector<std::unique_ptr<ISceneLayer>> m_sceneLayers;
        ScreenSpaceOverlayLayer *m_screenSpaceOverlayLayer = nullptr;
    };
} // namespace Bess::Canvas
