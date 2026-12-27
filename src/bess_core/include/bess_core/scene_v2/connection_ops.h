#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "simulation_engine.h"

#include <string>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::ConnectionsV2 {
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
    };

    struct BESS_API ConnectPortsUserData {
        UUID portAId = UUID::null;
        UUID portBId = UUID::null;
        ECS::Comps::WireRouteMode routeMode =
            ECS::Comps::WireRouteMode::orthogonal;
        UUID createdConnectionId = UUID::null;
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

    BESS_API ::Bess::SimEngine::PortRef
    makePortRef(const ECS::Comps::Port &port);

    // Normalizes two port entities into {outputPortId, inputPortId} and
    // validates both scene constraints (distinct, no duplicate) and
    // SimulationEngine::canConnectPorts.
    BESS_API std::pair<bool, std::string>
    canConnectPortEntities(ISceneState &state,
                           const ::Bess::SimEngine::SimulationEngine &sim,
                           const UUID &portAId,
                           const UUID &portBId,
                           UUID *outStartPortId = nullptr,
                           UUID *outEndPortId = nullptr);

    // Connects two port entities in SimulationEngine + Scene V2 inside a single
    // ProjectTxV2 transaction. Returns the created Connection entity UUID, or
    // UUID::null if validation fails.
    BESS_API UUID connectPortEntities(
        ProjectSession &session,
        const UUID &sceneId,
        const UUID &portAId,
        const UUID &portBId,
        ECS::Comps::WireRouteMode mode = ECS::Comps::WireRouteMode::orthogonal);

    // Collects all Connection entity UUIDs attached to any Port in `entityIds`.
    BESS_API OrderedSet<UUID>
    collectAttachedConnections(const ISceneState &state,
                               entt::registry &reg,
                               const OrderedSet<UUID> &entityIds);

    // Computes wire waypoints (orthogonal Manhattan with gate loop-around, or
    // cubic bezier [p0, c1, c2, p1]).
    BESS_API void computeWireRoute(const WireRouteInput &input,
                                   std::vector<glm::vec2> &outPoints);

    // Draws a routed wire using Renderer2D path primitives. Emits per-segment
    // PickingId{runtimeId, segmentIndex} when pickingId.isValid().
    BESS_API void drawWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                               const std::vector<glm::vec2> &points,
                               ECS::Comps::WireRouteMode mode,
                               const Renderer::Color &color,
                               float thickness,
                               float zIndex,
                               PickingId pickingId);
} // namespace Bess::Core::Canvas::ConnectionsV2
