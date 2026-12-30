#include "bess_core/scene/node_ui_registry.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/scene_ui/controls/container_comp.h"
#include "bess_core/scene/scene_ui/controls/label_comp.h"
#include "bess_core/scene/scene_ui/controls/scalar_input_comp.h"
#include "bess_core/scene/scene_ui/controls/text_box_comp.h"
#include "bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
#include "bess_core/scene/scene_ui/ui_view.h"
#include "bess_core/scene/scene_ui_system.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/settings/viewport_theme.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/logger.h"

#include <algorithm>
#include <atomic>
#include <format>

namespace Bess::Core::Canvas {
    namespace {
        namespace UI = ::Bess::Canvas::UI;

        void dispatchSetInputState(
            ISceneState *sceneState,
            const UUID &sceneId,
            const UUID &entityId,
            const std::shared_ptr<ActionSystem::ActionSubSystem> &actions,
            const std::shared_ptr<ProjectSession> &session,
            int portIdx,
            const ::Bess::SimEngine::PortState &state) {
            auto &appCtx = GAppContext::getInstance();
            auto actionSys = actions;
            if (!actionSys &&
                appCtx.hasSubSystem<ActionSystem::ActionSubSystem>()) {
                actionSys =
                    appCtx.getSubSystem<ActionSystem::ActionSubSystem>();
            }
            if (!actionSys || !sceneState) {
                return;
            }

            auto resolvedSession =
                session ? session
                        : (appCtx.hasSubSystem<ProjectSession>()
                               ? appCtx.getSubSystem<ProjectSession>()
                               : nullptr);
            actionSys->executeAction(
                "sim.set_input_state",
                ActionSystem::ActionExecCtx::forScene(
                    std::move(resolvedSession), sceneState, sceneId),
                ActionSystem::Actions::SetInputStatePayload{
                    .entityId = entityId,
                    .portIdx = portIdx,
                    .state = state,
                });
        }

        void dispatchSetInputPortValue(
            ISceneState *sceneState,
            const UUID &sceneId,
            const UUID &entityId,
            const std::shared_ptr<ActionSystem::ActionSubSystem> &actions,
            const std::shared_ptr<ProjectSession> &session,
            int portIdx,
            const ::Bess::SimEngine::PortState &state) {
            auto &appCtx = GAppContext::getInstance();
            auto actionSys = actions;
            if (!actionSys &&
                appCtx.hasSubSystem<ActionSystem::ActionSubSystem>()) {
                actionSys =
                    appCtx.getSubSystem<ActionSystem::ActionSubSystem>();
            }
            if (!actionSys || !sceneState) {
                return;
            }

            auto resolvedSession =
                session ? session
                        : (appCtx.hasSubSystem<ProjectSession>()
                               ? appCtx.getSubSystem<ProjectSession>()
                               : nullptr);
            actionSys->executeAction(
                "sim.set_input_port_value",
                ActionSystem::ActionExecCtx::forScene(
                    std::move(resolvedSession), sceneState, sceneId),
                ActionSystem::Actions::SetInputPortValuePayload{
                    .entityId = entityId,
                    .portIdx = portIdx,
                    .state = state,
                });
        }

        float measureMaxPortLabelWidthForPorts(
            const entt::registry &reg,
            const std::vector<entt::entity> &ports,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
            if (!renderer) {
                return 0.f;
            }
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            float maxW = 0.f;
            for (const entt::entity pEnt : ports) {
                if (const auto *lbl = reg.try_get<ECS::Comps::Label>(pEnt);
                    lbl && !lbl->text.empty()) {
                    const auto sz = renderer->measureText(
                        lbl->text, {.fontSize = styles.slotLabelSize});
                    maxW = std::max(maxW, sz.x);
                }
            }
            return maxW;
        }

        float computePortColumnInset(
            const entt::registry &reg,
            const std::vector<entt::entity> &ports,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
            bool collapseWhenEmpty) {
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            if (collapseWhenEmpty && ports.empty()) {
                return styles.paddingX;
            }
            const float maxLblW =
                measureMaxPortLabelWidthForPorts(reg, ports, renderer);
            return styles.paddingX + (styles.slotRadius * 2.f) + 4.f +
                   (maxLblW > 0.f ? maxLblW + 5.f : 2.f);
        }

        float computeInputBoxLeftInset(const NodeUICtx &ctx) {
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            if (!ctx.sceneState) {
                return styles.paddingX + (styles.slotRadius * 2.f) + 6.f;
            }
            const auto &reg = ctx.sceneState->getRegistry();
            const auto inPorts = Slots::collectOrderedPorts(
                *ctx.sceneState,
                reg,
                ctx.entity,
                ::Bess::SimEngine::PortDirection::input);
            return computePortColumnInset(reg, inPorts, ctx.renderer, false);
        }

