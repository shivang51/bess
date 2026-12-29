#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/node_ui_registry.h"
#include "bess_core/scene/scene_clipboard.h"
#include "bess_core/scene/schematic_symbol_registry.h"
#include "common/logger.h"

#include <atomic>
#include <cctype>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas {
    namespace {
        std::atomic<bool> g_extRegistryAlive{false};
    }

    std::string normalizeRegistryKey(std::string_view key) {
        size_t start = 0;
        while (start < key.size() &&
               std::isspace(static_cast<unsigned char>(key[start]))) {
            ++start;
        }
        size_t end = key.size();
        while (end > start &&
               std::isspace(static_cast<unsigned char>(key[end - 1]))) {
            --end;
        }

        std::string out;
        out.reserve(end - start);
        for (size_t i = start; i < end; ++i) {
            out.push_back(static_cast<char>(
                std::tolower(static_cast<unsigned char>(key[i]))));
        }
        return out;
    }

    void clearPluginSceneRegistries(const std::string &ownerPlugin) {
        if (SceneClipboard::isAlive()) {
            SceneClipboard::instance().clear();
        }
        if (ownerPlugin.empty()) {
            if (NodeUIRegistry::isAlive()) {
                NodeUIRegistry::instance().clearPluginProviders();
            }
            if (ComponentExtensionRegistry::isAlive()) {
                ComponentExtensionRegistry::instance().clearPluginExtensions();
            }
            if (SchematicSymbolRegistry::isAlive()) {
                SchematicSymbolRegistry::instance().clearPluginSymbols();
            }
            return;
        }

        if (NodeUIRegistry::isAlive()) {
            NodeUIRegistry::instance().unregisterByOwner(ownerPlugin);
        }
        if (ComponentExtensionRegistry::isAlive()) {
            ComponentExtensionRegistry::instance().unregisterByOwner(
                ownerPlugin);
        }
        if (SchematicSymbolRegistry::isAlive()) {
            SchematicSymbolRegistry::instance().unregisterByOwner(ownerPlugin);
        }
    }

    ComponentExtensionRegistry::ComponentExtensionRegistry() {
        g_extRegistryAlive.store(true, std::memory_order_release);
    }

    ComponentExtensionRegistry::~ComponentExtensionRegistry() {
        g_extRegistryAlive.store(false, std::memory_order_release);
    }

    bool ComponentExtensionRegistry::isAlive() noexcept {
        return g_extRegistryAlive.load(std::memory_order_acquire);
    }

    ComponentExtensionRegistry &ComponentExtensionRegistry::instance() {
        static ComponentExtensionRegistry inst;
        return inst;
    }

    bool ComponentExtensionRegistry::registerExtension(ComponentExtension ext) {
        const std::string norm = normalizeRegistryKey(ext.compDefName);
        if (norm.empty()) {
            BESS_WARN("ComponentExtensionRegistry: empty compDefName ignored");
            return false;
        }
        if (ext.id.empty()) {
            ext.id = "comp_ext." + ext.compDefName;
        }

        auto entry =
            std::make_shared<const ComponentExtension>(std::move(ext));
        std::vector<std::function<void()>> cleanups;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (const auto existing = m_extensions.find(norm);
                existing != m_extensions.end()) {
                if (existing->second && existing->second->onCleanup) {
                    cleanups.push_back(existing->second->onCleanup);
                }
                m_extensions.erase(existing);
            }

            for (auto it = m_extensions.begin(); it != m_extensions.end();) {
                if (it->second && it->second->id == entry->id) {
                    if (it->second->onCleanup) {
                        cleanups.push_back(it->second->onCleanup);
                    }
                    m_extensions.erase(it++);
                } else {
                    ++it;
                }
            }

            m_extensions[norm] = std::move(entry);
            m_version.fetch_add(1, std::memory_order_release);
        }

        for (auto &fn : cleanups) {
            if (fn) {
                fn();
            }
        }
        return true;
    }

    bool ComponentExtensionRegistry::unregisterExtension(
        const std::string &compDefNameOrId) {
        if (compDefNameOrId.empty()) {
            return false;
        }

        std::function<void()> cleanup;
        bool removed = false;
        const std::string norm = normalizeRegistryKey(compDefNameOrId);

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (const auto it = m_extensions.find(norm);
                it != m_extensions.end()) {
                if (it->second && it->second->onCleanup) {
                    cleanup = it->second->onCleanup;
                }
                m_extensions.erase(it);
                m_version.fetch_add(1, std::memory_order_release);
                removed = true;
            } else {
                for (auto it2 = m_extensions.begin();
                     it2 != m_extensions.end();
                     ++it2) {
                    if (it2->second && it2->second->id == compDefNameOrId) {
                        if (it2->second->onCleanup) {
                            cleanup = it2->second->onCleanup;
                        }
                        m_extensions.erase(it2);
                        m_version.fetch_add(1, std::memory_order_release);
                        removed = true;
                        break;
                    }
                }
            }
        }

        if (cleanup) {
            cleanup();
        }
        return removed;
    }

    void ComponentExtensionRegistry::unregisterByOwner(
        const std::string &ownerPlugin) {
        if (ownerPlugin.empty()) {
            return;
        }

        std::vector<std::function<void()>> cleanups;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            bool removed = false;
            for (auto it = m_extensions.begin(); it != m_extensions.end();) {
                if (it->second && it->second->ownerPlugin == ownerPlugin) {
                    if (it->second->onCleanup) {
                        cleanups.push_back(it->second->onCleanup);
                    }
                    m_extensions.erase(it++);
                    removed = true;
                } else {
                    ++it;
                }
            }

            if (removed) {
                m_version.fetch_add(1, std::memory_order_release);
            }
        }

        for (auto &fn : cleanups) {
            if (fn) {
                fn();
            }
        }
    }

    void ComponentExtensionRegistry::clearPluginExtensions() {
        std::vector<std::function<void()>> cleanups;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            bool removed = false;
            for (auto it = m_extensions.begin(); it != m_extensions.end();) {
                if (it->second && !it->second->ownerPlugin.empty()) {
                    if (it->second->onCleanup) {
                        cleanups.push_back(it->second->onCleanup);
                    }
                    m_extensions.erase(it++);
                    removed = true;
                } else {
                    ++it;
                }
            }

            if (removed) {
                m_version.fetch_add(1, std::memory_order_release);
            }
        }

        for (auto &fn : cleanups) {
            if (fn) {
                fn();
            }
        }
    }

    std::shared_ptr<const ComponentExtension>
    ComponentExtensionRegistry::findForCompDef(
        std::string_view compDefName) const {
        const std::string norm = normalizeRegistryKey(compDefName);
        if (norm.empty()) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_extensions.find(norm);
        return it != m_extensions.end() ? it->second : nullptr;
    }
} // namespace Bess::Core::Canvas
