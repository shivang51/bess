#include "bess_core/scene/monitor_ops.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/renderer/renderer_types.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/scene_state/components/styles/comp_style.h"
#include "bess_core/settings/viewport_theme.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <string_view>
#include <vector>

namespace Bess::Core::Canvas::MonitorOps {
    namespace {
        using Core::Renderer::Color;
        namespace PickingTags = ECS::PickingTags;

        constexpr float kHeaderHeight = 24.f;
        constexpr float kTitleFontSize = 10.f;
        constexpr float kLabelFontSize = 7.f;
        constexpr float kTraceStroke = 1.6f;
        constexpr float kProbeLeaderZ = -0.90f;

        Rect2D rectFromCenter(const glm::vec2 &center, const glm::vec2 &size) {
            const glm::vec2 half = size * 0.5f;
            return {
                .left = center.x - half.x,
                .top = center.y - half.y,
                .right = center.x + half.x,
                .bottom = center.y + half.y,
            };
        }

        Rect2D insetRect(
            const Rect2D &r, float left, float top, float right, float bottom) {
            return {
                .left = r.left + left,
                .top = r.top + top,
                .right = r.right - right,
                .bottom = r.bottom - bottom,
            };
        }

        bool pointInside(const Rect2D &r, const glm::vec2 &p) {
            return p.x >= r.left && p.x <= r.right && p.y >= r.top &&
                   p.y <= r.bottom;
        }

        std::string truncateLabel(const std::string &label, size_t maxChars) {
            if (label.size() <= maxChars) {
                return label;
            }
            if (maxChars <= 3) {
                return label.substr(0, maxChars);
            }
            return label.substr(0, maxChars - 3) + "...";
        }

        double niceTickStep(double span, int targetIntervals) {
            if (!std::isfinite(span) || span <= 0.0) {
                return 1.0;
            }
            const double raw =
                span / static_cast<double>(std::max(targetIntervals, 1));
            const double mag = std::pow(10.0, std::floor(std::log10(raw)));
            const double norm = raw / mag;
            double nice = 10.0;
            if (norm <= 1.0) {
                nice = 1.0;
            } else if (norm <= 2.0) {
                nice = 2.0;
            } else if (norm <= 2.5) {
                nice = 2.5;
            } else if (norm <= 5.0) {
                nice = 5.0;
            }
            return nice * mag;
        }

        std::vector<double> makeAnchoredTicks(double minVal,
                                              double maxVal,
                                              int targetIntervals,
                                              int maxTicks) {
            if (!std::isfinite(minVal) || !std::isfinite(maxVal) ||
                maxVal < minVal || maxTicks <= 0) {
                return {};
            }
            if (std::abs(maxVal - minVal) <
                std::numeric_limits<double>::epsilon()) {
                return {minVal};
            }
            const double step = niceTickStep(maxVal - minVal, targetIntervals);
            if (!std::isfinite(step) || step <= 0.0) {
                return {};
            }
            std::vector<double> ticks;
            ticks.reserve(static_cast<size_t>(maxTicks));
            const double eps = step * 1e-6;
            double v = std::ceil((minVal - eps) / step) * step;
            if (v < minVal - eps) {
                v += step;
            }
            for (int guard = 0; guard < maxTicks && v <= maxVal + eps;
                 ++guard, v += step) {
                ticks.push_back(std::abs(v) < eps ? 0.0 : v);
            }
            if (ticks.empty()) {
                ticks.push_back((minVal + maxVal) * 0.5);
            }
            return ticks;
        }

        bool clipBoundary(float p, float q, float &u0, float &u1) {
            constexpr float eps = 1e-6f;
            if (std::abs(p) < eps) {
                return q >= 0.f;
            }
            const float r = q / p;
            if (p < 0.f) {
                if (r > u1) {
                    return false;
                }
                if (r > u0) {
                    u0 = r;
                }
                return true;
            }
            if (r < u0) {
                return false;
            }
            if (r < u1) {
                u1 = r;
            }
            return true;
        }

        bool
        clipLineToRect(glm::vec2 &start, glm::vec2 &end, const Rect2D &rect) {
            if (!rect.isValid()) {
                return false;
            }
            const glm::vec2 d = end - start;
            float u0 = 0.f;
            float u1 = 1.f;
            if (!clipBoundary(-d.x, start.x - rect.left, u0, u1) ||
                !clipBoundary(d.x, rect.right - start.x, u0, u1) ||
                !clipBoundary(-d.y, start.y - rect.top, u0, u1) ||
                !clipBoundary(d.y, rect.bottom - start.y, u0, u1)) {
                return false;
            }
            const glm::vec2 orig = start;
            if (u1 < 1.f) {
                end = orig + (d * u1);
            }
            if (u0 > 0.f) {
                start = orig + (d * u0);
            }
            return true;
        }

        struct ProbeLinkCurve {
            glm::vec2 c1{0.f};
            glm::vec2 c2{0.f};
        };

        ProbeLinkCurve probeLinkCurveFor(const glm::vec2 &start,
                                         const glm::vec2 &end) {
            const glm::vec2 d = end - start;
            const float dist = std::hypot(d.x, d.y);
            if (dist < 0.001f) {
                return {start, end};
            }
            const float xDist = std::abs(d.x);
            const float yDist = std::abs(d.y);
            if (xDist < 12.f && yDist > 0.f) {
                const float s = d.y < 0.f ? -1.f : 1.f;
                const float t = std::clamp(yDist * 0.42f, 20.f, 120.f);
                return {start + glm::vec2(0.f, s * t),
                        end - glm::vec2(0.f, s * t)};
            }
            const float sx = d.x < 0.f ? -1.f : 1.f;
            const float t1 =
                std::clamp(std::max(xDist * 0.48f, yDist * 0.22f), 28.f, 180.f);
            const float t2 =
                std::clamp(std::max(xDist * 0.34f, dist * 0.16f), 24.f, 150.f);
            return {start + glm::vec2(sx * t1, 0.f),
                    end - glm::vec2(sx * t2, 0.f)};
        }

        float probeLinkLaneY(const Rect2D &plot, size_t idx, size_t count) {
            if (!plot.isValid() || count <= 1) {
                return plot.center().y;
            }
            const float insetY = std::min(10.f, plot.height() * 0.18f);
            const float usable = std::max(1.f, plot.height() - insetY * 2.f);
            const float lane =
                (static_cast<float>(idx) + 0.5f) / static_cast<float>(count);
            return plot.top + insetY + usable * lane;
        }

        void drawQuadRect(Core::Renderer::IRenderer2D &renderer,
                          const Rect2D &rect,
                          float z,
                          const Color &color,
                          const PickingId &id,
                          const glm::vec4 &radius = glm::vec4(0.f),
                          const Color &borderColor = Color(0.f, 0.f, 0.f, 0.f),
                          const glm::vec4 &borderThickness = glm::vec4(0.f),
                          bool transparent = false) {
            if (!rect.isValid()) {
                return;
            }
            Core::Renderer::QuadProps props;
            props.position = rect.center();
            props.size = rect.size();
            props.zIndex = z;
            props.color = color;
            props.id = id;
            props.radius = radius;
            props.borderColor = borderColor;
            props.thickness = borderThickness;
            if (transparent) {
                props.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            }
            renderer.drawQuad(props);
        }

        void drawTextAt(Core::Renderer::IRenderer2D &renderer,
                        std::string_view text,
                        const glm::vec2 &pos,
                        float z,
                        float fontSize,
                        const Color &color,
                        const PickingId &id) {
            if (text.empty()) {
                return;
            }
            renderer.drawFont(text,
                              {
                                  .position = pos,
                                  .fontSize = fontSize,
                                  .color = color,
                                  .zIndex = z,
                                  .id = id,
                              });
        }

        void drawLineSeg(Core::Renderer::IRenderer2D &renderer,
                         const glm::vec2 &a,
                         const glm::vec2 &b,
                         float z,
                         float thickness,
                         const Color &color,
                         const PickingId &id) {
            renderer.drawLine({
                .p0 = a,
                .p1 = b,
                .thickness = thickness,
                .zIndex = z,
                .color = color,
                .id = id,
            });
        }

        size_t countVisibleProbes(const ECS::Comps::MonitorNode &mon) {
            size_t count = 0;
            for (const UUID &id : mon.probedPortIds) {
                if (!mon.hiddenPortIds.contains(id)) {
                    ++count;
                }
            }
            return count;
        }

        bool sampleValueAtTime(const ECS::Comps::MonitorTraceSeries &series,
                               double timeSec,
                               float &outValue) {
            if (series.samples.empty()) {
                return false;
            }
            const TimeNs target = std::chrono::duration_cast<TimeNs>(
                std::chrono::duration<double>(timeSec));
            auto it = std::upper_bound(
                series.samples.begin(),
                series.samples.end(),
                target,
                [](TimeNs t, const auto &s) { return t < s.first; });
            if (it == series.samples.begin()) {
                outValue = series.samples.front().second;
            } else {
                --it;
                outValue = it->second;
            }
            return std::isfinite(outValue);
        }
    } // namespace

