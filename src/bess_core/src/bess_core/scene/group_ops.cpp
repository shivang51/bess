#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/entt_components.h"

#include <algorithm>
#include <limits>
#include <vector>

namespace Bess::Core::Canvas::Groups {
    namespace {
        bool isGroupOrDescendantImpl(const ISceneState &state,
                                     const entt::registry &reg,
                                     const UUID &ancestorGroupId,
                                     const UUID &candidateId,
                                     HashSet<UUID> &visited) {
            if (ancestorGroupId == UUID::null || candidateId == UUID::null) {
                return false;
            }
            if (ancestorGroupId == candidateId) {
                return true;
            }
            if (!visited.insert(ancestorGroupId).second) {
                return false;
            }
            const entt::entity ancEnt = state.findEntity(ancestorGroupId);
            if (ancEnt == entt::null || !reg.valid(ancEnt)) {
                return false;
            }
            const auto *grp = reg.try_get<ECS::Comps::GroupNode>(ancEnt);
            if (!grp) {
                return false;
            }
            for (const UUID &mId : grp->memberIds) {
                if (mId == candidateId) {
                    return true;
                }
                const entt::entity mEnt = state.findEntity(mId);
                if (mEnt != entt::null && reg.valid(mEnt) &&
                    reg.all_of<ECS::Comps::GroupNode>(mEnt)) {
                    if (isGroupOrDescendantImpl(
                            state, reg, mId, candidateId, visited)) {
                        return true;
                    }
                }
            }
            return false;
        }

        void collectTransitiveImpl(const ISceneState &state,
                                   const entt::registry &reg,
                                   const UUID &groupId,
                                   HashSet<UUID> &visitedGroups,
                                   OrderedSet<UUID> &outMembers) {
            if (groupId == UUID::null || !visitedGroups.insert(groupId).second) {
                return;
            }
            const entt::entity gEnt = state.findEntity(groupId);
            if (gEnt == entt::null || !reg.valid(gEnt)) {
                return;
            }
            const auto *grp = reg.try_get<ECS::Comps::GroupNode>(gEnt);
            if (!grp) {
                return;
            }
            for (const UUID &mId : grp->memberIds) {
                if (mId == UUID::null || mId == groupId) {
                    continue;
                }
                const entt::entity mEnt = state.findEntity(mId);
                if (mEnt == entt::null || !reg.valid(mEnt)) {
                    continue;
                }
                outMembers.insert(mId);
                if (reg.all_of<ECS::Comps::GroupNode>(mEnt)) {
                    collectTransitiveImpl(
                        state, reg, mId, visitedGroups, outMembers);
                }
            }
        }
    } // namespace

    bool isGroupableEntity(const entt::registry &reg, entt::entity ent) {
        return ent != entt::null && reg.valid(ent) &&
               !reg.any_of<ECS::Comps::Port,
                           ECS::Comps::Parent,
                           ECS::Comps::Connection,
                           ECS::Comps::ConnectionJoint>(ent);
    }

    UUID findParentGroup(const ISceneState &state,
                         const entt::registry &reg,
                         const UUID &memberId) {
        if (memberId == UUID::null) {
            return UUID::null;
        }
        (void)state;
        UUID parentId = UUID::null;
        reg.view<ECS::Comps::Id, ECS::Comps::GroupNode>().each(
            [&](entt::entity,
                const ECS::Comps::Id &gId,
                const ECS::Comps::GroupNode &grp) {
                if (parentId != UUID::null || gId.id == memberId) {
                    return;
                }
                if (grp.memberIds.contains(memberId)) {
                    parentId = gId.id;
                }
            });
        return parentId;
    }

    bool isGroupOrDescendant(const ISceneState &state,
                             const entt::registry &reg,
                             const UUID &ancestorGroupId,
                             const UUID &candidateId) {
        HashSet<UUID> visited;
        return isGroupOrDescendantImpl(
            state, reg, ancestorGroupId, candidateId, visited);
    }

    int computeGroupDepth(const ISceneState &state,
                          const entt::registry &reg,
                          const UUID &groupId) {
        if (groupId == UUID::null) {
            return 0;
        }
        HashSet<UUID> visited;
        visited.insert(groupId);
        int depth = 0;
        UUID curr = groupId;
        while (true) {
            const UUID parent = findParentGroup(state, reg, curr);
            if (parent == UUID::null || !visited.insert(parent).second) {
                break;
            }
            ++depth;
            curr = parent;
        }
        return depth;
    }

    void collectTransitiveMembers(const ISceneState &state,
                                  const entt::registry &reg,
                                  const UUID &groupId,
                                  OrderedSet<UUID> &outMembers) {
        HashSet<UUID> visitedGroups;
        collectTransitiveImpl(state, reg, groupId, visitedGroups, outMembers);
    }

