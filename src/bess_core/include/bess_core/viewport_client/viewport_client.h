#pragma once

#include "bess_core/project_session/project_transaction_v2.h"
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

        void handelLeftMouseAction(const MouseButtonAction &action,
                                   const ViewportUpdateContext &ctx);
        void handelRightMouseAction(const MouseButtonAction &action,
                                    const ViewportUpdateContext &ctx);
        void handelMiddleMouseAction(const MouseButtonAction &action);

        void updateConnectionPreview(const ViewportUpdateContext &ctx);
        void cancelConnectionPreview(const ViewportUpdateContext &ctx);

      private:
        std::shared_ptr<Canvas::ISceneBase> m_attachedScene = nullptr;

        struct FrameState {
            PickingId pickingId = PickingId::invalid();
            bool leftMousePressed = false;
            bool middleMousePressed = false;
            bool rightMousePressed = false;
        } m_prevFrameState = {};

        // Handeling drag of entities inside scene.
        struct EntityDragState {
            bool isActive = false;
            bool moved = false;
            glm::vec2 startMouseWorldPos = glm::vec2(0.f);
            // pair is of entity and offset (vec2) from the camera
            std::vector<std::pair<entt::entity, glm::vec2>> ents;
            std::vector<std::pair<entt::entity, TxnChange>> txnChanges;
            TxnContext txnCtx = {};

            void reset() {
                isActive = false;
                moved = false;
                startMouseWorldPos = glm::vec2(0.f);
                ents.clear();
                txnChanges.clear();
                txnCtx = {};
            }
        } m_entDragState = {};

        // Hanels Selection Box state
        // Used for bulk selection primarly.
        struct SelBoxState {
            glm::vec2 startPos = glm::vec2(0.f);
            glm::vec2 endPos = glm::vec2(0.f);

            bool isDragActive = false;
            bool shouldInitReadback = false;
            bool shouldSelEntities = false;

            void reset() {
                isDragActive = false;
                shouldInitReadback = false;
                shouldSelEntities = false;
                startPos = glm::vec2(0.f);
                endPos = glm::vec2(0.f);
            }

            void resetDrag() {
                isDragActive = false;
            }

            void resetReadback() {
                shouldInitReadback = false;
            }
        } m_selBoxState = {};

        struct ConnDragState {
            bool isActive = false;
            bool draggedAway = false;
            UUID startPortId = UUID::null;
            bool isStartOutput = true;
            glm::vec2 startScreenPos{0.f};

            void reset() {
                isActive = false;
                draggedAway = false;
                startPortId = UUID::null;
                isStartOutput = true;
                startScreenPos = {0.f, 0.f};
            }
        } m_connDragState = {};

        struct WireSegDragState {
            bool isActive = false;
            bool moved = false;
            entt::entity connEnt = entt::null;
            UUID connId = UUID::null;
            uint32_t activeSegIdx = 0;
            bool isVerticalSeg = false;
            bool hasNextCompensate = false;
            glm::vec2 startMouseWorld{0.f};
            float initialPrevDelta = 0.f;
            float initialNextDelta = 0.f;
            TxnContext txnCtx = {};
            TxnChange txnChange = {};
            std::vector<std::pair<entt::entity, TxnChange>> jointTxnChanges;

            void reset() {
                isActive = false;
                moved = false;
                connEnt = entt::null;
                connId = UUID::null;
                activeSegIdx = 0;
                isVerticalSeg = false;
                hasNextCompensate = false;
                startMouseWorld = {0.f, 0.f};
                initialPrevDelta = 0.f;
                initialNextDelta = 0.f;
                txnCtx = {};
                txnChange = {};
                jointTxnChanges.clear();
            }
        } m_wireSegDragState = {};

        struct JointDragState {
            bool isPending = false;
            bool isSliding = false;
            entt::entity jointEnt = entt::null;
            UUID jointId = UUID::null;
            glm::vec2 startScreenPos{0.f};
            TxnContext txnCtx = {};
            TxnChange txnChange = {};

            void reset() {
                isPending = false;
                isSliding = false;
                jointEnt = entt::null;
                jointId = UUID::null;
                startScreenPos = {0.f, 0.f};
                txnCtx = {};
                txnChange = {};
            }
        } m_jointDragState = {};

        FrameState m_frameState = {};

        Canvas::ECS::Systems::AnimationSystem m_animSystem;
    };
} // namespace Bess::Core
