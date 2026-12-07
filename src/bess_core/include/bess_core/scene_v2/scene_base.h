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
        virtual ~ISceneState() = default;

        ISceneState(const ISceneState &) = delete;
        ISceneState &operator=(const ISceneState &) = delete;

      public:
        virtual void init();
        virtual void destroy();
        virtual void clear();

        // temporary will hide latter
        entt::registry &getRegistry() {
            return m_registry;
        }

      private:
        UUID m_uuid;
        entt::registry m_registry;
    };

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

        MAKE_GETTER_SETTER(std::shared_ptr<ISceneState>,
                           SceneState,
                           m_sceneState)

        MAKE_GETTER_SETTER(UUID, SceneId, m_uuid)

      protected:
        UUID m_uuid;
        std::shared_ptr<ISceneState> m_sceneState = nullptr;
    };
} // namespace Bess::Core::Canvas
