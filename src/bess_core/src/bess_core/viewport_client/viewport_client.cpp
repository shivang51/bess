#include "bess_core/viewport_client/viewport_client.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/scene_ui_system.h"
#include "bess_core/scene/schematic_scene.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "component_catalog.h"
#include "entt/entity/fwd.hpp"

#include <algorithm>
#include <optional>

namespace Bess::Core {
    namespace {
        constexpr float kDragStartThresholdPx = 5.f;
        constexpr float kWireDragAwayThresholdPx = 6.f;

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
                std::nullopt,
            bool isSchematic = false) {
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
            if (isSchematic) {
                entt::entity best = entt::null;
                float bestDistSq = hitRadius * hitRadius;
                auto portView = reg.view<Canvas::ECS::Comps::Id,
                                         Canvas::ECS::Comps::Port>();
                for (const entt::entity pEnt : portView) {
                    const auto &p =
                        portView.get<Canvas::ECS::Comps::Port>(pEnt);
                    if (p.isResizeTrigger) {
                        continue;
                    }
                    const UUID &pId =
                        portView.get<Canvas::ECS::Comps::Id>(pEnt).id;
                    if (excludePortId != UUID::null && pId == excludePortId) {
                        continue;
                    }
                    if (preferredDir && p.dir != *preferredDir) {
                        continue;
                    }
                    glm::vec2 tip{0.f};
                    if (!Canvas::SchematicScene::getPortSchematicPos(
                            sceneState, reg, pEnt, tip)) {
                        continue;
                    }
                    const glm::vec2 d = tip - mouseWorld;
                    const float distSq = (d.x * d.x) + (d.y * d.y);
                    if (distSq <= bestDistSq) {
                        bestDistSq = distSq;
                        best = pEnt;
                    }
                }
                return best;
            }
            return Canvas::Connections::findPortAtWorldPos(sceneState,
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
            return Canvas::Connections::findJointAtWorldPos(
                sceneState, reg, mouseWorld, excludeJointId, hitRadius);
        }

        bool resolveActiveConnectionRoute(const Canvas::ISceneState &sceneState,
                                          entt::registry &reg,
                                          entt::entity connEnt,
                                          bool isSchematic,
                                          std::vector<glm::vec2> &outPoints) {
            if (isSchematic) {
                return Canvas::SchematicScene::computeConnectionRoute(
                    sceneState, reg, connEnt, outPoints);
            }
            if (!Canvas::Connections::ensureConnectionRoute(
                    sceneState, reg, connEnt)) {
                return false;
            }
            outPoints =
                reg.get<Canvas::ECS::Comps::ConnectionRouteCache>(connEnt)
                    .points;
            return outPoints.size() >= 2;
        }

        glm::vec2 resolveActiveJointPos(const Canvas::ISceneState &sceneState,
                                        entt::registry &reg,
                                        entt::entity jointEnt,
                                        bool isSchematic) {
            if (isSchematic) {
                return Canvas::SchematicScene::getJointSchematicPos(
                    sceneState, reg, jointEnt);
            }
            const glm::vec3 p = Canvas::Connections::getJointWorldPos(
                sceneState, reg, jointEnt);
            return {p.x, p.y};
        }

        ActionSystem::MetaKey
        getMetaKeyState(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            ActionSystem::MetaKey metaKeyState = ActionSystem::MetaKey::none;
            if (inputSubSystem->isCtrlPressed()) {
                metaKeyState |= ActionSystem::MetaKey::ctrl;
            }
            if (inputSubSystem->isShiftPressed()) {
                metaKeyState |= ActionSystem::MetaKey::shift;
            }
            if (inputSubSystem->isAltPressed()) {
                metaKeyState |= ActionSystem::MetaKey::alt;
            }
            return metaKeyState;
        }

        ActionSystem::ActionTrigger
        formTrigger(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            const auto &frameInputState = inputSubSystem->getFrameInpState();
            ActionSystem::ActionTrigger trigger =
                ActionSystem::ActionTrigger::newTrigger();
            trigger.withMetaKey(getMetaKeyState(inputSubSystem));

            if (frameInputState.hasKeyEvent) {
                const auto &keyEvt = frameInputState.keyboardEvents.front();
                trigger.withKey(keyEvt.key.key);
                trigger.withKeyAction(keyEvt.key.action);
            }
            if (frameInputState.hasMouseBtnEvent) {
                const auto &mouseState = frameInputState.mouseBtnState;
                trigger.withMouse(mouseState.button, mouseState.action);
            }

            trigger.scope = ActionSystem::ActionScope::scene;
            return trigger;
        }

        bool boxesOverlap(const glm::vec2 &minA,
                          const glm::vec2 &maxA,
                          const glm::vec2 &minB,
                          const glm::vec2 &maxB) {
            return minA.x <= maxB.x && maxA.x >= minB.x && minA.y <= maxB.y &&
                   maxA.y >= minB.y;
        }

        bool segmentHitsBox(const glm::vec2 &p0,
                            const glm::vec2 &p1,
                            const glm::vec2 &boxMin,
                            const glm::vec2 &boxMax) {
            const glm::vec2 d = p1 - p0;
            float tMin = 0.f;
            float tMax = 1.f;

            auto clipAxis = [&](float p, float delta, float lo, float hi) {
                if (std::abs(delta) < 1e-6f) {
                    return p >= lo && p <= hi;
                }
                float t0 = (lo - p) / delta;
                float t1 = (hi - p) / delta;
                if (t0 > t1) {
                    std::swap(t0, t1);
                }
                tMin = std::max(tMin, t0);
                tMax = std::min(tMax, t1);
                return tMin <= tMax;
            };

            return clipAxis(p0.x, d.x, boxMin.x, boxMax.x) &&
                   clipAxis(p0.y, d.y, boxMin.y, boxMax.y);
        }

        bool wireHitsBox(const std::vector<glm::vec2> &points,
                         Canvas::ECS::Comps::WireRouteMode mode,
                         const glm::vec2 &boxMin,
                         const glm::vec2 &boxMax) {
            if (points.size() < 2) {
                return false;
            }
            if (mode == Canvas::ECS::Comps::WireRouteMode::bezier &&
                points.size() == 4) {
                constexpr int kSamples = 24;
                glm::vec2 prev = points.front();
                for (int i = 1; i <= kSamples; ++i) {
                    const float t =
                        static_cast<float>(i) / static_cast<float>(kSamples);
                    const glm::vec2 cur =
                        Canvas::Connections::evalRoutePoint(points, mode, 0, t);
                    if (segmentHitsBox(prev, cur, boxMin, boxMax)) {
                        return true;
                    }
                    prev = cur;
                }
                return false;
            }
            for (size_t i = 0; i + 1 < points.size(); ++i) {
                if (segmentHitsBox(points[i], points[i + 1], boxMin, boxMax)) {
                    return true;
                }
            }
            return false;
        }
        bool isBoxResizeHandle(uint32_t info) {
            return info >= Canvas::ECS::PickingTags::kBoxResizeTL &&
                   info <= Canvas::ECS::PickingTags::kBoxResizeBL;
        }

        bool requestBoxResizeCursor(const ViewportUpdateContext &ctx,
                                    uint32_t info,
                                    uint8_t priority = 2) {
            if (!ctx.viewportCtx || !isBoxResizeHandle(info)) {
                return false;
            }
            const bool nwse = info == Canvas::ECS::PickingTags::kBoxResizeTL ||
                              info == Canvas::ECS::PickingTags::kBoxResizeBR;
            ctx.viewportCtx->inputCtx.requestCursor(
                nwse ? Viewport::SceneCursor::resizeDiagonalNWSE
                     : Viewport::SceneCursor::resizeDiagonalNESW,
                priority);
            return true;
        }

        template <typename TComp>
        void beginSingleCompTxn(const UUID &sceneId,
                                const UUID &entityId,
                                TxnContext &outCtx,
                                TxnChange &outChange) {
            if (auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>()) {
                if (auto txn = sess->getSubSystem<ProjectTx>()) {
                    outCtx = txn->begin(sceneId);
                    outChange =
                        outCtx.initChange<TComp>(entityId, ChangeType::update);
                }
            }
        }

        template <typename TComp>
        void commitSingleCompTxn(entt::registry &reg,
                                 entt::entity ent,
                                 TxnContext &txnCtx,
                                 TxnChange &txnChange) {
            if (!txnCtx.started || !reg.valid(ent)) {
                return;
            }
            if (auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>()) {
                if (auto txn = sess->getSubSystem<ProjectTx>()) {
                    if (auto *comp = reg.try_get<TComp>(ent)) {
                        txnChange.valPtr = comp;
                        txnCtx.submitChange(txnChange);
                        txn->end(txnCtx);
                    }
                }
            }
        }
    } // namespace

    void ViewportClient::init() {
        m_prevFrameState = {};
        m_frameState = {};
        m_interaction = IdleInteraction{};
    }

    void ViewportClient::shutdown() {
        if (m_attachedScene != nullptr) {
            m_animSystem.detachFromScene(m_attachedScene);
        }

        m_attachedScene = nullptr;
        m_prevFrameState = {};
        m_interaction = IdleInteraction{};
    }

    void ViewportClient::destroy() {
        shutdown();
    }

    void ViewportClient::attachScene(
        const std::shared_ptr<Canvas::ISceneBase> &scene) {
        if (scene == nullptr) {
            BESS_ERROR("Cannot attach null scene to viewport client");
            return;
        }

        if (m_attachedScene != nullptr) {
            if (auto *uiSys = m_attachedScene->getUISystem()) {
                uiSys->clearFocus();
            }
            if (auto prevState = m_attachedScene->getSceneState()) {
                prevState->getRegistry()
                    .clear<Canvas::ECS::Comps::EntityHovered>();
            }
            m_animSystem.detachFromScene(m_attachedScene);
        }

        m_prevFrameState = {};
        m_frameState = {};
        m_interaction = IdleInteraction{};
        m_attachedScene = scene;
        m_animSystem.attachToScene(scene);
    }

