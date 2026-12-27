#include "debug_panel.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene/scene_ser_reg.h"
#include "bess_core/scene_driver.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "common/bess_uuid.h"
#include "component_catalog.h"
#include "dig_sim_driver.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "pages/main_page/main_page.h"
#include "pages/main_page/scene_components/scene_comp_types.h"
#include "pages/main_page/scene_components/sim_scene_component.h"
#include "services/plugin_service/plugin_service.h"
#include "simulation_engine.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/ui_main/ui_main.h"
#include "ui/widgets/m_widgets.h"

#include <cstddef>

namespace Bess::UI {
    namespace {
        constexpr std::size_t kMaxInlineSerializedComponentBytes =
            std::size_t{1} * 1024U * 1024U;

        Json::Value
        debugComponentJson(const Canvas::SceneComponent &component) {
            const auto estimatedBytes = component.estimatedMemoryUsage();
            if (estimatedBytes <= kMaxInlineSerializedComponentBytes) {
                return component.toJson();
            }

            auto json = component.toEditJson();
            json["_debug"]["largePayloadOmitted"] = true;
            json["_debug"]["estimatedComponentBytes"] =
                static_cast<Json::UInt64>(estimatedBytes);
            return json;
        }
    } // namespace

    DebugPanel::DebugPanel() : Panel("Debug Panel") {
        m_name = Icons::CodIcons::COPILOT + std::string(" Debug Panel");
#ifdef DEBUG
        m_visible = true;
#endif
    }

