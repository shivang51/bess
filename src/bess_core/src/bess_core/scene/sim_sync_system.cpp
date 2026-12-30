#include "bess_core/scene/entt_systems.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/scene_base.h"

#include <algorithm>
#include <cmath>

namespace Bess::Core::Canvas::ECS::Systems {
    namespace {
        using ::Bess::SimEngine::PortState;
        using ::Bess::SimEngine::SignalKind;
        using ::Bess::SimEngine::PortDirection;
        using ::Bess::SimEngine::SimulationEngine;

        bool samePortState(const PortState &lhs, const PortState &rhs) {
            if (lhs.signalKind != rhs.signalKind ||
                lhs.connState != rhs.connState ||
                lhs.state != rhs.state) {
                return false;
            }

            const auto sameScalar = [](double a, double b) {
                return a == b || (std::isnan(a) && std::isnan(b));
            };

            switch (lhs.signalKind) {
            case SignalKind::scalar:
                return sameScalar(lhs.scalarValue, rhs.scalarValue);
            case SignalKind::vector:
                return lhs.vectorValue.size() == rhs.vectorValue.size() &&
                       std::ranges::equal(
                           lhs.vectorValue, rhs.vectorValue, sameScalar);
            case SignalKind::string:
                return lhs.stringValue == rhs.stringValue;
            case SignalKind::digital:
            case SignalKind::none:
                return lhs.getLogicState() == rhs.getLogicState();
            }
            return false;
        }

        entt::entity resolvePortEntity(entt::registry &reg,
                                       const ISceneState *sceneState,
                                       const UUID &portId) {
            if (portId == UUID::null) {
                return entt::null;
            }
            if (sceneState) {
                const entt::entity ent = sceneState->findEntity(portId);
                if (ent != entt::null && reg.valid(ent) &&
                    reg.all_of<ECS::Comps::Port>(ent)) {
                    return ent;
                }
                return entt::null;
            }

            auto view = reg.view<ECS::Comps::Id, ECS::Comps::Port>();
            for (const auto ent : view) {
                if (view.get<ECS::Comps::Id>(ent).id == portId) {
                    return ent;
                }
            }
            return entt::null;
        }

        void syncProbes(entt::registry &reg, const ISceneState *sceneState) {
            auto probeView = reg.view<ECS::Comps::PortProbe>();
            probeView.each([&](entt::entity probeEnt,
                               const ECS::Comps::PortProbe &probe) {
                if (probe.probedPortId == UUID::null) {
                    if (auto *hist =
                            reg.try_get<ECS::Comps::PortProbeHistory>(probeEnt)) {
                        hist->samples.clear();
                    }
                    return;
                }

                const entt::entity portEnt =
                    resolvePortEntity(reg, sceneState, probe.probedPortId);
                if (portEnt == entt::null) {
                    return;
                }

                const auto *portCache =
                    reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                if (!portCache) {
                    return;
                }

                auto &hist =
                    reg.get_or_emplace<ECS::Comps::PortProbeHistory>(probeEnt);
                if (!hist.samples.empty() &&
                    portCache->state.lastChangeTime <
                        hist.samples.back().time) {
                    hist.samples.clear();
                }
                if (hist.samples.empty() ||
                    !samePortState(hist.samples.back().state, portCache->state)) {
                    hist.samples.push_back(ECS::Comps::PortProbeSample{
                        .time = portCache->state.lastChangeTime,
                        .state = portCache->state,
                    });
                    if (hist.samples.size() >
                        ECS::Comps::PortProbeHistory::kMaxSamples) {
                        hist.samples.erase(hist.samples.begin());
                    }
                }
            });
        }
    } // namespace

