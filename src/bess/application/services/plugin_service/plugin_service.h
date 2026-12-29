#pragma once

#include "common/bess_api.h"

/// Responsible for managing plugins, including loading, unloading, and
/// providing access to plugin functionalities. Simulation DOES NOT use this, it
/// being an independent module handles plugins on its own.

#include "common/sub_system.h"
#include "plugin_handle.h"

#include <memory>
#include <string>
#include <unordered_map>

namespace Bess::Svc {

    class BESS_API PluginService : public ISubSystem {
      public:
        void onInit() override;
        void onPreInit() override;
        void onDestroy() override;

        MAKE_GETTER(bool, IsInitialized, m_initialized)

        const std::unordered_map<std::string,
                                 std::shared_ptr<Plugins::PluginHandle>> &
        getPlugins();

      private:
        bool m_initialized = false;
    };
} // namespace Bess::Svc
