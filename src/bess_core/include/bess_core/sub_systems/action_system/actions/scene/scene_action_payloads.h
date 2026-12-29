#pragma once

#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/layout_ops.h"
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

    struct BESS_API AddTextPayload {
        glm::vec3 pos{0.f};
        std::string text = "New Text";
        float fontSize = 14.f;
    };

    struct BESS_API SetTextStylePayload {
        UUID entityId = UUID::null;
        std::optional<std::string> text;
        std::optional<float> fontSize;
        std::optional<bool> useThemeColor;
        std::optional<glm::vec4> color;
    };

    struct BESS_API AddGroupPayload {
        glm::vec3 pos{0.f};
        std::string name = "Group";
        std::vector<UUID> memberIds;
        bool wrapSelectionIfEmpty = true;
    };

    struct BESS_API SetGroupStylePayload {
        UUID entityId = UUID::null;
        std::optional<glm::vec4> color;
        std::optional<glm::vec4> borderColor;
        std::optional<float> padding;
        std::optional<std::vector<UUID>> addMembers;
        std::optional<std::vector<UUID>> removeMembers;
        bool clearMembers = false;
    };

    struct BESS_API AddImagePayload {
        glm::vec3 pos{0.f};
        std::string name = "Image";
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba8;
        bool maintainAspectRatio = true;
    };

    struct BESS_API SetImageDataPayload {
        UUID entityId = UUID::null;
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba8;
        std::optional<std::string> name;
    };

    struct BESS_API SetImageStylePayload {
        UUID entityId = UUID::null;
        std::optional<bool> maintainAspectRatio;
        std::optional<glm::vec2> scale;
    };

    struct BESS_API AutoLayoutPayload {
        Canvas::LayoutV2::HierarchicalLayoutOptions options{};
    };

    struct BESS_API UpdateCompDefPayload {
        UUID entityId = UUID::null;
        std::string beforeDefJson;
        std::string afterDefJson;
        bool applyAfter = false;
        std::string mergeKey;
    };

    struct BESS_API AddMonitorPayload {
        glm::vec3 pos{0.f};
        glm::vec2 scale{380.f, 230.f};
        std::string name = "Monitor Node";
        std::vector<UUID> probedPortIds;
    };

    struct BESS_API MonitorPortPayload {
        UUID monitorId = UUID::null;
        UUID portId = UUID::null;
    };

    struct BESS_API UpdateMonitorPayload {
        UUID monitorId = UUID::null;
        std::optional<float> timeScale;
        std::optional<float> voltageScale;
        std::optional<bool> followLatest;
        std::optional<double> viewEndTimeSeconds;
        std::optional<double> viewTimeSpanSeconds;
        std::optional<bool> showGrid;
        std::optional<bool> showLegend;
        std::optional<bool> showProbeLinks;
        std::optional<UUID> toggleHiddenPortId;
        bool clearPorts = false;
        bool resetView = false;
    };

    struct BESS_API GetNodeInfoPayload {
        UUID entityId = UUID::null;
    };

    struct BESS_API SceneNodeInfo {
        UUID entityId = UUID::null;
        UUID simId = UUID::null;
        UUID innerSceneId = UUID::null;
        UUID inputEntityId = UUID::null;
        UUID outputEntityId = UUID::null;
        std::vector<UUID> inputPortIds;
        std::vector<UUID> outputPortIds;
    };

    struct BESS_API SetSimStatePayload {
        ::Bess::SimEngine::SimulationState state =
            ::Bess::SimEngine::SimulationState::paused;
        bool waitUntilStable = false;
        int maxWaitMs = 200;
    };

    struct BESS_API GetSimConnectionsPayload {
        UUID simId = UUID::null;
    };

    struct BESS_API SimPortConnectionPayload {
        ::Bess::SimEngine::PortRef src{};
        ::Bess::SimEngine::PortRef dst{};
        bool overrideExisting = false;
    };

    struct BESS_API ClearHistoryPayload {
        bool markClean = false;
    };
} // namespace Bess::Core::ActionSystem::Actions
