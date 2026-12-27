#include "bess_core/scene_v2/connection_ops.h"
#include "common/logger.h"

#include <algorithm>
#include <cmath>

namespace Bess::Core::Canvas::ConnectionsV2 {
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
                outSeg = hostConn.routeMode == ECS::Comps::WireRouteMode::bezier
                             ? 0u
                             : std::min<uint32_t>(
                                   segIdx,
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
            ent = state.findEntity(parent->parentId);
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
        const entt::entity parentEnt = state.findEntity(parent->parentId);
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

        const entt::entity startEnt = state.findEntity(conn->startPortId);
        const entt::entity endEnt = state.findEntity(conn->endPortId);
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

        auto &cache =
            reg.get_or_emplace<ECS::Comps::ConnectionRouteCache>(connEnt);
        cache.cachedBaseZ = std::min(0.f, std::min(startWorld3.z, endWorld3.z));

        constexpr float kDirtyEps = 0.01f;
        const bool dirty =
            !cache.valid || cache.cachedMode != conn->routeMode ||
            cache.cachedHasCustomSegments != conn->hasCustomSegments ||
            cache.cachedSegments != conn->segments ||
            glm::length(cache.cachedStart - startPos) > kDirtyEps ||
            glm::length(cache.cachedEnd - endPos) > kDirtyEps ||
            glm::length(cache.cachedStartParentPos - startParentPos) >
                kDirtyEps ||
            glm::length(cache.cachedEndParentPos - endParentPos) > kDirtyEps ||
            glm::length(cache.cachedStartParentSize - startParentSize) >
                kDirtyEps ||
            glm::length(cache.cachedEndParentSize - endParentSize) > kDirtyEps;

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
            computeWireRoute(routeIn, cache.points);

            cache.cachedStart = startPos;
            cache.cachedEnd = endPos;
            cache.cachedStartParentPos = startParentPos;
            cache.cachedEndParentPos = endParentPos;
            cache.cachedStartParentSize = startParentSize;
            cache.cachedEndParentSize = endParentSize;
            cache.cachedMode = conn->routeMode;
            cache.cachedHasCustomSegments = conn->hasCustomSegments;
            cache.cachedSegments = conn->segments;
            cache.valid = true;
        }

        return !cache.points.empty();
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

