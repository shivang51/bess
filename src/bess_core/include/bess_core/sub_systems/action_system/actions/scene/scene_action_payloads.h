#pragma once

#include "bess_core/scene_v2/entt_components.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "glm.hpp"
#include <optional>
#include <string>
#include <vector>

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

    struct BESS_API SetInputPortValuePayload {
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

    struct BESS_API RenameEntityPayload {
        UUID entityId = UUID::null;
        std::string name;
    };

    struct BESS_API SetTransformPayload {
        UUID entityId = UUID::null;
        glm::vec3 position{0.f};
        std::optional<glm::vec2> scale;
        std::optional<float> rotation;
    };

    struct BESS_API SetConnectionStylePayload {
        UUID connectionId = UUID::null;
        std::optional<Canvas::ECS::Comps::WireRouteMode> routeMode;
        std::optional<bool> useCustomColor;
        std::optional<glm::vec4> customColor;
        bool resetCustomSegments = false;
    };

    struct BESS_API SelectEntitiesPayload {
        std::vector<UUID> entityIds;
        bool clearExisting = true;
        bool toggle = false;
    };

    struct BESS_API ResizePortSidePayload {
        UUID entityId = UUID::null;
        ::Bess::SimEngine::PortDirection direction =
            ::Bess::SimEngine::PortDirection::input;
        int delta = 0; // +1 to grow, -1 to shrink
        bool allowDisconnect = false;
    };

    struct BESS_API PasteEntitiesPayload {
        std::optional<glm::vec2> targetPos;
    };

    struct BESS_API CreateModulePayload {
        glm::vec3 pos{0.f};
        std::string name = "New Module";
    };

    struct BESS_API CreateModuleFromSelectionPayload {
        std::string name = "New Module";
    };

    struct BESS_API EnterModulePayload {
        UUID moduleEntityId = UUID::null;
    };

    struct BESS_API OpenScenePayload {
        UUID sceneId = UUID::null;
    };
} // namespace Bess::Core::ActionSystem::Actions
