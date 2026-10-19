#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_assert.h"
#include "common/logger.h"
#include <algorithm>
#include <format>
#include <memory>
#include <queue>
#include <ranges>

namespace Bess::Core::Canvas {
    void ISceneState::init() {
        trashAll();
        m_sceneTree = std::make_shared<SceneTree>();
    }

    void ISceneState::destroy() {
        trashAll();
        m_sceneTree = nullptr;
    }

    void ISceneState::clear() {
        trashAll();
    }

    std::shared_ptr<ISceneEntity>
    ISceneState::getEntity(const UUID &uuid) const {
        auto itr = m_entities.find(uuid);
        if (itr != m_entities.end()) {
            return itr->second;
        }
        return nullptr;
    }

    bool ISceneState::hasEntity(const UUID &uuid) const {
        return m_entities.contains(uuid);
    }

    SceneStateError
    ISceneState::addEntity(const std::shared_ptr<ISceneEntity> &entity) {
        if (!entity) {
            BESS_ERROR("Cannot add null entity to scene state");
            return {
                SceneStateError::Type::invalidEntity,
                "Entity is null",
            };
        }

        if (!m_sceneTree) {
            BESS_ERROR("Scene tree is null");
            return {
                SceneStateError::Type::unknown,
                "Scene tree is null",
            };
        }

        const auto id = entity->getId();
        if (m_entities.contains(id)) {
            BESS_WARN("[SceneState] Entity with uuid {} already exists "
                      "in the scene. Skipping addEntity.",
                      (uint64_t)id);
            return {
                SceneStateError::Type::entityExists,
                std::format("Entity {} already exists", id),
            };
        }

        m_entities[id] = entity;
        auto node = std::make_shared<STreeNode>();
        node->entity = entity;

        m_sceneTree->uuidToNode[id] = node;

        if (entity->getParentId() == UUID::null) {
            m_sceneTree->roots.push_back(m_sceneTree->uuidToNode[id]);
        } else {
            auto parentItr =
                m_sceneTree->uuidToNode.find(entity->getParentId());
            if (parentItr != m_sceneTree->uuidToNode.end()) {
                parentItr->second->children.push_back(node);
            } else {
                BESS_WARN("[SceneState] Parent {} not found for entity {}. "
                          "Adding as root.",
                          entity->getParentId(),
                          id);
                m_sceneTree->roots.push_back(node);
                entity->setParentId(UUID::null); // Reset parent to null
                                                 // since it wasn't found
            }
        }

        assignRuntimeId(id);

        return SceneStateError::none();
    }

    SceneStateError ISceneState::removeEntity(const UUID &uuid,
                                              bool removeChildren) {
        auto entity = getEntity(uuid);
        if (!entity) {
            BESS_WARN("[SceneState] Entity {} not found. Skipping removal.",
                      (uint64_t)uuid);
            return SceneStateError::none();
        }

        auto nodeItr = m_sceneTree->uuidToNode.find(uuid);
        if (nodeItr != m_sceneTree->uuidToNode.end()) {
            std::vector<UUID> childIds;
            childIds.reserve(nodeItr->second->children.size());
            for (const auto &childNode : nodeItr->second->children) {
                childIds.push_back(childNode->entity->getId());
            }

            if (removeChildren) {
                for (const auto &childId : childIds) {
                    removeEntity(childId, true);
                }
            } else {
                const auto newParentId = entity->getParentId();
                for (const auto &childId : childIds) {
                    auto err = reparentEntity(childId, newParentId);
                    if (err.hasError()) {
                        BESS_WARN("[SceneState] Failed to reparent {} under "
                                  "{} while removing {}: {}",
                                  childId,
                                  newParentId,
                                  uuid,
                                  err.msg);
                    }
                }
            }
        }

        // Remove from parent's children list
        auto parentId = entity->getParentId();
        if (parentId != UUID::null) {
            auto parentNodeItr = m_sceneTree->uuidToNode.find(parentId);
            if (parentNodeItr != m_sceneTree->uuidToNode.end()) {
                auto &siblings = parentNodeItr->second->children;
                siblings.erase(
                    std::ranges::remove_if(
                        siblings,
                        [&](const std::shared_ptr<STreeNode> &child) {
                            return child->entity->getId() == uuid;
                        })
                        .begin(),
                    siblings.end());
            }
        } else {
            // If it's a root entity, remove it from the roots list
            m_sceneTree->roots.erase(
                std::remove_if(m_sceneTree->roots.begin(),
                               m_sceneTree->roots.end(),
                               [&](const std::shared_ptr<STreeNode> &rootNode) {
                                   return rootNode->entity->getId() == uuid;
                               }),
                m_sceneTree->roots.end());
        }

        // Finally, remove the entity and its tree node
        m_entities.erase(uuid);
        m_sceneTree->uuidToNode.erase(uuid);

        const auto rtId = m_uuidToRtIdMap.at(uuid);
        m_freeRuntimeIds.push(rtId);

        m_rtIdToUuidMap.erase(rtId);
        m_uuidToRtIdMap.erase(uuid);

        return SceneStateError::none();
    }

    void ISceneState::trashAll() {
        m_entities.clear();
        m_rtIdToUuidMap.clear();
        m_uuidToRtIdMap.clear();
        while (!m_freeRuntimeIds.empty()) {
            m_freeRuntimeIds.pop();
        }
        if (m_sceneTree) {
            m_sceneTree->clear();
        }
        m_nextRTId = SEntRuntimeId(0); // Reset next runtime ID
    }