        float computeOutputRightInset(const NodeUICtx &ctx) {
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            if (!ctx.sceneState) {
                return styles.paddingX;
            }
            const auto &reg = ctx.sceneState->getRegistry();
            const auto outPorts = Slots::collectOrderedPorts(
                *ctx.sceneState,
                reg,
                ctx.entity,
                ::Bess::SimEngine::PortDirection::output);
            return computePortColumnInset(reg, outPorts, ctx.renderer, true);
        }

        void applyDigitalToggleColors(UI::ToggleBtnComp &toggle) {
            const auto offTrack =
                ViewportTheme::isDark
                    ? Core::Renderer::Color(0.22f, 0.24f, 0.28f, 1.0f)
                    : Core::Renderer::Color(0.74f, 0.77f, 0.81f, 1.0f);
            const auto thumbColor =
                Core::Renderer::Color(0.95f, 0.96f, 0.98f, 1.0f);
            toggle.setCustomTrackColors(ViewportTheme::colors.stateHigh,
                                        offTrack);
            toggle.setCustomThumbColors(thumbColor, thumbColor);
        }

        float resolveFirstPortRowTopY(const ISceneState &sceneState,
                                      const entt::registry &reg,
                                      entt::entity entity,
                                      ::Bess::SimEngine::PortDirection dir,
                                      const ECS::Comps::Transform &tf) {
            const auto ports =
                Slots::collectOrderedPorts(sceneState, reg, entity, dir);
            if (!ports.empty()) {
                if (const auto *portTf =
                        reg.try_get<ECS::Comps::Transform>(ports.front())) {
                    return tf.position.y + portTf->position.y -
                           (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                            0.5f);
                }
            }
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            return tf.position.y - (tf.scale.y * 0.5f) + styles.headerHeight +
                   styles.paddingY;
        }

