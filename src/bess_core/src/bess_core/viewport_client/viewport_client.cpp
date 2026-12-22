#include "bess_core/viewport_client/viewport_client.h"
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
                    handelLeftMouseAction(mouseAction);
                } else if (mouseBtn == MouseButton::right) {
                    handelRightMouseAction(mouseAction);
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
            const auto &frameInputState = inputSubSystem->getFrameInpState();

            const auto &mouseMove = inputSubSystem->getMouseMoveState();
            ctx.camera->incrementPos(-mouseMove.delta);
        } else if ((!isValidEntt || m_selBoxState.isDragActive) &&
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

    void
    ViewportClient::handelLeftMouseAction(const MouseButtonAction &action) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();
        const auto &frameInputState = inputSubSystem->getFrameInpState();

        const bool isCtrlPressed = inputSubSystem->isCtrlPressed();
        const auto &pickingId = m_frameState.pickingId;

        const auto entity = (entt::entity)pickingId.runtimeId;

        auto &reg = m_attachedScene->getSceneState()->getRegistry();

        const bool isEntValid = pickingId.isValid() && reg.valid(entity);

        m_frameState.leftMousePressed = action == MouseButtonAction::press;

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

    void
    ViewportClient::handelRightMouseAction(const MouseButtonAction &action) {
        const auto actionSubSystem =
            GAppContext::getInstance()
                .getSubSystem<ActionSystem::ActionSubSystem>();
        if (!actionSubSystem) {
            return;
        }

        if (action == MouseButtonAction::press) {
            // constexpr auto actionName =
            // ActionSystem::Actions::AddCompAction::Name;
            // const auto *action = actionSubSystem->getAction(actionName);
            // if (action) {
            //     ActionSystem::ActionExecCtx ctx;
            //     ctx.sceneCtx.state = m_attachedScene->getSceneState().get();
            //     ctx.sceneCtx.sceneId = m_attachedScene->getSceneId();
            //
            //     ActionSystem::Actions::AddCompAction::UserData data{};
            //     data.compDef =
            //     ::Bess::SimEngine::ComponentCatalog::instance()
            //                        .getComponentDefinition("AND Gate")
            //                        ->clone();
            //
            //     ctx.userData = &data;
            //
            //     actionSubSystem->executeAction(actionName, ctx);
            // }
        }
    }

    void
    ViewportClient::handelMiddleMouseAction(const MouseButtonAction &action) {
        m_frameState.middleMousePressed = action == MouseButtonAction::press;
    }

} // namespace Bess::Core
