#pragma once

#include "bess_core/scene/scene.h"
#include "common/bess_api.h"

#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "common/bess_uuid.h"
#include "common/class_helpers.h"
#include "common/types.h"
#include "entt/entt.hpp"
#include <memory>
#include <stack>

namespace Bess::Core::Canvas {
    using Transform = ::Bess::Canvas::Transform;
    using View2D = ::Bess::Canvas::View2D;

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

    typedef entt::entity SEntRuntimeId;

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

        void print() const {
            for (const auto &node : roots) {
                log_node(node);
            }
        }

      private:
        void log_node(const std::shared_ptr<STreeNode> &node,
                      int level = 0) const {
            if (!node)
                return;

            std::string indent;
            for (int i = 0; i < level; i++) {
                indent += "-";
            }

            if (!indent.empty()) {
                indent += " ";
            }

            std::cout << indent << node->entity->getId() << std::endl;

            for (const auto &node : node->children) {
                log_node(node, level + 1);
            }
        }
    };

    struct BESS_API SceneStateError {
        enum class Type : uint8_t {
            none,
            entityNotFound,
            entityExists,
            parentNotFound,
            invalidReparenting,
            invalidEntity,
            unknown
        } type = Type::none;

        std::string msg;

        static SceneStateError none() {
            return {Type::none, ""};
        }

        bool hasError() const {
            return type != Type::none;
        }

        bool operator==(const SceneStateError &other) const {
            return type == other.type && msg == other.msg;
        }

        bool operator!=(const SceneStateError &other) const {
            return !(*this == other);
        }

        bool operator!() const {
            return !hasError();
        }
    };

    class BESS_API ISceneState {
      public:
        ISceneState() = default;
        virtual ~ISceneState() = default;

        ISceneState(const ISceneState &) = delete;
        ISceneState &operator=(const ISceneState &) = delete;

      public:
        virtual void init();
        virtual void destroy();
        virtual void clear();

        // temporary will hide latter
        entt::registry &getRegistry() {
            return m_registry;
        }

        std::shared_ptr<ISceneEntity> getEntity(const UUID &uuid) const;
        bool hasEntity(const UUID &uuid) const;
        SceneStateError addEntity(const std::shared_ptr<ISceneEntity> &entity);
        SceneStateError removeEntity(const UUID &uuid,
                                     bool removeChildren = true);

        MAKE_GETTER(std::shared_ptr<SceneTree>, SceneTree, m_sceneTree)

        // Reparent an entity to a new parent. Returns a SceneStateError if the
        // operation fails. Updates in the scene tree and entity's parent ID if
        // successful.
        SceneStateError reparentEntity(const UUID &entityId,
                                       const UUID &newParentId);

      private:
        void trashAll();

        void resetSceneTree();
        uint32_t getAvailRuntimeId();
        uint32_t assignRuntimeId(const UUID &uuid);

      private:
        UUID m_uuid;
        HashMap<UUID, std::shared_ptr<ISceneEntity>> m_entities;
        std::shared_ptr<SceneTree> m_sceneTree = nullptr;

        HashMap<SEntRuntimeId, UUID> m_rtIdToUuidMap;
        HashMap<UUID, SEntRuntimeId> m_uuidToRtIdMap;
        std::stack<SEntRuntimeId> m_freeRuntimeIds;

        entt::registry m_registry;

        SEntRuntimeId m_nextRTId = SEntRuntimeId{0};
    };

    class BESS_API ISceneBase {
      public:
        ISceneBase() = default;
        virtual ~ISceneBase() = default;

        ISceneBase(const ISceneBase &) = delete;
        ISceneBase &operator=(const ISceneBase &) = delete;

      public:
        virtual void init() = 0;

        virtual void preInit();
        virtual void postInit();

        virtual void destroy() = 0;

        virtual void preDestroy();
        virtual void postDestroy();

        virtual void update(TimeMs ts) = 0;
        virtual void draw(View2D &view) = 0;

        virtual void clear();

        virtual SceneStateError
        addEntity(const std::shared_ptr<ISceneEntity> &entity) {
            return m_sceneState->addEntity(entity);
        }

        MAKE_GETTER_SETTER(std::shared_ptr<ISceneState>,
                           SceneState,
                           m_sceneState)

        MAKE_GETTER_SETTER(UUID, SceneId, m_uuid)

      protected:
        UUID m_uuid;
        std::shared_ptr<ISceneState> m_sceneState = nullptr;
    };
} // namespace Bess::Core::Canvas