    OrderedSet<UUID>
    pruneRedundantDescendants(const ISceneState &state,
                              const entt::registry &reg,
                              const OrderedSet<UUID> &candidateIds) {
        OrderedSet<UUID> selectedGroups;
        for (const UUID &id : candidateIds) {
            const entt::entity ent = state.findEntity(id);
            if (ent != entt::null && reg.valid(ent) &&
                reg.all_of<ECS::Comps::GroupNode>(ent)) {
                selectedGroups.insert(id);
            }
        }
        if (selectedGroups.empty()) {
            return candidateIds;
        }

        OrderedSet<UUID> pruned;
        for (const UUID &id : candidateIds) {
            bool coveredBySelectedAncestor = false;
            for (const UUID &gId : selectedGroups) {
                if (gId == id) {
                    continue;
                }
                if (isGroupOrDescendant(state, reg, gId, id)) {
                    coveredBySelectedAncestor = true;
                    break;
                }
            }
            if (!coveredBySelectedAncestor) {
                pruned.insert(id);
            }
        }
        return pruned;
    }

    std::pair<glm::vec2, glm::vec2>
    computeGroupFrameBounds(const ISceneState &state,
                            const entt::registry &reg,
                            const OrderedSet<UUID> &memberIds,
                            float padding,
                            const glm::vec2 &fallbackPos) {
        glm::vec2 minP{std::numeric_limits<float>::max()};
        glm::vec2 maxP{std::numeric_limits<float>::lowest()};
        bool anyBounds = false;
        for (const UUID &mId : memberIds) {
            const entt::entity mEnt = state.findEntity(mId);
            if (mEnt == entt::null || !reg.valid(mEnt)) {
                continue;
            }
            if (const auto *tf = reg.try_get<ECS::Comps::Transform>(mEnt)) {
                const glm::vec2 half = tf->scale * 0.5f;
                minP.x = std::min(minP.x, tf->position.x - half.x);
                minP.y = std::min(minP.y, tf->position.y - half.y);
                maxP.x = std::max(maxP.x, tf->position.x + half.x);
                maxP.y = std::max(maxP.y, tf->position.y + half.y);
                anyBounds = true;
            }
        }
        if (!anyBounds) {
            return {fallbackPos, {240.f, 160.f}};
        }
        minP.x -= padding;
        minP.y -= (padding + kGroupHeaderExtra);
        maxP.x += padding;
        maxP.y += padding;
        return {(minP + maxP) * 0.5f,
                glm::max(maxP - minP, glm::vec2(80.f, 60.f))};
    }

    void updateAllGroupBounds(const ISceneState &state, entt::registry &reg) {
        struct GroupDepthEntry {
            entt::entity ent = entt::null;
            UUID id = UUID::null;
            int depth = 0;
        };

        auto groupView = reg.view<ECS::Comps::Id,
                                  ECS::Comps::GroupNode,
                                  ECS::Comps::Transform>();
        std::vector<GroupDepthEntry> entries;
        for (const entt::entity ent : groupView) {
            const auto &grp = groupView.get<ECS::Comps::GroupNode>(ent);
            if (grp.memberIds.empty()) {
                continue;
            }
            const UUID id = groupView.get<ECS::Comps::Id>(ent).id;
            entries.push_back({
                .ent = ent,
                .id = id,
                .depth = computeGroupDepth(state, reg, id),
            });
        }

        // Deepest nested groups update first so enclosing groups see final
        // child bounds in the same frame.
        std::ranges::sort(entries,
                          [](const GroupDepthEntry &a,
                             const GroupDepthEntry &b) {
                              if (a.depth != b.depth) {
                                  return a.depth > b.depth;
                              }
                              return static_cast<uint64_t>(a.id) <
                                     static_cast<uint64_t>(b.id);
                          });

        for (const auto &entry : entries) {
            const auto &grp = groupView.get<ECS::Comps::GroupNode>(entry.ent);
            auto &tf = groupView.get<ECS::Comps::Transform>(entry.ent);
            const auto [center, scale] = computeGroupFrameBounds(
                state,
                reg,
                grp.memberIds,
                grp.padding,
                {tf.position.x, tf.position.y});
            bool anyValidMember = false;
            for (const UUID &mId : grp.memberIds) {
                const entt::entity mEnt = state.findEntity(mId);
                if (mEnt != entt::null && reg.valid(mEnt) &&
                    reg.all_of<ECS::Comps::Transform>(mEnt)) {
                    anyValidMember = true;
                    break;
                }
            }
            if (anyValidMember) {
                tf.position = {center.x, center.y, tf.position.z};
                tf.scale = scale;
            }
        }
    }
} // namespace Bess::Core::Canvas::Groups
