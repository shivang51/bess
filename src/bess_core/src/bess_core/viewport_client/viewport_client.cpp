#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "component_catalog.h"
#include "entt/entity/fwd.hpp"

namespace Bess::Core {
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
        m_attachedScene = scene;
        m_animSystem.attachToScene(scene);
    }

    void ViewportClient::update(TimeMs ts, const ViewportUpdateContext &ctx) {
        if (!ctx.isFocused) {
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
                if (reg.valid((entt::entity)id.runtimeId)) {
                    selectedRuntimeIds.insert(id.runtimeId);
                }
            }

            for (const auto &runtimeId : selectedRuntimeIds) {
                const auto ent = (entt::entity)runtimeId;
                reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
            }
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

        // If pickingId did not change, no need to update hover state
        if (m_prevFrameState.pickingId == pickingId) {
            return;
        }

        auto &reg = m_attachedScene->getSceneState()->getRegistry();
        const auto prevEntity =
            (entt::entity)m_prevFrameState.pickingId.runtimeId;

        // Remove hover state from previous entity if it was valid
        if (m_prevFrameState.pickingId.isValid() && reg.valid(prevEntity)) {
            reg.remove<Canvas::ECS::Comps::EntityHovered>(prevEntity);
        }

        const auto newEntity = (entt::entity)pickingId.runtimeId;

        // Add hover state to new entity if it is valid
        if (pickingId.isValid() && reg.valid(newEntity)) {
            reg.emplace_or_replace<Canvas::ECS::Comps::EntityHovered>(
                newEntity);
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

        const auto &frameInputState = inputSubSystem->getFrameInpState();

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
        const bool isPortEnt =
            isEntValid && reg.all_of<Canvas::ECS::Comps::Port>(entity) &&
            reg.all_of<Canvas::ECS::Comps::Id>(entity);

        m_frameState.leftMousePressed = action == MouseButtonAction::press;

        auto tryConnectTo = [&](const UUID &targetPortId) {
            auto actionSubSystem =
                GAppContext::getInstance()
                    .getSubSystem<ActionSystem::ActionSubSystem>();
            if (!actionSubSystem) {
                return;
            }

            Canvas::ConnectionsV2::ConnectPortsUserData userData;
            userData.portAId = m_connDragState.startPortId;
            userData.portBId = targetPortId;

            ActionSystem::ActionExecCtx actionCtx;
            actionCtx.projCtx.projSession =
                GAppContext::getInstance().getSubSystem<ProjectSession>();
            actionCtx.sceneCtx.state = sceneState;
            actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
            actionCtx.userData = &userData;

            actionSubSystem->executeAction("scene.connect_ports", actionCtx);
        };

        if (action == MouseButtonAction::press) {
            if (m_connDragState.isActive) {
                if (isPortEnt) {
                    const UUID clickedPortId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    if (clickedPortId != m_connDragState.startPortId) {
                        tryConnectTo(clickedPortId);
                    }
                    cancelConnectionPreview(ctx);
                    return;
                }
                cancelConnectionPreview(ctx);
                // Fall through so clicking empty canvas clears selection.
            } else if (isPortEnt) {
                const UUID clickedPortId =
                    reg.get<Canvas::ECS::Comps::Id>(entity).id;
                const auto &port = reg.get<Canvas::ECS::Comps::Port>(entity);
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
        } else if (action == MouseButtonAction::release) {
            if (m_connDragState.isActive) {
                if (isPortEnt) {
                    const UUID releasedPortId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    if (releasedPortId != m_connDragState.startPortId) {
                        tryConnectTo(releasedPortId);
                        cancelConnectionPreview(ctx);
                    }
                    // Released on same port without dragging to another: stay
                    // active for click-to-connect UX.
                } else if (m_connDragState.draggedAway) {
                    cancelConnectionPreview(ctx);
                }
                return;
            }
        }

        const size_t selCount = reg.view<Canvas::ECS::Comps::Selected>().size();

        if (action == MouseButtonAction::press) {
            // Clear selection if invlaid zone is clicked
            if (!isEntValid) {
                reg.clear<Canvas::ECS::Comps::Selected>();
            } else {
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
            if (isCtrlPressed && isEntValid) {
                // Toggle selection if ctrl is pressed
                const bool isSelected =
                    reg.all_of<Canvas::ECS::Comps::Selected>(entity);

                if (isSelected) {
                    reg.remove<Canvas::ECS::Comps::Selected>(entity);
                } else {
                    reg.emplace<Canvas::ECS::Comps::Selected>(entity);
                }
            }
        } else if (action == MouseButtonAction::release) {
            if (m_selBoxState.isDragActive) {
                m_selBoxState.shouldInitReadback = true;
            } else if (isEntValid && !isCtrlPressed && selCount > 1 &&
                       !m_entDragState.isActive) {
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
        if (startEnt == entt::null || !reg.valid(startEnt) ||
            !reg.all_of<Canvas::ECS::Comps::Port>(startEnt)) {
            cancelConnectionPreview(ctx);
            return;
        }

        auto &connCtx = ctx.viewportCtx->connDrawCtx;
        connCtx.isActive = true;
        connCtx.startCompId = m_connDragState.startPortId;
        connCtx.isStartOutput = m_connDragState.isStartOutput;
        ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::connection;

        const glm::vec3 startWorld3 =
            Canvas::ConnectionsV2::getEntityWorldPos(
                *sceneState, reg, startEnt);
        connCtx.startWorldPos = {startWorld3.x, startWorld3.y};
        connCtx.startParentPos = {0.f, 0.f};
        connCtx.startParentSize = {0.f, 0.f};
        Canvas::ConnectionsV2::getPortParentBounds(*sceneState,
                                                   reg,
                                                   startEnt,
                                                   connCtx.startParentPos,
                                                   connCtx.startParentSize);

        connCtx.hasHoverTarget = false;
        connCtx.canConnectTarget = false;
        connCtx.endParentPos = {0.f, 0.f};
        connCtx.endParentSize = {0.f, 0.f};

        const entt::entity hoverEnt =
            (entt::entity)m_frameState.pickingId.runtimeId;
        if (m_frameState.pickingId.isValid() && reg.valid(hoverEnt) &&
            reg.all_of<Canvas::ECS::Comps::Port>(hoverEnt) &&
            reg.all_of<Canvas::ECS::Comps::Id>(hoverEnt)) {
            const UUID targetId =
                reg.get<Canvas::ECS::Comps::Id>(hoverEnt).id;
            if (targetId != m_connDragState.startPortId) {
                const glm::vec3 targetWorld3 =
                    Canvas::ConnectionsV2::getEntityWorldPos(
                        *sceneState, reg, hoverEnt);
                connCtx.endWorldPos = {targetWorld3.x, targetWorld3.y};
                Canvas::ConnectionsV2::getPortParentBounds(
                    *sceneState,
                    reg,
                    hoverEnt,
                    connCtx.endParentPos,
                    connCtx.endParentSize);
                connCtx.hasHoverTarget = true;

                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    const auto [ok, _] =
                        Canvas::ConnectionsV2::canConnectPortEntities(
                            *sceneState,
                            sess->sim(),
                            m_connDragState.startPortId,
                            targetId);
                    connCtx.canConnectTarget = ok;
                }
                return;
            }
        }

        connCtx.endWorldPos =
            ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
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
