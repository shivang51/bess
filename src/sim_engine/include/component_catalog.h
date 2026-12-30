#pragma once

#include "common/bess_api.h"
#include "sim_driver/sim_driver.h"
#include <memory>

namespace Bess::SimEngine {

    class BESS_API ComponentCatalog {
      public:
        void destroy();

        static ComponentCatalog &instance();
        static bool isAlive() noexcept;

        // Register a new component definition.
        // Replaces an existing entry only when owned by the same plugin
        // (e.g. during plugin hot-reload); otherwise ignores duplicates.
        void registerComponent(const std::shared_ptr<Drivers::CompDef> &def,
                               const std::string &ownerPlugin = "");

        // Removes all definitions owned by the given plugin name.
        void unregisterByOwner(const std::string &ownerPlugin);

        // Get the full list of registered components.
        const std::vector<std::shared_ptr<Drivers::CompDef>> &
        getComponents() const;

        // Get the full list of registered components as tree format, grouped
        // based on the category.
        typedef std::unordered_map<
            std::string,
            std::vector<std::shared_ptr<Drivers::CompDef>>>
            ComponentTree;
        std::shared_ptr<ComponentTree> getComponentsTree();

        template <typename TCompDef>
        std::shared_ptr<TCompDef>
        getComponentDefinition(const std::string &name) const {
            if (m_compNameMap.contains(name)) {
                return std::dynamic_pointer_cast<TCompDef>(
                    m_compNameMap.at(name));
            }
            return nullptr;
        }

        // Look up a component definition by its hash.
        std::shared_ptr<Drivers::CompDef>
        getComponentDefinition(const std::string &name) const;

        std::shared_ptr<Drivers::CompDef>
        getComponentDefinitionCopy(const std::string &name);

        std::shared_ptr<Drivers::CompDef>
        findDefByName(const std::string &name) const;

        bool isRegistered(const std::string &name) const;

      private:
        ComponentCatalog();
        ~ComponentCatalog();
        std::vector<std::shared_ptr<Drivers::CompDef>> m_components;
        std::shared_ptr<ComponentTree> m_componentTree = nullptr;
        std::unordered_map<std::string, std::shared_ptr<Drivers::CompDef>>
            m_compNameMap;
        std::unordered_map<std::string, std::string> m_compOwnerMap;
    };
} // namespace Bess::SimEngine
