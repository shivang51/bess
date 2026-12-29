#include "ui/ui_main/project_explorer.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/settings/viewport_theme.h"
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
#include <optional>

namespace Bess::UI {
    static constexpr auto windowName = Common::Helpers::concat(
        Icons::CodIcons::SYMBOL_CLASS, "  Project Explorer");

    namespace {
        namespace ECS = Core::Canvas::ECS;
        namespace Actions = Core::ActionSystem::Actions;

        enum class ExplorerKind : uint8_t {
            simComp,
            probe,
            monitorNode,
            textNode,
            imageNode,
            connection,
        };

        struct ExplorerRow {
            UUID id = UUID::null;
            entt::entity ent = entt::null;
            ExplorerKind kind = ExplorerKind::simComp;
            std::string displayLabel;
            std::string searchText;
            bool isSelected = false;
            bool matchesFilter = true;
            bool isGroupable = true;
        };

        struct GroupRow {
            UUID id = UUID::null;
            entt::entity ent = entt::null;
            std::string baseName;
            std::string searchText;
            bool isSelected = false;
            std::vector<UUID> memberIds;
        };

        std::vector<UUID> acceptDroppedNodeIds() {
            std::vector<UUID> ids;
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload *payload =
                        ImGui::AcceptDragDropPayload("TREE_NODE_PAYLOAD")) {
                    if (payload->Data &&
                        payload->DataSize >=
                            static_cast<int>(sizeof(uint64_t)) &&
                        (payload->DataSize %
                         static_cast<int>(sizeof(uint64_t))) == 0) {
                        const auto count = static_cast<size_t>(payload->DataSize) /
                                           sizeof(uint64_t);
                        const auto *raw =
                            static_cast<const uint64_t *>(payload->Data);
                        ids.reserve(count);
                        for (size_t i = 0; i < count; ++i) {
                            if (raw[i] != 0) {
                                ids.emplace_back(raw[i]);
                            }
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            return ids;
        }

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

        HashMap<UUID, ExplorerRow> itemRows;
        std::vector<GroupRow> groupRows;
        OrderedSet<UUID> groupedMemberIds;
        std::vector<UUID> selectedGroupableIds;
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

            if (const auto *groupNode =
                    reg.try_get<ECS::Comps::GroupNode>(ent)) {
                ++totalComponents;
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty()) ? lbl->text : "Group";
                GroupRow gr{
                    .id = id,
                    .ent = ent,
                    .baseName = baseName,
                    .searchText = Common::Helpers::toLowerCase(baseName),
                    .isSelected = isSelected,
                };
                for (const UUID &mId : groupNode->memberIds) {
                    const entt::entity mEnt = sceneState->findEntity(mId);
                    if (mEnt != entt::null && reg.valid(mEnt)) {
                        gr.memberIds.push_back(mId);
                        groupedMemberIds.insert(mId);
                    }
                }
                groupRows.push_back(std::move(gr));
            } else if (const auto *handle =
                           reg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                ++totalComponents;
                if (isSelected) {
                    selectedGroupableIds.push_back(id);
                }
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

                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                bool matches = true;
                if (anyTypeFilter) {
                    matches =
                        (m_filterInputs && isInput) ||
                        (m_filterOutputs && isOutput);
                }
                if (matches && !lowerQuery.empty() &&
                    !lowerName.contains(lowerQuery)) {
                    matches = false;
                }

                itemRows.emplace(
                    id,
                    ExplorerRow{
                        .id = id,
                        .ent = ent,
                        .kind = ExplorerKind::simComp,
                        .displayLabel = std::format(
                            " {}   {}",
                            resolveSimIcon(reg, ent, *handle),
                            baseName),
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .matchesFilter = matches,
                        .isGroupable = true,
                    });
            } else if (const auto *probe =
                           reg.try_get<ECS::Comps::PortProbe>(ent)) {
                ++totalComponents;
                if (isSelected) {
                    selectedGroupableIds.push_back(id);
                }
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty()) ? lbl->text : "Probe";
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                bool matches = !anyTypeFilter || m_filterProbes;
                if (matches && !lowerQuery.empty() &&
                    !lowerName.contains(lowerQuery)) {
                    matches = false;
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

                itemRows.emplace(
                    id,
                    ExplorerRow{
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
                        .matchesFilter = matches,
                        .isGroupable = true,
                    });
            } else if (const auto *monNode =
                           reg.try_get<ECS::Comps::MonitorNode>(ent)) {
                ++totalComponents;
                if (isSelected) {
                    selectedGroupableIds.push_back(id);
                }
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty()) ? lbl->text : "Monitor Node";
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                bool matches = !anyTypeFilter || m_filterProbes;
                if (matches && !lowerQuery.empty() &&
                    !lowerName.contains(lowerQuery)) {
                    matches = false;
                }
                itemRows.emplace(
                    id,
                    ExplorerRow{
                        .id = id,
                        .ent = ent,
                        .kind = ExplorerKind::monitorNode,
                        .displayLabel = std::format(
                            " {}   {} [{}]",
                            Icons::FontAwesomeIcons::FA_DISPLAY,
                            baseName,
                            monNode->probedPortIds.size()),
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .matchesFilter = matches,
                        .isGroupable = true,
                    });
            } else if (const auto *textNode =
                           reg.try_get<ECS::Comps::TextNode>(ent)) {
                ++totalComponents;
                if (isSelected) {
                    selectedGroupableIds.push_back(id);
                }
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty())
                        ? lbl->text
                        : (!textNode->text.empty() ? textNode->text : "Text");
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                bool matches = !anyTypeFilter;
                if (matches && !lowerQuery.empty() &&
                    !lowerName.contains(lowerQuery)) {
                    matches = false;
                }
                itemRows.emplace(
                    id,
                    ExplorerRow{
                        .id = id,
                        .ent = ent,
                        .kind = ExplorerKind::textNode,
                        .displayLabel = std::format(
                            " {}   {}",
                            Icons::FontAwesomeIcons::FA_FONT,
                            baseName),
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .matchesFilter = matches,
                        .isGroupable = true,
                    });
            } else if (reg.all_of<ECS::Comps::ImageNode>(ent)) {
                ++totalComponents;
                if (isSelected) {
                    selectedGroupableIds.push_back(id);
                }
                const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                const std::string baseName =
                    (lbl && !lbl->text.empty()) ? lbl->text : "Image";
                const std::string lowerName =
                    Common::Helpers::toLowerCase(baseName);
                bool matches = !anyTypeFilter;
                if (matches && !lowerQuery.empty() &&
                    !lowerName.contains(lowerQuery)) {
                    matches = false;
                }
                itemRows.emplace(
                    id,
                    ExplorerRow{
                        .id = id,
                        .ent = ent,
                        .kind = ExplorerKind::imageNode,
                        .displayLabel = std::format(
                            " {}   {}",
                            Icons::FontAwesomeIcons::FA_IMAGE,
                            baseName),
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .matchesFilter = matches,
                        .isGroupable = true,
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
                itemRows.emplace(
                    id,
                    ExplorerRow{
                        .id = id,
                        .ent = ent,
                        .kind = ExplorerKind::connection,
                        .displayLabel = std::format(
                            " {}   {}",
                            Icons::FontAwesomeIcons::FA_LINK,
                            baseName),
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .matchesFilter = true,
                        .isGroupable = false,
                    });
            }
        }

        auto sortRows = [](std::vector<const ExplorerRow *> &list) {
            std::ranges::sort(
                list, [](const ExplorerRow *a, const ExplorerRow *b) {
                    if (a->kind != b->kind) {
                        return static_cast<uint8_t>(a->kind) <
                               static_cast<uint8_t>(b->kind);
                    }
                    if (a->searchText != b->searchText) {
                        return a->searchText < b->searchText;
                    }
                    return static_cast<uint64_t>(a->id) <
                           static_cast<uint64_t>(b->id);
                });
        };

        std::ranges::sort(groupRows, [](const GroupRow &a, const GroupRow &b) {
            if (a.searchText != b.searchText) {
                return a.searchText < b.searchText;
            }
            return static_cast<uint64_t>(a.id) < static_cast<uint64_t>(b.id);
        });

        std::vector<const ExplorerRow *> ungroupedRows;
        ungroupedRows.reserve(itemRows.size());
        for (const auto &[id, row] : itemRows) {
            if (!groupedMemberIds.contains(id) && row.matchesFilter) {
                ungroupedRows.push_back(&row);
            }
        }
        sortRows(ungroupedRows);

        m_isMultiSelected = totalSelected > 1;
        const std::vector<UUID> prevDisplayedOrder = m_lastDisplayedOrder;
        std::vector<UUID> displayedOrder;
        displayedOrder.reserve(groupRows.size() + itemRows.size());

        struct PendingGroupDrop {
            UUID targetGroupId = UUID::null; // null = ungroup to root
            std::vector<UUID> memberIds;
        };
        std::vector<PendingGroupDrop> pendingDrops;
        std::vector<std::pair<UUID, std::string>> pendingRenames;
        UUID pendingEnterModule = UUID::null;
        UUID pendingFocusEntity = UUID::null;
        std::optional<Actions::SelectEntitiesPayload> pendingSelection;

        auto handleRowSelection = [&](const UUID &rowId, int32_t currentIndex) {
            if (!actionSys) {
                return;
            }
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            const bool shift = ImGui::GetIO().KeyShift;

            if (shift && m_lastSelectedIndex >= 0 &&
                m_lastSelectedIndex <
                    static_cast<int32_t>(prevDisplayedOrder.size()) &&
                currentIndex <
                    static_cast<int32_t>(prevDisplayedOrder.size())) {
                const int32_t start =
                    std::min(m_lastSelectedIndex, currentIndex);
                const int32_t end = std::max(m_lastSelectedIndex, currentIndex);
                std::vector<UUID> rangeIds;
                rangeIds.reserve(static_cast<size_t>(end - start + 1));
                for (int32_t idx = start; idx <= end; ++idx) {
                    rangeIds.push_back(prevDisplayedOrder[idx]);
                }
                pendingSelection = Actions::SelectEntitiesPayload{
                    .entityIds = std::move(rangeIds),
                    .clearExisting = !ctrl,
                    .toggle = false,
                };
            } else if (ctrl) {
                pendingSelection = Actions::SelectEntitiesPayload{
                    .entityIds = {rowId},
                    .clearExisting = false,
                    .toggle = true,
                };
                m_lastSelectedIndex = currentIndex;
            } else {
                pendingSelection = Actions::SelectEntitiesPayload{
                    .entityIds = {rowId},
                    .clearExisting = true,
                    .toggle = false,
                };
                m_lastSelectedIndex = currentIndex;
            }
        };

        auto drawItemRow = [&](const ExplorerRow &row) {
            displayedOrder.push_back(row.id);
            const int32_t currentIndex =
                static_cast<int32_t>(displayedOrder.size() - 1);

            const bool isModule =
                reg.valid(row.ent) && reg.all_of<ECS::Comps::Module>(row.ent);
            if (isModule) {
                const auto &mc = ViewportTheme::colors.moduleColor;
                ImGui::PushStyleColor(
                    ImGuiCol_Text, ImVec4(mc.r, mc.g, mc.b, mc.a));
            }

            bool doubleClicked = false;
            const bool clicked = drawLeafNode(m_nodesKeyCounter++,
                                              row.id,
                                              row.displayLabel.c_str(),
                                              row.isSelected,
                                              totalSelected > 1,
                                              &doubleClicked);
            if (isModule) {
                ImGui::PopStyleColor();
            }

            if (row.isGroupable && ImGui::BeginDragDropSource()) {
                std::vector<uint64_t> payloadData;
                if (row.isSelected && !selectedGroupableIds.empty()) {
                    payloadData.reserve(selectedGroupableIds.size());
                    for (const UUID &selId : selectedGroupableIds) {
                        payloadData.push_back(static_cast<uint64_t>(selId));
                    }
                } else {
                    payloadData.push_back(static_cast<uint64_t>(row.id));
                }
                ImGui::SetDragDropPayload(
                    "TREE_NODE_PAYLOAD",
                    payloadData.data(),
                    payloadData.size() * sizeof(uint64_t));
                if (payloadData.size() == 1) {
                    ImGui::TextUnformatted(row.displayLabel.c_str());
                } else {
                    ImGui::Text("Dragging %zu nodes", payloadData.size());
                }
                ImGui::EndDragDropSource();
            }

            if (clicked) {
                handleRowSelection(row.id, currentIndex);
            }
            if (doubleClicked) {
                if (isModule) {
                    pendingEnterModule = row.id;
                } else {
                    pendingFocusEntity = row.id;
                }
            }
        };

        const float footerHeight = ImGui::GetTextLineHeightWithSpacing() +
                                   (style.ItemSpacing.y * 2) +
                                   style.WindowPadding.y;
        if (ImGui::BeginChild(
                "project_explorer_list", ImVec2(0.f, -footerHeight), false)) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));

            constexpr ImGuiTreeNodeFlags groupTreeFlags =
                ImGuiTreeNodeFlags_DefaultOpen |
                ImGuiTreeNodeFlags_DrawLinesFull;
            m_nodesKeyCounter = 0;

            for (const auto &grp : groupRows) {
                const bool nameMatches =
                    !anyTypeFilter &&
                    (lowerQuery.empty() || grp.searchText.contains(lowerQuery));
                std::vector<const ExplorerRow *> visibleMembers;
                visibleMembers.reserve(grp.memberIds.size());
                for (const UUID &mId : grp.memberIds) {
                    const auto it = itemRows.find(mId);
                    if (it == itemRows.end()) {
                        continue;
                    }
                    if (it->second.matchesFilter ||
                        (nameMatches && !lowerQuery.empty())) {
                        visibleMembers.push_back(&it->second);
                    }
                }
                sortRows(visibleMembers);

                if (!nameMatches && visibleMembers.empty()) {
                    continue;
                }

                displayedOrder.push_back(grp.id);
                const int32_t groupIndex =
                    static_cast<int32_t>(displayedOrder.size() - 1);
                const size_t rowKey = m_nodesKeyCounter++;

                const uint64_t rawGroupId = static_cast<uint64_t>(grp.id);
                const int stableId =
                    static_cast<int>(rawGroupId ^ (rawGroupId >> 32));
                ImGui::PushID(stableId);
                const ImGuiID openId = ImGui::GetCurrentWindow()->GetID("open");
                bool opened =
                    ImGui::GetCurrentWindow()->DC.StateStorage->GetInt(openId,
                                                                       1) != 0;
                ImGui::PopID();

                const char *folderIcon =
                    opened ? Icons::FontAwesomeIcons::FA_FOLDER_OPEN
                           : Icons::FontAwesomeIcons::FA_FOLDER;
                std::string editableName = grp.baseName;
                const auto [isOpen, clicked] = Widgets::EditableTreeNode(
                    rowKey,
                    editableName,
                    grp.isSelected,
                    groupTreeFlags,
                    folderIcon,
                    ViewportTheme::colors.groupColor,
                    "",
                    rawGroupId);

                if (editableName != grp.baseName && !editableName.empty()) {
                    pendingRenames.emplace_back(grp.id, editableName);
                }

                if (auto dropped = acceptDroppedNodeIds(); !dropped.empty()) {
                    pendingDrops.push_back(PendingGroupDrop{
                        .targetGroupId = grp.id,
                        .memberIds = std::move(dropped),
                    });
                }

                if (clicked) {
                    handleRowSelection(grp.id, groupIndex);
                }

                if (isOpen) {
                    for (const ExplorerRow *member : visibleMembers) {
                        drawItemRow(*member);
                    }
                    ImGui::TreePop();
                }
            }

            for (const ExplorerRow *row : ungroupedRows) {
                drawItemRow(*row);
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
                    pendingSelection = Actions::SelectEntitiesPayload{
                        .entityIds = {},
                        .clearExisting = true,
                        .toggle = false,
                    };
                }
                if (auto dropped = acceptDroppedNodeIds(); !dropped.empty()) {
                    pendingDrops.push_back(PendingGroupDrop{
                        .targetGroupId = UUID::null,
                        .memberIds = std::move(dropped),
                    });
                }
            }

            drawContextMenu();
        }
        ImGui::EndChild();

        m_lastDisplayedOrder = std::move(displayedOrder);

        if (actionSys) {
            auto makeCtx = [&]() {
                return Core::ActionSystem::ActionExecCtx::forScene(
                    session, sceneState.get(), sceneId);
            };

            for (auto &[entId, newName] : pendingRenames) {
                actionSys->executeAction(
                    "scene.rename_entity",
                    makeCtx(),
                    Actions::RenameEntityPayload{
                        .entityId = entId,
                        .name = std::move(newName),
                    });
            }

            for (auto &drop : pendingDrops) {
                if (drop.targetGroupId != UUID::null) {
                    actionSys->executeAction(
                        "scene.set_group_style",
                        makeCtx(),
                        Actions::SetGroupStylePayload{
                            .entityId = drop.targetGroupId,
                            .addMembers = std::move(drop.memberIds),
                        });
                } else {
                    // Dropping onto root removes items from their current group.
                    std::vector<std::pair<UUID, std::vector<UUID>>> removals;
                    reg.view<ECS::Comps::Id, ECS::Comps::GroupNode>().each(
                        [&](entt::entity,
                            const ECS::Comps::Id &gId,
                            const ECS::Comps::GroupNode &grp) {
                            std::vector<UUID> toRemove;
                            for (const UUID &mId : drop.memberIds) {
                                if (grp.memberIds.contains(mId)) {
                                    toRemove.push_back(mId);
                                }
                            }
                            if (!toRemove.empty()) {
                                removals.emplace_back(gId.id,
                                                      std::move(toRemove));
                            }
                        });
                    for (auto &[gId, toRemove] : removals) {
                        actionSys->executeAction(
                            "scene.set_group_style",
                            makeCtx(),
                            Actions::SetGroupStylePayload{
                                .entityId = gId,
                                .removeMembers = std::move(toRemove),
                            });
                    }
                }
            }

            if (pendingEnterModule != UUID::null) {
                actionSys->executeAction(
                    "scene.enter_module",
                    makeCtx(),
                    Actions::EnterModulePayload{
                        .moduleEntityId = pendingEnterModule,
                    });
            } else if (pendingFocusEntity != UUID::null) {
                actionSys->executeAction(
                    "scene.select_entities",
                    makeCtx(),
                    Actions::SelectEntitiesPayload{
                        .entityIds = {pendingFocusEntity},
                        .clearExisting = true,
                        .toggle = false,
                    });
                if (auto viewportPanel = UIMain::getActiveSceneViewportPanel()) {
                    viewportPanel->focusCameraOnSelected();
                }
            } else if (pendingSelection.has_value()) {
                actionSys->executeAction(
                    "scene.select_entities",
                    makeCtx(),
                    std::move(*pendingSelection));
            }
        }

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
                if (actionSys->canExecute("scene.add_group", sceneCtx) &&
                    ImGui::MenuItem("Group Selected", "Ctrl+G")) {
                    actionSys->executeAction("scene.add_group", sceneCtx);
                }
                if (actionSys->canExecute("scene.ungroup", sceneCtx) &&
                    ImGui::MenuItem("Ungroup", "Ctrl+Shift+G")) {
                    actionSys->executeAction("scene.ungroup", sceneCtx);
                }
                if (ImGui::MenuItem("Create Empty Group")) {
                    glm::vec2 pos{0.f};
                    if (auto vp = UIMain::getTargetSceneViewportPanel()) {
                        if (auto cam = vp->getCamera()) {
                            pos = cam->getPos();
                        }
                    }
                    actionSys->executeAction(
                        "scene.add_group",
                        sceneCtx,
                        Actions::AddGroupPayload{
                            .pos = glm::vec3(pos.x, pos.y, 0.f),
                            .name = "Group",
                            .wrapSelectionIfEmpty = false,
                        });
                }
                if (actionSys->canExecute("scene.create_module_from_selection",
                                          sceneCtx) &&
                    ImGui::MenuItem("Convert Selection to Module", "Ctrl+M")) {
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
        if (!actionSys || !activeScene || !activeScene->getSceneState()) {
            return;
        }
        actionSys->executeAction(
            "scene.add_group",
            Core::ActionSystem::ActionExecCtx::forScene(
                session,
                activeScene->getSceneState().get(),
                activeScene->getSceneId()));
    }

    void ProjectExplorer::groupOnNets() {
        BESS_TRACE("[ProjectExplorer] Net grouping is not yet migrated to Scene V2");
    }
} // namespace Bess::UI
