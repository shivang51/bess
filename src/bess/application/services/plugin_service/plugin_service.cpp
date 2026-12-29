#include "plugin_service.h"
#include "bess_core/scene/component_extension_registry.h"
#include "common/logger.h"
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
        pluginManager.loadPluginsFromDirectory("plugins");
    }

    void PluginService::onDestroy() {
        if (!m_initialized) {
            return;
        }
        auto &pluginManager = Plugins::PluginManager::getInstance();
        pluginManager.destroy();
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
