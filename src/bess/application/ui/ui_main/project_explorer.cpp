#include "ui/ui_main/project_explorer.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/helpers.h"
#include "common/logger.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "ui/icons/CodIcons_Remapped.h"
#include "ui/icons/FontAwesomeIcons_Remapped.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"
#include "ui/widgets/m_widgets.h"

#include <algorithm>
#include <format>

namespace Bess::UI {
    static constexpr auto windowName = Common::Helpers::concat(
        Icons::CodIcons::SYMBOL_CLASS, "  Project Explorer");

    namespace {
        namespace ECS = Core::Canvas::ECS;
        namespace Actions = Core::ActionSystem::Actions;

        enum class ExplorerKind : uint8_t {
            simComp,
            probe,
            connection,
        };

        struct ExplorerRow {
            UUID id = UUID::null;
            entt::entity ent = entt::null;
            ExplorerKind kind = ExplorerKind::simComp;
            std::string displayLabel;
            std::string searchText;
            bool isSelected = false;
        };

        const char *resolveSimIcon(const entt::registry &reg,
                                   entt::entity ent,
                                   const ECS::Comps::SimEngineHandle &handle) {
            if (reg.all_of<ECS::Comps::Module>(ent)) {
                return Icons::FontAwesomeIcons::FA_CUBES;
            }
            if (!handle.def) {
                return Icons::FontAwesomeIcons::FA_MICROCHIP;
            }
            switch (handle.def->getBehaviorType()) {
            case SimEngine::ComponentBehaviorType::input:
                return Icons::FontAwesomeIcons::FA_TOGGLE_ON;
            case SimEngine::ComponentBehaviorType::output:
                return Icons::FontAwesomeIcons::FA_LIGHTBULB;
            default:
                return Icons::FontAwesomeIcons::FA_MICROCHIP;
            }
        }
    } // namespace

    ProjectExplorer::ProjectExplorer() : Panel(std::string(windowName.data())) {
        m_defaultDock = Dock::left;
        m_visible = true;
    }

