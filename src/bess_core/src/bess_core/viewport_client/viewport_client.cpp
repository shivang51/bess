#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/scene.h"
#include "bess_core/sub_systems/input_sub_system.h"

namespace Bess::Core {
    void ViewportClient::init() {
    }

    void ViewportClient::shutdown() {
    }

    void ViewportClient::destroy() {
    }

    void ViewportClient::attachScene(
        const std::shared_ptr<Canvas::ISceneBase> &scene) {
        m_attachedScene = scene;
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

        if (pickingId.isValid()) {
            BESS_TRACE("Picking result: {}", pickingId.runtimeId);
        }
    }
} // namespace Bess::Core
