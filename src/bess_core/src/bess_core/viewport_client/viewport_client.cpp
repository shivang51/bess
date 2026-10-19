#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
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

        m_attachedScene = scene;
        m_animSystem.attachToScene(scene);
    }

    void ViewportClient::update(TimeMs ts, const ViewportUpdateContext &ctx) {

        Core::Renderer::PickingReadbackResult pickingResult;
        const bool gotPicking =
            ctx.renderer && ctx.pickingTexture != 0 &&
            ctx.renderer->tryGetPickingIds(ctx.pickingTexture, pickingResult) &&
            !pickingResult.empty();
        if (gotPicking && ctx.isFocused) {
            ctx.viewportCtx->inputCtx.pickingId =
                pickingResult.firstOrInvalid();
        } else if (!ctx.isFocused) {
            ctx.viewportCtx->inputCtx.pickingId = PickingId::invalid();
        }

        const auto &pickingId = ctx.viewportCtx->inputCtx.pickingId;
        m_frameState.pickingId = pickingId;

        updateHoverState(ctx);

        handelInput(ctx);

        m_prevFrameState = m_frameState;
        m_frameState = {};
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
                metaKeyState = ActionSystem::MetaKey::ctrl;
            }
            if (isShiftPressed) {
                metaKeyState = ActionSystem::MetaKey::shift;
            }
            if (isAltPressed) {
                metaKeyState = ActionSystem::MetaKey::alt;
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
            handeledByAction = actionSubSystem->executeAction(triggerHash);
        }

        if (handeledByAction) {
            return;
        }
    }

    void
    ViewportClient::handelLeftMouseAction(const MouseButtonAction &action) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();
        const auto &frameInputState = inputSubSystem->getFrameInpState();

        const auto &pickingId = m_frameState.pickingId;

        const auto entity = (entt::entity)pickingId.runtimeId;

        auto &reg = m_attachedScene->getSceneState()->getRegistry();

        const bool isEntValid = pickingId.isValid() && reg.valid(entity);

        if (action == MouseButtonAction::press) {
            if (!isEntValid) {
                reg.clear<Canvas::ECS::Comps::Selected>();
            }
        }
    }

} // namespace Bess::Core
