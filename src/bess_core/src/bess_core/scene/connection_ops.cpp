#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/slot_ops.h"
#include "common/logger.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace Bess::Core::Canvas::Connections {
    namespace {
        void attachConnToPort(entt::registry &reg,
                              entt::entity portEnt,
                              const UUID &portId,
                              const UUID &connId,
                              TxnContext *txnCtx) {
            const bool hadConns =
                reg.all_of<ECS::Comps::PortConnections>(portEnt);
            if (!hadConns) {
                auto &pc = reg.emplace<ECS::Comps::PortConnections>(portEnt);
                pc.connections.insert(connId);
                if (txnCtx && txnCtx->started) {
                    auto change =
                        txnCtx->initChange<ECS::Comps::PortConnections>(
                            portId, ChangeType::create);
                    change.valPtr = &pc;
                    txnCtx->submitChange(change);
                }
                return;
            }

            TxnChange change;
            if (txnCtx && txnCtx->started) {
                change = txnCtx->initChange<ECS::Comps::PortConnections>(
                    portId, ChangeType::update);
            }
            auto &pc = reg.get<ECS::Comps::PortConnections>(portEnt);
            pc.connections.insert(connId);
            if (txnCtx && txnCtx->started) {
                change.valPtr = &pc;
                txnCtx->submitChange(change);
            }
        }

        void resolveClampedJointOnHost(const ISceneState &state,
                                       entt::registry &reg,
                                       entt::entity hostEnt,
                                       const ECS::Comps::Connection &hostConn,
                                       uint32_t segIdx,
                                       float t,
                                       uint32_t &outSeg,
                                       float &outT,
                                       glm::vec2 &outPos) {
            ensureConnectionRoute(state, reg, hostEnt);
            const auto *hostCache =
                reg.try_get<ECS::Comps::ConnectionRouteCache>(hostEnt);
            outT = std::clamp(t, 0.04f, 0.96f);
            outSeg = segIdx;
            outPos = {0.f, 0.f};
            if (hostCache && hostCache->points.size() >= 2) {
                outSeg =
                    hostConn.routeMode == ECS::Comps::WireRouteMode::bezier
                        ? 0u
                        : std::min<uint32_t>(segIdx,
                                             static_cast<uint32_t>(
                                                 hostCache->points.size() - 2));
                outPos = evalRoutePoint(
                    hostCache->points, hostConn.routeMode, outSeg, outT);
            }
        }

        UUID spawnJointEntity(entt::registry &reg,
                              const UUID &hostConnId,
                              const UUID &sourcePortId,
                              uint32_t segIdx,
                              float t,
                              const glm::vec2 &pos,
                              const UUID &initialBranchConnId,
                              TxnContext *txnCtx) {
            const entt::entity jointEnt = reg.create();
            const UUID jointId = reg.emplace<ECS::Comps::Id>(jointEnt).id;
            auto &jointComp =
                reg.emplace<ECS::Comps::ConnectionJoint>(jointEnt);
            jointComp.hostConnectionId = hostConnId;
            jointComp.sourcePortId = sourcePortId;
            jointComp.segIdx = segIdx;
            jointComp.t = t;
            if (initialBranchConnId != UUID::null) {
                jointComp.branchConnections.insert(initialBranchConnId);
            }
            auto &jointTf = reg.emplace<ECS::Comps::Transform>(
                jointEnt, glm::vec2(8.f, 8.f), glm::vec3(pos, 0.f));

            if (txnCtx && txnCtx->started) {
                auto idChange = txnCtx->initChange<ECS::Comps::Id>(
                    jointId, ChangeType::create);
                idChange.valPtr = reg.try_get<ECS::Comps::Id>(jointEnt);
                txnCtx->submitChange(idChange);

                auto jointChange =
                    txnCtx->initChange<ECS::Comps::ConnectionJoint>(
                        jointId, ChangeType::create);
                jointChange.valPtr = &jointComp;
                txnCtx->submitChange(jointChange);

                auto tfChange = txnCtx->initChange<ECS::Comps::Transform>(
                    jointId, ChangeType::create);
                tfChange.valPtr = &jointTf;
                txnCtx->submitChange(tfChange);
            }

            return jointId;
        }
        entt::entity resolveCachedEntity(const ISceneState &state,
                                         const entt::registry &reg,
                                         const UUID &id,
                                         entt::entity &cached) {
            if (id == UUID::null) {
                cached = entt::null;
                return entt::null;
            }
            if (cached != entt::null && reg.valid(cached)) {
                if (const auto *idComp = reg.try_get<ECS::Comps::Id>(cached);
                    idComp && idComp->id == id) {
                    return cached;
                }
            }
            cached = state.findEntity(id);
            return cached;
        }

        entt::entity resolveParentEntity(const ISceneState &state,
                                         const entt::registry &reg,
                                         const ECS::Comps::Parent &parent) {
            if (parent.entId != entt::null && reg.valid(parent.entId)) {
                if (const auto *idComp =
                        reg.try_get<ECS::Comps::Id>(parent.entId);
                    idComp && idComp->id == parent.parentId) {
                    return parent.entId;
                }
            }
            return state.findEntity(parent.parentId);
        }

        void computePointsBounds(const std::vector<glm::vec2> &points,
                                 glm::vec2 &outMin,
                                 glm::vec2 &outMax) {
            if (points.empty()) {
                outMin = {0.f, 0.f};
                outMax = {0.f, 0.f};
                return;
            }
            glm::vec2 mn = points.front();
            glm::vec2 mx = points.front();
            for (size_t i = 1; i < points.size(); ++i) {
                mn = glm::min(mn, points[i]);
                mx = glm::max(mx, points[i]);
            }
            constexpr float kBoundsPad = 12.f;
            outMin = mn - glm::vec2(kBoundsPad);
            outMax = mx + glm::vec2(kBoundsPad);
        }
    } // namespace

    glm::vec3 getEntityWorldPos(const ISceneState &state,
                                entt::registry &reg,
                                entt::entity ent) {
        glm::vec3 pos{0.f};
        int depthGuard = 0;
        while (ent != entt::null && reg.valid(ent) && depthGuard++ < 32) {
            if (const auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                pos += tf->position;
            }
            const auto *parent = reg.try_get<ECS::Comps::Parent>(ent);
            if (!parent || parent->parentId == UUID::null) {
                break;
            }
            ent = resolveParentEntity(state, reg, *parent);
        }
        return pos;
    }

    bool getPortParentBounds(const ISceneState &state,
                             entt::registry &reg,
                             entt::entity portEnt,
                             glm::vec2 &outCenter,
                             glm::vec2 &outSize) {
        if (portEnt == entt::null || !reg.valid(portEnt)) {
            return false;
        }
        const auto *parent = reg.try_get<ECS::Comps::Parent>(portEnt);
        if (!parent || parent->parentId == UUID::null) {
            return false;
        }
        const entt::entity parentEnt = resolveParentEntity(state, reg, *parent);
        if (parentEnt == entt::null || !reg.valid(parentEnt)) {
            return false;
        }
        const auto *parentTf = reg.try_get<ECS::Comps::Transform>(parentEnt);
        if (!parentTf) {
            return false;
        }
        const glm::vec3 worldPos = getEntityWorldPos(state, reg, parentEnt);
        outCenter = {worldPos.x, worldPos.y};
        outSize = parentTf->scale;
        return true;
    }

    UUID resolveSourcePortId(const ISceneState &state,
                             entt::registry &reg,
                             const UUID &endpointId) {
        if (endpointId == UUID::null) {
            return UUID::null;
        }
        const entt::entity ent = state.findEntity(endpointId);
        if (ent == entt::null || !reg.valid(ent)) {
            return UUID::null;
        }
        if (const auto *port = reg.try_get<ECS::Comps::Port>(ent)) {
            return port->dir == ::Bess::SimEngine::PortDirection::output
                       ? endpointId
                       : UUID::null;
        }
        if (const auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(ent)) {
            return joint->sourcePortId;
        }
        return UUID::null;
    }

    bool ensureConnectionRoute(const ISceneState &state,
                               entt::registry &reg,
                               entt::entity connEnt,
                               int depth) {
        if (depth >= 16 || connEnt == entt::null || !reg.valid(connEnt)) {
            return false;
        }
        const auto *conn = reg.try_get<ECS::Comps::Connection>(connEnt);
        if (!conn) {
            return false;
        }

        auto &cache =
            reg.get_or_emplace<ECS::Comps::ConnectionRouteCache>(connEnt);
        const entt::entity startEnt = resolveCachedEntity(
            state, reg, conn->startPortId, cache.cachedStartEnt);
        const entt::entity endEnt = resolveCachedEntity(
            state, reg, conn->endPortId, cache.cachedEndEnt);
        if (startEnt == entt::null || endEnt == entt::null ||
            !reg.valid(startEnt) || !reg.valid(endEnt)) {
            return false;
        }

        const glm::vec3 startWorld3 =
            getEndpointWorldPos(state, reg, startEnt, depth + 1);
        const glm::vec3 endWorld3 =
            getEndpointWorldPos(state, reg, endEnt, depth + 1);
        const glm::vec2 startPos{startWorld3.x, startWorld3.y};
        const glm::vec2 endPos{endWorld3.x, endWorld3.y};

        glm::vec2 startParentPos{0.f}, startParentSize{0.f};
        glm::vec2 endParentPos{0.f}, endParentSize{0.f};
        const bool hasStartBounds =
            !reg.all_of<ECS::Comps::ConnectionJoint>(startEnt) &&
            getPortParentBounds(
                state, reg, startEnt, startParentPos, startParentSize);
        const bool hasEndBounds =
            !reg.all_of<ECS::Comps::ConnectionJoint>(endEnt) &&
            getPortParentBounds(
                state, reg, endEnt, endParentPos, endParentSize);

        // Re-fetch cache reference after recursive getEndpointWorldPos calls
        // that may have emplaced ConnectionRouteCache on host connections.
        auto &liveCache = reg.get<ECS::Comps::ConnectionRouteCache>(connEnt);
        liveCache.cachedBaseZ =
            std::min(0.f, std::min(startWorld3.z, endWorld3.z));

        constexpr float kDirtyEps = 0.01f;
        const bool dirty =
            !liveCache.valid || liveCache.cachedMode != conn->routeMode ||
            liveCache.cachedHasCustomSegments != conn->hasCustomSegments ||
            liveCache.cachedSegments != conn->segments ||
            glm::length(liveCache.cachedStart - startPos) > kDirtyEps ||
            glm::length(liveCache.cachedEnd - endPos) > kDirtyEps ||
            glm::length(liveCache.cachedStartParentPos - startParentPos) >
                kDirtyEps ||
            glm::length(liveCache.cachedEndParentPos - endParentPos) >
                kDirtyEps ||
            glm::length(liveCache.cachedStartParentSize - startParentSize) >
                kDirtyEps ||
            glm::length(liveCache.cachedEndParentSize - endParentSize) >
                kDirtyEps;

        if (dirty) {
            WireRouteInput routeIn;
            routeIn.startPos = startPos;
            routeIn.endPos = endPos;
            routeIn.startParentPos = startParentPos;
            routeIn.startParentSize = startParentSize;
            routeIn.endParentPos = endParentPos;
            routeIn.endParentSize = endParentSize;
            routeIn.mode = conn->routeMode;
            routeIn.hasStartBounds = hasStartBounds;
            routeIn.hasEndBounds = hasEndBounds;
            routeIn.hasCustomSegments = conn->hasCustomSegments;
            routeIn.segments = conn->segments;
            computeWireRoute(routeIn, liveCache.points);
            computePointsBounds(
                liveCache.points, liveCache.boundsMin, liveCache.boundsMax);

            liveCache.cachedStart = startPos;
            liveCache.cachedEnd = endPos;
            liveCache.cachedStartParentPos = startParentPos;
            liveCache.cachedEndParentPos = endParentPos;
            liveCache.cachedStartParentSize = startParentSize;
            liveCache.cachedEndParentSize = endParentSize;
            liveCache.cachedMode = conn->routeMode;
            liveCache.cachedHasCustomSegments = conn->hasCustomSegments;
            liveCache.cachedSegments = conn->segments;
            liveCache.valid = true;
            ++liveCache.routeVersion;
        }

        return !liveCache.points.empty();
    }

    glm::vec3 getJointWorldPos(const ISceneState &state,
                               entt::registry &reg,
                               entt::entity jointEnt,
                               int depth) {
        if (depth >= 16 || jointEnt == entt::null || !reg.valid(jointEnt)) {
            return glm::vec3(0.f);
        }
        const auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(jointEnt);
        if (!joint) {
            return getEntityWorldPos(state, reg, jointEnt);
        }

        const entt::entity hostEnt = state.findEntity(joint->hostConnectionId);
        if (hostEnt != entt::null && reg.valid(hostEnt) &&
            ensureConnectionRoute(state, reg, hostEnt, depth + 1)) {
            const auto &hostConn = reg.get<ECS::Comps::Connection>(hostEnt);
            const auto &hostCache =
                reg.get<ECS::Comps::ConnectionRouteCache>(hostEnt);
            const glm::vec2 pt = evalRoutePoint(
                hostCache.points, hostConn.routeMode, joint->segIdx, joint->t);
            if (auto *tf = reg.try_get<ECS::Comps::Transform>(jointEnt)) {
                tf->position = glm::vec3(pt, tf->position.z);
            }
            return glm::vec3(pt, 0.f);
        }

        return getEntityWorldPos(state, reg, jointEnt);
    }

    glm::vec3 getEndpointWorldPos(const ISceneState &state,
                                  entt::registry &reg,
                                  entt::entity endpointEnt,
                                  int depth) {
        if (endpointEnt == entt::null || !reg.valid(endpointEnt)) {
            return glm::vec3(0.f);
        }
        if (reg.all_of<ECS::Comps::ConnectionJoint>(endpointEnt)) {
            return getJointWorldPos(state, reg, endpointEnt, depth);
        }
        return getEntityWorldPos(state, reg, endpointEnt);
    }

    entt::entity findPortAtWorldPos(
        const ISceneState &state,
        entt::registry &reg,
        const glm::vec2 &worldPos,
        const UUID &excludePortId,
        float hitRadius,
        std::optional<::Bess::SimEngine::PortDirection> preferredDir) {
        if (hitRadius <= 0.f) {
            return entt::null;
        }

        const float maxDistSq = hitRadius * hitRadius;
        entt::entity bestEnt = entt::null;
        bool bestMatchesPref = false;
        float bestDistSq = maxDistSq;

        auto portView =
            reg.view<ECS::Comps::Id, ECS::Comps::Port, ECS::Comps::Transform>();
        for (const auto ent : portView) {
            const auto &idComp = portView.get<ECS::Comps::Id>(ent);
            if (excludePortId != UUID::null && idComp.id == excludePortId) {
                continue;
            }

            const glm::vec3 portWorld3 = getEntityWorldPos(state, reg, ent);
            const glm::vec2 delta =
                glm::vec2(portWorld3.x, portWorld3.y) - worldPos;
            const float distSq = glm::dot(delta, delta);
            if (distSq > maxDistSq) {
                continue;
            }

            const auto &port = portView.get<ECS::Comps::Port>(ent);
            const bool matchesPref =
                preferredDir.has_value() && port.dir == *preferredDir;

            if (bestEnt == entt::null || (matchesPref && !bestMatchesPref) ||
                (matchesPref == bestMatchesPref && distSq < bestDistSq)) {
                bestEnt = ent;
                bestMatchesPref = matchesPref;
                bestDistSq = distSq;
            }
        }

        return bestEnt;
    }

    entt::entity findJointAtWorldPos(const ISceneState &state,
                                     entt::registry &reg,
                                     const glm::vec2 &worldPos,
                                     const UUID &excludeJointId,
                                     float hitRadius) {
        if (hitRadius <= 0.f) {
            return entt::null;
        }

        const float maxDistSq = hitRadius * hitRadius;
        entt::entity bestEnt = entt::null;
        float bestDistSq = maxDistSq;

        auto jointView =
            reg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>();
        for (const auto ent : jointView) {
            const auto &idComp = jointView.get<ECS::Comps::Id>(ent);
            if (excludeJointId != UUID::null && idComp.id == excludeJointId) {
                continue;
            }

            const glm::vec3 jointWorld3 = getJointWorldPos(state, reg, ent);
            const glm::vec2 delta =
                glm::vec2(jointWorld3.x, jointWorld3.y) - worldPos;
            const float distSq = glm::dot(delta, delta);
            if (distSq <= maxDistSq &&
                (bestEnt == entt::null || distSq < bestDistSq)) {
                bestEnt = ent;
                bestDistSq = distSq;
            }
        }

        return bestEnt;
    }

    ::Bess::SimEngine::PortRef makePortRef(const ECS::Comps::Port &port) {
        return {
            .componentId = port.simId,
            .direction = port.dir,
            .signalKind = port.kind,
            .index = port.idx,
        };
    }

    std::pair<bool, std::string>
    canConnectEndpoints(ISceneState &state,
                        const ::Bess::SimEngine::SimulationEngine &sim,
                        const UUID &endpointAId,
                        const UUID &endpointBId,
                        UUID *outStartEndpointId,
                        UUID *outEndPortId,
                        UUID *outSourcePortId,
                        bool adoptExistingSimEdge) {
        if (endpointAId == UUID::null || endpointBId == UUID::null) {
            return {false, "Invalid endpoint entity UUID"};
        }
        if (endpointAId == endpointBId) {
            return {false, "Cannot connect an endpoint to itself"};
        }

        auto &reg = state.getRegistry();
        const entt::entity entA = state.findEntity(endpointAId);
        const entt::entity entB = state.findEntity(endpointBId);
        if (entA == entt::null || entB == entt::null || !reg.valid(entA) ||
            !reg.valid(entB)) {
            return {false, "Endpoint entity not found in scene"};
        }

        const auto *portA = reg.try_get<ECS::Comps::Port>(entA);
        const auto *portB = reg.try_get<ECS::Comps::Port>(entB);
        const auto *jointA = reg.try_get<ECS::Comps::ConnectionJoint>(entA);
        const auto *jointB = reg.try_get<ECS::Comps::ConnectionJoint>(entB);

        if (jointA && jointB) {
            return {false, "Two joints cannot be connected directly"};
        }

        UUID startEndpointId = UUID::null;
        UUID endPortId = UUID::null;
        UUID sourcePortId = UUID::null;
        entt::entity endEnt = entt::null;

        if (jointA && portB) {
            if (portB->dir != ::Bess::SimEngine::PortDirection::input) {
                return {false,
                        "A wire joint can only connect to an input port"};
            }
            startEndpointId = endpointAId;
            endPortId = endpointBId;
            sourcePortId = jointA->sourcePortId;
            endEnt = entB;
        } else if (portA && jointB) {
            if (portA->dir != ::Bess::SimEngine::PortDirection::input) {
                return {false,
                        "A wire joint can only connect to an input port"};
            }
            startEndpointId = endpointBId;
            endPortId = endpointAId;
            sourcePortId = jointB->sourcePortId;
            endEnt = entA;
        } else if (portA && portB) {
            if (portA->dir == portB->dir) {
                return {false, "Ports must have opposite directions"};
            }
            if (portA->dir == ::Bess::SimEngine::PortDirection::output) {
                startEndpointId = endpointAId;
                endPortId = endpointBId;
                sourcePortId = endpointAId;
                endEnt = entB;
            } else {
                startEndpointId = endpointBId;
                endPortId = endpointAId;
                sourcePortId = endpointBId;
                endEnt = entA;
            }
        } else {
            return {false, "Selected entity is not a connectable endpoint"};
        }

        const entt::entity srcPortEnt = state.findEntity(sourcePortId);
        if (srcPortEnt == entt::null || !reg.valid(srcPortEnt)) {
            return {false, "Driving output port not found in scene"};
        }
        const auto *srcPort = reg.try_get<ECS::Comps::Port>(srcPortEnt);
        const auto *dstPort = reg.try_get<ECS::Comps::Port>(endEnt);
        if (!srcPort || !dstPort) {
            return {false, "Invalid source or destination port"};
        }

        const bool srcIsTrigger = srcPort->isResizeTrigger;
        const bool dstIsTrigger = dstPort->isResizeTrigger;

        if (!dstIsTrigger) {
            if (const auto *endConns =
                    reg.try_get<ECS::Comps::PortConnections>(endEnt)) {
                for (const UUID &existingConnId : endConns->connections) {
                    const entt::entity connEnt =
                        state.findEntity(existingConnId);
                    if (connEnt == entt::null || !reg.valid(connEnt)) {
                        continue;
                    }
                    if (const auto *conn =
                            reg.try_get<ECS::Comps::Connection>(connEnt)) {
                        const UUID existingSrc =
                            conn->sourcePortId != UUID::null
                                ? conn->sourcePortId
                                : conn->startPortId;
                        if (existingSrc == sourcePortId &&
                            conn->endPortId == endPortId) {
                            return {false, "Ports are already connected"};
                        }
                    }
                }
            }
        }

        if (adoptExistingSimEdge) {
            if (srcIsTrigger || dstIsTrigger) {
                return {false,
                        "Cannot adopt an existing simulation edge on a resize "
                        "trigger"};
            }
            if (srcPort->kind != dstPort->kind) {
                return {false,
                        "Cannot connect ports with different signal kinds"};
            }
        } else if (srcIsTrigger || dstIsTrigger) {
            if (srcPort->kind != dstPort->kind) {
                return {false,
                        "Cannot connect ports with different signal kinds"};
            }
            const auto srcDef = sim.getComponentDefinition(srcPort->simId);
            const auto dstDef = sim.getComponentDefinition(dstPort->simId);
            if (!srcDef || !dstDef) {
                return {false, "Missing parent simulation component"};
            }
            if (srcIsTrigger && !Slots::canGrowSide(*srcDef, srcPort->dir)) {
                return {false, "Output port group cannot be expanded"};
            }
            if (dstIsTrigger && !Slots::canGrowSide(*dstDef, dstPort->dir)) {
                return {false, "Input port group cannot be expanded"};
            }
            if (!dstIsTrigger &&
                dstPort->kind == ::Bess::SimEngine::SignalKind::digital) {
                if (const auto *endConns =
                        reg.try_get<ECS::Comps::PortConnections>(endEnt);
                    endConns && !endConns->connections.empty()) {
                    return {false, "Input port is already connected"};
                }
            }
        } else {
            const auto srcRef = makePortRef(*srcPort);
            const auto dstRef = makePortRef(*dstPort);
            const auto [simOk, simMsg] = sim.canConnectPorts(srcRef, dstRef);
            if (!simOk) {
                return {false, simMsg};
            }
        }

        if (outStartEndpointId) {
            *outStartEndpointId = startEndpointId;
        }
        if (outEndPortId) {
            *outEndPortId = endPortId;
        }
        if (outSourcePortId) {
            *outSourcePortId = sourcePortId;
        }
        return {true, ""};
    }

    std::pair<bool, std::string>
    canConnectPortEntities(ISceneState &state,
                           const ::Bess::SimEngine::SimulationEngine &sim,
                           const UUID &portAId,
                           const UUID &portBId,
                           UUID *outStartPortId,
                           UUID *outEndPortId) {
        return canConnectEndpoints(
            state, sim, portAId, portBId, outStartPortId, outEndPortId);
    }

    std::pair<bool, std::string>
    canConnectPortToConnection(ISceneState &state,
                               const ::Bess::SimEngine::SimulationEngine &sim,
                               const UUID &portId,
                               const UUID &hostConnId) {
        if (portId == UUID::null || hostConnId == UUID::null) {
            return {false, "Invalid port or connection UUID"};
        }
        auto &reg = state.getRegistry();
        const entt::entity portEnt = state.findEntity(portId);
        const entt::entity connEnt = state.findEntity(hostConnId);
        if (portEnt == entt::null || connEnt == entt::null ||
            !reg.valid(portEnt) || !reg.valid(connEnt)) {
            return {false, "Port or host wire not found"};
        }
        const auto *port = reg.try_get<ECS::Comps::Port>(portEnt);
        const auto *conn = reg.try_get<ECS::Comps::Connection>(connEnt);
        if (!port || !conn) {
            return {false, "Target is not a valid port/wire pair"};
        }
        if (port->dir != ::Bess::SimEngine::PortDirection::input) {
            return {false, "Only an input port can branch from a wire"};
        }
        const UUID sourcePortId = conn->sourcePortId != UUID::null
                                      ? conn->sourcePortId
                                      : conn->startPortId;
        return canConnectEndpoints(state, sim, sourcePortId, portId);
    }

    UUID connectPortEntities(ProjectSession &session,
                             const UUID &sceneId,
                             const UUID &portAId,
                             const UUID &portBId,
                             ECS::Comps::WireRouteMode mode,
                             bool adoptExistingSimEdge) {
        auto scene = session.scenes().getSceneWithId(sceneId);
        if (!scene || !scene->getSceneState()) {
            BESS_WARN("connectPortEntities: Scene {} not found",
                      static_cast<uint64_t>(sceneId));
            return UUID::null;
        }

        auto &state = *scene->getSceneState();
        auto &reg = state.getRegistry();
        auto &sim = session.sim();

        UUID startEndpointId = UUID::null;
        UUID endPortId = UUID::null;
        UUID sourcePortId = UUID::null;
        const auto [ok, reason] = canConnectEndpoints(state,
                                                      sim,
                                                      portAId,
                                                      portBId,
                                                      &startEndpointId,
                                                      &endPortId,
                                                      &sourcePortId,
                                                      adoptExistingSimEdge);
        if (!ok) {
            BESS_WARN("connectPortEntities rejected: {}", reason);
            return UUID::null;
        }

        auto txn = session.getSubSystem<ProjectTx>();
        std::optional<ProjectTx::ScopedTxn> txnScope;
        if (txn) {
            txnScope.emplace(txn->beginScope(sceneId));
        }
        TxnContext *txnCtx = txnScope ? &txnScope->ctx() : nullptr;

        entt::entity grownStartParent = entt::null;
        entt::entity grownEndParent = entt::null;

        auto resolveTriggerParent = [&](entt::entity portEnt) -> entt::entity {
            if (portEnt == entt::null || !reg.valid(portEnt)) {
                return entt::null;
            }
            const auto *parent = reg.try_get<ECS::Comps::Parent>(portEnt);
            if (!parent || parent->parentId == UUID::null) {
                return entt::null;
            }
            return state.findEntity(parent->parentId);
        };

        auto rollbackGrown = [&]() {
            if (grownEndParent != entt::null) {
                Slots::shrinkPortSide(session,
                                      sceneId,
                                      state,
                                      grownEndParent,
                                      ::Bess::SimEngine::PortDirection::input,
                                      false,
                                      1,
                                      nullptr);
            }
            if (grownStartParent != entt::null) {
                Slots::shrinkPortSide(session,
                                      sceneId,
                                      state,
                                      grownStartParent,
                                      ::Bess::SimEngine::PortDirection::output,
                                      false,
                                      1,
                                      nullptr);
            }
            if (txnScope) {
                txnScope->cancel();
            }
        };

        // Expand any resize-trigger endpoint inside the same transaction so
        // growth and wiring undo/redo as one atomic step.
        {
            const entt::entity startCheckEnt =
                state.findEntity(startEndpointId);
            if (startCheckEnt != entt::null && reg.valid(startCheckEnt)) {
                if (const auto *startPort =
                        reg.try_get<ECS::Comps::Port>(startCheckEnt);
                    startPort && startPort->isResizeTrigger) {
                    const entt::entity ownerEnt =
                        resolveTriggerParent(startCheckEnt);
                    const UUID newOutId = Slots::growPortSide(
                        session,
                        sceneId,
                        state,
                        ownerEnt,
                        ::Bess::SimEngine::PortDirection::output,
                        txnCtx);
                    if (newOutId == UUID::null) {
                        rollbackGrown();
                        return UUID::null;
                    }
                    grownStartParent = ownerEnt;
                    startEndpointId = newOutId;
                    sourcePortId = newOutId;
                }
            }
        }

        {
            const entt::entity endCheckEnt = state.findEntity(endPortId);
            if (endCheckEnt != entt::null && reg.valid(endCheckEnt)) {
                if (const auto *endPort =
                        reg.try_get<ECS::Comps::Port>(endCheckEnt);
                    endPort && endPort->isResizeTrigger) {
                    const entt::entity ownerEnt =
                        resolveTriggerParent(endCheckEnt);
                    const UUID newInId = Slots::growPortSide(
                        session,
                        sceneId,
                        state,
                        ownerEnt,
                        ::Bess::SimEngine::PortDirection::input,
                        txnCtx);
                    if (newInId == UUID::null) {
                        rollbackGrown();
                        return UUID::null;
                    }
                    grownEndParent = ownerEnt;
                    endPortId = newInId;
                }
            }
        }

        const entt::entity startEnt = state.findEntity(startEndpointId);
        const entt::entity endEnt = state.findEntity(endPortId);
        const entt::entity sourcePortEnt = state.findEntity(sourcePortId);
        if (startEnt == entt::null || endEnt == entt::null ||
            sourcePortEnt == entt::null || !reg.valid(startEnt) ||
            !reg.valid(endEnt) || !reg.valid(sourcePortEnt)) {
            rollbackGrown();
            return UUID::null;
        }

        const auto srcRef =
            makePortRef(reg.get<ECS::Comps::Port>(sourcePortEnt));
        const auto dstRef = makePortRef(reg.get<ECS::Comps::Port>(endEnt));

        if (adoptExistingSimEdge) {
            const auto bundle = sim.getConnections(srcRef.componentId);
            bool foundEdge = false;
            if (srcRef.index >= 0 &&
                static_cast<size_t>(srcRef.index) < bundle.outputs.size()) {
                for (const auto &[otherId, otherIdx] :
                     bundle.outputs[static_cast<size_t>(srcRef.index)]) {
                    if (otherId == dstRef.componentId &&
                        otherIdx == dstRef.index) {
                        foundEdge = true;
                        break;
                    }
                }
            }
            if (!foundEdge) {
                BESS_WARN("connectPortEntities: Expected existing simulation "
                          "edge was not found");
                rollbackGrown();
                return UUID::null;
            }
        } else {
            if (!sim.connectPorts(srcRef, dstRef, false)) {
                BESS_WARN(
                    "connectPortEntities: SimulationEngine rejected edge");
                rollbackGrown();
                return UUID::null;
            }

            if (txnCtx) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::connectPorts,
                    .src = srcRef,
                    .dst = dstRef,
                });
            }
        }

        const entt::entity connEnt = reg.create();
        const UUID connId = reg.emplace<ECS::Comps::Id>(connEnt).id;
        auto &connComp = reg.emplace<ECS::Comps::Connection>(connEnt);
        connComp.startPortId = startEndpointId;
        connComp.endPortId = endPortId;
        connComp.sourcePortId = sourcePortId;
        connComp.routeMode = mode;
        reg.emplace<ECS::Comps::ConnectionRouteCache>(connEnt);

        if (txnCtx) {
            auto idChange =
                txnCtx->initChange<ECS::Comps::Id>(connId, ChangeType::create);
            idChange.valPtr = reg.try_get<ECS::Comps::Id>(connEnt);
            txnCtx->submitChange(idChange);

            auto connChange = txnCtx->initChange<ECS::Comps::Connection>(
                connId, ChangeType::create);
            connChange.valPtr = &connComp;
            txnCtx->submitChange(connChange);
        }

        if (auto *startJoint =
                reg.try_get<ECS::Comps::ConnectionJoint>(startEnt)) {
            TxnChange change;
            if (txnCtx) {
                change = txnCtx->initChange<ECS::Comps::ConnectionJoint>(
                    startEndpointId, ChangeType::update);
            }
            startJoint->branchConnections.insert(connId);
            if (txnCtx) {
                change.valPtr = startJoint;
                txnCtx->submitChange(change);
            }
        } else {
            attachConnToPort(reg, startEnt, startEndpointId, connId, txnCtx);
        }

        attachConnToPort(reg, endEnt, endPortId, connId, txnCtx);

        if (txnScope) {
            txnScope->commit();
        }

        return connId;
    }

    UUID createJointOnConnection(ProjectSession &session,
                                 const UUID &sceneId,
                                 const UUID &hostConnId,
                                 uint32_t segIdx,
                                 float t) {
        auto scene = session.scenes().getSceneWithId(sceneId);
        if (!scene || !scene->getSceneState()) {
            return UUID::null;
        }

        auto &state = *scene->getSceneState();
        auto &reg = state.getRegistry();
        const entt::entity hostEnt = state.findEntity(hostConnId);
        if (hostEnt == entt::null || !reg.valid(hostEnt)) {
            return UUID::null;
        }
        auto *hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        if (!hostConn) {
            return UUID::null;
        }

        const UUID sourcePortId = hostConn->sourcePortId != UUID::null
                                      ? hostConn->sourcePortId
                                      : hostConn->startPortId;
        if (sourcePortId == UUID::null) {
            return UUID::null;
        }

        uint32_t clampedSeg = 0;
        float clampedT = 0.5f;
        glm::vec2 jointPos{0.f};
        resolveClampedJointOnHost(state,
                                  reg,
                                  hostEnt,
                                  *hostConn,
                                  segIdx,
                                  t,
                                  clampedSeg,
                                  clampedT,
                                  jointPos);

        auto txn = session.getSubSystem<ProjectTx>();
        std::optional<ProjectTx::ScopedTxn> txnScope;
        if (txn) {
            txnScope.emplace(txn->beginScope(sceneId));
        }
        TxnContext *txnCtx = txnScope ? &txnScope->ctx() : nullptr;

        TxnChange hostChange;
        if (txnCtx) {
            hostChange = txnCtx->initChange<ECS::Comps::Connection>(
                hostConnId, ChangeType::update);
        }

        const UUID jointId = spawnJointEntity(reg,
                                              hostConnId,
                                              sourcePortId,
                                              clampedSeg,
                                              clampedT,
                                              jointPos,
                                              UUID::null,
                                              txnCtx);

        hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        hostConn->joints.insert(jointId);

        if (txnCtx) {
            hostChange.valPtr = hostConn;
            txnCtx->submitChange(hostChange);
        }
        if (txnScope) {
            txnScope->commit();
        }

        return jointId;
    }

    std::pair<UUID, UUID>
    createJointAndConnect(ProjectSession &session,
                          const UUID &sceneId,
                          const UUID &hostConnId,
                          uint32_t segIdx,
                          float t,
                          const UUID &inputPortId,
                          ECS::Comps::WireRouteMode mode) {
        auto scene = session.scenes().getSceneWithId(sceneId);
        if (!scene || !scene->getSceneState()) {
            return {UUID::null, UUID::null};
        }

        auto &state = *scene->getSceneState();
        auto &reg = state.getRegistry();
        auto &sim = session.sim();

        const auto [ok, reason] =
            canConnectPortToConnection(state, sim, inputPortId, hostConnId);
        if (!ok) {
            BESS_WARN("createJointAndConnect rejected: {}", reason);
            return {UUID::null, UUID::null};
        }

        const entt::entity hostEnt = state.findEntity(hostConnId);
        const entt::entity endEnt = state.findEntity(inputPortId);
        auto *hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        if (!hostConn || endEnt == entt::null || !reg.valid(endEnt)) {
            return {UUID::null, UUID::null};
        }

        const UUID sourcePortId = hostConn->sourcePortId != UUID::null
                                      ? hostConn->sourcePortId
                                      : hostConn->startPortId;
        const entt::entity sourcePortEnt = state.findEntity(sourcePortId);
        if (sourcePortEnt == entt::null || !reg.valid(sourcePortEnt)) {
            return {UUID::null, UUID::null};
        }

        auto txn = session.getSubSystem<ProjectTx>();
        std::optional<ProjectTx::ScopedTxn> txnScope;
        if (txn) {
            txnScope.emplace(txn->beginScope(sceneId));
        }
        TxnContext *txnCtx = txnScope ? &txnScope->ctx() : nullptr;

        UUID actualInputPortId = inputPortId;
        entt::entity grownInputParent = entt::null;
        if (const auto *inPort = reg.try_get<ECS::Comps::Port>(endEnt);
            inPort && inPort->isResizeTrigger) {
            const auto *parent = reg.try_get<ECS::Comps::Parent>(endEnt);
            const entt::entity ownerEnt =
                (parent && parent->parentId != UUID::null)
                    ? state.findEntity(parent->parentId)
                    : entt::null;
            const UUID newInId =
                Slots::growPortSide(session,
                                    sceneId,
                                    state,
                                    ownerEnt,
                                    ::Bess::SimEngine::PortDirection::input,
                                    txnCtx);
            if (newInId == UUID::null) {
                if (txnScope) {
                    txnScope->cancel();
                }
                return {UUID::null, UUID::null};
            }
            grownInputParent = ownerEnt;
            actualInputPortId = newInId;
        }

        const entt::entity actualEndEnt = state.findEntity(actualInputPortId);
        if (actualEndEnt == entt::null || !reg.valid(actualEndEnt)) {
            if (grownInputParent != entt::null) {
                Slots::shrinkPortSide(session,
                                      sceneId,
                                      state,
                                      grownInputParent,
                                      ::Bess::SimEngine::PortDirection::input,
                                      false,
                                      1,
                                      nullptr);
            }
            if (txnScope) {
                txnScope->cancel();
            }
            return {UUID::null, UUID::null};
        }

        const auto srcRef =
            makePortRef(reg.get<ECS::Comps::Port>(sourcePortEnt));
        const auto dstRef =
            makePortRef(reg.get<ECS::Comps::Port>(actualEndEnt));

        if (!sim.connectPorts(srcRef, dstRef, false)) {
            BESS_WARN("createJointAndConnect: SimulationEngine rejected edge");
            if (grownInputParent != entt::null) {
                Slots::shrinkPortSide(session,
                                      sceneId,
                                      state,
                                      grownInputParent,
                                      ::Bess::SimEngine::PortDirection::input,
                                      false,
                                      1,
                                      nullptr);
            }
            if (txnScope) {
                txnScope->cancel();
            }
            return {UUID::null, UUID::null};
        }

        // Re-fetch hostConn after any port emplace in case storage reallocated.
        hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        uint32_t clampedSeg = 0;
        float clampedT = 0.5f;
        glm::vec2 jointPos{0.f};
        resolveClampedJointOnHost(state,
                                  reg,
                                  hostEnt,
                                  *hostConn,
                                  segIdx,
                                  t,
                                  clampedSeg,
                                  clampedT,
                                  jointPos);

        TxnChange hostChange;
        if (txnCtx) {
            txnCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::connectPorts,
                .src = srcRef,
                .dst = dstRef,
            });
            hostChange = txnCtx->initChange<ECS::Comps::Connection>(
                hostConnId, ChangeType::update);
        }

        // Allocate branch Connection entity first so its UUID can be included
        // in the newly spawned ConnectionJoint's initial snapshot.
        const entt::entity connEnt = reg.create();
        const UUID connId = reg.emplace<ECS::Comps::Id>(connEnt).id;

        const UUID jointId = spawnJointEntity(reg,
                                              hostConnId,
                                              sourcePortId,
                                              clampedSeg,
                                              clampedT,
                                              jointPos,
                                              connId,
                                              txnCtx);

        auto &connComp = reg.emplace<ECS::Comps::Connection>(connEnt);
        connComp.startPortId = jointId;
        connComp.endPortId = actualInputPortId;
        connComp.sourcePortId = sourcePortId;
        connComp.routeMode = mode;
        reg.emplace<ECS::Comps::ConnectionRouteCache>(connEnt);

        // Re-fetch hostConn after emplace in case EnTT storage reallocated.
        hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        hostConn->joints.insert(jointId);

        if (txnCtx) {
            auto cIdChange =
                txnCtx->initChange<ECS::Comps::Id>(connId, ChangeType::create);
            cIdChange.valPtr = reg.try_get<ECS::Comps::Id>(connEnt);
            txnCtx->submitChange(cIdChange);

            auto cCompChange = txnCtx->initChange<ECS::Comps::Connection>(
                connId, ChangeType::create);
            cCompChange.valPtr = &connComp;
            txnCtx->submitChange(cCompChange);

            hostChange.valPtr = hostConn;
            txnCtx->submitChange(hostChange);
        }

        attachConnToPort(reg, actualEndEnt, actualInputPortId, connId, txnCtx);

        if (txnScope) {
            txnScope->commit();
        }

        return {jointId, connId};
    }

    OrderedSet<UUID>
    collectAttachedConnections(const ISceneState &state,
                               entt::registry &reg,
                               const OrderedSet<UUID> &entityIds) {
        OrderedSet<UUID> dependents;
        std::vector<UUID> worklist;
        worklist.reserve(entityIds.size() * 2);
        for (const UUID &id : entityIds) {
            worklist.push_back(id);
        }

        auto enqueueDependent = [&](const UUID &depId) {
            if (depId == UUID::null || entityIds.contains(depId) ||
                dependents.contains(depId)) {
                return;
            }
            dependents.insert(depId);
            worklist.push_back(depId);
        };

        for (size_t idx = 0; idx < worklist.size(); ++idx) {
            const UUID curId = worklist[idx];
            const entt::entity ent = state.findEntity(curId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }

            if (const auto *pc =
                    reg.try_get<ECS::Comps::PortConnections>(ent)) {
                for (const UUID &connId : pc->connections) {
                    enqueueDependent(connId);
                }
            }
            if (const auto *conn = reg.try_get<ECS::Comps::Connection>(ent)) {
                for (const UUID &jointId : conn->joints) {
                    enqueueDependent(jointId);
                }
            }
            if (const auto *joint =
                    reg.try_get<ECS::Comps::ConnectionJoint>(ent)) {
                for (const UUID &branchId : joint->branchConnections) {
                    enqueueDependent(branchId);
                }
            }
        }

        return dependents;
    }

    void detachAndDestroyEntities(ISceneState &state,
                                  entt::registry &reg,
                                  const OrderedSet<UUID> &toDelete,
                                  TxnContext *txnCtx,
                                  OrderedSet<UUID> *outAffectedParentNodes) {
        const bool recordTxn = txnCtx != nullptr && txnCtx->started;

        // Detach deleted wires from surviving port and joint adjacency lists.
        for (const UUID &entId : toDelete) {
            const entt::entity ent = state.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }
            const auto *conn = reg.try_get<ECS::Comps::Connection>(ent);
            if (!conn) {
                continue;
            }

            auto detachFromPort = [&](entt::entity portEnt,
                                      const UUID &portId) {
                if (portEnt == entt::null || !reg.valid(portEnt) ||
                    toDelete.contains(portId)) {
                    return;
                }
                auto *pc = reg.try_get<ECS::Comps::PortConnections>(portEnt);
                if (!pc || !pc->connections.contains(entId)) {
                    return;
                }
                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::PortConnections>(
                        portId, ChangeType::update);
                }
                pc->connections.erase(entId);
                if (recordTxn) {
                    change.valPtr = pc;
                    txnCtx->submitChange(change);
                }

                if (outAffectedParentNodes) {
                    if (const auto *parent =
                            reg.try_get<ECS::Comps::Parent>(portEnt);
                        parent && parent->parentId != UUID::null &&
                        !toDelete.contains(parent->parentId)) {
                        outAffectedParentNodes->insert(parent->parentId);
                    }
                }
            };

            const entt::entity startEnt = state.findEntity(conn->startPortId);
            const entt::entity endEnt = state.findEntity(conn->endPortId);

            if (startEnt != entt::null && reg.valid(startEnt) &&
                !toDelete.contains(conn->startPortId)) {
                if (auto *joint =
                        reg.try_get<ECS::Comps::ConnectionJoint>(startEnt)) {
                    if (joint->branchConnections.contains(entId)) {
                        TxnChange change;
                        if (recordTxn) {
                            change =
                                txnCtx->initChange<ECS::Comps::ConnectionJoint>(
                                    conn->startPortId, ChangeType::update);
                        }
                        joint->branchConnections.erase(entId);
                        if (recordTxn) {
                            change.valPtr = joint;
                            txnCtx->submitChange(change);
                        }
                    }
                } else {
                    detachFromPort(startEnt, conn->startPortId);
                }
            }
            detachFromPort(endEnt, conn->endPortId);
        }

        // Detach deleted joints from surviving host Connection::joints sets.
        for (const UUID &entId : toDelete) {
            const entt::entity ent = state.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }
            const auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(ent);
            if (!joint || joint->hostConnectionId == UUID::null ||
                toDelete.contains(joint->hostConnectionId)) {
                continue;
            }
            const entt::entity hostEnt =
                state.findEntity(joint->hostConnectionId);
            if (hostEnt == entt::null || !reg.valid(hostEnt)) {
                continue;
            }
            auto *hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
            if (hostConn && hostConn->joints.contains(entId)) {
                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::Connection>(
                        joint->hostConnectionId, ChangeType::update);
                }
                hostConn->joints.erase(entId);
                if (recordTxn) {
                    change.valPtr = hostConn;
                    txnCtx->submitChange(change);
                }
            }
        }

        // Detach deleted children from surviving parents' Children sets.
        for (const UUID &entId : toDelete) {
            const entt::entity ent = state.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }
            const auto *parent = reg.try_get<ECS::Comps::Parent>(ent);
            if (!parent || toDelete.contains(parent->parentId)) {
                continue;
            }
            const entt::entity parentEnt = state.findEntity(parent->parentId);
            if (parentEnt == entt::null || !reg.valid(parentEnt)) {
                continue;
            }
            auto *parentChildren = reg.try_get<ECS::Comps::Children>(parentEnt);
            if (parentChildren && parentChildren->children.contains(entId)) {
                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::Children>(
                        parent->parentId, ChangeType::update);
                }
                parentChildren->children.erase(entId);
                if (recordTxn) {
                    change.valPtr = parentChildren;
                    txnCtx->submitChange(change);
                }
            }
        }

        // Detach surviving probes whose target port is being deleted so undo
        // re-attaches them cleanly.
        reg.view<ECS::Comps::Id, ECS::Comps::PortProbe>().each(
            [&](entt::entity probeEnt,
                const ECS::Comps::Id &probeId,
                ECS::Comps::PortProbe &probe) {
                if (toDelete.contains(probeId.id) ||
                    probe.probedPortId == UUID::null ||
                    !toDelete.contains(probe.probedPortId)) {
                    return;
                }
                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::PortProbe>(
                        probeId.id, ChangeType::update);
                }
                probe.probedPortId = UUID::null;
                if (recordTxn) {
                    change.valPtr = &probe;
                    txnCtx->submitChange(change);
                }
                if (auto *hist =
                        reg.try_get<ECS::Comps::PortProbeHistory>(probeEnt)) {
                    hist->samples.clear();
                }
            });

        // Prune deleted ports from surviving MonitorNodes so undo restores
        // them.
        MonitorOps::pruneDeletedPorts(
            reg, toDelete, recordTxn ? txnCtx : nullptr);

        // Strip registered components dynamically and remove Id last so entity
        // index lookups stay valid throughout replay.
        const auto &metas = ECS::Comps::getAllComponentMetas();
        const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();

        for (const UUID &entId : toDelete) {
            const entt::entity ent = state.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }

            if (auto *anims = reg.try_get<ECS::Comps::Animations>(ent)) {
                for (auto &[_, sceneAnims] : anims->animations) {
                    for (auto &[__, clips] : sceneAnims) {
                        for (auto &clip : clips) {
                            if (clip) {
                                clip->stop();
                            }
                        }
                    }
                }
            }

            for (const auto &meta : metas) {
                if (meta.id == idTid) {
                    continue;
                }
                if (!ECS::Comps::hasCompByTId(meta.id, reg, ent)) {
                    continue;
                }
                if (recordTxn && meta.serializable) {
                    txnCtx->captureRemoveByTId(meta.id, entId, reg, ent);
                }
                ECS::Comps::removeCompByTId(meta.id, reg, ent);
            }

            if (ECS::Comps::hasCompByTId(idTid, reg, ent)) {
                if (recordTxn) {
                    txnCtx->captureRemoveByTId(idTid, entId, reg, ent);
                }
                ECS::Comps::removeCompByTId(idTid, reg, ent);
            }

            if (reg.valid(ent)) {
                reg.destroy(ent);
            }
        }
    }

    void reprojectConnectionJoints(
        ISceneState &state,
        entt::registry &reg,
        entt::entity connEnt,
        const std::vector<std::pair<UUID, glm::vec2>> &prevJointPositions,
        TxnContext *txnCtx) {
        if (connEnt == entt::null || !reg.valid(connEnt) ||
            prevJointPositions.empty()) {
            return;
        }
        if (!ensureConnectionRoute(state, reg, connEnt)) {
            return;
        }
        const auto &conn = reg.get<ECS::Comps::Connection>(connEnt);
        const auto &cache = reg.get<ECS::Comps::ConnectionRouteCache>(connEnt);

        for (const auto &[jointId, oldPos] : prevJointPositions) {
            const entt::entity jointEnt = state.findEntity(jointId);
            if (jointEnt == entt::null || !reg.valid(jointEnt)) {
                continue;
            }
            auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(jointEnt);
            if (!joint) {
                continue;
            }

            uint32_t newSegIdx = 0;
            float newT = 0.5f;
            glm::vec2 closestPt{0.f};
            if (!projectPointOntoRoute(cache.points,
                                       conn.routeMode,
                                       oldPos,
                                       newSegIdx,
                                       newT,
                                       closestPt)) {
                continue;
            }

            TxnChange change;
            if (txnCtx && txnCtx->started) {
                change = txnCtx->initChange<ECS::Comps::ConnectionJoint>(
                    jointId, ChangeType::update);
            }
            joint->segIdx = newSegIdx;
            joint->t = std::clamp(newT, 0.04f, 0.96f);
            if (auto *tf = reg.try_get<ECS::Comps::Transform>(jointEnt)) {
                tf->position = glm::vec3(closestPt, tf->position.z);
            }
            if (txnCtx && txnCtx->started) {
                change.valPtr = joint;
                txnCtx->submitChange(change);
            }
        }
    }
} // namespace Bess::Core::Canvas::Connections