    float sanitizeTimeScale(float value) {
        if (!std::isfinite(value)) {
            return 1.f;
        }
        return std::clamp(value, kMinTimeScale, kMaxTimeScale);
    }

    float sanitizeVoltageScale(float value) {
        if (!std::isfinite(value)) {
            return 1.f;
        }
        return std::clamp(value, kMinVoltageScale, kMaxVoltageScale);
    }

    Color traceColorForIndex(size_t index) {
        static constexpr std::array<Color, 8> kPalette = {
            Color::fromRGBA8(80, 190, 255),
            Color::fromRGBA8(69, 214, 125),
            Color::fromRGBA8(255, 199, 77),
            Color::fromRGBA8(255, 112, 102),
            Color::fromRGBA8(191, 133, 255),
            Color::fromRGBA8(64, 222, 216),
            Color::fromRGBA8(255, 145, 77),
            Color::fromRGBA8(214, 232, 92),
        };
        return kPalette[index % kPalette.size()];
    }

    std::string portDisplayName(const ISceneState &sceneState,
                                const entt::registry &reg,
                                const UUID &portId) {
        const entt::entity pEnt = sceneState.findEntity(portId);
        if (pEnt == entt::null || !reg.valid(pEnt)) {
            return "Missing";
        }
        const auto *port = reg.try_get<ECS::Comps::Port>(pEnt);
        if (!port) {
            return "Port";
        }
        std::string portLabel;
        if (const auto *lbl = reg.try_get<ECS::Comps::Label>(pEnt);
            lbl && !lbl->text.empty()) {
            portLabel = lbl->text;
        } else {
            portLabel = std::format(
                "{}{}",
                port->dir == ::Bess::SimEngine::PortDirection::input ? "In"
                                                                     : "Out",
                port->idx);
        }

        if (const auto *parent = reg.try_get<ECS::Comps::Parent>(pEnt)) {
            const entt::entity parentEnt =
                parent->entId != entt::null
                    ? parent->entId
                    : sceneState.findEntity(parent->parentId);
            if (parentEnt != entt::null && reg.valid(parentEnt)) {
                if (const auto *pLbl =
                        reg.try_get<ECS::Comps::Label>(parentEnt);
                    pLbl && !pLbl->text.empty()) {
                    return pLbl->text + "." + portLabel;
                }
            }
        }
        return portLabel;
    }

    std::string formatTimeSeconds(double seconds) {
        const double absSec = std::abs(seconds);
        if (absSec < 1e-12) {
            return "0 s";
        }
        if (absSec >= 1.0) {
            return std::format("{:.2f} s", seconds);
        }
        if (absSec >= 1e-3) {
            return std::format("{:.2f} ms", seconds * 1e3);
        }
        if (absSec >= 1e-6) {
            return std::format("{:.2f} us", seconds * 1e6);
        }
        return std::format("{:.2f} ns", seconds * 1e9);
    }

    std::string formatTraceValue(float value, bool isDigital) {
        if (!std::isfinite(value)) {
            return "--";
        }
        if (isDigital) {
            return value >= 0.5f ? "HIGH" : "LOW";
        }
        if (std::abs(value) < 1e-6f) {
            return "0";
        }
        const float absV = std::abs(value);
        if (absV >= 100.f) {
            return std::format("{:.1f}", value);
        }
        if (absV >= 10.f) {
            return std::format("{:.2f}", value);
        }
        return std::format("{:.3g}", value);
    }

    PlotLayout computePlotLayout(const ECS::Comps::Transform &tf,
                                 const ECS::Comps::MonitorNode &mon,
                                 const ECS::Comps::MonitorTraceCache *cache) {
        PlotLayout layout;
        const glm::vec2 size =
            glm::max(tf.scale, glm::vec2(kMinMonitorWidth, kMinMonitorHeight));
        layout.outer = rectFromCenter({tf.position.x, tf.position.y}, size);
        layout.compact = size.x < 300.f || size.y < 180.f;
        layout.labelFontSize = layout.compact ? 6.2f : kLabelFontSize;

        layout.header = {
            .left = layout.outer.left,
            .top = layout.outer.top,
            .right = layout.outer.right,
            .bottom = layout.outer.top + kHeaderHeight,
        };

        const float padX = ::Bess::Canvas::Styles::componentStyles.paddingX;
        const float padY = ::Bess::Canvas::Styles::componentStyles.paddingY;
        layout.frame =
            insetRect(layout.outer, padX, kHeaderHeight + padY, padX, padY);

        const float axisLeft = layout.compact ? 34.f : 44.f;
        const float axisBottom = layout.compact ? 15.f : 19.f;
        const float legendTop = (mon.showLegend && !mon.probedPortIds.empty())
                                    ? (layout.compact ? 16.f : 20.f)
                                    : 7.f;
        layout.plot =
            insetRect(layout.frame, axisLeft, legendTop, 8.f, axisBottom);
        if (!layout.plot.isValid()) {
            layout.plot = insetRect(layout.frame, 4.f, 4.f, 4.f, 4.f);
        }
        layout.lineClip = insetRect(layout.plot,
                                    kTraceStroke,
                                    kTraceStroke,
                                    kTraceStroke,
                                    kTraceStroke);

        TimeNs minTime = TimeNs::max();
        TimeNs maxTime = TimeNs::min();
        float minVal = std::numeric_limits<float>::max();
        float maxVal = std::numeric_limits<float>::lowest();
        bool hasBounds = false;
        bool allDigital = true;
        bool anyVisibleTrace = false;

        if (cache) {
            for (const UUID &portId : mon.probedPortIds) {
                if (mon.hiddenPortIds.contains(portId)) {
                    continue;
                }
                const auto it = cache->traces.find(portId);
                if (it == cache->traces.end() || it->second.samples.empty()) {
                    continue;
                }
                const auto &series = it->second;
                anyVisibleTrace = true;
                if (!series.isDigital) {
                    allDigital = false;
                }
                minTime = std::min(minTime, series.samples.front().first);
                maxTime = std::max(maxTime, series.samples.back().first);
                if (series.hasFinite) {
                    minVal = std::min(minVal, series.minVal);
                    maxVal = std::max(maxVal, series.maxVal);
                    hasBounds = true;
                }
            }
        }

        layout.allDigital = !anyVisibleTrace || allDigital;
        layout.hasData = minTime <= maxTime;

        if (layout.hasData) {
            const double minTimeSec =
                std::chrono::duration<double>(minTime).count();
            const double maxTimeSec =
                std::chrono::duration<double>(maxTime).count();
            layout.minTimeSec = minTimeSec;
            layout.maxTimeSec = maxTimeSec;
            const double dataSpan = std::max(0.0, maxTimeSec - minTimeSec);
            const float tScale = sanitizeTimeScale(mon.timeScale);
            double visibleSpan = std::max(
                dataSpan > 0.0 ? dataSpan / tScale : 1e-6, kMinTimeSpanSec);
            if (!mon.followLatest && std::isfinite(mon.viewTimeSpanSeconds) &&
                mon.viewTimeSpanSeconds > 0.0) {
                visibleSpan = std::clamp(mon.viewTimeSpanSeconds,
                                         kMinTimeSpanSec,
                                         std::max(dataSpan, kMinTimeSpanSec));
            }
            if (dataSpan <= 0.0) {
                layout.visibleTimeSpanSec = visibleSpan;
                layout.maxTimePanSec = 0.0;
                layout.timeStartSec = minTimeSec;
                layout.timeEndSec = minTimeSec + visibleSpan;
            } else {
                layout.visibleTimeSpanSec = visibleSpan;
                layout.maxTimePanSec = std::max(0.0, dataSpan - visibleSpan);

                if (mon.followLatest || layout.maxTimePanSec <= 0.0 ||
                    !std::isfinite(mon.viewEndTimeSeconds)) {
                    layout.timeEndSec = maxTimeSec;
                } else {
                    const double minEndSec = maxTimeSec - layout.maxTimePanSec;
                    layout.timeEndSec = std::clamp(
                        mon.viewEndTimeSeconds, minEndSec, maxTimeSec);
                }
                layout.timeStartSec = layout.timeEndSec - visibleSpan;
                if (layout.timeEndSec <= layout.timeStartSec) {
                    layout.timeEndSec = layout.timeStartSec + kMinTimeSpanSec;
                }
            }
        }

        if (hasBounds) {
            layout.signalMin = minVal;
            layout.signalMax = maxVal;
            layout.hasSignalBounds = true;
        }

        float domainMin = 0.f;
        float domainMax = 1.f;
        if (layout.allDigital) {
            domainMin = 0.f;
            domainMax = 1.f;
        } else if (hasBounds) {
            domainMin = minVal;
            domainMax = maxVal;
            if (std::abs(domainMax - domainMin) < 1e-4f) {
                domainMin -= 0.5f;
                domainMax += 0.5f;
            }
        } else {
            domainMin = 0.f;
            domainMax = 5.f;
        }

        const float center = (domainMin + domainMax) * 0.5f;
        const float baseSpan = std::max(domainMax - domainMin, 0.25f) * 1.18f;
        const float vScale = sanitizeVoltageScale(mon.voltageScale);
        const float visibleSpan = std::max(baseSpan / vScale, 0.05f);
        layout.valueMin = center - (visibleSpan * 0.5f);
        layout.valueMax = center + (visibleSpan * 0.5f);
        return layout;
    }

