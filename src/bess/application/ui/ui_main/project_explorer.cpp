#include "ui/ui_main/project_explorer.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/scene_driver.h"
#include "bess_core/scene/slot_ops.h"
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
            std::string baseName;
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
            bool nameMatches = true;
            bool hasVisibleContent = false;
            std::vector<UUID> memberIds;
            std::vector<UUID> childGroupIds;
            std::vector<UUID> visibleChildGroupIds;
            std::vector<UUID> visibleMemberIds;
        };

        uint64_t hashStringView(std::string_view sv) noexcept {
            uint64_t h = 14695981039346656037ULL;
            for (const unsigned char c : sv) {
                h ^= c;
                h *= 1099511628211ULL;
            }
            return h;
        }

        void hashCombine(uint64_t &seed, uint64_t value) noexcept {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
        }

        uint64_t computeExplorerFingerprint(const entt::registry &reg) {
            uint64_t fp = 0x517cc1b727220a95ULL;
            size_t count = 0;
            auto rootView =
                reg.view<ECS::Comps::Id>(entt::exclude<ECS::Comps::Parent>);
            for (const auto ent : rootView) {
                if (reg.all_of<ECS::Comps::ConnectionJoint>(ent)) {
                    continue;
                }
                ++count;
                uint64_t eHash =
                    static_cast<uint64_t>(rootView.get<ECS::Comps::Id>(ent).id);
                hashCombine(eHash, static_cast<uint64_t>(ent));

                uint64_t flags = 0;
                if (reg.all_of<ECS::Comps::Selected>(ent)) {
                    flags |= 1u;
                }
                if (reg.all_of<ECS::Comps::Module>(ent)) {
                    flags |= 2u;
                }
                if (const auto *lbl = reg.try_get<ECS::Comps::Label>(ent)) {
                    hashCombine(eHash, hashStringView(lbl->text));
                }
                if (const auto *grp = reg.try_get<ECS::Comps::GroupNode>(ent)) {
                    flags |= 4u;
                    hashCombine(eHash, grp->memberIds.size());
                    for (const UUID &mId : grp->memberIds) {
                        hashCombine(eHash, static_cast<uint64_t>(mId));
                    }
                } else if (const auto *handle =
                               reg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                    flags |= 8u;
                    hashCombine(eHash,
                                reinterpret_cast<uintptr_t>(handle->def.get()));
                } else if (const auto *probe =
                               reg.try_get<ECS::Comps::PortProbe>(ent)) {
                    flags |= 16u;
                    hashCombine(eHash,
                                static_cast<uint64_t>(probe->probedPortId));
                } else if (const auto *mon =
                               reg.try_get<ECS::Comps::MonitorNode>(ent)) {
                    flags |= 32u;
                    hashCombine(eHash, mon->probedPortIds.size());
                } else if (const auto *txt =
                               reg.try_get<ECS::Comps::TextNode>(ent)) {
                    flags |= 64u;
                    hashCombine(eHash, hashStringView(txt->text));
                } else if (reg.all_of<ECS::Comps::ImageNode>(ent)) {
                    flags |= 128u;
                } else if (reg.all_of<ECS::Comps::Connection>(ent)) {
                    flags |= 256u;
                }
                hashCombine(eHash, flags);

                fp ^= eHash;
                fp += eHash * 0x9e3779b97f4a7c15ULL;
            }
            hashCombine(fp, static_cast<uint64_t>(count));
            return fp;
        }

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
                        const auto count =
                            static_cast<size_t>(payload->DataSize) /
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

    struct ProjectExplorer::ExplorerCache {
        UUID sceneId = UUID::null;
        std::string searchQuery;
        uint8_t filterMask = 0;
        uint64_t fingerprint = 0;
        bool valid = false;

        size_t totalComponents = 0;
        size_t totalSelected = 0;
        HashMap<UUID, ExplorerRow> itemRows;
        HashMap<UUID, GroupRow> groupRowsById;
        std::vector<UUID> topLevelGroupIds;
        std::vector<UUID> ungroupedRowIds;
        std::vector<UUID> selectedGroupableIds;
    };

    ProjectExplorer::ProjectExplorer()
        : Panel(std::string(windowName.data())),
          m_cache(std::make_unique<ExplorerCache>()) {
        m_defaultDock = Dock::left;
        m_visible = true;
    }

    ProjectExplorer::~ProjectExplorer() = default;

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
        const uint8_t filterMask = static_cast<uint8_t>(
            (m_filterInputs ? 1u : 0u) | (m_filterOutputs ? 2u : 0u) |
            (m_filterProbes ? 4u : 0u) | (m_filterConnections ? 8u : 0u));
        const uint64_t fingerprint = computeExplorerFingerprint(reg);

        auto &cache = *m_cache;
        const bool needsRebuild = !cache.valid || cache.sceneId != sceneId ||
                                  cache.filterMask != filterMask ||
                                  cache.searchQuery != m_searchQuery ||
                                  cache.fingerprint != fingerprint;

        if (needsRebuild) {
            const std::string lowerQuery =
                Common::Helpers::toLowerCase(m_searchQuery);

            cache.itemRows.clear();
            cache.groupRowsById.clear();
            cache.topLevelGroupIds.clear();
            cache.ungroupedRowIds.clear();
            cache.selectedGroupableIds.clear();
            cache.totalComponents = 0;
            cache.totalSelected = 0;

            OrderedSet<UUID> groupedMemberIds;

            auto rootView =
                reg.view<ECS::Comps::Id>(entt::exclude<ECS::Comps::Parent>);
            for (const auto ent : rootView) {
                if (reg.all_of<ECS::Comps::ConnectionJoint>(ent)) {
                    continue;
                }

                const UUID id = rootView.get<ECS::Comps::Id>(ent).id;
                const bool isSelected = reg.all_of<ECS::Comps::Selected>(ent);
                if (isSelected) {
                    ++cache.totalSelected;
                }

                if (const auto *groupNode =
                        reg.try_get<ECS::Comps::GroupNode>(ent)) {
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
                    }
                    const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                    const std::string baseName =
                        (lbl && !lbl->text.empty()) ? lbl->text : "Group";
                    const std::string lowerName =
                        Common::Helpers::toLowerCase(baseName);
                    GroupRow gr{
                        .id = id,
                        .ent = ent,
                        .baseName = baseName,
                        .searchText = lowerName,
                        .isSelected = isSelected,
                        .nameMatches =
                            !anyTypeFilter && (lowerQuery.empty() ||
                                               lowerName.contains(lowerQuery)),
                    };
                    for (const UUID &mId : groupNode->memberIds) {
                        if (mId == id) {
                            continue;
                        }
                        const entt::entity mEnt = sceneState->findEntity(mId);
                        if (mEnt != entt::null && reg.valid(mEnt)) {
                            gr.memberIds.push_back(mId);
                            groupedMemberIds.insert(mId);
                        }
                    }
                    cache.groupRowsById.emplace(id, std::move(gr));
                } else if (const auto *handle =
                               reg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
                    }
                    const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                    const std::string baseName =
                        (lbl && !lbl->text.empty())
                            ? lbl->text
                            : (handle->def ? handle->def->getName()
                                           : "Component");

                    const bool isInput =
                        handle->def &&
                        handle->def->getBehaviorType() ==
                            SimEngine::ComponentBehaviorType::input;
                    const bool isOutput =
                        handle->def &&
                        handle->def->getBehaviorType() ==
                            SimEngine::ComponentBehaviorType::output;

                    const std::string lowerName =
                        Common::Helpers::toLowerCase(baseName);
                    bool matches = true;
                    if (anyTypeFilter) {
                        matches = (m_filterInputs && isInput) ||
                                  (m_filterOutputs && isOutput);
                    }
                    if (matches && !lowerQuery.empty() &&
                        !lowerName.contains(lowerQuery)) {
                        matches = false;
                    }

                    cache.itemRows.emplace(
                        id,
                        ExplorerRow{
                            .id = id,
                            .ent = ent,
                            .kind = ExplorerKind::simComp,
                            .baseName = baseName,
                            .displayLabel =
                                std::format(" {}   {}",
                                            resolveSimIcon(reg, ent, *handle),
                                            baseName),
                            .searchText = lowerName,
                            .isSelected = isSelected,
                            .matchesFilter = matches,
                            .isGroupable = true,
                        });
                } else if (reg.all_of<ECS::Comps::PortProbe>(ent)) {
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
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

                    cache.itemRows.emplace(id,
                                           ExplorerRow{
                                               .id = id,
                                               .ent = ent,
                                               .kind = ExplorerKind::probe,
                                               .baseName = baseName,
                                               .displayLabel = {},
                                               .searchText = lowerName,
                                               .isSelected = isSelected,
                                               .matchesFilter = matches,
                                               .isGroupable = true,
                                           });
                } else if (const auto *monNode =
                               reg.try_get<ECS::Comps::MonitorNode>(ent)) {
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
                    }
                    const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                    const std::string baseName = (lbl && !lbl->text.empty())
                                                     ? lbl->text
                                                     : "Monitor Node";
                    const std::string lowerName =
                        Common::Helpers::toLowerCase(baseName);
                    bool matches = !anyTypeFilter || m_filterProbes;
                    if (matches && !lowerQuery.empty() &&
                        !lowerName.contains(lowerQuery)) {
                        matches = false;
                    }
                    cache.itemRows.emplace(
                        id,
                        ExplorerRow{
                            .id = id,
                            .ent = ent,
                            .kind = ExplorerKind::monitorNode,
                            .baseName = baseName,
                            .displayLabel =
                                std::format(" {}   {} [{}]",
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
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
                    }
                    const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
                    const std::string baseName =
                        (lbl && !lbl->text.empty())
                            ? lbl->text
                            : (!textNode->text.empty() ? textNode->text
                                                       : "Text");
                    const std::string lowerName =
                        Common::Helpers::toLowerCase(baseName);
                    bool matches = !anyTypeFilter;
                    if (matches && !lowerQuery.empty() &&
                        !lowerName.contains(lowerQuery)) {
                        matches = false;
                    }
                    cache.itemRows.emplace(
                        id,
                        ExplorerRow{
                            .id = id,
                            .ent = ent,
                            .kind = ExplorerKind::textNode,
                            .baseName = baseName,
                            .displayLabel =
                                std::format(" {}   {}",
                                            Icons::FontAwesomeIcons::FA_FONT,
                                            baseName),
                            .searchText = lowerName,
                            .isSelected = isSelected,
                            .matchesFilter = matches,
                            .isGroupable = true,
                        });
                } else if (reg.all_of<ECS::Comps::ImageNode>(ent)) {
                    ++cache.totalComponents;
                    if (isSelected) {
                        cache.selectedGroupableIds.push_back(id);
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
                    cache.itemRows.emplace(
                        id,
                        ExplorerRow{
                            .id = id,
                            .ent = ent,
                            .kind = ExplorerKind::imageNode,
                            .baseName = baseName,
                            .displayLabel =
                                std::format(" {}   {}",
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
                    if (!lowerQuery.empty() &&
                        !lowerName.contains(lowerQuery)) {
                        continue;
                    }
                    cache.itemRows.emplace(
                        id,
                        ExplorerRow{
                            .id = id,
                            .ent = ent,
                            .kind = ExplorerKind::connection,
                            .baseName = baseName,
                            .displayLabel =
                                std::format(" {}   {}",
                                            Icons::FontAwesomeIcons::FA_LINK,
                                            baseName),
                            .searchText = lowerName,
                            .isSelected = isSelected,
                            .matchesFilter = true,
                            .isGroupable = false,
                        });
                }
            }

            auto sortRowIds = [&](std::vector<UUID> &ids) {
                std::ranges::sort(ids, [&](const UUID &idA, const UUID &idB) {
                    const auto &a = cache.itemRows.at(idA);
                    const auto &b = cache.itemRows.at(idB);
                    if (a.kind != b.kind) {
                        return static_cast<uint8_t>(a.kind) <
                               static_cast<uint8_t>(b.kind);
                    }
                    if (a.searchText != b.searchText) {
                        return a.searchText < b.searchText;
                    }
                    return static_cast<uint64_t>(a.id) <
                           static_cast<uint64_t>(b.id);
                });
            };

            auto sortGroupIds = [&](std::vector<UUID> &ids) {
                std::ranges::sort(ids, [&](const UUID &idA, const UUID &idB) {
                    const auto &a = cache.groupRowsById.at(idA);
                    const auto &b = cache.groupRowsById.at(idB);
                    if (a.searchText != b.searchText) {
                        return a.searchText < b.searchText;
                    }
                    return static_cast<uint64_t>(a.id) <
                           static_cast<uint64_t>(b.id);
                });
            };

            for (auto &[gId, grp] : cache.groupRowsById) {
                for (const UUID &mId : grp.memberIds) {
                    if (mId == gId) {
                        continue;
                    }
                    if (cache.groupRowsById.contains(mId)) {
                        grp.childGroupIds.push_back(mId);
                    }
                }
                sortGroupIds(grp.childGroupIds);
            }

            // Compute recursive visibility bottom-up with cycle protection so
            // parent folders remain visible when any nested item matches.
            auto computeGroupVisibility = [&](auto &self,
                                              const UUID &gId,
                                              bool ancestorNameMatched,
                                              HashSet<UUID> &visiting) -> bool {
                if (!visiting.insert(gId).second) {
                    return false;
                }
                auto it = cache.groupRowsById.find(gId);
                if (it == cache.groupRowsById.end()) {
                    return false;
                }
                auto &grp = it->second;
                const bool inheritedNameMatch =
                    ancestorNameMatched ||
                    (grp.nameMatches && !lowerQuery.empty());

                grp.visibleMemberIds.clear();
                grp.visibleMemberIds.reserve(grp.memberIds.size());
                for (const UUID &mId : grp.memberIds) {
                    const auto itemIt = cache.itemRows.find(mId);
                    if (itemIt == cache.itemRows.end()) {
                        continue;
                    }
                    if (itemIt->second.matchesFilter || inheritedNameMatch) {
                        grp.visibleMemberIds.push_back(mId);
                    }
                }
                sortRowIds(grp.visibleMemberIds);

                grp.visibleChildGroupIds.clear();
                grp.visibleChildGroupIds.reserve(grp.childGroupIds.size());
                for (const UUID &childGroupId : grp.childGroupIds) {
                    if (self(
                            self, childGroupId, inheritedNameMatch, visiting)) {
                        grp.visibleChildGroupIds.push_back(childGroupId);
                    }
                }

                visiting.erase(gId);
                grp.hasVisibleContent = grp.nameMatches || inheritedNameMatch ||
                                        !grp.visibleChildGroupIds.empty() ||
                                        !grp.visibleMemberIds.empty();
                return grp.hasVisibleContent;
            };

            for (const auto &[gId, _] : cache.groupRowsById) {
                if (!groupedMemberIds.contains(gId)) {
                    cache.topLevelGroupIds.push_back(gId);
                }
            }
            sortGroupIds(cache.topLevelGroupIds);

            {
                HashSet<UUID> visiting;
                for (const UUID &gId : cache.topLevelGroupIds) {
                    computeGroupVisibility(
                        computeGroupVisibility, gId, false, visiting);
                }
            }

            cache.ungroupedRowIds.reserve(cache.itemRows.size());
            for (const auto &[id, row] : cache.itemRows) {
                if (!groupedMemberIds.contains(id) && row.matchesFilter) {
                    cache.ungroupedRowIds.push_back(id);
                }
            }
            sortRowIds(cache.ungroupedRowIds);

            cache.sceneId = sceneId;
            cache.searchQuery = m_searchQuery;
            cache.filterMask = filterMask;
            cache.fingerprint = fingerprint;
            cache.valid = true;
        }

        const size_t totalComponents = cache.totalComponents;
        const size_t totalSelected = cache.totalSelected;

        m_isMultiSelected = totalSelected > 1;
        const std::vector<UUID> prevDisplayedOrder = m_lastDisplayedOrder;
        std::vector<UUID> displayedOrder;
        displayedOrder.reserve(cache.groupRowsById.size() +
                               cache.ungroupedRowIds.size());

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

        auto drawItemRow =
            [&](const ExplorerRow &row, size_t rowKey, int32_t currentIndex) {
                const bool isModule = reg.valid(row.ent) &&
                                      reg.all_of<ECS::Comps::Module>(row.ent);
                if (isModule) {
                    const auto &mc = ViewportTheme::colors.moduleColor;
                    ImGui::PushStyleColor(ImGuiCol_Text,
                                          ImVec4(mc.r, mc.g, mc.b, mc.a));
                }

                std::string dynamicLabel;
                const char *labelCStr = row.displayLabel.c_str();
                if (row.kind == ExplorerKind::probe) {
                    std::string badge = "--";
                    if (reg.valid(row.ent)) {
                        if (const auto *probe =
                                reg.try_get<ECS::Comps::PortProbe>(row.ent);
                            probe && probe->probedPortId != UUID::null) {
                            const entt::entity pEnt =
                                sceneState->findEntity(probe->probedPortId);
                            if (pEnt != entt::null && reg.valid(pEnt)) {
                                if (const auto *stateCache =
                                        reg.try_get<ECS::Comps::PortStateCache>(
                                            pEnt)) {
                                    badge = Core::Canvas::formatPortState(
                                        stateCache->state,
                                        Core::Canvas::PortStateFormat::compact);
                                }
                            }
                        }
                    }
                    dynamicLabel =
                        std::format(" {}   {} [{}]",
                                    Icons::FontAwesomeIcons::FA_CROSSHAIRS,
                                    row.baseName,
                                    badge);
                    labelCStr = dynamicLabel.c_str();
                }

                bool doubleClicked = false;
                const bool clicked = drawLeafNode(rowKey,
                                                  row.id,
                                                  labelCStr,
                                                  row.isSelected,
                                                  totalSelected > 1,
                                                  &doubleClicked);
                if (isModule) {
                    ImGui::PopStyleColor();
                }

                if (row.isGroupable && ImGui::BeginDragDropSource()) {
                    std::vector<uint64_t> payloadData;
                    if (row.isSelected && !cache.selectedGroupableIds.empty()) {
                        payloadData.reserve(cache.selectedGroupableIds.size());
                        for (const UUID &selId : cache.selectedGroupableIds) {
                            payloadData.push_back(static_cast<uint64_t>(selId));
                        }
                    } else {
                        payloadData.push_back(static_cast<uint64_t>(row.id));
                    }
                    ImGui::SetDragDropPayload("TREE_NODE_PAYLOAD",
                                              payloadData.data(),
                                              payloadData.size() *
                                                  sizeof(uint64_t));
                    if (payloadData.size() == 1) {
                        ImGui::TextUnformatted(labelCStr);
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

            const ImGuiContext &ctxForHeight = *ImGui::GetCurrentContext();
            const float leafRowHeight =
                ctxForHeight.FontSize +
                (ctxForHeight.Style.FramePadding.y * 2.f);

            auto drawGroupTree = [&](auto &self,
                                     const UUID &groupId,
                                     HashSet<UUID> &visiting) -> void {
                if (!visiting.insert(groupId).second) {
                    return;
                }
                const auto grpIt = cache.groupRowsById.find(groupId);
                if (grpIt == cache.groupRowsById.end()) {
                    visiting.erase(groupId);
                    return;
                }
                const auto &grp = grpIt->second;
                if (!grp.hasVisibleContent) {
                    visiting.erase(groupId);
                    return;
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
                const auto [isOpen, clicked] =
                    Widgets::EditableTreeNode(rowKey,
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

                if (ImGui::BeginDragDropSource()) {
                    std::vector<uint64_t> payloadData;
                    if (grp.isSelected && !cache.selectedGroupableIds.empty()) {
                        payloadData.reserve(cache.selectedGroupableIds.size());
                        for (const UUID &selId : cache.selectedGroupableIds) {
                            payloadData.push_back(static_cast<uint64_t>(selId));
                        }
                    } else {
                        payloadData.push_back(rawGroupId);
                    }
                    ImGui::SetDragDropPayload("TREE_NODE_PAYLOAD",
                                              payloadData.data(),
                                              payloadData.size() *
                                                  sizeof(uint64_t));
                    if (payloadData.size() == 1) {
                        ImGui::Text("%s %s", folderIcon, grp.baseName.c_str());
                    } else {
                        ImGui::Text("Dragging %zu items", payloadData.size());
                    }
                    ImGui::EndDragDropSource();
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
                    for (const UUID &childGroupId : grp.visibleChildGroupIds) {
                        self(self, childGroupId, visiting);
                    }

                    if (!grp.visibleMemberIds.empty()) {
                        const size_t memberBaseKey = m_nodesKeyCounter;
                        const int32_t memberBaseIdx =
                            static_cast<int32_t>(displayedOrder.size());
                        displayedOrder.insert(displayedOrder.end(),
                                              grp.visibleMemberIds.begin(),
                                              grp.visibleMemberIds.end());

                        ImGuiListClipper memberClipper;
                        memberClipper.Begin(
                            static_cast<int>(grp.visibleMemberIds.size()),
                            leafRowHeight);
                        while (memberClipper.Step()) {
                            for (int i = memberClipper.DisplayStart;
                                 i < memberClipper.DisplayEnd;
                                 ++i) {
                                const auto it = cache.itemRows.find(
                                    grp.visibleMemberIds[i]);
                                if (it != cache.itemRows.end()) {
                                    drawItemRow(it->second,
                                                memberBaseKey +
                                                    static_cast<size_t>(i),
                                                memberBaseIdx + i);
                                }
                            }
                        }
                        m_nodesKeyCounter =
                            memberBaseKey + grp.visibleMemberIds.size();
                    }
                    ImGui::TreePop();
                }

                visiting.erase(groupId);
            };

            {
                HashSet<UUID> visiting;
                for (const UUID &groupId : cache.topLevelGroupIds) {
                    drawGroupTree(drawGroupTree, groupId, visiting);
                }
            }

            if (!cache.ungroupedRowIds.empty()) {
                const size_t baseKey = m_nodesKeyCounter;
                const int32_t baseDisplayIdx =
                    static_cast<int32_t>(displayedOrder.size());
                displayedOrder.insert(displayedOrder.end(),
                                      cache.ungroupedRowIds.begin(),
                                      cache.ungroupedRowIds.end());

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(cache.ungroupedRowIds.size()),
                              leafRowHeight);
                while (clipper.Step()) {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd;
                         ++i) {
                        const auto it =
                            cache.itemRows.find(cache.ungroupedRowIds[i]);
                        if (it != cache.itemRows.end()) {
                            drawItemRow(it->second,
                                        baseKey + static_cast<size_t>(i),
                                        baseDisplayIdx + i);
                        }
                    }
                }
                m_nodesKeyCounter = baseKey + cache.ungroupedRowIds.size();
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
                drawList->AddRectFilled(ImVec2(x, y),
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
                actionSys->executeAction("scene.rename_entity",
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
                    // Dropping onto root removes items from their current
                    // group.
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
                actionSys->executeAction("scene.select_entities",
                                         makeCtx(),
                                         Actions::SelectEntitiesPayload{
                                             .entityIds = {pendingFocusEntity},
                                             .clearExisting = true,
                                             .toggle = false,
                                         });
                if (auto viewportPanel =
                        UIMain::getActiveSceneViewportPanel()) {
                    viewportPanel->focusCameraOnSelected();
                }
            } else if (pendingSelection.has_value()) {
                actionSys->executeAction("scene.select_entities",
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
            auto driver =
                (session && session->hasSubSystem<Core::SceneDriver>())
                    ? session->getSubSystem<Core::SceneDriver>()
                    : nullptr;
            auto activeScene = driver ? driver->getActiveScene() : nullptr;
            auto sceneState =
                activeScene ? activeScene->getSceneState() : nullptr;

            if (ImGui::MenuItem("Focus Selected", "F")) {
                if (auto viewportPanel =
                        UIMain::getActiveSceneViewportPanel()) {
                    viewportPanel->focusCameraOnSelected();
                }
            }

            if (actionSys && activeScene && sceneState) {
                const auto sceneCtx =
                    Core::ActionSystem::ActionExecCtx::forScene(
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
                if (actionSys->canExecute("scene.group_on_nets", sceneCtx) &&
                    ImGui::MenuItem("Group by Nets")) {
                    actionSys->executeAction("scene.group_on_nets", sceneCtx);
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
        auto driver = (session && session->hasSubSystem<Core::SceneDriver>())
                          ? session->getSubSystem<Core::SceneDriver>()
                          : nullptr;
        auto activeScene = driver ? driver->getActiveScene() : nullptr;
        if (!actionSys || !activeScene || !activeScene->getSceneState()) {
            return;
        }
        actionSys->executeAction("scene.add_group",
                                 Core::ActionSystem::ActionExecCtx::forScene(
                                     session,
                                     activeScene->getSceneState().get(),
                                     activeScene->getSceneId()));
    }

    void ProjectExplorer::groupOnNets() {
        auto &appCtx = GAppContext::getInstance();
        auto session = appCtx.hasSubSystem<ProjectSession>()
                           ? appCtx.getSubSystem<ProjectSession>()
                           : nullptr;
        auto actionSys =
            appCtx.hasSubSystem<Core::ActionSystem::ActionSubSystem>()
                ? appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>()
                : nullptr;
        auto driver = (session && session->hasSubSystem<Core::SceneDriver>())
                          ? session->getSubSystem<Core::SceneDriver>()
                          : nullptr;
        auto activeScene = driver ? driver->getActiveScene() : nullptr;
        if (!actionSys || !activeScene || !activeScene->getSceneState()) {
            return;
        }
        actionSys->executeAction("scene.group_on_nets",
                                 Core::ActionSystem::ActionExecCtx::forScene(
                                     session,
                                     activeScene->getSceneState().get(),
                                     activeScene->getSceneId()));
    }
} // namespace Bess::UI
