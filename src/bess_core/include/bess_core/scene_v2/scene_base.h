#pragma once
#include "bess_core/scene/scene_draw_context.h"
#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/class_helpers.h"
#include "common/logger.h"
#include "common/types.h"
#include <algorithm>
#include <queue>

namespace Bess::Canvas {
    typedef std::string SEntityTag;

    class BESS_API ISceneEntity {
      public:
        DEFAULT_CONTRS_VDES(ISceneEntity);

        MAKE_GETTER_SETTER(UUID, Id, m_id)
        MAKE_GETTER_SETTER(UUID, ParentId, m_parentId)
        MAKE_GETTER_SETTER(SEntityTag, Tag, m_tag)
        MAKE_GETTER_SETTER(bool, IsVisible, m_isVisible)
        MAKE_GETTER_SETTER(Transform, Transform, m_transform)

      protected:
        UUID m_id;
        UUID m_parentId = UUID::null;
        SEntityTag m_tag;
        bool m_isVisible = true;
        Transform m_transform;
    };

    typedef uint32_t SEntRuntimeId;

    struct BESS_API STreeNode {
        std::shared_ptr<ISceneEntity> entity;
        std::vector<std::shared_ptr<STreeNode>> children;

        bool isLeaf() const {
            return children.empty();
        }

        bool isRoot() const {
            return entity->getParentId() == UUID::null;
        }
    };

    struct BESS_API SceneTree {
        std::vector<std::shared_ptr<STreeNode>> roots;
        HashMap<UUID, std::shared_ptr<STreeNode>> uuidToNode;

        void clear() {
            roots.clear();
            uuidToNode.clear();
        }
    };

    struct BESS_API SceneStateError {
        enum class Type : uint8_t {
            none,
            entityNotFound,
            parentNotFound,
            invalidReparenting,
            unknown
        } type = Type::none;

        std::string msg;

        bool hasError() const {
            return type != Type::none;
        }

        bool operator==(const SceneStateError &other) const {
            return type == other.type && msg == other.msg;
        }

        bool operator!=(const SceneStateError &other) const {
            return !(*this == other);
        }
    };

    class BESS_API ISceneState {
      public:
        ISceneState() = default;
        virtual ~ISceneState() = default;

        ISceneState(const ISceneState &) = delete;
        ISceneState &operator=(const ISceneState &) = delete;

      public:
        virtual void init() {
            trashAll();
            m_sceneTree = std::make_shared<SceneTree>();
        }

        virtual void destroy() {
            trashAll();
            m_sceneTree = nullptr;
        }

        virtual void clear() {
            trashAll();
        }

        std::shared_ptr<ISceneEntity> getEntity(const UUID &uuid) const {
            auto itr = m_entities.find(uuid);
            if (itr != m_entities.end()) {
                return itr->second;
            }
            return nullptr;
        }

        bool hasEntity(const UUID &uuid) const {
            return m_entities.contains(uuid);
        }

