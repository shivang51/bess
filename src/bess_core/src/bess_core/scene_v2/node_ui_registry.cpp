#include "bess_core/scene_v2/node_ui_registry.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/scene_ui/controls/container_comp.h"
#include "bess_core/scene/scene_ui/controls/label_comp.h"
#include "bess_core/scene/scene_ui/controls/scalar_input_comp.h"
#include "bess_core/scene/scene_ui/controls/text_box_comp.h"
#include "bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
#include "bess_core/scene/scene_ui/ui_view.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/settings/viewport_theme.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/logger.h"

#include <algorithm>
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

            ActionSystem::ActionExecCtx execCtx;
            execCtx.projCtx.projSession =
                session ? session
                        : (appCtx.hasSubSystem<ProjectSession>()
                               ? appCtx.getSubSystem<ProjectSession>()
                               : nullptr);
            execCtx.sceneCtx.state = sceneState;
            execCtx.sceneCtx.sceneId = sceneId;
            actionSys->executeAction(
                "sim.set_input_state",
                std::move(execCtx),
                ActionSystem::Actions::SetInputStatePayload{
                    .entityId = entityId,
                    .portIdx = portIdx,
                    .state = state,
                });
        }

        std::vector<entt::entity>
        collectOrderedPorts(const ISceneState &sceneState,
                            const entt::registry &reg,
                            entt::entity entity,
                            ::Bess::SimEngine::PortDirection dir) {
            std::vector<std::pair<int, entt::entity>> indexed;
            const auto *children = reg.try_get<ECS::Comps::Children>(entity);
            if (!children) {
                return {};
            }
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = sceneState.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (port && port->dir == dir && port->idx >= 0) {
                    indexed.emplace_back(port->idx, cEnt);
                }
            }
            std::ranges::sort(indexed, [](const auto &a, const auto &b) {
                return a.first < b.first;
            });
            std::vector<entt::entity> out;
            out.reserve(indexed.size());
            for (const auto &[_, e] : indexed) {
                out.push_back(e);
            }
            return out;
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
                collectOrderedPorts(sceneState, reg, entity, dir);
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

        std::string
        formatReadoutValue(const ::Bess::SimEngine::PortState &portState) {
            switch (portState.signalKind) {
            case ::Bess::SimEngine::SignalKind::scalar:
                return std::format("{:.4g}", portState.scalarValue);
            case ::Bess::SimEngine::SignalKind::string:
                return portState.stringValue.empty() ? "\"\""
                                                     : portState.stringValue;
            case ::Bess::SimEngine::SignalKind::vector:
                return std::format("[{}]", portState.vectorValue.size());
            case ::Bess::SimEngine::SignalKind::digital:
                switch (portState.getLogicState()) {
                case ::Bess::SimEngine::LogicState::high:
                    return "1";
                case ::Bess::SimEngine::LogicState::low:
                    return "0";
                case ::Bess::SimEngine::LogicState::high_z:
                    return "Z";
                case ::Bess::SimEngine::LogicState::unknown:
                    return "X";
                }
                return "0";
            case ::Bess::SimEngine::SignalKind::none:
                break;
            }
            return "--";
        }

        NodeUIProvider makeSimInputProvider() {
            NodeUIProvider provider;
            provider.id = "core.sim_input";
            provider.priority = 10;
            provider.autoFitEntityScale = true;

            provider.matches = [](const entt::registry &reg,
                                  entt::entity ent) -> bool {
                const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                return handle && handle->simId != UUID::null && handle->def &&
                       handle->def->getBehaviorType() ==
                           ::Bess::SimEngine::ComponentBehaviorType::input;
            };

            provider.build =
                [](const NodeUICtx &ctx) -> std::shared_ptr<UI::UISceneComponent> {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return nullptr;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = collectOrderedPorts(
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
                                        toggled
                                            ? ::Bess::SimEngine::LogicState::
                                                  high
                                            : ::Bess::SimEngine::LogicState::
                                                  low));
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
                const auto ports = collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::output);

                size_t idx = 0;
                for (const UUID &rowId : root.getChildComponents()) {
                    if (idx >= ports.size()) {
                        break;
                    }
                    auto *rowComp =
                        ctx.uiHostState->getComponentByUuid(rowId);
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
                            applyDigitalToggleColors(*toggle);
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
                const glm::vec2 uiSize =
                    root.getUINode() ? root.getUINode()->getDrawSize()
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
                    tf.position.z + 0.50f,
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
                return handle->def->getInputPortDescriptor().signalKind !=
                       ::Bess::SimEngine::SignalKind::digital;
            };

            provider.build =
                [](const NodeUICtx &ctx) -> std::shared_ptr<UI::UISceneComponent> {
                if (!ctx.sceneState || !ctx.uiHostState) {
                    return nullptr;
                }
                const auto &reg = ctx.sceneState->getRegistry();
                const auto ports = collectOrderedPorts(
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
                        cache ? formatReadoutValue(cache->state) : "0";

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
                const auto ports = collectOrderedPorts(
                    *ctx.sceneState,
                    reg,
                    ctx.entity,
                    ::Bess::SimEngine::PortDirection::input);

                size_t idx = 0;
                for (const UUID &rowId : root.getChildComponents()) {
                    if (idx >= ports.size()) {
                        break;
                    }
                    auto *rowComp =
                        ctx.uiHostState->getComponentByUuid(rowId);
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
                        const std::string text =
                            formatReadoutValue(cache->state);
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
                const glm::vec2 uiSize =
                    root.getUINode() ? root.getUINode()->getDrawSize()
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
                    tf.position.z + 0.50f,
                };
            };

            return provider;
        }
    } // namespace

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

        // Replace existing entry with the same id to support plugin hot-reload.
        std::erase_if(m_providers, [&](const NodeUIProvider &p) {
            return p.id == provider.id;
        });

        m_providers.push_back(std::move(provider));
        std::ranges::stable_sort(
            m_providers, [](const NodeUIProvider &a, const NodeUIProvider &b) {
                if (a.priority != b.priority) {
                    return a.priority > b.priority;
                }
                return a.id < b.id;
            });
        ++m_version;
        return true;
    }

    bool NodeUIRegistry::unregisterProvider(const std::string &id) {
        const size_t removed = std::erase_if(
            m_providers, [&](const NodeUIProvider &p) { return p.id == id; });
        if (removed > 0) {
            ++m_version;
            return true;
        }
        return false;
    }

    bool NodeUIRegistry::registerForCompDefName(
        const std::string &compDefName,
        std::function<std::shared_ptr<::Bess::Canvas::UI::UISceneComponent>(
            const NodeUICtx &ctx)> build,
        std::function<void(const NodeUICtx &ctx,
                           ::Bess::Canvas::UI::UISceneComponent &root,
                           uint64_t simRevision)> sync,
        int priority,
        bool autoFitEntityScale) {
        if (compDefName.empty() || !build) {
            return false;
        }

        NodeUIProvider provider;
        provider.id = "comp_def." + compDefName;
        provider.priority = priority;
        provider.autoFitEntityScale = autoFitEntityScale;
        provider.matches = [compDefName](const entt::registry &reg,
                                         entt::entity ent) -> bool {
            const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(ent);
            return handle && handle->def &&
                   handle->def->getName() == compDefName;
        };
        provider.build = std::move(build);
        provider.sync = std::move(sync);
        return registerProvider(std::move(provider));
    }

    const NodeUIProvider *NodeUIRegistry::resolve(const entt::registry &reg,
                                                  entt::entity entity) const {
        for (const auto &provider : m_providers) {
            if (provider.matches && provider.matches(reg, entity)) {
                return &provider;
            }
        }
        return nullptr;
    }

    void NodeUIRegistry::registerBuiltinProviders() {
        if (m_builtinsRegistered) {
            return;
        }
        m_builtinsRegistered = true;
        registerProvider(makeSimInputProvider());
        registerProvider(makeSimOutputReadoutProvider());
    }

    void NodeUIRegistry::clear() {
        m_providers.clear();
        m_builtinsRegistered = false;
        ++m_version;
    }
} // namespace Bess::Core::Canvas
