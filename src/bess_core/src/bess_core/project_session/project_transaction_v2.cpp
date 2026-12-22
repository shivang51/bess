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
            change.after.buffer.clear();
            Core::Canvas::ECS::Comps::writeBytesByTid(
                change.typeId, change.after.buffer, change.valPtr);
            change.valPtr = nullptr;
        } else if (change.changeType == ChangeType::remove) {
            // Before bytes were captured in initChange; nothing to capture for
            // after.
            change.valPtr = nullptr;
        } else {
            BESS_ERROR("Unknown change type: {}", (int)change.changeType);
            return;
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
        m_entityCache.clear();
    }

    void ProjectTxV2::onDestroy() {
    }

    TxnContext ProjectTxV2::begin(const UUID &scene) {
        TxnContext ctx;
        ctx.start(scene);
        return ctx;
    }

    void ProjectTxV2::end(TxnContext &ctx) {
        if (!ctx.currentChanges.empty()) {
            clearRedo();
            pushUndo({std::move(ctx.currentChanges), ctx.sceneId});
        }
        ctx.end();
    }

    void ProjectTxV2::undo() {
        if (m_undoStack.empty()) {
            return;
        }

        TxnEntry snapshot = popUndo();

        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>().get();
        auto reg = getRegistry(snapshot.sceneId);

        HashMap<UUID, entt::entity> idMap;
        auto resolveEntity = [&](const UUID &entityId,
                                 bool createIfMissing) -> entt::entity {
            auto itr = idMap.find(entityId);
            if (itr != idMap.end() && reg->valid(itr->second)) {
                return itr->second;
            }

            entt::entity ent = getEntity(session, snapshot.sceneId, entityId);
            if ((ent == entt::null || !reg->valid(ent)) && createIfMissing) {
                ent = reg->create();
                cacheEntity(snapshot.sceneId, entityId, ent);
            }

            if (ent != entt::null && reg->valid(ent)) {
                idMap[entityId] = ent;
            }
            return ent;
        };

        for (auto &change : std::views::reverse(snapshot.changes)) {
            if (change.changeType == ChangeType::update) {
                BESS_TRACE("Undoing change for entity: {}", change.entityId);
                entt::entity ent = resolveEntity(change.entityId, false);
                auto comp = ent != entt::null
                                ? change.getCompPtr(reg, ent)
                                : nullptr;
                if (comp) {
                    change.before.buffer.resetReadHead();
                    Core::Canvas::ECS::Comps::readBytesByTid(
                        change.typeId, change.before.buffer, comp);
                    change.before.buffer.resetReadHead();
                } else {
                    BESS_ERROR("Component not found for entity: {}",
                               change.entityId);
                }
            } else if (change.changeType == ChangeType::create) {
                BESS_TRACE("Undoing create for entity: {}", change.entityId);
                entt::entity ent = resolveEntity(change.entityId, false);
                if (ent == entt::null || !reg->valid(ent)) {
                    continue;
                }

                ::Bess::Core::Canvas::ECS::Comps::removeCompByTId(
                    change.typeId, *reg, ent);

                if (reg->orphan(ent)) {
                    BESS_TRACE("Destroying entity: {} (entt: {})",
                               change.entityId,
                               (uint32_t)ent);
                    reg->destroy(ent);
                    idMap.erase(change.entityId);
                    invalidateEntity(snapshot.sceneId, change.entityId);
                }
            } else if (change.changeType == ChangeType::remove) {
                BESS_TRACE("Undoing remove for entity: {}", change.entityId);
                entt::entity ent = resolveEntity(change.entityId, true);

                auto valPtr = ::Bess::Core::Canvas::ECS::Comps::addCompByTId(
                    change.typeId, *reg, ent);

                BESS_ASSERT(valPtr != nullptr,
                            "Failed to restore component for entity: {}",
                            change.entityId);

                change.before.buffer.resetReadHead();
                Core::Canvas::ECS::Comps::readBytesByTid(
                    change.typeId, change.before.buffer, valPtr);
                change.before.buffer.resetReadHead();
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
        auto reg = getRegistry(snapshot.sceneId);

        HashMap<UUID, entt::entity> idMap;
        auto resolveEntity = [&](const UUID &entityId,
                                 bool createIfMissing) -> entt::entity {
            auto itr = idMap.find(entityId);
            if (itr != idMap.end() && reg->valid(itr->second)) {
                return itr->second;
            }

            entt::entity ent = getEntity(session, snapshot.sceneId, entityId);
            if ((ent == entt::null || !reg->valid(ent)) && createIfMissing) {
                ent = reg->create();
                cacheEntity(snapshot.sceneId, entityId, ent);
            }

            if (ent != entt::null && reg->valid(ent)) {
                idMap[entityId] = ent;
            }
            return ent;
        };

        for (auto &change : snapshot.changes) {
            if (change.changeType == ChangeType::update) {
                entt::entity ent = resolveEntity(change.entityId, false);
                auto comp = ent != entt::null
                                ? change.getCompPtr(reg, ent)
                                : nullptr;
                if (comp) {
                    change.after.buffer.resetReadHead();
                    Core::Canvas::ECS::Comps::readBytesByTid(
                        change.typeId, change.after.buffer, comp);
                    change.after.buffer.resetReadHead();
                }
            } else if (change.changeType == ChangeType::create) {
                entt::entity ent = resolveEntity(change.entityId, true);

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

                change.after.buffer.resetReadHead();
                Core::Canvas::ECS::Comps::readBytesByTid(
                    change.typeId, change.after.buffer, valPtr);
                change.after.buffer.resetReadHead();
            } else if (change.changeType == ChangeType::remove) {
                BESS_TRACE("Redoing remove for entity: {}", change.entityId);
                entt::entity ent = resolveEntity(change.entityId, false);
                if (ent == entt::null || !reg->valid(ent)) {
                    continue;
                }

                ::Bess::Core::Canvas::ECS::Comps::removeCompByTId(
                    change.typeId, *reg, ent);

                if (reg->orphan(ent)) {
                    BESS_TRACE("Destroying entity: {} (entt: {})",
                               change.entityId,
                               (uint32_t)ent);
                    reg->destroy(ent);
                    idMap.erase(change.entityId);
                    invalidateEntity(snapshot.sceneId, change.entityId);
                }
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

    void ProjectTxV2::clearRedo() {
        m_redoStack = std::stack<TxnEntry>();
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

        const auto &reg = scn->getSceneState()->getRegistry();

        if (auto sceneIt = m_entityCache.find(scene);
            sceneIt != m_entityCache.end()) {
            if (auto entIt = sceneIt->second.find(entityId);
                entIt != sceneIt->second.end()) {
                const entt::entity cached = entIt->second;
                if (reg.valid(cached) &&
                    reg.all_of<Core::Canvas::ECS::Comps::Id>(cached) &&
                    reg.get<Core::Canvas::ECS::Comps::Id>(cached).id ==
                        entityId) {
                    return cached;
                }
                sceneIt->second.erase(entIt);
            }
        }

        const auto view = reg.view<Core::Canvas::ECS::Comps::Id>();
        auto &sceneCache = m_entityCache[scene];
        for (const auto entity : view) {
            const auto &idComp = view.get<Core::Canvas::ECS::Comps::Id>(entity);
            sceneCache[idComp.id] = entity;
            if (idComp.id == entityId) {
                return entity;
            }
        }

        return entt::null;
    }

    void ProjectTxV2::cacheEntity(const UUID &scene,
                                  const UUID &entityId,
                                  entt::entity ent) {
        m_entityCache[scene][entityId] = ent;
    }

    void ProjectTxV2::invalidateEntity(const UUID &scene,
                                       const UUID &entityId) {
        if (auto sceneIt = m_entityCache.find(scene);
            sceneIt != m_entityCache.end()) {
            sceneIt->second.erase(entityId);
        }
    }

} // namespace Bess
