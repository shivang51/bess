#include "plugin_handle.h"
#include "common/logger.h"
#include "sim_driver/sim_driver.h"
#include <memory>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

namespace py = pybind11;

namespace Bess::Plugins {

    PluginHandle::PluginHandle(const pybind11::object &pluginObj)
        : m_pluginObj(pluginObj) {

        if (py::hasattr(pluginObj, "name")) {
            m_pluginName = pluginObj.attr("name").cast<std::string>();
        } else {
            BESS_WARN("Plugin object does not have 'name' attribute, using "
                      "default name");
            m_pluginName = "Unknown";
        }

        if (py::hasattr(pluginObj, "version")) {
            m_pluginVersion = pluginObj.attr("version").cast<std::string>();
        } else {
            BESS_WARN("Plugin object does not have 'version' attribute, using "
                      "default version");
            m_pluginVersion = "Unknown";
        }
    }

    PluginHandle::~PluginHandle() {
        if (!m_pluginObj.ptr()) {
            return;
        }

        const bool pythonAlive = []() noexcept {
            if (!Py_IsInitialized()) {
                return false;
            }
#if PY_VERSION_HEX >= 0x030D0000
            if (Py_IsFinalizing()) {
                return false;
            }
#elif PY_VERSION_HEX >= 0x03070000
            if (_Py_IsFinalizing()) {
                return false;
            }
#endif
            return true;
        }();

        if (!pythonAlive) {
            m_pluginObj.release();
            return;
        }

        py::gil_scoped_acquire gil;
        m_pluginObj = py::object();
    }

    std::vector<std::shared_ptr<SimEngine::Drivers::CompDef>>
    PluginHandle::onCompCatalogLoad() const {
        std::vector<std::shared_ptr<SimEngine::Drivers::CompDef>> components;

        py::gil_scoped_acquire gil;
        try {
            if (py::hasattr(m_pluginObj, "on_comp_catalog_load")) {
                py::object compList =
                    m_pluginObj.attr("on_comp_catalog_load")();

                for (py::handle item : compList) {
                    auto d = item.cast<
                        std::shared_ptr<SimEngine::Drivers::CompDef>>();
                    components.emplace_back(std::move(d));
                }
            }
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Plugin '{}' on_comp_catalog_load failed: {}",
                       m_pluginName,
                       e.what());
        }

        return components;
    }

    const pybind11::object &PluginHandle::getPluginObject() const {
        return m_pluginObj;
    }

    void PluginHandle::onRegister() {
        py::gil_scoped_acquire gil;
        try {
            if (py::hasattr(m_pluginObj, "on_register")) {
                m_pluginObj.attr("on_register")();
            }
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Plugin '{}' on_register failed: {}",
                       m_pluginName,
                       e.what());
        }
    }

    void PluginHandle::cleanup() {
        py::gil_scoped_acquire gil;
        try {
            if (py::hasattr(m_pluginObj, "cleanup")) {
                m_pluginObj.attr("cleanup")();
            }
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Plugin '{}' cleanup failed: {}",
                       m_pluginName,
                       e.what());
        }
    }

    void PluginHandle::drawUI() {
        py::gil_scoped_acquire gil;
        try {
            if (py::hasattr(m_pluginObj, "draw_ui")) {
                m_pluginObj.attr("draw_ui")();
            }
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Plugin '{}' draw_ui failed: {}",
                       m_pluginName,
                       e.what());
        }
    }
} // namespace Bess::Plugins
