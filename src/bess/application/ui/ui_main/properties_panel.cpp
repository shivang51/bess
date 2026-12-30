#include "ui/ui_main/properties_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/component_extension_registry.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/scene_driver.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/helpers.h"
#include "common/logger.h"
#include "simulation_engine.h"
#include "stb_image.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/ui_main/dialogs.h"
#include "ui/widgets/m_widgets.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <imgui.h>
#include <limits>
#include <vector>

namespace Bess::UI {
    static constexpr auto windowName = Common::Helpers::concat(
        Icons::CodIcons::SYMBOL_PROPERTY, "  Properties");

    namespace {
        namespace ECS = Core::Canvas::ECS;
        namespace Actions = Core::ActionSystem::Actions;

        std::string
        describeProbedTarget(const Core::Canvas::ISceneState &sceneState,
                             const entt::registry &reg,
                             const UUID &portId) {
            if (portId == UUID::null) {
                return "Unattached";
            }
            const entt::entity portEnt = sceneState.findEntity(portId);
            if (portEnt == entt::null || !reg.valid(portEnt)) {
                return "Missing Port";
            }
            const auto *port = reg.try_get<ECS::Comps::Port>(portEnt);
            const auto *portLbl = reg.try_get<ECS::Comps::Label>(portEnt);
            std::string portName =
                (portLbl && !portLbl->text.empty())
                    ? portLbl->text
                    : (port ? std::format("Port {}", port->idx) : "Port");

            if (const auto *parent = reg.try_get<ECS::Comps::Parent>(portEnt)) {
                const entt::entity ownerEnt =
                    sceneState.findEntity(parent->parentId);
                if (ownerEnt != entt::null && reg.valid(ownerEnt)) {
                    if (const auto *ownerLbl =
                            reg.try_get<ECS::Comps::Label>(ownerEnt);
                        ownerLbl && !ownerLbl->text.empty()) {
                        return std::format(
                            "{} :: {}", ownerLbl->text, portName);
                    }
                }
            }
            return portName;
        }
        template <typename TVal, typename TCommitFn>
        void handleDragEdit(bool changed,
                            bool &dragging,
                            TVal &dragStart,
                            TVal &field,
                            const TVal &nextVal,
                            TCommitFn &&onCommit) {
            const TVal beforeVal = field;
            if (ImGui::IsItemActivated()) {
                dragging = true;
                dragStart = beforeVal;
            }
            if (changed) {
                field = nextVal;
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && dragging) {
                const TVal committedVal = field;
                field = dragStart;
                dragging = false;
                onCommit(committedVal);
            } else if (!ImGui::IsItemActive() && dragging) {
                field = dragStart;
                dragging = false;
            }
        }
    } // namespace

    PropertiesPanel::PropertiesPanel() : Panel(std::string(windowName.data())) {
        m_defaultDock = Dock::right;
        m_visible = true;
    }

    void
    PropertiesPanel::resetEditBuffers(Core::Canvas::ISceneState *sceneState,
                                      const UUID &nextEntityId) {
        if (sceneState && m_editingEntityId != UUID::null &&
            (m_draggingPos || m_editingConnColor || m_draggingTextFontSize ||
             m_editingTextColor || m_editingGroupColor ||
             m_editingGroupBorderColor || m_draggingGroupPadding ||
             m_draggingImageScale || m_draggingMonitorTimeScale ||
             m_draggingMonitorVoltageScale || m_draggingMonitorScale)) {
            auto &reg = sceneState->getRegistry();
            const entt::entity prevEnt =
                sceneState->findEntity(m_editingEntityId);
            if (prevEnt != entt::null && reg.valid(prevEnt)) {
                if (m_draggingPos) {
                    if (auto *tf =
                            reg.try_get<ECS::Comps::Transform>(prevEnt)) {
                        tf->position = m_dragStartPos;
                    }
                }
                if (m_editingConnColor) {
                    if (auto *conn =
                            reg.try_get<ECS::Comps::Connection>(prevEnt)) {
                        conn->customColor = m_editStartConnColor;
                    }
                }
                if (auto *txt = reg.try_get<ECS::Comps::TextNode>(prevEnt)) {
                    if (m_draggingTextFontSize) {
                        txt->fontSize = m_dragStartTextFontSize;
                    }
                    if (m_editingTextColor) {
                        txt->color = m_editStartTextColor;
                    }
                }
                if (auto *grp = reg.try_get<ECS::Comps::GroupNode>(prevEnt)) {
                    if (m_editingGroupColor) {
                        grp->color = m_editStartGroupColor;
                    }
                    if (m_editingGroupBorderColor) {
                        grp->borderColor = m_editStartGroupBorderColor;
                    }
                    if (m_draggingGroupPadding) {
                        grp->padding = m_dragStartGroupPadding;
                    }
                }
                if (m_draggingImageScale) {
                    if (auto *tf =
                            reg.try_get<ECS::Comps::Transform>(prevEnt)) {
                        tf->scale = m_dragStartImageScale;
                    }
                }
                if (auto *mon = reg.try_get<ECS::Comps::MonitorNode>(prevEnt)) {
                    if (m_draggingMonitorTimeScale) {
                        mon->timeScale = m_dragStartMonitorTimeScale;
                    }
                    if (m_draggingMonitorVoltageScale) {
                        mon->voltageScale = m_dragStartMonitorVoltageScale;
                    }
                }
                if (m_draggingMonitorScale) {
                    if (auto *tf =
                            reg.try_get<ECS::Comps::Transform>(prevEnt)) {
                        tf->scale = m_dragStartMonitorScale;
                    }
                }
            }
        }

        m_editingEntityId = nextEntityId;
        m_nameBuffer.clear();
        m_editingName = false;
        m_draggingPos = false;
        m_editingConnColor = false;
        m_editingInputScalarPort = -1;
        m_inputScalarBuffers.clear();
        m_editingInputStrPort = -1;
        m_inputStrBuffers.clear();
        m_editingPortInputScalar = -1;
        m_portInputScalarBuffers.clear();
        m_editingPortInputStr = -1;
        m_portInputStrBuffers.clear();
        m_editingPortLabelId = UUID::null;
        m_portLabelBuffers.clear();
        m_textContentBuffer.clear();
        m_editingTextContent = false;
        m_draggingTextFontSize = false;
        m_editingTextColor = false;
        m_editingGroupColor = false;
        m_editingGroupBorderColor = false;
        m_draggingGroupPadding = false;
        m_draggingImageScale = false;
        m_draggingMonitorTimeScale = false;
        m_draggingMonitorVoltageScale = false;
        m_draggingMonitorScale = false;
    }

