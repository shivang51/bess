#include "ui/ui_main/component_explorer.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_driver.h"
#include "bess_core/scene_v2/component_extension_registry.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/bess_uuid.h"
#include "common/helpers.h"
#include "component_catalog.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "pages/main_page/scene_components/image_scene_component.h"
#include "pages/main_page/scene_components/monitor_scene_comp.h"
#include "pages/main_page/scene_components/non_sim_scene_component.h"
#include "pages/main_page/scene_components/sim_scene_component.h"
#include "pages/main_page/scene_components/slot_probe_scene_component.h"
#include "pages/main_page/scene_components/slot_scene_component.h"
#include "pages/main_page/scene_components/text_scene_component.h"
#include "services/plugin_service/plugin_service.h"
#include "sim_driver/sim_driver.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/ui_main/ui_main.h"
#include "ui/widgets/m_widgets.h"
#include <format>
#include <utility>

namespace Bess::UI {
    constexpr auto flags = ImGuiWindowFlags_NoCollapse |
                           ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                           ImGuiWindowFlags_AlwaysAutoResize |
                           ImGuiWindowFlags_Modal;

    ComponentExplorer::ComponentExplorer()
        : Panel(Icons::CodIcons::LIST_TREE +
                std::string("  Component Explorer")) {
        m_showInMenuBar = false;
        m_flags = flags;
        m_defaultDock = Dock::none;
    }

    void ComponentExplorer::onBeforeDraw() {
        const ImVec2 windowSize = ImVec2(400, 400);
        ImGui::SetNextWindowSize(windowSize);

        const auto *viewport = ImGui::GetMainViewport();
        const auto *ctx = ImGui::GetCurrentContext();
        const auto style = ctx->Style;
        ImGui::SetNextWindowPos(ImVec2(
            viewport->Pos.x + (viewport->Size.x / 2) - (windowSize.x / 2),
            viewport->Pos.y + (viewport->Size.y / 2) - (windowSize.y / 2)));
    }

    void ComponentExplorer::onDraw() {
        if (!ImGui::IsWindowFocused()) {
            hide();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4);

        static bool focusRequested = false;
        {
            focusRequested = ImGui::IsWindowAppearing();

            if (focusRequested) {
                ImGui::SetKeyboardFocusHere();
                focusRequested = false;
            }

            ImGui::PushItemWidth(-1);
            if (UI::Widgets::TextBox("##Search", m_searchQuery, "Search")) {
                m_searchQuery = Common::Helpers::toLowerCase(m_searchQuery);
            }
            ImGui::PopItemWidth();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_Header,
            ImVec4(0, 0, 0, 0)); // for tree node to have no bg normally

        const auto componentTree =
            SimEngine::ComponentCatalog::instance().getComponentsTree();
        int key = 0;
        // simulation components
        {
            for (auto &ent : *componentTree) {
                bool shouldCollectionShow = m_searchQuery.empty();

                if (!shouldCollectionShow) {
                    for (const auto &comp : ent.second) {
                        if (Common::Helpers::toLowerCase(comp->getName())
                                .contains(m_searchQuery)) {
                            shouldCollectionShow = true;
                            break;
                        }
                    }
                }

                if (!shouldCollectionShow)
                    continue;

                if (Widgets::TreeNode(
                        key, ent.first, ImGuiTreeNodeFlags_DefaultOpen)) {
                    for (const auto &comp : ent.second) {
                        if (m_searchQuery != "" &&
                            !Common::Helpers::toLowerCase(comp->getName())
                                 .contains(m_searchQuery))
                            continue;

                        const std::string &name = comp->getName();
                        const auto ext =
                            Core::Canvas::ComponentExtensionRegistry::instance()
                                .findForCompDef(name);
                        const std::string displayLabel =
                            (ext && !ext->icon.empty())
                                ? std::format("{}  {}", ext->icon, name)
                                : name;

                        if (Widgets::ButtonWithPopup(
                                displayLabel, name + "OptionsMenu", false)) {
                            auto sceneDriver =
                                GAppContext::getInstance()
                                    .getSubSystem<Bess::ProjectSession>()
                                    ->getSubSystem<SceneDriver>();
                            auto cam = UI::UIMain::getTargetSceneViewportPanel()
                                           ->getCamera();

                            createComponent(comp, cam->getPos());
                            hide();
                        }

                        if (ImGui::BeginPopup((name + "OptionsMenu").c_str())) {
                            ImGui::EndPopup();
                        }
                    }
                    ImGui::TreePop();
                }
            }
        }

        // non simulation components
        if (Widgets::TreeNode(
                ++key, "Modules", ImGuiTreeNodeFlags_DefaultOpen)) {
            const std::string modLabel = "New Module";
            if (m_searchQuery.empty() ||
                Common::Helpers::toLowerCase(modLabel).contains(m_searchQuery)) {
                if (Widgets::ButtonWithPopup(modLabel, "", false)) {
                    auto &appCtx = GAppContext::getInstance();
                    auto targetPanel = UI::UIMain::getTargetSceneViewportPanel();
                    auto actionSubSystem =
                        appCtx.getSubSystem<
                            Bess::Core::ActionSystem::ActionSubSystem>();
                    if (actionSubSystem && targetPanel &&
                        targetPanel->getAttachedSceneV2() &&
                        targetPanel->getAttachedSceneV2()->getSceneState()) {
                        const auto cam = targetPanel->getCamera();
                        const glm::vec2 pos = cam ? cam->getPos() : glm::vec2{};
                        actionSubSystem->executeAction(
                            "scene.create_module",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                appCtx.getSubSystem<ProjectSession>(),
                                targetPanel->getAttachedSceneV2()
                                    ->getSceneState()
                                    .get(),
                                targetPanel->getAttachedSceneV2()
                                    ->getSceneId()),
                            Core::ActionSystem::Actions::CreateModulePayload{
                                .pos = glm::vec3(pos.x, pos.y, 0.f),
                                .name = "New Module",
                            });
                    }
                    hide();
                }
            }
            ImGui::TreePop();
        }

