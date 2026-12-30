#include "sim_driver/sim_driver.h"
#include <format>
#include <memory>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <string>
#include <vector>

namespace py = pybind11;

class Plugin {
  public:
    using CompDefPtr = std::shared_ptr<Bess::SimEngine::Drivers::CompDef>;
    using CompVec = std::vector<CompDefPtr>;

    Plugin() = default;

    CompVec on_comp_catalog_load() {
        PYBIND11_OVERRIDE_PURE(CompVec, Plugin, on_comp_catalog_load);
    }

    std::string get_name() const {
        return name;
    }

    void set_name(const std::string &new_name) {
        name = new_name;
    }

    std::string get_version() const {
        return version;
    }

    void set_version(const std::string &new_version) {
        version = new_version;
    }

    void on_register() {
    }

    void draw_ui() {
    }

  private:
    std::string name;
    std::string version;
};

void bind_plugin(py::module &m) {
    py::class_<Plugin>(m, "Plugin")
        .def(py::init<>())
        .def("on_comp_catalog_load", &Plugin::on_comp_catalog_load)
        .def("on_register", &Plugin::on_register)
        .def("cleanup",
             [](Plugin &self) {
                 py::print(std::format("Cleaning plugin: {} v{}",
                                       self.get_name(),
                                       self.get_version()));
             })
        .def("draw_ui", &Plugin::draw_ui)
        .def_property("name", &Plugin::get_name, &Plugin::set_name)
        .def_property("version", &Plugin::get_version, &Plugin::set_version);
}
