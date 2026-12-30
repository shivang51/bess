#pragma once

#include "bess_core/scene/scene_base.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace Bess::Core {
    namespace SimEngine {
        class SimulationEngine;
    }

    class BESS_API SceneDriver : public ISubSystem {
      public:
        SceneDriver() = default;
        ~SceneDriver() override = default;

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

        bool getIsPaused() const {
            return m_isPaused.load(std::memory_order_relaxed);
        }

        void setIsPaused(bool paused) {
            m_isPaused.store(paused, std::memory_order_relaxed);
        }

        std::shared_ptr<Core::Canvas::ISceneBase>
        getSceneForModule(const UUID &moduleEntityId) const {
            if (moduleEntityId == UUID::null) {
                return nullptr;
            }
            std::scoped_lock lock(m_scenesMutex);
            for (const auto &scene : m_scenes) {
                if (scene && scene->getModuleEntityId() == moduleEntityId) {
                    return scene;
                }
            }
            return nullptr;
        }

        // Walks parentSceneId links back to root, returning [root, ...,
        // sceneId].
        std::vector<UUID> getScenePathToRoot(const UUID &sceneId) const {
            std::scoped_lock lock(m_scenesMutex);
            std::vector<UUID> path;
            UUID cur = sceneId;
            OrderedSet<UUID> visited;
            while (cur != UUID::null && !visited.contains(cur)) {
                auto it = m_sceneMap.find(cur);
                if (it == m_sceneMap.end() || !it->second) {
                    break;
                }
                visited.insert(cur);
                path.push_back(cur);
                cur = it->second->getParentSceneId();
            }
            std::ranges::reverse(path);
            return path;
        }

        void removeScene(const UUID &id, bool destroyScene = true) {
            std::shared_ptr<Core::Canvas::ISceneBase> removed;
            {
                std::scoped_lock lock(m_scenesMutex);
                auto it = m_sceneMap.find(id);
                if (it == m_sceneMap.end()) {
                    return;
                }
                removed = it->second;
                m_sceneMap.erase(it);
                std::erase_if(m_scenes, [&](const auto &s) {
                    return !s || s->getSceneId() == id;
                });

                if (m_rootSceneId == id) {
                    m_rootSceneId = m_scenes.empty()
                                        ? UUID::null
                                        : m_scenes.front()->getSceneId();
                }
                if (m_activeSceneId == id) {
                    const UUID parentId =
                        removed ? removed->getParentSceneId() : UUID::null;
                    if (parentId != UUID::null &&
                        m_sceneMap.contains(parentId)) {
                        m_activeSceneId = parentId;
                    } else if (m_rootSceneId != UUID::null &&
                               m_sceneMap.contains(m_rootSceneId)) {
                        m_activeSceneId = m_rootSceneId;
                    } else {
                        m_activeSceneId = m_scenes.empty()
                                              ? UUID::null
                                              : m_scenes.front()->getSceneId();
                    }
                }
            }
            if (destroyScene && removed) {
                removed->destroy();
            }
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
        std::atomic<bool> m_isPaused{false};

        mutable std::mutex m_scenesMutex;
    };
} // namespace Bess::Core
