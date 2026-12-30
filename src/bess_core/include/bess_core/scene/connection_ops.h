#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "simulation_engine.h"

#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::Connections {
    struct BESS_API WireRouteInput {
        glm::vec2 startPos{0.f};
        glm::vec2 endPos{0.f};
        glm::vec2 startParentPos{0.f};
        glm::vec2 startParentSize{0.f};
        glm::vec2 endParentPos{0.f};
        glm::vec2 endParentSize{0.f};
        ECS::Comps::WireRouteMode mode = ECS::Comps::WireRouteMode::orthogonal;
        bool hasStartBounds = false;
        bool hasEndBounds = false;
        bool hasCustomSegments = false;
        std::span<const ECS::Comps::WireSegment> segments{};
    };

    struct BESS_API ConnectPortsUserData {
        UUID portAId = UUID::null;
        UUID portBId = UUID::null;
        ECS::Comps::WireRouteMode routeMode =
            ECS::Comps::WireRouteMode::orthogonal;
        bool adoptExistingSimEdge = false;
    };

    struct BESS_API CreateJointUserData {
        UUID hostConnId = UUID::null;
        uint32_t segIdx = 0;
        float t = 0.5f;
        UUID inputPortId = UUID::null;
    };

    struct BESS_API CreateJointAndConnectResult {
        UUID jointId = UUID::null;
        UUID connectionId = UUID::null;
    };

    struct BESS_API WireSegmentDragPrep {
        uint32_t activeSegIdx = 0;
        bool isVerticalSeg = false;
        uint32_t insertedAtFront = 0;
        bool valid = false;
    };

    // Walks Parent links via ISceneState::findEntity to compute world position.
    BESS_API glm::vec3 getEntityWorldPos(const ISceneState &state,
                                         entt::registry &reg,
                                         entt::entity ent);

    // Returns parent node world center + size for a port entity, if any.
    BESS_API bool getPortParentBounds(const ISceneState &state,
                                      entt::registry &reg,
                                      entt::entity portEnt,
                                      glm::vec2 &outCenter,
                                      glm::vec2 &outSize);

    // Resolves the driving output Port entity UUID behind an output Port or
    // ConnectionJoint endpoint.
    BESS_API UUID resolveSourcePortId(const ISceneState &state,
                                      entt::registry &reg,
                                      const UUID &endpointId);

    // Evaluates a 2D point on a routed wire (orthogonal segment or cubic
    // bezier curve) for normalized parameter `t` in [0, 1].
    BESS_API glm::vec2 evalRoutePoint(const std::vector<glm::vec2> &points,
                                      ECS::Comps::WireRouteMode mode,
                                      uint32_t segIdx,
                                      float t);

    // Projects `worldPos` onto the closest point along an orthogonal polyline
    // or cubic bezier curve.
    BESS_API bool projectPointOntoRoute(const std::vector<glm::vec2> &points,
                                        ECS::Comps::WireRouteMode mode,
                                        const glm::vec2 &worldPos,
                                        uint32_t &outSegIdx,
                                        float &outT,
                                        glm::vec2 &outClosestPt);

    // Recursively ensures a Connection's ConnectionRouteCache (and any host
    // Connection caches for joint-rooted wires) are up to date.
    BESS_API bool ensureConnectionRoute(const ISceneState &state,
                                        entt::registry &reg,
                                        entt::entity connEnt,
                                        int depth = 0);

    // Evaluates live world position of a ConnectionJoint along its host wire.
    BESS_API glm::vec3 getJointWorldPos(const ISceneState &state,
                                        entt::registry &reg,
                                        entt::entity jointEnt,
                                        int depth = 0);

    // Resolves live world position for either a Port or ConnectionJoint.
    BESS_API glm::vec3 getEndpointWorldPos(const ISceneState &state,
                                           entt::registry &reg,
                                           entt::entity endpointEnt,
                                           int depth = 0);

    // Finds the closest Port entity within `hitRadius` of `worldPos`, skipping
    // `excludePortId` if non-null. When `preferredDir` is specified and
    // multiple ports lie inside `hitRadius`, ports matching `*preferredDir`
    // take precedence over non-matching ports.
    BESS_API entt::entity findPortAtWorldPos(
        const ISceneState &state,
        entt::registry &reg,
        const glm::vec2 &worldPos,
        const UUID &excludePortId,
        float hitRadius,
        std::optional<::Bess::SimEngine::PortDirection> preferredDir =
            std::nullopt);

    // Finds the closest ConnectionJoint entity within `hitRadius` of
    // `worldPos`, skipping `excludeJointId` if non-null.
    BESS_API entt::entity findJointAtWorldPos(const ISceneState &state,
                                              entt::registry &reg,
                                              const glm::vec2 &worldPos,
                                              const UUID &excludeJointId,
                                              float hitRadius);

    BESS_API ::Bess::SimEngine::PortRef
    makePortRef(const ECS::Comps::Port &port);

    // Validates and normalizes two connection endpoints (Port <-> Port OR
    // ConnectionJoint <-> InputPort in either order).
    BESS_API std::pair<bool, std::string>
    canConnectEndpoints(ISceneState &state,
                        const ::Bess::SimEngine::SimulationEngine &sim,
                        const UUID &endpointAId,
                        const UUID &endpointBId,
                        UUID *outStartEndpointId = nullptr,
                        UUID *outEndPortId = nullptr,
                        UUID *outSourcePortId = nullptr,
                        bool adoptExistingSimEdge = false);

    // Compatibility wrapper around canConnectEndpoints.
    BESS_API std::pair<bool, std::string>
    canConnectPortEntities(ISceneState &state,
                           const ::Bess::SimEngine::SimulationEngine &sim,
                           const UUID &portAId,
                           const UUID &portBId,
                           UUID *outStartPortId = nullptr,
                           UUID *outEndPortId = nullptr);

    // Checks whether an input Port can branch off an existing Connection wire
    // via a new ConnectionJoint.
    BESS_API std::pair<bool, std::string>
    canConnectPortToConnection(ISceneState &state,
                               const ::Bess::SimEngine::SimulationEngine &sim,
                               const UUID &portId,
                               const UUID &hostConnId);

    // Connects two endpoints (Port <-> Port or Joint <-> InputPort) in
    // SimulationEngine + Scene inside a single ProjectTx transaction.
    // When `adoptExistingSimEdge` is true, creates only the visual wire for an
    // edge that already exists in SimulationEngine.
    // Returns the created Connection entity UUID, or UUID::null if rejected.
    BESS_API UUID connectPortEntities(
        ProjectSession &session,
        const UUID &sceneId,
        const UUID &portAId,
        const UUID &portBId,
        ECS::Comps::WireRouteMode mode = ECS::Comps::WireRouteMode::orthogonal,
        bool adoptExistingSimEdge = false);

    // Creates a standalone ConnectionJoint on `hostConnId` at `(segIdx, t)` in
    // a single ProjectTx transaction.
    BESS_API UUID createJointOnConnection(ProjectSession &session,
                                          const UUID &sceneId,
                                          const UUID &hostConnId,
                                          uint32_t segIdx,
                                          float t);

    // Atomically creates a ConnectionJoint on `hostConnId` at `(segIdx, t)` and
    // connects a new branch Connection to `inputPortId` in one ProjectTx
    // transaction. Returns `{jointId, connectionId}` or `{null, null}`.
    BESS_API std::pair<UUID, UUID> createJointAndConnect(
        ProjectSession &session,
        const UUID &sceneId,
        const UUID &hostConnId,
        uint32_t segIdx,
        float t,
        const UUID &inputPortId,
        ECS::Comps::WireRouteMode mode = ECS::Comps::WireRouteMode::orthogonal);

    // Transitively collects all Connection and ConnectionJoint entity UUIDs
    // depending on any Port, Connection, or ConnectionJoint in `entityIds`.
    BESS_API OrderedSet<UUID>
    collectAttachedConnections(const ISceneState &state,
                               entt::registry &reg,
                               const OrderedSet<UUID> &entityIds);

    // Detaches surviving ports, joints, host wires, parent child lists, and
    // probes from every entity in `toDelete`, then stops animations and
    // destroys those entities (recording removals with Id last when `txnCtx` is
    // active). Optionally collects surviving parent nodes whose ports lost
    // wires.
    BESS_API void detachAndDestroyEntities(
        ISceneState &state,
        entt::registry &reg,
        const OrderedSet<UUID> &toDelete,
        TxnContext *txnCtx = nullptr,
        OrderedSet<UUID> *outAffectedParentNodes = nullptr);

    // Computes wire waypoints (custom orthogonal segments, auto orthogonal
    // Manhattan with gate loop-around, or cubic bezier [p0, c1, c2, p1]).
    BESS_API void computeWireRoute(const WireRouteInput &input,
                                   std::vector<glm::vec2> &outPoints);

    // Computes preview wire waypoints while dragging a new connection.
    // Suppresses zero-length previews on the start slot, draws a direct line to
    // free cursor positions without auto-aligning or looping around the start
    // node, and uses the full routed wire once snapped to a target endpoint.
    BESS_API bool
    computeConnectionPreviewRoute(const WireRouteInput &routeIn,
                                  bool hasHoverTarget,
                                  const glm::vec2 &startWorldPos,
                                  const glm::vec2 &endWorldPos,
                                  std::vector<glm::vec2> &outPoints);

    // Queries whether segment `segIdx` of an orthogonal wire is vertical or
    // horizontal. Returns true for ALL orthogonal segments (head, interior, and
    // tail) and false for bezier or out-of-range indices.
    BESS_API bool
    getWireSegmentOrientation(const std::vector<glm::vec2> &points,
                              ECS::Comps::WireRouteMode mode,
                              uint32_t segIdx,
                              bool &outIsVertical);

    // Materializes `conn.segments` if needed and splits head (`segIdx == 0`) or
    // tail (`segIdx == K`) cleanly to add new orthogonal segments when dragged.
    BESS_API WireSegmentDragPrep
    prepareWireSegmentDrag(ECS::Comps::Connection &conn,
                           const std::vector<glm::vec2> &currentPoints,
                           uint32_t segIdx,
                           bool startIsJoint);

    // Applies perpendicular drag delta to `activeSegIdx` with straight-line
    // magnetic snap and downstream segment compensation.
    BESS_API void applyWireSegmentDragDelta(ECS::Comps::Connection &conn,
                                            uint32_t activeSegIdx,
                                            float axisDelta,
                                            float initialPrevDelta,
                                            float initialNextDelta,
                                            bool hasNextCompensate);

    // Re-projects joints attached to `connEnt` onto its recomputed route after
    // a reset or route-mode toggle, optionally recording updates in `txnCtx`.
    BESS_API void reprojectConnectionJoints(
        ISceneState &state,
        entt::registry &reg,
        entt::entity connEnt,
        const std::vector<std::pair<UUID, glm::vec2>> &prevJointPositions,
        TxnContext *txnCtx = nullptr);

    // Draws a routed wire using Renderer2D path primitives. Emits per-segment
    // PickingId{runtimeId, segmentIndex} when pickingId.isValid().
    BESS_API void drawWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                               const std::vector<glm::vec2> &points,
                               ECS::Comps::WireRouteMode mode,
                               const Renderer::Color &color,
                               float thickness,
                               float zIndex,
                               PickingId pickingId,
                               int32_t hoveredSegIdx = -1,
                               bool drawGlow = false);

    // Draws a cached wire via a persistent Path2D stored on `cache` so the
    // renderer reuses baked stroke geometry across frames.
    BESS_API void
    drawCachedWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                       ECS::Comps::ConnectionRouteCache &cache,
                       ECS::Comps::WireRouteMode mode,
                       const Renderer::Color &color,
                       float thickness,
                       float zIndex,
                       PickingId pickingId,
                       int32_t hoveredSegIdx = -1,
                       bool drawGlow = false);
} // namespace Bess::Core::Canvas::Connections
