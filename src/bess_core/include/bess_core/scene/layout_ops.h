#pragma once

#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/scene_base.h"
#include "common/bess_api.h"

#include <cstddef>

namespace Bess::SimEngine {
    class SimulationEngine;
}

namespace Bess::Core::Canvas::Layout {
    struct BESS_API HierarchicalLayoutOptions {
        float layerSpacing = 220.f;
        float rowSpacing = 72.f;
        int crossingReductionPasses = 6;
    };

    struct BESS_API HierarchicalLayoutResult {
        size_t laidOutNodes = 0;
        size_t uniqueEdges = 0;
        bool applied = false;
    };

    // Arranges simulated entities left-to-right by signal rank and records any
    // transform or wire-segment updates into txnCtx when a transaction is open.
    BESS_API HierarchicalLayoutResult
    applyHierarchicalLayout(ISceneState &sceneState,
                            ::Bess::SimEngine::SimulationEngine &simEngine,
                            TxnContext *txnCtx = nullptr,
                            const HierarchicalLayoutOptions &options = {});
} // namespace Bess::Core::Canvas::Layout
