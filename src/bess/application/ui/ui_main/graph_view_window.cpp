#include "ui/ui_main/graph_view_window.h"

#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "common/bess_uuid.h"
#include "common/helpers.h"
#include "imgui.h"
#include "implot.h"
#include "simulation_engine.h"
#include "ui/icons/CodIcons_Remapped.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <unordered_map>

namespace Bess::UI {
    namespace {
        namespace ECS = Core::Canvas::ECS;

        struct DiscoveredProbe {
            UUID probeId = UUID::null;
            UUID sceneId = UUID::null;
            std::string displayName;
            bool inActiveScene = false;
        };

        std::string resolveScenePrefix(const Core::SceneDriverV2 &driver,
                                       const UUID &sceneId) {
            const auto path = driver.getScenePathToRoot(sceneId);
            if (path.size() <= 1) {
                return "Root";
            }
            std::string prefix;
            for (size_t i = 1; i < path.size(); ++i) {
                const auto scn = driver.getSceneWithId(path[i]);
                const auto parentScn = driver.getSceneWithId(path[i - 1]);
                std::string seg = "Module";
                if (scn && parentScn && parentScn->getSceneState()) {
                    const auto &pState = *parentScn->getSceneState();
                    const auto &pReg = pState.getRegistry();
                    const entt::entity modEnt =
                        pState.findEntity(scn->getModuleEntityId());
                    if (modEnt != entt::null && pReg.valid(modEnt)) {
                        if (const auto *lbl =
                                pReg.try_get<ECS::Comps::Label>(modEnt);
                            lbl && !lbl->text.empty()) {
                            seg = lbl->text;
                        }
                    }
                }
                if (!prefix.empty()) {
                    prefix += " / ";
                }
                prefix += seg;
            }
            return prefix;
        }

        std::vector<DiscoveredProbe>
        discoverProbes(const Core::SceneDriverV2 &driver) {
            std::vector<DiscoveredProbe> probes;
            const UUID activeSceneId = driver.getActiveSceneId();

            for (const auto &scene : driver.getScenes()) {
                if (!scene || !scene->getSceneState()) {
                    continue;
                }
                const UUID sceneId = scene->getSceneId();
                const bool isActive = sceneId == activeSceneId;
                const std::string prefix =
                    isActive ? "" : resolveScenePrefix(driver, sceneId);

                const auto &reg = scene->getSceneState()->getRegistry();
                auto view = reg.view<ECS::Comps::Id, ECS::Comps::PortProbe>();
                for (const entt::entity ent : view) {
                    const UUID probeId = view.get<ECS::Comps::Id>(ent).id;
                    const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                    std::string baseName =
                        (lbl && !lbl->text.empty()) ? lbl->text : "Probe";
                    std::string label =
                        isActive ? baseName
                                 : std::format("{} / {}", prefix, baseName);
                    probes.push_back(DiscoveredProbe{
                        .probeId = probeId,
                        .sceneId = sceneId,
                        .displayName = std::move(label),
                        .inActiveScene = isActive,
                    });
                }
            }

            std::ranges::sort(
                probes, [](const DiscoveredProbe &a, const DiscoveredProbe &b) {
                    if (a.inActiveScene != b.inActiveScene) {
                        return a.inActiveScene > b.inActiveScene;
                    }
                    if (a.displayName != b.displayName) {
                        return a.displayName < b.displayName;
                    }
                    return static_cast<uint64_t>(a.probeId) <
                           static_cast<uint64_t>(b.probeId);
                });
            return probes;
        }

        bool sameSampleState(const SimEngine::PortState &a,
                             const SimEngine::PortState &b) {
            if (a.signalKind != b.signalKind || a.connState != b.connState ||
                a.state != b.state) {
                return false;
            }
            if (a.signalKind == SimEngine::SignalKind::scalar) {
                return a.scalarValue == b.scalarValue ||
                       (std::isnan(a.scalarValue) && std::isnan(b.scalarValue));
            }
            return a.getLogicState() == b.getLogicState();
        }