        if (Widgets::TreeNode(
                ++key, "Miscellaneous", ImGuiTreeNodeFlags_DefaultOpen)) {
            const std::string groupLabel = "Group Frame";
            if (m_searchQuery.empty() ||
                Common::Helpers::toLowerCase(groupLabel)
                    .contains(m_searchQuery)) {
                if (Widgets::ButtonWithPopup(groupLabel, "", false)) {
                    auto &appCtx = GAppContext::getInstance();
                    auto targetPanel = UI::UIMain::getTargetSceneViewportPanel();
                    auto actionSubSystem =
                        appCtx.getSubSystem<
                            Bess::Core::ActionSystem::ActionSubSystem>();
                    if (actionSubSystem && targetPanel &&
                        targetPanel->getAttachedSceneV2() &&
                        targetPanel->getAttachedSceneV2()->getSceneState()) {
                        const auto cam = targetPanel->getCamera();
                        const glm::vec2 pos = cam ? cam->getPos() : glm::vec2{};
                        actionSubSystem->executeAction(
                            "scene.add_group",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                appCtx.getSubSystem<ProjectSession>(),
                                targetPanel->getAttachedSceneV2()
                                    ->getSceneState()
                                    .get(),
                                targetPanel->getAttachedSceneV2()
                                    ->getSceneId()),
                            Core::ActionSystem::Actions::AddGroupPayload{
                                .pos = glm::vec3(pos.x, pos.y, 0.f),
                                .name = "Group",
                                .wrapSelectionIfEmpty = true,
                            });
                    }
                    hide();
                }
            }

            static auto nonSimComponents =
                Canvas::NonSimSceneComponent::getRegistry();
            for (auto &comp : nonSimComponents) {
                if (m_searchQuery != "" &&
                    !Common::Helpers::toLowerCase(comp.second)
                         .contains(m_searchQuery))
                    continue;

                if (Widgets::ButtonWithPopup(comp.second, "", false)) {
                    auto cam =
                        UI::UIMain::getTargetSceneViewportPanel()->getCamera();
                    createComponent(comp.first, cam->getPos());
                    hide();
                }
            }