        NodeUIProvider makeSimInputProvider() {
            NodeUIProvider provider;
            provider.id = "core.sim_input";
            provider.priority = 10;
            provider.autoFitEntityScale = true;

            provider.matches = [](const entt::registry &reg,
                                  entt::entity ent) -> bool {
                if (reg.all_of<ECS::Comps::ModuleBoundary>(ent)) {
                    return false;
                }
                const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                return handle && handle->simId != UUID::null && handle->def &&
                       handle->def->getBehaviorType() ==
                           ::Bess::SimEngine::ComponentBehaviorType::input;
            };

            provider.build = [](const NodeUICtx &ctx)
                -> std::shared_ptr<UI::UISceneComponent> {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return nullptr;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::output);
                if (ports.empty()) {
                    return nullptr;
                }

                UI::View ui{*ctx.uiHostState};
                std::vector<std::shared_ptr<UI::UISceneComponent>> rows;
                rows.reserve(ports.size());

                for (const entt::entity portEnt : ports) {
                    const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                    const int portIdx = port.idx;
                    std::shared_ptr<UI::UISceneComponent> ctrl;

                    if (port.kind == ::Bess::SimEngine::SignalKind::digital) {
                        const bool isHigh =
                            cache && cache->state.getLogicState() ==
                                         ::Bess::SimEngine::LogicState::high;
                        auto toggle = ui.toggleBtn(
                            "",
                            [sceneState = ctx.sceneState,
                             sceneId = ctx.sceneId,
                             entityId = ctx.entityId,
                             actions = ctx.actions,
                             session = ctx.session,
                             portIdx](bool toggled) {
                                dispatchSetInputState(
                                    sceneState,
                                    sceneId,
                                    entityId,
                                    actions,
                                    session,
                                    portIdx,
                                    ::Bess::SimEngine::PortState::digital(
                                        toggled ? ::Bess::SimEngine::
                                                      LogicState::high
                                                : ::Bess::SimEngine::
                                                      LogicState::low));
                            },
                            isHigh);
                        toggle->setShowLabel(false);
                        toggle->setTrackSize({28.f, 14.f});
                        toggle->setThumbSize({10.f, 10.f});
                        toggle->getStyle().borderRadius = glm::vec4(7.f);
                        toggle->getStyle().padding = Core::Style::Padding(0.f);
                        toggle->getStyle().margin = Core::Style::Margin(0.f);
                        applyDigitalToggleColors(*toggle);
                        ctrl = std::move(toggle);
                    } else if (port.kind ==
                               ::Bess::SimEngine::SignalKind::scalar) {
                        const double initVal =
                            cache ? cache->state.scalarValue : 0.0;
                        auto onScalar = [sceneState = ctx.sceneState,
                                         sceneId = ctx.sceneId,
                                         entityId = ctx.entityId,
                                         actions = ctx.actions,
                                         session = ctx.session,
                                         portIdx](double val) {
                            dispatchSetInputState(
                                sceneState,
                                sceneId,
                                entityId,
                                actions,
                                session,
                                portIdx,
                                ::Bess::SimEngine::PortState::scalar(val));
                        };
                        auto scalar = ui.scalarInput(initVal, onScalar);
                        scalar->setSubmittedCallback(onScalar);
                        scalar->setInputSize({64.f, 16.f});
                        scalar->getStyle().fontSize = 8.5f;
                        scalar->getStyle().margin = Core::Style::Margin(0.f);
                        ctrl = std::move(scalar);
                    } else if (port.kind ==
                               ::Bess::SimEngine::SignalKind::string) {
                        const std::string initStr =
                            cache ? cache->state.stringValue : "";
                        auto tb = ui.textBox(
                            initStr,
                            [sceneState = ctx.sceneState,
                             sceneId = ctx.sceneId,
                             entityId = ctx.entityId,
                             actions = ctx.actions,
                             session = ctx.session,
                             portIdx](const std::string &val) {
                                dispatchSetInputState(
                                    sceneState,
                                    sceneId,
                                    entityId,
                                    actions,
                                    session,
                                    portIdx,
                                    ::Bess::SimEngine::PortState::string(val));
                            });
                        tb->getStyle().width = 72.f;
                        tb->getStyle().height = 16.f;
                        tb->getStyle().fontSize = 8.5f;
                        tb->getStyle().padding =
                            Core::Style::Padding::fromSymmetric(4.f, 1.f);
                        tb->getStyle().margin = Core::Style::Margin(0.f);
                        ctrl = std::move(tb);
                    }

                    if (!ctrl) {
                        continue;
                    }

                    UI::UIElementStyle rowStyle;
                    rowStyle.drawBg = false;
                    rowStyle.height =
                        ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE;
                    rowStyle.crossAxisAlignment = UI::LayoutAlignment::center;
                    rowStyle.padding = Core::Style::Padding(0.f);
                    rowStyle.margin = Core::Style::Margin(0.f);

                    auto row = ui.row(UI::CompConfig{
                        .children = {ctrl},
                        .style = rowStyle,
                    });
                    rows.push_back(std::move(row));
                }

                if (rows.empty()) {
                    return nullptr;
                }

                UI::UIElementStyle colStyle;
                colStyle.drawBg = false;
                colStyle.crossAxisAlignment = UI::LayoutAlignment::start;
                colStyle.padding = Core::Style::Padding(0.f);
                colStyle.margin = Core::Style::Margin(0.f);

                return ui.column(UI::CompConfig{
                    .children = std::move(rows),
                    .style = colStyle,
                });
            };

            provider.sync = [](const NodeUICtx &ctx,
                               UI::UISceneComponent &root,
                               uint64_t) {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::output);

                size_t idx = 0;
                for (const UUID &rowId : root.getChildComponents()) {
                    if (idx >= ports.size()) {
                        break;
                    }
                    auto *rowComp = ctx.uiHostState->getComponentByUuid(rowId);
                    if (!rowComp || rowComp->getChildComponents().empty()) {
                        ++idx;
                        continue;
                    }
                    auto *ctrlComp = ctx.uiHostState->getComponentByUuid(
                        *rowComp->getChildComponents().begin());
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(ports[idx]);
                    if (ctrlComp && cache) {
                        if (auto *toggle =
                                dynamic_cast<UI::ToggleBtnComp *>(ctrlComp)) {
                            if (ctx.themeChanged) {
                                applyDigitalToggleColors(*toggle);
                            }
                            const bool isHigh =
                                cache->state.getLogicState() ==
                                ::Bess::SimEngine::LogicState::high;
                            if (toggle->getToggled() != isHigh) {
                                toggle->setToggled(isHigh);
                            }
                        } else if (auto *scalar =
                                       dynamic_cast<UI::ScalarInputComp *>(
                                           ctrlComp)) {
                            if (!scalar->getFocused() &&
                                scalar->getValue() !=
                                    cache->state.scalarValue) {
                                scalar->setValue(cache->state.scalarValue);
                            }
                        } else if (auto *tb = dynamic_cast<UI::TextBoxComp *>(
                                       ctrlComp)) {
                            if (!tb->getFocused() &&
                                tb->getValue() != cache->state.stringValue) {
                                tb->setValue(cache->state.stringValue);
                            }
                        }
                    }
                    ++idx;
                }
            };

