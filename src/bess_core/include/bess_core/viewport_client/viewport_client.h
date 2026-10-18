#pragma once

#include "bess_core/scene_v2/entt_systems.h"
#include "bess_core/scene_v2/scene_base.h"
#include <memory>

/// Will be responsible to deliver events, picking ids, etc
/// to attached scene.
namespace Bess::Core {

    class ViewportClient {
      public:
        ViewportClient() = default;

        void init();

        void shutdown();

        void destroy();

        void attachScene(const std::shared_ptr<Canvas::ISceneBase> &scene);

        void update(TimeMs ts, const Canvas::ViewportUpdateContext &ctx);

      private:
        void updateHoverState(const Canvas::ViewportUpdateContext &ctx,
                              const PickingId &pickingId);

      private:
        std::shared_ptr<Canvas::ISceneBase> m_attachedScene = nullptr;

        struct PrevFrameState {
            PickingId prevPickingId = PickingId::invalid();
        } m_prevFrameState;

        ECS::Systems::AnimationSystem m_animSystem;
    };
} // namespace Bess::Core