    void DebugPanel::onDraw() {
        const auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>();
        auto sceneDriver = session->getSubSystem<SceneDriver>();
        const auto &sceneState = sceneDriver->getActiveScene()->getState();

        if (!sceneDriver->getIsPaused()) {
            const auto &hoverVp = UI::UIMain::getHoveredSceneViewportPanel();

            const auto &pickingId =
                hoverVp ? hoverVp->getPickingId() : PickingId::invalid();
            ImGui::Text("Hovered  Runtime Id: %u | Info: %u",
                        pickingId.runtimeId,
                        pickingId.info);
        }

        if (ImGui::BeginTabBar("MyTabBar")) {
            if (ImGui::BeginTabItem("Scene Controls")) {
                if (sceneDriver->getSceneCount() > 1) {

                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("Active Scene: %lu",
                                sceneDriver->getActiveSceneIdx());

                    ImGui::SameLine();
                    ImGui::AlignTextToFramePadding();
                    ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
                    ImGui::SameLine();

                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("Scene Count: %lu",
                                sceneDriver->getSceneCount());

                    ImGui::SameLine();
                    if (ImGui::Button("Prev-Scene")) {
                        size_t activeScene = sceneDriver->getActiveSceneIdx();
                        if (activeScene > 0) {
                            sceneDriver->setActiveScene(activeScene - 1);
                        }
                    }

                    ImGui::SameLine();

                    ImGui::AlignTextToFramePadding();
                    if (ImGui::Button("Next-Scene")) {
                        size_t activeScene = sceneDriver->getActiveSceneIdx();
                        if (activeScene < sceneDriver->getSceneCount() - 1) {
                            sceneDriver->setActiveScene(activeScene + 1);
                        }
                    }
                } else {
                    ImGui::Text("Only one scene, no controls to show");
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Selected Comps Info")) {
                if (sceneState.getSelectedComponents().size() >= 1) {
                    const auto &selectedCompId =
                        sceneState.getSelectedComponents().begin()->first;
                    const auto &selectedComp =
                        sceneState.getComponentByUuid(selectedCompId);
                    ImGui::Text(
                        "Selected Id: %lu | Runtime Id of component: %u",
                        (uint64_t)selectedCompId,
                        selectedComp ? selectedComp->getRuntimeId() : 0);

                    drawDependencyGraph(selectedCompId);
                }

                if (Widgets::TreeNode(0, "Selected components")) {
                    const auto &selComps = sceneState.getSelectedComponents();
                    ImGui::Indent();
                    for (const auto &[compId, selected] : selComps) {
                        ImGui::BulletText("%lu", (uint64_t)compId);
                    }
                    ImGui::Unindent();
                    ImGui::TreePop();
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Comp Ser Info")) {
                const auto &selComps = sceneState.getSelectedComponents();
                const auto &appCtx = GAppContext::getInstance();

                if (!selComps.empty()) {
                    const auto &compId = selComps.begin()->first;
                    const auto &comp = sceneState.getComponentByUuid(compId);

                    auto pluginService =
                        appCtx.hasSubSystem<Svc::PluginService>()
                            ? appCtx.getSubSystem<Svc::PluginService>()
                            : nullptr;

                    if (Canvas::SceneSerReg::hasComponent(
                            comp->getTypeName())) {
                        ImGui::Text(
                            "Component type %s supports deserialization",
                            comp->getTypeName().c_str());
                    } else if (pluginService && pluginService->hasSceneComp(
                                                    comp->getTypeName())) {
                        ImGui::Text("Component type %s is provided by a plugin",
                                    comp->getTypeName().c_str());
                        if (pluginService->canDerserialize(
                                comp->getTypeName())) {
                            ImGui::Text(
                                "Plugin can deserialize component type %s",
                                comp->getTypeName().c_str());
                        } else {
                            ImGui::Text(
                                "Plugin CANNOT deserialize component type %s",
                                comp->getTypeName().c_str());
                        }
                    } else {
                        ImGui::Text("Component type %s NOT found anywhere, "
                                    "cannot be deserialized",
                                    comp->getTypeName().c_str());
                    }

                    if (Widgets::TreeNode(2,
                                          "First Selected Component State")) {
                        if (!selComps.empty()) {

                            const auto j = debugComponentJson(*comp);
                            Widgets::SelectableText(compId.toString(),
                                                    j.toStyledString());

                            if (comp->getType() ==
                                    Canvas::SceneComponentType::module ||
                                comp->getType() ==
                                    Canvas::SceneComponentType::simulation) {
                                const auto &simComp = comp->cast<
                                    Canvas::SimulationSceneComponent>();
                                BESS_ASSERT(simComp->getCompDef(),
                                            "[DEBUGPANEL] def not set");
                                const auto &digComp =
                                    Bess::GAppContext::getInstance()
                                        .getSubSystem<Bess::ProjectSession>()
                                        ->sim()
                                        .getComponent<SimEngine::Drivers::
                                                          Digital::DigSimComp>(
                                            simComp->getSimEngineId());
                                Json::Value digCompJson = digComp->toJson();
                                ImGui::Separator();
                                Widgets::SelectableText(
                                    std::to_string(simComp->getSimEngineId()),
                                    digCompJson.toStyledString());
                            }
                        }
                        ImGui::TreePop();
                    }
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Project File Ser")) {
                Widgets::SelectableText("Sim-Engine",
                                        session->doc().json().toStyledString());
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Project Transaction V2")) {
                auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>();
                if (!sess->hasSubSystem<ProjectTxV2>()) {
                    ImGui::Text("ProjectTxV2 subsystem not initialized");
                } else {

                    auto driver = sess->getSubSystem<Core::SceneDriverV2>();

                    if (!driver) {
                        ImGui::Text("SceneDriverV2 subsystem not initialized");
                    } else {
                        ImGui::Text("%s",
                                    std::format("Active Scene Id: {}",
                                                driver->getActiveSceneId())
                                        .c_str());

                        auto scene =
                            driver->getSceneWithId(driver->getActiveSceneId());

                        if (!scene || !scene->getSceneState()) {
                            ImGui::Text("No active V2 scene");
                        } else {
                            auto &reg = scene->getSceneState()->getRegistry();

                            ImGui::Text("Registry has %lu entities",
                                        reg.view<Core::Canvas::ECS::Comps::Id>()
                                            .size());

                            auto txn = sess->getSubSystem<ProjectTxV2>();
                            if (ImGui::Button("Translate")) {
                                auto ctx =
                                    txn->begin(driver->getActiveSceneId());

                                auto view = reg.view<
                                    Core::Canvas::ECS::Comps::Transform,
                                    Core::Canvas::ECS::Comps::Id>(
                                    entt::exclude<
                                        Core::Canvas::ECS::Comps::Parent>);

                                view.each(
                                    [&ctx](entt::entity entity,
                                           Core::Canvas::ECS::Comps::Transform
                                               &transform,
                                           Core::Canvas::ECS::Comps::Id
                                               &idComp) {
                                        auto change = ctx.initChange<
                                            Core::Canvas::ECS::Comps::
                                                Transform>(idComp.id,
                                                           ChangeType::update);
                                        transform.position +=
                                            glm::vec3(100.0f, 0.0f, 0.0f);
                                        ctx.submitChange(change);
                                    });

                                if (!ctx.currentChanges.empty()) {
                                    txn->end(ctx);
                                }
                            }

                            ImGui::SameLine();
                            if (ImGui::Button("Add Component")) {
                                auto actionSys =
                                    GAppContext::getInstance()
                                        .getSubSystem<Core::ActionSystem::
                                                          ActionSubSystem>();
                                Core::ActionSystem::Actions::AddCompAction::
                                    UserData userData;

                                userData.compDef =
                                    SimEngine::ComponentCatalog::instance()
                                        .getComponentDefinition("AND Gate");
                                userData.pos = glm::vec3(0.f, 0.f, 0.f);

                                if (actionSys) {
                                    Core::ActionSystem::ActionExecCtx execCtx;
                                    execCtx.projCtx.projSession = sess;
                                    execCtx.sceneCtx.state =
                                        scene->getSceneState().get();
                                    execCtx.sceneCtx.sceneId =
                                        driver->getActiveSceneId();
                                    execCtx.withPayload(std::move(userData));
                                    actionSys->executeAction(
                                        Core::ActionSystem::Actions::
                                            AddCompAction::Name,
                                        std::move(execCtx));
                                }
                            }

                            if (txn->canUndo() && ImGui::Button("Undo")) {
                                txn->undo();
                            }

                            if (txn->canRedo() && ImGui::Button("Redo")) {
                                txn->redo();
                            }
                        }
                    }
                }
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }

    void DebugPanel::drawDependencyGraph(const UUID &compId) {
        auto sceneDriver = GAppContext::getInstance()
                               .getSubSystem<Bess::ProjectSession>()
                               ->getSubSystem<SceneDriver>();
        const auto &sceneState = sceneDriver->getActiveScene()->getState();

        const auto &comp = sceneState.getComponentByUuid(compId);
        if (!comp) {
            return;
        }

        const auto &dependants = comp->getDependants(sceneState);

        if (Widgets::TreeNode(1,
                              std::format("Dependants of component {} ({}):",
                                          comp->getName(),
                                          (uint64_t)compId))) {
            ImGui::Indent();
            for (const auto &depId : dependants) {
                const auto &depComp = sceneState.getComponentByUuid(depId);
                ImGui::BulletText("%s (%lu) - %s",
                                  depComp->getName().c_str(),
                                  (uint64_t)depId,
                                  typeid(depComp->getType()).name());
            }
            ImGui::Unindent();
            ImGui::TreePop();
        }
    }
} // namespace Bess::UI