        bool addEntity(const std::shared_ptr<ISceneEntity> &entity) {
            if (!entity) {
                BESS_ERROR("Cannot add null entity to scene state");
                return false;
            }

            const auto id = entity->getId();
            if (m_entities.contains(id)) {
                BESS_WARN("[SceneState] Entity with uuid {} already exists "
                          "in the scene. Skipping addEntity.",
                          (uint64_t)id);
                return false;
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

            return true;
        }

        bool removeEntity(const UUID &uuid, bool removeChildren = true) {
            auto entity = getEntity(uuid);
            if (!entity) {
                BESS_WARN("[SceneState] Entity {} not found. Skipping removal.",
                          (uint64_t)uuid);
                return false;
            }

            // Remove children first if specified
            if (removeChildren) {
                auto nodeItr = m_sceneTree->uuidToNode.find(uuid);
                if (nodeItr != m_sceneTree->uuidToNode.end()) {
                    for (const auto &childNode : nodeItr->second->children) {
                        removeEntity(childNode->entity->getId(), true);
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
                    std::remove_if(
                        m_sceneTree->roots.begin(),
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

            return true;
        }

        MAKE_GETTER(std::shared_ptr<SceneTree>, SceneTree, m_sceneTree)

      private:
        void trashAll() {
            m_entities.clear();
            m_rtIdToUuidMap.clear();
            if (m_sceneTree) {
                m_sceneTree->clear();
            }
        }

        // Reparent an entity to a new parent. Returns a SceneStateError if the
        // operation fails. Updates in the scene tree and entity's parent ID if
        // successful.
        SceneStateError reparentEntity(const UUID &entityId,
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
                m_sceneTree->roots.push_back(
                    m_sceneTree->uuidToNode.at(entityId));
            } else {
                auto newParent = getEntity(newParentId);
                if (!newParent) {
                    return {
                        SceneStateError::Type::parentNotFound,
                        std::format("New parent {} not found", newParentId)};
                }

                auto newParentNodeItr =
                    m_sceneTree->uuidToNode.find(newParentId);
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
                    std::remove_if(
                        oldParentNode->children.begin(),
                        oldParentNode->children.end(),
                        [&](const std::shared_ptr<STreeNode> &child) {
                            return child->entity->getId() == entityId;
                        }),
                    oldParentNode->children.end());
            }

            return {SceneStateError::Type::none, ""};
        }

        void resetSceneTree() {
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

        uint32_t getAvailRuntimeId() {
            static SEntRuntimeId nextId = 1;

            if (!m_freeRuntimeIds.empty()) {
                SEntRuntimeId id = m_freeRuntimeIds.top();
                m_freeRuntimeIds.pop();
                return id;
            }

            return nextId++;
        }

        uint32_t assignRuntimeId(const UUID &uuid) {
            auto entity = getEntity(uuid);
            if (!entity) {
                BESS_ERROR("Entity {} not found for runtime ID assignment",
                           uuid);
                return 0;
            }

            if (m_uuidToRtIdMap.contains(uuid)) {
                return 0; // Already assigned
            }

            SEntRuntimeId newRuntimeId = getAvailRuntimeId();
            m_rtIdToUuidMap[newRuntimeId] = entity->getId();
            m_uuidToRtIdMap[entity->getId()] = newRuntimeId;

            return newRuntimeId;
        }

      private:
        UUID m_uuid;
        HashMap<UUID, std::shared_ptr<ISceneEntity>> m_entities;
        std::shared_ptr<SceneTree> m_sceneTree = nullptr;

        HashMap<SEntRuntimeId, UUID> m_rtIdToUuidMap;
        HashMap<UUID, SEntRuntimeId> m_uuidToRtIdMap;
        std::stack<SEntRuntimeId> m_freeRuntimeIds;
    };

    class BESS_API ISceneBase {
      public:
        ISceneBase() = default;
        virtual ~ISceneBase() = default;

        ISceneBase(const ISceneBase &) = delete;
        ISceneBase &operator=(const ISceneBase &) = delete;

      public:
        virtual void init() = 0;

        virtual void preInit() {
        }

        virtual void postInit() {
            BESS_ASSERT(m_sceneState != nullptr, "Scene state is not set");
        }

        virtual void destroy() = 0;

        virtual void preDestroy() {
        }

        virtual void postDestroy() {
        }

        virtual void update(TimeMs ts) = 0;

        virtual void draw(SceneDrawContext &ctx) = 0;

        virtual void clear() {
        }

        MAKE_GETTER_SETTER(std::shared_ptr<ISceneState>,
                           SceneState,
                           m_sceneState)

        MAKE_GETTER_SETTER(UUID, SceneId, m_uuid)

      protected:
        UUID m_uuid;
        std::shared_ptr<ISceneState> m_sceneState = nullptr;
    };
} // namespace Bess::Canvas
