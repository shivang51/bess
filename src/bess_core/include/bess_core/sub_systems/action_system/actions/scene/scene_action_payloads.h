#pragma once

#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "glm.hpp"
#include <string>

namespace Bess::Core::ActionSystem::Actions {
    struct BESS_API ToggleInputPayload {
        UUID entityId = UUID::null;
        int portIdx = 0;
    };

    struct BESS_API SetInputStatePayload {
        UUID entityId = UUID::null;
        int portIdx = 0;
        ::Bess::SimEngine::PortState state{};
    };

    struct BESS_API AddProbePayload {
        glm::vec3 pos{0.f};
        std::string name = "Probe";
        UUID probedPortId = UUID::null;
    };

    struct BESS_API AttachProbePayload {
        UUID probeId = UUID::null;
        UUID portId = UUID::null;
    };
} // namespace Bess::Core::ActionSystem::Actions
