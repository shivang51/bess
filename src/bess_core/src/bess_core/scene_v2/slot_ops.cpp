#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "common/logger.h"
#include "component_catalog.h"
#include "simulation_engine.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::SlotsV2 {
    namespace {
        using ::Bess::SimEngine::PortDescriptor;
        using ::Bess::SimEngine::PortDirection;
        using ::Bess::SimEngine::PortRef;
        using ::Bess::SimEngine::SignalKind;

        PortDirection oppositeDir(PortDirection dir) {
            return dir == PortDirection::input ? PortDirection::output
                                               : PortDirection::input;
        }

        PortDescriptor
        descriptorFor(const ::Bess::SimEngine::Drivers::CompDef &def,
                      PortDirection dir) {
            return dir == PortDirection::input
                       ? def.getInputPortDescriptor()
                       : def.getOutputPortDescriptor();
        }

        std::pair<entt::entity, UUID>
        findRealPortByIndex(const ISceneState &state,
                            const entt::registry &reg,
                            entt::entity nodeEnt,
                            PortDirection dir,
                            int targetIdx) {
            const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt);
            if (!children || targetIdx < 0) {
                return {entt::null, UUID::null};
            }
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = state.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (port && !port->isResizeTrigger && port->dir == dir &&
                    port->idx == targetIdx) {
                    return {cEnt, childId};
                }
            }
            return {entt::null, UUID::null};
        }

        UUID spawnRealPortEntity(entt::registry &reg,
                                 const UUID &parentId,
                                 entt::entity parentEnt,
                                 const UUID &simId,
                                 PortDirection dir,
                                 SignalKind kind,
                                 int idx,
                                 const std::string &name,
                                 const glm::vec3 &localPos,
                                 TxnContext *txnCtx) {
            const entt::entity portEnt = reg.create();
            auto &idComp = reg.emplace<ECS::Comps::Id>(portEnt);
            const UUID portId = idComp.id;
            auto &lblComp = reg.emplace<ECS::Comps::Label>(portEnt, name);
            auto &tfComp = reg.emplace<ECS::Comps::Transform>(
                portEnt, glm::vec2(4.f, 4.f), localPos, 0.f);
            auto &parentComp =
                reg.emplace<ECS::Comps::Parent>(portEnt, parentId, parentEnt);
            auto &portComp = reg.emplace<ECS::Comps::Port>(
                portEnt, dir, kind, simId, idx, false);
            auto &connsComp =
                reg.emplace<ECS::Comps::PortConnections>(portEnt);

            if (txnCtx && txnCtx->started) {
                auto recordCreate = [&]<typename TComp>(TComp &comp) {
                    auto ch =
                        txnCtx->initChange<TComp>(portId, ChangeType::create);
                    ch.valPtr = &comp;
                    txnCtx->submitChange(ch);
                };
                recordCreate(idComp);
                recordCreate(lblComp);
                recordCreate(tfComp);
                recordCreate(parentComp);
                recordCreate(portComp);
                recordCreate(connsComp);
            }

            return portId;
        }

        void destroyEntityWithTxn(ISceneState &state,
                                  entt::registry &reg,
                                  const UUID &entityId,
                                  TxnContext *txnCtx) {
            const entt::entity ent = state.findEntity(entityId);
            if (ent == entt::null || !reg.valid(ent)) {
                return;
            }
            if (auto *anims = reg.try_get<ECS::Comps::Animations>(ent)) {
                for (auto &[_, animMap] : anims->animations) {
                    for (auto &[__, clips] : animMap) {
                        for (auto &clip : clips) {
                            if (clip) {
                                clip->stop();
                            }
                        }
                    }
                }
            }
            if (txnCtx && txnCtx->started) {
                for (const auto &meta : ECS::Comps::getAllComponentMetas()) {
                    if (!meta.serializable) {
                        continue;
                    }
                    txnCtx->captureRemoveByTId(meta.id, entityId, reg, ent);
                }
            }
            reg.destroy(ent);
        }
    } // namespace

    size_t countVisualRows(const PortDescriptor &desc) {
        return desc.portCount() + (desc.isResizeable ? 1u : 0u);
    }

    float computeNodeHeightForRows(size_t maxVisualRows) {
        const size_t rows = std::max<size_t>(1, maxVisualRows);
        const auto &styles = ::Bess::Canvas::Styles::componentStyles;
        return (static_cast<float>(rows) *
                ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE) +
               styles.headerHeight + (styles.paddingY * 2.f);
    }

    bool canGrowSide(const ::Bess::SimEngine::Drivers::CompDef &def,
                     PortDirection dir) {
        if (dir != PortDirection::input && dir != PortDirection::output) {
            return false;
        }
        const auto desc = descriptorFor(def, dir);
        if (!desc.isResizeable || desc.portCount() >= kMaxResizablePorts) {
            return false;
        }
        if (desc.resizePortSpec().signalKind == SignalKind::none) {
            return false;
        }
        if (def.keepsIOCountEqual()) {
            const auto oppDesc = descriptorFor(def, oppositeDir(dir));
            if (oppDesc.portCount() >= kMaxResizablePorts) {
                return false;
            }
        }
        return true;
    }

    size_t
    resolveMinAutoShrinkCount(const ::Bess::SimEngine::Drivers::CompDef &def,
                              PortDirection dir) {
        if (!def.getName().empty()) {
            if (const auto catalogDef =
                    ::Bess::SimEngine::ComponentCatalog::instance()
                        .getComponentDefinition(def.getName())) {
                const auto catalogDesc = descriptorFor(*catalogDef, dir);
                if (catalogDesc.portCount() > 0) {
                    return catalogDesc.portCount();
                }
            }
        }
        return 1;
    }

    bool isPortConnectedOrProbed(const ISceneState &state,
                                 const entt::registry &reg,
                                 entt::entity portEnt,
                                 const UUID &portId) {
        (void)state;
        if (portEnt == entt::null || !reg.valid(portEnt) ||
            portId == UUID::null) {
            return false;
        }
        if (const auto *pc =
                reg.try_get<ECS::Comps::PortConnections>(portEnt);
            pc && !pc->connections.empty()) {
            return true;
        }
        auto probeView = reg.view<ECS::Comps::PortProbe>();
        for (const auto probeEnt : probeView) {
            if (probeView.get<ECS::Comps::PortProbe>(probeEnt).probedPortId ==
                portId) {
                return true;
            }
        }
        return false;
    }

    bool canShrinkSide(const ISceneState &state,
                       const entt::registry &reg,
                       entt::entity nodeEnt,
                       PortDirection dir,
                       bool allowDisconnect,
                       size_t minCount) {
        if (nodeEnt == entt::null || !reg.valid(nodeEnt) ||
            (dir != PortDirection::input && dir != PortDirection::output)) {
            return false;
        }
        const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        if (!handle || handle->simId == UUID::null || !handle->def) {
            return false;
        }

        const size_t effectiveMin = std::max<size_t>(1, minCount);
        const auto desc = descriptorFor(*handle->def, dir);
        if (!desc.isResizeable || desc.portCount() <= effectiveMin) {
            return false;
        }

        const int trailingIdx = static_cast<int>(desc.portCount() - 1);
        const auto [trailingEnt, trailingId] =
            findRealPortByIndex(state, reg, nodeEnt, dir, trailingIdx);
        if (trailingEnt == entt::null) {
            return false;
        }

        if (!allowDisconnect &&
            isPortConnectedOrProbed(state, reg, trailingEnt, trailingId)) {
            return false;
        }

        if (handle->def->keepsIOCountEqual()) {
            const auto oppDir = oppositeDir(dir);
            const auto oppDesc = descriptorFor(*handle->def, oppDir);
            if (oppDesc.portCount() <= effectiveMin) {
                return false;
            }
            const int oppIdx = static_cast<int>(oppDesc.portCount() - 1);
            const auto [oppEnt, oppId] =
                findRealPortByIndex(state, reg, nodeEnt, oppDir, oppIdx);
            if (oppEnt == entt::null) {
                return false;
            }
            if (!allowDisconnect &&
                isPortConnectedOrProbed(state, reg, oppEnt, oppId)) {
                return false;
            }
        }

        return true;
    }

    void relayoutNodePorts(ISceneState &state,
                           entt::registry &reg,
                           entt::entity nodeEnt,
                           TxnContext *txnCtx,
                           float minHeight) {
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return;
        }
        auto *tf = reg.try_get<ECS::Comps::Transform>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt);
        if (!tf || !idComp || !children) {
            return;
        }

        std::vector<std::pair<int, std::pair<entt::entity, UUID>>> inReal;
        std::vector<std::pair<int, std::pair<entt::entity, UUID>>> outReal;
        std::pair<entt::entity, UUID> inTrigger{entt::null, UUID::null};
        std::pair<entt::entity, UUID> outTrigger{entt::null, UUID::null};

        for (const UUID &childId : children->children) {
            const entt::entity cEnt = state.findEntity(childId);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
            if (!port) {
                continue;
            }
            if (port->dir == PortDirection::input) {
                if (port->isResizeTrigger) {
                    inTrigger = {cEnt, childId};
                } else if (port->idx >= 0) {
                    inReal.push_back({port->idx, {cEnt, childId}});
                }
            } else if (port->dir == PortDirection::output) {
                if (port->isResizeTrigger) {
                    outTrigger = {cEnt, childId};
                } else if (port->idx >= 0) {
                    outReal.push_back({port->idx, {cEnt, childId}});
                }
            }
        }

        auto byIdx = [](const auto &a, const auto &b) {
            return a.first < b.first;
        };
        std::ranges::sort(inReal, byIdx);
        std::ranges::sort(outReal, byIdx);

        const size_t inRows =
            inReal.size() + (inTrigger.first != entt::null ? 1u : 0u);
        const size_t outRows =
            outReal.size() + (outTrigger.first != entt::null ? 1u : 0u);
        const size_t maxRows = std::max<size_t>(1, std::max(inRows, outRows));
        const float targetHeight =
            std::max(minHeight, computeNodeHeightForRows(maxRows));

        if (std::abs(tf->scale.y - targetHeight) > 0.01f) {
            const float oldHeight = tf->scale.y;
            TxnChange tfChange;
            if (txnCtx && txnCtx->started) {
                tfChange = txnCtx->initChange<ECS::Comps::Transform>(
                    idComp->id, ChangeType::update);
            }
            tf->scale.y = targetHeight;
            // Keep the top edge and existing upper ports fixed while the node
            // grows or shrinks downward.
            tf->position.y += (targetHeight - oldHeight) * 0.5f;
            if (txnCtx && txnCtx->started) {
                tfChange.valPtr = tf;
                txnCtx->submitChange(tfChange);
            }
        }

        const auto &styles = ::Bess::Canvas::Styles::componentStyles;
        const float edgeOffset =
            (tf->scale.x * 0.5f) - (styles.paddingX + styles.slotRadius);
        const float startY =
            (-tf->scale.y * 0.5f) + styles.headerHeight + styles.paddingY +
            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE * 0.5f);

        auto placePort = [&](entt::entity pEnt,
                             const UUID &pId,
                             float x,
                             size_t rowIdx) {
            if (pEnt == entt::null || !reg.valid(pEnt)) {
                return;
            }
            auto *pTf = reg.try_get<ECS::Comps::Transform>(pEnt);
            if (!pTf) {
                return;
            }
            const float targetY =
                startY + (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                          static_cast<float>(rowIdx));
            if (std::abs(pTf->position.x - x) <= 0.01f &&
                std::abs(pTf->position.y - targetY) <= 0.01f) {
                return;
            }
            TxnChange ch;
            if (txnCtx && txnCtx->started) {
                ch = txnCtx->initChange<ECS::Comps::Transform>(
                    pId, ChangeType::update);
            }
            pTf->position.x = x;
            pTf->position.y = targetY;
            if (txnCtx && txnCtx->started) {
                ch.valPtr = pTf;
                txnCtx->submitChange(ch);
            }
        };

        for (size_t i = 0; i < inReal.size(); ++i) {
            placePort(inReal[i].second.first,
                      inReal[i].second.second,
                      -edgeOffset,
                      i);
        }
        if (inTrigger.first != entt::null) {
            placePort(inTrigger.first,
                      inTrigger.second,
                      -edgeOffset,
                      inReal.size());
        }

        for (size_t i = 0; i < outReal.size(); ++i) {
            placePort(outReal[i].second.first,
                      outReal[i].second.second,
                      edgeOffset,
                      i);
        }
        if (outTrigger.first != entt::null) {
            placePort(outTrigger.first,
                      outTrigger.second,
                      edgeOffset,
                      outReal.size());
        }
    }

    UUID growPortSide(ProjectSession &session,
                      const UUID &sceneId,
                      ISceneState &state,
                      entt::entity nodeEnt,
                      PortDirection dir,
                      TxnContext *txnCtx) {
        (void)sceneId;
        auto &reg = state.getRegistry();
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return UUID::null;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        auto *childrenComp = reg.try_get<ECS::Comps::Children>(nodeEnt);
        if (!handle || !idComp || !childrenComp || handle->simId == UUID::null) {
            return UUID::null;
        }

        auto &sim = session.sim();
        const auto liveDef = sim.getComponentDefinition(handle->simId);
        if (!liveDef) {
            return UUID::null;
        }
        handle->def = liveDef;

        if (!canGrowSide(*liveDef, dir)) {
            return UUID::null;
        }

        const size_t beforeIn = liveDef->getInputPortDescriptor().portCount();
        const size_t beforeOut = liveDef->getOutputPortDescriptor().portCount();
        const auto reqDesc = descriptorFor(*liveDef, dir);
        const int newIdx = static_cast<int>(reqDesc.portCount());
        const PortRef reqRef{
            .componentId = handle->simId,
            .direction = dir,
            .signalKind = reqDesc.resizePortSpec().signalKind,
            .index = newIdx,
        };

        if (!sim.addPort(reqRef, false)) {
            return UUID::null;
        }

        if (txnCtx && txnCtx->started) {
            txnCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::addPort,
                .compId = handle->simId,
                .port = reqRef,
            });
        }

        const auto afterInDesc = liveDef->getInputPortDescriptor();
        const auto afterOutDesc = liveDef->getOutputPortDescriptor();
        const size_t afterIn = afterInDesc.portCount();
        const size_t afterOut = afterOutDesc.portCount();

        const UUID parentId = idComp->id;
        TxnChange childrenChange;
        if (txnCtx && txnCtx->started) {
            childrenChange = txnCtx->initChange<ECS::Comps::Children>(
                parentId, ChangeType::update);
        }

        UUID createdTargetPortId = UUID::null;

        for (size_t idx = beforeIn; idx < afterIn; ++idx) {
            const UUID portId =
                spawnRealPortEntity(reg,
                                    parentId,
                                    nodeEnt,
                                    handle->simId,
                                    PortDirection::input,
                                    afterInDesc.signalKindAt(idx),
                                    static_cast<int>(idx),
                                    afterInDesc.nameAt(idx),
                                    glm::vec3(0.f, 0.f, 0.001f),
                                    txnCtx);
            reg.get<ECS::Comps::Children>(nodeEnt).children.insert(portId);
            if (dir == PortDirection::input) {
                createdTargetPortId = portId;
            }
        }

        for (size_t idx = beforeOut; idx < afterOut; ++idx) {
            const UUID portId =
                spawnRealPortEntity(reg,
                                    parentId,
                                    nodeEnt,
                                    handle->simId,
                                    PortDirection::output,
                                    afterOutDesc.signalKindAt(idx),
                                    static_cast<int>(idx),
                                    afterOutDesc.nameAt(idx),
                                    glm::vec3(0.f, 0.f, 0.001f),
                                    txnCtx);
            reg.get<ECS::Comps::Children>(nodeEnt).children.insert(portId);
            if (dir == PortDirection::output) {
                createdTargetPortId = portId;
            }
        }

        if (txnCtx && txnCtx->started) {
            childrenChange.valPtr = reg.try_get<ECS::Comps::Children>(nodeEnt);
            txnCtx->submitChange(childrenChange);
        }

        relayoutNodePorts(state, reg, nodeEnt, txnCtx);
        return createdTargetPortId;
    }

    bool shrinkPortSide(ProjectSession &session,
                        const UUID &sceneId,
                        ISceneState &state,
                        entt::entity nodeEnt,
                        PortDirection dir,
                        bool allowDisconnect,
                        size_t minCount,
                        TxnContext *txnCtx) {
        (void)sceneId;
        auto &reg = state.getRegistry();
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return false;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        if (!handle || !idComp || handle->simId == UUID::null) {
            return false;
        }

        auto &sim = session.sim();
        const auto liveDef = sim.getComponentDefinition(handle->simId);
        if (!liveDef) {
            return false;
        }
        handle->def = liveDef;

        if (!canShrinkSide(
                state, reg, nodeEnt, dir, allowDisconnect, minCount)) {
            return false;
        }

        const size_t beforeIn = liveDef->getInputPortDescriptor().portCount();
        const size_t beforeOut = liveDef->getOutputPortDescriptor().portCount();
        const auto reqDesc = descriptorFor(*liveDef, dir);
        const int trailingIdx = static_cast<int>(reqDesc.portCount() - 1);

        const auto [trailingEnt, trailingId] =
            findRealPortByIndex(state, reg, nodeEnt, dir, trailingIdx);
        if (trailingEnt == entt::null) {
            return false;
        }

        OrderedSet<UUID> portsToRemove;
        portsToRemove.insert(trailingId);
        UUID pairedTrailingId = UUID::null;
        if (liveDef->keepsIOCountEqual()) {
            const auto oppDir = oppositeDir(dir);
            const auto oppDesc = descriptorFor(*liveDef, oppDir);
            const int oppIdx = static_cast<int>(oppDesc.portCount() - 1);
            const auto [oppEnt, oppId] =
                findRealPortByIndex(state, reg, nodeEnt, oppDir, oppIdx);
            if (oppEnt != entt::null && oppId != UUID::null) {
                pairedTrailingId = oppId;
                portsToRemove.insert(oppId);
            }
        }

        // Snapshot attached wires before calling sim.removePort so we can
        // record undoable deleteConnection ops without mutating ECS if the
        // driver rejects the resize.
        const OrderedSet<UUID> attachedDependents =
            ConnectionsV2::collectAttachedConnections(
                state, reg, portsToRemove);
        std::vector<std::pair<PortRef, PortRef>> removedSimEdges;
        for (const UUID &depId : attachedDependents) {
            const entt::entity depEnt = state.findEntity(depId);
            if (depEnt == entt::null || !reg.valid(depEnt)) {
                continue;
            }
            const auto *conn = reg.try_get<ECS::Comps::Connection>(depEnt);
            if (!conn) {
                continue;
            }
            const UUID srcId = conn->sourcePortId != UUID::null
                                   ? conn->sourcePortId
                                   : conn->startPortId;
            const entt::entity srcEnt = state.findEntity(srcId);
            const entt::entity dstEnt = state.findEntity(conn->endPortId);
            const auto *srcPort =
                (srcEnt != entt::null && reg.valid(srcEnt))
                    ? reg.try_get<ECS::Comps::Port>(srcEnt)
                    : nullptr;
            const auto *dstPort =
                (dstEnt != entt::null && reg.valid(dstEnt))
                    ? reg.try_get<ECS::Comps::Port>(dstEnt)
                    : nullptr;
            if (srcPort && dstPort && !srcPort->isResizeTrigger &&
                !dstPort->isResizeTrigger) {
                removedSimEdges.emplace_back(
                    ConnectionsV2::makePortRef(*srcPort),
                    ConnectionsV2::makePortRef(*dstPort));
            }
        }

        const auto &trailingPort = reg.get<ECS::Comps::Port>(trailingEnt);
        const PortRef remRef{
            .componentId = handle->simId,
            .direction = dir,
            .signalKind = trailingPort.kind,
            .index = trailingPort.idx,
        };

        if (!sim.removePort(remRef, false)) {
            return false;
        }

        // Record simulation disconnections before the removePort op so undo
        // restores the port first and then reconnects every edge.
        for (const auto &[srcRef, dstRef] : removedSimEdges) {
            sim.deleteConnection(srcRef, dstRef);
            if (txnCtx && txnCtx->started) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::deleteConnection,
                    .src = srcRef,
                    .dst = dstRef,
                });
            }
        }
        if (txnCtx && txnCtx->started) {
            txnCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::removePort,
                .compId = handle->simId,
                .port = remRef,
            });
        }

        // Build full deletion set (dependent wires/joints + removed port(s)).
        const size_t afterIn = liveDef->getInputPortDescriptor().portCount();
        const size_t afterOut = liveDef->getOutputPortDescriptor().portCount();
        const bool inShrank = afterIn < beforeIn;
        const bool outShrank = afterOut < beforeOut;

        OrderedSet<UUID> removedPortIds;
        if ((dir == PortDirection::input && inShrank) ||
            (dir == PortDirection::output && outShrank)) {
            removedPortIds.insert(trailingId);
        }
        if (pairedTrailingId != UUID::null &&
            ((dir == PortDirection::input && outShrank) ||
             (dir == PortDirection::output && inShrank))) {
            removedPortIds.insert(pairedTrailingId);
        }

        OrderedSet<UUID> toDelete = attachedDependents;
        for (const UUID &pid : removedPortIds) {
            toDelete.insert(pid);
        }

        // Detach deleted wires and joints from surviving endpoints.
        for (const UUID &delId : attachedDependents) {
            const entt::entity delEnt = state.findEntity(delId);
            if (delEnt == entt::null || !reg.valid(delEnt)) {
                continue;
            }
            if (const auto *conn = reg.try_get<ECS::Comps::Connection>(delEnt)) {
                auto detachFromPort = [&](const UUID &portId) {
                    if (portId == UUID::null || toDelete.contains(portId)) {
                        return;
                    }
                    const entt::entity pEnt = state.findEntity(portId);
                    if (pEnt == entt::null || !reg.valid(pEnt)) {
                        return;
                    }
                    auto *pc = reg.try_get<ECS::Comps::PortConnections>(pEnt);
                    if (!pc || !pc->connections.contains(delId)) {
                        return;
                    }
                    TxnChange ch;
                    if (txnCtx && txnCtx->started) {
                        ch = txnCtx->initChange<ECS::Comps::PortConnections>(
                            portId, ChangeType::update);
                    }
                    pc->connections.erase(delId);
                    if (txnCtx && txnCtx->started) {
                        ch.valPtr = pc;
                        txnCtx->submitChange(ch);
                    }
                };

                const entt::entity startEnt =
                    state.findEntity(conn->startPortId);
                if (startEnt != entt::null && reg.valid(startEnt) &&
                    !toDelete.contains(conn->startPortId)) {
                    if (auto *joint =
                            reg.try_get<ECS::Comps::ConnectionJoint>(startEnt);
                        joint && joint->branchConnections.contains(delId)) {
                        TxnChange ch;
                        if (txnCtx && txnCtx->started) {
                            ch =
                                txnCtx->initChange<ECS::Comps::ConnectionJoint>(
                                    conn->startPortId, ChangeType::update);
                        }
                        joint->branchConnections.erase(delId);
                        if (txnCtx && txnCtx->started) {
                            ch.valPtr = joint;
                            txnCtx->submitChange(ch);
                        }
                    } else {
                        detachFromPort(conn->startPortId);
                    }
                }
                detachFromPort(conn->endPortId);
            } else if (const auto *joint =
                           reg.try_get<ECS::Comps::ConnectionJoint>(delEnt)) {
                if (joint->hostConnectionId != UUID::null &&
                    !toDelete.contains(joint->hostConnectionId)) {
                    const entt::entity hostEnt =
                        state.findEntity(joint->hostConnectionId);
                    if (hostEnt != entt::null && reg.valid(hostEnt)) {
                        if (auto *hostConn =
                                reg.try_get<ECS::Comps::Connection>(hostEnt);
                            hostConn && hostConn->joints.contains(delId)) {
                            TxnChange ch;
                            if (txnCtx && txnCtx->started) {
                                ch = txnCtx->initChange<ECS::Comps::Connection>(
                                    joint->hostConnectionId,
                                    ChangeType::update);
                            }
                            hostConn->joints.erase(delId);
                            if (txnCtx && txnCtx->started) {
                                ch.valPtr = hostConn;
                                txnCtx->submitChange(ch);
                            }
                        }
                    }
                }
            }
        }

        // Detach any surviving probes watching a removed port.
        auto probeView = reg.view<ECS::Comps::Id, ECS::Comps::PortProbe>();
        for (const auto probeEnt : probeView) {
            auto &probe = probeView.get<ECS::Comps::PortProbe>(probeEnt);
            if (probe.probedPortId != UUID::null &&
                removedPortIds.contains(probe.probedPortId)) {
                const UUID probeId = probeView.get<ECS::Comps::Id>(probeEnt).id;
                TxnChange ch;
                if (txnCtx && txnCtx->started) {
                    ch = txnCtx->initChange<ECS::Comps::PortProbe>(
                        probeId, ChangeType::update);
                }
                probe.probedPortId = UUID::null;
                if (txnCtx && txnCtx->started) {
                    ch.valPtr = &probe;
                    txnCtx->submitChange(ch);
                }
                if (auto *hist =
                        reg.try_get<ECS::Comps::PortProbeHistory>(probeEnt)) {
                    hist->samples.clear();
                }
            }
        }

        // Remove removed port(s) from parent's Children set.
        if (auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt)) {
            TxnChange ch;
            if (txnCtx && txnCtx->started) {
                ch = txnCtx->initChange<ECS::Comps::Children>(
                    idComp->id, ChangeType::update);
            }
            for (const UUID &pid : removedPortIds) {
                children->children.erase(pid);
            }
            if (txnCtx && txnCtx->started) {
                ch.valPtr = children;
                txnCtx->submitChange(ch);
            }
        }

        for (const UUID &delId : toDelete) {
            destroyEntityWithTxn(state, reg, delId, txnCtx);
        }

        relayoutNodePorts(state, reg, nodeEnt, txnCtx);
        return true;
    }

    size_t shrinkTrailingUnusedPorts(ProjectSession &session,
                                     const UUID &sceneId,
                                     ISceneState &state,
                                     entt::entity nodeEnt,
                                     TxnContext *txnCtx) {
        auto &reg = state.getRegistry();
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return 0;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        if (!handle || handle->simId == UUID::null) {
            return 0;
        }
        const auto liveDef = session.sim().getComponentDefinition(handle->simId);
        if (!liveDef) {
            return 0;
        }
        handle->def = liveDef;

        size_t removedCount = 0;
        const PortDirection dirs[2] = {
            PortDirection::input,
            PortDirection::output,
        };
        for (const PortDirection dir : dirs) {
            const size_t minCount = resolveMinAutoShrinkCount(*liveDef, dir);
            size_t guard = 0;
            while (guard++ < kMaxResizablePorts &&
                   canShrinkSide(
                       state, reg, nodeEnt, dir, false, minCount)) {
                if (!shrinkPortSide(session,
                                    sceneId,
                                    state,
                                    nodeEnt,
                                    dir,
                                    false,
                                    minCount,
                                    txnCtx)) {
                    break;
                }
                ++removedCount;
            }
        }

        return removedCount;
    }
} // namespace Bess::Core::Canvas::SlotsV2
