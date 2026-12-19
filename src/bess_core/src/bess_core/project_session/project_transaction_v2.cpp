#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"

namespace Bess {

    void TxnContext::submitChange(TxnChange &change) {
        if (change.changeType == ChangeType::update) {
            BESS_ASSERT(change.valPtr != nullptr,
                        "Value pointer must not be null for update change");
            change.after.buffer.clear();
            Core::Canvas::ECS::Comps::writeBytesByTid(
                change.typeId, change.after.buffer, change.valPtr);

            change.valPtr = nullptr;
        } else if (change.changeType == ChangeType::create) {
            BESS_ASSERT(change.valPtr != nullptr,
                        "Value pointer must not be null for create change");
            Core::Canvas::ECS::Comps::writeBytesByTid(
                change.typeId, change.after.buffer, change.valPtr);
            change.valPtr = nullptr;
        } else {
            BESS_ERROR("Unknown change type: {}", (int)change.changeType);
        }

        currentChanges.push_back(std::move(change));
    }

    entt::registry *TxnContext::getRegistry(ProjectSession *session,
                                            const UUID &scene) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        return &scn->getSceneState()->getRegistry();
    }

    entt::entity TxnContext::getEntity(ProjectSession *session,
                                       const UUID &scene,
                                       const UUID &entityId) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        /// FIXME: cache uuid to entity id
        const auto &reg = scn->getSceneState()->getRegistry();

        const auto view = reg.view<Core::Canvas::ECS::Comps::Id>();

        for (const auto entity : view) {
            const auto &idComp = view.get<Core::Canvas::ECS::Comps::Id>(entity);
            if (idComp.id == entityId) {
                return entity;
            }
        }

        throw std::runtime_error("Entity not found");
    }

    void ProjectTxV2::onInit() {
    }

    void ProjectTxV2::onShutdown() {
        m_undoStack = std::stack<TxnEntry>();
        m_redoStack = std::stack<TxnEntry>();
    }

    void ProjectTxV2::onDestroy() {
    }

    TxnContext ProjectTxV2::begin(const UUID &scene) {
        TxnContext ctx;
        ctx.start(scene);
        return ctx;
    }

    void ProjectTxV2::end(TxnContext &ctx) {
        pushUndo({std::move(ctx.currentChanges), ctx.sceneId});
        ctx.end();
    }

    void ProjectTxV2::undo() {
        if (m_undoStack.empty()) {
            return;
        }

        TxnEntry snapshot = popUndo();

        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>().get();

        HashMap<UUID, entt::entity> idMap;
        for (auto &change : std::views::reverse(snapshot.changes)) {
            if (change.changeType == ChangeType::update) {
                BESS_TRACE("Undoing change for entity: {}", change.entityId);
                auto reg = getRegistry(snapshot.sceneId);
                auto comp = change.getCompPtr(
                    reg, getEntity(session, snapshot.sceneId, change.entityId));
                if (comp) {
                    Core::Canvas::ECS::Comps::readBytesByTid(
                        change.typeId, change.before.buffer, comp);
                    change.before.buffer.resetReadHead();
                } else {
                    BESS_ERROR("Component not found for entity: {}",
                               change.entityId);
                }
            } else if (change.changeType == ChangeType::create) {
                BESS_TRACE("Undoing create for entity: {}", change.entityId);
                auto reg = getRegistry(snapshot.sceneId);
                entt::entity ent = entt::null;

                auto itr = idMap.find(change.entityId);
                if (itr == idMap.end()) {
                    ent = getEntity(session, snapshot.sceneId, change.entityId);
                    idMap[change.entityId] = ent;
                } else {
                    ent = itr->second;
                }
                ::Bess::Core::Canvas::ECS::Comps::removeCompByTId(
                    change.typeId, *reg, ent);

                if (reg->orphan(ent)) {
                    BESS_TRACE("Destroying entity: {} (entt: {})",
                               change.entityId,
                               (uint32_t)ent);
                    reg->destroy(ent);
                }
            } else if (change.changeType == ChangeType::remove) {
            }
        }

        pushRedo(std::move(snapshot));
    }

    bool ProjectTxV2::canUndo() const {
        return !m_undoStack.empty();
    }

    entt::registry *ProjectTxV2::getRegistry(const UUID &scene) {
        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>();
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        return &scn->getSceneState()->getRegistry();
    }

    void ProjectTxV2::redo() {
        if (m_redoStack.empty()) {
            return;
        }

        TxnEntry snapshot = popRedo();
        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>().get();

        HashMap<UUID, entt::entity> idMap;

        for (auto &change : snapshot.changes) {
            if (change.changeType == ChangeType::update) {
                auto reg = getRegistry(snapshot.sceneId);
                auto comp = change.getCompPtr(
                    reg, getEntity(session, snapshot.sceneId, change.entityId));
                if (comp) {
                    Core::Canvas::ECS::Comps::readBytesByTid(
                        change.typeId, change.after.buffer, comp);
                    change.after.buffer.resetReadHead();
                }
            } else if (change.changeType == ChangeType::create) {
                auto reg = getRegistry(snapshot.sceneId);
                entt::entity ent = entt::null;

                auto itr = idMap.find(change.entityId);
                if (itr == idMap.end()) {
                    ent = getEntity(session, snapshot.sceneId, change.entityId);
                    if (ent == entt::null || !reg->valid(ent)) {
                        ent = reg->create();
                        BESS_TRACE(
                            "Redoing create for entity: {} (new entt: {})",
                            change.entityId,
                            (uint32_t)ent);
                    } else {
                        BESS_TRACE("Redoing create for entity: {} "
                                   "(existing entt: {})",
                                   change.entityId,
                                   (uint32_t)ent);
                    }
                    idMap[change.entityId] = ent;
                } else {
                    ent = itr->second;
                }

                auto valPtr = ::Bess::Core::Canvas::ECS::Comps::addCompByTId(
                    change.typeId, *reg, ent);

                BESS_TRACE(
                    "Redoing create for entity: {} (entt: {}) with typeId: {}",
                    change.entityId,
                    (uint32_t)ent,
                    change.typeId);

                BESS_ASSERT(valPtr != nullptr,
                            "Failed to add component for entity: {}",
                            change.entityId);

                Core::Canvas::ECS::Comps::readBytesByTid(
                    change.typeId, change.after.buffer, valPtr);
                change.after.buffer.resetReadHead();
            }
        }

        pushUndo(std::move(snapshot));
    }

    bool ProjectTxV2::canRedo() const {
        return !m_redoStack.empty();
    }

    void ProjectTxV2::pushUndo(TxnEntry snapshot) {
        BESS_TRACE("Pushing undo snapshot for scene: {} with {} changes",
                   snapshot.sceneId,
                   snapshot.changes.size());
        m_undoStack.push(std::move(snapshot));
    }

    void ProjectTxV2::pushRedo(TxnEntry snapshot) {
        BESS_TRACE("Pushing redo snapshot for scene: {} with {} changes",
                   snapshot.sceneId,
                   snapshot.changes.size());
        m_redoStack.push(std::move(snapshot));
    }

    TxnEntry ProjectTxV2::popUndo() {
        if (m_undoStack.empty()) {
            throw std::runtime_error("Undo stack is empty");
        }
        TxnEntry snapshot = std::move(m_undoStack.top());
        m_undoStack.pop();
        return snapshot;
    }

    TxnEntry ProjectTxV2::popRedo() {
        if (m_redoStack.empty()) {
            throw std::runtime_error("Redo stack is empty");
        }
        TxnEntry snapshot = std::move(m_redoStack.top());
        m_redoStack.pop();
        return snapshot;
    }

    entt::entity ProjectTxV2::getEntity(ProjectSession *session,
                                        const UUID &scene,
                                        const UUID &entityId) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        /// FIXME: cache uuid to entity id
        const auto &reg = scn->getSceneState()->getRegistry();

        const auto view = reg.view<Core::Canvas::ECS::Comps::Id>();

        for (const auto entity : view) {
            const auto &idComp = view.get<Core::Canvas::ECS::Comps::Id>(entity);
            if (idComp.id == entityId) {
                return entity;
            }
        }

        return entt::null;
    }

} // namespace Bess
