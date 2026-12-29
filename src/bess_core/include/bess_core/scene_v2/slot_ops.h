#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Bess::Core::Canvas {
    enum class PortStateFormat : uint8_t {
        badge,
        compact,
        verbose,
    };

    // Formats a simulation port's value for badges, readouts, or inspector rows.
    BESS_API std::string
    formatPortState(const ::Bess::SimEngine::PortState &state,
                    PortStateFormat format = PortStateFormat::compact);
} // namespace Bess::Core::Canvas

namespace Bess::Core::Canvas::SlotsV2 {
    // Hard cap on dynamically grown ports per side so scripts or runaway actions
    // cannot exhaust memory or break layout.
    constexpr size_t kMaxResizablePorts = 512;

    // Returns real (non-trigger) child port entities on `dir`, sorted by index.
    BESS_API std::vector<entt::entity>
    collectOrderedPorts(const ISceneState &state,
                        const entt::registry &reg,
                        entt::entity nodeEnt,
                        ::Bess::SimEngine::PortDirection dir);

    BESS_API size_t
    countVisualRows(const ::Bess::SimEngine::PortDescriptor &desc);

    BESS_API float computeNodeHeightForRows(size_t maxVisualRows);

    BESS_API float computeNodeMinWidth(float headerTextW,
                                       float maxInLabelW,
                                       float maxOutLabelW,
                                       bool hasIn,
                                       bool hasOut,
                                       bool showOutputIndicator,
                                       float extraBodyW = 0.f);

    BESS_API float computeMinNodeWidth(const ISceneState &state,
                                       const entt::registry &reg,
                                       entt::entity nodeEnt);

    BESS_API bool canGrowSide(const ::Bess::SimEngine::Drivers::CompDef &def,
                              ::Bess::SimEngine::PortDirection dir,
                              size_t count = 1);

    BESS_API size_t
    resolveMinAutoShrinkCount(const ::Bess::SimEngine::Drivers::CompDef &def,
                              ::Bess::SimEngine::PortDirection dir);

    BESS_API bool isPortConnectedOrProbed(const ISceneState &state,
                                          const entt::registry &reg,
                                          entt::entity portEnt,
                                          const UUID &portId);

    BESS_API bool canShrinkSide(const ISceneState &state,
                                const entt::registry &reg,
                                entt::entity nodeEnt,
                                ::Bess::SimEngine::PortDirection dir,
                                bool allowDisconnect = false,
                                size_t minCount = 1,
                                size_t count = 1);

    // Recomputes node bounds and aligns all real ports and resize triggers.
    BESS_API void relayoutNodePorts(ISceneState &state,
                                    entt::registry &reg,
                                    entt::entity nodeEnt,
                                    TxnContext *txnCtx = nullptr,
                                    float minHeight = 0.f,
                                    bool keepTopFixed = true);

    // Grows the requested side by `count` ports in both SimulationEngine and
    // ECS. Returns the UUID of the last newly created real port on `dir` (or
    // UUID::null).
    BESS_API UUID growPortSide(ProjectSession &session,
                               const UUID &sceneId,
                               ISceneState &state,
                               entt::entity nodeEnt,
                               ::Bess::SimEngine::PortDirection dir,
                               TxnContext *txnCtx = nullptr,
                               size_t count = 1);

    // Shrinks the requested side by removing its trailing port in both
    // SimulationEngine and ECS. When `allowDisconnect` is true, any attached
    // wires/joints are cascade-deleted and probes detached inside `txnCtx`.
    BESS_API bool shrinkPortSide(ProjectSession &session,
                                 const UUID &sceneId,
                                 ISceneState &state,
                                 entt::entity nodeEnt,
                                 ::Bess::SimEngine::PortDirection dir,
                                 bool allowDisconnect = false,
                                 size_t minCount = 1,
                                 TxnContext *txnCtx = nullptr);

    // Removes trailing unconnected, unprobed resizable ports down to the
    // component's default pin count. Returns the number of ports removed.
    BESS_API size_t shrinkTrailingUnusedPorts(ProjectSession &session,
                                              const UUID &sceneId,
                                              ISceneState &state,
                                              entt::entity nodeEnt,
                                              TxnContext *txnCtx = nullptr);
} // namespace Bess::Core::Canvas::SlotsV2
