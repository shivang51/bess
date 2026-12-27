#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "component_catalog.h"
#include "entt/entity/fwd.hpp"

#include <algorithm>
#include <optional>

namespace Bess::Core {
    namespace {
        bool isSelectableEntity(const entt::registry &reg, entt::entity ent) {
            return ent != entt::null && reg.valid(ent) &&
                   !reg.all_of<Canvas::ECS::Comps::Port>(ent) &&
                   !reg.all_of<Canvas::ECS::Comps::Parent>(ent);
        }

        float getStartPortHitRadius() {
            return ::Bess::Canvas::Styles::simCompStyles.slotRadius + 1.5f;
        }

        float getWiringSnapRadius(const ViewportUpdateContext &ctx) {
            const float slotRadius =
                ::Bess::Canvas::Styles::simCompStyles.slotRadius;
            const float zoom =
                ctx.camera ? std::max(ctx.camera->getZoom(), 0.25f) : 1.f;
            const float base = std::max(slotRadius * 1.8f, 9.f / zoom);
            return std::clamp(base, slotRadius * 1.8f, 9.5f);
        }

        entt::entity resolvePortEntity(
            const Canvas::ISceneState &sceneState,
            entt::registry &reg,
            const PickingId &pickingId,
            const glm::vec2 &mouseWorld,
            const UUID &excludePortId,
            float hitRadius,
            std::optional<::Bess::SimEngine::PortDirection> preferredDir =
                std::nullopt) {
            if (pickingId.isValid()) {
                const auto pickEnt =
                    static_cast<entt::entity>(pickingId.runtimeId);
                if (reg.valid(pickEnt) &&
                    reg.all_of<Canvas::ECS::Comps::Port,
                               Canvas::ECS::Comps::Id>(pickEnt)) {
                    const UUID &pickId =
                        reg.get<Canvas::ECS::Comps::Id>(pickEnt).id;
                    if (excludePortId == UUID::null ||
                        pickId != excludePortId) {
                        return pickEnt;
                    }
                }
            }
            return Canvas::ConnectionsV2::findPortAtWorldPos(
                sceneState,
                reg,
                mouseWorld,
                excludePortId,
                hitRadius,
                preferredDir);
        }

        entt::entity resolveJointEntity(const Canvas::ISceneState &sceneState,
                                        entt::registry &reg,
                                        const PickingId &pickingId,
                                        const glm::vec2 &mouseWorld,
                                        const UUID &excludeJointId,
                                        float hitRadius) {
            if (pickingId.isValid()) {
                const auto pickEnt =
                    static_cast<entt::entity>(pickingId.runtimeId);
                if (reg.valid(pickEnt) &&
                    reg.all_of<Canvas::ECS::Comps::ConnectionJoint,
                               Canvas::ECS::Comps::Id>(pickEnt)) {
                    const UUID &pickId =
                        reg.get<Canvas::ECS::Comps::Id>(pickEnt).id;
                    if (excludeJointId == UUID::null ||
                        pickId != excludeJointId) {
                        return pickEnt;
                    }
                }
            }
            return Canvas::ConnectionsV2::findJointAtWorldPos(
                sceneState, reg, mouseWorld, excludeJointId, hitRadius);
        }
    } // namespace
    void ViewportClient::init() {
        m_prevFrameState = {};
        m_frameState = {};
    }

    void ViewportClient::shutdown() {
        if (m_attachedScene != nullptr) {
            m_animSystem.detachFromScene(m_attachedScene);
        }

        m_attachedScene = nullptr;
        m_prevFrameState = {};
        m_entDragState.reset();
        m_selBoxState.reset();
        m_connDragState.reset();
        m_wireSegDragState.reset();
        m_jointDragState.reset();
    }

    void ViewportClient::destroy() {
    }

    void ViewportClient::attachScene(
        const std::shared_ptr<Canvas::ISceneBase> &scene) {
        if (scene == nullptr) {
            BESS_ERROR("Cannot attach null scene to viewport client");
            return;
        }

        if (m_attachedScene != nullptr) {
            m_animSystem.detachFromScene(m_attachedScene);
        }

        m_entDragState.reset();
        m_selBoxState.reset();
        m_connDragState.reset();
        m_wireSegDragState.reset();
        m_jointDragState.reset();
        m_attachedScene = scene;
        m_animSystem.attachToScene(scene);
    }

    void ViewportClient::update(TimeMs ts, const ViewportUpdateContext &ctx) {
        if (!ctx.isFocused) {
            if (m_connDragState.isActive) {
                cancelConnectionPreview(ctx);
            }
            m_jointDragState.reset();
            ctx.viewportCtx->inputCtx.pickingId = PickingId::invalid();
            return;
        }

        Core::Renderer::PickingReadbackResult pickingResult;
        const bool gotPicking =
            ctx.renderer && ctx.pickingTexture != 0 &&
            ctx.renderer->tryGetPickingIds(ctx.pickingTexture, pickingResult) &&
            !pickingResult.empty();

        if (gotPicking) {
            ctx.viewportCtx->inputCtx.pickingId =
                pickingResult.firstOrInvalid();
        }

        const auto &pickingId = ctx.viewportCtx->inputCtx.pickingId;
        m_frameState.pickingId = pickingId;

        if (pickingResult.ids.size() > 1 && m_selBoxState.shouldSelEntities) {
            HashSet<uint32_t> selectedRuntimeIds;
            auto &reg = m_attachedScene->getSceneState()->getRegistry();
            for (const auto id : pickingResult.ids) {
                const auto ent = (entt::entity)id.runtimeId;
                if (isSelectableEntity(reg, ent)) {
                    selectedRuntimeIds.insert(id.runtimeId);
                }
            }

            for (const auto &runtimeId : selectedRuntimeIds) {
                const auto ent = (entt::entity)runtimeId;
                reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
            }
            m_selBoxState.shouldSelEntities = false;
        }

        updateHoverState(ctx);

        handelInput(ctx);

        if (m_connDragState.isActive) {
            updateConnectionPreview(ctx);
        } else if (ctx.viewportCtx && ctx.viewportCtx->connDrawCtx.isActive) {
            ctx.viewportCtx->connDrawCtx.reset();
            ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::none;
        }

        m_prevFrameState = m_frameState;
        m_frameState = {};

        if (m_selBoxState.shouldInitReadback) {
            auto &selBoxCtx = ctx.viewportCtx->selBoxCtx;
            selBoxCtx.queueSelInNextFrame = true;
            selBoxCtx.draw = false;
            selBoxCtx.start = m_selBoxState.startPos;
            selBoxCtx.end = m_selBoxState.endPos;

            m_selBoxState.resetReadback();

            m_selBoxState.shouldSelEntities = true;
        } else if (m_selBoxState.isDragActive) {
            auto &selBoxCtx = ctx.viewportCtx->selBoxCtx;
            selBoxCtx.draw = true;
            selBoxCtx.start = m_selBoxState.startPos;
            selBoxCtx.end = m_selBoxState.endPos;
        }
    }

