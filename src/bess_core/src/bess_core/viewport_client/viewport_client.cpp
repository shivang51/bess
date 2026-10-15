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
            viewportCtx->inputCtx.mousePos = worldPos;
        }

        auto &selCtx = ctx.viewportCtx->selBoxCtx;
        auto &request = ctx.viewportCtx->pickingReadbackRequest;

        if (request.active) {
            return;
        }

        if (selCtx.queueSelInNextFrame) {
            selCtx.queueSelInNextFrame = false;
            selCtx.queueForSel = true;
            return;
        }

        if (!selCtx.queueForSel) {
            return;
        }

        selCtx.queueForSel = false;

        const auto viewportSize = ctx.viewportCtx->transform.size;
        const uint32_t width =
            viewportSize.x > 1.f ? static_cast<uint32_t>(viewportSize.x) : 1u;
        const uint32_t height =
            viewportSize.y > 1.f ? static_cast<uint32_t>(viewportSize.y) : 1u;

        const float minX = std::min(selCtx.start.x, selCtx.end.x);
        const float minY = std::min(selCtx.start.y, selCtx.end.y);
        const float maxX = std::max(selCtx.start.x, selCtx.end.x);
        const float maxY = std::max(selCtx.start.y, selCtx.end.y);

        const auto x0 = static_cast<uint32_t>(
            std::clamp(std::floor(minX), 0.f, static_cast<float>(width - 1u)));
        const auto y0 = static_cast<uint32_t>(
            std::clamp(std::floor(minY), 0.f, static_cast<float>(height - 1u)));
        const auto x1 =
            static_cast<uint32_t>(std::clamp(std::ceil(maxX),
                                             static_cast<float>(x0 + 1u),
                                             static_cast<float>(width)));
        const auto y1 =
            static_cast<uint32_t>(std::clamp(std::ceil(maxY),
                                             static_cast<float>(y0 + 1u),
                                             static_cast<float>(height)));

        request = {
            .x = x0,
            .y = y0,
            .width = x1 - x0,
            .height = y1 - y0,
            .active = true,
        };

        // Move in rest of picking logic from the client
    }
} // namespace Bess::Core