    size_t ViewportClient::selectEntitiesInBox(Canvas::ISceneState &sceneState,
                                               const glm::vec2 &worldMin,
                                               const glm::vec2 &worldMax,
                                               bool additive,
                                               bool isSchematic) {
        auto &reg = sceneState.getRegistry();
        const glm::vec2 boxMin = glm::min(worldMin, worldMax);
        const glm::vec2 boxMax = glm::max(worldMin, worldMax);

        if (!additive) {
            reg.clear<Canvas::ECS::Comps::Selected>();
        }

        size_t matched = 0;
        std::vector<glm::vec2> routePts;
        auto rootView = reg.view<Canvas::ECS::Comps::Id>(
            entt::exclude<Canvas::ECS::Comps::Parent>);
        for (const entt::entity ent : rootView) {
            if (!isSelectableEntity(reg, ent)) {
                continue;
            }

            bool hit = false;
            if (const auto *conn =
                    reg.try_get<Canvas::ECS::Comps::Connection>(ent)) {
                if (resolveActiveConnectionRoute(
                        sceneState, reg, ent, isSchematic, routePts)) {
                    hit =
                        wireHitsBox(routePts, conn->routeMode, boxMin, boxMax);
                }
            } else if (reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(ent)) {
                const glm::vec2 p =
                    resolveActiveJointPos(sceneState, reg, ent, isSchematic);
                constexpr float kJointHitRadius = 5.f;
                hit = boxesOverlap(p - glm::vec2(kJointHitRadius),
                                   p + glm::vec2(kJointHitRadius),
                                   boxMin,
                                   boxMax);
            } else if (const auto *tf =
                           reg.try_get<Canvas::ECS::Comps::Transform>(ent)) {
                const glm::vec2 center{tf->position.x, tf->position.y};
                const glm::vec2 half =
                    glm::abs(glm::vec2(tf->scale.x, tf->scale.y)) * 0.5f;
                const glm::vec2 entMin = center - half;
                const glm::vec2 entMax = center + half;
                if (boxesOverlap(entMin, entMax, boxMin, boxMax)) {
                    if (reg.all_of<Canvas::ECS::Comps::GroupNode>(ent)) {
                        // A box dragged strictly inside a group's body selects
                        // only the nodes inside, not the backdrop frame itself.
                        const bool strictlyInsideBody =
                            boxMin.x > entMin.x + 4.f &&
                            boxMax.x < entMax.x - 4.f &&
                            boxMin.y > entMin.y + 22.f &&
                            boxMax.y < entMax.y - 4.f;
                        hit = !strictlyInsideBody;
                    } else {
                        hit = true;
                    }
                }
            }

            if (hit) {
                reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
                ++matched;
            }
        }

        return matched;
    }

    void
    ViewportClient::finishBoxSelection(const SelectionBoxInteraction &selBox,
                                       const ViewportUpdateContext &ctx) {
        if (!m_attachedScene || !m_attachedScene->getSceneState() ||
            !ctx.camera) {
            return;
        }
        constexpr float kMinSelBoxDragPx = 3.f;
        if (glm::length(selBox.endPos - selBox.startPos) < kMinSelBoxDragPx) {
            return;
        }
        const glm::vec2 w0 = ctx.camera->toWorldPos(selBox.startPos);
        const glm::vec2 w1 = ctx.camera->toWorldPos(selBox.endPos);
        const bool isSchematic =
            ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
        selectEntitiesInBox(*m_attachedScene->getSceneState(),
                            w0,
                            w1,
                            selBox.isAdditive,
                            isSchematic);
    }

    ActionSystem::ActionResult
    ViewportClient::executeSceneAction(const std::string &actionName,
                                       std::any payload) {
        if (!m_attachedScene || !m_attachedScene->getSceneState()) {
            return ActionSystem::ActionResult::failure("No attached scene");
        }
        auto actionSubSystem =
            GAppContext::getInstance()
                .getSubSystem<ActionSystem::ActionSubSystem>();
        if (!actionSubSystem) {
            return ActionSystem::ActionResult::failure(
                "ActionSubSystem unavailable");
        }

        ActionSystem::ActionExecCtx actionCtx;
        actionCtx.projCtx.projSession =
            GAppContext::getInstance().getSubSystem<ProjectSession>();
        actionCtx.sceneCtx.state = m_attachedScene->getSceneState().get();
        actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
        actionCtx.payload = std::move(payload);

        return actionSubSystem->executeAction(actionName, std::move(actionCtx));
    }

