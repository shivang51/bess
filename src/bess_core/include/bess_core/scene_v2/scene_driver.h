#pragma once

#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"

namespace Bess::Core {
    namespace SimEngine {
        class SimulationEngine;
    }

    class BESS_API SceneDriverV2 : public ISubSystem {
      public:
        SceneDriverV2() = default;
        ~SceneDriverV2() override = default;

        void onInit() override {
        }

        void onDestroy() override {
        }

        void
        registerScene(const std::shared_ptr<Core::Canvas::ISceneBase> &scene) {
            std::scoped_lock lock(m_scenesMutex);
            m_scenes.push_back(scene);
            m_sceneMap[scene->getSceneId()] = scene;
        }

        std::shared_ptr<Core::Canvas::ISceneBase>
        getSceneWithId(const UUID &id) const {
            std::scoped_lock lock(m_scenesMutex);
            auto it = m_sceneMap.find(id);
            if (it != m_sceneMap.end()) {
                return it->second;
            }
            return nullptr;
        }

        UUID getActiveSceneId() const {
            std::scoped_lock lock(m_scenesMutex);
            return m_activeSceneId;
        }

        std::shared_ptr<Core::Canvas::ISceneBase> getActiveScene() const {
            std::scoped_lock lock(m_scenesMutex);
            auto it = m_sceneMap.find(m_activeSceneId);
            if (it != m_sceneMap.end()) {
                return it->second;
            }
            return nullptr;
        }

        void setActiveSceneId(const UUID &id) {
            std::scoped_lock lock(m_scenesMutex);
            m_activeSceneId = id;
        }

      private:
        std::vector<std::shared_ptr<Core::Canvas::ISceneBase>> m_scenes;
        HashMap<UUID, std::shared_ptr<Core::Canvas::ISceneBase>> m_sceneMap;
        UUID m_activeSceneId = UUID::null;

        mutable std::mutex m_scenesMutex;
    };
} // namespace Bess::Core
