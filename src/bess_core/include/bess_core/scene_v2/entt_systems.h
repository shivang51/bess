#pragma once

#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "entt/entt.hpp"
#include "simulation_engine.h"

#include <mutex>
#include <unordered_map>
#include <vector>

namespace Bess::Core::Canvas::ECS::Systems {

    class BESS_API ISystem {
      public:
        ISystem() = default;
        virtual ~ISystem() = default;

        virtual void
        attachToScene(const std::shared_ptr<ISceneBase> &scene) = 0;

        virtual void
        detachFromScene(const std::shared_ptr<ISceneBase> &scene) = 0;
    };

    class BESS_API AnimationSystem : ISystem {
      public:
        AnimationSystem() = default;
        ~AnimationSystem() override = default;

        void onHoverEnter(entt::registry &reg, entt::entity entity) {
            auto anim = reg.try_get<ECS::Comps::Animations>(entity);

            if (anim) {
                anim->playAndStopOthers(m_sceneId, "OnHoverEnter");
            }
        }

        void onHoverLeave(entt::registry &reg, entt::entity entity) {
            auto anim = reg.try_get<ECS::Comps::Animations>(entity);

            if (anim) {
                anim->playAndStopOthers(m_sceneId, "OnHoverLeave");
            }
        }

        void attachToScene(const std::shared_ptr<ISceneBase> &scene) override {
            m_sceneId = scene->getSceneId();
            const auto &sceneState = scene->getSceneState();

            if (!sceneState) {
                BESS_ERROR("Scene state is null for AnimationSystem");
                return;
            }

            auto &reg = sceneState->getRegistry();

            reg.on_construct<Canvas::ECS::Comps::EntityHovered>()
                .connect<&AnimationSystem::onHoverEnter>(this);

            reg.on_destroy<Canvas::ECS::Comps::EntityHovered>()
                .connect<&AnimationSystem::onHoverLeave>(this);
        }

        void
        detachFromScene(const std::shared_ptr<ISceneBase> &scene) override {
            const auto &sceneState = scene->getSceneState();

            if (!sceneState) {
                BESS_ERROR("Scene state is null for AnimationSystem");
                return;
            }

            auto &reg = sceneState->getRegistry();

            reg.on_construct<Canvas::ECS::Comps::EntityHovered>()
                .disconnect<&AnimationSystem::onHoverEnter>(this);

            reg.on_destroy<Canvas::ECS::Comps::EntityHovered>()
                .disconnect<&AnimationSystem::onHoverLeave>(this);
        }

      private:
        UUID m_sceneId;
    };

    struct BESS_API PortCountChangeEvent {
        UUID compId = UUID::null;
        ::Bess::SimEngine::PortDirection dir =
            ::Bess::SimEngine::PortDirection::none;
        ::Bess::SimEngine::SignalKind kind = ::Bess::SimEngine::SignalKind::none;
        int newCount = 0;
    };

    // Bridges SimulationEngine live state and structural events into Scene V2
    // on the main thread. Skips locking entirely when live revision is unchanged.
    class BESS_API SimSyncSystem {
      public:
        SimSyncSystem() = default;

        // Returns true if the registry cache was refreshed from SimulationEngine.
        bool sync(entt::registry &reg,
                  const ::Bess::SimEngine::SimulationEngine &sim);

        // Forces the next sync() call to pull fresh snapshots even if revision
        // has not changed (e.g., after switching or loading a scene).
        void invalidate() noexcept {
            m_forceSync = true;
        }

        // Thread-safe queue for driver callbacks so background threads never
        // mutate entt::registry directly.
        void enqueuePortCountChange(PortCountChangeEvent evt);
        void drainPortCountChanges(std::vector<PortCountChangeEvent> &out);

        [[nodiscard]] uint64_t getLastSyncedRevision() const noexcept {
            return m_lastRevision;
        }

        void reset() {
            m_lastRevision = 0;
            m_forceSync = true;
            m_scratchIds.clear();
            m_snapshotCache.clear();
            std::lock_guard lk(m_eventsMutex);
            m_pendingPortEvents.clear();
        }

      private:
        uint64_t m_lastRevision = 0;
        bool m_forceSync = true;
        std::vector<UUID> m_scratchIds;
        std::unordered_map<
            UUID,
            ::Bess::SimEngine::SimulationEngine::ComponentPortSnapshot>
            m_snapshotCache;

        std::mutex m_eventsMutex;
        std::vector<PortCountChangeEvent> m_pendingPortEvents;
    };
} // namespace Bess::Core::Canvas::ECS::Systems
