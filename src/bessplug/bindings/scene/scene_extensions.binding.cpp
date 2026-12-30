#include "../safe_py_callable.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/node_ui_registry.h"
#include "bess_core/scene/scene_ui/controls/button_comp.h"
#include "bess_core/scene/scene_ui/controls/checkbox_comp.h"
#include "bess_core/scene/scene_ui/controls/container_comp.h"
#include "bess_core/scene/scene_ui/controls/dropdown_comp.h"
#include "bess_core/scene/scene_ui/controls/label_comp.h"
#include "bess_core/scene/scene_ui/controls/scalar_input_comp.h"
#include "bess_core/scene/scene_ui/controls/slider_comp.h"
#include "bess_core/scene/scene_ui/controls/spacer_comp.h"
#include "bess_core/scene/scene_ui/controls/text_box_comp.h"
#include "bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
#include "bess_core/scene/scene_ui/ui_view.h"
#include "bess_core/scene/schematic_diagram.h"
#include "bess_core/scene/schematic_symbol_registry.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "plugin_manager.h"
#include "json/json.h"

#include <deque>
#include <memory>
#include <optional>
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace py = pybind11;

namespace {
    namespace UI = Bess::Canvas::UI;
    namespace CoreCanvas = Bess::Core::Canvas;
    namespace ECS = Bess::Core::Canvas::ECS;
    using Bess::PyBindings::invokeSafeVoid;
    using Bess::PyBindings::SafePyCallable;

    UI::CompConfig makeCompConfig(
        const std::optional<UI::UIElementStyle> &style,
        std::vector<std::shared_ptr<UI::UISceneComponent>> children = {}) {
        UI::CompConfig cfg;
        if (style.has_value()) {
            cfg.style = *style;
        }
        cfg.children = std::move(children);
        return cfg;
    }

    std::vector<Bess::SimEngine::PortState>
    collectEntityPortStates(const CoreCanvas::NodeUICtx &ctx,
                            Bess::SimEngine::PortDirection dir) {
        std::vector<Bess::SimEngine::PortState> states;
        if (!ctx.sceneState || ctx.entity == entt::null) {
            return states;
        }
        const auto &reg = ctx.sceneState->getRegistry();
        if (!reg.valid(ctx.entity)) {
            return states;
        }
        const auto ports = CoreCanvas::Slots::collectOrderedPorts(
            *ctx.sceneState, reg, ctx.entity, dir);
        states.reserve(ports.size());
        for (const entt::entity pEnt : ports) {
            if (const auto *cache =
                    reg.try_get<ECS::Comps::PortStateCache>(pEnt)) {
                states.push_back(cache->state);
            } else {
                states.emplace_back();
            }
        }
        return states;
    }

    // Transient Python wrapper over NodeUICtx valid during build/sync calls.
    struct PyNodeUICtx {
        const CoreCanvas::NodeUICtx *raw = nullptr;

        Bess::UUID entityId() const {
            return raw ? raw->entityId : Bess::UUID::null;
        }

        Bess::UUID simId() const {
            if (!raw || !raw->sceneState || raw->entity == entt::null) {
                return Bess::UUID::null;
            }
            const auto &reg = raw->sceneState->getRegistry();
            if (!reg.valid(raw->entity)) {
                return Bess::UUID::null;
            }
            if (const auto *h =
                    reg.try_get<ECS::Comps::SimEngineHandle>(raw->entity)) {
                return h->simId;
            }
            return Bess::UUID::null;
        }

        Bess::UUID sceneId() const {
            return raw ? raw->sceneId : Bess::UUID::null;
        }

        bool themeChanged() const {
            return raw && raw->themeChanged;
        }

        std::shared_ptr<Bess::SimEngine::Drivers::CompDef> compDef() const {
            if (!raw || !raw->sceneState || raw->entity == entt::null) {
                return nullptr;
            }
            const auto &reg = raw->sceneState->getRegistry();
            if (!reg.valid(raw->entity)) {
                return nullptr;
            }
            if (const auto *h =
                    reg.try_get<ECS::Comps::SimEngineHandle>(raw->entity)) {
                return h->def;
            }
            return nullptr;
        }

