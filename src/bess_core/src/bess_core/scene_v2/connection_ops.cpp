#include "bess_core/scene_v2/connection_ops.h"
#include "common/logger.h"

#include <algorithm>
#include <cmath>

namespace Bess::Core::Canvas::ConnectionsV2 {
    namespace {
        constexpr float kWireStubLength = 22.f;
        constexpr float kGateLoopMargin = 20.f;
        constexpr float kJointRadius = 8.f;
        constexpr float kStraightEps = 0.5f;

        void pushUniquePoint(std::vector<glm::vec2> &pts, const glm::vec2 &p) {
            if (!pts.empty() &&
                glm::length(pts.back() - p) < kStraightEps) {
                return;
            }
            pts.push_back(p);
        }

        // Remove redundant collinear intermediate points so rounded corners
        // stay crisp.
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

    ::Bess::SimEngine::PortRef makePortRef(const ECS::Comps::Port &port) {
        return {
            .componentId = port.simId,
            .direction = port.dir,
            .signalKind = port.kind,
            .index = port.idx,
        };
    }

    std::pair<bool, std::string>
    canConnectPortEntities(ISceneState &state,
                           const ::Bess::SimEngine::SimulationEngine &sim,
                           const UUID &portAId,
                           const UUID &portBId,
                           UUID *outStartPortId,
                           UUID *outEndPortId) {
        if (portAId == UUID::null || portBId == UUID::null) {
            return {false, "Invalid port entity UUID"};
        }
        if (portAId == portBId) {
            return {false, "Cannot connect a port to itself"};
        }

        auto &reg = state.getRegistry();
        const entt::entity entA = state.findEntity(portAId);
        const entt::entity entB = state.findEntity(portBId);
        if (entA == entt::null || entB == entt::null || !reg.valid(entA) ||
            !reg.valid(entB)) {
            return {false, "Port entity not found in scene"};
        }

        const auto *portA = reg.try_get<ECS::Comps::Port>(entA);
        const auto *portB = reg.try_get<ECS::Comps::Port>(entB);
        if (!portA || !portB) {
            return {false, "Selected entity is not a port"};
        }

        if (portA->dir == portB->dir) {
            return {false, "Ports must have opposite directions"};
        }

        UUID startId = portAId;
        UUID endId = portBId;
        const ECS::Comps::Port *srcPort = portA;
        const ECS::Comps::Port *dstPort = portB;
        entt::entity startEnt = entA;

        if (portA->dir == ::Bess::SimEngine::PortDirection::input) {
            startId = portBId;
            endId = portAId;
            srcPort = portB;
            dstPort = portA;
            startEnt = entB;
        }

        // Prevent duplicate visual connections between the exact same pair.
        if (const auto *startConns =
                reg.try_get<ECS::Comps::PortConnections>(startEnt)) {
            for (const UUID &existingConnId : startConns->connections) {
                const entt::entity connEnt = state.findEntity(existingConnId);
                if (connEnt == entt::null || !reg.valid(connEnt)) {
                    continue;
                }
                if (const auto *conn =
                        reg.try_get<ECS::Comps::Connection>(connEnt);
                    conn && conn->startPortId == startId &&
                    conn->endPortId == endId) {
                    return {false, "Ports are already connected"};
                }
            }
        }

        const auto srcRef = makePortRef(*srcPort);
        const auto dstRef = makePortRef(*dstPort);
        const auto [simOk, simMsg] = sim.canConnectPorts(srcRef, dstRef);
        if (!simOk) {
            return {false, simMsg};
        }

        if (outStartPortId) {
            *outStartPortId = startId;
        }
        if (outEndPortId) {
            *outEndPortId = endId;
        }
        return {true, ""};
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

        UUID startPortId = UUID::null;
        UUID endPortId = UUID::null;
        const auto [ok, reason] = canConnectPortEntities(
            state, sim, portAId, portBId, &startPortId, &endPortId);
        if (!ok) {
            BESS_WARN("connectPortEntities rejected: {}", reason);
            return UUID::null;
        }

        const entt::entity startEnt = state.findEntity(startPortId);
        const entt::entity endEnt = state.findEntity(endPortId);
        const auto &srcPort = reg.get<ECS::Comps::Port>(startEnt);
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
        auto &connComp = reg.emplace<ECS::Comps::Connection>(
            connEnt, startPortId, endPortId, mode);
        auto &routeCache = reg.emplace<ECS::Comps::ConnectionRouteCache>(connEnt);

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

        attachToPort(startEnt, startPortId);
        attachToPort(endEnt, endPortId);

        if (txn) {
            txn->end(txnCtx);
        }

        return connId;
    }

    OrderedSet<UUID>
    collectAttachedConnections(const ISceneState &state,
                               entt::registry &reg,
                               const OrderedSet<UUID> &entityIds) {
        OrderedSet<UUID> connIds;
        for (const UUID &entId : entityIds) {
            const entt::entity ent = state.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }
            if (const auto *pc =
                    reg.try_get<ECS::Comps::PortConnections>(ent)) {
                for (const UUID &connId : pc->connections) {
                    connIds.insert(connId);
                }
            }
        }
        return connIds;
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

        // Orthogonal Manhattan route:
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

    void drawWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                      const std::vector<glm::vec2> &points,
                      ECS::Comps::WireRouteMode mode,
                      const Renderer::Color &color,
                      float thickness,
                      float zIndex,
                      PickingId pickingId) {
        if (!r || points.size() < 2) {
            return;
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
        pathProps.lineCap = Renderer::PathLineCap::Round;
        pathProps.lineJoin = Renderer::PathLineJoin::Round;

        r->beginPath(pathProps);
        r->pathMoveTo(points.front());

        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            r->pathCubicTo(points[1], points[2], points[3], thickness, pickingId);
        } else {
            for (size_t i = 1; i < points.size(); ++i) {
                PickingId segPick = pickingId;
                if (pickingId.isValid()) {
                    segPick.info = static_cast<uint32_t>(i - 1);
                }
                r->pathLineTo(points[i], thickness, segPick);
            }
        }

        r->endPath();
    }
} // namespace Bess::Core::Canvas::ConnectionsV2