            ImGui::TreePop();
        }

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }

    UUID ComponentExplorer::createComponent(
        const std::shared_ptr<SimEngine::Drivers::CompDef> &def,
        const glm::vec2 &pos) {

        auto &appCtx = Bess::GAppContext::getInstance();

        if (!def) {
            BESS_WARN("Cannot create component with null definition");
            return UUID::null;
        }

        const auto actionSubSystem =
            appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();

        if (!actionSubSystem) {
            BESS_ERROR("ActionSubSystem not found");
            return UUID::null;
        }

        auto targetPanel = UI::UIMain::getTargetSceneViewportPanel();
        if (!targetPanel || !targetPanel->getAttachedSceneV2() ||
            !targetPanel->getAttachedSceneV2()->getSceneState()) {
            BESS_ERROR("Target Scene V2 viewport panel is not ready");
            return UUID::null;
        }

        Core::ActionSystem::ActionExecCtx ctx;
        ctx.projCtx.projSession = appCtx.getSubSystem<ProjectSession>();
        ctx.sceneCtx.state =
            targetPanel->getAttachedSceneV2()->getSceneState().get();
        ctx.sceneCtx.sceneId = targetPanel->getAttachedSceneV2()->getSceneId();

        Core::ActionSystem::Actions::AddCompAction::UserData data{};
        data.compDef = def->clone();
        data.pos = glm::vec3(pos.x, pos.y, 0.f);

        ctx.withPayload(std::move(data));

        const auto res = actionSubSystem->executeAction(
            Bess::Core::ActionSystem::Actions::AddCompAction::Name,
            std::move(ctx));

        return res.valueOr(UUID::null);
    }

    UUID ComponentExplorer::createComponent(std::type_index tIdx,
                                            const glm::vec2 &pos) {
        auto &appCtx = Bess::GAppContext::getInstance();
        auto targetPanel = UI::UIMain::getTargetSceneViewportPanel();
        auto actionSubSystem =
            appCtx.getSubSystem<Bess::Core::ActionSystem::ActionSubSystem>();
        if (actionSubSystem && targetPanel &&
            targetPanel->getAttachedSceneV2() &&
            targetPanel->getAttachedSceneV2()->getSceneState()) {
            auto makeCtx = [&]() {
                return Core::ActionSystem::ActionExecCtx::forScene(
                    appCtx.getSubSystem<ProjectSession>(),
                    targetPanel->getAttachedSceneV2()->getSceneState().get(),
                    targetPanel->getAttachedSceneV2()->getSceneId());
            };

            if (tIdx == typeid(Canvas::SlotProbeSceneComponent)) {
                const auto res = actionSubSystem->executeAction(
                    "scene.add_probe",
                    makeCtx(),
                    Core::ActionSystem::Actions::AddProbePayload{
                        .pos = glm::vec3(pos.x, pos.y, 0.f),
                        .name = "Probe",
                    });
                return res.valueOr(UUID::null);
            }
            if (tIdx == typeid(Canvas::TextComponent)) {
                const auto res = actionSubSystem->executeAction(
                    "scene.add_text",
                    makeCtx(),
                    Core::ActionSystem::Actions::AddTextPayload{
                        .pos = glm::vec3(pos.x, pos.y, 0.f),
                        .text = "New Text",
                        .fontSize = 14.f,
                    });
                return res.valueOr(UUID::null);
            }
            if (tIdx == typeid(Canvas::ImageSceneComponent)) {
                const auto res = actionSubSystem->executeAction(
                    "scene.add_image",
                    makeCtx(),
                    Core::ActionSystem::Actions::AddImagePayload{
                        .pos = glm::vec3(pos.x, pos.y, 0.f),
                        .name = "Image",
                    });
                return res.valueOr(UUID::null);
            }
            if (tIdx == typeid(Canvas::MonitorSceneComp)) {
                const auto res = actionSubSystem->executeAction(
                    "scene.add_monitor",
                    makeCtx(),
                    Core::ActionSystem::Actions::AddMonitorPayload{
                        .pos = glm::vec3(pos.x, pos.y, 0.f),
                        .name = "Monitor Node",
                    });
                return res.valueOr(UUID::null);
            }
        }

        auto &session = *appCtx.getSubSystem<ProjectSession>();
        auto inst = Canvas::NonSimSceneComponent::getInstance(tIdx);
        inst->getTransform().position.x = pos.x;
        inst->getTransform().position.y = pos.y;
        const auto result = session.addComp(inst);
        if (!result) {
            BESS_ERROR("Could not add component: {}", result.status.msg());
            return UUID::null;
        }
        return inst->getUuid();
    }

} // namespace Bess::UI
