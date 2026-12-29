#pragma once

#include "bess_core/scene/scene_base.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "glm.hpp"

#include <utility>

namespace Bess::Core::Canvas::Groups {
    inline constexpr float kGroupHeaderExtra = 22.f;
    inline constexpr float kDefaultGroupPad = 18.f;

    // Returns true for top-level scene entities that may belong to a GroupNode
    // (including other GroupNodes for nesting).
    BESS_API bool isGroupableEntity(const entt::registry &reg,
                                    entt::entity ent);

    // Returns the direct parent GroupNode UUID containing `memberId`, or null.
    BESS_API UUID findParentGroup(const ISceneState &state,
                                  const entt::registry &reg,
                                  const UUID &memberId);

    // Returns true if `candidateId` equals `ancestorGroupId` or sits
    // transitively inside `ancestorGroupId` (cycle-safe).
    BESS_API bool isGroupOrDescendant(const ISceneState &state,
                                      const entt::registry &reg,
                                      const UUID &ancestorGroupId,
                                      const UUID &candidateId);

    // Returns the nesting depth of `groupId` (0 = top-level, 1 = nested once,
    // etc.), guarded against cycles.
    BESS_API int computeGroupDepth(const ISceneState &state,
                                   const entt::registry &reg,
                                   const UUID &groupId);

    // Recursively collects all direct and indirect members of `groupId`
    // (including nested GroupNodes and their leaf items), cycle-safe.
    BESS_API void collectTransitiveMembers(const ISceneState &state,
                                           const entt::registry &reg,
                                           const UUID &groupId,
                                           OrderedSet<UUID> &outMembers);

    // Drops any candidate ID that is already a strict transitive descendant of
    // another GroupNode present in `candidateIds`.
    BESS_API OrderedSet<UUID>
    pruneRedundantDescendants(const ISceneState &state,
                              const entt::registry &reg,
                              const OrderedSet<UUID> &candidateIds);

    // Computes tight {center, scale} bounds wrapping `memberIds`.
    BESS_API std::pair<glm::vec2, glm::vec2>
    computeGroupFrameBounds(const ISceneState &state,
                            const entt::registry &reg,
                            const OrderedSet<UUID> &memberIds,
                            float padding,
                            const glm::vec2 &fallbackPos = {0.f, 0.f});

    // Recomputes all non-empty GroupNode transforms bottom-up (deepest nested
    // groups first) so outer groups enclose inner groups without frame lag.
    BESS_API void updateAllGroupBounds(const ISceneState &state,
                                       entt::registry &reg);
} // namespace Bess::Core::Canvas::Groups