    void ViewportClient::updateHoverState(const ViewportUpdateContext &ctx) {
        const auto &pickingId = m_frameState.pickingId;
        auto &reg = m_attachedScene->getSceneState()->getRegistry();

        const auto newEntity = (entt::entity)pickingId.runtimeId;
        const bool newValid = pickingId.isValid() && reg.valid(newEntity);

        if (m_prevFrameState.pickingId.runtimeId == pickingId.runtimeId &&
            m_prevFrameState.pickingId.isValid() == pickingId.isValid()) {
            if (newValid) {
                if (auto *hov =
                        reg.try_get<Canvas::ECS::Comps::EntityHovered>(
                            newEntity)) {
                    hov->pickingInfo = pickingId.info;
                }
            }
        } else {
            const auto prevEntity =
                (entt::entity)m_prevFrameState.pickingId.runtimeId;
            if (m_prevFrameState.pickingId.isValid() && reg.valid(prevEntity) &&
                reg.all_of<Canvas::ECS::Comps::EntityHovered>(prevEntity)) {
                reg.remove<Canvas::ECS::Comps::EntityHovered>(prevEntity);
            }

            if (newValid) {
                reg.emplace_or_replace<Canvas::ECS::Comps::EntityHovered>(
                    newEntity,
                    m_attachedScene->getSceneId(),
                    pickingId.info);
            }
        }

        if (newValid && ctx.viewportCtx) {
            if (reg.all_of<Canvas::ECS::Comps::Port>(newEntity)) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);
            } else if (reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(
                           newEntity)) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    m_connDragState.isActive ? Viewport::SceneCursor::pointer
                                             : Viewport::SceneCursor::move,
                    2);
            } else if (const auto *conn =
                           reg.try_get<Canvas::ECS::Comps::Connection>(
                               newEntity)) {
                const auto *cache =
                    reg.try_get<Canvas::ECS::Comps::ConnectionRouteCache>(
                        newEntity);
                bool isVertical = false;
                if (cache &&
                    Canvas::ConnectionsV2::getWireSegmentOrientation(
                        cache->points,
                        conn->routeMode,
                        pickingId.info,
                        isVertical)) {
                    ctx.viewportCtx->inputCtx.requestCursor(
                        isVertical ? Viewport::SceneCursor::resizeHorizontal
                                   : Viewport::SceneCursor::resizeVertical,
                        2);
                } else {
                    ctx.viewportCtx->inputCtx.requestCursor(
                        Viewport::SceneCursor::pointer, 1);
                }
            }
        }
    }

    namespace {

        ActionSystem::MetaKey
        getMetaKeyState(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            const bool isCtrlPressed = inputSubSystem->isCtrlPressed();
            const bool isShiftPressed = inputSubSystem->isShiftPressed();
            const bool isAltPressed = inputSubSystem->isAltPressed();

            ActionSystem::MetaKey metaKeyState = ActionSystem::MetaKey::none;

            if (isCtrlPressed) {
                metaKeyState |= ActionSystem::MetaKey::ctrl;
            }
            if (isShiftPressed) {
                metaKeyState |= ActionSystem::MetaKey::shift;
            }
            if (isAltPressed) {
                metaKeyState |= ActionSystem::MetaKey::alt;
            }

            return metaKeyState;
        }

        ActionSystem::ActionTrigger
        formTrigger(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            const auto &frameInputState = inputSubSystem->getFrameInpState();

            ActionSystem::MetaKey metaKeyState =
                getMetaKeyState(inputSubSystem);
            ActionSystem::ActionTrigger trigger =
                ActionSystem::ActionTrigger::newTrigger();
            trigger.withMetaKey(metaKeyState);

            if (frameInputState.hasKeyEvent) {
                const auto &keyEvt = frameInputState.keyboardEvents.front();
                trigger.withKey(keyEvt.key.key);
                trigger.withKeyAction(keyEvt.key.action);
            }

            if (frameInputState.hasMouseMoved) {
            }

            if (frameInputState.hasMouseWheelScrolled) {
            }

            if (frameInputState.hasMouseBtnEvent) {
                const auto &mouseState = frameInputState.mouseBtnState;
                trigger.withMouse(mouseState.button, mouseState.action);
            }

            trigger.scope = ActionSystem::ActionScope::scene;

            return trigger;
        }
    } // namespace

    void ViewportClient::handelInput(const ViewportUpdateContext &ctx) {
        const PickingId &pickingId = m_frameState.pickingId;

        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();

        if (!inputSubSystem) {
            return;
        }

        const auto &frameInputState = inputSubSystem->getFrameInpState();
        if (m_connDragState.isActive && frameInputState.hasKeyEvent) {
            const auto &keyEvt = frameInputState.keyboardEvents.front();
            if (keyEvt.key.key == KeyCode::escape &&
                keyEvt.key.action == KeyAction::press) {
                cancelConnectionPreview(ctx);
                return;
            }
        }

        const auto actionSubSystem =
            GAppContext::getInstance()
                .getSubSystem<ActionSystem::ActionSubSystem>();

        bool handeledByAction = false;
        if (actionSubSystem) {
            const uint64_t triggerHash = formTrigger(inputSubSystem).toUint64();

            if (actionSubSystem->hasAction(triggerHash)) {
                ActionSystem::ActionExecCtx actionCtx;
                actionCtx.projCtx.projSession =
                    GAppContext::getInstance().getSubSystem<ProjectSession>();
                actionCtx.sceneCtx.state =
                    m_attachedScene->getSceneState().get();
                actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();

                handeledByAction =
                    actionSubSystem->executeAction(triggerHash, actionCtx);
            }
        }

        if (handeledByAction) {
            return;
        }

        if (frameInputState.hasMouseBtnEvent) {
            const auto &mouseBtn = frameInputState.mouseBtnState.button;
            const auto &mouseAction = frameInputState.mouseBtnState.action;

            // Check if comp will handle this
            bool handled = false;
            auto &reg = m_attachedScene->getSceneState()->getRegistry();
            entt::entity entity =
                (entt::entity)m_frameState.pickingId.runtimeId;
            const bool isValidEntt =
                m_frameState.pickingId.isValid() && reg.valid((entity));

            if (isValidEntt) {
                auto *mouseIntr =
                    reg.try_get<Canvas::ECS::Comps::MouseEvents>(entity);
                if (mouseIntr && mouseIntr->onMouseButton) {
                    handled = mouseIntr->onMouseButton(
                        inputSubSystem->getMouseMoveState().pos,
                        mouseBtn,
                        mouseAction,
                        pickingId);
                }
            }

            if (!handled) {
                if (mouseBtn == MouseButton::left) {
                    handelLeftMouseAction(mouseAction, ctx);
                } else if (mouseBtn == MouseButton::right) {
                    handelRightMouseAction(mouseAction, ctx);
                } else if (mouseBtn == MouseButton::middle) {
                    handelMiddleMouseAction(mouseAction);
                }
            }
        }

        if (frameInputState.hasMouseMoved) {
            // Check if comp will handle this
            bool handled = false;
            auto &reg = m_attachedScene->getSceneState()->getRegistry();
            entt::entity entity =
                (entt::entity)m_frameState.pickingId.runtimeId;
            const bool isValidEntt =
                m_frameState.pickingId.isValid() && reg.valid((entity));
            if (isValidEntt) {
                auto *mouseIntr =
                    reg.try_get<Canvas::ECS::Comps::MouseEvents>(entity);
                if (mouseIntr && mouseIntr->onMouseMove) {
                    handled = mouseIntr->onMouseMove(
                        inputSubSystem->getMouseMoveState().pos,
                        inputSubSystem->getMouseMoveState().delta,
                        pickingId);
                }
            }

            if (!handled) {
                handelMouseMove(ctx);
            }
        }

        if (frameInputState.hasMouseWheelScrolled) {
            // Check if comp will handle this
            bool handled = false;
            auto &reg = m_attachedScene->getSceneState()->getRegistry();
            entt::entity entity =
                (entt::entity)m_frameState.pickingId.runtimeId;
            const bool isValidEntt =
                m_frameState.pickingId.isValid() && reg.valid((entity));
            if (isValidEntt) {
                auto *mouseIntr =
                    reg.try_get<Canvas::ECS::Comps::MouseEvents>(entity);
                if (mouseIntr && mouseIntr->onMouseWheel) {
                    handled = mouseIntr->onMouseWheel(
                        inputSubSystem->getMouseWheelState().pos,
                        inputSubSystem->getMouseWheelState().offset,
                        pickingId);
                }
            }

            if (!handled) {
                handelMouseWheel(ctx);
            }
        }
    }

    void ViewportClient::handelMouseMove(const ViewportUpdateContext &ctx) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();

        auto &reg = m_attachedScene->getSceneState()->getRegistry();
        entt::entity entity = (entt::entity)m_frameState.pickingId.runtimeId;
        const bool isValidEntt =
            m_frameState.pickingId.isValid() && reg.valid((entity));

        const bool isDragable =
            isValidEntt && reg.all_of<Canvas::ECS::Comps::Dragable>(entity);

        if (inputSubSystem->isMouseBtnPressed(MouseButton::middle)) {
            const auto &mouseMove = inputSubSystem->getMouseMoveState();
            ctx.camera->incrementPos(-mouseMove.delta);
            if (m_connDragState.isActive) {
                updateConnectionPreview(ctx);
            }
            return;
        }

        if (m_connDragState.isActive) {
            const glm::vec2 mouseScreen = ctx.viewportCtx->inputCtx.mousePos;
            if (glm::length(mouseScreen - m_connDragState.startScreenPos) >
                6.f) {
                m_connDragState.draggedAway = true;
            }
            updateConnectionPreview(ctx);
            return;
        }

        if (m_jointDragState.isPending || m_jointDragState.isSliding) {
            auto *sceneState = m_attachedScene->getSceneState().get();
            if (!m_jointDragState.isSliding) {
                const glm::vec2 mouseScreen =
                    ctx.viewportCtx->inputCtx.mousePos;
                if (glm::length(mouseScreen -
                                m_jointDragState.startScreenPos) > 5.f) {
                    m_jointDragState.isSliding = true;
                    if (auto sess = GAppContext::getInstance()
                                        .getSubSystem<ProjectSession>()) {
                        if (auto txn = sess->getSubSystem<ProjectTxV2>()) {
                            m_jointDragState.txnCtx =
                                txn->begin(m_attachedScene->getSceneId());
                            m_jointDragState.txnChange =
                                m_jointDragState.txnCtx.initChange<
                                    Canvas::ECS::Comps::ConnectionJoint>(
                                    m_jointDragState.jointId,
                                    ChangeType::update);
                        }
                    }
                }
            }

            if (m_jointDragState.isSliding &&
                reg.valid(m_jointDragState.jointEnt)) {
                if (auto *joint =
                        reg.try_get<Canvas::ECS::Comps::ConnectionJoint>(
                            m_jointDragState.jointEnt)) {
                    const entt::entity hostEnt =
                        sceneState->findEntity(joint->hostConnectionId);
                    if (hostEnt != entt::null && reg.valid(hostEnt) &&
                        Canvas::ConnectionsV2::ensureConnectionRoute(
                            *sceneState, reg, hostEnt)) {
                        const auto &hostConn =
                            reg.get<Canvas::ECS::Comps::Connection>(hostEnt);
                        const auto &hostCache =
                            reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(
                                hostEnt);
                        const glm::vec2 mouseWorld = ctx.camera->toWorldPos(
                            ctx.viewportCtx->inputCtx.mousePos);
                        uint32_t newSegIdx = joint->segIdx;
                        float newT = joint->t;
                        glm::vec2 snappedPt{0.f};
                        if (Canvas::ConnectionsV2::projectPointOntoRoute(
                                hostCache.points,
                                hostConn.routeMode,
                                mouseWorld,
                                newSegIdx,
                                newT,
                                snappedPt)) {
                            joint->segIdx = newSegIdx;
                            joint->t = std::clamp(newT, 0.04f, 0.96f);
                            if (auto *tf =
                                    reg.try_get<Canvas::ECS::Comps::Transform>(
                                        m_jointDragState.jointEnt)) {
                                tf->position =
                                    glm::vec3(snappedPt, tf->position.z);
                            }
                        }
                    }
                }
            }
            return;
        }

        if (m_wireSegDragState.isActive) {
            const glm::vec2 mouseWorld =
                ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
            if (reg.valid(m_wireSegDragState.connEnt)) {
                if (auto *conn = reg.try_get<Canvas::ECS::Comps::Connection>(
                        m_wireSegDragState.connEnt)) {
                    const glm::vec2 delta =
                        mouseWorld - m_wireSegDragState.startMouseWorld;
                    const float axisDelta =
                        m_wireSegDragState.isVerticalSeg ? delta.x : delta.y;
                    if (std::abs(axisDelta) > 0.5f) {
                        m_wireSegDragState.moved = true;
                    }
                    Canvas::ConnectionsV2::applyWireSegmentDragDelta(
                        *conn,
                        m_wireSegDragState.activeSegIdx,
                        axisDelta,
                        m_wireSegDragState.initialPrevDelta,
                        m_wireSegDragState.initialNextDelta,
                        m_wireSegDragState.hasNextCompensate);
                }
            }
            return;
        }

        if (!m_selBoxState.isDragActive && !m_entDragState.isActive &&
            isValidEntt && reg.all_of<Canvas::ECS::Comps::Connection>(entity) &&
            reg.all_of<Canvas::ECS::Comps::Id>(entity) &&
            inputSubSystem->isMouseBtnPressed(MouseButton::left) &&
            glm::length(inputSubSystem->getMouseMoveState().delta) > 0.1f) {
            auto *sceneState = m_attachedScene->getSceneState().get();
            auto &conn = reg.get<Canvas::ECS::Comps::Connection>(entity);
            bool isVertical = false;
            if (conn.routeMode ==
                    Canvas::ECS::Comps::WireRouteMode::orthogonal &&
                Canvas::ConnectionsV2::ensureConnectionRoute(
                    *sceneState, reg, entity)) {
                const auto &cache =
                    reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(entity);
                const uint32_t segIdx = m_frameState.pickingId.info;
                if (Canvas::ConnectionsV2::getWireSegmentOrientation(
                        cache.points, conn.routeMode, segIdx, isVertical)) {
                    const UUID connId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    const entt::entity startEp =
                        sceneState->findEntity(conn.startPortId);
                    const bool startIsJoint =
                        startEp != entt::null && reg.valid(startEp) &&
                        reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(
                            startEp);

                    m_wireSegDragState.reset();
                    if (auto sess = GAppContext::getInstance()
                                        .getSubSystem<ProjectSession>()) {
                        if (auto txn = sess->getSubSystem<ProjectTxV2>()) {
                            m_wireSegDragState.txnCtx =
                                txn->begin(m_attachedScene->getSceneId());
                            m_wireSegDragState.txnChange =
                                m_wireSegDragState.txnCtx.initChange<
                                    Canvas::ECS::Comps::Connection>(
                                    connId, ChangeType::update);
                            for (const UUID &jointId : conn.joints) {
                                const entt::entity jEnt =
                                    sceneState->findEntity(jointId);
                                if (jEnt != entt::null && reg.valid(jEnt)) {
                                    auto jChange =
                                        m_wireSegDragState.txnCtx.initChange<
                                            Canvas::ECS::Comps::ConnectionJoint>(
                                            jointId, ChangeType::update);
                                    m_wireSegDragState.jointTxnChanges
                                        .emplace_back(jEnt, std::move(jChange));
                                }
                            }
                        }
                    }

                    const auto prep =
                        Canvas::ConnectionsV2::prepareWireSegmentDrag(
                            conn, cache.points, segIdx, startIsJoint);
                    if (!prep.valid) {
                        m_wireSegDragState.reset();
                        return;
                    }

                    if (prep.insertedAtFront > 0) {
                        for (const UUID &jointId : conn.joints) {
                            const entt::entity jEnt =
                                sceneState->findEntity(jointId);
                            if (jEnt != entt::null && reg.valid(jEnt)) {
                                if (auto *joint = reg.try_get<
                                        Canvas::ECS::Comps::ConnectionJoint>(
                                        jEnt)) {
                                    joint->segIdx += prep.insertedAtFront;
                                }
                            }
                        }
                    }

                    m_wireSegDragState.isActive = true;
                    m_wireSegDragState.moved = true;
                    m_wireSegDragState.connEnt = entity;
                    m_wireSegDragState.connId = connId;
                    m_wireSegDragState.activeSegIdx = prep.activeSegIdx;
                    m_wireSegDragState.isVerticalSeg = prep.isVerticalSeg;
                    m_wireSegDragState.startMouseWorld =
                        ctx.camera->toWorldPos(
                            ctx.viewportCtx->inputCtx.mousePos);
                    m_wireSegDragState.initialPrevDelta =
                        conn.segments[prep.activeSegIdx - 1].delta;
                    m_wireSegDragState.hasNextCompensate =
                        static_cast<size_t>(prep.activeSegIdx + 1) + 1 <
                        conn.segments.size();
                    m_wireSegDragState.initialNextDelta =
                        m_wireSegDragState.hasNextCompensate
                            ? conn.segments[prep.activeSegIdx + 1].delta
                            : 0.f;
                    return;
                }
            }
        }

        if ((!isValidEntt || m_selBoxState.isDragActive) &&
                   inputSubSystem->isMouseBtnPressed(
                       MouseButton::left)) { // Handle selection box drag

            const auto &mousePos = ctx.viewportCtx->inputCtx.mousePos;

            if (!m_selBoxState.isDragActive) {
                m_selBoxState.reset();
                m_selBoxState.startPos = mousePos;
                m_selBoxState.isDragActive = true;
            }

            m_selBoxState.endPos = mousePos;

        } else if ((m_entDragState.isActive || isDragable) &&
                   inputSubSystem->isMouseBtnPressed(
                       MouseButton::left)) { // If entity is valid and mouse
                                             // left is pressed while moving

            const auto &mousePos =
                ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);

            if (!m_entDragState.isActive) {
                m_entDragState.reset();
                m_entDragState.isActive = true;
                m_entDragState.startMouseWorldPos = mousePos;

                auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>();
                auto txn = sess ? sess->getSubSystem<ProjectTxV2>() : nullptr;
                if (txn) {
                    m_entDragState.txnCtx =
                        txn->begin(m_attachedScene->getSceneId());
                }

                auto selView = reg.group<Canvas::ECS::Comps::Selected,
                                         Canvas::ECS::Comps::Transform,
                                         Canvas::ECS::Comps::Dragable>();
                for (const auto &ent : selView) {
                    auto &transform =
                        selView.get<Canvas::ECS::Comps::Transform>(ent);
                    auto offset = glm::vec2(transform.position) - mousePos;
                    m_entDragState.ents.emplace_back(ent, offset);

                    if (m_entDragState.txnCtx.started) {
                        if (auto *idComp =
                                reg.try_get<Canvas::ECS::Comps::Id>(ent)) {
                            auto change = m_entDragState.txnCtx.initChange<
                                Canvas::ECS::Comps::Transform>(
                                idComp->id, ChangeType::update);
                            m_entDragState.txnChanges.emplace_back(
                                ent, std::move(change));
                        }
                    }
                }
            }

            if (glm::length(mousePos - m_entDragState.startMouseWorldPos) >
                0.001f) {
                m_entDragState.moved = true;
            }

            for (auto &[ent, offset] : m_entDragState.ents) {
                auto &transform = reg.get<Canvas::ECS::Comps::Transform>(ent);
                transform.position =
                    glm::vec3(mousePos + offset, transform.position.z);
            }
        }
    }

    void ViewportClient::handelMouseWheel(const ViewportUpdateContext &ctx) {

        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();

        const auto &frameInputState = inputSubSystem->getFrameInpState();

        const auto &mouseWheel = inputSubSystem->getMouseWheelState();
        const auto &delta = mouseWheel.offset;

        if (inputSubSystem->isCtrlPressed()) {
            const auto pos = ctx.viewportCtx->inputCtx.mousePos;
            ctx.camera->incrementZoomToPoint(ctx.camera->toWorldPos(pos),
                                             delta.y * 0.1f);
        } else {
            glm::vec2 dPos = delta;
            dPos *= 10.f / ctx.camera->getZoom() * -1.f;
            ctx.camera->incrementPos(dPos);
        }

        if (m_connDragState.isActive) {
            updateConnectionPreview(ctx);
        }
    }

    void ViewportClient::handelLeftMouseAction(
        const MouseButtonAction &action, const ViewportUpdateContext &ctx) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();

        const bool isCtrlPressed = inputSubSystem->isCtrlPressed();
        const auto &pickingId = m_frameState.pickingId;

        const auto entity = (entt::entity)pickingId.runtimeId;

        auto *sceneState = m_attachedScene->getSceneState().get();
        auto &reg = sceneState->getRegistry();

        const bool isEntValid = pickingId.isValid() && reg.valid(entity);
        const glm::vec2 mouseWorld =
            (ctx.camera && ctx.viewportCtx)
                ? ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos)
                : glm::vec2(0.f);

        m_frameState.leftMousePressed = action == MouseButtonAction::press;

        auto tryConnectTo = [&](const UUID &targetEndpointId) {
            auto actionSubSystem =
                GAppContext::getInstance()
                    .getSubSystem<ActionSystem::ActionSubSystem>();
            if (!actionSubSystem) {
                return;
            }

            Canvas::ConnectionsV2::ConnectPortsUserData userData;
            userData.portAId = m_connDragState.startPortId;
            userData.portBId = targetEndpointId;

            ActionSystem::ActionExecCtx actionCtx;
            actionCtx.projCtx.projSession =
                GAppContext::getInstance().getSubSystem<ProjectSession>();
            actionCtx.sceneCtx.state = sceneState;
            actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
            actionCtx.userData = &userData;

            actionSubSystem->executeAction("scene.connect_ports", actionCtx);
        };

        auto tryCreateJointAndConnect = [&](const UUID &hostConnId,
                                            uint32_t segIdx,
                                            float t) {
            auto actionSubSystem =
                GAppContext::getInstance()
                    .getSubSystem<ActionSystem::ActionSubSystem>();
            if (!actionSubSystem) {
                return;
            }

            Canvas::ConnectionsV2::CreateJointUserData userData;
            userData.hostConnId = hostConnId;
            userData.segIdx = segIdx;
            userData.t = t;
            userData.inputPortId = m_connDragState.startPortId;

            ActionSystem::ActionExecCtx actionCtx;
            actionCtx.projCtx.projSession =
                GAppContext::getInstance().getSubSystem<ProjectSession>();
            actionCtx.sceneCtx.state = sceneState;
            actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
            actionCtx.userData = &userData;

            actionSubSystem->executeAction("scene.create_joint_and_connect",
                                           actionCtx);
        };

        auto tryCreateStandaloneJoint = [&](const UUID &hostConnId,
                                            uint32_t segIdx,
                                            float t) {
            auto actionSubSystem =
                GAppContext::getInstance()
                    .getSubSystem<ActionSystem::ActionSubSystem>();
            if (!actionSubSystem) {
                return;
            }

            Canvas::ConnectionsV2::CreateJointUserData userData;
            userData.hostConnId = hostConnId;
            userData.segIdx = segIdx;
            userData.t = t;

            ActionSystem::ActionExecCtx actionCtx;
            actionCtx.projCtx.projSession =
                GAppContext::getInstance().getSubSystem<ProjectSession>();
            actionCtx.sceneCtx.state = sceneState;
            actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
            actionCtx.userData = &userData;

            actionSubSystem->executeAction("scene.create_joint", actionCtx);
        };

        if (m_connDragState.isActive) {
            const auto preferredDir =
                m_connDragState.isStartOutput
                    ? ::Bess::SimEngine::PortDirection::input
                    : ::Bess::SimEngine::PortDirection::output;
            const float snapRadius = getWiringSnapRadius(ctx);

            auto tryCompleteTargetAtCursor = [&]() -> bool {
                const entt::entity targetPortEnt = resolvePortEntity(
                    *sceneState,
                    reg,
                    pickingId,
                    mouseWorld,
                    m_connDragState.startPortId,
                    snapRadius,
                    preferredDir);
                if (targetPortEnt != entt::null) {
                    const UUID targetPortId =
                        reg.get<Canvas::ECS::Comps::Id>(targetPortEnt).id;
                    tryConnectTo(targetPortId);
                    return true;
                }

                if (!m_connDragState.isStartOutput) {
                    const entt::entity targetJointEnt = resolveJointEntity(
                        *sceneState,
                        reg,
                        pickingId,
                        mouseWorld,
                        m_connDragState.startPortId,
                        snapRadius);
                    if (targetJointEnt != entt::null) {
                        const UUID targetJointId =
                            reg.get<Canvas::ECS::Comps::Id>(targetJointEnt).id;
                        tryConnectTo(targetJointId);
                        return true;
                    }

                    if (isEntValid &&
                        reg.all_of<Canvas::ECS::Comps::Connection,
                                   Canvas::ECS::Comps::Id>(entity) &&
                        Canvas::ConnectionsV2::ensureConnectionRoute(
                            *sceneState, reg, entity)) {
                        const auto &hostConn =
                            reg.get<Canvas::ECS::Comps::Connection>(entity);
                        const auto &hostCache =
                            reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(
                                entity);
                        uint32_t projSeg = 0;
                        float projT = 0.5f;
                        glm::vec2 closestPt{0.f};
                        if (Canvas::ConnectionsV2::projectPointOntoRoute(
                                hostCache.points,
                                hostConn.routeMode,
                                mouseWorld,
                                projSeg,
                                projT,
                                closestPt)) {
                            const UUID hostConnId =
                                reg.get<Canvas::ECS::Comps::Id>(entity).id;
                            tryCreateJointAndConnect(
                                hostConnId,
                                projSeg,
                                std::clamp(projT, 0.06f, 0.94f));
                            return true;
                        }
                    }
                }
                return false;
            };

            if (action == MouseButtonAction::press ||
                action == MouseButtonAction::doubleClick) {
                if (tryCompleteTargetAtCursor()) {
                    cancelConnectionPreview(ctx);
                    return;
                }

                const entt::entity clickedAnyPort = resolvePortEntity(
                    *sceneState,
                    reg,
                    pickingId,
                    mouseWorld,
                    UUID::null,
                    getStartPortHitRadius());
                const entt::entity clickedAnyJoint = resolveJointEntity(
                    *sceneState,
                    reg,
                    pickingId,
                    mouseWorld,
                    UUID::null,
                    getStartPortHitRadius() + 1.f);
                const bool clickedStartEndpoint =
                    (clickedAnyPort != entt::null &&
                     reg.get<Canvas::ECS::Comps::Id>(clickedAnyPort).id ==
                         m_connDragState.startPortId) ||
                    (clickedAnyJoint != entt::null &&
                     reg.get<Canvas::ECS::Comps::Id>(clickedAnyJoint).id ==
                         m_connDragState.startPortId);
                cancelConnectionPreview(ctx);
                if (clickedStartEndpoint ||
                    action == MouseButtonAction::doubleClick) {
                    return;
                }
                // Fall through on press so clicking empty canvas/gate updates
                // selection naturally.
            } else if (action == MouseButtonAction::release) {
                if (tryCompleteTargetAtCursor()) {
                    cancelConnectionPreview(ctx);
                } else if (m_connDragState.draggedAway) {
                    cancelConnectionPreview(ctx);
                }
                // Released on same port without dragging away: stay active for
                // click-to-connect UX.
                return;
            }
        } else if (action == MouseButtonAction::press) {
            const entt::entity startPortEnt = resolvePortEntity(
                *sceneState,
                reg,
                pickingId,
                mouseWorld,
                UUID::null,
                getStartPortHitRadius());
            if (startPortEnt != entt::null) {
                const UUID clickedPortId =
                    reg.get<Canvas::ECS::Comps::Id>(startPortEnt).id;
                const auto &port =
                    reg.get<Canvas::ECS::Comps::Port>(startPortEnt);
                m_connDragState.reset();
                m_connDragState.isActive = true;
                m_connDragState.startPortId = clickedPortId;
                m_connDragState.isStartOutput =
                    port.dir == ::Bess::SimEngine::PortDirection::output;
                m_connDragState.startScreenPos =
                    ctx.viewportCtx->inputCtx.mousePos;
                updateConnectionPreview(ctx);
                return;
            }

            const entt::entity jointEnt = resolveJointEntity(
                *sceneState,
                reg,
                pickingId,
                mouseWorld,
                UUID::null,
                getStartPortHitRadius() + 1.f);
            if (jointEnt != entt::null) {
                if (isCtrlPressed) {
                    if (reg.all_of<Canvas::ECS::Comps::Selected>(jointEnt)) {
                        reg.remove<Canvas::ECS::Comps::Selected>(jointEnt);
                    } else {
                        reg.emplace<Canvas::ECS::Comps::Selected>(jointEnt);
                    }
                } else {
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                        jointEnt);
                }

                m_jointDragState.reset();
                m_jointDragState.isPending = true;
                m_jointDragState.jointEnt = jointEnt;
                m_jointDragState.jointId =
                    reg.get<Canvas::ECS::Comps::Id>(jointEnt).id;
                m_jointDragState.startScreenPos =
                    ctx.viewportCtx->inputCtx.mousePos;
                return;
            }

            if (inputSubSystem->isAltPressed() && isEntValid &&
                reg.all_of<Canvas::ECS::Comps::Connection,
                           Canvas::ECS::Comps::Id>(entity) &&
                Canvas::ConnectionsV2::ensureConnectionRoute(
                    *sceneState, reg, entity)) {
                const auto &hostConn =
                    reg.get<Canvas::ECS::Comps::Connection>(entity);
                const auto &hostCache =
                    reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(entity);
                uint32_t projSeg = 0;
                float projT = 0.5f;
                glm::vec2 closestPt{0.f};
                if (Canvas::ConnectionsV2::projectPointOntoRoute(
                        hostCache.points,
                        hostConn.routeMode,
                        mouseWorld,
                        projSeg,
                        projT,
                        closestPt)) {
                    const UUID hostConnId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    tryCreateStandaloneJoint(
                        hostConnId, projSeg, std::clamp(projT, 0.06f, 0.94f));
                    return;
                }
            }
        }

        const size_t selCount = reg.view<Canvas::ECS::Comps::Selected>().size();

        if (action == MouseButtonAction::press) {
            // Clear selection if invlaid zone is clicked
            if (!isEntValid) {
                reg.clear<Canvas::ECS::Comps::Selected>();
            } else if (isSelectableEntity(reg, entity)) {
                if (isCtrlPressed) {
                    // Toggle selection if ctrl is pressed
                    const bool isSelected =
                        reg.all_of<Canvas::ECS::Comps::Selected>(entity);

                    if (isSelected) {
                        reg.remove<Canvas::ECS::Comps::Selected>(entity);
                    } else {
                        reg.emplace<Canvas::ECS::Comps::Selected>(entity);
                    }
                } else if (selCount <= 1) { // Only do clear selection on
                                            // release, for good drag UX
                    // Clear selection if ctrl is not pressed
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                        entity);
                }
            }
        } else if (action == MouseButtonAction::doubleClick) {
            // For better UX, I am toggeling on double click as well if ctrl is
            // pressed. Makes it feel blazing fast
            if (isCtrlPressed && isSelectableEntity(reg, entity)) {
                // Toggle selection if ctrl is pressed
                const bool isSelected =
                    reg.all_of<Canvas::ECS::Comps::Selected>(entity);

                if (isSelected) {
                    reg.remove<Canvas::ECS::Comps::Selected>(entity);
                } else {
                    reg.emplace<Canvas::ECS::Comps::Selected>(entity);
                }
            } else if (!isCtrlPressed && isEntValid) {
                if (auto *conn = reg.try_get<Canvas::ECS::Comps::Connection>(
                        entity);
                    conn && reg.all_of<Canvas::ECS::Comps::Id>(entity)) {
                    const UUID connId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;

                    std::vector<std::pair<UUID, glm::vec2>> prevJoints;
                    prevJoints.reserve(conn->joints.size());
                    for (const UUID &jointId : conn->joints) {
                        const entt::entity jEnt =
                            sceneState->findEntity(jointId);
                        if (jEnt != entt::null && reg.valid(jEnt)) {
                            const glm::vec3 p =
                                Canvas::ConnectionsV2::getJointWorldPos(
                                    *sceneState, reg, jEnt);
                            prevJoints.emplace_back(
                                jointId, glm::vec2(p.x, p.y));
                        }
                    }

                    auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>();
                    auto txn =
                        sess ? sess->getSubSystem<ProjectTxV2>() : nullptr;
                    TxnContext txnCtx;
                    TxnChange change;
                    if (txn) {
                        txnCtx = txn->begin(m_attachedScene->getSceneId());
                        change =
                            txnCtx.initChange<Canvas::ECS::Comps::Connection>(
                                connId, ChangeType::update);
                    }

                    if (conn->hasCustomSegments) {
                        conn->hasCustomSegments = false;
                        conn->segments.clear();
                    } else {
                        conn->routeMode =
                            conn->routeMode ==
                                    Canvas::ECS::Comps::WireRouteMode::orthogonal
                                ? Canvas::ECS::Comps::WireRouteMode::bezier
                                : Canvas::ECS::Comps::WireRouteMode::orthogonal;
                    }

                    if (txn) {
                        change.valPtr = conn;
                        txnCtx.submitChange(change);
                    }

                    Canvas::ConnectionsV2::reprojectConnectionJoints(
                        *sceneState,
                        reg,
                        entity,
                        prevJoints,
                        txn ? &txnCtx : nullptr);

                    if (txn) {
                        txn->end(txnCtx);
                    }
                    return;
                }

                if (const auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(
                            entity);
                    handle && handle->simId != UUID::null && handle->def &&
                    handle->def->getBehaviorType() ==
                        ::Bess::SimEngine::ComponentBehaviorType::input) {
                    if (auto sess = GAppContext::getInstance()
                                        .getSubSystem<ProjectSession>()) {
                        auto &sim = sess->sim();
                        const ::Bess::SimEngine::PortRef outRef{
                            .componentId = handle->simId,
                            .direction =
                                ::Bess::SimEngine::PortDirection::output,
                            .signalKind =
                                ::Bess::SimEngine::SignalKind::digital,
                            .index = 0,
                        };
                        const bool isHigh =
                            sim.getPortState(outRef).getLogicState() ==
                            ::Bess::SimEngine::LogicState::high;
                        sim.setOutputPortState(
                            handle->simId,
                            0,
                            isHigh ? ::Bess::SimEngine::LogicState::low
                                   : ::Bess::SimEngine::LogicState::high);
                    }
                    return;
                }
            }
        } else if (action == MouseButtonAction::release) {
            if (m_jointDragState.isPending || m_jointDragState.isSliding) {
                if (m_jointDragState.isSliding) {
                    if (m_jointDragState.txnCtx.started &&
                        reg.valid(m_jointDragState.jointEnt)) {
                        if (auto sess = GAppContext::getInstance()
                                            .getSubSystem<ProjectSession>()) {
                            if (auto txn = sess->getSubSystem<ProjectTxV2>()) {
                                if (auto *joint = reg.try_get<
                                        Canvas::ECS::Comps::ConnectionJoint>(
                                        m_jointDragState.jointEnt)) {
                                    m_jointDragState.txnChange.valPtr = joint;
                                    m_jointDragState.txnCtx.submitChange(
                                        m_jointDragState.txnChange);
                                    txn->end(m_jointDragState.txnCtx);
                                }
                            }
                        }
                    }
                    m_jointDragState.reset();
                } else {
                    const UUID clickedJointId = m_jointDragState.jointId;
                    m_jointDragState.reset();
                    if (!isCtrlPressed && clickedJointId != UUID::null) {
                        m_connDragState.reset();
                        m_connDragState.isActive = true;
                        m_connDragState.startPortId = clickedJointId;
                        m_connDragState.isStartOutput = true;
                        m_connDragState.startScreenPos =
                            ctx.viewportCtx->inputCtx.mousePos;
                        updateConnectionPreview(ctx);
                    }
                }
                return;
            }

            if (m_wireSegDragState.isActive) {
                if (m_wireSegDragState.moved &&
                    m_wireSegDragState.txnCtx.started &&
                    reg.valid(m_wireSegDragState.connEnt)) {
                    if (auto sess = GAppContext::getInstance()
                                        .getSubSystem<ProjectSession>()) {
                        if (auto txn = sess->getSubSystem<ProjectTxV2>()) {
                            if (auto *conn =
                                    reg.try_get<Canvas::ECS::Comps::Connection>(
                                        m_wireSegDragState.connEnt)) {
                                m_wireSegDragState.txnChange.valPtr = conn;
                                m_wireSegDragState.txnCtx.submitChange(
                                    m_wireSegDragState.txnChange);
                                for (auto &[jEnt, jChange] :
                                     m_wireSegDragState.jointTxnChanges) {
                                    if (reg.valid(jEnt)) {
                                        if (auto *joint = reg.try_get<
                                                Canvas::ECS::Comps::
                                                    ConnectionJoint>(jEnt)) {
                                            jChange.valPtr = joint;
                                            m_wireSegDragState.txnCtx
                                                .submitChange(jChange);
                                        }
                                    }
                                }
                                txn->end(m_wireSegDragState.txnCtx);
                            }
                        }
                    }
                }
                m_wireSegDragState.reset();
                return;
            }

            if (m_selBoxState.isDragActive) {
                m_selBoxState.shouldInitReadback = true;
            } else if (isSelectableEntity(reg, entity) && !isCtrlPressed &&
                       selCount > 1 && !m_entDragState.isActive) {
                // Clear selection if ctrl is not pressed
                reg.clear<Canvas::ECS::Comps::Selected>();
                reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(entity);
            }

            if (m_entDragState.isActive) {
                if (m_entDragState.moved && m_entDragState.txnCtx.started &&
                    !m_entDragState.txnChanges.empty()) {
                    auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>();
                    auto txn =
                        sess ? sess->getSubSystem<ProjectTxV2>() : nullptr;
                    if (txn) {
                        for (auto &[ent, change] : m_entDragState.txnChanges) {
                            if (reg.valid(ent)) {
                                if (auto *transform = reg.try_get<
                                        Canvas::ECS::Comps::Transform>(ent)) {
                                    change.valPtr = transform;
                                    m_entDragState.txnCtx.submitChange(change);
                                }
                            }
                        }
                        txn->end(m_entDragState.txnCtx);
                    }
                }
                m_entDragState.reset();
            }

            if (m_selBoxState.isDragActive) {
                m_selBoxState.resetDrag();
            }
        }
    }

    void ViewportClient::handelRightMouseAction(
        const MouseButtonAction &action, const ViewportUpdateContext &ctx) {
        if (action == MouseButtonAction::press && m_connDragState.isActive) {
            cancelConnectionPreview(ctx);
            return;
        }

        const auto actionSubSystem =
            GAppContext::getInstance()
                .getSubSystem<ActionSystem::ActionSubSystem>();
        if (!actionSubSystem) {
            return;
        }

        if (action == MouseButtonAction::press) {
            // Context menu / right-click actions will be wired here.
        }
    }

    void
    ViewportClient::handelMiddleMouseAction(const MouseButtonAction &action) {
        m_frameState.middleMousePressed = action == MouseButtonAction::press;
    }

    void
    ViewportClient::updateConnectionPreview(const ViewportUpdateContext &ctx) {
        if (!m_attachedScene || !m_attachedScene->getSceneState() ||
            !ctx.viewportCtx || !ctx.camera) {
            return;
        }

        auto *sceneState = m_attachedScene->getSceneState().get();
        auto &reg = sceneState->getRegistry();
        const entt::entity startEnt =
            sceneState->findEntity(m_connDragState.startPortId);
        const bool startIsPort =
            startEnt != entt::null && reg.valid(startEnt) &&
            reg.all_of<Canvas::ECS::Comps::Port>(startEnt);
        const bool startIsJoint =
            startEnt != entt::null && reg.valid(startEnt) &&
            reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(startEnt);
        if (!startIsPort && !startIsJoint) {
            cancelConnectionPreview(ctx);
            return;
        }

        auto &connCtx = ctx.viewportCtx->connDrawCtx;
        connCtx.isActive = true;
        connCtx.startCompId = m_connDragState.startPortId;
        connCtx.isStartOutput = m_connDragState.isStartOutput;
        ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::connection;

        const glm::vec3 startWorld3 =
            Canvas::ConnectionsV2::getEndpointWorldPos(
                *sceneState, reg, startEnt);
        connCtx.startWorldPos = {startWorld3.x, startWorld3.y};
        connCtx.startParentPos = {0.f, 0.f};
        connCtx.startParentSize = {0.f, 0.f};
        if (startIsPort) {
            Canvas::ConnectionsV2::getPortParentBounds(*sceneState,
                                                       reg,
                                                       startEnt,
                                                       connCtx.startParentPos,
                                                       connCtx.startParentSize);
        }

        connCtx.hasHoverTarget = false;
        connCtx.canConnectTarget = false;
        connCtx.isHoveringWireForJoint = false;
        connCtx.endParentPos = {0.f, 0.f};
        connCtx.endParentSize = {0.f, 0.f};

        const glm::vec2 mouseWorld =
            ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
        const auto preferredDir =
            m_connDragState.isStartOutput
                ? ::Bess::SimEngine::PortDirection::input
                : ::Bess::SimEngine::PortDirection::output;
        const float snapRadius = getWiringSnapRadius(ctx);

        const entt::entity hoverPortEnt = resolvePortEntity(
            *sceneState,
            reg,
            m_frameState.pickingId,
            mouseWorld,
            m_connDragState.startPortId,
            snapRadius,
            preferredDir);
        if (hoverPortEnt != entt::null) {
            const UUID targetId =
                reg.get<Canvas::ECS::Comps::Id>(hoverPortEnt).id;
            const glm::vec3 targetWorld3 =
                Canvas::ConnectionsV2::getEntityWorldPos(
                    *sceneState, reg, hoverPortEnt);
            connCtx.endWorldPos = {targetWorld3.x, targetWorld3.y};
            Canvas::ConnectionsV2::getPortParentBounds(
                *sceneState,
                reg,
                hoverPortEnt,
                connCtx.endParentPos,
                connCtx.endParentSize);
            connCtx.hasHoverTarget = true;
            ctx.viewportCtx->inputCtx.requestCursor(
                Viewport::SceneCursor::pointer, 2);

            if (auto sess = GAppContext::getInstance()
                                .getSubSystem<ProjectSession>()) {
                const auto [ok, _] =
                    Canvas::ConnectionsV2::canConnectEndpoints(
                        *sceneState,
                        sess->sim(),
                        m_connDragState.startPortId,
                        targetId);
                connCtx.canConnectTarget = ok;
            }
            return;
        }

        if (!m_connDragState.isStartOutput) {
            const entt::entity hoverJointEnt = resolveJointEntity(
                *sceneState,
                reg,
                m_frameState.pickingId,
                mouseWorld,
                m_connDragState.startPortId,
                snapRadius);
            if (hoverJointEnt != entt::null) {
                const UUID targetId =
                    reg.get<Canvas::ECS::Comps::Id>(hoverJointEnt).id;
                const glm::vec3 targetWorld3 =
                    Canvas::ConnectionsV2::getJointWorldPos(
                        *sceneState, reg, hoverJointEnt);
                connCtx.endWorldPos = {targetWorld3.x, targetWorld3.y};
                connCtx.hasHoverTarget = true;
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);

                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    const auto [ok, _] =
                        Canvas::ConnectionsV2::canConnectEndpoints(
                            *sceneState,
                            sess->sim(),
                            m_connDragState.startPortId,
                            targetId);
                    connCtx.canConnectTarget = ok;
                }
                return;
            }

            if (m_frameState.pickingId.isValid()) {
                const entt::entity hoverConnEnt =
                    static_cast<entt::entity>(m_frameState.pickingId.runtimeId);
                if (reg.valid(hoverConnEnt) &&
                    reg.all_of<Canvas::ECS::Comps::Connection,
                               Canvas::ECS::Comps::Id>(hoverConnEnt) &&
                    Canvas::ConnectionsV2::ensureConnectionRoute(
                        *sceneState, reg, hoverConnEnt)) {
                    const auto &hostConn =
                        reg.get<Canvas::ECS::Comps::Connection>(hoverConnEnt);
                    const auto &hostCache =
                        reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(
                            hoverConnEnt);
                    uint32_t projSeg = 0;
                    float projT = 0.5f;
                    glm::vec2 closestPt{0.f};
                    if (Canvas::ConnectionsV2::projectPointOntoRoute(
                            hostCache.points,
                            hostConn.routeMode,
                            mouseWorld,
                            projSeg,
                            projT,
                            closestPt)) {
                        const float clampedT = std::clamp(projT, 0.06f, 0.94f);
                        const glm::vec2 snappedPt =
                            Canvas::ConnectionsV2::evalRoutePoint(
                                hostCache.points,
                                hostConn.routeMode,
                                projSeg,
                                clampedT);
                        const UUID hostConnId =
                            reg.get<Canvas::ECS::Comps::Id>(hoverConnEnt).id;
                        connCtx.endWorldPos = snappedPt;
                        connCtx.hasHoverTarget = true;
                        connCtx.isHoveringWireForJoint = true;
                        ctx.viewportCtx->inputCtx.requestCursor(
                            Viewport::SceneCursor::pointer, 2);

                        if (auto sess = GAppContext::getInstance()
                                            .getSubSystem<ProjectSession>()) {
                            const auto [ok, _] =
                                Canvas::ConnectionsV2::
                                    canConnectPortToConnection(
                                        *sceneState,
                                        sess->sim(),
                                        m_connDragState.startPortId,
                                        hostConnId);
                            connCtx.canConnectTarget = ok;
                        }
                        return;
                    }
                }
            }
        }

        connCtx.endWorldPos = mouseWorld;
    }

    void
    ViewportClient::cancelConnectionPreview(const ViewportUpdateContext &ctx) {
        m_connDragState.reset();
        if (ctx.viewportCtx) {
            ctx.viewportCtx->connDrawCtx.reset();
            if (ctx.viewportCtx->drawMode ==
                Viewport::ViewportDrawMode::connection) {
                ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::none;
            }
        }
    }

} // namespace Bess::Core
