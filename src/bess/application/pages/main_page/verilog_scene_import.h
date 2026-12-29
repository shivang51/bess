#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bverilog/sim_engine_importer.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"

#include <memory>

namespace Bess::Pages {
    // Populates Scene V2 (root scene + nested module scenes, boundary bridges,
    // visual wires, and hierarchical layouts) strictly through ActionSubSystem.
    BESS_API void populateSceneFromVerilogImportResult(
        const Verilog::SimEngineImportResult &result,
        const std::shared_ptr<ProjectSession> &session,
        Core::ActionSystem::ActionSubSystem &actionSys,
        const UUID &rootSceneId = UUID::null);
} // namespace Bess::Pages