            provider.computeAnchorPos =
                [](const NodeUICtx &ctx,
                   const UI::UISceneComponent &root) -> glm::vec3 {
                const auto &reg = ctx.sceneState->getRegistry();
                const auto &tf = reg.get<ECS::Comps::Transform>(ctx.entity);
                const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
                const glm::vec2 uiSize = root.getUINode()
                                             ? root.getUINode()->getDrawSize()
                                             : glm::vec2{0.f};
                const float leftX =
                    tf.position.x - (tf.scale.x * 0.5f) + styles.paddingX;
                const float topY = resolveFirstPortRowTopY(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::output,
                    tf);
                return {
                    leftX + (uiSize.x * 0.5f),
                    topY + (uiSize.y * 0.5f),
                    tf.position.z + SceneUISystem::kMountedUIOffsetZ,
                };
            };

            return provider;
        }

        NodeUIProvider makeSimOutputReadoutProvider() {
            NodeUIProvider provider;
            provider.id = "core.sim_output_readout";
            provider.priority = 10;
            provider.autoFitEntityScale = true;

            provider.matches = [](const entt::registry &reg,
                                  entt::entity ent) -> bool {
                const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                if (!handle || handle->simId == UUID::null || !handle->def) {
                    return false;
                }
                if (handle->def->getBehaviorType() !=
                    ::Bess::SimEngine::ComponentBehaviorType::output) {
                    return false;
                }
                return handle->def->getInputPortDescriptor().signalKindAt(0) !=
                       ::Bess::SimEngine::SignalKind::digital;
            };

            provider.build = [](const NodeUICtx &ctx)
                -> std::shared_ptr<UI::UISceneComponent> {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return nullptr;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input);
                if (ports.empty()) {
                    return nullptr;
                }

                UI::View ui{*ctx.uiHostState};
                std::vector<std::shared_ptr<UI::UISceneComponent>> rows;
                rows.reserve(ports.size());

                for (const entt::entity portEnt : ports) {
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                    const std::string text =
                        cache ? formatPortState(cache->state,
                                                PortStateFormat::compact)
                              : "0";

                    UI::UIElementStyle lblStyle;
                    lblStyle.fontSize = 8.5f;
                    lblStyle.padding =
                        Core::Style::Padding::fromSymmetric(5.f, 2.f);
                    lblStyle.borderRadius = glm::vec4(4.f);
                    lblStyle.borderSize = Core::Style::BorderSize(1.f);
                    auto lbl = ui.label(text, ui.styled(lblStyle));

                    UI::UIElementStyle rowStyle;
                    rowStyle.drawBg = false;
                    rowStyle.height =
                        ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE;
                    rowStyle.crossAxisAlignment = UI::LayoutAlignment::center;
                    rowStyle.padding = Core::Style::Padding(0.f);
                    rowStyle.margin = Core::Style::Margin(0.f);
                    rows.push_back(ui.row(UI::CompConfig{
                        .children = {lbl},
                        .style = rowStyle,
                    }));
                }

                UI::UIElementStyle colStyle;
                colStyle.drawBg = false;
                colStyle.crossAxisAlignment = UI::LayoutAlignment::end;
                colStyle.padding = Core::Style::Padding(0.f);
                colStyle.margin = Core::Style::Margin(0.f);
                return ui.column(UI::CompConfig{
                    .children = std::move(rows),
                    .style = colStyle,
                });
            };

            provider.sync = [](const NodeUICtx &ctx,
                               UI::UISceneComponent &root,
                               uint64_t) {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input);

                size_t idx = 0;
                for (const UUID &rowId : root.getChildComponents()) {
                    if (idx >= ports.size()) {
                        break;
                    }
                    auto *rowComp = ctx.uiHostState->getComponentByUuid(rowId);
                    if (!rowComp || rowComp->getChildComponents().empty()) {
                        ++idx;
                        continue;
                    }
                    auto *lblComp = dynamic_cast<UI::LabelComp *>(
                        ctx.uiHostState->getComponentByUuid(
                            *rowComp->getChildComponents().begin()));
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(ports[idx]);
                    if (lblComp && cache) {
                        const std::string text = formatPortState(
                            cache->state, PortStateFormat::compact);
                        if (lblComp->getName() != text) {
                            lblComp->setName(text);
                        }
                    }
                    ++idx;
                }
            };

            provider.computeAnchorPos =
                [](const NodeUICtx &ctx,
                   const UI::UISceneComponent &root) -> glm::vec3 {
                const auto &reg = ctx.sceneState->getRegistry();
                const auto &tf = reg.get<ECS::Comps::Transform>(ctx.entity);
                const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
                const glm::vec2 uiSize = root.getUINode()
                                             ? root.getUINode()->getDrawSize()
                                             : glm::vec2{0.f};
                const float rightX =
                    tf.position.x + (tf.scale.x * 0.5f) - styles.paddingX;
                const float topY = resolveFirstPortRowTopY(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input,
                    tf);
                return {
                    rightX - (uiSize.x * 0.5f),
                    topY + (uiSize.y * 0.5f),
                    tf.position.z + SceneUISystem::kMountedUIOffsetZ,
                };
            };

            return provider;
        }

        NodeUIProvider makeUnconnectedInputBoxesProvider() {
            NodeUIProvider provider;
            provider.id = "core.unconnected_input_boxes";
            provider.priority = 5;
            provider.autoFitEntityScale = true;

            provider.matches = [](const entt::registry &reg,
                                  entt::entity ent) -> bool {
                if (reg.all_of<ECS::Comps::ModuleBoundary>(ent)) {
                    return false;
                }
                const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                if (!handle || handle->simId == UUID::null || !handle->def) {
                    return false;
                }
                const auto behavior = handle->def->getBehaviorType();
                if (behavior ==
                        ::Bess::SimEngine::ComponentBehaviorType::input ||
                    behavior ==
                        ::Bess::SimEngine::ComponentBehaviorType::output) {
                    return false;
                }
                const auto inDesc = handle->def->getInputPortDescriptor();
                for (size_t i = 0; i < inDesc.portCount(); ++i) {
                    const auto kind = inDesc.signalKindAt(i);
                    if (kind == ::Bess::SimEngine::SignalKind::scalar ||
                        kind == ::Bess::SimEngine::SignalKind::string) {
                        return true;
                    }
                }
                return false;
            };

            provider.build = [](const NodeUICtx &ctx)
                -> std::shared_ptr<UI::UISceneComponent> {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return nullptr;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input);
                if (ports.empty()) {
                    return nullptr;
                }

                bool hasEditablePort = false;
                for (const entt::entity portEnt : ports) {
                    const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                    const auto *pc =
                        reg.try_get<ECS::Comps::PortConnections>(portEnt);
                    const bool isConnected = pc && !pc->connections.empty();
                    if (!isConnected &&
                        (port.kind == ::Bess::SimEngine::SignalKind::scalar ||
                         port.kind == ::Bess::SimEngine::SignalKind::string)) {
                        hasEditablePort = true;
                        break;
                    }
                }
                if (!hasEditablePort) {
                    return nullptr;
                }

                UI::View ui{*ctx.uiHostState};
                std::vector<std::shared_ptr<UI::UISceneComponent>> rows;
                rows.reserve(ports.size());

                for (const entt::entity portEnt : ports) {
                    const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                    const auto *pc =
                        reg.try_get<ECS::Comps::PortConnections>(portEnt);
                    const bool isConnected = pc && !pc->connections.empty();
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                    const int portIdx = port.idx;

                    std::shared_ptr<UI::UISceneComponent> ctrl;
                    if (!isConnected &&
                        port.kind == ::Bess::SimEngine::SignalKind::scalar) {
                        const double initVal =
                            cache ? cache->state.scalarValue : 0.0;
                        auto onScalar = [sceneState = ctx.sceneState,
                                         sceneId = ctx.sceneId,
                                         entityId = ctx.entityId,
                                         actions = ctx.actions,
                                         session = ctx.session,
                                         portIdx](double val) {
                            dispatchSetInputPortValue(
                                sceneState,
                                sceneId,
                                entityId,
                                actions,
                                session,
                                portIdx,
                                ::Bess::SimEngine::PortState::scalar(val));
                        };
                        auto scalar = ui.scalarInput(initVal, onScalar);
                        scalar->setSubmittedCallback(onScalar);
                        scalar->setPlaceholder("0");
                        scalar->setMaxLength(32);
                        scalar->setInputSize({46.f, 15.f});
                        scalar->getStyle().fontSize = 7.5f;
                        scalar->getStyle().padding =
                            Core::Style::Padding::fromSymmetric(3.f, 1.f);
                        scalar->getStyle().margin = Core::Style::Margin(0.f);
                        ctrl = std::move(scalar);
                    } else if (!isConnected &&
                               port.kind ==
                                   ::Bess::SimEngine::SignalKind::string) {
                        const std::string initStr =
                            cache ? cache->state.stringValue : "";
                        auto onStr = [sceneState = ctx.sceneState,
                                      sceneId = ctx.sceneId,
                                      entityId = ctx.entityId,
                                      actions = ctx.actions,
                                      session = ctx.session,
                                      portIdx](const std::string &val) {
                            dispatchSetInputPortValue(
                                sceneState,
                                sceneId,
                                entityId,
                                actions,
                                session,
                                portIdx,
                                ::Bess::SimEngine::PortState::string(val));
                        };
                        auto tb = ui.textBox(initStr, onStr);
                        tb->setSubmittedCallback(onStr);
                        tb->setPlaceholder("...");
                        tb->setMaxLength(64);
                        tb->setTextBoxSize({54.f, 15.f});
                        tb->getStyle().width = 54.f;
                        tb->getStyle().height = 15.f;
                        tb->getStyle().fontSize = 7.5f;
                        tb->getStyle().padding =
                            Core::Style::Padding::fromSymmetric(3.f, 1.f);
                        tb->getStyle().margin = Core::Style::Margin(0.f);
                        ctrl = std::move(tb);
                    }

                    UI::UIElementStyle rowStyle;
                    rowStyle.drawBg = false;
                    rowStyle.height =
                        ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE;
                    rowStyle.crossAxisAlignment = UI::LayoutAlignment::center;
                    rowStyle.padding = Core::Style::Padding(0.f);
                    rowStyle.margin = Core::Style::Margin(0.f);

                    if (ctrl) {
                        rows.push_back(ui.row(UI::CompConfig{
                            .children = {ctrl},
                            .style = rowStyle,
                        }));
                    } else {
                        rowStyle.width = 1.f;
                        rows.push_back(ui.row(UI::CompConfig{
                            .style = rowStyle,
                        }));
                    }
                }

                UI::UIElementStyle colStyle;
                colStyle.drawBg = false;
                colStyle.crossAxisAlignment = UI::LayoutAlignment::start;
                colStyle.padding = Core::Style::Padding(0.f);
                colStyle.margin = Core::Style::Margin(0.f);

                return ui.column(UI::CompConfig{
                    .children = std::move(rows),
                    .style = colStyle,
                });
            };

            provider.sync = [](const NodeUICtx &ctx,
                               UI::UISceneComponent &root,
                               uint64_t) {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = Slots::collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input);

                size_t idx = 0;
                for (const UUID &rowId : root.getChildComponents()) {
                    if (idx >= ports.size()) {
                        break;
                    }
                    auto *rowComp = ctx.uiHostState->getComponentByUuid(rowId);
                    if (!rowComp || rowComp->getChildComponents().empty()) {
                        ++idx;
                        continue;
                    }
                    auto *ctrlComp = ctx.uiHostState->getComponentByUuid(
                        *rowComp->getChildComponents().begin());
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(ports[idx]);
                    if (ctrlComp && cache) {
                        if (auto *scalar =
                                dynamic_cast<UI::ScalarInputComp *>(ctrlComp)) {
                            if (!scalar->getFocused() &&
                                scalar->getValue() !=
                                    cache->state.scalarValue) {
                                scalar->setValue(cache->state.scalarValue);
                            }
                        } else if (auto *tb = dynamic_cast<UI::TextBoxComp *>(
                                       ctrlComp)) {
                            if (!tb->getFocused() &&
                                tb->getValue() != cache->state.stringValue) {
                                tb->setValue(cache->state.stringValue);
                            }
                        }
                    }
                    ++idx;
                }
            };

            provider.computeAnchorPos =
                [](const NodeUICtx &ctx,
                   const UI::UISceneComponent &root) -> glm::vec3 {
                const auto &reg = ctx.sceneState->getRegistry();
                const auto &tf = reg.get<ECS::Comps::Transform>(ctx.entity);
                const glm::vec2 uiSize = root.getUINode()
                                             ? root.getUINode()->getDrawSize()
                                             : glm::vec2{0.f};
                const float leftX = tf.position.x - (tf.scale.x * 0.5f) +
                                    computeInputBoxLeftInset(ctx);
                const float topY = resolveFirstPortRowTopY(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input,
                    tf);
                return {
                    leftX + (uiSize.x * 0.5f),
                    topY + (uiSize.y * 0.5f),
                    tf.position.z + SceneUISystem::kMountedUIOffsetZ,
                };
            };

            provider.computeMinNodeWidth =
                [](const NodeUICtx &ctx,
                   const UI::UISceneComponent &root) -> float {
                const glm::vec2 uiSize = root.getUINode()
                                             ? root.getUINode()->getDrawSize()
                                             : glm::vec2{0.f};
                return computeInputBoxLeftInset(ctx) + uiSize.x + 8.f +
                       computeOutputRightInset(ctx);
            };

            return provider;
        }
    } // namespace

    namespace {
        std::atomic<bool> g_nodeUIRegistryAlive{false};
    }

    NodeUIRegistry::NodeUIRegistry()
        : m_providers(std::make_shared<ProviderList>()) {
        g_nodeUIRegistryAlive.store(true, std::memory_order_release);
    }

    NodeUIRegistry::~NodeUIRegistry() {
        g_nodeUIRegistryAlive.store(false, std::memory_order_release);
    }

    bool NodeUIRegistry::isAlive() noexcept {
        return g_nodeUIRegistryAlive.load(std::memory_order_acquire);
    }

    NodeUIRegistry &NodeUIRegistry::instance() {
        static NodeUIRegistry inst;
        return inst;
    }

    bool NodeUIRegistry::registerProvider(NodeUIProvider provider) {
        if (provider.id.empty() || !provider.matches || !provider.build) {
            BESS_WARN("NodeUIRegistry: ignoring invalid provider '{}'",
                      provider.id);
            return false;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        const uint64_t nextVersion =
            m_version.fetch_add(1, std::memory_order_acq_rel) + 1;
        provider.registrationVersion = nextVersion;

        auto next = std::make_shared<ProviderList>(*m_providers);
        // Replace existing entry with the same id to support plugin hot-reload.
        std::erase_if(*next,
                      [&](const std::shared_ptr<const NodeUIProvider> &p) {
                          return p && p->id == provider.id;
                      });

        next->push_back(
            std::make_shared<const NodeUIProvider>(std::move(provider)));
        std::ranges::stable_sort(
            *next,
            [](const std::shared_ptr<const NodeUIProvider> &a,
               const std::shared_ptr<const NodeUIProvider> &b) {
                if (a->priority != b->priority) {
                    return a->priority > b->priority;
                }
                return a->id < b->id;
            });
        m_providers = std::move(next);
        return true;
    }

    bool NodeUIRegistry::unregisterProvider(const std::string &id) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto next = std::make_shared<ProviderList>(*m_providers);
        const size_t removed = std::erase_if(
            *next, [&](const std::shared_ptr<const NodeUIProvider> &p) {
                return p && p->id == id;
            });
        if (removed > 0) {
            m_providers = std::move(next);
            m_version.fetch_add(1, std::memory_order_release);
            return true;
        }
        return false;
    }

    void NodeUIRegistry::unregisterByOwner(const std::string &ownerPlugin) {
        if (ownerPlugin.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        auto next = std::make_shared<ProviderList>(*m_providers);
        const size_t removed = std::erase_if(
            *next, [&](const std::shared_ptr<const NodeUIProvider> &p) {
                return p && p->ownerPlugin == ownerPlugin;
            });
        if (removed > 0) {
            m_providers = std::move(next);
            m_version.fetch_add(1, std::memory_order_release);
        }
    }

    void NodeUIRegistry::clearPluginProviders() {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto next = std::make_shared<ProviderList>(*m_providers);
        const size_t removed = std::erase_if(
            *next, [](const std::shared_ptr<const NodeUIProvider> &p) {
                return p && !p->ownerPlugin.empty();
            });
        if (removed > 0) {
            m_providers = std::move(next);
            m_version.fetch_add(1, std::memory_order_release);
        }
    }

    bool NodeUIRegistry::registerForCompDefName(
        const std::string &compDefName,
        std::function<std::shared_ptr<::Bess::Canvas::UI::UISceneComponent>(
            const NodeUICtx &ctx)> build,
        std::function<void(const NodeUICtx &ctx,
                           ::Bess::Canvas::UI::UISceneComponent &root,
                           uint64_t simRevision)> sync,
        int priority,
        bool autoFitEntityScale,
        const std::string &ownerPlugin,
        bool syncEveryFrame) {
        const std::string normalizedName = normalizeRegistryKey(compDefName);
        if (normalizedName.empty() || !build) {
            return false;
        }

        NodeUIProvider provider;
        provider.id = "comp_def." + compDefName;
        provider.ownerPlugin = ownerPlugin;
        provider.priority = priority;
        provider.autoFitEntityScale = autoFitEntityScale;
        provider.syncEveryFrame = syncEveryFrame;
        provider.matches = [normalizedName](const entt::registry &reg,
                                            entt::entity ent) -> bool {
            const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(ent);
            if (!handle || !handle->def) {
                return false;
            }
            const std::string_view raw = handle->def->getName();
            size_t start = 0;
            while (start < raw.size() &&
                   std::isspace(static_cast<unsigned char>(raw[start]))) {
                ++start;
            }
            size_t end = raw.size();
            while (end > start &&
                   std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
                --end;
            }
            if ((end - start) != normalizedName.size()) {
                return false;
            }
            for (size_t i = 0; i < normalizedName.size(); ++i) {
                if (static_cast<char>(std::tolower(static_cast<unsigned char>(
                        raw[start + i]))) != normalizedName[i]) {
                    return false;
                }
            }
            return true;
        };
        provider.build = std::move(build);
        provider.sync = std::move(sync);

        provider.computeAnchorPos =
            [](const NodeUICtx &ctx,
               const UI::UISceneComponent &root) -> glm::vec3 {
            const auto &reg = ctx.sceneState->getRegistry();
            const auto &tf = reg.get<ECS::Comps::Transform>(ctx.entity);
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const glm::vec2 uiSize = root.getUINode()
                                         ? root.getUINode()->getDrawSize()
                                         : glm::vec2{0.f};

            const auto inPorts = Slots::collectOrderedPorts(
                *ctx.sceneState,
                reg,
                ctx.entity,
                ::Bess::SimEngine::PortDirection::input);
            const float leftInset =
                computePortColumnInset(reg, inPorts, ctx.renderer, true);

            const float nodeLeft = tf.position.x - (tf.scale.x * 0.5f);
            const float nodeTop = tf.position.y - (tf.scale.y * 0.5f);
            const float topY = nodeTop + styles.headerHeight + styles.paddingY;

            return {
                nodeLeft + leftInset + (uiSize.x * 0.5f),
                topY + (uiSize.y * 0.5f),
                tf.position.z + SceneUISystem::kMountedUIOffsetZ,
            };
        };

        provider.computeMinNodeWidth =
            [](const NodeUICtx &ctx,
               const UI::UISceneComponent &root) -> float {
            const auto &reg = ctx.sceneState->getRegistry();
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const glm::vec2 uiSize = root.getUINode()
                                         ? root.getUINode()->getDrawSize()
                                         : glm::vec2{0.f};

            const auto inPorts = Slots::collectOrderedPorts(
                *ctx.sceneState,
                reg,
                ctx.entity,
                ::Bess::SimEngine::PortDirection::input);
            const auto outPorts = Slots::collectOrderedPorts(
                *ctx.sceneState,
                reg,
                ctx.entity,
                ::Bess::SimEngine::PortDirection::output);

            const float leftInset =
                computePortColumnInset(reg, inPorts, ctx.renderer, true);
            const float rightInset =
                outPorts.empty() ? styles.paddingX
                                 : (computePortColumnInset(
                                        reg, outPorts, ctx.renderer, true) +
                                    6.f);

            return leftInset + uiSize.x + rightInset;
        };

        return registerProvider(std::move(provider));
    }

    std::shared_ptr<const NodeUIRegistry::ProviderList>
    NodeUIRegistry::snapshotProviders() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_providers;
    }

    std::shared_ptr<const NodeUIProvider>
    NodeUIRegistry::resolveFromSnapshot(const ProviderList &providers,
                                        const entt::registry &reg,
                                        entt::entity entity) {
        for (const auto &provider : providers) {
            if (provider && provider->matches &&
                provider->matches(reg, entity)) {
                return provider;
            }
        }
        return nullptr;
    }

    std::shared_ptr<const NodeUIProvider>
    NodeUIRegistry::resolve(const entt::registry &reg,
                            entt::entity entity) const {
        const auto snapshot = snapshotProviders();
        if (!snapshot) {
            return nullptr;
        }
        return resolveFromSnapshot(*snapshot, reg, entity);
    }

    void NodeUIRegistry::registerBuiltinProviders() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_builtinsRegistered) {
                return;
            }
            m_builtinsRegistered = true;
        }
        registerProvider(makeSimInputProvider());
        registerProvider(makeSimOutputReadoutProvider());
        registerProvider(makeUnconnectedInputBoxesProvider());
    }

    void NodeUIRegistry::clear() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_providers = std::make_shared<ProviderList>();
        m_builtinsRegistered = false;
        m_version.fetch_add(1, std::memory_order_release);
    }
} // namespace Bess::Core::Canvas