    bool SimSyncSystem::sync(entt::registry &reg,
                             const SimulationEngine &sim,
                             const ISceneState *sceneState) {
        const uint64_t currentRev = sim.getLiveRevision();
        if (!m_forceSync && currentRev == m_lastRevision) {
            syncProbes(reg, sceneState);
            return false;
        }

        m_scratchIds.clear();
        auto simView = reg.view<ECS::Comps::SimEngineHandle>();
        simView.each([this](const ECS::Comps::SimEngineHandle &handle) {
            if (handle.simId != UUID::null) {
                m_scratchIds.push_back(handle.simId);
            }
        });

        // Pull all active component states under one execution lock.
        sim.copyComponentPortSnapshots(
            m_scratchIds, m_snapshotCache, m_lastRevision);
        m_forceSync = false;

        auto portView = reg.view<ECS::Comps::Port>();
        portView.each([&](entt::entity ent, const ECS::Comps::Port &port) {
            if (port.simId == UUID::null || port.idx < 0) {
                return;
            }

            auto snapIt = m_snapshotCache.find(port.simId);
            if (snapIt == m_snapshotCache.end()) {
                return;
            }

            const auto &vec = port.dir == PortDirection::input
                                  ? snapIt->second.inputs
                                  : snapIt->second.outputs;
            if (static_cast<size_t>(port.idx) >= vec.size()) {
                return;
            }

            const auto &freshState = vec[static_cast<size_t>(port.idx)];
            if (auto *cache = reg.try_get<ECS::Comps::PortStateCache>(ent)) {
                if (!samePortState(cache->state, freshState)) {
                    cache->state = freshState;
                }
                cache->revision = m_lastRevision;
            } else {
                reg.emplace<ECS::Comps::PortStateCache>(
                    ent, freshState, m_lastRevision);
            }
        });

        syncProbes(reg, sceneState);
        return true;
    }

    void SimSyncSystem::sampleProbeFromSim(ISceneState &sceneState,
                                           entt::entity probeEnt,
                                           SimulationEngine &sim) {
        auto &reg = sceneState.getRegistry();
        if (probeEnt == entt::null || !reg.valid(probeEnt)) {
            return;
        }
        const auto *probe = reg.try_get<ECS::Comps::PortProbe>(probeEnt);
        if (!probe || probe->probedPortId == UUID::null) {
            return;
        }
        const entt::entity portEnt = sceneState.findEntity(probe->probedPortId);
        if (portEnt == entt::null || !reg.valid(portEnt)) {
            return;
        }
        const auto *port = reg.try_get<ECS::Comps::Port>(portEnt);
        if (!port || port->simId == UUID::null || port->idx < 0) {
            return;
        }

        const auto freshState =
            sim.getPortState(Connections::makePortRef(*port));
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
            !samePortState(hist.samples.back().state, freshState)) {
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

    void SimSyncSystem::clearProbeHistory(ISceneState &sceneState,
                                          const UUID &probeId) {
        if (probeId == UUID::null) {
            return;
        }
        auto &reg = sceneState.getRegistry();
        const entt::entity probeEnt = sceneState.findEntity(probeId);
        if (probeEnt == entt::null || !reg.valid(probeEnt)) {
            return;
        }
        if (auto *hist =
                reg.try_get<ECS::Comps::PortProbeHistory>(probeEnt)) {
            hist->samples.clear();
        }
    }

    void SimSyncSystem::enqueuePortCountChange(PortCountChangeEvent evt) {
        if (evt.compId == UUID::null) {
            return;
        }
        std::lock_guard lk(m_eventsMutex);
        m_pendingPortEvents.push_back(evt);
    }

    void SimSyncSystem::drainPortCountChanges(
        std::vector<PortCountChangeEvent> &out) {
        std::lock_guard lk(m_eventsMutex);
        if (m_pendingPortEvents.empty()) {
            return;
        }
        out.insert(out.end(),
                   m_pendingPortEvents.begin(),
                   m_pendingPortEvents.end());
        m_pendingPortEvents.clear();
    }
} // namespace Bess::Core::Canvas::ECS::Systems
