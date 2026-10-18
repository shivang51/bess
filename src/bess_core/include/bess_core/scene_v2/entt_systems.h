#pragma once

#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "entt/entt.hpp"

namespace Bess::Core::ECS::Systems {

    class BESS_API ISystem {
      public:
        ISystem() = default;
        virtual ~ISystem() = default;

        virtual void
        attachToScene(const std::shared_ptr<Canvas::ISceneBase> &scene) = 0;

        virtual void
        detachFromScene(const std::shared_ptr<Canvas::ISceneBase> &scene) = 0;
    };

    class BESS_API AnimationSystem : ISystem {
      public:
        AnimationSystem() = default;
        ~AnimationSystem() override = default;

        void onHoverEnter(entt::registry &reg, entt::entity entity) {
            auto anim = reg.try_get<Canvas::ECS::Comps::Animations>(entity);

            if (anim) {
                anim->playAndStopOthers(m_sceneId, "OnHoverEnter");
            }
        }

        void onHoverLeave(entt::registry &reg, entt::entity entity) {
            auto anim = reg.try_get<Canvas::ECS::Comps::Animations>(entity);

            if (anim) {
                anim->playAndStopOthers(m_sceneId, "OnHoverLeave");
            }
        }

        void attachToScene(
            const std::shared_ptr<Canvas::ISceneBase> &scene) override {
            m_sceneId = scene->getSceneId();
            const auto &sceneState = scene->getSceneState();

            if (!sceneState) {
                BESS_ERROR("Scene state is null for AnimationSystem");
                return;
            }

            auto &reg = sceneState->getRegistry();

            reg.on_construct<Canvas::ECS::Comps::EntityHovered>()
                .connect<&AnimationSystem::onHoverEnter>(this);

            reg.on_destroy<Canvas::ECS::Comps::EntityHovered>()
                .connect<&AnimationSystem::onHoverLeave>(this);
        }

        void detachFromScene(
            const std::shared_ptr<Canvas::ISceneBase> &scene) override {
            const auto &sceneState = scene->getSceneState();

            if (!sceneState) {
                BESS_ERROR("Scene state is null for AnimationSystem");
                return;
            }

            auto &reg = sceneState->getRegistry();

            reg.on_construct<Canvas::ECS::Comps::EntityHovered>()
                .disconnect<&AnimationSystem::onHoverEnter>(this);

            reg.on_destroy<Canvas::ECS::Comps::EntityHovered>()
                .disconnect<&AnimationSystem::onHoverLeave>(this);
        }

      private:
        UUID m_sceneId;
    };
} // namespace Bess::Core::ECS::Systems