        // Keeps plotted probes in non-active scenes (e.g. root probes watched
        // while editing inside a module) updated from SimulationEngine.
        void sampleBackgroundProbeIfNeeded(ProjectSession &session,
                                           Core::Canvas::ISceneBase &scene,
                                           entt::entity probeEnt) {
            if (!scene.getSceneState()) {
                return;
            }
            auto &state = *scene.getSceneState();
            auto &reg = state.getRegistry();
            if (!reg.valid(probeEnt)) {
                return;
            }
            const auto *probe = reg.try_get<ECS::Comps::PortProbe>(probeEnt);
            if (!probe || probe->probedPortId == UUID::null) {
                return;
            }
            const entt::entity portEnt = state.findEntity(probe->probedPortId);
            if (portEnt == entt::null || !reg.valid(portEnt)) {
                return;
            }
            const auto *port = reg.try_get<ECS::Comps::Port>(portEnt);
            if (!port || port->simId == UUID::null || port->idx < 0) {
                return;
            }

            const auto freshState = session.sim().getPortState(
                Core::Canvas::ConnectionsV2::makePortRef(*port));
            auto &portCache =
                reg.get_or_emplace<ECS::Comps::PortStateCache>(portEnt);
            portCache.state = freshState;
            auto &hist =
                reg.get_or_emplace<ECS::Comps::PortProbeHistory>(probeEnt);
            if (!hist.samples.empty() &&
                freshState.lastChangeTime < hist.samples.back().time) {
                hist.samples.clear();
            }
            if (hist.samples.empty() ||
                !sameSampleState(hist.samples.back().state, freshState)) {
                hist.samples.push_back(ECS::Comps::PortProbeSample{
                    .time = freshState.lastChangeTime,
                    .state = freshState,
                });
                if (hist.samples.size() >
                    ECS::Comps::PortProbeHistory::kMaxSamples) {
                    hist.samples.erase(hist.samples.begin());
                }
            }
        }

        LabeledSignal fetchSignal(ProjectSession &session,
                                  const DiscoveredProbe &entry) {
            auto scene = session.scenesV2().getSceneWithId(entry.sceneId);
            if (!scene || !scene->getSceneState()) {
                return LabeledSignal{
                    .name = entry.displayName,
                    .liveValueText = "--",
                };
            }
            auto &state = *scene->getSceneState();
            auto &reg = state.getRegistry();
            const entt::entity probeEnt = state.findEntity(entry.probeId);
            if (probeEnt == entt::null || !reg.valid(probeEnt)) {
                return LabeledSignal{
                    .name = entry.displayName,
                    .liveValueText = "--",
                };
            }

            if (!entry.inActiveScene) {
                sampleBackgroundProbeIfNeeded(session, *scene, probeEnt);
            }

            LabeledSignal signal;
            signal.name = entry.displayName;

            const auto *probe = reg.try_get<ECS::Comps::PortProbe>(probeEnt);
            if (probe && probe->probedPortId != UUID::null) {
                const entt::entity portEnt =
                    state.findEntity(probe->probedPortId);
                if (portEnt != entt::null && reg.valid(portEnt)) {
                    if (const auto *port =
                            reg.try_get<ECS::Comps::Port>(portEnt)) {
                        signal.kind = port->kind;
                    }
                    if (const auto *cache =
                            reg.try_get<ECS::Comps::PortStateCache>(portEnt)) {
                        signal.liveValueText = Core::Canvas::formatPortState(
                            cache->state,
                            Core::Canvas::PortStateFormat::compact);
                    }
                }
            }

            if (const auto *hist =
                    reg.try_get<ECS::Comps::PortProbeHistory>(probeEnt)) {
                signal.samples.reserve(hist->samples.size());
                for (const auto &sample : hist->samples) {
                    const double timeSec =
                        std::chrono::duration<double>(sample.time).count();
                    if (sample.state.signalKind ==
                        SimEngine::SignalKind::scalar) {
                        signal.kind = SimEngine::SignalKind::scalar;
                        if (std::isfinite(sample.state.scalarValue)) {
                            signal.samples.emplace_back(
                                timeSec, sample.state.scalarValue);
                        }
                    } else if (sample.state.signalKind ==
                               SimEngine::SignalKind::digital) {
                        signal.kind = SimEngine::SignalKind::digital;
                        const double v = sample.state.getLogicState() ==
                                                 SimEngine::LogicState::high
                                             ? 1.0
                                             : 0.0;
                        signal.samples.emplace_back(timeSec, v);
                    }
                }
                if (signal.liveValueText.empty() && !hist->samples.empty()) {
                    signal.liveValueText = Core::Canvas::formatPortState(
                        hist->samples.back().state,
                        Core::Canvas::PortStateFormat::compact);
                }
            }

            if (signal.liveValueText.empty()) {
                signal.liveValueText = "--";
            }
            return signal;
        }
    } // namespace

