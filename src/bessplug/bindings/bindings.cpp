#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

namespace py = pybind11;

void bind_common_bindings(py::module_ &m);
void bind_renderer_path(py::module_ &m);
void bind_sim_engine_types(py::module_ &m);
void bind_sim_functions(py::module_ &m);
void bind_sim_engine_driver(py::module_ &m);
void bind_verilog(py::module_ &m);
void bind_scene_schematic_diagram(py::module_ &m);
void bind_scene_component(py::module_ &m);
void bind_sim_scene_component(py::module_ &m);
void bind_scene_state(py::module_ &m);
void bind_renderer(py::module_ &m);
void bind_scene_common_binding(py::module_ &m);
void bind_scene_ui(py::module_ &m);
void bind_asset_manager(py::module_ &m);
void bind_ui_hook(py::module_ &m);
void bind_bess_ui(py::module_ &m);
void bind_plugin(py::module_ &m);
void bind_cmds(py::module_ &m);
void bind_sim_engine_core(py::module_ &m);
void bind_scene_widgets(py::module_ &m);
void bind_scene_v2(py::module_ &m);
void bind_icons(py::module_ &m);
void bind_api(py::module_ &m);

PYBIND11_MODULE(bessplug, m) {
    m.doc() = "BESS Python bindings";

    bind_api(m);
}

void bind_api(py::module_ &m) {
    auto mApi = m.def_submodule("api", "BESS API bindings");
    auto mCmds = m.def_submodule("cmds", "Bess Commands bindings");

    auto common = mApi.def_submodule("common", "Common bindings");
    auto simEngine =
        mApi.def_submodule("sim_engine", "Simulation engine bindings");
    auto simEngineDriver =
        simEngine.def_submodule("driver", "Simulation driver bindings");
    auto verilog = mApi.def_submodule("verilog", "Verilog bindings");
    auto simFn = simEngine.def_submodule(
        "sim_functions", "Simulation engine prebuilt simulation functions");
    auto scene = mApi.def_submodule("scene", "Scene bindings");
    auto sceneV2 = mApi.def_submodule("scene_v2", "Scene V2 plugin bindings");
    auto renderer = scene.def_submodule("renderer", "Scene Renderer bindings");
    auto assetMgr =
        mApi.def_submodule("asset_manager", "Asset Manager bindings");
    auto uiHook = mApi.def_submodule("ui_hook", "UI Hook bindings");
    auto bessUI = mApi.def_submodule("bess_ui", "Bess UI bindings");

    // IMPORTANT NOTE:
    // Correct order of bindings is important. So that types can be found during
    // stubs generation, please make sure changes are made meaningfully
    // and thought fully.

    // Common
    bind_common_bindings(common);

    // Sim Engine
    bind_sim_engine_types(simEngine);
    bind_sim_engine_driver(simEngineDriver);
    bind_verilog(verilog);
    bind_sim_functions(simFn);
    bind_sim_engine_core(simEngine);

    // Scene
    bind_scene_common_binding(scene);
    bind_renderer_path(renderer);
    bind_renderer(renderer);
    bind_scene_state(scene);
    bind_scene_component(scene);
    bind_scene_ui(scene);
    bind_scene_schematic_diagram(scene);
    bind_sim_scene_component(scene);
    bind_scene_widgets(scene);
    bind_scene_v2(sceneV2);

    // Asset Manager
    bind_asset_manager(assetMgr);

    // UI Hook
    bind_ui_hook(uiHook);
    bind_bess_ui(bessUI);

    // Commands
    bind_cmds(mCmds);

    // Icons
    bind_icons(mApi);

    bind_plugin(m);
}