        UI::View uiView() const {
            if (!raw || !raw->uiHostState) {
                throw std::runtime_error(
                    "NodeUICtx.ui is unavailable outside UI build/sync");
            }
            return UI::View(*raw->uiHostState);
        }

        std::vector<Bess::SimEngine::PortState> getInputStates() const {
            if (!raw) {
                return {};
            }
            return collectEntityPortStates(
                *raw, Bess::SimEngine::PortDirection::input);
        }

        std::vector<Bess::SimEngine::PortState> getOutputStates() const {
            if (!raw) {
                return {};
            }
            return collectEntityPortStates(
                *raw, Bess::SimEngine::PortDirection::output);
        }

        void setInputState(int portIdx,
                           const Bess::SimEngine::PortState &state) const {
            if (!raw || !raw->sceneState) {
                return;
            }
            auto &appCtx = Bess::GAppContext::getInstance();
            auto actions = raw->actions;
            if (!actions && appCtx.hasSubSystem<
                                Bess::Core::ActionSystem::ActionSubSystem>()) {
                actions = appCtx.getSubSystem<
                    Bess::Core::ActionSystem::ActionSubSystem>();
            }
            if (!actions) {
                return;
            }
            auto session =
                raw->session
                    ? raw->session
                    : (appCtx.hasSubSystem<Bess::ProjectSession>()
                           ? appCtx.getSubSystem<Bess::ProjectSession>()
                           : nullptr);
            actions->executeAction(
                "sim.set_input_state",
                Bess::Core::ActionSystem::ActionExecCtx::forScene(
                    std::move(session), raw->sceneState, raw->sceneId),
                Bess::Core::ActionSystem::Actions::SetInputStatePayload{
                    .entityId = raw->entityId,
                    .portIdx = portIdx,
                    .state = state,
                });
        }

        std::shared_ptr<UI::UISceneComponent>
        getWidget(const Bess::UUID &uuid) const {
            if (!raw || !raw->uiHostState) {
                return nullptr;
            }
            return std::dynamic_pointer_cast<UI::UISceneComponent>(
                raw->uiHostState->getComponentByUuidSP(uuid));
        }

        std::shared_ptr<UI::UISceneComponent>
        findWidget(const UI::UISceneComponent *root,
                   const std::string &name) const {
            if (!raw || !raw->uiHostState || !root || name.empty()) {
                return nullptr;
            }
            if (root->getName() == name) {
                return std::dynamic_pointer_cast<UI::UISceneComponent>(
                    raw->uiHostState->getComponentByUuidSP(root->getUuid()));
            }

            std::deque<Bess::UUID> queue;
            std::unordered_set<Bess::UUID> visited;
            visited.insert(root->getUuid());
            for (const auto &childId : root->getChildComponents()) {
                if (visited.insert(childId).second) {
                    queue.push_back(childId);
                }
            }

            while (!queue.empty()) {
                const Bess::UUID currentId = queue.front();
                queue.pop_front();
                auto comp = std::dynamic_pointer_cast<UI::UISceneComponent>(
                    raw->uiHostState->getComponentByUuidSP(currentId));
                if (!comp) {
                    continue;
                }
                if (comp->getName() == name) {
                    return comp;
                }
                for (const auto &childId : comp->getChildComponents()) {
                    if (visited.insert(childId).second) {
                        queue.push_back(childId);
                    }
                }
            }
            return nullptr;
        }
    };

    void ensureUnloadHookRegistered() {
        if (!Bess::Plugins::PluginManager::isInitialized) {
            return;
        }
        Bess::Plugins::PluginManager::getInstance().addUnloadHook(
            "scene_registries", [](const std::string &pluginName) {
                CoreCanvas::clearPluginSceneRegistries(pluginName);
            });
    }
} // namespace