    void ViewportClient::commitPendingInteractiveTxn(entt::registry &reg) {
        if (auto *mp = std::get_if<MonitorPanInteraction>(&m_interaction)) {
            if (mp->isPanning && mp->moved) {
                commitSingleCompTxn<Canvas::ECS::Comps::MonitorNode>(
                    reg, mp->monEnt, mp->txnCtx, mp->txnChange);
            }
        } else if (auto *br =
                       std::get_if<BoxResizeInteraction>(&m_interaction)) {
            if (br->moved) {
                commitSingleCompTxn<Canvas::ECS::Comps::Transform>(
                    reg, br->ent, br->txnCtx, br->txnChange);
            }
        } else if (auto *jd =
                       std::get_if<JointSlideInteraction>(&m_interaction)) {
            if (jd->isSliding) {
                commitSingleCompTxn<Canvas::ECS::Comps::ConnectionJoint>(
                    reg, jd->jointEnt, jd->txnCtx, jd->txnChange);
            }
        } else if (auto *wd = std::get_if<WireSegmentDragInteraction>(
                       &m_interaction)) {
            if (wd->isActive && wd->moved && wd->txnCtx.started &&
                reg.valid(wd->connEnt)) {
                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    if (auto txn = sess->getSubSystem<ProjectTx>()) {
                        if (auto *conn =
                                reg.try_get<Canvas::ECS::Comps::Connection>(
                                    wd->connEnt)) {
                            wd->txnChange.valPtr = conn;
                            wd->txnCtx.submitChange(wd->txnChange);
                            for (auto &[jEnt, jChange] : wd->jointTxnChanges) {
                                if (reg.valid(jEnt)) {
                                    if (auto *joint =
                                            reg.try_get<Canvas::ECS::Comps::
                                                            ConnectionJoint>(
                                                jEnt)) {
                                        jChange.valPtr = joint;
                                        wd->txnCtx.submitChange(jChange);
                                    }
                                }
                            }
                            txn->end(wd->txnCtx);
                        }
                    }
                }
            }
        } else if (auto *drag =
                       std::get_if<EntityDragInteraction>(&m_interaction)) {
            if (drag->moved && drag->txnCtx.started &&
                !drag->txnChanges.empty()) {
                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    if (auto txn = sess->getSubSystem<ProjectTx>()) {
                        for (auto &[ent, change] : drag->txnChanges) {
                            if (reg.valid(ent)) {
                                if (auto *tf = reg.try_get<
                                               Canvas::ECS::Comps::Transform>(
                                        ent)) {
                                    change.valPtr = tf;
                                    drag->txnCtx.submitChange(change);
                                }
                            }
                        }
                        txn->end(drag->txnCtx);
                    }
                }
            }
        }
    }

    void ViewportClient::update(TimeMs ts, const ViewportUpdateContext &ctx) {
        if (m_attachedScene) {
            m_attachedScene->update(ts);
        }
        if (!ctx.isFocused) {
            if (m_attachedScene) {
                if (auto *uiSys = m_attachedScene->getUISystem()) {
                    uiSys->clearFocus();
                }
                if (auto state = m_attachedScene->getSceneState()) {
                    state->getRegistry()
                        .clear<Canvas::ECS::Comps::EntityHovered>();
                }
            }
            if (auto *selBox =
                    std::get_if<SelectionBoxInteraction>(&m_interaction)) {
                const auto inpSub =
                    GAppContext::getInstance().getSubSystem<InputSubSystem>();
                if (inpSub && inpSub->isMouseBtnPressed(MouseButton::left) &&
                    ctx.viewportCtx) {
                    const glm::vec2 vpSize = ctx.viewportCtx->transform.size;
                    selBox->endPos = {
                        std::clamp(ctx.viewportCtx->inputCtx.mousePos.x,
                                   0.f,
                                   std::max(1.f, vpSize.x)),
                        std::clamp(ctx.viewportCtx->inputCtx.mousePos.y,
                                   0.f,
                                   std::max(1.f, vpSize.y)),
                    };
                    auto &selBoxCtx = ctx.viewportCtx->selBoxCtx;
                    selBoxCtx.start = selBox->startPos;
                    selBoxCtx.end = selBox->endPos;
                    selBoxCtx.draw =
                        glm::length(selBox->endPos - selBox->startPos) >= 3.f;
                    return;
                }
                finishBoxSelection(*selBox, ctx);
                if (ctx.viewportCtx) {
                    ctx.viewportCtx->selBoxCtx.draw = false;
                    ctx.viewportCtx->inputCtx.pickingId = PickingId::invalid();
                }
                m_interaction = IdleInteraction{};
                return;
            }
            if (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
                std::holds_alternative<ProbeAttachInteraction>(m_interaction)) {
                cancelConnectionPreview(ctx);
            } else {
                if (m_attachedScene && m_attachedScene->getSceneState()) {
                    commitPendingInteractiveTxn(
                        m_attachedScene->getSceneState()->getRegistry());
                }
                m_interaction = IdleInteraction{};
            }
            if (ctx.viewportCtx) {
                ctx.viewportCtx->selBoxCtx.draw = false;
                ctx.viewportCtx->inputCtx.pickingId = PickingId::invalid();
            }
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

        updateHoverState(ctx);
        handleInput(ctx);

        if (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
            std::holds_alternative<ProbeAttachInteraction>(m_interaction)) {
            updateConnectionPreview(ctx);
        } else if (ctx.viewportCtx && ctx.viewportCtx->connDrawCtx.isActive) {
            ctx.viewportCtx->connDrawCtx.reset();
            ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::none;
        }

        m_prevFrameState = m_frameState;
        m_frameState = {};

        if (auto *selBox =
                std::get_if<SelectionBoxInteraction>(&m_interaction)) {
            const auto inpSub =
                GAppContext::getInstance().getSubSystem<InputSubSystem>();
            if (inpSub && !inpSub->isMouseBtnPressed(MouseButton::left)) {
                finishBoxSelection(*selBox, ctx);
                ctx.viewportCtx->selBoxCtx.draw = false;
                m_interaction = IdleInteraction{};
            } else {
                auto &selBoxCtx = ctx.viewportCtx->selBoxCtx;
                selBoxCtx.start = selBox->startPos;
                selBoxCtx.end = selBox->endPos;
                selBoxCtx.draw =
                    glm::length(selBox->endPos - selBox->startPos) >= 3.f;
            }
        } else if (ctx.viewportCtx) {
            ctx.viewportCtx->selBoxCtx.draw = false;
        }
    }

    void ViewportClient::updateHoverState(const ViewportUpdateContext &ctx) {
        const auto &pickingId = m_frameState.pickingId;
        auto sceneState = m_attachedScene->getSceneState();
        auto &reg = sceneState->getRegistry();

        const auto *uiSys =
            m_attachedScene ? m_attachedScene->getUISystem() : nullptr;
        const bool isUIWidget = uiSys && uiSys->isUIPickingId(pickingId);
        const auto newEntity = (entt::entity)pickingId.runtimeId;
        const bool newValid =
            !isUIWidget && pickingId.isValid() && reg.valid(newEntity);

        if (m_prevFrameState.pickingId.runtimeId == pickingId.runtimeId &&
            m_prevFrameState.pickingId.isValid() == pickingId.isValid()) {
            if (newValid) {
                if (auto *hov = reg.try_get<Canvas::ECS::Comps::EntityHovered>(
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
                    newEntity, m_attachedScene->getSceneId(), pickingId.info);
            }
        }

        if (newValid && ctx.viewportCtx) {
            if (reg.all_of<Canvas::ECS::Comps::Port>(newEntity)) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);
            } else if (reg.all_of<Canvas::ECS::Comps::MonitorNode>(newEntity)) {
                if (requestBoxResizeCursor(ctx, pickingId.info)) {
                    // Diagonal resize cursor requested above.
                } else if (pickingId.info ==
                               Canvas::ECS::PickingTags::kMonitorLiveButton ||
                           pickingId.info ==
                               Canvas::ECS::PickingTags::kMonitorResetButton ||
                           (pickingId.info >=
                                Canvas::ECS::PickingTags::kMonitorLegendBase &&
                            pickingId.info <
                                Canvas::ECS::PickingTags::kMonitorLegendBase +
                                    Canvas::ECS::PickingTags::
                                        kMonitorLegendMaxCount)) {
                    ctx.viewportCtx->inputCtx.requestCursor(
                        Viewport::SceneCursor::pointer, 2);
                } else if (std::holds_alternative<MonitorPanInteraction>(
                               m_interaction)) {
                    ctx.viewportCtx->inputCtx.requestCursor(
                        Viewport::SceneCursor::move, 2);
                }
            } else if (reg.all_of<Canvas::ECS::Comps::ImageNode>(newEntity)) {
                requestBoxResizeCursor(ctx, pickingId.info);
            } else if (pickingId.info ==
                           Canvas::ECS::PickingTags::kProbeAnchorInfo &&
                       reg.all_of<Canvas::ECS::Comps::PortProbe>(newEntity)) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);
            } else if (reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(
                           newEntity)) {
                const bool wiring =
                    std::holds_alternative<ConnectWireInteraction>(
                        m_interaction);
                ctx.viewportCtx->inputCtx.requestCursor(
                    wiring ? Viewport::SceneCursor::pointer
                           : Viewport::SceneCursor::move,
                    2);
            } else if (const auto *conn =
                           reg.try_get<Canvas::ECS::Comps::Connection>(
                               newEntity)) {
                const bool isSchematic = ctx.viewportCtx->isSchematicMode();
                std::vector<glm::vec2> routePts;
                bool isVertical = false;
                if (resolveActiveConnectionRoute(
                        *sceneState, reg, newEntity, isSchematic, routePts) &&
                    Canvas::Connections::getWireSegmentOrientation(
                        routePts,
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

        if (ctx.viewportCtx) {
            if (const auto *br =
                    std::get_if<BoxResizeInteraction>(&m_interaction)) {
                requestBoxResizeCursor(ctx, br->handleTag, 3);
            } else if (const auto *wd = std::get_if<WireSegmentDragInteraction>(
                           &m_interaction);
                       wd && wd->isActive) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    wd->isVerticalSeg ? Viewport::SceneCursor::resizeHorizontal
                                      : Viewport::SceneCursor::resizeVertical,
                    3);
            } else if (const auto *jd =
                           std::get_if<JointSlideInteraction>(&m_interaction);
                       jd && jd->isSliding) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::move, 3);
            } else if (const auto *mp =
                           std::get_if<MonitorPanInteraction>(&m_interaction);
                       mp && mp->isPanning) {
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::move, 3);
            }
        }
    }

    void ViewportClient::handleInput(const ViewportUpdateContext &ctx) {
        const PickingId &pickingId = m_frameState.pickingId;
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();
        if (!inputSubSystem) {
            return;
        }

        Canvas::UIInputResult uiRes{};
        if (auto *uiSys = m_attachedScene->getUISystem()) {
            if (ctx.viewportCtx && ctx.viewportCtx->isSchematicMode()) {
                uiSys->clearFocus();
            } else {
                uiRes = uiSys->handleInput(*inputSubSystem, ctx, pickingId);
            }
        }

        const auto &frameInputState = inputSubSystem->getFrameInpState();
        if (!uiRes.consumedKeyboard) {
            if ((std::holds_alternative<ConnectWireInteraction>(
                     m_interaction) ||
                 std::holds_alternative<ProbeAttachInteraction>(
                     m_interaction)) &&
                frameInputState.hasKeyEvent) {
                const auto &keyEvt = frameInputState.keyboardEvents.front();
                if (keyEvt.key.key == KeyCode::escape &&
                    keyEvt.key.action == KeyAction::press) {
                    cancelConnectionPreview(ctx);
                    return;
                }
            }

            auto &appCtx = GAppContext::getInstance();
            const auto actionSubSystem =
                appCtx.hasSubSystem<ActionSystem::ActionSubSystem>()
                    ? appCtx.getSubSystem<ActionSystem::ActionSubSystem>()
                    : nullptr;

            bool handledByAction = false;
            if (actionSubSystem) {
                const uint64_t triggerHash =
                    formTrigger(inputSubSystem).toUint64();
                if (actionSubSystem->hasAction(triggerHash)) {
                    ActionSystem::ActionExecCtx actionCtx;
                    actionCtx.projCtx.projSession =
                        GAppContext::getInstance()
                            .getSubSystem<ProjectSession>();
                    actionCtx.sceneCtx.state =
                        m_attachedScene->getSceneState().get();
                    actionCtx.sceneCtx.sceneId = m_attachedScene->getSceneId();
                    if (ctx.camera && ctx.viewportCtx) {
                        actionCtx.sceneCtx.mouseWorldPos =
                            ctx.camera->toWorldPos(
                                ctx.viewportCtx->inputCtx.mousePos);
                    }

                    handledByAction = static_cast<bool>(
                        actionSubSystem->executeAction(triggerHash, actionCtx));
                }
            }

            if (handledByAction) {
                return;
            }
        }

        if (uiRes.consumedPointer) {
            return;
        }

        auto &reg = m_attachedScene->getSceneState()->getRegistry();
        const entt::entity entity =
            (entt::entity)m_frameState.pickingId.runtimeId;
        const bool isValidEntt =
            m_frameState.pickingId.isValid() && reg.valid(entity);

        if (frameInputState.hasMouseBtnEvent) {
            const auto &mouseBtn = frameInputState.mouseBtnState.button;
            const auto &mouseAction = frameInputState.mouseBtnState.action;

            bool handled = false;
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
                    handleLeftMouseAction(mouseAction, ctx);
                } else if (mouseBtn == MouseButton::right) {
                    handleRightMouseAction(mouseAction, ctx);
                } else if (mouseBtn == MouseButton::middle) {
                    handleMiddleMouseAction(mouseAction);
                }
            }
        }

        if (frameInputState.hasMouseMoved) {
            bool handled = false;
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
                handleMouseMove(ctx);
            }
        }

        if (frameInputState.hasMouseWheelScrolled) {
            bool handled = false;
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
                handleMouseWheel(ctx);
            }
        }
    }

    void ViewportClient::handleMouseMove(const ViewportUpdateContext &ctx) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();
        auto *sceneState = m_attachedScene->getSceneState().get();
        auto &reg = sceneState->getRegistry();

        if (inputSubSystem->isMouseBtnPressed(MouseButton::middle)) {
            const auto &mouseMove = inputSubSystem->getMouseMoveState();
            ctx.camera->incrementPos(-mouseMove.delta);
            if (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
                std::holds_alternative<ProbeAttachInteraction>(m_interaction)) {
                updateConnectionPreview(ctx);
            }
            return;
        }

        if (auto *conn = std::get_if<ConnectWireInteraction>(&m_interaction)) {
            const glm::vec2 mouseScreen = ctx.viewportCtx->inputCtx.mousePos;
            if (glm::length(mouseScreen - conn->startScreenPos) >
                kWireDragAwayThresholdPx) {
                conn->draggedAway = true;
            }
            updateConnectionPreview(ctx);
            return;
        }

        if (auto *probe = std::get_if<ProbeAttachInteraction>(&m_interaction)) {
            const glm::vec2 mouseScreen = ctx.viewportCtx->inputCtx.mousePos;
            if (glm::length(mouseScreen - probe->startScreenPos) >
                kWireDragAwayThresholdPx) {
                probe->draggedAway = true;
            }
            updateConnectionPreview(ctx);
            return;
        }

        if (auto *mp = std::get_if<MonitorPanInteraction>(&m_interaction)) {
            if (!inputSubSystem->isMouseBtnPressed(MouseButton::left) ||
                !reg.valid(mp->monEnt)) {
                return;
            }
            const glm::vec2 mouseScreen = ctx.viewportCtx->inputCtx.mousePos;
            const glm::vec2 mouseWorld = ctx.camera->toWorldPos(mouseScreen);
            if (mp->isPending && !mp->isPanning) {
                if (glm::length(mouseScreen - mp->startScreenPos) <=
                    kDragStartThresholdPx) {
                    return;
                }
                mp->isPending = false;
                mp->isPanning = true;
                mp->lastMouseWorld = mouseWorld;
                beginSingleCompTxn<Canvas::ECS::Comps::MonitorNode>(
                    m_attachedScene->getSceneId(),
                    mp->monId,
                    mp->txnCtx,
                    mp->txnChange);
            }
            if (mp->isPanning) {
                auto *mon =
                    reg.try_get<Canvas::ECS::Comps::MonitorNode>(mp->monEnt);
                const auto *tf =
                    reg.try_get<Canvas::ECS::Comps::Transform>(mp->monEnt);
                const auto *cache =
                    reg.try_get<Canvas::ECS::Comps::MonitorTraceCache>(
                        mp->monEnt);
                if (mon && tf) {
                    const float deltaX = mouseWorld.x - mp->lastMouseWorld.x;
                    if (Canvas::MonitorOps::panTimeByWorldDelta(
                            *mon, *tf, cache, deltaX)) {
                        mp->moved = true;
                    }
                }
                mp->lastMouseWorld = mouseWorld;
            }
            return;
        }

        if (auto *br = std::get_if<BoxResizeInteraction>(&m_interaction)) {
            if (!inputSubSystem->isMouseBtnPressed(MouseButton::left) ||
                !reg.valid(br->ent)) {
                return;
            }
            auto *tf = reg.try_get<Canvas::ECS::Comps::Transform>(br->ent);
            if (!tf) {
                return;
            }

            const glm::vec2 mouseWorld =
                ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
            glm::vec2 sign{1.f, 1.f};
            if (br->handleTag == Canvas::ECS::PickingTags::kBoxResizeTL) {
                sign = {-1.f, -1.f};
            } else if (br->handleTag ==
                       Canvas::ECS::PickingTags::kBoxResizeTR) {
                sign = {1.f, -1.f};
            } else if (br->handleTag ==
                       Canvas::ECS::PickingTags::kBoxResizeBL) {
                sign = {-1.f, 1.f};
            }

            glm::vec2 nextScale = (mouseWorld - br->anchorCorner) * sign;
            nextScale.x =
                std::clamp(nextScale.x, br->minScale.x, br->maxScale.x);
            nextScale.y =
                std::clamp(nextScale.y, br->minScale.y, br->maxScale.y);

            if (br->lockAspect && br->aspectRatio > 1e-4f) {
                const glm::vec2 delta = glm::abs(nextScale - br->startScale);
                if (delta.x >= delta.y) {
                    nextScale.y =
                        std::max(br->minScale.y, nextScale.x / br->aspectRatio);
                    nextScale.x = nextScale.y * br->aspectRatio;
                } else {
                    nextScale.x =
                        std::max(br->minScale.x, nextScale.y * br->aspectRatio);
                    nextScale.y = nextScale.x / br->aspectRatio;
                }
            }

            const glm::vec2 nextCenter =
                br->anchorCorner + (sign * (nextScale * 0.5f));
            tf->position = {nextCenter.x, nextCenter.y, tf->position.z};
            tf->scale = nextScale;
            br->moved = true;
            return;
        }

        if (auto *jd = std::get_if<JointSlideInteraction>(&m_interaction)) {
            if (!jd->isSliding) {
                const glm::vec2 mouseScreen =
                    ctx.viewportCtx->inputCtx.mousePos;
                if (glm::length(mouseScreen - jd->startScreenPos) >
                    kDragStartThresholdPx) {
                    jd->isSliding = true;
                    if (auto sess = GAppContext::getInstance()
                                        .getSubSystem<ProjectSession>()) {
                        if (auto txn = sess->getSubSystem<ProjectTx>()) {
                            jd->txnCtx =
                                txn->begin(m_attachedScene->getSceneId());
                            jd->txnChange = jd->txnCtx.initChange<
                                Canvas::ECS::Comps::ConnectionJoint>(
                                jd->jointId, ChangeType::update);
                        }
                    }
                }
            }

            if (jd->isSliding && reg.valid(jd->jointEnt)) {
                if (auto *joint =
                        reg.try_get<Canvas::ECS::Comps::ConnectionJoint>(
                            jd->jointEnt)) {
                    const entt::entity hostEnt =
                        sceneState->findEntity(joint->hostConnectionId);
                    const bool isSchematic =
                        ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                    std::vector<glm::vec2> hostPts;
                    if (hostEnt != entt::null && reg.valid(hostEnt) &&
                        resolveActiveConnectionRoute(
                            *sceneState, reg, hostEnt, isSchematic, hostPts)) {
                        const auto &hostConn =
                            reg.get<Canvas::ECS::Comps::Connection>(hostEnt);
                        const glm::vec2 mouseWorld = ctx.camera->toWorldPos(
                            ctx.viewportCtx->inputCtx.mousePos);
                        uint32_t newSegIdx = joint->segIdx;
                        float newT = joint->t;
                        glm::vec2 snappedPt{0.f};
                        if (Canvas::Connections::projectPointOntoRoute(
                                hostPts,
                                hostConn.routeMode,
                                mouseWorld,
                                newSegIdx,
                                newT,
                                snappedPt)) {
                            joint->segIdx = newSegIdx;
                            joint->t = std::clamp(newT, 0.04f, 0.96f);
                            if (auto *tf =
                                    reg.try_get<Canvas::ECS::Comps::Transform>(
                                        jd->jointEnt)) {
                                tf->position =
                                    glm::vec3(snappedPt, tf->position.z);
                            }
                        }
                    }
                }
            }
            return;
        }

        if (auto *wd =
                std::get_if<WireSegmentDragInteraction>(&m_interaction)) {
            if (!inputSubSystem->isMouseBtnPressed(MouseButton::left)) {
                return;
            }
            const glm::vec2 mouseScreen = ctx.viewportCtx->inputCtx.mousePos;
            const glm::vec2 mouseWorld = ctx.camera->toWorldPos(mouseScreen);
            const bool isSchematic =
                ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();

            if (wd->isPending && !wd->isActive) {
                if (glm::length(mouseScreen - wd->startScreenPos) <=
                    kDragStartThresholdPx) {
                    return;
                }

                std::vector<glm::vec2> cachePts;
                if (!reg.valid(wd->connEnt) ||
                    !resolveActiveConnectionRoute(
                        *sceneState, reg, wd->connEnt, isSchematic, cachePts)) {
                    m_interaction = IdleInteraction{};
                    return;
                }

                auto &conn =
                    reg.get<Canvas::ECS::Comps::Connection>(wd->connEnt);
                const size_t oldSegCount =
                    cachePts.size() >= 2 ? cachePts.size() - 1 : 0;
                const bool splittingHead = (wd->pendingSegIdx == 0);
                const bool splittingTail =
                    (oldSegCount > 0 && wd->pendingSegIdx == oldSegCount - 1);

                // Snapshot world positions of joints riding on the split
                // head/tail segment so they stay visually anchored after split.
                std::vector<std::pair<UUID, glm::vec2>> splitJointPositions;
                HashSet<UUID> splitJointIds;
                if (splittingHead || splittingTail) {
                    for (const UUID &jointId : conn.joints) {
                        const entt::entity jEnt =
                            sceneState->findEntity(jointId);
                        if (jEnt == entt::null || !reg.valid(jEnt)) {
                            continue;
                        }
                        if (const auto *joint =
                                reg.try_get<
                                    Canvas::ECS::Comps::ConnectionJoint>(jEnt);
                            joint && joint->segIdx == wd->pendingSegIdx) {
                            const glm::vec2 p = resolveActiveJointPos(
                                *sceneState, reg, jEnt, isSchematic);
                            splitJointPositions.emplace_back(jointId, p);
                            splitJointIds.insert(jointId);
                        }
                    }
                }

                const entt::entity startEp =
                    sceneState->findEntity(conn.startPortId);
                const bool startIsJoint =
                    startEp != entt::null && reg.valid(startEp) &&
                    reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(startEp);

                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    if (auto txn = sess->getSubSystem<ProjectTx>()) {
                        wd->txnCtx = txn->begin(m_attachedScene->getSceneId());
                        wd->txnChange =
                            wd->txnCtx
                                .initChange<Canvas::ECS::Comps::Connection>(
                                    wd->connId, ChangeType::update);
                        for (const UUID &jointId : conn.joints) {
                            const entt::entity jEnt =
                                sceneState->findEntity(jointId);
                            if (jEnt != entt::null && reg.valid(jEnt)) {
                                auto jChange = wd->txnCtx.initChange<
                                    Canvas::ECS::Comps::ConnectionJoint>(
                                    jointId, ChangeType::update);
                                wd->jointTxnChanges.emplace_back(
                                    jEnt, std::move(jChange));
                            }
                        }
                    }
                }

                const auto prep = Canvas::Connections::prepareWireSegmentDrag(
                    conn, cachePts, wd->pendingSegIdx, startIsJoint);
                if (!prep.valid) {
                    m_interaction = IdleInteraction{};
                    return;
                }

                if (prep.insertedAtFront > 0) {
                    for (const UUID &jointId : conn.joints) {
                        if (splitJointIds.contains(jointId)) {
                            continue;
                        }
                        const entt::entity jEnt =
                            sceneState->findEntity(jointId);
                        if (jEnt != entt::null && reg.valid(jEnt)) {
                            if (auto *joint =
                                    reg.try_get<
                                        Canvas::ECS::Comps::ConnectionJoint>(
                                        jEnt)) {
                                joint->segIdx += prep.insertedAtFront;
                            }
                        }
                    }
                }

                if (!splitJointPositions.empty()) {
                    if (isSchematic) {
                        std::vector<glm::vec2> newPts;
                        if (Canvas::SchematicScene::computeConnectionRoute(
                                *sceneState, reg, wd->connEnt, newPts)) {
                            for (const auto &[jointId, worldPos] :
                                 splitJointPositions) {
                                const entt::entity jEnt =
                                    sceneState->findEntity(jointId);
                                if (jEnt == entt::null || !reg.valid(jEnt)) {
                                    continue;
                                }
                                auto *joint = reg.try_get<
                                    Canvas::ECS::Comps::ConnectionJoint>(jEnt);
                                if (!joint) {
                                    continue;
                                }
                                uint32_t newSeg = joint->segIdx;
                                float newT = joint->t;
                                glm::vec2 snapped{0.f};
                                if (Canvas::Connections::projectPointOntoRoute(
                                        newPts,
                                        conn.routeMode,
                                        worldPos,
                                        newSeg,
                                        newT,
                                        snapped)) {
                                    joint->segIdx = newSeg;
                                    joint->t = std::clamp(newT, 0.04f, 0.96f);
                                    if (auto *tf =
                                            reg.try_get<
                                                Canvas::ECS::Comps::Transform>(
                                                jEnt)) {
                                        tf->position =
                                            glm::vec3(snapped, tf->position.z);
                                    }
                                }
                            }
                        }
                    } else {
                        Canvas::Connections::reprojectConnectionJoints(
                            *sceneState,
                            reg,
                            wd->connEnt,
                            splitJointPositions,
                            nullptr);
                    }
                }

                wd->isPending = false;
                wd->isActive = true;
                wd->moved = true;
                wd->activeSegIdx = prep.activeSegIdx;
                wd->isVerticalSeg = prep.isVerticalSeg;
                wd->startMouseWorld = mouseWorld;
                wd->initialPrevDelta =
                    conn.segments[prep.activeSegIdx - 1].delta;
                wd->hasNextCompensate =
                    static_cast<size_t>(prep.activeSegIdx + 1) + 1 <
                    conn.segments.size();
                wd->initialNextDelta =
                    wd->hasNextCompensate
                        ? conn.segments[prep.activeSegIdx + 1].delta
                        : 0.f;
                return;
            }

            if (wd->isActive && reg.valid(wd->connEnt)) {
                if (auto *conn = reg.try_get<Canvas::ECS::Comps::Connection>(
                        wd->connEnt)) {
                    const glm::vec2 delta = mouseWorld - wd->startMouseWorld;
                    const float axisDelta =
                        wd->isVerticalSeg ? delta.x : delta.y;
                    Canvas::Connections::applyWireSegmentDragDelta(
                        *conn,
                        wd->activeSegIdx,
                        axisDelta,
                        wd->initialPrevDelta,
                        wd->initialNextDelta,
                        wd->hasNextCompensate);
                }
            }
            return;
        }

        if (auto *selBox =
                std::get_if<SelectionBoxInteraction>(&m_interaction)) {
            if (inputSubSystem->isMouseBtnPressed(MouseButton::left)) {
                selBox->endPos = ctx.viewportCtx->inputCtx.mousePos;
            }
            return;
        }

        if (auto *drag = std::get_if<EntityDragInteraction>(&m_interaction)) {
            if (inputSubSystem->isMouseBtnPressed(MouseButton::left)) {
                const glm::vec2 mouseWorld =
                    ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
                if (glm::length(mouseWorld - drag->startMouseWorldPos) >
                    0.001f) {
                    drag->moved = true;
                }
                for (auto &[ent, offset] : drag->ents) {
                    if (reg.valid(ent)) {
                        auto &transform =
                            reg.get<Canvas::ECS::Comps::Transform>(ent);
                        transform.position = glm::vec3(mouseWorld + offset,
                                                       transform.position.z);
                    }
                }
            }
            return;
        }

        // Idle interaction: start marquee box select or entity drag on LMB
        // drag.
        if (!inputSubSystem->isMouseBtnPressed(MouseButton::left)) {
            return;
        }

        const entt::entity entity =
            (entt::entity)m_frameState.pickingId.runtimeId;
        const bool isValidEntt =
            m_frameState.pickingId.isValid() && reg.valid(entity);
        const bool isDragable =
            isValidEntt && reg.all_of<Canvas::ECS::Comps::Dragable>(entity);

        if (!isValidEntt) {
            const glm::vec2 mousePos = ctx.viewportCtx->inputCtx.mousePos;
            auto &selBox = m_interaction.emplace<SelectionBoxInteraction>();
            selBox.startPos = mousePos;
            selBox.endPos = mousePos;
            selBox.isAdditive = inputSubSystem->isCtrlPressed();
        } else if (isDragable) {
            const glm::vec2 mouseWorld =
                ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
            auto &drag = m_interaction.emplace<EntityDragInteraction>();
            drag.startMouseWorldPos = mouseWorld;

            auto sess =
                GAppContext::getInstance().getSubSystem<ProjectSession>();
            auto txn = sess ? sess->getSubSystem<ProjectTx>() : nullptr;
            if (txn) {
                drag.txnCtx = txn->begin(m_attachedScene->getSceneId());
            }

            OrderedSet<entt::entity> draggedEnts;
            auto selView = reg.group<Canvas::ECS::Comps::Selected,
                                     Canvas::ECS::Comps::Transform,
                                     Canvas::ECS::Comps::Dragable>();
            for (const auto &ent : selView) {
                draggedEnts.insert(ent);
                if (reg.all_of<Canvas::ECS::Comps::GroupNode>(ent)) {
                    if (const auto *idComp =
                            reg.try_get<Canvas::ECS::Comps::Id>(ent);
                        idComp && idComp->id != UUID::null) {
                        OrderedSet<UUID> transitiveIds;
                        Canvas::Groups::collectTransitiveMembers(
                            *sceneState, reg, idComp->id, transitiveIds);
                        for (const UUID &mId : transitiveIds) {
                            const entt::entity mEnt =
                                sceneState->findEntity(mId);
                            if (mEnt != entt::null && reg.valid(mEnt) &&
                                reg.all_of<Canvas::ECS::Comps::Transform,
                                           Canvas::ECS::Comps::Dragable>(
                                    mEnt)) {
                                draggedEnts.insert(mEnt);
                            }
                        }
                    }
                }
            }

            for (const auto ent : draggedEnts) {
                auto &transform = reg.get<Canvas::ECS::Comps::Transform>(ent);
                const glm::vec2 offset =
                    glm::vec2(transform.position) - mouseWorld;
                drag.ents.emplace_back(ent, offset);

                if (drag.txnCtx.started) {
                    if (auto *idComp =
                            reg.try_get<Canvas::ECS::Comps::Id>(ent)) {
                        auto change =
                            drag.txnCtx
                                .initChange<Canvas::ECS::Comps::Transform>(
                                    idComp->id, ChangeType::update);
                        drag.txnChanges.emplace_back(ent, std::move(change));
                    }
                }
            }
        }
    }

    void ViewportClient::handleMouseWheel(const ViewportUpdateContext &ctx) {
        const auto &inputSubSystem =
            GAppContext::getInstance().getSubSystem<InputSubSystem>();
        const auto &mouseWheel = inputSubSystem->getMouseWheelState();
        const auto &delta = mouseWheel.offset;

        // Scroll inside a MonitorNode plot area zooms the scope (Shift zooms
        // Y).
        if (!inputSubSystem->isCtrlPressed() && std::abs(delta.y) > 1e-4f &&
            m_attachedScene && m_attachedScene->getSceneState() &&
            m_frameState.pickingId.isValid() &&
            m_frameState.pickingId.info ==
                Canvas::ECS::PickingTags::kMonitorPlotArea) {
            auto &reg = m_attachedScene->getSceneState()->getRegistry();
            const entt::entity hoverEnt =
                static_cast<entt::entity>(m_frameState.pickingId.runtimeId);
            if (reg.valid(hoverEnt) &&
                reg.all_of<Canvas::ECS::Comps::MonitorNode,
                           Canvas::ECS::Comps::Transform,
                           Canvas::ECS::Comps::Id>(hoverEnt)) {
                auto monCopy =
                    reg.get<Canvas::ECS::Comps::MonitorNode>(hoverEnt);
                const auto &tf =
                    reg.get<Canvas::ECS::Comps::Transform>(hoverEnt);
                const auto *cache =
                    reg.try_get<Canvas::ECS::Comps::MonitorTraceCache>(
                        hoverEnt);
                ActionSystem::Actions::UpdateMonitorPayload payload;
                payload.monitorId =
                    reg.get<Canvas::ECS::Comps::Id>(hoverEnt).id;
                if (inputSubSystem->isShiftPressed()) {
                    const float nextV =
                        Canvas::MonitorOps::sanitizeVoltageScale(
                            monCopy.voltageScale * std::pow(1.18f, delta.y));
                    payload.voltageScale = nextV;
                    executeSceneAction("scene.monitor_update", payload);
                    return;
                }
                if (Canvas::MonitorOps::zoomTimeAtPlot(
                        monCopy, tf, cache, delta.y)) {
                    payload.timeScale = monCopy.timeScale;
                    if (!monCopy.followLatest) {
                        payload.viewTimeSpanSeconds =
                            monCopy.viewTimeSpanSeconds;
                    }
                    executeSceneAction("scene.monitor_update", payload);
                    return;
                }
            }
        }

        if (inputSubSystem->isCtrlPressed()) {
            const auto pos = ctx.viewportCtx->inputCtx.mousePos;
            ctx.camera->incrementZoomToPoint(ctx.camera->toWorldPos(pos),
                                             delta.y * 0.1f);
        } else {
            glm::vec2 dPos = delta;
            dPos *= 10.f / ctx.camera->getZoom() * -1.f;
            ctx.camera->incrementPos(dPos);
        }

        if (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
            std::holds_alternative<ProbeAttachInteraction>(m_interaction)) {
            updateConnectionPreview(ctx);
        }
    }

    void
    ViewportClient::handleLeftMouseAction(const MouseButtonAction &action,
                                          const ViewportUpdateContext &ctx) {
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

        if (auto *probeAttach =
                std::get_if<ProbeAttachInteraction>(&m_interaction)) {
            const UUID probeId = probeAttach->probeId;
            const bool draggedAway = probeAttach->draggedAway;
            const float snapRadius = getWiringSnapRadius(ctx);

            auto tryAttachHoveredPort = [&]() -> bool {
                const entt::entity targetPortEnt =
                    resolvePortEntity(*sceneState,
                                      reg,
                                      pickingId,
                                      mouseWorld,
                                      UUID::null,
                                      snapRadius);
                if (targetPortEnt != entt::null) {
                    const auto &port =
                        reg.get<Canvas::ECS::Comps::Port>(targetPortEnt);
                    if (port.isResizeTrigger || port.idx < 0) {
                        return false;
                    }
                    const UUID portId =
                        reg.get<Canvas::ECS::Comps::Id>(targetPortEnt).id;
                    executeSceneAction(
                        "scene.attach_probe",
                        ActionSystem::Actions::AttachProbePayload{
                            .probeId = probeId,
                            .portId = portId,
                        });
                    return true;
                }
                return false;
            };

            if (action == MouseButtonAction::press ||
                action == MouseButtonAction::doubleClick) {
                if (tryAttachHoveredPort()) {
                    cancelConnectionPreview(ctx);
                    return;
                }
                const bool clickedSelf =
                    isEntValid &&
                    reg.all_of<Canvas::ECS::Comps::PortProbe,
                               Canvas::ECS::Comps::Id>(entity) &&
                    reg.get<Canvas::ECS::Comps::Id>(entity).id == probeId;
                cancelConnectionPreview(ctx);
                if (clickedSelf || action == MouseButtonAction::doubleClick) {
                    return;
                }
            } else if (action == MouseButtonAction::release) {
                if (tryAttachHoveredPort() || draggedAway) {
                    cancelConnectionPreview(ctx);
                }
                return;
            }
        }

        if (auto *connDrag =
                std::get_if<ConnectWireInteraction>(&m_interaction)) {
            const UUID startPortId = connDrag->startPortId;
            const bool isStartOutput = connDrag->isStartOutput;
            const bool draggedAway = connDrag->draggedAway;
            const auto preferredDir =
                isStartOutput ? ::Bess::SimEngine::PortDirection::input
                              : ::Bess::SimEngine::PortDirection::output;
            const float snapRadius = getWiringSnapRadius(ctx);

            auto tryCompleteTargetAtCursor = [&]() -> bool {
                // Dropping a wire from any real port onto a probe attaches it.
                if (isEntValid && reg.all_of<Canvas::ECS::Comps::PortProbe,
                                             Canvas::ECS::Comps::Id>(entity)) {
                    const entt::entity startEnt =
                        sceneState->findEntity(startPortId);
                    if (startEnt != entt::null && reg.valid(startEnt) &&
                        reg.all_of<Canvas::ECS::Comps::Port>(startEnt)) {
                        const auto &startPort =
                            reg.get<Canvas::ECS::Comps::Port>(startEnt);
                        if (!startPort.isResizeTrigger && startPort.idx >= 0) {
                            const UUID probeId =
                                reg.get<Canvas::ECS::Comps::Id>(entity).id;
                            executeSceneAction(
                                "scene.attach_probe",
                                ActionSystem::Actions::AttachProbePayload{
                                    .probeId = probeId,
                                    .portId = startPortId,
                                });
                            return true;
                        }
                    }
                }

                // Dropping a wire from any real port onto a MonitorNode adds
                // it.
                if (isEntValid && reg.all_of<Canvas::ECS::Comps::MonitorNode,
                                             Canvas::ECS::Comps::Id>(entity)) {
                    const entt::entity startEnt =
                        sceneState->findEntity(startPortId);
                    if (startEnt != entt::null && reg.valid(startEnt) &&
                        reg.all_of<Canvas::ECS::Comps::Port>(startEnt)) {
                        const auto &startPort =
                            reg.get<Canvas::ECS::Comps::Port>(startEnt);
                        if (!startPort.isResizeTrigger && startPort.idx >= 0) {
                            const UUID monId =
                                reg.get<Canvas::ECS::Comps::Id>(entity).id;
                            executeSceneAction(
                                "scene.monitor_add_port",
                                ActionSystem::Actions::MonitorPortPayload{
                                    .monitorId = monId,
                                    .portId = startPortId,
                                });
                            return true;
                        }
                    }
                }

                const bool isSchematic =
                    ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                const entt::entity targetPortEnt =
                    resolvePortEntity(*sceneState,
                                      reg,
                                      pickingId,
                                      mouseWorld,
                                      startPortId,
                                      snapRadius,
                                      preferredDir,
                                      isSchematic);
                if (targetPortEnt != entt::null) {
                    Canvas::Connections::ConnectPortsUserData userData;
                    userData.portAId = startPortId;
                    userData.portBId =
                        reg.get<Canvas::ECS::Comps::Id>(targetPortEnt).id;
                    executeSceneAction("scene.connect_ports", userData);
                    return true;
                }

                if (!isStartOutput) {
                    const entt::entity targetJointEnt =
                        resolveJointEntity(*sceneState,
                                           reg,
                                           pickingId,
                                           mouseWorld,
                                           startPortId,
                                           snapRadius);
                    if (targetJointEnt != entt::null) {
                        Canvas::Connections::ConnectPortsUserData userData;
                        userData.portAId = startPortId;
                        userData.portBId =
                            reg.get<Canvas::ECS::Comps::Id>(targetJointEnt).id;
                        executeSceneAction("scene.connect_ports", userData);
                        return true;
                    }

                    const bool isSchematic =
                        ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                    std::vector<glm::vec2> hostPts;
                    if (isEntValid &&
                        reg.all_of<Canvas::ECS::Comps::Connection,
                                   Canvas::ECS::Comps::Id>(entity) &&
                        resolveActiveConnectionRoute(
                            *sceneState, reg, entity, isSchematic, hostPts)) {
                        const auto &hostConn =
                            reg.get<Canvas::ECS::Comps::Connection>(entity);
                        uint32_t projSeg = 0;
                        float projT = 0.5f;
                        glm::vec2 closestPt{0.f};
                        if (Canvas::Connections::projectPointOntoRoute(
                                hostPts,
                                hostConn.routeMode,
                                mouseWorld,
                                projSeg,
                                projT,
                                closestPt)) {
                            Canvas::Connections::CreateJointUserData userData;
                            userData.hostConnId =
                                reg.get<Canvas::ECS::Comps::Id>(entity).id;
                            userData.segIdx = projSeg;
                            userData.t = std::clamp(projT, 0.06f, 0.94f);
                            userData.inputPortId = startPortId;
                            executeSceneAction("scene.create_joint_and_connect",
                                               userData);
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

                const bool isSchematic =
                    ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                const entt::entity clickedAnyPort =
                    resolvePortEntity(*sceneState,
                                      reg,
                                      pickingId,
                                      mouseWorld,
                                      UUID::null,
                                      getStartPortHitRadius(),
                                      std::nullopt,
                                      isSchematic);
                const entt::entity clickedAnyJoint =
                    resolveJointEntity(*sceneState,
                                       reg,
                                       pickingId,
                                       mouseWorld,
                                       UUID::null,
                                       getStartPortHitRadius() + 1.f);
                const bool clickedStartEndpoint =
                    (clickedAnyPort != entt::null &&
                     reg.get<Canvas::ECS::Comps::Id>(clickedAnyPort).id ==
                         startPortId) ||
                    (clickedAnyJoint != entt::null &&
                     reg.get<Canvas::ECS::Comps::Id>(clickedAnyJoint).id ==
                         startPortId);
                cancelConnectionPreview(ctx);
                if (action == MouseButtonAction::doubleClick &&
                    clickedAnyPort != entt::null && reg.valid(clickedAnyPort)) {
                    const auto &clickedPort =
                        reg.get<Canvas::ECS::Comps::Port>(clickedAnyPort);
                    if (clickedPort.isResizeTrigger) {
                        if (const auto *parent =
                                reg.try_get<Canvas::ECS::Comps::Parent>(
                                    clickedAnyPort);
                            parent && parent->parentId != UUID::null) {
                            executeSceneAction(
                                "scene.resize_port_side",
                                ActionSystem::Actions::ResizePortSidePayload{
                                    .entityId = parent->parentId,
                                    .direction = clickedPort.dir,
                                    .delta = 1,
                                });
                        }
                        return;
                    }
                }
                if (clickedStartEndpoint ||
                    action == MouseButtonAction::doubleClick) {
                    return;
                }
                // Fall through on press so clicking empty canvas/gate updates
                // selection naturally.
            } else if (action == MouseButtonAction::release) {
                if (tryCompleteTargetAtCursor() || draggedAway) {
                    cancelConnectionPreview(ctx);
                }
                // Released on same port without dragging away: stay active for
                // click-to-connect UX.
                return;
            }
        }

        if (action == MouseButtonAction::doubleClick) {
            const entt::entity dblPortEnt =
                resolvePortEntity(*sceneState,
                                  reg,
                                  pickingId,
                                  mouseWorld,
                                  UUID::null,
                                  getStartPortHitRadius());
            if (dblPortEnt != entt::null && reg.valid(dblPortEnt)) {
                const auto &port =
                    reg.get<Canvas::ECS::Comps::Port>(dblPortEnt);
                if (port.isResizeTrigger) {
                    if (const auto *parent =
                            reg.try_get<Canvas::ECS::Comps::Parent>(dblPortEnt);
                        parent && parent->parentId != UUID::null) {
                        executeSceneAction(
                            "scene.resize_port_side",
                            ActionSystem::Actions::ResizePortSidePayload{
                                .entityId = parent->parentId,
                                .direction = port.dir,
                                .delta = 1,
                            });
                    }
                    return;
                }
            }

            if (pickingId.isValid()) {
                const entt::entity dblEnt =
                    static_cast<entt::entity>(pickingId.runtimeId);
                if (reg.valid(dblEnt) &&
                    reg.all_of<Canvas::ECS::Comps::Module,
                               Canvas::ECS::Comps::Id>(dblEnt)) {
                    const UUID modId =
                        reg.get<Canvas::ECS::Comps::Id>(dblEnt).id;
                    executeSceneAction(
                        "scene.enter_module",
                        ActionSystem::Actions::EnterModulePayload{
                            .moduleEntityId = modId,
                        });
                    return;
                }
            }
        }

        if (action == MouseButtonAction::press) {
            // Clicking MonitorNode header pills or legend chips triggers
            // dedicated actions without initiating a card drag.
            if (isEntValid && reg.all_of<Canvas::ECS::Comps::MonitorNode,
                                         Canvas::ECS::Comps::Id>(entity)) {
                const UUID monId = reg.get<Canvas::ECS::Comps::Id>(entity).id;
                const auto &mon =
                    reg.get<Canvas::ECS::Comps::MonitorNode>(entity);
                if (pickingId.info ==
                    Canvas::ECS::PickingTags::kMonitorLiveButton) {
                    ActionSystem::Actions::UpdateMonitorPayload payload;
                    payload.monitorId = monId;
                    payload.followLatest = !mon.followLatest;
                    executeSceneAction("scene.monitor_update", payload);
                    return;
                }
                if (pickingId.info ==
                    Canvas::ECS::PickingTags::kMonitorResetButton) {
                    ActionSystem::Actions::UpdateMonitorPayload payload;
                    payload.monitorId = monId;
                    payload.resetView = true;
                    executeSceneAction("scene.monitor_update", payload);
                    return;
                }
                if (pickingId.info >=
                        Canvas::ECS::PickingTags::kMonitorLegendBase &&
                    pickingId.info <
                        Canvas::ECS::PickingTags::kMonitorLegendBase +
                            Canvas::ECS::PickingTags::kMonitorLegendMaxCount) {
                    const size_t idx = static_cast<size_t>(
                        pickingId.info -
                        Canvas::ECS::PickingTags::kMonitorLegendBase);
                    size_t i = 0;
                    for (const UUID &portId : mon.probedPortIds) {
                        if (i == idx) {
                            ActionSystem::Actions::UpdateMonitorPayload payload;
                            payload.monitorId = monId;
                            payload.toggleHiddenPortId = portId;
                            executeSceneAction("scene.monitor_update", payload);
                            return;
                        }
                        ++i;
                    }
                    return;
                }
            }

            // Clicking a probe's anchor ring starts attaching it to a port.
            if (isEntValid &&
                pickingId.info == Canvas::ECS::PickingTags::kProbeAnchorInfo &&
                reg.all_of<Canvas::ECS::Comps::PortProbe,
                           Canvas::ECS::Comps::Id>(entity)) {
                auto &probeAttach =
                    m_interaction.emplace<ProbeAttachInteraction>();
                probeAttach.probeId =
                    reg.get<Canvas::ECS::Comps::Id>(entity).id;
                probeAttach.startScreenPos = ctx.viewportCtx->inputCtx.mousePos;
                updateConnectionPreview(ctx);
                return;
            }

            const bool isSchematic =
                ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
            const entt::entity startPortEnt =
                resolvePortEntity(*sceneState,
                                  reg,
                                  pickingId,
                                  mouseWorld,
                                  UUID::null,
                                  getStartPortHitRadius(),
                                  std::nullopt,
                                  isSchematic);
            if (startPortEnt != entt::null) {
                const UUID clickedPortId =
                    reg.get<Canvas::ECS::Comps::Id>(startPortEnt).id;
                const auto &port =
                    reg.get<Canvas::ECS::Comps::Port>(startPortEnt);
                auto &conn = m_interaction.emplace<ConnectWireInteraction>();
                conn.startPortId = clickedPortId;
                conn.isStartOutput =
                    port.dir == ::Bess::SimEngine::PortDirection::output;
                conn.startScreenPos = ctx.viewportCtx->inputCtx.mousePos;
                updateConnectionPreview(ctx);
                return;
            }

            const entt::entity jointEnt =
                resolveJointEntity(*sceneState,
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

                auto &jd = m_interaction.emplace<JointSlideInteraction>();
                jd.isPending = true;
                jd.jointEnt = jointEnt;
                jd.jointId = reg.get<Canvas::ECS::Comps::Id>(jointEnt).id;
                jd.startScreenPos = ctx.viewportCtx->inputCtx.mousePos;
                return;
            }

            if (inputSubSystem->isAltPressed() && isEntValid &&
                reg.all_of<Canvas::ECS::Comps::Connection,
                           Canvas::ECS::Comps::Id>(entity)) {
                const bool isSchematic =
                    ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                std::vector<glm::vec2> hostPts;
                if (resolveActiveConnectionRoute(
                        *sceneState, reg, entity, isSchematic, hostPts)) {
                    const auto &hostConn =
                        reg.get<Canvas::ECS::Comps::Connection>(entity);
                    uint32_t projSeg = 0;
                    float projT = 0.5f;
                    glm::vec2 closestPt{0.f};
                    if (Canvas::Connections::projectPointOntoRoute(
                            hostPts,
                            hostConn.routeMode,
                            mouseWorld,
                            projSeg,
                            projT,
                            closestPt)) {
                        Canvas::Connections::CreateJointUserData userData;
                        userData.hostConnId =
                            reg.get<Canvas::ECS::Comps::Id>(entity).id;
                        userData.segIdx = projSeg;
                        userData.t = std::clamp(projT, 0.06f, 0.94f);
                        executeSceneAction("scene.create_joint", userData);
                        return;
                    }
                }
            }
        }

        const size_t selCount = reg.view<Canvas::ECS::Comps::Selected>().size();

        if (action == MouseButtonAction::press) {
            if (!isEntValid) {
                if (!isCtrlPressed) {
                    reg.clear<Canvas::ECS::Comps::Selected>();
                }
                const glm::vec2 mousePos = ctx.viewportCtx->inputCtx.mousePos;
                auto &selBox = m_interaction.emplace<SelectionBoxInteraction>();
                selBox.startPos = mousePos;
                selBox.endPos = mousePos;
                selBox.isAdditive = isCtrlPressed;
            } else if (isSelectableEntity(reg, entity)) {
                if (isCtrlPressed) {
                    const bool isSelected =
                        reg.all_of<Canvas::ECS::Comps::Selected>(entity);
                    if (isSelected) {
                        reg.remove<Canvas::ECS::Comps::Selected>(entity);
                    } else {
                        reg.emplace<Canvas::ECS::Comps::Selected>(entity);
                    }
                } else if (selCount <= 1) {
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                        entity);
                }

                // Arm generic box resize when pressing a corner handle (1..4)
                // on any resizable box node (ImageNode, MonitorNode).
                const auto *imgNode =
                    reg.try_get<Canvas::ECS::Comps::ImageNode>(entity);
                const bool isMonitorNode =
                    reg.all_of<Canvas::ECS::Comps::MonitorNode>(entity);
                if (!isCtrlPressed && (imgNode || isMonitorNode) &&
                    reg.all_of<Canvas::ECS::Comps::Transform,
                               Canvas::ECS::Comps::Id>(entity) &&
                    isBoxResizeHandle(pickingId.info)) {
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                        entity);

                    const auto &tf =
                        reg.get<Canvas::ECS::Comps::Transform>(entity);
                    const glm::vec2 half = tf.scale * 0.5f;
                    glm::vec2 oppOffset{half.x, half.y};
                    if (pickingId.info ==
                        Canvas::ECS::PickingTags::kBoxResizeTR) {
                        oppOffset = {-half.x, half.y};
                    } else if (pickingId.info ==
                               Canvas::ECS::PickingTags::kBoxResizeBR) {
                        oppOffset = {-half.x, -half.y};
                    } else if (pickingId.info ==
                               Canvas::ECS::PickingTags::kBoxResizeBL) {
                        oppOffset = {half.x, -half.y};
                    }

                    auto &br = m_interaction.emplace<BoxResizeInteraction>();
                    br.ent = entity;
                    br.entityId = reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    br.handleTag = pickingId.info;
                    br.anchorCorner =
                        glm::vec2(tf.position.x, tf.position.y) + oppOffset;
                    br.startScale = tf.scale;
                    if (isMonitorNode) {
                        br.minScale = {Canvas::MonitorOps::kMinMonitorWidth,
                                       Canvas::MonitorOps::kMinMonitorHeight};
                    } else if (imgNode && imgNode->maintainAspectRatio &&
                               imgNode->width > 0u && imgNode->height > 0u) {
                        br.lockAspect = true;
                        br.aspectRatio = static_cast<float>(imgNode->width) /
                                         static_cast<float>(imgNode->height);
                    }

                    beginSingleCompTxn<Canvas::ECS::Comps::Transform>(
                        m_attachedScene->getSceneId(),
                        br.entityId,
                        br.txnCtx,
                        br.txnChange);
                    return;
                }

                // Arm pending horizontal waveform pan when pressing inside a
                // MonitorNode's plot screen (simple click still selects
                // cleanly).
                if (!isCtrlPressed &&
                    reg.all_of<Canvas::ECS::Comps::MonitorNode,
                               Canvas::ECS::Comps::Transform,
                               Canvas::ECS::Comps::Id>(entity) &&
                    pickingId.info ==
                        Canvas::ECS::PickingTags::kMonitorPlotArea) {
                    auto &mp = m_interaction.emplace<MonitorPanInteraction>();
                    mp.isPending = true;
                    mp.monEnt = entity;
                    mp.monId = reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    mp.startScreenPos = ctx.viewportCtx->inputCtx.mousePos;
                    mp.lastMouseWorld = mouseWorld;
                    return;
                }

                // Arm pending orthogonal wire segment drag (activates only
                // after crossing 5px drag threshold in handleMouseMove).
                if (!isCtrlPressed &&
                    reg.all_of<Canvas::ECS::Comps::Connection,
                               Canvas::ECS::Comps::Id>(entity)) {
                    const auto &conn =
                        reg.get<Canvas::ECS::Comps::Connection>(entity);
                    const bool isSchematic =
                        ctx.viewportCtx && ctx.viewportCtx->isSchematicMode();
                    std::vector<glm::vec2> routePts;
                    bool isVertical = false;
                    if (conn.routeMode ==
                            Canvas::ECS::Comps::WireRouteMode::orthogonal &&
                        resolveActiveConnectionRoute(
                            *sceneState, reg, entity, isSchematic, routePts) &&
                        Canvas::Connections::getWireSegmentOrientation(
                            routePts,
                            conn.routeMode,
                            pickingId.info,
                            isVertical)) {
                        auto &wd =
                            m_interaction.emplace<WireSegmentDragInteraction>();
                        wd.isPending = true;
                        wd.connEnt = entity;
                        wd.connId = reg.get<Canvas::ECS::Comps::Id>(entity).id;
                        wd.pendingSegIdx = pickingId.info;
                        wd.startScreenPos = ctx.viewportCtx->inputCtx.mousePos;
                    }
                }
            }
            return;
        }

        if (action == MouseButtonAction::doubleClick) {
            m_interaction = IdleInteraction{};
            if (isCtrlPressed && isSelectableEntity(reg, entity)) {
                const bool isSelected =
                    reg.all_of<Canvas::ECS::Comps::Selected>(entity);
                if (isSelected) {
                    reg.remove<Canvas::ECS::Comps::Selected>(entity);
                } else {
                    reg.emplace<Canvas::ECS::Comps::Selected>(entity);
                }
            } else if (!isCtrlPressed && isEntValid) {
                if (auto *conn =
                        reg.try_get<Canvas::ECS::Comps::Connection>(entity);
                    conn && reg.all_of<Canvas::ECS::Comps::Id>(entity)) {
                    const UUID connId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;

                    ActionSystem::Actions::SetConnectionStylePayload payload{
                        .connectionId = connId,
                    };
                    if (conn->hasCustomSegments) {
                        payload.resetCustomSegments = true;
                    } else {
                        payload.routeMode =
                            conn->routeMode == Canvas::ECS::Comps::
                                                   WireRouteMode::orthogonal
                                ? Canvas::ECS::Comps::WireRouteMode::bezier
                                : Canvas::ECS::Comps::WireRouteMode::orthogonal;
                    }
                    executeSceneAction("scene.set_connection_style", payload);
                    return;
                }

                if (const auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(
                            entity);
                    handle && handle->simId != UUID::null && handle->def &&
                    handle->def->getBehaviorType() ==
                        ::Bess::SimEngine::ComponentBehaviorType::input &&
                    reg.all_of<Canvas::ECS::Comps::Id>(entity)) {
                    const UUID entId =
                        reg.get<Canvas::ECS::Comps::Id>(entity).id;
                    executeSceneAction(
                        "sim.toggle_input",
                        ActionSystem::Actions::ToggleInputPayload{
                            .entityId = entId,
                            .portIdx = 0,
                        });
                    return;
                }
            }
            return;
        }

        if (action == MouseButtonAction::release) {
            if (auto *mp = std::get_if<MonitorPanInteraction>(&m_interaction)) {
                if (mp->isPanning && mp->moved) {
                    commitSingleCompTxn<Canvas::ECS::Comps::MonitorNode>(
                        reg, mp->monEnt, mp->txnCtx, mp->txnChange);
                } else if (!mp->isPanning && !isCtrlPressed && selCount > 1 &&
                           reg.valid(mp->monEnt)) {
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                        mp->monEnt);
                }
                m_interaction = IdleInteraction{};
                return;
            }

            if (auto *br = std::get_if<BoxResizeInteraction>(&m_interaction)) {
                if (br->moved) {
                    commitSingleCompTxn<Canvas::ECS::Comps::Transform>(
                        reg, br->ent, br->txnCtx, br->txnChange);
                }
                m_interaction = IdleInteraction{};
                return;
            }

            if (auto *jd = std::get_if<JointSlideInteraction>(&m_interaction)) {
                if (jd->isSliding) {
                    commitSingleCompTxn<Canvas::ECS::Comps::ConnectionJoint>(
                        reg, jd->jointEnt, jd->txnCtx, jd->txnChange);
                    m_interaction = IdleInteraction{};
                } else {
                    const UUID clickedJointId = jd->jointId;
                    m_interaction = IdleInteraction{};
                    if (!isCtrlPressed && clickedJointId != UUID::null) {
                        auto &conn =
                            m_interaction.emplace<ConnectWireInteraction>();
                        conn.startPortId = clickedJointId;
                        conn.isStartOutput = true;
                        conn.startScreenPos =
                            ctx.viewportCtx->inputCtx.mousePos;
                        updateConnectionPreview(ctx);
                    }
                }
                return;
            }

            if (std::holds_alternative<WireSegmentDragInteraction>(
                    m_interaction) ||
                std::holds_alternative<EntityDragInteraction>(m_interaction)) {
                commitPendingInteractiveTxn(reg);
                m_interaction = IdleInteraction{};
                return;
            }

            if (auto *selBox =
                    std::get_if<SelectionBoxInteraction>(&m_interaction)) {
                selBox->endPos = ctx.viewportCtx->inputCtx.mousePos;
                finishBoxSelection(*selBox, ctx);
                ctx.viewportCtx->selBoxCtx.draw = false;
                m_interaction = IdleInteraction{};
                return;
            }

            // Idle release: collapse multi-selection when clicking one entity.
            if (isSelectableEntity(reg, entity) && !isCtrlPressed &&
                selCount > 1) {
                reg.clear<Canvas::ECS::Comps::Selected>();
                reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(entity);
            }
        }
    }

    void
    ViewportClient::handleRightMouseAction(const MouseButtonAction &action,
                                           const ViewportUpdateContext &ctx) {
        if (action == MouseButtonAction::press &&
            (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
             std::holds_alternative<ProbeAttachInteraction>(m_interaction))) {
            cancelConnectionPreview(ctx);
            return;
        }
        if (action == MouseButtonAction::press &&
            std::holds_alternative<SelectionBoxInteraction>(m_interaction)) {
            m_interaction = IdleInteraction{};
            if (ctx.viewportCtx) {
                ctx.viewportCtx->selBoxCtx.draw = false;
            }
            return;
        }
    }

    void
    ViewportClient::handleMiddleMouseAction(const MouseButtonAction &action) {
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

        if (auto *probeAttach =
                std::get_if<ProbeAttachInteraction>(&m_interaction)) {
            const entt::entity probeEnt =
                sceneState->findEntity(probeAttach->probeId);
            if (probeEnt == entt::null || !reg.valid(probeEnt) ||
                !reg.all_of<Canvas::ECS::Comps::PortProbe,
                            Canvas::ECS::Comps::Transform>(probeEnt)) {
                cancelConnectionPreview(ctx);
                return;
            }

            const auto &tf = reg.get<Canvas::ECS::Comps::Transform>(probeEnt);
            auto &connCtx = ctx.viewportCtx->connDrawCtx;
            connCtx.isActive = true;
            connCtx.startCompId = probeAttach->probeId;
            connCtx.isStartOutput = false;
            ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::connection;
            connCtx.startWorldPos = {tf.position.x - (tf.scale.x * 0.5f) + 11.f,
                                     tf.position.y};
            connCtx.startParentPos = {0.f, 0.f};
            connCtx.startParentSize = {0.f, 0.f};
            connCtx.hasHoverTarget = false;
            connCtx.canConnectTarget = false;
            connCtx.isHoveringWireForJoint = false;
            connCtx.endParentPos = {0.f, 0.f};
            connCtx.endParentSize = {0.f, 0.f};

            const bool isSchematic = ctx.viewportCtx->isSchematicMode();
            const glm::vec2 mouseWorld =
                ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
            const entt::entity hoverPortEnt =
                resolvePortEntity(*sceneState,
                                  reg,
                                  m_frameState.pickingId,
                                  mouseWorld,
                                  UUID::null,
                                  getWiringSnapRadius(ctx),
                                  std::nullopt,
                                  isSchematic);
            if (hoverPortEnt != entt::null) {
                const auto &hoverPort =
                    reg.get<Canvas::ECS::Comps::Port>(hoverPortEnt);
                if (!hoverPort.isResizeTrigger && hoverPort.idx >= 0) {
                    glm::vec2 targetPos{0.f};
                    if (!isSchematic ||
                        !Canvas::SchematicScene::getPortSchematicPos(
                            *sceneState, reg, hoverPortEnt, targetPos)) {
                        const glm::vec3 targetWorld3 =
                            Canvas::Connections::getEntityWorldPos(
                                *sceneState, reg, hoverPortEnt);
                        targetPos = {targetWorld3.x, targetWorld3.y};
                    }
                    connCtx.endWorldPos = targetPos;
                    connCtx.hasHoverTarget = true;
                    connCtx.canConnectTarget = true;
                    ctx.viewportCtx->inputCtx.requestCursor(
                        Viewport::SceneCursor::pointer, 2);
                    return;
                }
            }

            connCtx.endWorldPos = mouseWorld;
            return;
        }

        auto *connDrag = std::get_if<ConnectWireInteraction>(&m_interaction);
        if (!connDrag) {
            return;
        }

        const entt::entity startEnt =
            sceneState->findEntity(connDrag->startPortId);
        const bool startIsPort = startEnt != entt::null &&
                                 reg.valid(startEnt) &&
                                 reg.all_of<Canvas::ECS::Comps::Port>(startEnt);
        const bool startIsJoint =
            startEnt != entt::null && reg.valid(startEnt) &&
            reg.all_of<Canvas::ECS::Comps::ConnectionJoint>(startEnt);
        if (!startIsPort && !startIsJoint) {
            cancelConnectionPreview(ctx);
            return;
        }

        const bool isSchematic = ctx.viewportCtx->isSchematicMode();
        auto &connCtx = ctx.viewportCtx->connDrawCtx;
        connCtx.isActive = true;
        connCtx.startCompId = connDrag->startPortId;
        connCtx.isStartOutput = connDrag->isStartOutput;
        ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::connection;

        connCtx.startParentPos = {0.f, 0.f};
        connCtx.startParentSize = {0.f, 0.f};
        if (startIsPort && isSchematic &&
            Canvas::SchematicScene::getPortSchematicPos(
                *sceneState,
                reg,
                startEnt,
                connCtx.startWorldPos,
                &connCtx.startParentPos,
                &connCtx.startParentSize)) {
        } else {
            const glm::vec3 startWorld3 =
                Canvas::Connections::getEndpointWorldPos(
                    *sceneState, reg, startEnt);
            connCtx.startWorldPos = {startWorld3.x, startWorld3.y};
            if (startIsPort) {
                Canvas::Connections::getPortParentBounds(
                    *sceneState,
                    reg,
                    startEnt,
                    connCtx.startParentPos,
                    connCtx.startParentSize);
            }
        }

        connCtx.hasHoverTarget = false;
        connCtx.canConnectTarget = false;
        connCtx.isHoveringWireForJoint = false;
        connCtx.endParentPos = {0.f, 0.f};
        connCtx.endParentSize = {0.f, 0.f};

        const glm::vec2 mouseWorld =
            ctx.camera->toWorldPos(ctx.viewportCtx->inputCtx.mousePos);
        const auto preferredDir =
            connDrag->isStartOutput ? ::Bess::SimEngine::PortDirection::input
                                    : ::Bess::SimEngine::PortDirection::output;
        const float snapRadius = getWiringSnapRadius(ctx);

        const entt::entity hoverPortEnt =
            resolvePortEntity(*sceneState,
                              reg,
                              m_frameState.pickingId,
                              mouseWorld,
                              connDrag->startPortId,
                              snapRadius,
                              preferredDir,
                              isSchematic);
        if (hoverPortEnt != entt::null) {
            const UUID targetId =
                reg.get<Canvas::ECS::Comps::Id>(hoverPortEnt).id;
            if (!isSchematic || !Canvas::SchematicScene::getPortSchematicPos(
                                    *sceneState,
                                    reg,
                                    hoverPortEnt,
                                    connCtx.endWorldPos,
                                    &connCtx.endParentPos,
                                    &connCtx.endParentSize)) {
                const glm::vec3 targetWorld3 =
                    Canvas::Connections::getEntityWorldPos(
                        *sceneState, reg, hoverPortEnt);
                connCtx.endWorldPos = {targetWorld3.x, targetWorld3.y};
                Canvas::Connections::getPortParentBounds(*sceneState,
                                                         reg,
                                                         hoverPortEnt,
                                                         connCtx.endParentPos,
                                                         connCtx.endParentSize);
            }
            connCtx.hasHoverTarget = true;
            ctx.viewportCtx->inputCtx.requestCursor(
                Viewport::SceneCursor::pointer, 2);

            if (auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>()) {
                const auto [ok, _] = Canvas::Connections::canConnectEndpoints(
                    *sceneState, sess->sim(), connDrag->startPortId, targetId);
                connCtx.canConnectTarget = ok;
            }
            return;
        }

        if (!connDrag->isStartOutput) {
            const entt::entity hoverJointEnt =
                resolveJointEntity(*sceneState,
                                   reg,
                                   m_frameState.pickingId,
                                   mouseWorld,
                                   connDrag->startPortId,
                                   snapRadius);
            if (hoverJointEnt != entt::null) {
                const UUID targetId =
                    reg.get<Canvas::ECS::Comps::Id>(hoverJointEnt).id;
                connCtx.endWorldPos = resolveActiveJointPos(
                    *sceneState, reg, hoverJointEnt, isSchematic);
                connCtx.hasHoverTarget = true;
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);

                if (auto sess = GAppContext::getInstance()
                                    .getSubSystem<ProjectSession>()) {
                    const auto [ok, _] =
                        Canvas::Connections::canConnectEndpoints(
                            *sceneState,
                            sess->sim(),
                            connDrag->startPortId,
                            targetId);
                    connCtx.canConnectTarget = ok;
                }
                return;
            }

            if (m_frameState.pickingId.isValid()) {
                const entt::entity hoverConnEnt =
                    static_cast<entt::entity>(m_frameState.pickingId.runtimeId);
                std::vector<glm::vec2> hostPts;
                if (reg.valid(hoverConnEnt) &&
                    reg.all_of<Canvas::ECS::Comps::Connection,
                               Canvas::ECS::Comps::Id>(hoverConnEnt) &&
                    resolveActiveConnectionRoute(
                        *sceneState, reg, hoverConnEnt, isSchematic, hostPts)) {
                    const auto &hostConn =
                        reg.get<Canvas::ECS::Comps::Connection>(hoverConnEnt);
                    uint32_t projSeg = 0;
                    float projT = 0.5f;
                    glm::vec2 closestPt{0.f};
                    if (Canvas::Connections::projectPointOntoRoute(
                            hostPts,
                            hostConn.routeMode,
                            mouseWorld,
                            projSeg,
                            projT,
                            closestPt)) {
                        const float clampedT = std::clamp(projT, 0.06f, 0.94f);
                        const glm::vec2 snappedPt =
                            Canvas::Connections::evalRoutePoint(
                                hostPts, hostConn.routeMode, projSeg, clampedT);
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
                                Canvas::Connections::canConnectPortToConnection(
                                    *sceneState,
                                    sess->sim(),
                                    connDrag->startPortId,
                                    hostConnId);
                            connCtx.canConnectTarget = ok;
                        }
                        return;
                    }
                }
            }
        }

        if (m_frameState.pickingId.isValid() && startIsPort) {
            const entt::entity hoverTargetEnt =
                static_cast<entt::entity>(m_frameState.pickingId.runtimeId);
            if (reg.valid(hoverTargetEnt) &&
                reg.all_of<Canvas::ECS::Comps::PortProbe,
                           Canvas::ECS::Comps::Transform>(hoverTargetEnt)) {
                const auto &tf =
                    reg.get<Canvas::ECS::Comps::Transform>(hoverTargetEnt);
                connCtx.endWorldPos = {
                    tf.position.x - (tf.scale.x * 0.5f) + 11.f, tf.position.y};
                connCtx.hasHoverTarget = true;
                connCtx.canConnectTarget = true;
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);
                return;
            }
            if (reg.valid(hoverTargetEnt) &&
                reg.all_of<Canvas::ECS::Comps::MonitorNode,
                           Canvas::ECS::Comps::Transform>(hoverTargetEnt)) {
                const auto &tf =
                    reg.get<Canvas::ECS::Comps::Transform>(hoverTargetEnt);
                connCtx.endWorldPos = {tf.position.x - (tf.scale.x * 0.5f),
                                       tf.position.y};
                connCtx.hasHoverTarget = true;
                connCtx.canConnectTarget = true;
                ctx.viewportCtx->inputCtx.requestCursor(
                    Viewport::SceneCursor::pointer, 2);
                return;
            }
        }

        connCtx.endWorldPos = mouseWorld;
    }

    void
    ViewportClient::cancelConnectionPreview(const ViewportUpdateContext &ctx) {
        if (std::holds_alternative<ConnectWireInteraction>(m_interaction) ||
            std::holds_alternative<ProbeAttachInteraction>(m_interaction)) {
            m_interaction = IdleInteraction{};
        }
        if (ctx.viewportCtx) {
            ctx.viewportCtx->connDrawCtx.reset();
            if (ctx.viewportCtx->drawMode ==
                Viewport::ViewportDrawMode::connection) {
                ctx.viewportCtx->drawMode = Viewport::ViewportDrawMode::none;
            }
        }
    }

} // namespace Bess::Core
