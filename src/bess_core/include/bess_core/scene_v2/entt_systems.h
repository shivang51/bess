#pragma once

#include "bess_core/animator/animator.h"
#include "bess_core/g_app_context.h"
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
            auto *anim = reg.try_get<ECS::Comps::Animations>(entity);

            if (!anim && m_sceneState &&
                reg.all_of<ECS::Comps::SimEngineHandle,
                           ECS::Comps::Transform,
                           ECS::Comps::Id>(entity)) {
                const auto animator =
                    GAppContext::getInstance().getSubSystem<Core::Animator>();
                if (animator) {
                    const UUID entId = reg.get<ECS::Comps::Id>(entity).id;
                    const glm::vec2 baseScale =
                        reg.get<ECS::Comps::Transform>(entity).scale;
                    ISceneState *sceneState = m_sceneState;
                    auto resolveScale = [sceneState, entId]() -> glm::vec2 * {
                        if (!sceneState) {
                            return nullptr;
                        }
                        const entt::entity ent = sceneState->findEntity(entId);
                        auto &r = sceneState->getRegistry();
                        if (ent == entt::null || !r.valid(ent)) {
                            return nullptr;
                        }
                        auto *tf = r.try_get<ECS::Comps::Transform>(ent);
                        return tf ? &tf->scale : nullptr;
                    };

                    anim = &reg.emplace<ECS::Comps::Animations>(entity);
                    anim->animations[m_sceneId]["OnHoverEnter"].emplace_back(
                        animator->addVec(Core::AnimDesc<glm::vec2>{
                            .valPtr = resolveScale,
                            .start = baseScale,
                            .end = baseScale + glm::vec2(8.f),
                            .duration = TimeMs(200),
                            .startFromCurrent = true,
                        }));
                    anim->animations[m_sceneId]["OnHoverLeave"].emplace_back(
                        animator->addVec(Core::AnimDesc<glm::vec2>{
                            .valPtr = resolveScale,
                            .start = baseScale + glm::vec2(8.f),
                            .end = baseScale,
                            .duration = TimeMs(200),
                            .startFromCurrent = true,
                        }));
                }
            }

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

            m_sceneState = sceneState.get();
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
            m_sceneState = nullptr;
        }

      private:
        UUID m_sceneId;
        ISceneState *m_sceneState = nullptr;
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
                  const ::Bess::SimEngine::SimulationEngine &sim,
                  const ISceneState *sceneState = nullptr);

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
