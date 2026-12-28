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
            clearScenes();
        }

        void
        registerScene(const std::shared_ptr<Core::Canvas::ISceneBase> &scene) {
            if (!scene) {
                return;
            }
            std::scoped_lock lock(m_scenesMutex);
            const UUID id = scene->getSceneId();
            if (!m_sceneMap.contains(id)) {
                m_scenes.push_back(scene);
            } else {
                for (auto &existing : m_scenes) {
                    if (existing && existing->getSceneId() == id) {
                        existing = scene;
                        break;
                    }
                }
            }
            m_sceneMap[id] = scene;
            if (m_rootSceneId == UUID::null) {
                m_rootSceneId = id;
            }
        }

        std::vector<std::shared_ptr<Core::Canvas::ISceneBase>>
        getScenes() const {
            std::scoped_lock lock(m_scenesMutex);
            return m_scenes;
        }

        size_t getSceneCount() const {
            std::scoped_lock lock(m_scenesMutex);
            return m_scenes.size();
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

        UUID getRootSceneId() const {
            std::scoped_lock lock(m_scenesMutex);
            return m_rootSceneId;
        }

        void setRootSceneId(const UUID &id) {
            std::scoped_lock lock(m_scenesMutex);
            m_rootSceneId = id;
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

        void clearScenes() {
            std::vector<std::shared_ptr<Core::Canvas::ISceneBase>> oldScenes;
            {
                std::scoped_lock lock(m_scenesMutex);
                oldScenes = std::move(m_scenes);
                m_scenes.clear();
                m_sceneMap.clear();
                m_activeSceneId = UUID::null;
                m_rootSceneId = UUID::null;
            }
            for (const auto &scene : oldScenes) {
                if (scene) {
                    scene->destroy();
                }
            }
        }

      private:
        std::vector<std::shared_ptr<Core::Canvas::ISceneBase>> m_scenes;
        HashMap<UUID, std::shared_ptr<Core::Canvas::ISceneBase>> m_sceneMap;
        UUID m_rootSceneId = UUID::null;
        UUID m_activeSceneId = UUID::null;

        mutable std::mutex m_scenesMutex;
    };
} // namespace Bess::Core
