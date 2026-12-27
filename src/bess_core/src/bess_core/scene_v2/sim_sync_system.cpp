#include "bess_core/scene_v2/entt_systems.h"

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
    } // namespace

    bool SimSyncSystem::sync(entt::registry &reg, const SimulationEngine &sim) {
        const uint64_t currentRev = sim.getLiveRevision();
        if (!m_forceSync && currentRev == m_lastRevision) {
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

        return true;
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
