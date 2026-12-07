#pragma once

/// Uses ECS components memory snapshot

#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"
#include "entt/entity/fwd.hpp"
#include "entt/entt.hpp"
#include <cstdint>
#include <cstring>
#include <memory>
#include <stack>
#include <vector>

namespace Bess {

    struct BESS_API ComponentBytes {
        std::unique_ptr<char[]> bytes;
        size_t size = 0;

        ComponentBytes() = default;

        ComponentBytes(const ComponentBytes &other) = delete;

        ComponentBytes(ComponentBytes &&other) noexcept
            : bytes(std::move(other.bytes)),
              size(other.size) {
        }

        ComponentBytes &operator=(const ComponentBytes &other) = delete;

        ComponentBytes &operator=(ComponentBytes &&other) noexcept {
            if (this != &other) {
                bytes = std::move(other.bytes);
                size = other.size;
            }
            return *this;
        }

        static ComponentBytes fromRaw(const void *ptr, size_t size) {
            ComponentBytes cb;
            cb.size = size;
            cb.bytes = std::make_unique<char[]>(size);
            std::memcpy(cb.bytes.get(), ptr, size);
            return cb;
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
        std::type_info const *typeInfo = nullptr; // type info of the component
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
              typeInfo(other.typeInfo),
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
                typeInfo = other.typeInfo;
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

            if (changeType == ChangeType::update) {
                auto *comp = getRegistry(session, sceneId)->try_get<T>(ent);
                change.entityId = entity;
                change.before = ComponentBytes::fromRaw(comp, sizeof(T));
                change.valPtr = comp;
                BESS_ASSERT(comp != nullptr,
                            "Component must exist for update change");
            }

            return change;
        }

        void submitChange(TxnChange &change) {
            if (change.changeType == ChangeType::update) {
                BESS_ASSERT(change.valPtr != nullptr,
                            "Value pointer must not be null for update change");
                auto bytes =
                    ComponentBytes::fromRaw(change.valPtr, change.before.size);
                change.after = std::move(bytes);

                change.valPtr = nullptr;
            }

            currentChanges.push_back(std::move(change));
        }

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
        void onInit() override {
        }

        void onShutdown() override {
            m_undoStack = std::stack<TxnEntry>();
            m_redoStack = std::stack<TxnEntry>();
        }

        void onDestroy() override {
        }

        TxnContext begin(const UUID &scene) {
            TxnContext ctx;
            ctx.start(scene);
            return ctx;
        }

        void end(TxnContext &ctx) {
            pushUndo({std::move(ctx.currentChanges), ctx.sceneId});
            ctx.end();
        }

        template <typename T> ComponentBytes captureComponent(const T *comp) {
            ComponentBytes bytes;
            bytes.size = sizeof(T);
            bytes.bytes = std::make_unique<char[]>(bytes.size);
            std::memcpy(bytes.bytes.get(), comp, bytes.size);
            return bytes;
        }

        void undo() {
            if (m_undoStack.empty()) {
                return;
            }

            TxnEntry snapshot = popUndo();

            auto session =
                GAppContext::getInstance().getSubSystem<ProjectSession>().get();

            for (const auto &change : snapshot.changes) {
                if (change.changeType == ChangeType::update) {
                    BESS_TRACE("Undoing change for entity: {}",
                               change.entityId);
                    auto reg = getRegistry(snapshot.sceneId);
                    auto comp = change.getCompPtr(
                        reg,
                        getEntity(session, snapshot.sceneId, change.entityId));
                    if (comp) {
                        std::memcpy(comp,
                                    change.before.bytes.get(),
                                    change.before.size);
                    } else {
                        BESS_ERROR("Component not found for entity: {}",
                                   change.entityId);
                    }
                }
            }

            pushRedo(std::move(snapshot));
        }

        bool canUndo() const {
            return !m_undoStack.empty();
        }

        entt::registry *getRegistry(const UUID &scene);

        void redo() {
            if (m_redoStack.empty()) {
                return;
            }

            TxnEntry snapshot = popRedo();
            auto session =
                GAppContext::getInstance().getSubSystem<ProjectSession>().get();

            for (const auto &change : snapshot.changes) {
                if (change.changeType == ChangeType::update) {
                    auto reg = getRegistry(snapshot.sceneId);
                    auto comp = change.getCompPtr(
                        reg,
                        getEntity(session, snapshot.sceneId, change.entityId));
                    if (comp) {
                        std::memcpy(
                            comp, change.after.bytes.get(), change.after.size);
                    }
                }
            }

            pushUndo(std::move(snapshot));
        }

        bool canRedo() const {
            return !m_redoStack.empty();
        }

      private:
        void pushUndo(TxnEntry snapshot) {
            BESS_TRACE("Pushing undo snapshot for scene: {} with {} changes",
                       snapshot.sceneId,
                       snapshot.changes.size());
            m_undoStack.push(std::move(snapshot));
        }

        void pushRedo(TxnEntry snapshot) {
            BESS_TRACE("Pushing redo snapshot for scene: {} with {} changes",
                       snapshot.sceneId,
                       snapshot.changes.size());
            m_redoStack.push(std::move(snapshot));
        }

        TxnEntry popUndo() {
            if (m_undoStack.empty()) {
                throw std::runtime_error("Undo stack is empty");
            }
            TxnEntry snapshot = std::move(m_undoStack.top());
            m_undoStack.pop();
            return snapshot;
        }

        TxnEntry popRedo() {
            if (m_redoStack.empty()) {
                throw std::runtime_error("Redo stack is empty");
            }
            TxnEntry snapshot = std::move(m_redoStack.top());
            m_redoStack.pop();
            return snapshot;
        }

        entt::entity getEntity(ProjectSession *session,
                               const UUID &scene,
                               const UUID &entityId);

      private:
        std::stack<TxnEntry> m_undoStack;
        std::stack<TxnEntry> m_redoStack;
    };
} // namespace Bess
