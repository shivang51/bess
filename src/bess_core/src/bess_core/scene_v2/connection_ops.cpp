#include "bess_core/scene_v2/connection_ops.h"
#include "common/logger.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Bess::Core::Canvas::ConnectionsV2 {
    namespace {
        constexpr float kWireStubLength = 22.f;
        constexpr float kGateLoopMargin = 20.f;
        constexpr float kJointRadius = 8.f;
        constexpr float kStraightEps = 0.5f;
        constexpr float kSnapZeroEps = 4.f;
        constexpr float kMinSplitSegLen = 28.f;
        constexpr float kMinStraightSplitLen = 36.f;
        constexpr int kBezierProjectionSamples = 24;

        ECS::Comps::WireSegOrientation
        oppositeOrientation(ECS::Comps::WireSegOrientation ori) {
            return ori == ECS::Comps::WireSegOrientation::horizontal
                       ? ECS::Comps::WireSegOrientation::vertical
                       : ECS::Comps::WireSegOrientation::horizontal;
        }

        void pushUniquePoint(std::vector<glm::vec2> &pts, const glm::vec2 &p) {
            if (!pts.empty() &&
                glm::length(pts.back() - p) < kStraightEps) {
                return;
            }
            pts.push_back(p);
        }

        // Remove redundant collinear intermediate points for auto-routed
        // polylines so rounded corners stay crisp.
        void simplifyCollinear(std::vector<glm::vec2> &pts) {
            if (pts.size() <= 2) {
                return;
            }
            std::vector<glm::vec2> clean;
            clean.reserve(pts.size());
            clean.push_back(pts.front());
            for (size_t i = 1; i + 1 < pts.size(); ++i) {
                const glm::vec2 a = clean.back();
                const glm::vec2 b = pts[i];
                const glm::vec2 c = pts[i + 1];
                const bool sameX = std::abs(a.x - b.x) < kStraightEps &&
                                   std::abs(b.x - c.x) < kStraightEps;
                const bool sameY = std::abs(a.y - b.y) < kStraightEps &&
                                   std::abs(b.y - c.y) < kStraightEps;
                if (!sameX && !sameY) {
                    clean.push_back(b);
                }
            }
            clean.push_back(pts.back());
            pts = std::move(clean);
        }

        glm::vec2 evalCubicBezier(const glm::vec2 &p0,
                                  const glm::vec2 &c1,
                                  const glm::vec2 &c2,
                                  const glm::vec2 &p1,
                                  float t) {
            const float u = 1.f - t;
            const float uu = u * u;
            const float tt = t * t;
            return (uu * u) * p0 + (3.f * uu * t) * c1 + (3.f * u * tt) * c2 +
                   (tt * t) * p1;
        }

        void evaluateCustomSegments(
            const glm::vec2 &startPos,
            const glm::vec2 &endPos,
            std::span<const ECS::Comps::WireSegment> segments,
            std::vector<glm::vec2> &outPoints) {
            outPoints.clear();
            outPoints.reserve(segments.size() + 2);
            glm::vec2 cur = startPos;
            outPoints.push_back(cur);

            for (size_t i = 0; i < segments.size(); ++i) {
                const auto &seg = segments[i];
                const bool isLastStored = (i + 1 == segments.size());
                if (isLastStored) {
                    // Auto-close the final stored segment orthogonally onto
                    // endPos's axis so the implicit tail terminates cleanly.
                    if (seg.orientation ==
                        ECS::Comps::WireSegOrientation::horizontal) {
                        cur.x = endPos.x;
                    } else {
                        cur.y = endPos.y;
                    }
                } else {
                    if (seg.orientation ==
                        ECS::Comps::WireSegOrientation::horizontal) {
                        cur.x += seg.delta;
                    } else {
                        cur.y += seg.delta;
                    }
                }
                outPoints.push_back(cur);
            }

            outPoints.push_back(endPos);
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

    glm::vec2 evalRoutePoint(const std::vector<glm::vec2> &points,
                             ECS::Comps::WireRouteMode mode,
                             uint32_t segIdx,
                             float t) {
        if (points.empty()) {
            return {0.f, 0.f};
        }
        if (points.size() == 1) {
            return points.front();
        }
        const float ct = std::clamp(t, 0.f, 1.f);
        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            return evalCubicBezier(
                points[0], points[1], points[2], points[3], ct);
        }

        const size_t maxSeg = points.size() - 2;
        const size_t idx = std::min<size_t>(segIdx, maxSeg);
        return glm::mix(points[idx], points[idx + 1], ct);
    }

    bool projectPointOntoRoute(const std::vector<glm::vec2> &points,
                               ECS::Comps::WireRouteMode mode,
                               const glm::vec2 &worldPos,
                               uint32_t &outSegIdx,
                               float &outT,
                               glm::vec2 &outClosestPt) {
        if (points.size() < 2) {
            return false;
        }

        float bestDistSq = std::numeric_limits<float>::max();
        uint32_t bestSeg = 0;
        float bestT = 0.5f;
        glm::vec2 bestPt = points.front();

        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            glm::vec2 prev = points[0];
            for (int i = 1; i <= kBezierProjectionSamples; ++i) {
                const float t1 = static_cast<float>(i) /
                                 static_cast<float>(kBezierProjectionSamples);
                const float t0 = static_cast<float>(i - 1) /
                                 static_cast<float>(kBezierProjectionSamples);
                const glm::vec2 cur = evalCubicBezier(
                    points[0], points[1], points[2], points[3], t1);
                const glm::vec2 ab = cur - prev;
                const float lenSq = glm::dot(ab, ab);
                const float localT =
                    lenSq > 1e-6f
                        ? std::clamp(glm::dot(worldPos - prev, ab) / lenSq,
                                     0.f,
                                     1.f)
                        : 0.f;
                const glm::vec2 proj = prev + ab * localT;
                const glm::vec2 diff = worldPos - proj;
                const float distSq = glm::dot(diff, diff);
                if (distSq < bestDistSq) {
                    bestDistSq = distSq;
                    bestSeg = 0;
                    bestT = glm::mix(t0, t1, localT);
                }
                prev = cur;
            }
            bestPt = evalCubicBezier(
                points[0], points[1], points[2], points[3], bestT);
            outSegIdx = bestSeg;
            outT = bestT;
            outClosestPt = bestPt;
            return true;
        }

        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const glm::vec2 &a = points[i];
            const glm::vec2 &b = points[i + 1];
            const glm::vec2 ab = b - a;
            const float lenSq = glm::dot(ab, ab);
            const float localT =
                lenSq > 1e-6f
                    ? std::clamp(glm::dot(worldPos - a, ab) / lenSq, 0.f, 1.f)
                    : 0.f;
            const glm::vec2 proj = a + ab * localT;
            const glm::vec2 diff = worldPos - proj;
            const float distSq = glm::dot(diff, diff);
            if (distSq < bestDistSq) {
                bestDistSq = distSq;
                bestSeg = static_cast<uint32_t>(i);
                bestT = localT;
                bestPt = proj;
            }
        }

        outSegIdx = bestSeg;
        outT = bestT;
        outClosestPt = bestPt;
        return true;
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

        // Prevent duplicate logical connections between the exact same
        // (sourcePortId -> endPortId) pair, whether direct or via a joint.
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
        const auto &srcPort = reg.get<ECS::Comps::Port>(sourcePortEnt);
        const auto &dstPort = reg.get<ECS::Comps::Port>(endEnt);
        const auto srcRef = makePortRef(srcPort);
        const auto dstRef = makePortRef(dstPort);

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

        auto attachToPort = [&](entt::entity portEnt, const UUID &portId) {
            const bool hadConns =
                reg.all_of<ECS::Comps::PortConnections>(portEnt);
            if (!hadConns) {
                auto &pc = reg.emplace<ECS::Comps::PortConnections>(portEnt);
                pc.connections.insert(connId);
                if (txn) {
                    auto change =
                        txnCtx.initChange<ECS::Comps::PortConnections>(
                            portId, ChangeType::create);
                    change.valPtr = &pc;
                    txnCtx.submitChange(change);
                }
            } else {
                TxnChange change;
                if (txn) {
                    change = txnCtx.initChange<ECS::Comps::PortConnections>(
                        portId, ChangeType::update);
                }
                auto &pc = reg.get<ECS::Comps::PortConnections>(portEnt);
                pc.connections.insert(connId);
                if (txn) {
                    change.valPtr = &pc;
                    txnCtx.submitChange(change);
                }
            }
        };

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
            attachToPort(startEnt, startEndpointId);
        }

        attachToPort(endEnt, endPortId);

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

        ensureConnectionRoute(state, reg, hostEnt);
        const auto *hostCache =
            reg.try_get<ECS::Comps::ConnectionRouteCache>(hostEnt);
        const float clampedT = std::clamp(t, 0.04f, 0.96f);
        uint32_t clampedSeg = segIdx;
        glm::vec2 jointPos{0.f};
        if (hostCache && hostCache->points.size() >= 2) {
            if (hostConn->routeMode == ECS::Comps::WireRouteMode::bezier) {
                clampedSeg = 0;
            } else {
                clampedSeg = std::min<uint32_t>(
                    segIdx, static_cast<uint32_t>(hostCache->points.size() - 2));
            }
            jointPos = evalRoutePoint(
                hostCache->points, hostConn->routeMode, clampedSeg, clampedT);
        }

        auto txn = session.getSubSystem<ProjectTxV2>();
        TxnContext txnCtx;
        TxnChange hostChange;
        if (txn) {
            txnCtx = txn->begin(sceneId);
            hostChange = txnCtx.initChange<ECS::Comps::Connection>(
                hostConnId, ChangeType::update);
        }

        const entt::entity jointEnt = reg.create();
        const UUID jointId = reg.emplace<ECS::Comps::Id>(jointEnt).id;
        auto &jointComp = reg.emplace<ECS::Comps::ConnectionJoint>(jointEnt);
        jointComp.hostConnectionId = hostConnId;
        jointComp.sourcePortId = sourcePortId;
        jointComp.segIdx = clampedSeg;
        jointComp.t = clampedT;
        auto &tfComp = reg.emplace<ECS::Comps::Transform>(
            jointEnt, glm::vec2(8.f, 8.f), glm::vec3(jointPos, 0.f));

        hostConn->joints.insert(jointId);

        if (txn) {
            auto idChange =
                txnCtx.initChange<ECS::Comps::Id>(jointId, ChangeType::create);
            idChange.valPtr = reg.try_get<ECS::Comps::Id>(jointEnt);
            txnCtx.submitChange(idChange);

            auto jointChange = txnCtx.initChange<ECS::Comps::ConnectionJoint>(
                jointId, ChangeType::create);
            jointChange.valPtr = &jointComp;
            txnCtx.submitChange(jointChange);

            auto tfChange = txnCtx.initChange<ECS::Comps::Transform>(
                jointId, ChangeType::create);
            tfChange.valPtr = &tfComp;
            txnCtx.submitChange(tfChange);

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

        const auto &srcPort = reg.get<ECS::Comps::Port>(sourcePortEnt);
        const auto &dstPort = reg.get<ECS::Comps::Port>(endEnt);
        const auto srcRef = makePortRef(srcPort);
        const auto dstRef = makePortRef(dstPort);

        if (!sim.connectPorts(srcRef, dstRef, false)) {
            BESS_WARN("createJointAndConnect: SimulationEngine rejected edge");
            return {UUID::null, UUID::null};
        }

        ensureConnectionRoute(state, reg, hostEnt);
        const auto *hostCache =
            reg.try_get<ECS::Comps::ConnectionRouteCache>(hostEnt);
        const float clampedT = std::clamp(t, 0.04f, 0.96f);
        uint32_t clampedSeg = segIdx;
        glm::vec2 jointPos{0.f};
        if (hostCache && hostCache->points.size() >= 2) {
            if (hostConn->routeMode == ECS::Comps::WireRouteMode::bezier) {
                clampedSeg = 0;
            } else {
                clampedSeg = std::min<uint32_t>(
                    segIdx, static_cast<uint32_t>(hostCache->points.size() - 2));
            }
            jointPos = evalRoutePoint(
                hostCache->points, hostConn->routeMode, clampedSeg, clampedT);
        }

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

        // Create branch Connection entity first so its UUID can be included in
        // the newly created ConnectionJoint's initial snapshot.
        const entt::entity connEnt = reg.create();
        const UUID connId = reg.emplace<ECS::Comps::Id>(connEnt).id;

        const entt::entity jointEnt = reg.create();
        const UUID jointId = reg.emplace<ECS::Comps::Id>(jointEnt).id;

        auto &jointComp = reg.emplace<ECS::Comps::ConnectionJoint>(jointEnt);
        jointComp.hostConnectionId = hostConnId;
        jointComp.sourcePortId = sourcePortId;
        jointComp.segIdx = clampedSeg;
        jointComp.t = clampedT;
        jointComp.branchConnections.insert(connId);

        auto &jointTf = reg.emplace<ECS::Comps::Transform>(
            jointEnt, glm::vec2(8.f, 8.f), glm::vec3(jointPos, 0.f));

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
            auto jIdChange =
                txnCtx.initChange<ECS::Comps::Id>(jointId, ChangeType::create);
            jIdChange.valPtr = reg.try_get<ECS::Comps::Id>(jointEnt);
            txnCtx.submitChange(jIdChange);

            auto jCompChange = txnCtx.initChange<ECS::Comps::ConnectionJoint>(
                jointId, ChangeType::create);
            jCompChange.valPtr = &jointComp;
            txnCtx.submitChange(jCompChange);

            auto jTfChange = txnCtx.initChange<ECS::Comps::Transform>(
                jointId, ChangeType::create);
            jTfChange.valPtr = &jointTf;
            txnCtx.submitChange(jTfChange);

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

        // Attach branch connection to destination input port.
        const bool hadConns = reg.all_of<ECS::Comps::PortConnections>(endEnt);
        if (!hadConns) {
            auto &pc = reg.emplace<ECS::Comps::PortConnections>(endEnt);
            pc.connections.insert(connId);
            if (txn) {
                auto change = txnCtx.initChange<ECS::Comps::PortConnections>(
                    inputPortId, ChangeType::create);
                change.valPtr = &pc;
                txnCtx.submitChange(change);
            }
        } else {
            TxnChange change;
            if (txn) {
                change = txnCtx.initChange<ECS::Comps::PortConnections>(
                    inputPortId, ChangeType::update);
            }
            auto &pc = reg.get<ECS::Comps::PortConnections>(endEnt);
            pc.connections.insert(connId);
            if (txn) {
                change.valPtr = &pc;
                txnCtx.submitChange(change);
            }
        }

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

    void computeWireRoute(const WireRouteInput &input,
                          std::vector<glm::vec2> &outPoints) {
        outPoints.clear();
        const glm::vec2 start = input.startPos;
        const glm::vec2 end = input.endPos;

        if (input.mode == ECS::Comps::WireRouteMode::bezier) {
            const float dx = std::abs(end.x - start.x);
            const float handle = std::clamp(dx * 0.5f, 40.f, 180.f);
            outPoints.reserve(4);
            outPoints.push_back(start);
            outPoints.push_back({start.x + handle, start.y});
            outPoints.push_back({end.x - handle, end.y});
            outPoints.push_back(end);
            return;
        }

        if (input.hasCustomSegments && !input.segments.empty()) {
            evaluateCustomSegments(start, end, input.segments, outPoints);
            return;
        }

        // Default auto-routed orthogonal Manhattan wire:
        // Forward case: clean 3-segment Z-route through midpoint X.
        if (end.x >= start.x + (kWireStubLength * 2.f)) {
            outPoints.reserve(4);
            pushUniquePoint(outPoints, start);
            if (std::abs(start.y - end.y) >= kStraightEps) {
                const float midX = (start.x + end.x) * 0.5f;
                pushUniquePoint(outPoints, {midX, start.y});
                pushUniquePoint(outPoints, {midX, end.y});
            }
            pushUniquePoint(outPoints, end);
            simplifyCollinear(outPoints);
            return;
        }

        // Backward case: exit right, loop cleanly above or below gate bounds,
        // then enter left into the target input port.
        float exitX = start.x + kWireStubLength;
        float enterX = end.x - kWireStubLength;
        if (input.hasStartBounds) {
            exitX = std::max(exitX,
                             input.startParentPos.x +
                                 (input.startParentSize.x * 0.5f) +
                                 kGateLoopMargin);
        }
        if (input.hasEndBounds) {
            enterX = std::min(enterX,
                              input.endParentPos.x -
                                  (input.endParentSize.x * 0.5f) -
                                  kGateLoopMargin);
        }

        float topCorridorY = std::min(start.y, end.y) - kGateLoopMargin * 2.f;
        float bottomCorridorY =
            std::max(start.y, end.y) + kGateLoopMargin * 2.f;

        if (input.hasStartBounds) {
            topCorridorY = std::min(topCorridorY,
                                    input.startParentPos.y -
                                        (input.startParentSize.y * 0.5f) -
                                        kGateLoopMargin);
            bottomCorridorY = std::max(bottomCorridorY,
                                       input.startParentPos.y +
                                           (input.startParentSize.y * 0.5f) +
                                           kGateLoopMargin);
        }
        if (input.hasEndBounds) {
            topCorridorY = std::min(topCorridorY,
                                    input.endParentPos.y -
                                        (input.endParentSize.y * 0.5f) -
                                        kGateLoopMargin);
            bottomCorridorY = std::max(bottomCorridorY,
                                       input.endParentPos.y +
                                           (input.endParentSize.y * 0.5f) +
                                           kGateLoopMargin);
        }

        // Choose whichever corridor minimizes vertical travel distance.
        const float topCost =
            std::abs(start.y - topCorridorY) + std::abs(end.y - topCorridorY);
        const float bottomCost = std::abs(start.y - bottomCorridorY) +
                                 std::abs(end.y - bottomCorridorY);
        const float corridorY =
            topCost <= bottomCost ? topCorridorY : bottomCorridorY;

        outPoints.reserve(6);
        pushUniquePoint(outPoints, start);
        pushUniquePoint(outPoints, {exitX, start.y});
        pushUniquePoint(outPoints, {exitX, corridorY});
        pushUniquePoint(outPoints, {enterX, corridorY});
        pushUniquePoint(outPoints, {enterX, end.y});
        pushUniquePoint(outPoints, end);
        simplifyCollinear(outPoints);
    }

    bool getWireSegmentOrientation(const std::vector<glm::vec2> &points,
                                   ECS::Comps::WireRouteMode mode,
                                   uint32_t segIdx,
                                   bool &outIsVertical) {
        if (mode != ECS::Comps::WireRouteMode::orthogonal ||
            points.size() < 2) {
            return false;
        }
        const size_t segCount = points.size() - 1;
        if (segIdx >= segCount) {
            return false;
        }

        const glm::vec2 &a = points[segIdx];
        const glm::vec2 &b = points[segIdx + 1];
        const float dx = std::abs(b.x - a.x);
        const float dy = std::abs(b.y - a.y);
        if (dx < 1e-4f && dy < 1e-4f) {
            // Degenerate zero-length segment: infer from neighbor if available.
            if (segIdx > 0) {
                const glm::vec2 &prev = points[segIdx - 1];
                const bool prevVert =
                    std::abs(a.x - prev.x) < std::abs(a.y - prev.y);
                outIsVertical = !prevVert;
                return true;
            }
            if (segIdx + 2 < points.size()) {
                const glm::vec2 &next = points[segIdx + 2];
                const bool nextVert =
                    std::abs(next.x - b.x) < std::abs(next.y - b.y);
                outIsVertical = !nextVert;
                return true;
            }
            outIsVertical = false;
            return true;
        }
        outIsVertical = dy > dx;
        return true;
    }

    WireSegmentDragPrep
    prepareWireSegmentDrag(ECS::Comps::Connection &conn,
                           const std::vector<glm::vec2> &currentPoints,
                           uint32_t segIdx,
                           bool startIsJoint) {
        WireSegmentDragPrep prep{};
        if (conn.routeMode != ECS::Comps::WireRouteMode::orthogonal ||
            currentPoints.size() < 2) {
            return prep;
        }

        using Ori = ECS::Comps::WireSegOrientation;

        if (!conn.hasCustomSegments || conn.segments.empty()) {
            if (currentPoints.size() == 2) {
                // Straight 2-point wire: immediately materialize into a clean
                // U-detour keeping port stubs intact on both ends.
                const glm::vec2 d = currentPoints[1] - currentPoints[0];
                const bool isHoriz = std::abs(d.x) >= std::abs(d.y);
                const float len = isHoriz ? d.x : d.y;
                const Ori ori = isHoriz ? Ori::horizontal : Ori::vertical;
                const Ori opp = oppositeOrientation(ori);

                if (std::abs(len) >= kMinStraightSplitLen) {
                    const float sign = len >= 0.f ? 1.f : -1.f;
                    const float stub =
                        sign * std::clamp(std::abs(len) * 0.25f, 16.f, 28.f);
                    conn.segments = {
                        {ori, stub},
                        {opp, 0.f},
                        {ori, len - (2.f * stub)},
                        {opp, 0.f},
                    };
                    conn.hasCustomSegments = true;
                    prep.activeSegIdx = 2;
                    prep.isVerticalSeg = (ori == Ori::vertical);
                    prep.insertedAtFront = 2;
                    prep.valid = true;
                    return prep;
                }

                conn.segments = {
                    {opp, 0.f},
                    {ori, len},
                };
                conn.hasCustomSegments = true;
                prep.activeSegIdx = 1;
                prep.isVerticalSeg = (ori == Ori::vertical);
                prep.insertedAtFront = 1;
                prep.valid = true;
                return prep;
            }

            const size_t k = currentPoints.size() - 2;
            conn.segments.clear();
            conn.segments.reserve(k);
            for (size_t i = 0; i < k; ++i) {
                const glm::vec2 d = currentPoints[i + 1] - currentPoints[i];
                Ori ori;
                if (i == 0) {
                    ori = std::abs(d.x) >= std::abs(d.y) ? Ori::horizontal
                                                         : Ori::vertical;
                } else {
                    ori = oppositeOrientation(conn.segments.back().orientation);
                }
                const float delta = (ori == Ori::horizontal) ? d.x : d.y;
                conn.segments.push_back({ori, delta});
            }
            conn.hasCustomSegments = true;
        }

        const size_t k = conn.segments.size();
        if (segIdx > k) {
            return prep;
        }

        if (segIdx == 0) {
            const Ori ori0 = conn.segments[0].orientation;
            const Ori opp0 = oppositeOrientation(ori0);
            const glm::vec2 &p0 = currentPoints[0];
            const glm::vec2 &p1 = currentPoints[1];
            const float len0 =
                (ori0 == Ori::horizontal) ? (p1.x - p0.x) : (p1.y - p0.y);

            if (!startIsJoint && std::abs(len0) >= kMinSplitSegLen) {
                const float sign = len0 >= 0.f ? 1.f : -1.f;
                const float stub =
                    sign * std::clamp(std::abs(len0) * 0.3f, 18.f, 28.f);
                conn.segments.insert(conn.segments.begin(),
                                     {{ori0, stub}, {opp0, 0.f}});
                if (conn.segments.size() > 3) {
                    conn.segments[2].delta -= stub;
                }
                prep.activeSegIdx = 2;
                prep.isVerticalSeg = (ori0 == Ori::vertical);
                prep.insertedAtFront = 2;
                prep.valid = true;
                return prep;
            }

            conn.segments.insert(conn.segments.begin(), {opp0, 0.f});
            prep.activeSegIdx = 1;
            prep.isVerticalSeg = (ori0 == Ori::vertical);
            prep.insertedAtFront = 1;
            prep.valid = true;
            return prep;
        }

        if (segIdx == k) {
            const Ori oppTail = conn.segments[k - 1].orientation;
            const Ori oriTail = oppositeOrientation(oppTail);
            if (currentPoints.size() < k + 2) {
                return prep;
            }

            const glm::vec2 &prevPt = currentPoints[k - 1];
            const glm::vec2 &tailStart = currentPoints[k];
            const glm::vec2 &tailEnd = currentPoints[k + 1];

            // Materialize the previously auto-closed segment before appending.
            conn.segments[k - 1].delta =
                (oppTail == Ori::horizontal) ? (tailStart.x - prevPt.x)
                                             : (tailStart.y - prevPt.y);

            const float tailLen =
                (oriTail == Ori::horizontal) ? (tailEnd.x - tailStart.x)
                                             : (tailEnd.y - tailStart.y);

            if (std::abs(tailLen) >= kMinSplitSegLen) {
                const float sign = tailLen >= 0.f ? 1.f : -1.f;
                const float stub =
                    sign * std::clamp(std::abs(tailLen) * 0.3f, 18.f, 28.f);
                conn.segments.push_back({oriTail, tailLen - stub});
                conn.segments.push_back({oppTail, 0.f});
            } else {
                conn.segments.push_back({oriTail, tailLen});
            }

            prep.activeSegIdx = static_cast<uint32_t>(k);
            prep.isVerticalSeg = (oriTail == Ori::vertical);
            prep.insertedAtFront = 0;
            prep.valid = true;
            return prep;
        }

        // Interior segment: 0 < segIdx < k.
        prep.activeSegIdx = segIdx;
        prep.isVerticalSeg = (conn.segments[segIdx].orientation == Ori::vertical);
        prep.insertedAtFront = 0;
        prep.valid = true;
        return prep;
    }

    void applyWireSegmentDragDelta(ECS::Comps::Connection &conn,
                                   uint32_t activeSegIdx,
                                   float axisDelta,
                                   float initialPrevDelta,
                                   float initialNextDelta,
                                   bool hasNextCompensate) {
        if (activeSegIdx == 0 || activeSegIdx > conn.segments.size()) {
            return;
        }

        float newPrev = initialPrevDelta + axisDelta;
        if (std::abs(newPrev) < kSnapZeroEps) {
            newPrev = 0.f;
        }
        const float appliedDelta = newPrev - initialPrevDelta;
        conn.segments[activeSegIdx - 1].delta = newPrev;

        if (hasNextCompensate &&
            static_cast<size_t>(activeSegIdx + 1) + 1 < conn.segments.size()) {
            conn.segments[activeSegIdx + 1].delta =
                initialNextDelta - appliedDelta;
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

    void drawWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                      const std::vector<glm::vec2> &points,
                      ECS::Comps::WireRouteMode mode,
                      const Renderer::Color &color,
                      float thickness,
                      float zIndex,
                      PickingId pickingId,
                      int32_t hoveredSegIdx,
                      bool drawGlow) {
        if (!r || points.size() < 2) {
            return;
        }

        if (drawGlow) {
            Renderer::PathProps glowProps;
            glowProps.strokeColor = color.withAlpha(0.22f);
            glowProps.strokeSize = thickness + 4.0f;
            glowProps.jointRadius =
                mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius
                                                              : 0.f;
            glowProps.renderFill = false;
            glowProps.closePath = false;
            glowProps.zIndex = zIndex - 0.01f;
            glowProps.id = PickingId::invalid();
            glowProps.writePicking = false;
            glowProps.lineCap = Renderer::PathLineCap::Round;
            glowProps.lineJoin = Renderer::PathLineJoin::Round;

            r->beginPath(glowProps);
            r->pathMoveTo(points.front());
            if (mode == ECS::Comps::WireRouteMode::bezier &&
                points.size() == 4) {
                r->pathCubicTo(points[1],
                               points[2],
                               points[3],
                               glowProps.strokeSize,
                               PickingId::invalid());
            } else {
                for (size_t i = 1; i < points.size(); ++i) {
                    r->pathLineTo(points[i],
                                  glowProps.strokeSize,
                                  PickingId::invalid());
                }
            }
            r->endPath();
        }

        Renderer::PathProps pathProps;
        pathProps.strokeColor = color;
        pathProps.strokeSize = thickness;
        pathProps.jointRadius =
            mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius : 0.f;
        pathProps.renderFill = false;
        pathProps.closePath = false;
        pathProps.zIndex = zIndex;
        pathProps.id = pickingId;
        pathProps.writePicking = pickingId.isValid();
        pathProps.lineCap = Renderer::PathLineCap::Round;
        pathProps.lineJoin = Renderer::PathLineJoin::Round;

        r->beginPath(pathProps);
        r->pathMoveTo(points.front());

        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            r->pathCubicTo(points[1], points[2], points[3], thickness, pickingId);
        } else {
            for (size_t i = 1; i < points.size(); ++i) {
                const uint32_t segIdx = static_cast<uint32_t>(i - 1);
                PickingId segPick = pickingId;
                if (pickingId.isValid()) {
                    segPick.info = segIdx;
                }
                const float segWidth =
                    hoveredSegIdx == static_cast<int32_t>(segIdx)
                        ? thickness + 1.3f
                        : thickness;
                r->pathLineTo(points[i], segWidth, segPick);
            }
        }

        r->endPath();
    }
} // namespace Bess::Core::Canvas::ConnectionsV2