    GraphViewWindowData GraphViewWindow::s_data{};
    static constexpr auto windowName =
        Common::Helpers::concat(Icons::CodIcons::GRAPH_LINE, "  Graph View");

    GraphViewWindow::GraphViewWindow() : Panel(std::string(windowName.data())) {
        m_visible = true;
    }

    void GraphViewWindow::onDraw() {
        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.hasSubSystem<ProjectSession>()
                           ? appCtx.getSubSystem<ProjectSession>()
                           : nullptr;
        if (!session) {
            ImGui::TextDisabled("No active project session.");
            return;
        }

        auto &driverV2 = session->scenesV2();
        const auto probes = discoverProbes(driverV2);

        std::unordered_map<UUID, size_t> probeIndexById;
        probeIndexById.reserve(probes.size());
        for (size_t i = 0; i < probes.size(); ++i) {
            probeIndexById[probes[i].probeId] = i;
        }

        bool requestFitAll = false;
        if (ImGui::Button("Add Plot")) {
            UUID defaultProbeId = UUID::null;
            for (const auto &p : probes) {
                const bool alreadyAdded =
                    std::ranges::any_of(s_data.traces, [&](const auto &t) {
                        return t.second == p.probeId;
                    });
                if (!alreadyAdded) {
                    defaultProbeId = p.probeId;
                    break;
                }
            }
            s_data.traces.emplace_back(s_data.nextTraceId++, defaultProbeId);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Auto-Follow", &s_data.autoFollow);
        ImGui::SameLine();
        if (ImGui::Button("Fit All")) {
            requestFitAll = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear History")) {
            for (const auto &[traceId, probeId] : s_data.traces) {
                (void)traceId;
                const auto it = probeIndexById.find(probeId);
                if (it == probeIndexById.end()) {
                    continue;
                }
                const auto &entry = probes[it->second];
                if (auto scn = driverV2.getSceneWithId(entry.sceneId);
                    scn && scn->getSceneState()) {
                    auto &st = *scn->getSceneState();
                    auto &reg = st.getRegistry();
                    const entt::entity pEnt = st.findEntity(probeId);
                    if (pEnt != entt::null && reg.valid(pEnt)) {
                        if (auto *hist =
                                reg.try_get<ECS::Comps::PortProbeHistory>(pEnt)) {
                            hist->samples.clear();
                        }
                    }
                }
            }
        }

        if (probes.empty()) {
            ImGui::TextDisabled(
                "Add a Probe to the scene to inspect digital or scalar signals.");
        }

        std::vector<std::pair<int, LabeledSignal>> activeSignals;
        activeSignals.reserve(s_data.traces.size());

        int eraseIdx = -1;
        for (size_t row = 0; row < s_data.traces.size(); ++row) {
            auto &[traceId, selectedProbeId] = s_data.traces[row];
            ImGui::PushID(traceId);

            std::string previewLabel = "Select probe...";
            const auto foundIt = probeIndexById.find(selectedProbeId);
            if (foundIt != probeIndexById.end()) {
                previewLabel = probes[foundIt->second].displayName;
            } else if (selectedProbeId != UUID::null) {
                previewLabel = "Missing Probe";
            }

            ImGui::SetNextItemWidth(220.f);
            if (ImGui::BeginCombo("##ProbeSelect", previewLabel.c_str())) {
                for (size_t i = 0; i < probes.size(); ++i) {
                    const auto &p = probes[i];
                    const bool isSelected = p.probeId == selectedProbeId;
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::Selectable(p.displayName.c_str(), isSelected)) {
                        selectedProbeId = p.probeId;
                    }
                    if (isSelected) {
                        ImGui::SetItemDefaultFocus();
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }

            const auto activeIt = probeIndexById.find(selectedProbeId);
            if (activeIt != probeIndexById.end()) {
                auto sig = fetchSignal(*session, probes[activeIt->second]);
                ImGui::SameLine();
                ImGui::TextDisabled("[%s]", sig.liveValueText.c_str());
                activeSignals.emplace_back(traceId, std::move(sig));
            }

            ImGui::SameLine();
            if (ImGui::SmallButton(Icons::CodIcons::TRASH)) {
                eraseIdx = static_cast<int>(row);
            }
            ImGui::PopID();
        }

        if (eraseIdx >= 0 &&
            static_cast<size_t>(eraseIdx) < s_data.traces.size()) {
            s_data.traces.erase(s_data.traces.begin() + eraseIdx);
        }

        const double nowSec =
            std::chrono::duration<double>(session->sim().getCurrentSimTime())
                .count();
        plotSignals(activeSignals, nowSec, requestFitAll);
    }

    GraphViewWindowData &GraphViewWindow::getDataRef() {
        return s_data;
    }

    void GraphViewWindow::plotSignals(
        const std::vector<std::pair<int, LabeledSignal>> &signals,
        double nowSec,
        bool requestFitAll,
        float plotHeight) {
        if (signals.empty()) {
            return;
        }

        double minSampleT = std::numeric_limits<double>::max();
        double maxSampleT = std::numeric_limits<double>::lowest();
        bool hasAnySample = false;
        for (const auto &[_, sig] : signals) {
            if (!sig.samples.empty()) {
                minSampleT = std::min(minSampleT, sig.samples.front().first);
                maxSampleT = std::max(maxSampleT, sig.samples.back().first);
                hasAnySample = true;
            }
        }

        const double latestT =
            hasAnySample ? std::max(maxSampleT, nowSec) : std::max(nowSec, 1.0);

        if (std::isnan(s_data.xMin) || std::isnan(s_data.xMax) ||
            s_data.xMax <= s_data.xMin) {
            s_data.xMin = 0.0;
            s_data.xMax = std::max(10.0, latestT);
        }

        if (requestFitAll) {
            if (hasAnySample) {
                const double span = std::max(0.1, latestT - minSampleT);
                s_data.xMin = std::max(0.0, minSampleT - (span * 0.02));
                s_data.xMax = latestT + (span * 0.05);
            } else {
                s_data.xMin = 0.0;
                s_data.xMax = std::max(10.0, latestT);
            }
            s_data.windowSpan = std::max(0.1, s_data.xMax - s_data.xMin);
        } else if (s_data.autoFollow) {
            const double span =
                std::max(0.1,
                         s_data.xMax > s_data.xMin
                             ? (s_data.xMax - s_data.xMin)
                             : s_data.windowSpan);
            s_data.windowSpan = span;
            if (latestT > s_data.xMax) {
                s_data.xMax = latestT;
                s_data.xMin = std::max(0.0, s_data.xMax - span);
            } else if (latestT < s_data.xMin) {
                s_data.xMin = std::max(0.0, latestT - (span * 0.1));
                s_data.xMax = s_data.xMin + span;
            }
        }

        ImGui::Separator();
        ImGui::BeginChild(
            "SignalsPlotRegion", ImVec2(0, 0), false, ImGuiWindowFlags_None);

        const size_t numSignals = signals.size();
        std::vector<double> plotX;
        std::vector<double> plotY;

        for (size_t i = 0; i < numSignals; ++i) {
            const int traceId = signals[i].first;
            const auto &signal = signals[i].second;
            const bool isLast = (i + 1 == numSignals);
            const float height = plotHeight + (isLast ? 24.f : 0.f);
            const std::string plotId =
                std::format("##probe_plot_{}", traceId);

            if (ImPlot::BeginPlot(plotId.c_str(),
                                  ImVec2(-1, height),
                                  ImPlotFlags_NoLegend | ImPlotFlags_NoTitle)) {
                const bool isDigital =
                    signal.kind == SimEngine::SignalKind::digital;

                if (isDigital) {
                    ImPlot::SetupAxis(ImAxis_Y1,
                                      signal.name.c_str(),
                                      ImPlotAxisFlags_NoTickLabels);
                    ImPlot::SetupAxisLimits(
                        ImAxis_Y1, -0.2, 1.2, ImGuiCond_Always);
                } else {
                    ImPlot::SetupAxis(ImAxis_Y1, signal.name.c_str());
                    if (!signal.samples.empty()) {
                        double yMin = signal.samples.front().second;
                        double yMax = yMin;
                        for (const auto &[_, v] : signal.samples) {
                            yMin = std::min(yMin, v);
                            yMax = std::max(yMax, v);
                        }
                        const double range = yMax - yMin;
                        const double pad =
                            range > 1e-9
                                ? range * 0.15
                                : std::max(1.0, std::abs(yMin) * 0.25);
                        ImPlot::SetupAxisLimits(
                            ImAxis_Y1, yMin - pad, yMax + pad, ImGuiCond_Always);
                    } else {
                        ImPlot::SetupAxisLimits(
                            ImAxis_Y1, -1.0, 1.0, ImGuiCond_Always);
                    }
                }

                ImPlot::SetupAxisLinks(ImAxis_X1, &s_data.xMin, &s_data.xMax);
                if (!isLast) {
                    ImPlot::SetupAxis(
                        ImAxis_X1, nullptr, ImPlotAxisFlags_NoTickLabels);
                } else {
                    ImPlot::SetupAxis(ImAxis_X1, "Time (s)");
                }

                plotX.clear();
                plotY.clear();
                const auto &data = signal.samples;
                if (!data.empty()) {
                    if (isDigital) {
                        plotX.reserve((data.size() * 2) + 1);
                        plotY.reserve((data.size() * 2) + 1);
                        plotX.push_back(data[0].first);
                        plotY.push_back(data[0].second);
                        for (size_t k = 1; k < data.size(); ++k) {
                            plotX.push_back(data[k].first);
                            plotY.push_back(data[k - 1].second);
                            plotX.push_back(data[k].first);
                            plotY.push_back(data[k].second);
                        }
                    } else {
                        plotX.reserve(data.size() + 1);
                        plotY.reserve(data.size() + 1);
                        for (const auto &[t, v] : data) {
                            plotX.push_back(t);
                            plotY.push_back(v);
                        }
                    }

                    // Extend the most recent steady value to current sim time
                    // so constant or freshly transitioned signals stay visible.
                    const double tailX = std::max(data.back().first, nowSec);
                    if (tailX > plotX.back()) {
                        plotX.push_back(tailX);
                        plotY.push_back(data.back().second);
                    }

                    ImPlot::PlotLine(signal.name.c_str(),
                                     plotX.data(),
                                     plotY.data(),
                                     static_cast<int>(plotX.size()));
                }

                ImPlot::EndPlot();
            }
        }

        ImGui::EndChild();
    }

    void GraphViewWindow::destroy() {
        s_data = {};
    }
} // namespace Bess::UI
