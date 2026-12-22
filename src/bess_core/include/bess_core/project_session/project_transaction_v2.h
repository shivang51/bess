#pragma once

/// Uses ECS components memory snapshot

#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"
#include "entt/entity/fwd.hpp"
#include "entt/entt.hpp"
#include <cstdint>
#include <memory>
#include <stack>
#include <vector>

namespace Bess {

    struct BESS_API ComponentBytes {
        uint32_t typeId = 0;
        Core::Utils::Buffer buffer;

        ComponentBytes() = default;

        ComponentBytes(const ComponentBytes &other) = delete;

        ComponentBytes(ComponentBytes &&other) noexcept
            : buffer(std::move(other.buffer)),
              typeId(other.typeId) {
        }

        ComponentBytes &operator=(const ComponentBytes &other) = delete;

        ComponentBytes &operator=(ComponentBytes &&other) noexcept {
            if (this != &other) {
                buffer = std::move(other.buffer);
                typeId = other.typeId;
            }
            return *this;
        }
    };

    enum class ChangeType : uint8_t {
        undefined = 0,
        create,
        update,
        remove,
    };

    struct BESS_API TxnChange {
        ChangeType changeType = ChangeType::undefined;
        UUID entityId;
        ComponentBytes before;
        ComponentBytes after;
        uint32_t typeId = 0;    // type id of the component
        void *valPtr = nullptr; // temporary pointer to the value

        template <typename T> T *getValuePtr() {
            return static_cast<T *>(valPtr);
        }

        std::function<void *(entt::registry *, entt::entity)> getCompPtr =
            nullptr;

        TxnChange() = default;

        TxnChange(const TxnChange &other) = delete;

        TxnChange(TxnChange &&other) noexcept
            : changeType(other.changeType),
              entityId(other.entityId),
              before(std::move(other.before)),
              after(std::move(other.after)),
              typeId(other.typeId),
              valPtr(other.valPtr),
              getCompPtr(std::move(other.getCompPtr)) {
        }

        TxnChange &operator=(const TxnChange &other) = delete;

        TxnChange &operator=(TxnChange &&other) noexcept {
            if (this != &other) {
                changeType = other.changeType;
                entityId = other.entityId;
                before = std::move(other.before);
                after = std::move(other.after);
                typeId = other.typeId;
                valPtr = other.valPtr;
                getCompPtr = std::move(other.getCompPtr);
            }
            return *this;
        }
    };

    struct BESS_API TxnEntry {
        std::vector<TxnChange> changes;
        UUID sceneId = UUID::null;
    };

    class BESS_API ProjectTxV2;

    struct BESS_API TxnContext {
        std::vector<TxnChange> currentChanges;
        bool started = false;
        UUID sceneId = UUID::null;

        template <typename T>
        TxnChange initChange(const UUID entity, ChangeType changeType) {
            auto session =
                GAppContext::getInstance().getSubSystem<ProjectSession>().get();

            entt::entity ent = getEntity(session, sceneId, entity);

            TxnChange change;
            change.changeType = changeType;
            change.getCompPtr = [](entt::registry *reg,
                                   entt::entity e) -> void * {
                return reg->try_get<T>(e);
            };
            change.typeId = ::Bess::Core::Canvas::ECS::Comps::getId<T>();
            change.entityId = entity;

            if (changeType == ChangeType::update) {
                auto *comp = getRegistry(session, sceneId)->try_get<T>(ent);
                Core::Canvas::ECS::Comps::writeBytesByTid(
                    change.typeId, change.before.buffer, comp);
                change.valPtr = comp;
                BESS_ASSERT(comp != nullptr,
                            "Component must exist for update change");
            } else if (changeType == ChangeType::create) {
                // No before state to capture for newly created components.
            } else if (changeType == ChangeType::remove) {
                auto *comp = getRegistry(session, sceneId)->try_get<T>(ent);
                BESS_ASSERT(comp != nullptr,
                            "Component must exist for remove change");
                Core::Canvas::ECS::Comps::writeBytesByTid(
                    change.typeId, change.before.buffer, comp);
            }

            return change;
        }

        void submitChange(TxnChange &change);

      private:
        friend class ProjectTxV2;

        void start(const UUID &scene) {
            started = true;
            sceneId = scene;
            currentChanges.clear();
        }

        void end() {
            started = false;
            sceneId = UUID::null;
            currentChanges.clear();
        }

        entt::registry *getRegistry(ProjectSession *session, const UUID &scene);

        entt::entity getEntity(ProjectSession *session,
                               const UUID &scene,
                               const UUID &entityId);
    };

    class BESS_API ProjectTxV2 : public ISubSystem {
      public:
        void onInit() override;

        void onShutdown() override;

        void onDestroy() override;

        TxnContext begin(const UUID &scene);

        void end(TxnContext &ctx);

        template <typename T> ComponentBytes captureComponent(const T *comp) {
            ComponentBytes bytes;
            bytes.typeId = ::Bess::Core::Canvas::ECS::Comps::getId<T>();
            Core::Canvas::ECS::Comps::writeBytesByTid(
                bytes.typeId, bytes.buffer, (void *)comp);
            return bytes;
        }

        void undo();

        bool canUndo() const;

        entt::registry *getRegistry(const UUID &scene);

        void redo();

        bool canRedo() const;

      private:
        void pushUndo(TxnEntry snapshot);

        void pushRedo(TxnEntry snapshot);

        void clearRedo();

        TxnEntry popUndo();

        TxnEntry popRedo();

        entt::entity getEntity(ProjectSession *session,
                               const UUID &scene,
                               const UUID &entityId);

        void cacheEntity(const UUID &scene,
                         const UUID &entityId,
                         entt::entity ent);

        void invalidateEntity(const UUID &scene, const UUID &entityId);

      private:
        std::stack<TxnEntry> m_undoStack;
        std::stack<TxnEntry> m_redoStack;
        HashMap<UUID, HashMap<UUID, entt::entity>> m_entityCache;
    };
} // namespace Bess
