#include "ui/ui_main/properties_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/helpers.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/widgets/m_widgets.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <imgui.h>
#include <vector>

namespace Bess::UI {
    static constexpr auto windowName = Common::Helpers::concat(
        Icons::CodIcons::SYMBOL_PROPERTY, "  Properties");

    namespace {
        namespace ECS = Core::Canvas::ECS;
        namespace Actions = Core::ActionSystem::Actions;

        std::string describeProbedTarget(
            const Core::Canvas::ISceneState &sceneState,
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
                        return std::format("{} :: {}", ownerLbl->text, portName);
                    }
                }
            }
            return portName;
        }
    } // namespace

    PropertiesPanel::PropertiesPanel() : Panel(std::string(windowName.data())) {
        m_defaultDock = Dock::right;
        m_visible = true;
    }

    void PropertiesPanel::resetEditBuffers(
        Core::Canvas::ISceneState *sceneState, const UUID &nextEntityId) {
        if (sceneState && m_editingEntityId != UUID::null &&
            (m_draggingPos || m_editingConnColor)) {
            auto &reg = sceneState->getRegistry();
            const entt::entity prevEnt =
                sceneState->findEntity(m_editingEntityId);
            if (prevEnt != entt::null && reg.valid(prevEnt)) {
                if (m_draggingPos) {
                    if (auto *tf = reg.try_get<ECS::Comps::Transform>(prevEnt)) {
                        tf->position = m_dragStartPos;
                    }
                }
                if (m_editingConnColor) {
                    if (auto *conn =
                            reg.try_get<ECS::Comps::Connection>(prevEnt)) {
                        conn->customColor = m_editStartConnColor;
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
        auto driverV2 = session->hasSubSystem<Core::SceneDriverV2>()
                            ? session->getSubSystem<Core::SceneDriverV2>()
                            : nullptr;
        auto activeScene = driverV2 ? driverV2->getActiveScene() : nullptr;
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
                const auto wrapCtx = Core::ActionSystem::ActionExecCtx::forScene(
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
        if (auto *tf = reg.try_get<ECS::Comps::Transform>(ent);
            tf && !reg.all_of<ECS::Comps::Connection>(ent)) {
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
                    driverV2->getSceneWithId(mod->innerSceneId);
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

        // Simulation component metadata, interactive inputs, and live port table.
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

                    const bool canShrink = count > 1 &&
                                           Core::Canvas::SlotsV2::canShrinkSide(
                                               *sceneState, reg, ent, dir, true, 1);
                    const bool canGrow =
                        Core::Canvas::SlotsV2::canGrowSide(*effectiveDef, dir);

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
                    drawResizeRow(
                        "Inputs", SimEngine::PortDirection::input, inDesc.portCount());
                }
                if (outDesc.isResizeable) {
                    drawResizeRow("Outputs",
                                  SimEngine::PortDirection::output,
                                  outDesc.portCount());
                }
            }

            // Collect port entities after Pin Counts so shrinking or growing a
            // side never leaves stale destroyed handles in these lists.
            const auto inputPorts = Core::Canvas::SlotsV2::collectOrderedPorts(
                *sceneState, reg, ent, SimEngine::PortDirection::input);
            const auto outputPorts = Core::Canvas::SlotsV2::collectOrderedPorts(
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
                        bool isHigh =
                            cache && cache->state.getLogicState() ==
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

            if (!inputPorts.empty() || !outputPorts.empty()) {
                ImGui::Separator();
                ImGui::TextDisabled("Ports");
                if (ImGui::BeginTable(
                        "V2PortTable",
                        3,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Dir",
                                            ImGuiTableColumnFlags_WidthFixed,
                                            34.f);
                    ImGui::TableSetupColumn("Port");
                    ImGui::TableSetupColumn("State");
                    ImGui::TableHeadersRow();

                    auto drawPortRows = [&](const char *dirTag,
                                            const std::vector<entt::entity>
                                                &ports) {
                        for (const entt::entity pEnt : ports) {
                            if (!reg.valid(pEnt)) {
                                continue;
                            }
                            const auto &port = reg.get<ECS::Comps::Port>(pEnt);
                            const auto *pLbl =
                                reg.try_get<ECS::Comps::Label>(pEnt);
                            const auto *cache =
                                reg.try_get<ECS::Comps::PortStateCache>(pEnt);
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
                            ImGui::TextUnformatted(dirTag);
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextUnformatted(pName.c_str());
                            ImGui::TableSetColumnIndex(2);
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
                const auto nextMode = modeIdx == 1
                                          ? ECS::Comps::WireRouteMode::bezier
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
                if (ImGui::BeginTable(
                        "ProbeHistoryTable",
                        2,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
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
    }
} // namespace Bess::UI