    void syncMonitors(ISceneState &sceneState,
                      const ::Bess::SimEngine::SimulationEngine &sim) {
        auto &reg = sceneState.getRegistry();
        auto monView = reg.view<ECS::Comps::MonitorNode>();
        if (monView.begin() == monView.end()) {
            return;
        }

        // Acquire the stamp data view only if at least one monitor has visible
        // probed ports.
        bool anyActiveMonitor = false;
        for (const entt::entity ent : monView) {
            const auto &mon = monView.get<ECS::Comps::MonitorNode>(ent);
            auto &cache =
                reg.get_or_emplace<ECS::Comps::MonitorTraceCache>(ent);

            // Drop cached traces whose ports were removed from this monitor.
            for (auto it = cache.traces.begin(); it != cache.traces.end();) {
                if (!mon.probedPortIds.contains(it->first)) {
                    cache.traces.erase(it++);
                } else {
                    ++it;
                }
            }
            if (countVisibleProbes(mon) > 0) {
                anyActiveMonitor = true;
            }
        }

        if (!anyActiveMonitor) {
            return;
        }

        const auto stampData = sim.getStampData();
        for (const entt::entity ent : monView) {
            const auto &mon = monView.get<ECS::Comps::MonitorNode>(ent);
            auto &cache =
                reg.get_or_emplace<ECS::Comps::MonitorTraceCache>(ent);
            if (countVisibleProbes(mon) == 0) {
                continue;
            }

            for (const UUID &portId : mon.probedPortIds) {
                if (mon.hiddenPortIds.contains(portId)) {
                    continue;
                }

                const entt::entity portEnt = sceneState.findEntity(portId);
                if (portEnt == entt::null || !reg.valid(portEnt)) {
                    cache.traces.erase(portId);
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(portEnt);
                if (!port || port->isResizeTrigger || port->idx < 0 ||
                    port->simId == UUID::null) {
                    cache.traces.erase(portId);
                    continue;
                }

                const auto history = stampData.find(port->simId);
                if (!history || history->samples.empty()) {
                    cache.traces.erase(portId);
                    continue;
                }

                const auto &samples = history->samples;
                const bool isInput =
                    port->dir == ::Bess::SimEngine::PortDirection::input;
                const size_t portIdx = static_cast<size_t>(port->idx);

                auto &series = cache.traces[portId];
                series.isDigital =
                    port->kind == ::Bess::SimEngine::SignalKind::digital;

                auto &cur = series.cursor;
                const bool sourceChanged =
                    cur.simCompId != port->simId || cur.portIdx != port->idx ||
                    cur.isInput != isInput ||
                    cur.generation != history->generation ||
                    cur.sourceSampleCount > samples.size() ||
                    (cur.sourceSampleCount > 0 &&
                     cur.firstSourceTime != samples.front().simTime);

                if (!sourceChanged && cur.revision == history->revision) {
                    continue;
                }

                const bool rebuild =
                    sourceChanged || cur.sourceSampleCount == samples.size();
                size_t firstSample = cur.sourceSampleCount;
                if (rebuild) {
                    series.samples.clear();
                    series.minVal = 0.f;
                    series.maxVal = 0.f;
                    series.hasFinite = false;
                    firstSample = samples.size() > kMaxSamplesPerTrace
                                      ? samples.size() - kMaxSamplesPerTrace
                                      : 0;
                    series.samples.reserve(samples.size() - firstSample);
                }

                for (size_t i = firstSample; i < samples.size(); ++i) {
                    const auto &stamp = samples[i];
                    const auto &states =
                        isInput ? stamp.inputStates : stamp.outputStates;
                    if (portIdx >= states.size()) {
                        continue;
                    }
                    const auto &st = states[portIdx];
                    float val = 0.f;
                    if (st.signalKind ==
                        ::Bess::SimEngine::SignalKind::digital) {
                        series.isDigital = true;
                        val = st.getLogicState() ==
                                      ::Bess::SimEngine::LogicState::high
                                  ? 1.f
                                  : 0.f;
                    } else {
                        series.isDigital = false;
                        val = static_cast<float>(st.getNumericValue());
                    }

                    series.samples.emplace_back(stamp.simTime, val);
                    if (std::isfinite(val)) {
                        if (!series.hasFinite) {
                            series.minVal = val;
                            series.maxVal = val;
                            series.hasFinite = true;
                        } else {
                            series.minVal = std::min(series.minVal, val);
                            series.maxVal = std::max(series.maxVal, val);
                        }
                    }
                }

                if (series.samples.size() > kMaxSamplesPerTrace) {
                    const size_t excess =
                        series.samples.size() - kMaxSamplesPerTrace;
                    series.samples.erase(
                        series.samples.begin(),
                        series.samples.begin() +
                            static_cast<std::ptrdiff_t>(excess));
                    // Recompute bounds after trimming so expired spikes don't
                    // pin Y-axis auto-scaling permanently.
                    series.minVal = 0.f;
                    series.maxVal = 0.f;
                    series.hasFinite = false;
                    for (const auto &[_, v] : series.samples) {
                        if (!std::isfinite(v)) {
                            continue;
                        }
                        if (!series.hasFinite) {
                            series.minVal = v;
                            series.maxVal = v;
                            series.hasFinite = true;
                        } else {
                            series.minVal = std::min(series.minVal, v);
                            series.maxVal = std::max(series.maxVal, v);
                        }
                    }
                }

                cur = {
                    .simCompId = port->simId,
                    .firstSourceTime = samples.front().simTime,
                    .sourceSampleCount = samples.size(),
                    .generation = history->generation,
                    .revision = history->revision,
                    .portIdx = port->idx,
                    .isInput = isInput,
                };
            }
        }
    }

    namespace {
        struct MonitorDrawCtx {
            const ISceneState &sceneState;
            entt::registry &reg;
            Core::Renderer::IRenderer2D &renderer;
            View2D &view;
            const ECS::Comps::MonitorNode &mon;
            const ECS::Comps::MonitorTraceCache *cache;
            const PlotLayout &layout;
            uint32_t rtId = 0;
            PickingId bodyPickId = PickingId::invalid();
            PickingId plotPickId = PickingId::invalid();
            uint32_t hoveredInfo = 0;
            bool isPlotHovered = false;
            bool isSelected = false;
            float baseZ = 0.f;

            [[nodiscard]] float valueToY(float val) const {
                const float span =
                    std::max(layout.valueMax - layout.valueMin, 1e-6f);
                const float norm =
                    std::clamp((val - layout.valueMin) / span, 0.f, 1.f);
                return layout.plot.bottom - (layout.plot.height() * norm);
            }

            [[nodiscard]] float timeToX(double tSec) const {
                const double span = std::max(
                    layout.timeEndSec - layout.timeStartSec, kMinTimeSpanSec);
                const float norm = std::clamp(
                    static_cast<float>((tSec - layout.timeStartSec) / span),
                    0.f,
                    1.f);
                return layout.plot.left + (layout.plot.width() * norm);
            }

            [[nodiscard]] glm::vec2 pointFor(double tSec, float val) const {
                const double tSpan = std::max(
                    layout.timeEndSec - layout.timeStartSec, kMinTimeSpanSec);
                const float vSpan =
                    std::max(layout.valueMax - layout.valueMin, 1e-6f);
                const float xN =
                    static_cast<float>((tSec - layout.timeStartSec) / tSpan);
                const float yN = (val - layout.valueMin) / vSpan;
                return {
                    layout.plot.left + (layout.plot.width() * xN),
                    layout.plot.bottom - (layout.plot.height() * yN),
                };
            }
        };

        void drawProbeLinks(const MonitorDrawCtx &dc) {
            if (!dc.mon.showProbeLinks || dc.mon.probedPortIds.empty()) {
                return;
            }
            size_t idx = 0;
            for (const UUID &portId : dc.mon.probedPortIds) {
                const entt::entity portEnt = dc.sceneState.findEntity(portId);
                if (portEnt == entt::null || !dc.reg.valid(portEnt)) {
                    ++idx;
                    continue;
                }
                const glm::vec3 portWorld = Connections::getEntityWorldPos(
                    dc.sceneState, dc.reg, portEnt);
                const float laneY = probeLinkLaneY(
                    dc.layout.plot, idx, dc.mon.probedPortIds.size());
                const glm::vec2 startPt{dc.layout.outer.left, laneY};
                const glm::vec2 endPt{portWorld.x, portWorld.y};
                const ProbeLinkCurve curve = probeLinkCurveFor(startPt, endPt);
                const bool hidden = dc.mon.hiddenPortIds.contains(portId);
                const Color c = traceColorForIndex(idx);
                const Color linkCol =
                    hidden ? c.withAlpha(ViewportTheme::isDark ? 0.18f : 0.25f)
                           : c.withAlpha(0.62f);

                dc.renderer.beginPath({
                    .strokeColor = linkCol,
                    .strokeSize = hidden ? 0.9f : 1.3f,
                    .renderFill = false,
                    .zIndex = kProbeLeaderZ,
                    .id = PickingId::invalid(),
                    .closePath = false,
                    .writePicking = false,
                });
                dc.renderer.pathMoveTo(startPt);
                dc.renderer.pathCubicTo(
                    curve.c1, curve.c2, endPt, hidden ? 0.9f : 1.3f);
                dc.renderer.endPath();

                dc.renderer.drawCircle({
                    .position = startPt,
                    .radius = 2.6f,
                    .zIndex = dc.baseZ + 0.001f,
                    .color = hidden ? linkCol : c.withAlpha(0.95f),
                    .id = dc.bodyPickId,
                });
                ++idx;
            }
        }

        void drawCardAndHeader(const MonitorDrawCtx &dc,
                               const std::string &title,
                               size_t visibleTraceCount) {
            const float padX = ::Bess::Canvas::Styles::componentStyles.paddingX;
            const Color borderCol = dc.isSelected
                                        ? ViewportTheme::colors.selectedComp
                                        : ViewportTheme::colors.componentBorder;
            {
                Core::Renderer::QuadProps bg;
                bg.position = dc.layout.outer.center();
                bg.size = dc.layout.outer.size();
                bg.zIndex = dc.baseZ;
                bg.color = ViewportTheme::colors.componentBG.withAlpha(
                    ViewportTheme::isDark ? 0.92f : 0.97f);
                bg.borderColor = borderCol;
                bg.thickness = glm::vec4(dc.isSelected ? 1.5f : 1.0f);
                bg.radius =
                    ::Bess::Canvas::Styles::componentStyles.borderRadius;
                bg.shadow.enabled = true;
                bg.shadow.offset = {0.f, 6.f};
                bg.shadow.blur = 16.f;
                bg.shadow.spread = 1.f;
                bg.shadow.color = Color{0.f, 0.f, 0.f, 0.28f};
                bg.id = dc.bodyPickId;
                dc.renderer.drawQuad(bg);
            }

            {
                const Rect2D hdrBg =
                    insetRect(dc.layout.header, 1.f, 1.f, 1.f, 0.f);
                const Color hdrColor = ViewportTheme::isDark
                                           ? Color(0.11f, 0.13f, 0.17f, 0.95f)
                                           : Color(0.91f, 0.93f, 0.96f, 0.95f);
                drawQuadRect(dc.renderer,
                             hdrBg,
                             dc.baseZ + 0.0005f,
                             hdrColor,
                             dc.bodyPickId,
                             glm::vec4(6.f, 6.f, 0.f, 0.f));
                drawLineSeg(
                    dc.renderer,
                    {dc.layout.outer.left + 1.f, dc.layout.header.bottom},
                    {dc.layout.outer.right - 1.f, dc.layout.header.bottom},
                    dc.baseZ + 0.0008f,
                    0.8f,
                    ViewportTheme::colors.componentBorder.withAlpha(0.55f),
                    dc.bodyPickId);
            }

            const float headerCenterY = dc.layout.header.center().y;
            const float titleOffY = dc.renderer.textCenterOffsetY(
                title, {.fontSize = kTitleFontSize});
            drawTextAt(dc.renderer,
                       title,
                       {dc.layout.outer.left + padX, headerCenterY + titleOffY},
                       dc.baseZ + 0.0012f,
                       kTitleFontSize,
                       ViewportTheme::colors.text,
                       dc.bodyPickId);

            // Header controls: LIVE/HOLD pill & Reset pill.
            const float pillH = 15.f;
            const float liveW = dc.layout.compact ? 42.f : 48.f;
            const float resetW = dc.layout.compact ? 34.f : 38.f;
            const Rect2D liveRect{
                .left = dc.layout.outer.right - padX - liveW,
                .top = headerCenterY - (pillH * 0.5f),
                .right = dc.layout.outer.right - padX,
                .bottom = headerCenterY + (pillH * 0.5f),
            };
            const Rect2D resetRect{
                .left = liveRect.left - 5.f - resetW,
                .top = headerCenterY - (pillH * 0.5f),
                .right = liveRect.left - 5.f,
                .bottom = headerCenterY + (pillH * 0.5f),
            };

            const bool liveHovered =
                dc.hoveredInfo == PickingTags::kMonitorLiveButton;
            const Color liveAccent = dc.mon.followLatest
                                         ? Color::fromRGBA8(52, 211, 153)
                                         : Color::fromRGBA8(251, 191, 36);
            const Color liveBg =
                liveHovered
                    ? liveAccent.withAlpha(0.28f)
                    : liveAccent.withAlpha(dc.mon.followLatest ? 0.18f : 0.14f);
            const PickingId livePickId{dc.rtId,
                                       PickingTags::kMonitorLiveButton};
            drawQuadRect(dc.renderer,
                         liveRect,
                         dc.baseZ + 0.0012f,
                         liveBg,
                         livePickId,
                         glm::vec4(4.f),
                         liveAccent.withAlpha(liveHovered ? 0.95f : 0.65f),
                         glm::vec4(1.f),
                         true);
            dc.renderer.drawCircle({
                .position = {liveRect.left + 7.f, headerCenterY},
                .radius = 2.4f,
                .zIndex = dc.baseZ + 0.0015f,
                .color = liveAccent,
                .id = livePickId,
            });
            const std::string liveLabel = dc.mon.followLatest ? "LIVE" : "HOLD";
            const float liveOffY = dc.renderer.textCenterOffsetY(
                liveLabel, {.fontSize = dc.layout.labelFontSize});
            drawTextAt(dc.renderer,
                       liveLabel,
                       {liveRect.left + 13.f, headerCenterY + liveOffY},
                       dc.baseZ + 0.0015f,
                       dc.layout.labelFontSize,
                       ViewportTheme::colors.text,
                       livePickId);

            const bool resetHovered =
                dc.hoveredInfo == PickingTags::kMonitorResetButton;
            const Color resetBg =
                resetHovered
                    ? ViewportTheme::sceneWidgetsColors.surfaceHover
                    : ViewportTheme::sceneWidgetsColors.surface.withAlpha(
                          0.85f);
            const PickingId resetPickId{dc.rtId,
                                        PickingTags::kMonitorResetButton};
            drawQuadRect(dc.renderer,
                         resetRect,
                         dc.baseZ + 0.0012f,
                         resetBg,
                         resetPickId,
                         glm::vec4(4.f),
                         ViewportTheme::colors.componentBorder.withAlpha(
                             resetHovered ? 0.9f : 0.55f),
                         glm::vec4(1.f),
                         true);
            const std::string resetLabel = "Reset";
            const auto resetTxtSz = dc.renderer.measureText(
                resetLabel, {.fontSize = dc.layout.labelFontSize});
            const float resetOffY = dc.renderer.textCenterOffsetY(
                resetLabel, {.fontSize = dc.layout.labelFontSize});
            drawTextAt(dc.renderer,
                       resetLabel,
                       {resetRect.center().x - (resetTxtSz.x * 0.5f),
                        headerCenterY + resetOffY},
                       dc.baseZ + 0.0015f,
                       dc.layout.labelFontSize,
                       ViewportTheme::colors.text,
                       resetPickId);

            // Trace count + zoom badge if header has space.
            const float tScale = sanitizeTimeScale(dc.mon.timeScale);
            const std::string summary =
                visibleTraceCount == dc.mon.probedPortIds.size()
                    ? std::format(
                          "{} ch  {:.1f}x", dc.mon.probedPortIds.size(), tScale)
                    : std::format("{}/{} ch  {:.1f}x",
                                  visibleTraceCount,
                                  dc.mon.probedPortIds.size(),
                                  tScale);
            const auto titleSz =
                dc.renderer.measureText(title, {.fontSize = kTitleFontSize});
            const auto sumSz = dc.renderer.measureText(
                summary, {.fontSize = dc.layout.labelFontSize});
            const float sumX = resetRect.left - 8.f - sumSz.x;
            if (sumX > dc.layout.outer.left + padX + titleSz.x + 10.f) {
                const float sumOffY = dc.renderer.textCenterOffsetY(
                    summary, {.fontSize = dc.layout.labelFontSize});
                drawTextAt(dc.renderer,
                           summary,
                           {sumX, headerCenterY + sumOffY},
                           dc.baseZ + 0.0012f,
                           dc.layout.labelFontSize,
                           ViewportTheme::sceneWidgetsColors.textMuted,
                           dc.bodyPickId);
            }

            // Recessed scope bezel + dark plot screen.
            const Color frameBg = ViewportTheme::isDark
                                      ? Color(0.065f, 0.073f, 0.088f, 0.98f)
                                      : Color(0.95f, 0.96f, 0.975f, 0.98f);
            const Color plotBg = ViewportTheme::isDark
                                     ? Color(0.018f, 0.022f, 0.030f, 0.99f)
                                     : Color(0.995f, 0.997f, 1.f, 0.99f);
            drawQuadRect(dc.renderer,
                         dc.layout.frame,
                         dc.baseZ + 0.001f,
                         frameBg,
                         dc.bodyPickId,
                         glm::vec4(4.f),
                         ViewportTheme::colors.componentBorder.withAlpha(0.7f),
                         glm::vec4(1.f));
            drawQuadRect(dc.renderer,
                         dc.layout.plot,
                         dc.baseZ + 0.0015f,
                         plotBg,
                         dc.plotPickId,
                         glm::vec4(2.f));
        }

        void drawAxesAndGrid(const MonitorDrawCtx &dc) {
            if (!dc.layout.plot.isValid()) {
                return;
            }
            const float gridZ = dc.baseZ + 0.0020f;
            const Color gridCol =
                ViewportTheme::colors.gridMajorColor.withAlpha(
                    ViewportTheme::isDark ? 0.20f : 0.45f);
            const Color axisCol =
                ViewportTheme::colors.componentBorder.withAlpha(0.85f);
            const Color mutedCol = ViewportTheme::sceneWidgetsColors.textMuted;

            std::vector<float> yTicks;
            if (dc.layout.allDigital) {
                yTicks = {1.f, 0.f};
            } else {
                const auto niceY = makeAnchoredTicks(dc.layout.valueMin,
                                                     dc.layout.valueMax,
                                                     dc.layout.compact ? 2 : 4,
                                                     dc.layout.compact ? 4 : 6);
                for (double v : niceY) {
                    yTicks.push_back(static_cast<float>(v));
                }
                std::ranges::reverse(yTicks);
            }

            float prevYLabel = -std::numeric_limits<float>::max();
            for (const float val : yTicks) {
                const float y = dc.valueToY(val);
                if (y < dc.layout.plot.top - 1.f ||
                    y > dc.layout.plot.bottom + 1.f) {
                    continue;
                }
                const std::string lbl = dc.layout.allDigital
                                            ? (val >= 0.5f ? "1" : "0")
                                            : formatTraceValue(val, false);
                const auto lblSz = dc.renderer.measureText(
                    lbl, {.fontSize = dc.layout.labelFontSize});
                if (y < prevYLabel + lblSz.y + 2.f) {
                    continue;
                }
                if (dc.mon.showGrid) {
                    drawLineSeg(dc.renderer,
                                {dc.layout.plot.left, y},
                                {dc.layout.plot.right, y},
                                gridZ,
                                0.55f,
                                gridCol,
                                dc.plotPickId);
                }
                const float offY = dc.renderer.textCenterOffsetY(
                    lbl, {.fontSize = dc.layout.labelFontSize});
                const float x = std::max(dc.layout.frame.left + 4.f,
                                         dc.layout.plot.left - lblSz.x - 5.f);
                drawTextAt(dc.renderer,
                           lbl,
                           {x, y + offY},
                           gridZ + 0.0002f,
                           dc.layout.labelFontSize,
                           mutedCol,
                           dc.bodyPickId);
                prevYLabel = y;
            }

            if (dc.layout.hasData) {
                const float xLabelY =
                    dc.layout.frame.bottom -
                    ((dc.layout.frame.bottom - dc.layout.plot.bottom) * 0.5f);
                const int targetCols = std::clamp(
                    static_cast<int>(dc.layout.plot.width() /
                                     (dc.layout.compact ? 82.f : 74.f)),
                    dc.layout.compact ? 2 : 3,
                    dc.layout.compact ? 4 : 7);
                const auto ticks =
                    makeAnchoredTicks(dc.layout.timeStartSec,
                                      dc.layout.timeEndSec,
                                      targetCols,
                                      dc.layout.compact ? 6 : 10);
                float prevRight = -std::numeric_limits<float>::max();
                for (const double t : ticks) {
                    const float tx = dc.timeToX(t);
                    const std::string lbl = formatTimeSeconds(t);
                    const auto lblSz = dc.renderer.measureText(
                        lbl, {.fontSize = dc.layout.labelFontSize});
                    const float normX = std::clamp((tx - dc.layout.plot.left) /
                                                       dc.layout.plot.width(),
                                                   0.f,
                                                   1.f);
                    float x = tx - (lblSz.x * normX);
                    x = std::clamp(
                        x,
                        dc.layout.plot.left,
                        std::max(dc.layout.plot.left,
                                 dc.layout.frame.right - lblSz.x - 4.f));
                    if (x < prevRight + 5.f) {
                        continue;
                    }
                    if (dc.mon.showGrid) {
                        drawLineSeg(dc.renderer,
                                    {tx, dc.layout.plot.top},
                                    {tx, dc.layout.plot.bottom},
                                    gridZ,
                                    0.55f,
                                    gridCol,
                                    dc.plotPickId);
                    }
                    const float offY = dc.renderer.textCenterOffsetY(
                        lbl, {.fontSize = dc.layout.labelFontSize});
                    drawTextAt(dc.renderer,
                               lbl,
                               {x, xLabelY + offY},
                               gridZ + 0.0002f,
                               dc.layout.labelFontSize,
                               mutedCol,
                               dc.bodyPickId);
                    prevRight = x + lblSz.x;
                }
            }

            // Crisp plot viewport border.
            drawLineSeg(dc.renderer,
                        {dc.layout.plot.left, dc.layout.plot.top},
                        {dc.layout.plot.right, dc.layout.plot.top},
                        gridZ + 0.0003f,
                        1.f,
                        axisCol,
                        dc.plotPickId);
            drawLineSeg(dc.renderer,
                        {dc.layout.plot.left, dc.layout.plot.bottom},
                        {dc.layout.plot.right, dc.layout.plot.bottom},
                        gridZ + 0.0003f,
                        1.f,
                        axisCol,
                        dc.plotPickId);
            drawLineSeg(dc.renderer,
                        {dc.layout.plot.left, dc.layout.plot.top},
                        {dc.layout.plot.left, dc.layout.plot.bottom},
                        gridZ + 0.0003f,
                        1.f,
                        axisCol,
                        dc.plotPickId);
            drawLineSeg(dc.renderer,
                        {dc.layout.plot.right, dc.layout.plot.top},
                        {dc.layout.plot.right, dc.layout.plot.bottom},
                        gridZ + 0.0003f,
                        1.f,
                        axisCol,
                        dc.plotPickId);
        }

        void drawWaveforms(const MonitorDrawCtx &dc, size_t visibleTraceCount) {
            if (!dc.layout.plot.isValid()) {
                return;
            }
            const float traceZ = dc.baseZ + 0.0032f;
            if (!dc.layout.hasData || !dc.cache ||
                dc.layout.timeEndSec <= dc.layout.timeStartSec ||
                dc.layout.valueMax <= dc.layout.valueMin) {
                const std::string msg =
                    dc.mon.probedPortIds.empty()
                        ? "Drag a wire from any port here to probe"
                        : (visibleTraceCount == 0
                               ? "All traces hidden"
                               : "Waiting for simulation samples...");
                const auto sz = dc.renderer.measureText(
                    msg, {.fontSize = dc.layout.labelFontSize});
                const float offY = dc.renderer.textCenterOffsetY(
                    msg, {.fontSize = dc.layout.labelFontSize});
                const glm::vec2 c = dc.layout.plot.center();
                drawTextAt(dc.renderer,
                           msg,
                           {c.x - (sz.x * 0.5f), c.y + offY},
                           dc.baseZ + 0.003f,
                           dc.layout.labelFontSize,
                           ViewportTheme::sceneWidgetsColors.textMuted,
                           dc.plotPickId);
                return;
            }

            float plotPxW = dc.layout.plot.width();
            if (dc.view.camera) {
                plotPxW *= dc.view.camera->getZoom();
            }
            plotPxW = std::max(plotPxW, 1.f);

            const TimeNs viewStart = std::chrono::duration_cast<TimeNs>(
                std::chrono::duration<double>(dc.layout.timeStartSec));
            const TimeNs viewEnd = std::chrono::duration_cast<TimeNs>(
                std::chrono::duration<double>(dc.layout.timeEndSec));

            size_t traceIdx = 0;
            for (const UUID &portId : dc.mon.probedPortIds) {
                if (dc.mon.hiddenPortIds.contains(portId)) {
                    ++traceIdx;
                    continue;
                }
                const auto it = dc.cache->traces.find(portId);
                if (it == dc.cache->traces.end() ||
                    it->second.samples.empty()) {
                    ++traceIdx;
                    continue;
                }
                const auto &data = it->second.samples;
                const Color col = traceColorForIndex(traceIdx);

                auto firstVis = std::lower_bound(
                    data.begin(),
                    data.end(),
                    viewStart,
                    [](const auto &s, TimeNs t) { return s.first < t; });
                if (firstVis != data.begin()) {
                    --firstVis;
                }
                const auto pastVis = std::upper_bound(
                    firstVis, data.end(), viewEnd, [](TimeNs t, const auto &s) {
                        return t < s.first;
                    });
                if (firstVis == pastVis) {
                    ++traceIdx;
                    continue;
                }

                const size_t firstIdx =
                    static_cast<size_t>(std::distance(data.begin(), firstVis));
                const size_t pastIdx =
                    static_cast<size_t>(std::distance(data.begin(), pastVis));
                const size_t sampleCount = pastIdx - firstIdx;

                std::vector<size_t> indices;
                const size_t directLimit = static_cast<size_t>(
                    std::max(2.f, std::ceil(plotPxW * 2.f)));
                if (sampleCount <= directLimit) {
                    indices.reserve(sampleCount);
                    for (size_t i = firstIdx; i < pastIdx; ++i) {
                        indices.push_back(i);
                    }
                } else {
                    const size_t buckets =
                        std::min(sampleCount,
                                 static_cast<size_t>(
                                     std::max(1.f, std::ceil(plotPxW * 0.5f))));
                    indices.reserve((buckets * 4u) + 2u);
                    for (size_t b = 0; b < buckets; ++b) {
                        const size_t b0 =
                            firstIdx + ((sampleCount * b) / buckets);
                        const size_t b1 =
                            firstIdx + ((sampleCount * (b + 1u)) / buckets);
                        if (b0 >= b1) {
                            continue;
                        }
                        size_t minI = b0;
                        size_t maxI = b0;
                        bool hasFin = false;
                        for (size_t i = b0; i < b1; ++i) {
                            const float v = data[i].second;
                            if (!std::isfinite(v)) {
                                continue;
                            }
                            if (!hasFin || v < data[minI].second) {
                                minI = i;
                            }
                            if (!hasFin || v > data[maxI].second) {
                                maxI = i;
                            }
                            hasFin = true;
                        }
                        std::array<size_t, 4> cands{b0,
                                                    hasFin ? minI : b0,
                                                    hasFin ? maxI : b0,
                                                    b1 - 1u};
                        std::ranges::sort(cands);
                        for (size_t idxVal : cands) {
                            if (indices.empty() || indices.back() != idxVal) {
                                indices.push_back(idxVal);
                            }
                        }
                    }
                }

                bool pathOpen = false;
                bool hasLast = false;
                glm::vec2 lastPt{0.f};
                const auto appendSeg =
                    [&](double tA, float vA, double tB, float vB) {
                        if (!std::isfinite(tA) || !std::isfinite(tB) ||
                            !std::isfinite(vA) || !std::isfinite(vB)) {
                            hasLast = false;
                            return;
                        }
                        glm::vec2 p0 = dc.pointFor(tA, vA);
                        glm::vec2 p1 = dc.pointFor(tB, vB);
                        if (!clipLineToRect(p0, p1, dc.layout.lineClip)) {
                            hasLast = false;
                            return;
                        }
                        if (!pathOpen) {
                            dc.renderer.beginPath({
                                .strokeColor = col,
                                .strokeSize = kTraceStroke,
                                .renderFill = false,
                                .zIndex = traceZ,
                                .id = dc.plotPickId,
                                .closePath = false,
                            });
                            pathOpen = true;
                        }
                        if (!hasLast || glm::length(lastPt - p0) > 1e-4f) {
                            dc.renderer.pathMoveTo(p0);
                        }
                        dc.renderer.pathLineTo(p1, kTraceStroke);
                        lastPt = p1;
                        hasLast = true;
                    };

                for (size_t i = 0; i + 1u < indices.size(); ++i) {
                    const auto &[t0, v0] = data[indices[i]];
                    const auto &[t1, v1] = data[indices[i + 1u]];
                    const double s0 = std::chrono::duration<double>(t0).count();
                    const double s1 = std::chrono::duration<double>(t1).count();
                    appendSeg(s0, v0, s1, v0);
                    appendSeg(s1, v0, s1, v1);
                }

                const auto &[endT, endV] = data[indices.back()];
                appendSeg(std::chrono::duration<double>(endT).count(),
                          endV,
                          dc.layout.timeEndSec,
                          endV);
                if (pathOpen) {
                    dc.renderer.endPath();
                }

                constexpr float kDotR = 2.4f;
                const glm::vec2 dotPt = dc.pointFor(dc.layout.timeEndSec, endV);
                const Rect2D dotClip =
                    insetRect(dc.layout.plot, kDotR, kDotR, kDotR, kDotR);
                if (std::isfinite(endV) && pointInside(dotClip, dotPt)) {
                    dc.renderer.drawCircle({
                        .position = dotPt,
                        .radius = kDotR,
                        .zIndex = traceZ + 0.0003f,
                        .color = col,
                        .id = dc.plotPickId,
                    });
                }

                ++traceIdx;
            }
        }

        void drawLegend(const MonitorDrawCtx &dc) {
            if (!dc.mon.showLegend || dc.mon.probedPortIds.empty() ||
                !dc.layout.frame.isValid()) {
                return;
            }
            const float legZ = dc.baseZ + 0.0042f;
            const float rowY =
                dc.layout.frame.top +
                ((dc.layout.plot.top - dc.layout.frame.top) * 0.5f);
            const float chipH = dc.layout.compact ? 12.f : 14.f;
            const float chipPadX = dc.layout.compact ? 4.f : 5.f;
            const float swatchW = dc.layout.compact ? 8.f : 10.f;
            const float gap = 4.f;
            float x = dc.layout.plot.left;

            size_t idx = 0;
            for (const UUID &portId : dc.mon.probedPortIds) {
                const bool hidden = dc.mon.hiddenPortIds.contains(portId);
                const std::string name = truncateLabel(
                    portDisplayName(dc.sceneState, dc.reg, portId),
                    dc.layout.compact ? 8 : 14);
                std::string valStr = "--";
                if (hidden) {
                    valStr = "off";
                } else if (dc.cache) {
                    if (const auto it = dc.cache->traces.find(portId);
                        it != dc.cache->traces.end() &&
                        !it->second.samples.empty()) {
                        valStr =
                            formatTraceValue(it->second.samples.back().second,
                                             it->second.isDigital);
                    }
                }
                const std::string chipTxt = std::format("{} {}", name, valStr);
                const auto txtSz = dc.renderer.measureText(
                    chipTxt, {.fontSize = dc.layout.labelFontSize});
                const float chipW = txtSz.x + (chipPadX * 2.f) + swatchW + 5.f;

                if (x + chipW > dc.layout.frame.right - 6.f ||
                    idx >= PickingTags::kMonitorLegendMaxCount) {
                    const std::string more =
                        std::format("+{}", dc.mon.probedPortIds.size() - idx);
                    const float offY = dc.renderer.textCenterOffsetY(
                        more, {.fontSize = dc.layout.labelFontSize});
                    drawTextAt(dc.renderer,
                               more,
                               {dc.layout.frame.right - 18.f, rowY + offY},
                               legZ,
                               dc.layout.labelFontSize,
                               ViewportTheme::sceneWidgetsColors.textMuted,
                               dc.bodyPickId);
                    break;
                }

                const uint32_t chipTag = PickingTags::kMonitorLegendBase +
                                         static_cast<uint32_t>(idx);
                const PickingId chipPickId{dc.rtId, chipTag};
                const bool chipHovered = dc.hoveredInfo == chipTag;
                const Color col = traceColorForIndex(idx);

                const Rect2D chipRect{
                    .left = x,
                    .top = rowY - (chipH * 0.5f),
                    .right = x + chipW,
                    .bottom = rowY + (chipH * 0.5f),
                };
                const Color chipFill =
                    hidden
                        ? ViewportTheme::sceneWidgetsColors.surface.withAlpha(
                              chipHovered ? 0.55f : 0.35f)
                        : ViewportTheme::sceneWidgetsColors.surfaceHover
                              .withAlpha(chipHovered ? 0.88f : 0.65f);
                const Color chipBorder =
                    hidden ? ViewportTheme::colors.componentBorder.withAlpha(
                                 chipHovered ? 0.65f : 0.35f)
                           : col.withAlpha(chipHovered ? 0.95f : 0.65f);
                drawQuadRect(dc.renderer,
                             chipRect,
                             legZ,
                             chipFill,
                             chipPickId,
                             glm::vec4(3.f),
                             chipBorder,
                             glm::vec4(1.f),
                             true);

                const float sw0 = chipRect.left + chipPadX;
                const float sw1 = sw0 + swatchW;
                drawLineSeg(dc.renderer,
                            {sw0, rowY},
                            {sw1, rowY},
                            legZ + 0.0002f,
                            hidden ? 1.2f : 2.f,
                            hidden ? col.withAlpha(0.32f) : col,
                            chipPickId);
                const float offY = dc.renderer.textCenterOffsetY(
                    chipTxt, {.fontSize = dc.layout.labelFontSize});
                drawTextAt(dc.renderer,
                           chipTxt,
                           {sw1 + 5.f, rowY + offY},
                           legZ + 0.0002f,
                           dc.layout.labelFontSize,
                           hidden ? ViewportTheme::sceneWidgetsColors.textMuted
                                        .withAlpha(0.6f)
                                  : ViewportTheme::colors.text,
                           chipPickId);

                x += chipW + gap;
                ++idx;
            }
        }

        void drawHoverCrosshair(const MonitorDrawCtx &dc) {
            if (!dc.isPlotHovered || !dc.cache || !dc.layout.hasData ||
                !dc.layout.plot.isValid() || !dc.view.viewportCtx ||
                !dc.view.camera ||
                dc.layout.timeEndSec <= dc.layout.timeStartSec ||
                dc.layout.valueMax <= dc.layout.valueMin) {
                return;
            }
            const glm::vec2 mouseWorld = dc.view.camera->toWorldPos(
                dc.view.viewportCtx->inputCtx.mousePos);
            if (!pointInside(dc.layout.plot, mouseWorld)) {
                return;
            }

            const float xNorm = std::clamp(
                (mouseWorld.x - dc.layout.plot.left) / dc.layout.plot.width(),
                0.f,
                1.f);
            const double cursorTime =
                dc.layout.timeStartSec +
                ((dc.layout.timeEndSec - dc.layout.timeStartSec) *
                 static_cast<double>(xNorm));
            const glm::vec2 crossPt{
                std::clamp(mouseWorld.x,
                           dc.layout.lineClip.left,
                           dc.layout.lineClip.right),
                std::clamp(mouseWorld.y,
                           dc.layout.lineClip.top,
                           dc.layout.lineClip.bottom),
            };

            const float hoverZ = dc.baseZ + 0.0052f;
            const Color crossCol =
                ViewportTheme::colors.gridAxisYColor.withAlpha(0.75f);
            drawLineSeg(dc.renderer,
                        {crossPt.x, dc.layout.plot.top},
                        {crossPt.x, dc.layout.plot.bottom},
                        hoverZ,
                        0.85f,
                        crossCol,
                        dc.plotPickId);
            drawLineSeg(dc.renderer,
                        {dc.layout.plot.left, crossPt.y},
                        {dc.layout.plot.right, crossPt.y},
                        hoverZ,
                        0.65f,
                        ViewportTheme::colors.gridAxisXColor.withAlpha(0.45f),
                        dc.plotPickId);

            struct RowInfo {
                Color color;
                std::string text;
            };
            std::vector<RowInfo> rows;
            constexpr size_t kMaxTooltipRows = 6;
            size_t extraHidden = 0;

            size_t tIdx = 0;
            for (const UUID &portId : dc.mon.probedPortIds) {
                if (dc.mon.hiddenPortIds.contains(portId)) {
                    ++tIdx;
                    continue;
                }
                const auto it = dc.cache->traces.find(portId);
                if (it == dc.cache->traces.end() ||
                    it->second.samples.empty()) {
                    ++tIdx;
                    continue;
                }
                float sampled = 0.f;
                if (sampleValueAtTime(it->second, cursorTime, sampled)) {
                    const Color c = traceColorForIndex(tIdx);
                    const float sy = dc.valueToY(sampled);
                    if (sy >= dc.layout.plot.top &&
                        sy <= dc.layout.plot.bottom) {
                        dc.renderer.drawCircle({
                            .position = {crossPt.x, sy},
                            .radius = 3.f,
                            .zIndex = hoverZ + 0.0002f,
                            .color = c,
                            .id = dc.plotPickId,
                        });
                        dc.renderer.drawCircle({
                            .position = {crossPt.x, sy},
                            .radius = 1.2f,
                            .zIndex = hoverZ + 0.0003f,
                            .color = Color(1.f, 1.f, 1.f, 0.95f),
                            .id = dc.plotPickId,
                        });
                    }
                    if (rows.size() < kMaxTooltipRows) {
                        const std::string lbl = truncateLabel(
                            portDisplayName(dc.sceneState, dc.reg, portId), 12);
                        rows.push_back({
                            c,
                            std::format("{}: {}",
                                        lbl,
                                        formatTraceValue(sampled,
                                                         it->second.isDigital)),
                        });
                    } else {
                        ++extraHidden;
                    }
                }
                ++tIdx;
            }

            const float tipFont = dc.layout.compact ? 6.2f : 7.2f;
            const std::string timeHdr =
                std::format("t  {}", formatTimeSeconds(cursorTime));
            float maxW =
                dc.renderer.measureText(timeHdr, {.fontSize = tipFont}).x;
            const float lineH = tipFont + 3.5f;
            for (const auto &row : rows) {
                const float w =
                    dc.renderer.measureText(row.text, {.fontSize = tipFont}).x +
                    10.f;
                maxW = std::max(maxW, w);
            }
            std::string moreTxt;
            if (extraHidden > 0) {
                moreTxt = std::format("+{} more", extraHidden);
                maxW = std::max(
                    maxW,
                    dc.renderer.measureText(moreTxt, {.fontSize = tipFont}).x);
            }

            const float tipPadX = 6.f;
            const float tipPadY = 5.f;
            const size_t totalLines =
                1u + rows.size() + (extraHidden > 0 ? 1u : 0u);
            const float tipW = maxW + (tipPadX * 2.f);
            const float tipH =
                (static_cast<float>(totalLines) * lineH) + (tipPadY * 2.f);

            if (tipW > dc.layout.plot.width() - 6.f ||
                tipH > dc.layout.plot.height() - 6.f) {
                return;
            }

            float left = crossPt.x + 8.f;
            float top = crossPt.y - tipH - 6.f;
            if (left + tipW > dc.layout.plot.right - 4.f) {
                left = crossPt.x - tipW - 8.f;
            }
            if (top < dc.layout.plot.top + 4.f) {
                top = crossPt.y + 8.f;
            }
            left = std::clamp(left,
                              dc.layout.plot.left + 4.f,
                              dc.layout.plot.right - tipW - 4.f);
            top = std::clamp(top,
                             dc.layout.plot.top + 4.f,
                             dc.layout.plot.bottom - tipH - 4.f);
            const Rect2D tipRect{left, top, left + tipW, top + tipH};

            Core::Renderer::QuadProps tipBg;
            tipBg.position = tipRect.center();
            tipBg.size = tipRect.size();
            tipBg.zIndex = hoverZ + 0.0005f;
            tipBg.color =
                ViewportTheme::sceneWidgetsColors.popupSurface.withAlpha(0.95f);
            tipBg.borderColor = crossCol.withAlpha(0.75f);
            tipBg.thickness = glm::vec4(1.f);
            tipBg.radius = glm::vec4(4.f);
            tipBg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            tipBg.id = dc.plotPickId;
            dc.renderer.drawQuad(tipBg);

            float curY = tipRect.top + tipPadY + (lineH * 0.5f);
            drawTextAt(dc.renderer,
                       timeHdr,
                       {tipRect.left + tipPadX,
                        curY + dc.renderer.textCenterOffsetY(
                                   timeHdr, {.fontSize = tipFont})},
                       hoverZ + 0.0008f,
                       tipFont,
                       ViewportTheme::colors.text,
                       dc.plotPickId);
            curY += lineH;

            for (const auto &row : rows) {
                dc.renderer.drawCircle({
                    .position = {tipRect.left + tipPadX + 3.f, curY},
                    .radius = 2.2f,
                    .zIndex = hoverZ + 0.0008f,
                    .color = row.color,
                    .id = dc.plotPickId,
                });
                drawTextAt(dc.renderer,
                           row.text,
                           {tipRect.left + tipPadX + 9.f,
                            curY + dc.renderer.textCenterOffsetY(
                                       row.text, {.fontSize = tipFont})},
                           hoverZ + 0.0008f,
                           tipFont,
                           ViewportTheme::colors.text,
                           dc.plotPickId);
                curY += lineH;
            }
            if (!moreTxt.empty()) {
                drawTextAt(dc.renderer,
                           moreTxt,
                           {tipRect.left + tipPadX,
                            curY + dc.renderer.textCenterOffsetY(
                                       moreTxt, {.fontSize = tipFont})},
                           hoverZ + 0.0008f,
                           tipFont,
                           ViewportTheme::sceneWidgetsColors.textMuted,
                           dc.plotPickId);
            }
        }

        void drawResizeHandles(const MonitorDrawCtx &dc) {
            if (!dc.isSelected) {
                return;
            }
            const float invZoom =
                dc.view.camera
                    ? (1.f / std::max(0.25f, dc.view.camera->getZoom()))
                    : 1.f;
            const float handleSz = std::clamp(8.f * invZoom, 5.f, 14.f);
            const std::array<std::pair<glm::vec2, uint32_t>, 4> corners = {{
                {{dc.layout.outer.left, dc.layout.outer.top},
                 PickingTags::kBoxResizeTL},
                {{dc.layout.outer.right, dc.layout.outer.top},
                 PickingTags::kBoxResizeTR},
                {{dc.layout.outer.right, dc.layout.outer.bottom},
                 PickingTags::kBoxResizeBR},
                {{dc.layout.outer.left, dc.layout.outer.bottom},
                 PickingTags::kBoxResizeBL},
            }};
            for (const auto &[pt, tag] : corners) {
                const bool isHov = dc.hoveredInfo == tag;
                Core::Renderer::QuadProps hq;
                hq.position = pt;
                hq.size = glm::vec2(handleSz);
                hq.zIndex = dc.baseZ + 0.0070f;
                hq.color = isHov ? ViewportTheme::colors.selectedComp
                                 : Color(1.f, 1.f, 1.f, 0.96f);
                hq.borderColor = ViewportTheme::colors.selectedComp;
                hq.thickness = glm::vec4(1.3f);
                hq.radius = glm::vec4(2.f);
                hq.id = PickingId{dc.rtId, tag};
                dc.renderer.drawQuad(hq);
            }
        }
    } // namespace

    void drawMonitor(const ISceneState &sceneState,
                     entt::registry &reg,
                     entt::entity entity,
                     const ECS::Comps::Transform &transform,
                     bool isSelected,
                     float baseZ,
                     View2D &view,
                     bool allowProbeLinks) {
        if (!view.renderer) {
            return;
        }
        const auto &mon = reg.get<ECS::Comps::MonitorNode>(entity);
        const auto *cache = reg.try_get<ECS::Comps::MonitorTraceCache>(entity);
        const auto *labelComp = reg.try_get<ECS::Comps::Label>(entity);
        const auto *hovered = reg.try_get<ECS::Comps::EntityHovered>(entity);
        const std::string title = (labelComp && !labelComp->text.empty())
                                      ? labelComp->text
                                      : std::string("Monitor Node");

        const uint32_t rtId = static_cast<uint32_t>(entity);
        const uint32_t hoveredInfo = hovered ? hovered->pickingInfo : 0u;
        const PlotLayout layout = computePlotLayout(transform, mon, cache);

        const MonitorDrawCtx dc{
            .sceneState = sceneState,
            .reg = reg,
            .renderer = *view.renderer,
            .view = view,
            .mon = mon,
            .cache = cache,
            .layout = layout,
            .rtId = rtId,
            .bodyPickId = PickingId{rtId, 0u},
            .plotPickId = PickingId{rtId, PickingTags::kMonitorPlotArea},
            .hoveredInfo = hoveredInfo,
            .isPlotHovered = hoveredInfo == PickingTags::kMonitorPlotArea,
            .isSelected = isSelected,
            .baseZ = baseZ,
        };

        const size_t visibleTraceCount = countVisibleProbes(mon);
        if (allowProbeLinks) {
            drawProbeLinks(dc);
        }
        drawCardAndHeader(dc, title, visibleTraceCount);
        drawAxesAndGrid(dc);
        drawWaveforms(dc, visibleTraceCount);
        drawLegend(dc);
        drawHoverCrosshair(dc);
        drawResizeHandles(dc);
    }

    bool zoomTimeAtPlot(ECS::Comps::MonitorNode &mon,
                        const ECS::Comps::Transform &tf,
                        const ECS::Comps::MonitorTraceCache *cache,
                        float wheelDeltaY) {
        if (!std::isfinite(wheelDeltaY) || std::abs(wheelDeltaY) < 1e-4f) {
            return false;
        }
        const float prevScale = sanitizeTimeScale(mon.timeScale);
        const float zoomFactor = std::pow(1.18f, wheelDeltaY);
        const float nextScale = sanitizeTimeScale(prevScale * zoomFactor);
        const float actualRatio = nextScale / prevScale;
        if (std::abs(actualRatio - 1.f) < 1e-5f) {
            return false;
        }
        if (!mon.followLatest) {
            const PlotLayout layout = computePlotLayout(tf, mon, cache);
            if (layout.hasData && layout.visibleTimeSpanSec > 0.0) {
                mon.viewTimeSpanSeconds = std::max(
                    layout.visibleTimeSpanSec / actualRatio, kMinTimeSpanSec);
            }
        }
        mon.timeScale = nextScale;
        return true;
    }

    bool panTimeByWorldDelta(ECS::Comps::MonitorNode &mon,
                             const ECS::Comps::Transform &tf,
                             const ECS::Comps::MonitorTraceCache *cache,
                             float deltaWorldX) {
        if (!std::isfinite(deltaWorldX) || std::abs(deltaWorldX) < 1e-5f) {
            return false;
        }
        const PlotLayout layout = computePlotLayout(tf, mon, cache);
        if (!layout.hasData || !layout.plot.isValid() ||
            layout.maxTimePanSec <= 0.0 || layout.visibleTimeSpanSec <= 0.0) {
            return false;
        }
        const double secPerUnit = layout.visibleTimeSpanSec /
                                  static_cast<double>(layout.plot.width());
        if (mon.followLatest || !std::isfinite(mon.viewEndTimeSeconds)) {
            mon.viewEndTimeSeconds = layout.timeEndSec;
        }
        if (!std::isfinite(mon.viewTimeSpanSeconds) ||
            mon.viewTimeSpanSeconds <= 0.0) {
            mon.viewTimeSpanSeconds = layout.visibleTimeSpanSec;
        }
        mon.followLatest = false;
        mon.viewEndTimeSeconds -= static_cast<double>(deltaWorldX) * secPerUnit;
        const double minEndSec = layout.maxTimeSec - layout.maxTimePanSec;
        mon.viewEndTimeSeconds =
            std::clamp(mon.viewEndTimeSeconds, minEndSec, layout.maxTimeSec);
        return true;
    }

    void resetMonitorView(ECS::Comps::MonitorNode &mon) {
        mon.timeScale = 1.f;
        mon.voltageScale = 1.f;
        mon.followLatest = true;
        mon.viewEndTimeSeconds = 0.0;
        mon.viewTimeSpanSeconds = 0.0;
    }

    void pruneDeletedPorts(entt::registry &reg,
                           const OrderedSet<UUID> &deletedIds,
                           TxnContext *txnCtx) {
        if (deletedIds.empty()) {
            return;
        }
        const bool recordTxn = txnCtx && txnCtx->started;
        reg.view<ECS::Comps::Id, ECS::Comps::MonitorNode>().each(
            [&](entt::entity monEnt,
                const ECS::Comps::Id &monId,
                ECS::Comps::MonitorNode &mon) {
                if (deletedIds.contains(monId.id)) {
                    return;
                }
                bool affected = false;
                for (const UUID &delId : deletedIds) {
                    if (mon.probedPortIds.contains(delId) ||
                        mon.hiddenPortIds.contains(delId)) {
                        affected = true;
                        break;
                    }
                }
                if (!affected) {
                    return;
                }

                TxnChange change;
                if (recordTxn) {
                    change = txnCtx->initChange<ECS::Comps::MonitorNode>(
                        monId.id, ChangeType::update);
                }

                auto *cache =
                    reg.try_get<ECS::Comps::MonitorTraceCache>(monEnt);
                for (const UUID &delId : deletedIds) {
                    mon.probedPortIds.erase(delId);
                    mon.hiddenPortIds.erase(delId);
                    if (cache) {
                        cache->traces.erase(delId);
                    }
                }

                if (recordTxn) {
                    change.valPtr = &mon;
                    txnCtx->submitChange(change);
                }
            });
    }
} // namespace Bess::Core::Canvas::MonitorOps
