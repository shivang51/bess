#include "component_catalog.h"
#include "common/logger.h"
#include <algorithm>
#include <atomic>
#include <string>

namespace Bess::SimEngine {
    namespace {
        std::atomic<bool> g_componentCatalogAlive{false};
    }

    ComponentCatalog::ComponentCatalog() {
        g_componentCatalogAlive.store(true, std::memory_order_release);
    }

    ComponentCatalog::~ComponentCatalog() {
        g_componentCatalogAlive.store(false, std::memory_order_release);
    }

    bool ComponentCatalog::isAlive() noexcept {
        return g_componentCatalogAlive.load(std::memory_order_acquire);
    }

    ComponentCatalog &ComponentCatalog::instance() {
        static ComponentCatalog instance;
        return instance;
    }

    void ComponentCatalog::registerComponent(
        const std::shared_ptr<Drivers::CompDef> &def,
        const std::string &ownerPlugin) {
        if (!def) {
            return;
        }
        const std::string &name = def->getName();
        if (m_compNameMap.contains(name)) {
            const auto ownerIt = m_compOwnerMap.find(name);
            const bool samePluginOwner = !ownerPlugin.empty() &&
                                         ownerIt != m_compOwnerMap.end() &&
                                         ownerIt->second == ownerPlugin;
            if (!samePluginOwner) {
                return;
            }
            for (auto &existing : m_components) {
                if (existing && existing->getName() == name) {
                    existing = def;
                    break;
                }
            }
            m_compNameMap[name] = def;
            m_componentTree = nullptr;
            return;
        }

        m_components.emplace_back(def);
        m_compNameMap[name] = def;
        m_compOwnerMap[name] = ownerPlugin;
        m_componentTree = nullptr;
    }

    void ComponentCatalog::unregisterByOwner(const std::string &ownerPlugin) {
        if (ownerPlugin.empty()) {
            return;
        }
        bool removedAny = false;
        for (auto it = m_compOwnerMap.begin(); it != m_compOwnerMap.end();) {
            if (it->second == ownerPlugin) {
                m_compNameMap.erase(it->first);
                it = m_compOwnerMap.erase(it);
                removedAny = true;
            } else {
                ++it;
            }
        }
        if (!removedAny) {
            return;
        }
        std::erase_if(m_components, [&](const auto &def) {
            return !def || !m_compNameMap.contains(def->getName());
        });
        m_componentTree = nullptr;
    }

    const std::vector<std::shared_ptr<Drivers::CompDef>> &
    ComponentCatalog::getComponents() const {
        return m_components;
    }

    std::shared_ptr<ComponentCatalog::ComponentTree>
    ComponentCatalog::getComponentsTree() {
        if (m_componentTree != nullptr)
            return m_componentTree;

        m_componentTree = std::make_shared<ComponentTree>();

        for (const auto &comp : m_components) {
            m_componentTree->operator[](comp->getGroupName())
                .emplace_back(comp);
        }
        return m_componentTree;
    }

    std::shared_ptr<Drivers::CompDef>
    ComponentCatalog::getComponentDefinition(const std::string &name) const {
        if (m_compNameMap.contains(name)) {
            return m_compNameMap.at(name);
        }

        return nullptr;
    }

    std::shared_ptr<Drivers::CompDef>
    ComponentCatalog::getComponentDefinitionCopy(const std::string &name) {
        if (m_compNameMap.contains(name)) {
            return m_compNameMap.at(name)->clone();
        }

        BESS_ERROR("Component definition with name {} not found", name);
        throw std::runtime_error("Component definition not found");
    }

    bool ComponentCatalog::isRegistered(const std::string &name) const {
        return m_compNameMap.contains(name);
    }

    void ComponentCatalog::destroy() {
        m_compNameMap.clear();
        m_compOwnerMap.clear();
        m_componentTree = nullptr;
        m_components.clear();
    }

    std::shared_ptr<Drivers::CompDef>
    ComponentCatalog::findDefByName(const std::string &name) const {
        for (const auto &comp : m_components) {
            if (comp->getName() == name) {
                return comp;
            }
        }
        return nullptr;
    }
} // namespace Bess::SimEngine