    SceneStateError ISceneState::reparentEntity(const UUID &entityId,
                                                const UUID &newParentId) {
        if (entityId == newParentId) {
            return {SceneStateError::Type::invalidReparenting,
                    std::format("Entity {} cannot be reparented to itself",
                                entityId)};
        }

        auto entity = getEntity(entityId);
        if (!entity) {
            return {SceneStateError::Type::entityNotFound,
                    std::format("Entity {} not found", entityId)};
        }

        auto oldParentId = entity->getParentId();
        if (oldParentId == newParentId) {
            return {SceneStateError::Type::none, ""};
        }

        std::shared_ptr<STreeNode> oldParentNode = nullptr;

        // Resetting old parent
        if (oldParentId != UUID::null && hasEntity(oldParentId)) {
            auto itr = m_sceneTree->uuidToNode.find(oldParentId);

            if (itr == m_sceneTree->uuidToNode.end()) {
                return {SceneStateError::Type::parentNotFound,
                        std::format("Old parent {}, tree node not found",
                                    oldParentId)};
            }

            // Will update if other checks pass as well
            oldParentNode = itr->second;
        }

        // Allow reparenting to null (making it a root entity)
        if (newParentId == UUID::null) {
            entity->setParentId(UUID::null);
            m_sceneTree->roots.push_back(m_sceneTree->uuidToNode.at(entityId));
        } else {
            auto newParent = getEntity(newParentId);
            if (!newParent) {
                return {SceneStateError::Type::parentNotFound,
                        std::format("New parent {} not found", newParentId)};
            }

            auto newParentNodeItr = m_sceneTree->uuidToNode.find(newParentId);
            if (newParentNodeItr == m_sceneTree->uuidToNode.end()) {
                return {SceneStateError::Type::parentNotFound,
                        std::format("New parent {}, tree node not found",
                                    newParentId)};
            }

            entity->setParentId(newParentId);
            newParentNodeItr->second->children.push_back(
                m_sceneTree->uuidToNode.at(entityId));
        }

        // Only updating if other ops were successful
        if (oldParentNode) {
            oldParentNode->children.erase(
                std::remove_if(oldParentNode->children.begin(),
                               oldParentNode->children.end(),
                               [&](const std::shared_ptr<STreeNode> &child) {
                                   return child->entity->getId() == entityId;
                               }),
                oldParentNode->children.end());
        } else if (oldParentId == UUID::null) {
            // If the old parent was null, remove from roots
            m_sceneTree->roots.erase(
                std::remove_if(m_sceneTree->roots.begin(),
                               m_sceneTree->roots.end(),
                               [&](const std::shared_ptr<STreeNode> &rootNode) {
                                   return rootNode->entity->getId() == entityId;
                               }),
                m_sceneTree->roots.end());
        }

        return {SceneStateError::Type::none, ""};
    }

    void ISceneState::resetSceneTree() {
        m_sceneTree = std::make_shared<SceneTree>();

        std::queue<std::shared_ptr<STreeNode>> toProcess;

        // Intial pass
        // Create nodes
        // Add root nodes to tree
        // Add non-root nodes to processing queue
        // Attach runtime ids if not assigned
        for (const auto &[uuid, entity] : m_entities) {
            auto node = std::make_shared<STreeNode>();
            node->entity = entity;

            m_sceneTree->uuidToNode[uuid] = node;

            if (entity->getParentId() == UUID::null) {
                m_sceneTree->roots.push_back(node);
            } else {
                toProcess.push(std::move(node));
            }
        }

        while (!toProcess.empty()) {
            auto node = toProcess.front();
            toProcess.pop();

            auto parentId = node->entity->getParentId();
            auto parentNodeItr = m_sceneTree->uuidToNode.find(parentId);
            if (parentNodeItr != m_sceneTree->uuidToNode.end()) {
                parentNodeItr->second->children.push_back(node);
            } else {
                toProcess.push(node); // Requeue if parent not found yet
            }
        }
    }

    uint32_t ISceneState::getAvailRuntimeId() {
        BESS_ASSERT(false,
                    "getAvailRuntimeId() should not be called in this context");
        // if (!m_freeRuntimeIds.empty()) {
        //     SEntRuntimeId id = m_freeRuntimeIds.top();
        //     m_freeRuntimeIds.pop();
        //     return id;
        // }
        //
        // return m_nextRTId++;
    }

    uint32_t ISceneState::assignRuntimeId(const UUID &uuid) {
        BESS_ASSERT(false,
                    "assignRuntimeId() should not be called in this context");
        auto entity = getEntity(uuid);
        if (!entity) {
            BESS_ERROR("Entity {} not found for runtime ID assignment", uuid);
            return 0;
        }

        if (m_uuidToRtIdMap.contains(uuid)) {
            return 0; // Already assigned
        }

        return 0;

        // SEntRuntimeId newRuntimeId = getAvailRuntimeId();
        // m_rtIdToUuidMap[newRuntimeId] = entity->getId();
        // m_uuidToRtIdMap[entity->getId()] = newRuntimeId;
        //
        // return newRuntimeId;
    }

    void ISceneBase::preInit() {
    }

    void ISceneBase::postInit() {
        BESS_ASSERT(m_sceneState != nullptr, "Scene state is not set");
    }

    void ISceneBase::preDestroy() {
    }

    void ISceneBase::postDestroy() {
    }

    void ISceneBase::clear() {
    }
} // namespace Bess::Core::Canvas
