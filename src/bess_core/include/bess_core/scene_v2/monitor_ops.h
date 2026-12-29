#pragma once

#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/renderer/colors.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "simulation_engine.h"

#include <cstddef>
#include <string>

namespace Bess::Core::Canvas::MonitorOps {
    constexpr float kMinMonitorWidth = 220.f;
    constexpr float kMinMonitorHeight = 140.f;
    constexpr float kMinTimeScale = 0.1f;
    constexpr float kMaxTimeScale = 1000.f;
    constexpr float kMinVoltageScale = 0.1f;
    constexpr float kMaxVoltageScale = 100.f;
    constexpr double kMinTimeSpanSec = 1e-9;
    constexpr size_t kMaxSamplesPerTrace = 40000;

    struct BESS_API Rect2D {
        float left = 0.f;
        float top = 0.f;
        float right = 0.f;
        float bottom = 0.f;

        [[nodiscard]] float width() const noexcept {
            return right - left;
        }
        [[nodiscard]] float height() const noexcept {
            return bottom - top;
        }
        [[nodiscard]] glm::vec2 center() const noexcept {
            return {(left + right) * 0.5f, (top + bottom) * 0.5f};
        }
        [[nodiscard]] glm::vec2 size() const noexcept {
            return {width(), height()};
        }
        [[nodiscard]] bool isValid() const noexcept {
            return width() > 1.f && height() > 1.f;
        }
    };

    struct BESS_API PlotLayout {
        Rect2D outer;
        Rect2D header;
        Rect2D frame;
        Rect2D plot;
        Rect2D lineClip;
        double visibleTimeSpanSec = 1.0;
        double maxTimePanSec = 0.0;
        double minTimeSec = 0.0;
        double maxTimeSec = 1.0;
        double timeStartSec = 0.0;
        double timeEndSec = 1.0;
        float valueMin = -0.15f;
        float valueMax = 1.15f;
        float signalMin = 0.f;
        float signalMax = 1.f;
        float labelFontSize = 7.f;
        bool compact = false;
        bool hasData = false;
        bool hasSignalBounds = false;
        bool allDigital = true;
    };

    [[nodiscard]] BESS_API float sanitizeTimeScale(float value);
    [[nodiscard]] BESS_API float sanitizeVoltageScale(float value);

    [[nodiscard]] BESS_API Core::Renderer::Color
    traceColorForIndex(size_t index);

    [[nodiscard]] BESS_API std::string
    portDisplayName(const ISceneState &sceneState,
                    const entt::registry &reg,
                    const UUID &portId);

    [[nodiscard]] BESS_API std::string formatTimeSeconds(double seconds);
    [[nodiscard]] BESS_API std::string formatTraceValue(float value,
                                                        bool isDigital);

    [[nodiscard]] BESS_API PlotLayout
    computePlotLayout(const ECS::Comps::Transform &tf,
                      const ECS::Comps::MonitorNode &mon,
                      const ECS::Comps::MonitorTraceCache *cache);

    BESS_API void syncMonitors(ISceneState &sceneState,
                               const ::Bess::SimEngine::SimulationEngine &sim);

    BESS_API void drawMonitor(const ISceneState &sceneState,
                              entt::registry &reg,
                              entt::entity entity,
                              const ECS::Comps::Transform &transform,
                              bool isSelected,
                              float baseZ,
                              View2D &view,
                              bool allowProbeLinks = true);

    BESS_API bool zoomTimeAtPlot(ECS::Comps::MonitorNode &mon,
                                 const ECS::Comps::Transform &tf,
                                 const ECS::Comps::MonitorTraceCache *cache,
                                 float wheelDeltaY);

    BESS_API bool panTimeByWorldDelta(ECS::Comps::MonitorNode &mon,
                                      const ECS::Comps::Transform &tf,
                                      const ECS::Comps::MonitorTraceCache *cache,
                                      float deltaWorldX);

    BESS_API void resetMonitorView(ECS::Comps::MonitorNode &mon);

    BESS_API void pruneDeletedPorts(entt::registry &reg,
                                    const OrderedSet<UUID> &deletedIds,
                                    TxnContext *txnCtx = nullptr);
} // namespace Bess::Core::Canvas::MonitorOps
