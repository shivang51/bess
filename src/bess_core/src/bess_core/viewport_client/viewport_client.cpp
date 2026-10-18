#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "entt/entity/fwd.hpp"

namespace Bess::Core {
    void ViewportClient::init() {
        m_prevFrameState = {};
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

    void ViewportClient::update(TimeMs ts,
                                const Canvas::ViewportUpdateContext &ctx) {
        auto inputSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();

        const bool isCtrlPressed = inputSystem->isCtrlPressed();
        const bool isShiftPressed = inputSystem->isShiftPressed();
        const bool isAltPressed = inputSystem->isAltPressed();
        const auto &frameInputState = inputSystem->getFrameInpState();

        auto viewportCtx = ctx.viewportCtx;
        auto camera = ctx.camera;

        // Convert window pos viewport relative pos
        auto toVpPos = [&viewportCtx](const glm::vec2 &pos) -> glm::vec2 {
            return {
                pos.x - viewportCtx->transform.pos.x,
                pos.y - viewportCtx->transform.pos.y,
            };
        };

        if (frameInputState.hasMouseMoved) {
            const auto &mouseMoveState = inputSystem->getMouseMoveState();
            const auto viewportPos = toVpPos(mouseMoveState.pos);
            const auto worldPos = camera->toWorldPos(viewportPos);

            viewportCtx->inputCtx.dMousePos =
                worldPos - camera->toWorldPos(viewportCtx->inputCtx.mousePos);
            viewportCtx->inputCtx.mousePos = viewportPos;
        }

        Core::Renderer::PickingReadbackResult pickingResult;
        if (ctx.renderer->tryGetPickingIds(pickingResult) &&
            !pickingResult.empty()) {
            viewportCtx->inputCtx.pickingId = pickingResult.firstOrInvalid();
        }

        const auto &pickingId = viewportCtx->inputCtx.pickingId;

        updateHoverState(ctx, pickingId);

        m_prevFrameState.prevPickingId = pickingId;
    }

    void
    ViewportClient::updateHoverState(const Canvas::ViewportUpdateContext &ctx,
                                     const PickingId &pickingId) {

        // If pickingId did not change, no need to update hover state
        if (m_prevFrameState.prevPickingId == pickingId) {
            return;
        }

        auto &reg = m_attachedScene->getSceneState()->getRegistry();
        const auto prevEntity =
            (entt::entity)m_prevFrameState.prevPickingId.runtimeId;

        // Remove hover state from previous entity if it was valid
        if (m_prevFrameState.prevPickingId.isValid() && reg.valid(prevEntity)) {
            reg.remove<Canvas::ECS::Comps::EntityHovered>(prevEntity);
        }

        const auto newEntity = (entt::entity)pickingId.runtimeId;

        // Add hover state to new entity if it is valid
        if (pickingId.isValid() && reg.valid(newEntity)) {
            reg.emplace_or_replace<Canvas::ECS::Comps::EntityHovered>(
                newEntity);
        }
    }
} // namespace Bess::Core