void bind_scene_extensions(py::module_ &m) {
    ensureUnloadHookRegistered();

    py::class_<UI::View>(m, "UIView")
        .def(
            "row",
            [](const UI::View &self,
               std::vector<std::shared_ptr<UI::UISceneComponent>> children,
               std::optional<UI::UIElementStyle> style) {
                return self.row(makeCompConfig(style, std::move(children)));
            },
            py::arg("children") =
                std::vector<std::shared_ptr<UI::UISceneComponent>>{},
            py::arg("style") = py::none())
        .def(
            "column",
            [](const UI::View &self,
               std::vector<std::shared_ptr<UI::UISceneComponent>> children,
               std::optional<UI::UIElementStyle> style) {
                return self.column(makeCompConfig(style, std::move(children)));
            },
            py::arg("children") =
                std::vector<std::shared_ptr<UI::UISceneComponent>>{},
            py::arg("style") = py::none())
        .def(
            "label",
            [](const UI::View &self,
               const std::string &text,
               std::optional<UI::UIElementStyle> style) {
                return self.label(text, makeCompConfig(style));
            },
            py::arg("text") = "",
            py::arg("style") = py::none())
        .def(
            "button",
            [](const UI::View &self,
               const std::string &label,
               py::object callback,
               std::optional<UI::UIElementStyle> style) {
                UI::UIButtonCallback cppCb = nullptr;
                if (!callback.is_none()) {
                    SafePyCallable safeCb(std::move(callback));
                    cppCb = [safeCb]() { invokeSafeVoid(safeCb, "button"); };
                }
                return self.button(label, cppCb, makeCompConfig(style));
            },
            py::arg("label") = "",
            py::arg("callback") = py::none(),
            py::arg("style") = py::none())
        .def(
            "text_box",
            [](const UI::View &self,
               const std::string &value,
               py::object changedCallback,
               std::optional<UI::UIElementStyle> style) {
                UI::UITextBoxCallback cppCb = nullptr;
                if (!changedCallback.is_none()) {
                    SafePyCallable safeCb(std::move(changedCallback));
                    cppCb = [safeCb](const std::string &val) {
                        invokeSafeVoid(safeCb, "text_box.changed", val);
                    };
                }
                return self.textBox(value, cppCb, makeCompConfig(style));
            },
            py::arg("value") = "",
            py::arg("changed_callback") = py::none(),
            py::arg("style") = py::none())
        .def(
            "slider",
            [](const UI::View &self,
               const std::string &label,
               float value,
               float minValue,
               float maxValue,
               py::object changedCallback,
               std::optional<UI::UIElementStyle> style) {
                UI::UISliderCallback cppCb = nullptr;
                if (!changedCallback.is_none()) {
                    SafePyCallable safeCb(std::move(changedCallback));
                    cppCb = [safeCb](float val) {
                        invokeSafeVoid(safeCb, "slider.changed", val);
                    };
                }
                return self.slider(label,
                                   value,
                                   minValue,
                                   maxValue,
                                   cppCb,
                                   makeCompConfig(style));
            },
            py::arg("label") = "",
            py::arg("value") = 0.f,
            py::arg("min_value") = 0.f,
            py::arg("max_value") = 1.f,
            py::arg("changed_callback") = py::none(),
            py::arg("style") = py::none())
        .def(
            "dropdown",
            [](const UI::View &self,
               const std::vector<UI::UIDropdownOption> &options,
               size_t selectedIndex,
               py::object changedCallback,
               std::optional<UI::UIElementStyle> style) {
                UI::UIDropdownCallback cppCb = nullptr;
                if (!changedCallback.is_none()) {
                    SafePyCallable safeCb(std::move(changedCallback));
                    cppCb = [safeCb](size_t idx,
                                     const UI::UIDropdownOption &opt) {
                        invokeSafeVoid(safeCb, "dropdown.changed", idx, opt);
                    };
                }
                return self.dropdown(
                    options, selectedIndex, cppCb, makeCompConfig(style));
            },
            py::arg("options") = std::vector<UI::UIDropdownOption>{},
            py::arg("selected_index") = 0,
            py::arg("changed_callback") = py::none(),
            py::arg("style") = py::none())
        .def(
            "toggle_btn",
            [](const UI::View &self,
               const std::string &label,
               py::object callback,
               bool toggled,
               std::optional<UI::UIElementStyle> style) {
                UI::ToggleBtnCallback cppCb = nullptr;
                if (!callback.is_none()) {
                    SafePyCallable safeCb(std::move(callback));
                    cppCb = [safeCb](bool val) {
                        invokeSafeVoid(safeCb, "toggle_btn.changed", val);
                    };
                }
                return self.toggleButton(
                    label, cppCb, toggled, makeCompConfig(style));
            },
            py::arg("label") = "",
            py::arg("callback") = py::none(),
            py::arg("toggled") = false,
            py::arg("style") = py::none())
        .def(
            "scalar_input",
            [](const UI::View &self,
               double value,
               py::object changedCallback,
               std::optional<UI::UIElementStyle> style) {
                UI::UIScalarInputCallback cppCb = nullptr;
                if (!changedCallback.is_none()) {
                    SafePyCallable safeCb(std::move(changedCallback));
                    cppCb = [safeCb](double val) {
                        invokeSafeVoid(safeCb, "scalar_input.changed", val);
                    };
                }
                return self.scalarInput(value, cppCb, makeCompConfig(style));
            },
            py::arg("value") = 0.0,
            py::arg("changed_callback") = py::none(),
            py::arg("style") = py::none())
        .def(
            "checkbox",
            [](const UI::View &self,
               const std::string &label,
               py::object callback,
               bool checked,
               std::optional<UI::UIElementStyle> style) {
                UI::UICheckboxCallback cppCb = nullptr;
                if (!callback.is_none()) {
                    SafePyCallable safeCb(std::move(callback));
                    cppCb = [safeCb](bool val) {
                        invokeSafeVoid(safeCb, "checkbox.changed", val);
                    };
                }
                return self.checkbox(
                    label, cppCb, checked, makeCompConfig(style));
            },
            py::arg("label") = "",
            py::arg("callback") = py::none(),
            py::arg("checked") = false,
            py::arg("style") = py::none())
        .def(
            "spacer",
            [](const UI::View &self, float grow) { return self.spacer(grow); },
            py::arg("grow") = 1.f)
        .def(
            "fixed_spacer",
            [](const UI::View &self, float size) {
                return self.fixedSpacer(size);
            },
            py::arg("size"));

    py::class_<PyNodeUICtx>(m, "NodeUICtx")
        .def_property_readonly("entity_id", &PyNodeUICtx::entityId)
        .def_property_readonly("sim_id", &PyNodeUICtx::simId)
        .def_property_readonly("scene_id", &PyNodeUICtx::sceneId)
        .def_property_readonly("theme_changed", &PyNodeUICtx::themeChanged)
        .def_property_readonly("comp_def", &PyNodeUICtx::compDef)
        .def_property_readonly("ui", &PyNodeUICtx::uiView)
        .def("get_input_states", &PyNodeUICtx::getInputStates)
        .def("get_output_states", &PyNodeUICtx::getOutputStates)
        .def("set_input_state",
             &PyNodeUICtx::setInputState,
             py::arg("port_idx"),
             py::arg("state"))
        .def("get_widget", &PyNodeUICtx::getWidget, py::arg("uuid"))
        .def("find_widget",
             &PyNodeUICtx::findWidget,
             py::arg("root"),
             py::arg("name"));

    py::class_<CoreCanvas::NodeDrawCtx>(m, "NodeDrawCtx")
        .def_readonly("entity_id", &CoreCanvas::NodeDrawCtx::entityId)
        .def_readonly("sim_id", &CoreCanvas::NodeDrawCtx::simId)
        .def_readonly("scene_id", &CoreCanvas::NodeDrawCtx::sceneId)
        .def_readonly("comp_def", &CoreCanvas::NodeDrawCtx::compDef)
        .def_readonly("renderer", &CoreCanvas::NodeDrawCtx::renderer)
        .def_readonly("position", &CoreCanvas::NodeDrawCtx::position)
        .def_readonly("scale", &CoreCanvas::NodeDrawCtx::scale)
        .def_readonly("body_center", &CoreCanvas::NodeDrawCtx::bodyCenter)
        .def_readonly("body_size", &CoreCanvas::NodeDrawCtx::bodySize)
        .def_readonly("content_z", &CoreCanvas::NodeDrawCtx::contentZ)
        .def_readonly("picking_id", &CoreCanvas::NodeDrawCtx::pickingId)
        .def_readonly("is_selected", &CoreCanvas::NodeDrawCtx::isSelected)
        .def_readonly("is_hovered", &CoreCanvas::NodeDrawCtx::isHovered)
        .def_readonly("input_states", &CoreCanvas::NodeDrawCtx::inputStates)
        .def_readonly("output_states", &CoreCanvas::NodeDrawCtx::outputStates);

    py::class_<CoreCanvas::NodePropertiesCtx>(m, "NodePropertiesCtx")
        .def_readonly("entity_id", &CoreCanvas::NodePropertiesCtx::entityId)
        .def_readonly("sim_id", &CoreCanvas::NodePropertiesCtx::simId)
        .def_readonly("scene_id", &CoreCanvas::NodePropertiesCtx::sceneId)
        .def_readonly("comp_def", &CoreCanvas::NodePropertiesCtx::compDef)
        .def_readonly("name", &CoreCanvas::NodePropertiesCtx::name)
        .def_readonly("input_states",
                      &CoreCanvas::NodePropertiesCtx::inputStates)
        .def_readonly("output_states",
                      &CoreCanvas::NodePropertiesCtx::outputStates);

    py::class_<CoreCanvas::SchematicSymbolDesc>(m, "SchematicSymbolDesc")
        .def(py::init<>())
        .def_readwrite("diagram", &CoreCanvas::SchematicSymbolDesc::diagram)
        .def_readwrite("left_pin_inset",
                       &CoreCanvas::SchematicSymbolDesc::leftPinInset)
        .def_readwrite("right_pin_inset",
                       &CoreCanvas::SchematicSymbolDesc::rightPinInset)
        .def_readwrite("show_name", &CoreCanvas::SchematicSymbolDesc::showName)
        .def_readwrite("owner_plugin",
                       &CoreCanvas::SchematicSymbolDesc::ownerPlugin);

    m.def(
        "register_schematic_symbol",
        [](const std::string &key,
           const Bess::Canvas::SchematicDiagram &diagram,
           float leftPinInset,
           float rightPinInset,
           std::optional<bool> showName,
           const std::string &ownerPlugin) {
            ensureUnloadHookRegistered();
            CoreCanvas::SchematicSymbolDesc desc;
            desc.diagram = diagram;
            desc.leftPinInset = leftPinInset;
            desc.rightPinInset = rightPinInset;
            desc.showName =
                showName.has_value() ? *showName : diagram.getShowName();
            desc.ownerPlugin = ownerPlugin;
            CoreCanvas::SchematicSymbolRegistry::instance().registerSymbol(
                key, std::move(desc));
        },
        py::arg("key"),
        py::arg("diagram"),
        py::arg("left_pin_inset") = 0.f,
        py::arg("right_pin_inset") = 0.f,
        py::arg("show_name") = py::none(),
        py::arg("owner_plugin") = "");

    m.def(
        "register_schematic_symbol_desc",
        [](const std::string &key, CoreCanvas::SchematicSymbolDesc desc) {
            ensureUnloadHookRegistered();
            CoreCanvas::SchematicSymbolRegistry::instance().registerSymbol(
                key, std::move(desc));
        },
        py::arg("key"),
        py::arg("desc"));

    m.def(
        "unregister_schematic_symbol",
        [](const std::string &key) {
            if (CoreCanvas::SchematicSymbolRegistry::isAlive()) {
                CoreCanvas::SchematicSymbolRegistry::instance()
                    .unregisterSymbol(key);
            }
        },
        py::arg("key"));

    m.def(
        "register_node_ui",
        [](const std::string &compDefName,
           py::object buildFn,
           py::object syncFn,
           int priority,
           bool autoFit,
           bool syncEveryFrame,
           const std::string &ownerPlugin) {
            ensureUnloadHookRegistered();
            if (buildFn.is_none()) {
                return false;
            }
            SafePyCallable safeBuild(std::move(buildFn));
            auto cppBuild = [safeBuild,
                             compDefName](const CoreCanvas::NodeUICtx &ctx)
                -> std::shared_ptr<UI::UISceneComponent> {
                if (!safeBuild || !Py_IsInitialized()) {
                    return nullptr;
                }
                py::gil_scoped_acquire gil;
                try {
                    PyNodeUICtx pyCtx{&ctx};
                    py::object res = (*safeBuild.fn)(pyCtx);
                    if (res.is_none()) {
                        return nullptr;
                    }
                    return res.cast<std::shared_ptr<UI::UISceneComponent>>();
                } catch (const py::error_already_set &e) {
                    BESS_ERROR("NodeUI build for '{}' failed: {}",
                               compDefName,
                               e.what());
                    return nullptr;
                } catch (const std::exception &e) {
                    BESS_ERROR("NodeUI build for '{}' failed: {}",
                               compDefName,
                               e.what());
                    return nullptr;
                }
            };

            std::function<void(const CoreCanvas::NodeUICtx &,
                               UI::UISceneComponent &,
                               uint64_t)>
                cppSync = nullptr;
            if (!syncFn.is_none()) {
                SafePyCallable safeSync(std::move(syncFn));
                cppSync = [safeSync,
                           compDefName](const CoreCanvas::NodeUICtx &ctx,
                                        UI::UISceneComponent &root,
                                        uint64_t simRevision) {
                    if (!safeSync || !Py_IsInitialized()) {
                        return;
                    }
                    py::gil_scoped_acquire gil;
                    try {
                        PyNodeUICtx pyCtx{&ctx};
                        (*safeSync.fn)(pyCtx, py::cast(&root), simRevision);
                    } catch (const py::error_already_set &e) {
                        BESS_ERROR("NodeUI sync for '{}' failed: {}",
                                   compDefName,
                                   e.what());
                    } catch (const std::exception &e) {
                        BESS_ERROR("NodeUI sync for '{}' failed: {}",
                                   compDefName,
                                   e.what());
                    }
                };
            }

            return CoreCanvas::NodeUIRegistry::instance()
                .registerForCompDefName(compDefName,
                                        std::move(cppBuild),
                                        std::move(cppSync),
                                        priority,
                                        autoFit,
                                        ownerPlugin,
                                        syncEveryFrame);
        },
        py::arg("comp_def_name"),
        py::arg("build"),
        py::arg("sync") = py::none(),
        py::arg("priority") = 100,
        py::arg("auto_fit") = true,
        py::arg("sync_every_frame") = false,
        py::arg("owner_plugin") = "");

    m.def(
        "unregister_node_ui",
        [](const std::string &compDefName) {
            if (!CoreCanvas::NodeUIRegistry::isAlive()) {
                return false;
            }
            return CoreCanvas::NodeUIRegistry::instance().unregisterProvider(
                "comp_def." + compDefName);
        },
        py::arg("comp_def_name"));

    m.def(
        "register_component_extension",
        [](const std::string &compDefName,
           const std::string &icon,
           std::optional<glm::vec2> minBodySize,
           bool suppressDefaultOutputIndicators,
           py::object drawBodyFn,
           py::object drawPropertiesFn,
           py::object onCleanupFn,
           const std::string &ownerPlugin) {
            ensureUnloadHookRegistered();
            CoreCanvas::ComponentExtension ext;
            ext.compDefName = compDefName;
            ext.ownerPlugin = ownerPlugin;
            ext.icon = icon;
            if (minBodySize.has_value()) {
                ext.minBodySize = *minBodySize;
            }
            ext.suppressDefaultOutputIndicators =
                suppressDefaultOutputIndicators;

            if (!drawBodyFn.is_none()) {
                SafePyCallable safeDraw(std::move(drawBodyFn));
                ext.drawBody = [safeDraw](const CoreCanvas::NodeDrawCtx &ctx) {
                    invokeSafeVoid(safeDraw, "draw_body", ctx);
                };
            }
            if (!drawPropertiesFn.is_none()) {
                SafePyCallable safeProps(std::move(drawPropertiesFn));
                ext.drawProperties =
                    [safeProps](const CoreCanvas::NodePropertiesCtx &ctx) {
                        invokeSafeVoid(safeProps, "draw_properties", ctx);
                    };
            }
            if (!onCleanupFn.is_none()) {
                SafePyCallable safeCleanup(std::move(onCleanupFn));
                ext.onCleanup = [safeCleanup]() {
                    invokeSafeVoid(safeCleanup, "on_cleanup");
                };
            }

            return CoreCanvas::ComponentExtensionRegistry::instance()
                .registerExtension(std::move(ext));
        },
        py::arg("comp_def_name"),
        py::arg("icon") = "",
        py::arg("min_body_size") = py::none(),
        py::arg("suppress_default_output_indicators") = false,
        py::arg("draw_body") = py::none(),
        py::arg("draw_properties") = py::none(),
        py::arg("on_cleanup") = py::none(),
        py::arg("owner_plugin") = "");

    m.def(
        "unregister_component_extension",
        [](const std::string &compDefName) {
            if (!CoreCanvas::ComponentExtensionRegistry::isAlive()) {
                return false;
            }
            return CoreCanvas::ComponentExtensionRegistry::instance()
                .unregisterExtension(compDefName);
        },
        py::arg("comp_def_name"));

    m.def(
        "unregister_plugin_extensions",
        [](const std::string &ownerPlugin) {
            if (ownerPlugin.empty()) {
                return;
            }
            CoreCanvas::clearPluginSceneRegistries(ownerPlugin);
        },
        py::arg("owner_plugin"));

    m.def(
        "commit_comp_def_change",
        [](const Bess::UUID &sceneId,
           const Bess::UUID &entityId,
           const Json::Value &beforeJson,
           const std::string &mergeKey) -> bool {
            if (entityId == Bess::UUID::null) {
                return false;
            }
            auto &appCtx = Bess::GAppContext::getInstance();
            if (!appCtx.hasSubSystem<Bess::ProjectSession>() ||
                !appCtx.hasSubSystem<
                    Bess::Core::ActionSystem::ActionSubSystem>()) {
                return false;
            }
            auto session = appCtx.getSubSystem<Bess::ProjectSession>();
            auto actions =
                appCtx
                    .getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();

            auto scene = sceneId != Bess::UUID::null
                             ? session->scenes().getSceneWithId(sceneId)
                             : session->scenes().getActiveScene();
            if (!scene || !scene->getSceneState()) {
                return false;
            }

            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            const std::string beforeStr = Json::writeString(writer, beforeJson);

            const auto res = actions->executeAction(
                "sim.update_comp_def",
                Bess::Core::ActionSystem::ActionExecCtx::forScene(
                    session, scene->getSceneState().get(), scene->getSceneId()),
                Bess::Core::ActionSystem::Actions::UpdateCompDefPayload{
                    .entityId = entityId,
                    .beforeDefJson = beforeStr,
                    .afterDefJson = {},
                    .applyAfter = false,
                    .mergeKey = mergeKey,
                });
            return res.ok;
        },
        py::arg("scene_id"),
        py::arg("entity_id"),
        py::arg("before_json"),
        py::arg("merge_key") = "");
}
