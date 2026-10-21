#pragma once

#include "bess_core/scene/scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/entt_systems.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "entt/entity/fwd.hpp"
#include <memory>

/// Will be responsible to deliver events, picking ids, etc
/// to attached scene.
namespace Bess::Core {

    using ViewportUpdateContext = ::Bess::Canvas::ViewportUpdateContext;

    class ViewportClient {
      public:
        ViewportClient() = default;

        void init();

        void shutdown();

        void destroy();

        void attachScene(const std::shared_ptr<Canvas::ISceneBase> &scene);

        void update(TimeMs ts, const ViewportUpdateContext &ctx);

      private:
        void updateHoverState(const ViewportUpdateContext &ctx);

        void handelInput(const ViewportUpdateContext &ctx);

        void handelMouseMove(const ViewportUpdateContext &ctx);
        void handelMouseWheel(const ViewportUpdateContext &ctx);

        void handelLeftMouseAction(const MouseButtonAction &action);
        void handelRightMouseAction(const MouseButtonAction &action);
        void handelMiddleMouseAction(const MouseButtonAction &action);

      private:
        std::shared_ptr<Canvas::ISceneBase> m_attachedScene = nullptr;

        struct FrameState {
            PickingId pickingId = PickingId::invalid();
            bool leftMousePressed = false;
            bool middleMousePressed = false;
            bool rightMousePressed = false;
        } m_prevFrameState = {};

        struct DragState {
            bool isActive = false;
            // pair is of  Transform* and offset (vec2) from the camera
            std::vector<std::pair<entt::entity, glm::vec2>> ents;

            void reset() {
                isActive = false;
                ents.clear();
            }
        } dragState = {};

        FrameState m_frameState = {};

        Canvas::ECS::Systems::AnimationSystem m_animSystem;
    };
} // namespace Bess::Core
