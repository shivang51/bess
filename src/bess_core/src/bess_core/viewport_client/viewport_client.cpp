#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "entt/entity/fwd.hpp"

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

        auto &reg = m_attachedScene->getSceneState()->getRegistry();

        const auto hoveredView = reg.view<Canvas::EnttComp::EntityHovered>();

        entt::entity prevHoveredEntity = entt::null;

        if (hoveredView.size() > 0) {
            prevHoveredEntity = *hoveredView.begin();
        }

        reg.clear<Canvas::EnttComp::EntityHovered>();
        reg.clear<Canvas::EnttComp::ParentHovered>();

        if (pickingId.isValid()) {
            const auto entity = (entt::entity)pickingId.runtimeId;

            if (reg.valid(entity)) {
                auto &comp =
                    reg.emplace_or_replace<Canvas::EnttComp::EntityHovered>(
                        entity);

                if (reg.all_of<Canvas::EnttComp::Parent>(entity)) {
                    const auto &parent =
                        reg.get<Canvas::EnttComp::Parent>(entity);
                    if (reg.valid(parent.entId)) {
                        reg.emplace_or_replace<Canvas::EnttComp::ParentHovered>(
                            parent.entId, entity);
                    }
                }
            } else {
                BESS_WARN("Picked entity {} is not valid in the registry",
                          (uint32_t)entity);
            }

            if (reg.valid(entity)) {
                auto anim = reg.try_get<Canvas::EnttComp::Animations>(entity);
                if (anim && prevHoveredEntity != entity &&
                    anim->anims.contains("OnHover")) {
                    auto hoverAnim = anim->anims.at("OnHover");
                    hoverAnim->play(true);
                }

                if (anim && prevHoveredEntity != entity &&
                    anim->anims.contains("OnHoverLeave")) {
                    auto hoverLaveAnim = anim->anims.at("OnHoverLeave");
                    hoverLaveAnim->stop();
                }
            }

            if (reg.valid(prevHoveredEntity)) {
                auto anim = reg.try_get<Canvas::EnttComp::Animations>(
                    prevHoveredEntity);
                if (anim && prevHoveredEntity != entity &&
                    anim->anims.contains("OnHover")) {
                    auto hoverAnim = anim->anims.at("OnHover");
                    hoverAnim->stop();
                }

                if (anim && prevHoveredEntity != entity &&
                    anim->anims.contains("OnHoverLeave")) {
                    auto hoverLaveAnim = anim->anims.at("OnHoverLeave");
                    hoverLaveAnim->play(true);
                }
            }
        } else {
            if (reg.valid(prevHoveredEntity)) {
                auto anim = reg.try_get<Canvas::EnttComp::Animations>(
                    prevHoveredEntity);
                if (anim && anim->anims.contains("OnHover")) {
                    auto hoverAnim = anim->anims.at("OnHover");
                    hoverAnim->stop();
                }

                if (anim && anim->anims.contains("OnHoverLeave")) {
                    auto hoverLaveAnim = anim->anims.at("OnHoverLeave");
                    hoverLaveAnim->play(true);
                }
            }
        }
    }
} // namespace Bess::Core
