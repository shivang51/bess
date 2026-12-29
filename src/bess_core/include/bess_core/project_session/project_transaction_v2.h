#pragma once

/// Uses ECS components memory snapshot

#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"
#include "entt/entity/fwd.hpp"
#include "entt/entt.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <stack>
#include <string>
#include <utility>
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
        UUID sceneId = UUID::null; // Null inherits TxnEntry::sceneId.
        ComponentBytes before;
        ComponentBytes after;
        uint32_t typeId = 0;    // type id of the component
        void *valPtr = nullptr; // temporary pointer to the value

        template <typename T> T *getValuePtr() {
            return static_cast<T *>(valPtr);
        }

        TxnChange() = default;

        TxnChange(const TxnChange &other) = delete;

        TxnChange(TxnChange &&other) noexcept
            : changeType(other.changeType),
              entityId(other.entityId),
              sceneId(other.sceneId),
              before(std::move(other.before)),
              after(std::move(other.after)),
              typeId(other.typeId),
              valPtr(other.valPtr) {
        }

        TxnChange &operator=(const TxnChange &other) = delete;

        TxnChange &operator=(TxnChange &&other) noexcept {
            if (this != &other) {
                changeType = other.changeType;
                entityId = other.entityId;
                sceneId = other.sceneId;
                before = std::move(other.before);
                after = std::move(other.after);
                typeId = other.typeId;
                valPtr = other.valPtr;
            }
            return *this;
        }
    };

    enum class SimOpType : uint8_t {
        none = 0,
        addComp,
        removeComp,
        addPort,
        removePort,
        connectPorts,
        deleteConnection,
        updateCompDef,
    };

    struct BESS_API SimTxnOp {
        SimOpType type = SimOpType::none;
        UUID compId = UUID::null;
        std::shared_ptr<SimEngine::Drivers::CompDef> def = nullptr;
        SimEngine::PortRef port = {};
        SimEngine::PortRef src = {};
        SimEngine::PortRef dst = {};
        std::vector<std::pair<int, SimEngine::PortState>> initialOutputStates;
        std::vector<std::pair<int, SimEngine::PortState>> initialInputStates;
        std::string beforeDefJson;
        std::string afterDefJson;
    };

    enum class SceneOpType : uint8_t {
        none = 0,
        registerScene,
        unregisterScene,
        reparentScene,
    };

    struct BESS_API SceneTxnOp {
        SceneOpType type = SceneOpType::none;
        UUID sceneId = UUID::null;
        std::shared_ptr<Core::Canvas::ISceneBase> scene = nullptr;
        UUID prevParentSceneId = UUID::null;
        UUID nextParentSceneId = UUID::null;
    };

    struct BESS_API TxnEntry {
        std::vector<TxnChange> changes;
        std::vector<SimTxnOp> simOps;
        std::vector<SceneTxnOp> sceneOps;
        UUID sceneId = UUID::null;
        uint64_t beforeVersion = 0;
        uint64_t afterVersion = 0;
        std::string mergeKey;
        std::chrono::steady_clock::time_point committedAt{};
    };

    class BESS_API ProjectTxV2;

    struct BESS_API TxnContext {
        std::vector<TxnChange> currentChanges;
        std::vector<SimTxnOp> currentSimOps;
        std::vector<SceneTxnOp> currentSceneOps;
        bool started = false;
        UUID sceneId = UUID::null;
        std::string mergeKey;

        template <typename T>
        TxnChange initChangeInScene(const UUID &targetSceneId,
                                    const UUID entity,
                                    ChangeType changeType) {
            auto session =
                GAppContext::getInstance().getSubSystem<ProjectSession>().get();

            const UUID resolvedScene =
                targetSceneId != UUID::null ? targetSceneId : sceneId;
            entt::entity ent = getEntity(session, resolvedScene, entity);

            TxnChange change;
            change.changeType = changeType;
            change.typeId = ::Bess::Core::Canvas::ECS::Comps::getId<T>();
            change.entityId = entity;
            change.sceneId =
                resolvedScene != sceneId ? resolvedScene : UUID::null;

            if (changeType == ChangeType::update) {
                auto *comp =
                    getRegistry(session, resolvedScene)->try_get<T>(ent);
                Core::Canvas::ECS::Comps::writeBytesByTid(
                    change.typeId, change.before.buffer, comp);
                change.valPtr = comp;
                BESS_ASSERT(comp != nullptr,
                            "Component must exist for update change");
            } else if (changeType == ChangeType::create) {
                // No before state to capture for newly created components.
            } else if (changeType == ChangeType::remove) {
                auto *comp =
                    getRegistry(session, resolvedScene)->try_get<T>(ent);
                BESS_ASSERT(comp != nullptr,
                            "Component must exist for remove change");
                Core::Canvas::ECS::Comps::writeBytesByTid(
                    change.typeId, change.before.buffer, comp);
            }

            return change;
        }

        template <typename T>
        TxnChange initChange(const UUID entity, ChangeType changeType) {
            return initChangeInScene<T>(sceneId, entity, changeType);
        }

        void submitChange(TxnChange &change);

        // Type-erased remove capture using ECS::Comps metadata so callers
        // never need to hardcode a list of component types.
        bool captureRemoveByTId(uint32_t tid,
                                const UUID &entityId,
                                entt::registry &reg,
                                entt::entity ent);

        bool captureRemoveByTIdInScene(const UUID &targetSceneId,
                                       uint32_t tid,
                                       const UUID &entityId,
                                       entt::registry &reg,
                                       entt::entity ent);

        void recordSimOp(SimTxnOp op);

        void recordSceneOp(SceneTxnOp op);

      private:
        friend class ProjectTxV2;

        std::vector<TxnChange> &changesTarget();
        std::vector<SimTxnOp> &simOpsTarget();
        std::vector<SceneTxnOp> &sceneOpsTarget();

        void start(const UUID &scene) {
            started = true;
            sceneId = scene;
            mergeKey.clear();
            currentChanges.clear();
            currentSimOps.clear();
            currentSceneOps.clear();
            m_targetEntry = nullptr;
        }

        void end() {
            started = false;
            sceneId = UUID::null;
            mergeKey.clear();
            currentChanges.clear();
            currentSimOps.clear();
            currentSceneOps.clear();
            m_targetEntry = nullptr;
        }

        entt::registry *getRegistry(ProjectSession *session, const UUID &scene);

        entt::entity getEntity(ProjectSession *session,
                               const UUID &scene,
                               const UUID &entityId);

        TxnEntry *m_targetEntry = nullptr;
    };

    class BESS_API ProjectTxV2 : public ISubSystem {
      public:
        // Groups nested edits on the same scene into one undo entry until the
        // outer scope exits.
        class BESS_API ScopedTxn {
          public:
            ScopedTxn() = default;
            ScopedTxn(ProjectTxV2 *txn, const UUID &sceneId);
            ~ScopedTxn();

            ScopedTxn(const ScopedTxn &) = delete;
            ScopedTxn &operator=(const ScopedTxn &) = delete;
            ScopedTxn(ScopedTxn &&other) noexcept;
            ScopedTxn &operator=(ScopedTxn &&other) noexcept;

            void commit();
            void cancel();

            void setMergeKey(std::string key) {
                m_ctx.mergeKey = std::move(key);
            }

            TxnContext &ctx() {
                return m_ctx;
            }

            TxnContext *operator->() {
                return &m_ctx;
            }

            explicit operator bool() const {
                return m_active;
            }

          private:
            ProjectTxV2 *m_txn = nullptr;
            TxnContext m_ctx = {};
            bool m_active = false;
            bool m_nestedInActive = false;
            size_t m_startChangeIdx = 0;
            size_t m_startSimOpIdx = 0;
            size_t m_startSceneOpIdx = 0;
            int m_uncaughtExceptions = 0;
        };

        void onInit() override;

        void onShutdown() override;

        void onDestroy() override;

        TxnContext begin(const UUID &scene);

        void end(TxnContext &ctx);

        ScopedTxn beginScope(const UUID &scene);

        bool inTransaction() const {
            return m_scopeDepth > 0;
        }

        uint32_t scopeDepth() const {
            return m_scopeDepth;
        }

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

        void clear(bool markClean = true);

        void markSaved();

        bool isDirty() const;

      private:
        void applySnapshot(TxnEntry &snapshot, bool isUndo);

        void pushUndo(TxnEntry snapshot, bool assignVersion = true);

        void pushRedo(TxnEntry snapshot);

        void clearRedo();

        TxnEntry popUndo();

        TxnEntry popRedo();

        Core::Canvas::ISceneState *getSceneState(ProjectSession *session,
                                                 const UUID &scene);

      private:
        std::stack<TxnEntry> m_undoStack;
        std::stack<TxnEntry> m_redoStack;
        uint32_t m_scopeDepth = 0;
        TxnEntry m_activeEntry = {};
        uint64_t m_versionCounter = 0;
        uint64_t m_currentVersion = 0;
        uint64_t m_savedVersion = 0;
    };
} // namespace Bess