    void PropertiesPanel::onDraw() {
        auto &appCtx = GAppContext::getInstance();
        if (!appCtx.hasSubSystem<ProjectSession>()) {
            ImGui::TextUnformatted("No active session.");
            return;
        }
        auto session = appCtx.getSubSystem<ProjectSession>();
        auto actionSys =
            appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                : nullptr;
        auto driver = session->hasSubSystem<Core::SceneDriver>()
                          ? session->getSubSystem<Core::SceneDriver>()
                          : nullptr;
        auto activeScene = driver ? driver->getActiveScene() : nullptr;
        auto sceneState = activeScene ? activeScene->getSceneState() : nullptr;

        if (!activeScene || !sceneState) {
            ImGui::TextUnformatted("No active scene.");
            return;
        }

        auto &reg = sceneState->getRegistry();
        const UUID sceneId = activeScene->getSceneId();

        std::vector<std::pair<UUID, entt::entity>> selected;
        auto selView = reg.view<ECS::Comps::Selected, ECS::Comps::Id>();
        for (const auto ent : selView) {
            selected.emplace_back(selView.get<ECS::Comps::Id>(ent).id, ent);
        }

        if (selected.empty()) {
            if (m_editingEntityId != UUID::null) {
                resetEditBuffers(sceneState.get(), UUID::null);
            }
            ImGui::TextUnformatted("No component selected.");
            return;
        }

        std::ranges::sort(selected, [](const auto &a, const auto &b) {
            return static_cast<uint64_t>(a.first) <
                   static_cast<uint64_t>(b.first);
        });

        if (selected.size() > 1) {
            ImGui::Text("%zu items selected", selected.size());
            if (actionSys && ImGui::Button("Delete Selected")) {
                actionSys->executeAction(
                    "scene.del_sel",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId));
                return;
            }
            if (actionSys) {
                ImGui::SameLine();
                if (ImGui::Button("Group Selected")) {
                    actionSys->executeAction(
                        "scene.add_group",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::AddGroupPayload{
                            .name = "Group",
                            .wrapSelectionIfEmpty = true,
                        });
                    return;
                }
                const auto wrapCtx =
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId);
                if (actionSys->canExecute("scene.create_module_from_selection",
                                          wrapCtx)) {
                    ImGui::SameLine();
                    if (ImGui::Button("Convert to Module")) {
                        actionSys->executeAction(
                            "scene.create_module_from_selection", wrapCtx);
                        return;
                    }
                }
            }
            ImGui::Separator();
        }

        const auto [primaryId, ent] = selected.front();
        if (!reg.valid(ent)) {
            if (m_editingEntityId != UUID::null) {
                resetEditBuffers(sceneState.get(), UUID::null);
            }
            return;
        }

        if (m_editingEntityId != primaryId) {
            resetEditBuffers(sceneState.get(), primaryId);
        }

        // Editable entity label committed once editing finishes.
        if (auto *label = reg.try_get<ECS::Comps::Label>(ent)) {
            if (!m_editingName) {
                m_nameBuffer = label->text;
            }
            Widgets::TextBox("Name", m_nameBuffer);
            m_editingName = ImGui::IsItemActive();
            if (ImGui::IsItemDeactivatedAfterEdit() && actionSys &&
                m_nameBuffer != label->text) {
                actionSys->executeAction(
                    "scene.rename_entity",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::RenameEntityPayload{
                        .entityId = primaryId,
                        .name = m_nameBuffer,
                    });
            }
        }

        // Transform position editing with one undo entry per drag.
        const auto *groupForPosCheck = reg.try_get<ECS::Comps::GroupNode>(ent);
        const bool isAutoWrappedGroup =
            groupForPosCheck && !groupForPosCheck->memberIds.empty();
        if (auto *tf = reg.try_get<ECS::Comps::Transform>(ent);
            tf && !reg.all_of<ECS::Comps::Connection>(ent) &&
            !isAutoWrappedGroup) {
            const glm::vec3 beforePos = tf->position;
            float posArr[2] = {tf->position.x, tf->position.y};
            const bool changed = ImGui::DragFloat2("Position", posArr, 1.f);
            if (ImGui::IsItemActivated()) {
                m_draggingPos = true;
                m_dragStartPos = beforePos;
            }
            if (changed) {
                tf->position.x = posArr[0];
                tf->position.y = posArr[1];
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && m_draggingPos &&
                actionSys) {
                const glm::vec3 nextPos = tf->position;
                tf->position = m_dragStartPos;
                m_draggingPos = false;
                actionSys->executeAction(
                    "scene.set_transform",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetTransformPayload{
                        .entityId = primaryId,
                        .position = nextPos,
                    });
            } else if (!ImGui::IsItemActive() && m_draggingPos) {
                tf->position = m_dragStartPos;
                m_draggingPos = false;
            }
        }

        if (const auto *mod = reg.try_get<ECS::Comps::Module>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Module");
            if (const auto innerScene =
                    driver->getSceneWithId(mod->innerSceneId);
                innerScene && innerScene->getSceneState()) {
                const auto &innerReg =
                    innerScene->getSceneState()->getRegistry();
                size_t innerNodes = 0;
                innerReg
                    .view<ECS::Comps::SimEngineHandle>(
                        entt::exclude<ECS::Comps::ModuleBoundary>)
                    .each([&](const auto &) { ++innerNodes; });
                ImGui::Text("Inner Components: %zu", innerNodes);
            }
            if (actionSys && ImGui::Button("Open Module")) {
                actionSys->executeAction(
                    "scene.enter_module",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::EnterModulePayload{
                        .moduleEntityId = primaryId,
                    });
                return;
            }
        }

        if (const auto *bnd = reg.try_get<ECS::Comps::ModuleBoundary>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Module Boundary");
            ImGui::TextUnformatted(
                bnd->role == ECS::Comps::ModuleBoundaryRole::input
                    ? "Portal: Module Input (driven by outer wires)"
                    : "Portal: Module Output (feeds outer wires)");
        }

        // Simulation component metadata, interactive inputs, and live port
        // table.
        if (const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(ent);
            handle && handle->def) {
            ImGui::Separator();
            ImGui::TextDisabled("Component");
            ImGui::Text("Type: %s", handle->def->getName().c_str());
            if (!handle->def->getGroupName().empty()) {
                ImGui::Text("Group: %s", handle->def->getGroupName().c_str());
            }

            const auto liveDef =
                handle->simId != UUID::null
                    ? session->sim().getComponentDefinition(handle->simId)
                    : handle->def;
            const auto &effectiveDef = liveDef ? liveDef : handle->def;
            const auto inDesc = effectiveDef->getInputPortDescriptor();
            const auto outDesc = effectiveDef->getOutputPortDescriptor();
            if ((inDesc.isResizeable || outDesc.isResizeable) && actionSys) {
                ImGui::Separator();
                ImGui::TextDisabled("Pin Counts");

                auto drawResizeRow = [&](const char *rowLabel,
                                         SimEngine::PortDirection dir,
                                         size_t count) {
                    ImGui::PushID(static_cast<int>(dir));
                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("%s: %zu", rowLabel, count);
                    ImGui::SameLine();

                    const bool canShrink =
                        count > 1 && Core::Canvas::Slots::canShrinkSide(
                                         *sceneState, reg, ent, dir, true, 1);
                    const bool canGrow =
                        Core::Canvas::Slots::canGrowSide(*effectiveDef, dir);

                    ImGui::BeginDisabled(!canShrink);
                    if (ImGui::SmallButton("-")) {
                        actionSys->executeAction(
                            "scene.resize_port_side",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::ResizePortSidePayload{
                                .entityId = primaryId,
                                .direction = dir,
                                .delta = -1,
                                .allowDisconnect = true,
                            });
                    }
                    ImGui::EndDisabled();

                    ImGui::SameLine();

                    ImGui::BeginDisabled(!canGrow);
                    if (ImGui::SmallButton("+")) {
                        actionSys->executeAction(
                            "scene.resize_port_side",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::ResizePortSidePayload{
                                .entityId = primaryId,
                                .direction = dir,
                                .delta = 1,
                            });
                    }
                    ImGui::EndDisabled();
                    ImGui::PopID();
                };

                if (inDesc.isResizeable) {
                    drawResizeRow("Inputs",
                                  SimEngine::PortDirection::input,
                                  inDesc.portCount());
                }
                if (outDesc.isResizeable) {
                    drawResizeRow("Outputs",
                                  SimEngine::PortDirection::output,
                                  outDesc.portCount());
                }
            }

            // Collect port entities after Pin Counts so shrinking or growing a
            // side never leaves stale destroyed handles in these lists.
            const auto inputPorts = Core::Canvas::Slots::collectOrderedPorts(
                *sceneState, reg, ent, SimEngine::PortDirection::input);
            const auto outputPorts = Core::Canvas::Slots::collectOrderedPorts(
                *sceneState, reg, ent, SimEngine::PortDirection::output);

            if (effectiveDef->getBehaviorType() ==
                    SimEngine::ComponentBehaviorType::input &&
                !reg.all_of<ECS::Comps::ModuleBoundary>(ent) &&
                !outputPorts.empty() && actionSys) {
                ImGui::Separator();
                ImGui::TextDisabled("Input Controls");
                for (const entt::entity portEnt : outputPorts) {
                    if (!reg.valid(portEnt)) {
                        continue;
                    }
                    const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                    const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                    const auto *portLbl =
                        reg.try_get<ECS::Comps::Label>(portEnt);
                    const std::string ctrlLabel =
                        (portLbl && !portLbl->text.empty())
                            ? portLbl->text
                            : std::format("Out {}", port.idx);

                    ImGui::PushID(port.idx);
                    if (port.kind == SimEngine::SignalKind::digital) {
                        bool isHigh = cache && cache->state.getLogicState() ==
                                                   SimEngine::LogicState::high;
                        if (Widgets::CheckboxWithLabel(ctrlLabel.c_str(),
                                                       &isHigh)) {
                            actionSys->executeAction(
                                "sim.set_input_state",
                                Core::ActionSystem::ActionExecCtx::forScene(
                                    session, sceneState.get(), sceneId),
                                Actions::SetInputStatePayload{
                                    .entityId = primaryId,
                                    .portIdx = port.idx,
                                    .state = SimEngine::PortState::digital(
                                        isHigh ? SimEngine::LogicState::high
                                               : SimEngine::LogicState::low),
                                });
                        }
                    } else if (port.kind == SimEngine::SignalKind::scalar) {
                        auto &val = m_inputScalarBuffers[port.idx];
                        if (m_editingInputScalarPort != port.idx) {
                            val = cache ? cache->state.scalarValue : 0.0;
                        }
                        ImGui::InputDouble(
                            ctrlLabel.c_str(), &val, 0.0, 0.0, "%.4g");
                        if (ImGui::IsItemActive()) {
                            m_editingInputScalarPort = port.idx;
                        } else if (m_editingInputScalarPort == port.idx) {
                            m_editingInputScalarPort = -1;
                        }
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            actionSys->executeAction(
                                "sim.set_input_state",
                                Core::ActionSystem::ActionExecCtx::forScene(
                                    session, sceneState.get(), sceneId),
                                Actions::SetInputStatePayload{
                                    .entityId = primaryId,
                                    .portIdx = port.idx,
                                    .state = SimEngine::PortState::scalar(val),
                                });
                        }
                    } else if (port.kind == SimEngine::SignalKind::string) {
                        auto &buf = m_inputStrBuffers[port.idx];
                        if (m_editingInputStrPort != port.idx) {
                            buf = cache ? cache->state.stringValue : "";
                        }
                        Widgets::TextBox(ctrlLabel, buf);
                        if (ImGui::IsItemActive()) {
                            m_editingInputStrPort = port.idx;
                        } else if (m_editingInputStrPort == port.idx) {
                            m_editingInputStrPort = -1;
                        }
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            actionSys->executeAction(
                                "sim.set_input_state",
                                Core::ActionSystem::ActionExecCtx::forScene(
                                    session, sceneState.get(), sceneId),
                                Actions::SetInputStatePayload{
                                    .entityId = primaryId,
                                    .portIdx = port.idx,
                                    .state = SimEngine::PortState::string(buf),
                                });
                        }
                    }
                    ImGui::PopID();
                }
            }

            // Allow editing unconnected scalar/string input port values on
            // processing/math nodes directly from the inspector.
            if (effectiveDef->getBehaviorType() !=
                    SimEngine::ComponentBehaviorType::input &&
                effectiveDef->getBehaviorType() !=
                    SimEngine::ComponentBehaviorType::output &&
                !reg.all_of<ECS::Comps::ModuleBoundary>(ent) &&
                !inputPorts.empty() && actionSys) {
                std::vector<entt::entity> editableInputs;
                for (const entt::entity portEnt : inputPorts) {
                    if (!reg.valid(portEnt)) {
                        continue;
                    }
                    const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                    const auto *pc =
                        reg.try_get<ECS::Comps::PortConnections>(portEnt);
                    if (pc && !pc->connections.empty()) {
                        continue;
                    }
                    if (port.kind == SimEngine::SignalKind::scalar ||
                        port.kind == SimEngine::SignalKind::string) {
                        editableInputs.push_back(portEnt);
                    }
                }

                if (!editableInputs.empty()) {
                    ImGui::Separator();
                    ImGui::TextDisabled("Input Values");
                    for (const entt::entity portEnt : editableInputs) {
                        const auto &port = reg.get<ECS::Comps::Port>(portEnt);
                        const auto *cache =
                            reg.try_get<ECS::Comps::PortStateCache>(portEnt);
                        const auto *portLbl =
                            reg.try_get<ECS::Comps::Label>(portEnt);
                        const std::string ctrlLabel =
                            (portLbl && !portLbl->text.empty())
                                ? portLbl->text
                                : std::format("In {}", port.idx);

                        ImGui::PushID(10000 + port.idx);
                        if (port.kind == SimEngine::SignalKind::scalar) {
                            auto &val = m_portInputScalarBuffers[port.idx];
                            if (m_editingPortInputScalar != port.idx) {
                                val = cache ? cache->state.scalarValue : 0.0;
                            }
                            ImGui::InputDouble(
                                ctrlLabel.c_str(), &val, 0.0, 0.0, "%.4g");
                            if (ImGui::IsItemActive()) {
                                m_editingPortInputScalar = port.idx;
                            } else if (m_editingPortInputScalar == port.idx) {
                                m_editingPortInputScalar = -1;
                            }
                            if (ImGui::IsItemDeactivatedAfterEdit()) {
                                actionSys->executeAction(
                                    "sim.set_input_port_value",
                                    Core::ActionSystem::ActionExecCtx::forScene(
                                        session, sceneState.get(), sceneId),
                                    Actions::SetInputPortValuePayload{
                                        .entityId = primaryId,
                                        .portIdx = port.idx,
                                        .state =
                                            SimEngine::PortState::scalar(val),
                                    });
                            }
                        } else if (port.kind == SimEngine::SignalKind::string) {
                            auto &buf = m_portInputStrBuffers[port.idx];
                            if (m_editingPortInputStr != port.idx) {
                                buf = cache ? cache->state.stringValue : "";
                            }
                            Widgets::TextBox(ctrlLabel, buf);
                            if (ImGui::IsItemActive()) {
                                m_editingPortInputStr = port.idx;
                            } else if (m_editingPortInputStr == port.idx) {
                                m_editingPortInputStr = -1;
                            }
                            if (ImGui::IsItemDeactivatedAfterEdit()) {
                                actionSys->executeAction(
                                    "sim.set_input_port_value",
                                    Core::ActionSystem::ActionExecCtx::forScene(
                                        session, sceneState.get(), sceneId),
                                    Actions::SetInputPortValuePayload{
                                        .entityId = primaryId,
                                        .portIdx = port.idx,
                                        .state =
                                            SimEngine::PortState::string(buf),
                                    });
                            }
                        }
                        ImGui::PopID();
                    }
                }
            }

            if (const auto ext =
                    Core::Canvas::ComponentExtensionRegistry::instance()
                        .findForCompDef(effectiveDef->getName());
                ext && ext->drawProperties) {
                auto collectStates =
                    [&](const std::vector<entt::entity> &ports) {
                        std::vector<SimEngine::PortState> states;
                        states.reserve(ports.size());
                        for (const entt::entity pEnt : ports) {
                            if (!reg.valid(pEnt)) {
                                states.emplace_back();
                                continue;
                            }
                            if (const auto *cache =
                                    reg.try_get<ECS::Comps::PortStateCache>(
                                        pEnt)) {
                                states.push_back(cache->state);
                            } else {
                                states.emplace_back();
                            }
                        }
                        return states;
                    };

                const auto *entLabel = reg.try_get<ECS::Comps::Label>(ent);
                Core::Canvas::NodePropertiesCtx propCtx{
                    .entityId = primaryId,
                    .simId = handle->simId,
                    .sceneId = sceneId,
                    .compDef = effectiveDef,
                    .name = (entLabel && !entLabel->text.empty())
                                ? entLabel->text
                                : effectiveDef->getName(),
                    .inputStates = collectStates(inputPorts),
                    .outputStates = collectStates(outputPorts),
                };
                ImGui::Separator();
                ext->drawProperties(propCtx);
            }

            if (!inputPorts.empty() || !outputPorts.empty()) {
                const bool portsEditable =
                    reg.any_of<ECS::Comps::Module, ECS::Comps::ModuleBoundary>(
                        ent);
                ImGui::Separator();
                ImGui::TextDisabled("Ports");
                if (ImGui::BeginTable("PortTable",
                                      3,
                                      ImGuiTableFlags_Borders |
                                          ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn(
                        "Dir", ImGuiTableColumnFlags_WidthFixed, 34.f);
                    ImGui::TableSetupColumn("Port");
                    ImGui::TableSetupColumn("State");
                    ImGui::TableHeadersRow();

                    auto drawPortRows =
                        [&](const char *dirTag,
                            const std::vector<entt::entity> &ports) {
                            for (const entt::entity pEnt : ports) {
                                if (!reg.valid(pEnt)) {
                                    continue;
                                }
                                const auto &port =
                                    reg.get<ECS::Comps::Port>(pEnt);
                                const auto *pLbl =
                                    reg.try_get<ECS::Comps::Label>(pEnt);
                                const auto *cache =
                                    reg.try_get<ECS::Comps::PortStateCache>(
                                        pEnt);
                                const std::string pName =
                                    (pLbl && !pLbl->text.empty())
                                        ? pLbl->text
                                        : std::format("#{}", port.idx);
                                const std::string stateTxt =
                                    cache ? Core::Canvas::formatPortState(
                                                cache->state,
                                                Core::Canvas::PortStateFormat::
                                                    verbose)
                                          : "--";

                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0);
                                ImGui::AlignTextToFramePadding();
                                ImGui::TextUnformatted(dirTag);
                                ImGui::TableSetColumnIndex(1);
                                if (portsEditable && actionSys && pLbl &&
                                    reg.all_of<ECS::Comps::Id>(pEnt)) {
                                    const UUID portId =
                                        reg.get<ECS::Comps::Id>(pEnt).id;
                                    auto &buf = m_portLabelBuffers[portId];
                                    if (m_editingPortLabelId != portId) {
                                        buf = pLbl->text;
                                    }
                                    ImGui::PushID(dirTag);
                                    ImGui::PushID(port.idx);
                                    ImGui::SetNextItemWidth(-FLT_MIN);
                                    Widgets::TextBox("##PortLabel", buf);
                                    if (ImGui::IsItemActive()) {
                                        m_editingPortLabelId = portId;
                                    } else if (m_editingPortLabelId == portId) {
                                        m_editingPortLabelId = UUID::null;
                                    }
                                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                                        actionSys->executeAction(
                                            "scene.rename_entity",
                                            Core::ActionSystem::ActionExecCtx::
                                                forScene(session,
                                                         sceneState.get(),
                                                         sceneId),
                                            Actions::RenameEntityPayload{
                                                .entityId = portId,
                                                .name = buf,
                                            });
                                    }
                                    ImGui::PopID();
                                    ImGui::PopID();
                                } else {
                                    ImGui::TextUnformatted(pName.c_str());
                                }
                                ImGui::TableSetColumnIndex(2);
                                ImGui::AlignTextToFramePadding();
                                ImGui::TextUnformatted(stateTxt.c_str());
                            }
                        };
                    drawPortRows("IN", inputPorts);
                    drawPortRows("OUT", outputPorts);
                    ImGui::EndTable();
                }
            }
        }

        // Connection routing, color, and custom segment reset.
        if (auto *conn = reg.try_get<ECS::Comps::Connection>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Connection");

            const char *modeItems[] = {"Orthogonal", "Bezier"};
            int modeIdx =
                conn->routeMode == ECS::Comps::WireRouteMode::bezier ? 1 : 0;
            if (ImGui::Combo("Route Mode", &modeIdx, modeItems, 2) &&
                actionSys) {
                const auto nextMode =
                    modeIdx == 1 ? ECS::Comps::WireRouteMode::bezier
                                 : ECS::Comps::WireRouteMode::orthogonal;
                actionSys->executeAction(
                    "scene.set_connection_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetConnectionStylePayload{
                        .connectionId = primaryId,
                        .routeMode = nextMode,
                    });
            }

            bool useCustomColor = conn->useCustomColor;
            if (Widgets::CheckboxWithLabel("Use Custom Color",
                                           &useCustomColor) &&
                actionSys) {
                actionSys->executeAction(
                    "scene.set_connection_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetConnectionStylePayload{
                        .connectionId = primaryId,
                        .useCustomColor = useCustomColor,
                    });
            }

            if (conn->useCustomColor) {
                const glm::vec4 beforeColor = conn->customColor;
                float colArr[4] = {conn->customColor.x,
                                   conn->customColor.y,
                                   conn->customColor.z,
                                   conn->customColor.w};
                const bool changed = ImGui::ColorEdit4("Color", colArr);
                if (ImGui::IsItemActivated()) {
                    m_editingConnColor = true;
                    m_editStartConnColor = beforeColor;
                }
                if (changed) {
                    conn->customColor = {
                        colArr[0], colArr[1], colArr[2], colArr[3]};
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && m_editingConnColor &&
                    actionSys) {
                    const glm::vec4 nextColor = conn->customColor;
                    conn->customColor = m_editStartConnColor;
                    m_editingConnColor = false;
                    actionSys->executeAction(
                        "scene.set_connection_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetConnectionStylePayload{
                            .connectionId = primaryId,
                            .customColor = nextColor,
                        });
                } else if (!ImGui::IsItemActive() && m_editingConnColor) {
                    conn->customColor = m_editStartConnColor;
                    m_editingConnColor = false;
                }
            }

            if (conn->hasCustomSegments && actionSys) {
                if (ImGui::Button("Reset Custom Segments")) {
                    actionSys->executeAction(
                        "scene.set_connection_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetConnectionStylePayload{
                            .connectionId = primaryId,
                            .resetCustomSegments = true,
                        });
                }
            }

            ImGui::Text("Joints: %zu", conn->joints.size());
        }

        // Connection joint details.
        if (const auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Wire Joint");
            ImGui::Text("Segment Index: %u", joint->segIdx);
            ImGui::Text("Ratio (t): %.2f", joint->t);
            ImGui::Text("Branch Wires: %zu", joint->branchConnections.size());
        }

        // Port probe target, detach action, and live sample history table.
        if (const auto *probe = reg.try_get<ECS::Comps::PortProbe>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Port Probe");

            const std::string targetDesc =
                describeProbedTarget(*sceneState, reg, probe->probedPortId);
            ImGui::Text("Target: %s", targetDesc.c_str());

            if (probe->probedPortId != UUID::null) {
                const entt::entity pEnt =
                    sceneState->findEntity(probe->probedPortId);
                if (pEnt != entt::null && reg.valid(pEnt)) {
                    if (const auto *cache =
                            reg.try_get<ECS::Comps::PortStateCache>(pEnt)) {
                        const std::string liveTxt =
                            Core::Canvas::formatPortState(
                                cache->state,
                                Core::Canvas::PortStateFormat::verbose);
                        ImGui::Text("Live Value: %s", liveTxt.c_str());
                    }
                }
                if (actionSys && ImGui::Button("Detach")) {
                    actionSys->executeAction(
                        "scene.attach_probe",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::AttachProbePayload{
                            .probeId = primaryId,
                            .portId = UUID::null,
                        });
                }
            }

            if (const auto *hist =
                    reg.try_get<ECS::Comps::PortProbeHistory>(ent);
                hist && !hist->samples.empty()) {
                ImGui::Spacing();
                ImGui::TextDisabled("Recent Transitions (%zu)",
                                    hist->samples.size());
                if (ImGui::BeginTable("ProbeHistoryTable",
                                      2,
                                      ImGuiTableFlags_Borders |
                                          ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Time");
                    ImGui::TableSetupColumn("Value");
                    ImGui::TableHeadersRow();

                    size_t shown = 0;
                    for (auto it = hist->samples.rbegin();
                         it != hist->samples.rend() && shown < 20;
                         ++it, ++shown) {
                        const double sec =
                            std::chrono::duration<double>(it->time).count();
                        const std::string valTxt =
                            Core::Canvas::formatPortState(
                                it->state,
                                Core::Canvas::PortStateFormat::verbose);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::Text("%.4f s", sec);
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(valTxt.c_str());
                    }
                    ImGui::EndTable();
                }
            }
        }

        // Non-sim TextNode properties.
        if (auto *textNode = reg.try_get<ECS::Comps::TextNode>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Text");

            if (!m_editingTextContent) {
                m_textContentBuffer = textNode->text;
            }
            Widgets::TextBox("Content", m_textContentBuffer);
            m_editingTextContent = ImGui::IsItemActive();
            if (ImGui::IsItemDeactivatedAfterEdit() && actionSys &&
                m_textContentBuffer != textNode->text) {
                actionSys->executeAction(
                    "scene.set_text_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetTextStylePayload{
                        .entityId = primaryId,
                        .text = m_textContentBuffer,
                    });
            }

            const float beforeSize = textNode->fontSize;
            float fontSize = textNode->fontSize;
            const bool sizeChanged = ImGui::DragFloat(
                "Font Size", &fontSize, 0.5f, 6.f, 96.f, "%.1f");
            if (ImGui::IsItemActivated()) {
                m_draggingTextFontSize = true;
                m_dragStartTextFontSize = beforeSize;
            }
            if (sizeChanged) {
                textNode->fontSize = std::clamp(fontSize, 6.f, 96.f);
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && m_draggingTextFontSize &&
                actionSys) {
                const float nextSize = textNode->fontSize;
                textNode->fontSize = m_dragStartTextFontSize;
                m_draggingTextFontSize = false;
                actionSys->executeAction(
                    "scene.set_text_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetTextStylePayload{
                        .entityId = primaryId,
                        .fontSize = nextSize,
                    });
            } else if (!ImGui::IsItemActive() && m_draggingTextFontSize) {
                textNode->fontSize = m_dragStartTextFontSize;
                m_draggingTextFontSize = false;
            }

            bool useTheme = textNode->useThemeColor;
            if (Widgets::CheckboxWithLabel("Use Theme Color", &useTheme) &&
                actionSys) {
                actionSys->executeAction(
                    "scene.set_text_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetTextStylePayload{
                        .entityId = primaryId,
                        .useThemeColor = useTheme,
                    });
            }

            if (!textNode->useThemeColor) {
                const glm::vec4 beforeCol = textNode->color;
                float colArr[4] = {textNode->color.x,
                                   textNode->color.y,
                                   textNode->color.z,
                                   textNode->color.w};
                const bool colChanged = ImGui::ColorEdit4("Text Color", colArr);
                if (ImGui::IsItemActivated()) {
                    m_editingTextColor = true;
                    m_editStartTextColor = beforeCol;
                }
                if (colChanged) {
                    textNode->color = {
                        colArr[0], colArr[1], colArr[2], colArr[3]};
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && m_editingTextColor &&
                    actionSys) {
                    const glm::vec4 nextCol = textNode->color;
                    textNode->color = m_editStartTextColor;
                    m_editingTextColor = false;
                    actionSys->executeAction(
                        "scene.set_text_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetTextStylePayload{
                            .entityId = primaryId,
                            .color = nextCol,
                        });
                } else if (!ImGui::IsItemActive() && m_editingTextColor) {
                    textNode->color = m_editStartTextColor;
                    m_editingTextColor = false;
                }
            }
        }

        // Non-sim GroupNode properties.
        if (auto *groupNode = reg.try_get<ECS::Comps::GroupNode>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Group Frame");
            ImGui::Text("Members: %zu", groupNode->memberIds.size());

            {
                const glm::vec4 beforeFill = groupNode->color;
                float colArr[4] = {groupNode->color.x,
                                   groupNode->color.y,
                                   groupNode->color.z,
                                   groupNode->color.w};
                const bool changed = ImGui::ColorEdit4("Fill Color", colArr);
                if (ImGui::IsItemActivated()) {
                    m_editingGroupColor = true;
                    m_editStartGroupColor = beforeFill;
                }
                if (changed) {
                    groupNode->color = {
                        colArr[0], colArr[1], colArr[2], colArr[3]};
                }
                if (ImGui::IsItemDeactivatedAfterEdit() &&
                    m_editingGroupColor && actionSys) {
                    const glm::vec4 nextCol = groupNode->color;
                    groupNode->color = m_editStartGroupColor;
                    m_editingGroupColor = false;
                    actionSys->executeAction(
                        "scene.set_group_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetGroupStylePayload{
                            .entityId = primaryId,
                            .color = nextCol,
                        });
                } else if (!ImGui::IsItemActive() && m_editingGroupColor) {
                    groupNode->color = m_editStartGroupColor;
                    m_editingGroupColor = false;
                }
            }

            {
                const glm::vec4 beforeBorder = groupNode->borderColor;
                float colArr[4] = {groupNode->borderColor.x,
                                   groupNode->borderColor.y,
                                   groupNode->borderColor.z,
                                   groupNode->borderColor.w};
                const bool changed = ImGui::ColorEdit4("Border Color", colArr);
                if (ImGui::IsItemActivated()) {
                    m_editingGroupBorderColor = true;
                    m_editStartGroupBorderColor = beforeBorder;
                }
                if (changed) {
                    groupNode->borderColor = {
                        colArr[0], colArr[1], colArr[2], colArr[3]};
                }
                if (ImGui::IsItemDeactivatedAfterEdit() &&
                    m_editingGroupBorderColor && actionSys) {
                    const glm::vec4 nextCol = groupNode->borderColor;
                    groupNode->borderColor = m_editStartGroupBorderColor;
                    m_editingGroupBorderColor = false;
                    actionSys->executeAction(
                        "scene.set_group_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetGroupStylePayload{
                            .entityId = primaryId,
                            .borderColor = nextCol,
                        });
                } else if (!ImGui::IsItemActive() &&
                           m_editingGroupBorderColor) {
                    groupNode->borderColor = m_editStartGroupBorderColor;
                    m_editingGroupBorderColor = false;
                }
            }

            {
                const float beforePad = groupNode->padding;
                float pad = groupNode->padding;
                const bool changed =
                    ImGui::DragFloat("Padding", &pad, 0.5f, 4.f, 80.f, "%.1f");
                if (ImGui::IsItemActivated()) {
                    m_draggingGroupPadding = true;
                    m_dragStartGroupPadding = beforePad;
                }
                if (changed) {
                    groupNode->padding = std::clamp(pad, 4.f, 80.f);
                }
                if (ImGui::IsItemDeactivatedAfterEdit() &&
                    m_draggingGroupPadding && actionSys) {
                    const float nextPad = groupNode->padding;
                    groupNode->padding = m_dragStartGroupPadding;
                    m_draggingGroupPadding = false;
                    actionSys->executeAction(
                        "scene.set_group_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetGroupStylePayload{
                            .entityId = primaryId,
                            .padding = nextPad,
                        });
                } else if (!ImGui::IsItemActive() && m_draggingGroupPadding) {
                    groupNode->padding = m_dragStartGroupPadding;
                    m_draggingGroupPadding = false;
                }
            }

            if (!groupNode->memberIds.empty() && actionSys &&
                ImGui::Button("Clear Members")) {
                actionSys->executeAction(
                    "scene.set_group_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetGroupStylePayload{
                        .entityId = primaryId,
                        .clearMembers = true,
                    });
            }
        }

        // Non-sim ImageNode properties.
        if (auto *imgNode = reg.try_get<ECS::Comps::ImageNode>(ent)) {
            ImGui::Separator();
            ImGui::TextDisabled("Image");

            if (imgNode->width > 0 && imgNode->height > 0) {
                ImGui::Text(
                    "Source: %u x %u px", imgNode->width, imgNode->height);
            } else {
                ImGui::TextDisabled("No image loaded");
            }

            if (actionSys && ImGui::Button("Load Image...")) {
                const std::string path = Dialogs::showOpenFileDialog(
                    "Select Image",
                    {"Image Files",
                     "*.png *.jpg *.jpeg *.bmp *.tga",
                     "All Files",
                     "*.*"});
                if (!path.empty() && std::filesystem::exists(path)) {
                    int w = 0;
                    int h = 0;
                    int ch = 0;
                    if (stbi_uc *pixels =
                            stbi_load(path.c_str(), &w, &h, &ch, 4)) {
                        const auto uw = static_cast<uint32_t>(std::max(0, w));
                        const auto uh = static_cast<uint32_t>(std::max(0, h));
                        const bool validDims =
                            uw > 0u && uh > 0u &&
                            static_cast<size_t>(uw) <=
                                (std::numeric_limits<size_t>::max() / 4u) /
                                    static_cast<size_t>(uh);
                        if (validDims) {
                            const size_t byteCount = static_cast<size_t>(uw) *
                                                     static_cast<size_t>(uh) *
                                                     4u;
                            std::vector<uint8_t> rgba(pixels,
                                                      pixels + byteCount);
                            const std::string fileName =
                                std::filesystem::path(path).filename().string();
                            actionSys->executeAction(
                                "scene.set_image_data",
                                Core::ActionSystem::ActionExecCtx::forScene(
                                    session, sceneState.get(), sceneId),
                                Actions::SetImageDataPayload{
                                    .entityId = primaryId,
                                    .width = uw,
                                    .height = uh,
                                    .rgba8 = std::move(rgba),
                                    .name = fileName.empty()
                                                ? std::nullopt
                                                : std::optional<std::string>(
                                                      fileName),
                                });
                        }
                        stbi_image_free(pixels);
                    } else {
                        BESS_ERROR(
                            "[PropertiesPanel] Failed to load image {}: {}",
                            path,
                            stbi_failure_reason());
                    }
                }
            }

            bool keepAspect = imgNode->maintainAspectRatio;
            if (Widgets::CheckboxWithLabel("Maintain Aspect Ratio",
                                           &keepAspect) &&
                actionSys) {
                actionSys->executeAction(
                    "scene.set_image_style",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId),
                    Actions::SetImageStylePayload{
                        .entityId = primaryId,
                        .maintainAspectRatio = keepAspect,
                    });
            }

            if (auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                const glm::vec2 beforeScale = tf->scale;
                float sizeArr[2] = {tf->scale.x, tf->scale.y};
                const bool changed = ImGui::DragFloat2(
                    "Size", sizeArr, 1.f, 16.f, 4096.f, "%.1f");
                if (ImGui::IsItemActivated()) {
                    m_draggingImageScale = true;
                    m_dragStartImageScale = beforeScale;
                }
                if (changed) {
                    glm::vec2 nextScale{
                        std::max(16.f, sizeArr[0]),
                        std::max(16.f, sizeArr[1]),
                    };
                    if (imgNode->maintainAspectRatio && imgNode->width > 0 &&
                        imgNode->height > 0) {
                        const float aspect =
                            static_cast<float>(imgNode->width) /
                            static_cast<float>(imgNode->height);
                        const float dx = std::abs(nextScale.x - beforeScale.x);
                        const float dy = std::abs(nextScale.y - beforeScale.y);
                        if (dx >= dy) {
                            nextScale.y = std::max(16.f, nextScale.x / aspect);
                        } else {
                            nextScale.x = std::max(16.f, nextScale.y * aspect);
                        }
                    }
                    tf->scale = nextScale;
                }
                if (ImGui::IsItemDeactivatedAfterEdit() &&
                    m_draggingImageScale && actionSys) {
                    const glm::vec2 nextScale = tf->scale;
                    tf->scale = m_dragStartImageScale;
                    m_draggingImageScale = false;
                    actionSys->executeAction(
                        "scene.set_image_style",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SetImageStylePayload{
                            .entityId = primaryId,
                            .scale = nextScale,
                        });
                } else if (!ImGui::IsItemActive() && m_draggingImageScale) {
                    tf->scale = m_dragStartImageScale;
                    m_draggingImageScale = false;
                }
            }
        }

        // In-canvas MonitorNode oscilloscope inspector.
        if (auto *mon = reg.try_get<ECS::Comps::MonitorNode>(ent)) {
            namespace MonOps = Core::Canvas::MonitorOps;
            ImGui::Separator();
            ImGui::TextDisabled("Monitor Scope");

            auto execMonitorUpdate =
                [&](const Actions::UpdateMonitorPayload &payload) {
                    if (!actionSys) {
                        return;
                    }
                    actionSys->executeAction(
                        "scene.monitor_update",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        payload);
                };

            {
                float tScale = mon->timeScale;
                const bool changed = ImGui::DragFloat("Time Zoom",
                                                      &tScale,
                                                      0.05f,
                                                      MonOps::kMinTimeScale,
                                                      MonOps::kMaxTimeScale,
                                                      "%.2fx");
                handleDragEdit(changed,
                               m_draggingMonitorTimeScale,
                               m_dragStartMonitorTimeScale,
                               mon->timeScale,
                               MonOps::sanitizeTimeScale(tScale),
                               [&](float nextScale) {
                                   execMonitorUpdate(
                                       Actions::UpdateMonitorPayload{
                                           .monitorId = primaryId,
                                           .timeScale = nextScale,
                                       });
                               });
            }

            {
                float vScale = mon->voltageScale;
                const bool changed = ImGui::DragFloat("Value Zoom",
                                                      &vScale,
                                                      0.05f,
                                                      MonOps::kMinVoltageScale,
                                                      MonOps::kMaxVoltageScale,
                                                      "%.2fx");
                handleDragEdit(changed,
                               m_draggingMonitorVoltageScale,
                               m_dragStartMonitorVoltageScale,
                               mon->voltageScale,
                               MonOps::sanitizeVoltageScale(vScale),
                               [&](float nextScale) {
                                   execMonitorUpdate(
                                       Actions::UpdateMonitorPayload{
                                           .monitorId = primaryId,
                                           .voltageScale = nextScale,
                                       });
                               });
            }

            if (auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                float sizeArr[2] = {tf->scale.x, tf->scale.y};
                const bool changed =
                    ImGui::DragFloat2("Size",
                                      sizeArr,
                                      1.f,
                                      MonOps::kMinMonitorHeight,
                                      4096.f,
                                      "%.0f");
                const glm::vec2 clamped{
                    std::clamp(sizeArr[0], MonOps::kMinMonitorWidth, 4096.f),
                    std::clamp(sizeArr[1], MonOps::kMinMonitorHeight, 4096.f),
                };
                handleDragEdit(
                    changed,
                    m_draggingMonitorScale,
                    m_dragStartMonitorScale,
                    tf->scale,
                    clamped,
                    [&](const glm::vec2 &nextScale) {
                        if (!actionSys) {
                            return;
                        }
                        actionSys->executeAction(
                            "scene.set_transform",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::SetTransformPayload{
                                .entityId = primaryId,
                                .position = tf->position,
                                .scale = nextScale,
                            });
                    });
            }

            bool followLatest = mon->followLatest;
            if (Widgets::CheckboxWithLabel("Live Follow", &followLatest)) {
                execMonitorUpdate(Actions::UpdateMonitorPayload{
                    .monitorId = primaryId,
                    .followLatest = followLatest,
                });
            }

            bool showGrid = mon->showGrid;
            if (Widgets::CheckboxWithLabel("Show Grid", &showGrid)) {
                execMonitorUpdate(Actions::UpdateMonitorPayload{
                    .monitorId = primaryId,
                    .showGrid = showGrid,
                });
            }

            bool showLegend = mon->showLegend;
            if (Widgets::CheckboxWithLabel("Show Legend", &showLegend)) {
                execMonitorUpdate(Actions::UpdateMonitorPayload{
                    .monitorId = primaryId,
                    .showLegend = showLegend,
                });
            }

            bool showLinks = mon->showProbeLinks;
            if (Widgets::CheckboxWithLabel("Show Probe Links", &showLinks)) {
                execMonitorUpdate(Actions::UpdateMonitorPayload{
                    .monitorId = primaryId,
                    .showProbeLinks = showLinks,
                });
            }

            if (actionSys && ImGui::Button("Reset View")) {
                execMonitorUpdate(Actions::UpdateMonitorPayload{
                    .monitorId = primaryId,
                    .resetView = true,
                });
            }
            if (actionSys && !mon->probedPortIds.empty()) {
                ImGui::SameLine();
                if (ImGui::Button("Clear Traces")) {
                    execMonitorUpdate(Actions::UpdateMonitorPayload{
                        .monitorId = primaryId,
                        .clearPorts = true,
                    });
                }
            }

            ImGui::Separator();
            ImGui::TextDisabled("Probed Signals (%zu)",
                                mon->probedPortIds.size());
            if (mon->probedPortIds.empty()) {
                ImGui::TextDisabled("Drag a wire from any port onto this node");
            } else {
                const auto *cache =
                    reg.try_get<ECS::Comps::MonitorTraceCache>(ent);
                UUID pendingToggleHide = UUID::null;
                UUID pendingRemove = UUID::null;
                size_t idx = 0;

                for (const UUID &portId : mon->probedPortIds) {
                    const auto c = MonOps::traceColorForIndex(idx);
                    const bool isHidden = mon->hiddenPortIds.contains(portId);
                    const std::string pName =
                        MonOps::portDisplayName(*sceneState, reg, portId);

                    std::string valTxt = isHidden ? "hidden" : "--";
                    if (!isHidden && cache) {
                        if (const auto it = cache->traces.find(portId);
                            it != cache->traces.end() &&
                            !it->second.samples.empty()) {
                            valTxt = MonOps::formatTraceValue(
                                it->second.samples.back().second,
                                it->second.isDigital);
                        }
                    }

                    ImGui::PushID(static_cast<int>(idx));
                    ImGui::ColorButton(
                        "##swatch",
                        ImVec4(c.r, c.g, c.b, isHidden ? 0.35f : 1.f),
                        ImGuiColorEditFlags_NoTooltip |
                            ImGuiColorEditFlags_NoPicker |
                            ImGuiColorEditFlags_NoDragDrop,
                        ImVec2(12.f, 12.f));
                    ImGui::SameLine();
                    if (isHidden) {
                        ImGui::TextDisabled(
                            "%s (%s)", pName.c_str(), valTxt.c_str());
                    } else {
                        ImGui::Text("%s (%s)", pName.c_str(), valTxt.c_str());
                    }
                    if (actionSys) {
                        ImGui::SameLine();
                        if (ImGui::SmallButton(isHidden ? "Show" : "Hide")) {
                            pendingToggleHide = portId;
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X")) {
                            pendingRemove = portId;
                        }
                    }
                    ImGui::PopID();
                    ++idx;
                }

                if (pendingToggleHide != UUID::null) {
                    execMonitorUpdate(Actions::UpdateMonitorPayload{
                        .monitorId = primaryId,
                        .toggleHiddenPortId = pendingToggleHide,
                    });
                } else if (actionSys && pendingRemove != UUID::null) {
                    actionSys->executeAction(
                        "scene.monitor_remove_port",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::MonitorPortPayload{
                            .monitorId = primaryId,
                            .portId = pendingRemove,
                        });
                }
            }
        }
    }
} // namespace Bess::UI