    void ProjectExplorer::onBeforeDraw() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 2.f));
    }

    void ProjectExplorer::onAfterDraw() {
        ImGui::PopStyleVar();
    }

    void ProjectExplorer::onDraw() {
        const ImColor &itemAltBg =
            ImGui::GetStyle().Colors[ImGuiCol_TableRowBgAlt];
        const auto &style = ImGui::GetStyle();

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

        if (!activeScene->isRootScene() && actionSys) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.f);
            if (ImGui::SmallButton(
                    std::format("{} Back to Parent",
                                Icons::FontAwesomeIcons::FA_ARROW_UP)
                        .c_str())) {
                actionSys->executeAction(
                    "scene.exit_module",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), sceneId));
            }
        }

        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 34.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.f);
        Widgets::TextBox("##ProjectExplorerSearch", m_searchQuery, "Search");
        ImGui::PopItemWidth();
        ImGui::SameLine();
        if (ImGui::Button(Icons::FontAwesomeIcons::FA_ELLIPSIS_VERTICAL)) {
            ImGui::OpenPopup("project_explorer_filters");
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f, 4.f));
        if (ImGui::BeginPopup("project_explorer_filters")) {
            constexpr auto filterTitle = Common::Helpers::concat(
                Icons::FontAwesomeIcons::FA_FILTER, " Filters");
            if (ImGui::BeginMenu(filterTitle.data())) {
                ImGui::Selectable("Inputs",
                                  &m_filterInputs,
                                  ImGuiSelectableFlags_DontClosePopups);
                ImGui::Selectable("Outputs",
                                  &m_filterOutputs,
                                  ImGuiSelectableFlags_DontClosePopups);
                ImGui::Selectable("Probes",
                                  &m_filterProbes,
                                  ImGuiSelectableFlags_DontClosePopups);
                ImGui::Selectable("Connections",
                                  &m_filterConnections,
                                  ImGuiSelectableFlags_DontClosePopups);
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();

        const bool anyTypeFilter = m_filterInputs || m_filterOutputs ||
                                   m_filterProbes || m_filterConnections;
        const std::string lowerQuery = Common::Helpers::toLowerCase(m_searchQuery);

        std::vector<ExplorerRow> rows;
        size_t totalComponents = 0;
        size_t totalSelected = 0;

        auto rootView =
            reg.view<ECS::Comps::Id>(entt::exclude<ECS::Comps::Parent>);
        for (const auto ent : rootView) {
            if (reg.all_of<ECS::Comps::ConnectionJoint>(ent)) {
                continue;
            }

            const UUID id = rootView.get<ECS::Comps::Id>(ent).id;
            const bool isSelected = reg.all_of<ECS::Comps::Selected>(ent);
            if (isSelected) {
                ++totalSelected;
            }

            if (const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                ++totalComponents;
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty())
                        ? lbl->text
                        : (handle->def ? handle->def->getName() : "Component");

                const bool isInput =
                    handle->def && handle->def->getBehaviorType() ==
                                       SimEngine::ComponentBehaviorType::input;
                const bool isOutput =
                    handle->def && handle->def->getBehaviorType() ==
                                       SimEngine::ComponentBehaviorType::output;

                if (anyTypeFilter) {
                    const bool matched =
                        (m_filterInputs && isInput) ||
                        (m_filterOutputs && isOutput);
                    if (!matched) {
                        continue;
                    }
                }

                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                if (!lowerQuery.empty() && !lowerName.contains(lowerQuery)) {
                    continue;
                }

                rows.push_back(ExplorerRow{
                    .id = id,
                    .ent = ent,
                    .kind = ExplorerKind::simComp,
                    .displayLabel = std::format(
                        " {}   {}", resolveSimIcon(reg, ent, *handle), baseName),
                    .searchText = lowerName,
                    .isSelected = isSelected,
                });
            } else if (const auto *probe =
                           reg.try_get<ECS::Comps::PortProbe>(ent)) {
                ++totalComponents;
                if (anyTypeFilter && !m_filterProbes) {
                    continue;
                }

                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty()) ? lbl->text : "Probe";
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                if (!lowerQuery.empty() && !lowerName.contains(lowerQuery)) {
                    continue;
                }

                std::string badge = "--";
                if (probe->probedPortId != UUID::null) {
                    const entt::entity pEnt =
                        sceneState->findEntity(probe->probedPortId);
                    if (pEnt != entt::null && reg.valid(pEnt)) {
                        if (const auto *cache =
                                reg.try_get<ECS::Comps::PortStateCache>(pEnt)) {
                            badge = Core::Canvas::formatPortState(
                                cache->state,
                                Core::Canvas::PortStateFormat::compact);
                        }
                    }
                }

                rows.push_back(ExplorerRow{
                    .id = id,
                    .ent = ent,
                    .kind = ExplorerKind::probe,
                    .displayLabel = std::format(
                        " {}   {} [{}]",
                        Icons::FontAwesomeIcons::FA_CROSSHAIRS,
                        baseName,
                        badge),
                    .searchText = lowerName,
                    .isSelected = isSelected,
                });
            } else if (reg.all_of<ECS::Comps::Connection>(ent)) {
                if (!m_filterConnections) {
                    continue;
                }

                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty())
                        ? lbl->text
                        : std::format("Wire {}",
                                      static_cast<uint64_t>(id) & 0xFFFFu);
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                if (!lowerQuery.empty() && !lowerName.contains(lowerQuery)) {
                    continue;
                }

                rows.push_back(ExplorerRow{
                    .id = id,
                    .ent = ent,
                    .kind = ExplorerKind::connection,
                    .displayLabel = std::format(
                        " {}   {}", Icons::FontAwesomeIcons::FA_LINK, baseName),
                    .searchText = lowerName,
                    .isSelected = isSelected,
                });
            }
        }

        std::ranges::sort(rows, [](const ExplorerRow &a, const ExplorerRow &b) {
            if (a.kind != b.kind) {
                return static_cast<uint8_t>(a.kind) <
                       static_cast<uint8_t>(b.kind);
            }
            if (a.searchText != b.searchText) {
                return a.searchText < b.searchText;
            }
            return static_cast<uint64_t>(a.id) < static_cast<uint64_t>(b.id);
        });

        m_isMultiSelected = totalSelected > 1;
        m_lastDisplayedOrder.clear();
        m_lastDisplayedOrder.reserve(rows.size());
        for (const auto &row : rows) {
            m_lastDisplayedOrder.push_back(row.id);
        }

        const float footerHeight = ImGui::GetTextLineHeightWithSpacing() +
                                   (style.ItemSpacing.y * 2) +
                                   style.WindowPadding.y;
        if (ImGui::BeginChild(
                "project_explorer_list", ImVec2(0.f, -footerHeight), false)) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));

            m_nodesKeyCounter = 0;
            for (size_t i = 0; i < rows.size(); ++i) {
                const auto &row = rows[i];
                bool doubleClicked = false;
                const bool clicked = drawLeafNode(m_nodesKeyCounter++,
                                                  row.id,
                                                  row.displayLabel.c_str(),
                                                  row.isSelected,
                                                  totalSelected > 1,
                                                  &doubleClicked);

                if (clicked && actionSys) {
                    const int32_t currentIndex = static_cast<int32_t>(i);
                    const bool ctrl = ImGui::GetIO().KeyCtrl;
                    const bool shift = ImGui::GetIO().KeyShift;

                    if (shift && m_lastSelectedIndex >= 0 &&
                        m_lastSelectedIndex <
                            static_cast<int32_t>(m_lastDisplayedOrder.size())) {
                        const int32_t start =
                            std::min(m_lastSelectedIndex, currentIndex);
                        const int32_t end =
                            std::max(m_lastSelectedIndex, currentIndex);
                        std::vector<UUID> rangeIds;
                        rangeIds.reserve(static_cast<size_t>(end - start + 1));
                        for (int32_t idx = start; idx <= end; ++idx) {
                            rangeIds.push_back(m_lastDisplayedOrder[idx]);
                        }
                        actionSys->executeAction(
                            "scene.select_entities",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::SelectEntitiesPayload{
                                .entityIds = std::move(rangeIds),
                                .clearExisting = !ctrl,
                                .toggle = false,
                            });
                    } else if (ctrl) {
                        actionSys->executeAction(
                            "scene.select_entities",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::SelectEntitiesPayload{
                                .entityIds = {row.id},
                                .clearExisting = false,
                                .toggle = true,
                            });
                        m_lastSelectedIndex = currentIndex;
                    } else {
                        actionSys->executeAction(
                            "scene.select_entities",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::SelectEntitiesPayload{
                                .entityIds = {row.id},
                                .clearExisting = true,
                                .toggle = false,
                            });
                        m_lastSelectedIndex = currentIndex;
                    }
                }

                if (doubleClicked) {
                    if (actionSys && reg.valid(row.ent) &&
                        reg.all_of<ECS::Comps::Module>(row.ent)) {
                        actionSys->executeAction(
                            "scene.enter_module",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::EnterModulePayload{
                                .moduleEntityId = row.id,
                            });
                        break;
                    }
                    if (actionSys) {
                        actionSys->executeAction(
                            "scene.select_entities",
                            Core::ActionSystem::ActionExecCtx::forScene(
                                session, sceneState.get(), sceneId),
                            Actions::SelectEntitiesPayload{
                                .entityIds = {row.id},
                                .clearExisting = true,
                                .toggle = false,
                            });
                    }
                    if (auto viewportPanel =
                            UIMain::getActiveSceneViewportPanel()) {
                        viewportPanel->focusCameraOnSelected();
                    }
                }
            }

            const ImGuiContext &g = *ImGui::GetCurrentContext();
            const ImGuiWindow *window = g.CurrentWindow;
            const auto drawList = ImGui::GetWindowDrawList();
            const float height = g.FontSize + (g.Style.FramePadding.y * 2);
            const float x = window->Pos.x;
            float y = window->DC.CursorPos.y;

            if (m_nodesKeyCounter & 1) {
                y += height;
            }

            while (y < window->Pos.y + window->Size.y) {
                drawList->AddRectFilled(
                    ImVec2(x, y),
                    ImVec2(x + window->Size.x, y + height),
                    itemAltBg,
                    0);
                y += height * 2;
            }

            ImGui::PopStyleVar(2);

            const ImVec2 remainingSpace = ImGui::GetContentRegionAvail();
            if (remainingSpace.x > 0.f && remainingSpace.y > 0.f) {
                if (ImGui::InvisibleButton("project_explorer_empty_click",
                                           remainingSpace) &&
                    actionSys) {
                    actionSys->executeAction(
                        "scene.select_entities",
                        Core::ActionSystem::ActionExecCtx::forScene(
                            session, sceneState.get(), sceneId),
                        Actions::SelectEntitiesPayload{
                            .entityIds = {},
                            .clearExisting = true,
                            .toggle = false,
                        });
                }
            }

            drawContextMenu();
        }
        ImGui::EndChild();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.f);
        if (totalComponents == 0) {
            ImGui::Text("No Components Added");
        } else if (totalComponents == 1) {
            ImGui::Text("%zu Component Added", totalComponents);
        } else {
            ImGui::Text("%zu Components Added", totalComponents);
        }

        if (totalSelected > 0) {
            ImGui::SameLine();
            ImGui::Text("(%zu Selected)", totalSelected);
        }
    }

    void ProjectExplorer::drawContextMenu() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f, 4.f));
        if (ImGui::BeginPopupContextWindow()) {
            auto &appCtx = GAppContext::getInstance();
            auto session = appCtx.hasSubSystem<ProjectSession>()
                               ? appCtx.getSubSystem<ProjectSession>()
                               : nullptr;
            auto actionSys =
                appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                    ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                    : nullptr;
            auto driverV2 =
                (session && session->hasSubSystem<Core::SceneDriverV2>())
                    ? session->getSubSystem<Core::SceneDriverV2>()
                    : nullptr;
            auto activeScene = driverV2 ? driverV2->getActiveScene() : nullptr;
            auto sceneState =
                activeScene ? activeScene->getSceneState() : nullptr;

            if (ImGui::MenuItem("Focus Selected", "F")) {
                if (auto viewportPanel =
                        UIMain::getActiveSceneViewportPanel()) {
                    viewportPanel->focusCameraOnSelected();
                }
            }

            if (actionSys && activeScene && sceneState) {
                const auto sceneCtx = Core::ActionSystem::ActionExecCtx::forScene(
                    session, sceneState.get(), activeScene->getSceneId());
                if (actionSys->canExecute("scene.create_module_from_selection",
                                          sceneCtx) &&
                    ImGui::MenuItem("Convert Selection to Module", "Ctrl+G")) {
                    actionSys->executeAction(
                        "scene.create_module_from_selection", sceneCtx);
                }
            }

            if (ImGui::MenuItem("Delete Selected", "Del") && actionSys &&
                activeScene && sceneState) {
                actionSys->executeAction(
                    "scene.del_sel",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), activeScene->getSceneId()));
            }

            if (ImGui::MenuItem("Clear Selection") && actionSys &&
                activeScene && sceneState) {
                actionSys->executeAction(
                    "scene.select_entities",
                    Core::ActionSystem::ActionExecCtx::forScene(
                        session, sceneState.get(), activeScene->getSceneId()),
                    Actions::SelectEntitiesPayload{
                        .entityIds = {},
                        .clearExisting = true,
                        .toggle = false,
                    });
            }

            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
    }

    bool ProjectExplorer::drawLeafNode(const size_t key,
                                       const uint64_t nodeId,
                                       const char *label,
                                       bool selected,
                                       const bool multiSelectMode,
                                       bool *doubleClicked) {
        (void)multiSelectMode;
        const ImGuiContext &g = *ImGui::GetCurrentContext();
        ImGuiWindow *window = g.CurrentWindow;
        const ImGuiID id = window->GetID(std::to_string(nodeId).c_str());
        const ImVec2 pos = window->DC.CursorPos;
        const auto drawList = ImGui::GetWindowDrawList();
        const auto colors = ImGui::GetStyle().Colors;

        if ((key & 1) == 0) {
            const float x = window->Pos.x;
            const float y = pos.y;
            drawList->AddRectFilled(
                ImVec2(x, y),
                ImVec2(x + window->Size.x,
                       y + g.FontSize + (g.Style.FramePadding.y * 2)),
                static_cast<ImColor>(colors[ImGuiCol_TableRowBgAlt]),
                0);
        }

        const ImRect bb(
            pos,
            ImVec2(window->Pos.x + window->Size.x - g.Style.FramePadding.x,
                   pos.y + g.FontSize + (g.Style.FramePadding.y * 2)));

        bool hovered = false;
        bool held = false;
        const bool pressed = ImGui::ButtonBehavior(
            bb, id, &hovered, &held, ImGuiButtonFlags_PressedOnClick);

        ImVec4 bgColor = ImVec4(0, 0, 0, 0);
        if (selected) {
            bgColor = colors[ImGuiCol_HeaderActive];
        } else if (hovered || held) {
            bgColor = colors[ImGuiCol_ButtonHovered];
        }

        if (bgColor.w > 0.0f) {
            const float x = window->Pos.x;
            const float y = pos.y;
            bgColor.w = 200.f / 255.f;
            drawList->AddRectFilled(
                ImVec2(x, y),
                ImVec2(x + window->Size.x,
                       y + g.FontSize + (g.Style.FramePadding.y * 2)),
                ImGui::GetColorU32(bgColor),
                0);
        }

        const auto fgColor = colors[ImGuiCol_Text];
        ImVec2 textStart = bb.Min;
        textStart.y += g.Style.FramePadding.y;
        textStart.x += g.Style.FramePadding.x;
        drawList->AddText(textStart,
                          IM_COL32(fgColor.x * 255,
                                   fgColor.y * 255,
                                   fgColor.z * 255,
                                   fgColor.w * 255),
                          label);

        ImGui::ItemSize(bb, g.Style.FramePadding.y * 2);
        ImGui::ItemAdd(bb, id);

        if (doubleClicked) {
            *doubleClicked =
                hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }

        return pressed;
    }

    void ProjectExplorer::groupSelectedNodes() {
        BESS_TRACE("[ProjectExplorer] Grouping is not yet migrated to Scene V2");
    }

    void ProjectExplorer::groupOnNets() {
        BESS_TRACE("[ProjectExplorer] Net grouping is not yet migrated to Scene V2");
    }
} // namespace Bess::UI
