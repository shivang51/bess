#pragma once

#include "bess_core/scene/scene.h"
#include "common/bess_api.h"

#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "common/bess_uuid.h"
#include "common/class_helpers.h"
#include "common/types.h"
#include "entt/entt.hpp"
#include <memory>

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