        auto portView = reg.view<ECS::Comps::Id,
                                 ECS::Comps::Port,
                                 ECS::Comps::Transform>();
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
                        UUID *outSourcePortId) {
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
                return {false, "A wire joint can only connect to an input port"};
            }
            startEndpointId = endpointAId;
            endPortId = endpointBId;
            sourcePortId = jointA->sourcePortId;
            endEnt = entB;
        } else if (portA && jointB) {
            if (portA->dir != ::Bess::SimEngine::PortDirection::input) {
                return {false, "A wire joint can only connect to an input port"};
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

        if (const auto *endConns =
                reg.try_get<ECS::Comps::PortConnections>(endEnt)) {
            for (const UUID &existingConnId : endConns->connections) {
                const entt::entity connEnt = state.findEntity(existingConnId);
                if (connEnt == entt::null || !reg.valid(connEnt)) {
                    continue;
                }
                if (const auto *conn =
                        reg.try_get<ECS::Comps::Connection>(connEnt)) {
                    const UUID existingSrc =
                        conn->sourcePortId != UUID::null ? conn->sourcePortId
                                                         : conn->startPortId;
                    if (existingSrc == sourcePortId &&
                        conn->endPortId == endPortId) {
                        return {false, "Ports are already connected"};
                    }
                }
            }
        }

        const auto srcRef = makePortRef(*srcPort);
        const auto dstRef = makePortRef(*dstPort);
        const auto [simOk, simMsg] = sim.canConnectPorts(srcRef, dstRef);
        if (!simOk) {
            return {false, simMsg};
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
                             ECS::Comps::WireRouteMode mode) {
        auto scene = session.scenesV2().getSceneWithId(sceneId);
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
                                                      &sourcePortId);
        if (!ok) {
            BESS_WARN("connectPortEntities rejected: {}", reason);
            return UUID::null;
        }

        const entt::entity startEnt = state.findEntity(startEndpointId);
        const entt::entity endEnt = state.findEntity(endPortId);
        const entt::entity sourcePortEnt = state.findEntity(sourcePortId);
        const auto srcRef =
            makePortRef(reg.get<ECS::Comps::Port>(sourcePortEnt));
        const auto dstRef = makePortRef(reg.get<ECS::Comps::Port>(endEnt));

        if (!sim.connectPorts(srcRef, dstRef, false)) {
            BESS_WARN("connectPortEntities: SimulationEngine rejected edge");
            return UUID::null;
        }

        auto txn = session.getSubSystem<ProjectTxV2>();
        TxnContext txnCtx;
        if (txn) {
            txnCtx = txn->begin(sceneId);
            txnCtx.recordSimOp(SimTxnOp{
                .type = SimOpType::connectPorts,
                .src = srcRef,
                .dst = dstRef,
            });
        }

        const entt::entity connEnt = reg.create();
        const UUID connId = reg.emplace<ECS::Comps::Id>(connEnt).id;
        auto &connComp = reg.emplace<ECS::Comps::Connection>(connEnt);
        connComp.startPortId = startEndpointId;
        connComp.endPortId = endPortId;
        connComp.sourcePortId = sourcePortId;
        connComp.routeMode = mode;
        auto &routeCache =
            reg.emplace<ECS::Comps::ConnectionRouteCache>(connEnt);

        if (txn) {
            auto idChange =
                txnCtx.initChange<ECS::Comps::Id>(connId, ChangeType::create);
            idChange.valPtr = reg.try_get<ECS::Comps::Id>(connEnt);
            txnCtx.submitChange(idChange);

            auto connChange = txnCtx.initChange<ECS::Comps::Connection>(
                connId, ChangeType::create);
            connChange.valPtr = &connComp;
            txnCtx.submitChange(connChange);

            auto cacheChange =
                txnCtx.initChange<ECS::Comps::ConnectionRouteCache>(
                    connId, ChangeType::create);
            cacheChange.valPtr = &routeCache;
            txnCtx.submitChange(cacheChange);
        }

        if (auto *startJoint =
                reg.try_get<ECS::Comps::ConnectionJoint>(startEnt)) {
            TxnChange change;
            if (txn) {
                change = txnCtx.initChange<ECS::Comps::ConnectionJoint>(
                    startEndpointId, ChangeType::update);
            }
            startJoint->branchConnections.insert(connId);
            if (txn) {
                change.valPtr = startJoint;
                txnCtx.submitChange(change);
            }
        } else {
            attachConnToPort(
                reg, startEnt, startEndpointId, connId, txn ? &txnCtx : nullptr);
        }

        attachConnToPort(
            reg, endEnt, endPortId, connId, txn ? &txnCtx : nullptr);

        if (txn) {
            txn->end(txnCtx);
        }

        return connId;
    }

    UUID createJointOnConnection(ProjectSession &session,
                                 const UUID &sceneId,
                                 const UUID &hostConnId,
                                 uint32_t segIdx,
                                 float t) {
        auto scene = session.scenesV2().getSceneWithId(sceneId);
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
        resolveClampedJointOnHost(
            state, reg, hostEnt, *hostConn, segIdx, t, clampedSeg, clampedT,
            jointPos);

        auto txn = session.getSubSystem<ProjectTxV2>();
        TxnContext txnCtx;
        TxnChange hostChange;
        if (txn) {
            txnCtx = txn->begin(sceneId);
            hostChange = txnCtx.initChange<ECS::Comps::Connection>(
                hostConnId, ChangeType::update);
        }

        const UUID jointId = spawnJointEntity(reg,
                                              hostConnId,
                                              sourcePortId,
                                              clampedSeg,
                                              clampedT,
                                              jointPos,
                                              UUID::null,
                                              txn ? &txnCtx : nullptr);

        hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        hostConn->joints.insert(jointId);

        if (txn) {
            hostChange.valPtr = hostConn;
            txnCtx.submitChange(hostChange);
            txn->end(txnCtx);
        }

        return jointId;
    }

    std::pair<UUID, UUID> createJointAndConnect(ProjectSession &session,
                                                const UUID &sceneId,
                                                const UUID &hostConnId,
                                                uint32_t segIdx,
                                                float t,
                                                const UUID &inputPortId,
                                                ECS::Comps::WireRouteMode mode) {
        auto scene = session.scenesV2().getSceneWithId(sceneId);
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

        const auto srcRef =
            makePortRef(reg.get<ECS::Comps::Port>(sourcePortEnt));
        const auto dstRef = makePortRef(reg.get<ECS::Comps::Port>(endEnt));

        if (!sim.connectPorts(srcRef, dstRef, false)) {
            BESS_WARN("createJointAndConnect: SimulationEngine rejected edge");
            return {UUID::null, UUID::null};
        }

        uint32_t clampedSeg = 0;
        float clampedT = 0.5f;
        glm::vec2 jointPos{0.f};
        resolveClampedJointOnHost(
            state, reg, hostEnt, *hostConn, segIdx, t, clampedSeg, clampedT,
            jointPos);

        auto txn = session.getSubSystem<ProjectTxV2>();
        TxnContext txnCtx;
        TxnChange hostChange;
        if (txn) {
            txnCtx = txn->begin(sceneId);
            txnCtx.recordSimOp(SimTxnOp{
                .type = SimOpType::connectPorts,
                .src = srcRef,
                .dst = dstRef,
            });
            hostChange = txnCtx.initChange<ECS::Comps::Connection>(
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
                                              txn ? &txnCtx : nullptr);

        auto &connComp = reg.emplace<ECS::Comps::Connection>(connEnt);
        connComp.startPortId = jointId;
        connComp.endPortId = inputPortId;
        connComp.sourcePortId = sourcePortId;
        connComp.routeMode = mode;
        auto &routeCache =
            reg.emplace<ECS::Comps::ConnectionRouteCache>(connEnt);

        // Re-fetch hostConn after emplace in case EnTT storage reallocated.
        hostConn = reg.try_get<ECS::Comps::Connection>(hostEnt);
        hostConn->joints.insert(jointId);

        if (txn) {
            auto cIdChange =
                txnCtx.initChange<ECS::Comps::Id>(connId, ChangeType::create);
            cIdChange.valPtr = reg.try_get<ECS::Comps::Id>(connEnt);
            txnCtx.submitChange(cIdChange);

            auto cCompChange = txnCtx.initChange<ECS::Comps::Connection>(
                connId, ChangeType::create);
            cCompChange.valPtr = &connComp;
            txnCtx.submitChange(cCompChange);

            auto cCacheChange =
                txnCtx.initChange<ECS::Comps::ConnectionRouteCache>(
                    connId, ChangeType::create);
            cCacheChange.valPtr = &routeCache;
            txnCtx.submitChange(cCacheChange);

            hostChange.valPtr = hostConn;
            txnCtx.submitChange(hostChange);
        }

        attachConnToPort(
            reg, endEnt, inputPortId, connId, txn ? &txnCtx : nullptr);

        if (txn) {
            txn->end(txnCtx);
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
} // namespace Bess::Core::Canvas::ConnectionsV2
