#pragma once

#include "common/bess_api.h"
#include "common/class_helpers.h"
#include <memory>
#include <pybind11/pybind11.h>
#include <string>
#include <vector>

namespace Bess::SimEngine::Drivers {
    class CompDef;
}

namespace Bess::Plugins {
    class BESS_API PluginHandle {
      public:
        PluginHandle() = default;
        PluginHandle(const pybind11::object &pluginObj);
        ~PluginHandle();

        const pybind11::object &getPluginObject() const;

        std::vector<std::shared_ptr<SimEngine::Drivers::CompDef>>
        onCompCatalogLoad() const;

        void onRegister();

        void cleanup();

        void drawUI();

        MAKE_GETTER(std::string, Name, m_pluginName)
        MAKE_GETTER(std::string, Version, m_pluginVersion)

      private:
        pybind11::object m_pluginObj;
        std::string m_pluginName;
        std::string m_pluginVersion;
    };
} // namespace Bess::Plugins
