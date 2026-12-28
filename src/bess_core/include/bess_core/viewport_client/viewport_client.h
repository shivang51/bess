#pragma once

#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/entt_systems.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "entt/entity/fwd.hpp"
#include <any>
#include <memory>
#include <string>
#include <variant>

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

        void handelLeftMouseAction(const MouseButtonAction &action,
                                   const ViewportUpdateContext &ctx);
        void handelRightMouseAction(const MouseButtonAction &action,
                                    const ViewportUpdateContext &ctx);
        void handelMiddleMouseAction(const MouseButtonAction &action);

        void updateConnectionPreview(const ViewportUpdateContext &ctx);
        void cancelConnectionPreview(const ViewportUpdateContext &ctx);
        ActionSystem::ActionResult
        executeSceneAction(const std::string &actionName,
                           std::any payload = {});

      private:
        std::shared_ptr<Canvas::ISceneBase> m_attachedScene = nullptr;

        struct FrameState {
            PickingId pickingId = PickingId::invalid();
            bool leftMousePressed = false;
            bool middleMousePressed = false;
            bool rightMousePressed = false;
        } m_prevFrameState = {};

        // Mutually exclusive modal viewport interactions (at most one active).
        struct IdleInteraction {};

        struct EntityDragInteraction {
            bool moved = false;
            glm::vec2 startMouseWorldPos{0.f};
            std::vector<std::pair<entt::entity, glm::vec2>> ents;
            std::vector<std::pair<entt::entity, TxnChange>> txnChanges;
            TxnContext txnCtx = {};
        };

        struct SelBoxInteraction {
            glm::vec2 startPos{0.f};
            glm::vec2 endPos{0.f};
        };

        struct ConnectWireInteraction {
            bool draggedAway = false;
            UUID startPortId = UUID::null;
            bool isStartOutput = true;
            glm::vec2 startScreenPos{0.f};
        };

        struct ProbeAttachInteraction {
            bool draggedAway = false;
            UUID probeId = UUID::null;
            glm::vec2 startScreenPos{0.f};
        };

        struct WireSegDragInteraction {
            bool isPending = false;
            bool isActive = false;
            bool moved = false;
            entt::entity connEnt = entt::null;
            UUID connId = UUID::null;
            uint32_t pendingSegIdx = 0;
            uint32_t activeSegIdx = 0;
            bool isVerticalSeg = false;
            bool hasNextCompensate = false;
            glm::vec2 startScreenPos{0.f};
            glm::vec2 startMouseWorld{0.f};
            float initialPrevDelta = 0.f;
            float initialNextDelta = 0.f;
            TxnContext txnCtx = {};
            TxnChange txnChange = {};
            std::vector<std::pair<entt::entity, TxnChange>> jointTxnChanges;
        };

        struct JointSlideInteraction {
            bool isPending = false;
            bool isSliding = false;
            entt::entity jointEnt = entt::null;
            UUID jointId = UUID::null;
            glm::vec2 startScreenPos{0.f};
            TxnContext txnCtx = {};
            TxnChange txnChange = {};
        };

        struct ImageResizeInteraction {
            bool moved = false;
            entt::entity imgEnt = entt::null;
            UUID imgId = UUID::null;
            uint32_t handleTag = 0;
            glm::vec2 anchorCorner{0.f};
            glm::vec2 startScale{100.f};
            TxnContext txnCtx = {};
            TxnChange txnChange = {};
        };

        using ActiveInteraction = std::variant<IdleInteraction,
                                               EntityDragInteraction,
                                               SelBoxInteraction,
                                               ConnectWireInteraction,
                                               ProbeAttachInteraction,
                                               WireSegDragInteraction,
                                               JointSlideInteraction,
                                               ImageResizeInteraction>;

        ActiveInteraction m_interaction = IdleInteraction{};

        // Async GPU readback handoff for completed marquee box selections.
        bool m_shouldInitSelBoxReadback = false;
        bool m_awaitingSelBoxReadback = false;
        glm::vec2 m_lastSelBoxStart{0.f};
        glm::vec2 m_lastSelBoxEnd{0.f};

        FrameState m_frameState = {};

        Canvas::ECS::Systems::AnimationSystem m_animSystem;
    };
} // namespace Bess::Core
