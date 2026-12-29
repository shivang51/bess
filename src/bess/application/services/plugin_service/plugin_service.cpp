#include "plugin_service.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/scene_driver.h"
#include "common/logger.h"
#include "component_catalog.h"
#include "plugin_manager.h"

namespace Bess::Svc {
    void PluginService::onInit() {
        m_initialized = true;
        BESS_DEBUG("Plugin Service Initialized");
    }

    void PluginService::onPreInit() {
        auto &pluginManager = Plugins::PluginManager::getInstance();
        pluginManager.addUnloadHook(
            "scene_registries", [](const std::string &pluginName) {
                Core::Canvas::clearPluginSceneRegistries(pluginName);
            });
        pluginManager.addUnloadHook(
            "scene_caches", [](const std::string & /*pluginName*/) {
                auto &appCtx = GAppContext::getInstance();
                if (!appCtx.hasSubSystem<ProjectSession>()) {
                    return;
                }
                auto session = appCtx.getSubSystem<ProjectSession>();
                if (!session || !session->hasSubSystem<Core::SceneDriver>()) {
                    return;
                }
                for (const auto &scene : session->scenes().getScenes()) {
                    if (scene) {
                        scene->invalidateExtensionCaches();
                    }
                }
            });
        pluginManager.addUnloadHook(
            "component_catalog", [](const std::string &pluginName) {
                if (!SimEngine::ComponentCatalog::isAlive()) {
                    return;
                }
                if (pluginName.empty()) {
                    SimEngine::ComponentCatalog::instance().destroy();
                } else {
                    SimEngine::ComponentCatalog::instance().unregisterByOwner(
                        pluginName);
                }
            });
        pluginManager.addReloadHook(
            "component_catalog",
            [](const std::string &pluginName,
               const std::shared_ptr<Plugins::PluginHandle> &plugin) {
                if (!plugin || !SimEngine::ComponentCatalog::isAlive()) {
                    return;
                }
                auto &catalog = SimEngine::ComponentCatalog::instance();
                const auto comps = plugin->onCompCatalogLoad();
                for (const auto &comp : comps) {
                    catalog.registerComponent(comp, pluginName);
                }
            });
        pluginManager.loadPluginsFromDirectory("plugins");
    }

    void PluginService::onDestroy() {
        if (!m_initialized) {
            return;
        }
        // Only unload plugins here while remaining subsystems tear down;
        // Application::shutdown finalizes the Python interpreter last.
        if (Plugins::PluginManager::isInitialized) {
            Plugins::PluginManager::getInstance().unloadAllPlugins();
        }
        m_initialized = false;
        BESS_DEBUG("Plugin Service Destroyed");
    }

    const std::unordered_map<std::string,
                             std::shared_ptr<Plugins::PluginHandle>> &
    PluginService::getPlugins() {
        const auto &pluginManager = Plugins::PluginManager::getInstance();
        return pluginManager.getLoadedPluginsRef();
    }
} // namespace Bess::Svc
