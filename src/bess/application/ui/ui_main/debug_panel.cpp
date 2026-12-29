#include "debug_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/bess_uuid.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "simulation_engine.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"
#include "ui/widgets/m_widgets.h"

#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace Bess::UI {
    namespace {
        namespace ECS = Core::Canvas::ECS;

        std::string entityDisplayName(const entt::registry &reg,
                                      entt::entity ent) {
            if (const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                lbl && !lbl->text.empty()) {
                return lbl->text;
            }
            if (const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                handle && handle->def) {
                return handle->def->getName();
            }
            if (reg.all_of<ECS::Comps::Connection>(ent)) {
                return "Connection";
            }
            if (reg.all_of<ECS::Comps::ConnectionJoint>(ent)) {
                return "ConnectionJoint";
            }
            if (reg.all_of<ECS::Comps::PortProbe>(ent)) {
                return "PortProbe";
            }
            if (reg.all_of<ECS::Comps::GroupNode>(ent)) {
                return "GroupNode";
            }
            if (reg.all_of<ECS::Comps::TextNode>(ent)) {
                return "TextNode";
            }
            if (reg.all_of<ECS::Comps::ImageNode>(ent)) {
                return "ImageNode";
            }
            if (reg.all_of<ECS::Comps::MonitorNode>(ent)) {
                return "MonitorNode";
            }
            if (reg.all_of<ECS::Comps::Port>(ent)) {
                return "Port";
            }
            return "Entity";
        }

        const char *behaviorTypeName(SimEngine::ComponentBehaviorType type) {
            switch (type) {
            case SimEngine::ComponentBehaviorType::input:
                return "Input";
            case SimEngine::ComponentBehaviorType::output:
                return "Output";
            case SimEngine::ComponentBehaviorType::none:
            default:
                return "Logic/Processing";
            }
        }

        void drawEntityRelations(Core::Canvas::ISceneState &sceneState,
                                 entt::entity ent) {
            const auto &reg = sceneState.getRegistry();

            if (const auto *children = reg.try_get<ECS::Comps::Children>(ent);
                children && !children->children.empty()) {
                if (Widgets::TreeNode(
                        101,
                        std::format("Children ({})",
                                    children->children.size()))) {
                    ImGui::Indent();
                    for (const UUID &childId : children->children) {
                        const entt::entity cEnt =
                            sceneState.findEntity(childId);
                        if (cEnt == entt::null || !reg.valid(cEnt)) {
                            ImGui::BulletText("Missing (%lu)",
                                              static_cast<uint64_t>(childId));
                            continue;
                        }
                        const auto name = entityDisplayName(reg, cEnt);
                        if (const auto *port =
                                reg.try_get<ECS::Comps::Port>(cEnt)) {
                            const char *dir =
                                port->dir == SimEngine::PortDirection::input
                                    ? "IN"
                                    : "OUT";
                            const auto *pc =
                                reg.try_get<ECS::Comps::PortConnections>(cEnt);
                            const size_t connCount =
                                pc ? pc->connections.size() : 0u;
                            ImGui::BulletText("%s [%s %d] (%lu) - %zu conns",
                                              name.c_str(),
                                              dir,
                                              port->idx,
                                              static_cast<uint64_t>(childId),
                                              connCount);
                        } else {
                            ImGui::BulletText("%s (%lu)",
                                              name.c_str(),
                                              static_cast<uint64_t>(childId));
                        }
                    }
                    ImGui::Unindent();
                    ImGui::TreePop();
                }
            }

            if (const auto *conn = reg.try_get<ECS::Comps::Connection>(ent)) {
                ImGui::BulletText("Start Port: %lu",
                                  static_cast<uint64_t>(conn->startPortId));
                ImGui::BulletText("End Port: %lu",
                                  static_cast<uint64_t>(conn->endPortId));
                ImGui::BulletText("Custom Segments: %s (%zu) | Joints: %zu",
                                  conn->hasCustomSegments ? "yes" : "no",
                                  conn->segments.size(),
                                  conn->joints.size());
            }

            if (const auto *grp = reg.try_get<ECS::Comps::GroupNode>(ent)) {
                if (Widgets::TreeNode(
                        102,
                        std::format("Group Members ({})",
                                    grp->memberIds.size()))) {
                    ImGui::Indent();
                    for (const UUID &mId : grp->memberIds) {
                        const entt::entity mEnt = sceneState.findEntity(mId);
                        const std::string name =
                            (mEnt != entt::null && reg.valid(mEnt))
                                ? entityDisplayName(reg, mEnt)
                                : "Missing";
                        ImGui::BulletText("%s (%lu)",
                                          name.c_str(),
                                          static_cast<uint64_t>(mId));
                    }
                    ImGui::Unindent();
                    ImGui::TreePop();
                }
            }
            if (const auto *mon = reg.try_get<ECS::Comps::MonitorNode>(ent)) {
                ImGui::BulletText(
                    "Traces: %zu (hidden %zu) | Live: %s | Zoom: %.2fx / %.2fx",
                    mon->probedPortIds.size(),
                    mon->hiddenPortIds.size(),
                    mon->followLatest ? "yes" : "no",
                    mon->timeScale,
                    mon->voltageScale);
            }
        }
    } // namespace

    DebugPanel::DebugPanel() : Panel("Debug Panel") {
        m_name = Icons::CodIcons::COPILOT + std::string(" Debug Panel");
#ifdef DEBUG
        m_visible = true;
#endif
    }

    void DebugPanel::onDraw() {
        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.hasSubSystem<ProjectSession>()
                           ? appCtx.getSubSystem<ProjectSession>()
                           : nullptr;
        if (!session) {
            ImGui::TextDisabled("No active project session.");
            return;
        }

        auto driverV2 = session->hasSubSystem<Core::SceneDriverV2>()
                            ? session->getSubSystem<Core::SceneDriverV2>()
                            : nullptr;
        auto activeScene = driverV2 ? driverV2->getActiveScene() : nullptr;
        auto sceneState =
            activeScene ? activeScene->getSceneState() : nullptr;

        if (!driverV2 || !driverV2->getIsPaused()) {
            const auto hoverVp = UI::UIMain::getHoveredSceneViewportPanel();
            const auto pickingId =
                hoverVp ? hoverVp->getPickingId() : PickingId::invalid();
            ImGui::Text("Hovered Runtime Id: %u | Info: %u",
                        pickingId.runtimeId,
                        pickingId.info);
        }

        if (!ImGui::BeginTabBar("DebugPanelTabs")) {
            return;
        }

        if (ImGui::BeginTabItem("Scene V2")) {
            if (!driverV2) {
                ImGui::TextDisabled("SceneDriverV2 subsystem unavailable.");
            } else {
                const auto scenes = driverV2->getScenes();
                const UUID activeId = driverV2->getActiveSceneId();
                const UUID rootId = driverV2->getRootSceneId();

                size_t activeIdx = 0;
                for (size_t i = 0; i < scenes.size(); ++i) {
                    if (scenes[i] && scenes[i]->getSceneId() == activeId) {
                        activeIdx = i;
                        break;
                    }
                }

                ImGui::Text("Active Scene Id: %lu (%zu / %zu)",
                            static_cast<uint64_t>(activeId),
                            scenes.empty() ? 0u : activeIdx + 1u,
                            scenes.size());

                auto actionSys =
                    appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                        ? appCtx.getSubSystem<
                              Core::ActionSystem::ActionSubSystem>()
                        : nullptr;

                auto openSceneById = [&](const UUID &targetId) {
                    if (actionSys && activeScene && sceneState) {
                        actionSys->executeAction(
                            "scene.open_scene",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session,
                                sceneState.get(),
                                activeScene->getSceneId()),
                            Core::ActionSystem::Actions::OpenScenePayload{
                                .sceneId = targetId,
                            });
                    } else {
                        driverV2->setActiveSceneId(targetId);
                    }
                };

                if (scenes.size() > 1) {
                    if (ImGui::Button("Prev Scene") && activeIdx > 0 &&
                        scenes[activeIdx - 1]) {
                        openSceneById(scenes[activeIdx - 1]->getSceneId());
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Next Scene") &&
                        activeIdx + 1 < scenes.size() &&
                        scenes[activeIdx + 1]) {
                        openSceneById(scenes[activeIdx + 1]->getSceneId());
                    }
                    if (rootId != UUID::null && rootId != activeId) {
                        ImGui::SameLine();
                        if (ImGui::Button("Root")) {
                            openSceneById(rootId);
                        }
                    }
                }

                if (sceneState) {
                    const auto &reg = sceneState->getRegistry();
                    ImGui::Separator();
                    ImGui::Text("Total Entities: %zu",
                                reg.view<ECS::Comps::Id>().size());
                    ImGui::BulletText(
                        "Sim Nodes: %zu | Ports: %zu",
                        reg.view<ECS::Comps::SimEngineHandle>().size(),
                        reg.view<ECS::Comps::Port>().size());
                    ImGui::BulletText(
                        "Connections: %zu | Joints: %zu",
                        reg.view<ECS::Comps::Connection>().size(),
                        reg.view<ECS::Comps::ConnectionJoint>().size());
                    ImGui::BulletText(
                        "Probes: %zu | Monitors: %zu | Text: %zu | Groups: %zu | "
                        "Images: %zu",
                        reg.view<ECS::Comps::PortProbe>().size(),
                        reg.view<ECS::Comps::MonitorNode>().size(),
                        reg.view<ECS::Comps::TextNode>().size(),
                        reg.view<ECS::Comps::GroupNode>().size(),
                        reg.view<ECS::Comps::ImageNode>().size());
                } else {
                    ImGui::TextDisabled("No active V2 scene state.");
                }

                if (actionSys) {
                    const auto projCtx =
                        Core::ActionSystem::ActionExecCtx::forProject(session);
                    const bool canUndo =
                        actionSys->canExecute("proj.undo", projCtx);
                    const bool canRedo =
                        actionSys->canExecute("proj.redo", projCtx);
                    ImGui::Separator();
                    ImGui::BeginDisabled(!canUndo);
                    if (ImGui::Button("Undo")) {
                        actionSys->executeAction("proj.undo", projCtx);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!canRedo);
                    if (ImGui::Button("Redo")) {
                        actionSys->executeAction("proj.redo", projCtx);
                    }
                    ImGui::EndDisabled();
                } else if (session->hasSubSystem<ProjectTxV2>()) {
                    auto txn = session->getSubSystem<ProjectTxV2>();
                    ImGui::Separator();
                    ImGui::BeginDisabled(txn->inTransaction() ||
                                         !txn->canUndo());
                    if (ImGui::Button("Undo")) {
                        txn->undo();
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(txn->inTransaction() ||
                                         !txn->canRedo());
                    if (ImGui::Button("Redo")) {
                        txn->redo();
                    }
                    ImGui::EndDisabled();
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Selected Entities")) {
            if (!sceneState) {
                ImGui::TextDisabled("No active V2 scene.");
            } else {
                const auto &reg = sceneState->getRegistry();
                const auto *compScene =
                    dynamic_cast<const Core::Canvas::ComponentsScene *>(
                        activeScene.get());

                std::vector<entt::entity> selectedEnts;
                auto selView =
                    reg.view<ECS::Comps::Selected, ECS::Comps::Id>();
                for (const entt::entity ent : selView) {
                    selectedEnts.push_back(ent);
                }

                if (selectedEnts.empty()) {
                    ImGui::TextDisabled("No selected entities.");
                } else {
                    ImGui::Text("Selected Count: %zu", selectedEnts.size());
                    ImGui::Separator();

                    for (size_t i = 0; i < selectedEnts.size(); ++i) {
                        const entt::entity ent = selectedEnts[i];
                        const UUID id = reg.get<ECS::Comps::Id>(ent).id;
                        const std::string name = entityDisplayName(reg, ent);

                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::TreeNodeEx(
                                "SelectedEntityNode",
                                i == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0,
                                "%s | ent=%u | id=%lu",
                                name.c_str(),
                                static_cast<uint32_t>(ent),
                                static_cast<uint64_t>(id))) {
                            if (const auto *tf =
                                    reg.try_get<ECS::Comps::Transform>(ent)) {
                                ImGui::Text(
                                    "Pos: (%.1f, %.1f, %.3f) | Scale: (%.1f, "
                                    "%.1f)",
                                    tf->position.x,
                                    tf->position.y,
                                    tf->position.z,
                                    tf->scale.x,
                                    tf->scale.y);
                            }
                            if (compScene) {
                                ImGui::Text("Draw Z: %.4f",
                                            compScene->getEntityDrawZ(ent));
                            }
                            if (const auto *handle =
                                    reg.try_get<ECS::Comps::SimEngineHandle>(
                                        ent)) {
                                ImGui::Text(
                                    "SimId: %lu | Def: %s | Behavior: %s",
                                    static_cast<uint64_t>(handle->simId),
                                    handle->def
                                        ? handle->def->getName().c_str()
                                        : "<null>",
                                    handle->def
                                        ? behaviorTypeName(
                                              handle->def->getBehaviorType())
                                        : "Unknown");
                            }
                            drawEntityRelations(*sceneState, ent);
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Sim Engine")) {
            auto &sim = session->sim();
            const auto &runCtx = sim.getRunCtx();
            const char *runState = runCtx.isSimulating()
                                       ? "Running"
                                       : (runCtx.isPaused() ? "Paused"
                                                            : "Stopped");
            ImGui::Text("State: %s", runState);

            if (sceneState) {
                const auto &reg = sceneState->getRegistry();
                entt::entity firstSimEnt = entt::null;
                for (const entt::entity ent :
                     reg.view<ECS::Comps::Selected,
                              ECS::Comps::SimEngineHandle>()) {
                    firstSimEnt = ent;
                    break;
                }

                if (firstSimEnt == entt::null) {
                    ImGui::TextDisabled(
                        "Select a simulation component to inspect ports.");
                } else {
                    const auto &handle =
                        reg.get<ECS::Comps::SimEngineHandle>(firstSimEnt);
                    ImGui::Separator();
                    ImGui::Text("%s (SimId %lu)",
                                entityDisplayName(reg, firstSimEnt).c_str(),
                                static_cast<uint64_t>(handle.simId));

                    const auto conns = sim.getConnections(handle.simId);
                    size_t inEdges = 0;
                    for (const auto &slot : conns.inputs) {
                        inEdges += slot.size();
                    }
                    size_t outEdges = 0;
                    for (const auto &slot : conns.outputs) {
                        outEdges += slot.size();
                    }
                    ImGui::Text("Sim Edges: %zu in | %zu out",
                                inEdges,
                                outEdges);

                    if (const auto *children =
                            reg.try_get<ECS::Comps::Children>(firstSimEnt)) {
                        for (const UUID &childId : children->children) {
                            const entt::entity cEnt =
                                sceneState->findEntity(childId);
                            if (cEnt == entt::null || !reg.valid(cEnt)) {
                                continue;
                            }
                            const auto *port =
                                reg.try_get<ECS::Comps::Port>(cEnt);
                            if (!port || port->isResizeTrigger) {
                                continue;
                            }
                            const auto *cache =
                                reg.try_get<ECS::Comps::PortStateCache>(cEnt);
                            const std::string val =
                                cache
                                    ? Core::Canvas::formatPortState(
                                          cache->state,
                                          Core::Canvas::PortStateFormat::badge)
                                    : "-";
                            const char *dir =
                                port->dir == SimEngine::PortDirection::input
                                    ? "IN"
                                    : "OUT";
                            ImGui::BulletText("%s[%d] %s = %s",
                                              dir,
                                              port->idx,
                                              entityDisplayName(reg, cEnt)
                                                  .c_str(),
                                              val.c_str());
                        }
                    }
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Project Doc")) {
            const auto docInfo = session->doc().info();
            const auto sessView = session->view();
            const std::string pathStr =
                docInfo.hasPath() ? docInfo.path.string() : "(unsaved)";
            ImGui::Text("Name: %s", docInfo.name.c_str());
            ImGui::Text("Path: %s", pathStr.c_str());
            ImGui::Text("Schema: %u | Bytes: %llu | Scenes V2: %zu",
                        docInfo.schema,
                        static_cast<unsigned long long>(docInfo.bytes),
                        session->scenesV2().getSceneCount());
            ImGui::Text("Dirty: %s | Undo: %s | Redo: %s | Faulted: %s",
                        sessView.dirty ? "yes" : "no",
                        sessView.undo ? "yes" : "no",
                        sessView.redo ? "yes" : "no",
                        sessView.faulted ? "yes" : "no");
            ImGui::Separator();
            Widgets::SelectableText("Sim-Engine-Json",
                                    session->sim().toJson().toStyledString());
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }
} // namespace Bess::UI
