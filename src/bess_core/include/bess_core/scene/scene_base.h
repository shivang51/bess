#pragma once

#include "common/bess_api.h"

#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "bess_core/viewport.h"
#include "common/bess_assert.h"
#include "common/bess_uuid.h"
#include "common/class_helpers.h"
#include "common/types.h"
#include "entt/entt.hpp"
#include <algorithm>
#include <memory>

namespace Bess::SimEngine {
    class SimulationEngine;
} // namespace Bess::SimEngine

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

} // namespace Bess::Canvas

namespace Bess::Core::Canvas {
    using Transform = ::Bess::Canvas::Transform;
    using View2D = ::Bess::Canvas::View2D;

    struct BESS_API SceneStateError {
        enum class Type : uint8_t {
            none,
            entityNotFound,
            entityExists,
            parentNotFound,
            invalidReparenting,
            invalidEntity,
            unknown
        } type = Type::none;

        std::string msg;

        static SceneStateError none() {
            return {Type::none, ""};
        }

        bool hasError() const {
            return type != Type::none;
        }

        bool operator==(const SceneStateError &other) const {
            return type == other.type && msg == other.msg;
        }

        bool operator!=(const SceneStateError &other) const {
            return !(*this == other);
        }

        bool operator!() const {
            return !hasError();
        }
    };

    class BESS_API ISceneState {
      public:
        ISceneState() = default;
        virtual ~ISceneState();

        ISceneState(const ISceneState &) = delete;
        ISceneState &operator=(const ISceneState &) = delete;

      public:
        virtual void init();
        virtual void destroy();
        virtual void clear();

        // O(1) lookup backed by EnTT Id lifecycle hooks.
        [[nodiscard]] entt::entity findEntity(const UUID &id) const;

        // Refreshes the UUID->entity index for an entity whose Id component
        // bytes were rewritten in place (e.g., during undo/redo restore).
        void reindexEntity(entt::entity ent);

        [[nodiscard]] const HashMap<UUID, entt::entity> &
        getEntityIndex() const noexcept {
            return m_entityIndex;
        }

        // temporary will hide latter
        entt::registry &getRegistry() {
            return m_registry;
        }

        const entt::registry &getRegistry() const {
            return m_registry;
        }

      private:
        void attachIndexHooks();
        void detachIndexHooks();
        void onIdConstruct(entt::registry &reg, entt::entity ent);
        void onIdUpdate(entt::registry &reg, entt::entity ent);
        void onIdDestroy(entt::registry &reg, entt::entity ent);

      private:
        UUID m_uuid;
        entt::registry m_registry;
        HashMap<UUID, entt::entity> m_entityIndex;
        HashMap<entt::entity, UUID> m_entityToId;
        bool m_hooksAttached = false;
    };

    class SceneUISystem;

    class BESS_API ISceneBase {
      public:
        ISceneBase() = default;
        virtual ~ISceneBase() = default;

        ISceneBase(const ISceneBase &) = delete;
        ISceneBase &operator=(const ISceneBase &) = delete;

      public:
        virtual void init() = 0;

        virtual void preInit();
        virtual void postInit();

        virtual void destroy() = 0;

        virtual void preDestroy();
        virtual void postDestroy();

        virtual void update(TimeMs ts) = 0;
        virtual void draw(View2D &view) = 0;

        virtual void clear();

        virtual void invalidateExtensionCaches() {
        }

        virtual SceneUISystem *getUISystem() {
            return nullptr;
        }

        MAKE_GETTER_SETTER(std::shared_ptr<ISceneState>,
                           SceneState,
                           m_sceneState)

        MAKE_GETTER_SETTER(UUID, SceneId, m_uuid)
        MAKE_GETTER_SETTER(UUID, ParentSceneId, m_parentSceneId)
        MAKE_GETTER_SETTER(UUID, ModuleEntityId, m_moduleEntityId)

        [[nodiscard]] bool isRootScene() const noexcept {
            return m_parentSceneId == UUID::null;
        }

      protected:
        UUID m_uuid;
        UUID m_parentSceneId = UUID::null;
        UUID m_moduleEntityId = UUID::null;
        std::shared_ptr<ISceneState> m_sceneState = nullptr;
    };
} // namespace Bess::Core::Canvas
