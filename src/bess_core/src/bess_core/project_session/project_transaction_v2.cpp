#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "simulation_engine.h"

namespace Bess {
    namespace {
        void rehydrateSimHandles(entt::registry &reg,
                                 const SimEngine::SimulationEngine &sim) {
            auto view = reg.view<Core::Canvas::ECS::Comps::SimEngineHandle>();
            view.each(
                [&sim](Core::Canvas::ECS::Comps::SimEngineHandle &handle) {
                    if (handle.simId != UUID::null && !handle.def) {
                        handle.def = sim.getComponentDefinition(handle.simId);
                    }
                });
        }

        void applySimOpRestore(SimEngine::SimulationEngine &sim,
                               const SimTxnOp &op,
                               bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::removeComp &&
                    op.compId != UUID::null && op.def) {
                    if (!sim.addComponentWithId(op.compId, op.def, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to restore sim component {}",
                            static_cast<uint64_t>(op.compId));
                    }
                }
            } else {
                if (op.type == SimOpType::addComp && op.compId != UUID::null &&
                    op.def) {
                    if (!sim.addComponentWithId(op.compId, op.def, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to re-add sim component {}",
                            static_cast<uint64_t>(op.compId));
                    }
                }
            }
        }

        void applySimOpConnect(SimEngine::SimulationEngine &sim,
                               const SimTxnOp &op,
                               bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::deleteConnection &&
                    op.src.isValid() && op.dst.isValid()) {
                    sim.connectPorts(op.src, op.dst, true);
                }
            } else {
                if (op.type == SimOpType::connectPorts && op.src.isValid() &&
                    op.dst.isValid()) {
                    sim.connectPorts(op.src, op.dst, true);
                }
            }
        }

        void applySimOpDisconnect(SimEngine::SimulationEngine &sim,
                                  const SimTxnOp &op,
                                  bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::connectPorts && op.src.isValid() &&
                    op.dst.isValid()) {
                    sim.deleteConnection(op.src, op.dst);
                }
            } else {
                if (op.type == SimOpType::deleteConnection &&
                    op.src.isValid() && op.dst.isValid()) {
                    sim.deleteConnection(op.src, op.dst);
                }
            }
        }

        void applySimOpDeleteComp(SimEngine::SimulationEngine &sim,
                                  const SimTxnOp &op,
                                  bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::addComp && op.compId != UUID::null) {
                    sim.deleteComponent(op.compId);
                }
            } else {
                if (op.type == SimOpType::removeComp &&
                    op.compId != UUID::null) {
                    sim.deleteComponent(op.compId);
                }
            }
        }
    } // namespace

    void TxnContext::recordSimOp(SimTxnOp op) {
        if (op.type == SimOpType::none) {
            return;
        }
        currentSimOps.push_back(std::move(op));
    }

    bool TxnContext::captureRemoveByTId(uint32_t tid,
                                        const UUID &entityId,
                                        entt::registry &reg,
                                        entt::entity ent) {
        void *compPtr =
            Core::Canvas::ECS::Comps::getCompByTId(tid, reg, ent);
        if (!compPtr) {
            return false;
        }

        TxnChange change;
        change.changeType = ChangeType::remove;
        change.typeId = tid;
        change.entityId = entityId;
        change.getCompPtr = [tid](entt::registry *r,
                                  entt::entity e) -> void * {
            return r ? Core::Canvas::ECS::Comps::getCompByTId(tid, *r, e)
                     : nullptr;
        };
        Core::Canvas::ECS::Comps::writeBytesByTid(
            tid, change.before.buffer, compPtr);
        currentChanges.push_back(std::move(change));
        return true;
    }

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

        if (!scn || !scn->getSceneState()) {
            throw std::runtime_error("Scene not found");
        }

        const entt::entity ent = scn->getSceneState()->findEntity(entityId);
        if (ent != entt::null) {
            return ent;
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
        if (!ctx.currentChanges.empty() || !ctx.currentSimOps.empty()) {
            clearRedo();
            pushUndo({std::move(ctx.currentChanges),
                      std::move(ctx.currentSimOps),
                      ctx.sceneId});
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
        auto *sceneState = getSceneState(session, snapshot.sceneId);
        auto *reg = &sceneState->getRegistry();
        auto &sim = session->sim();
        const uint32_t idTid =
            Core::Canvas::ECS::Comps::getId<Core::Canvas::ECS::Comps::Id>();

        // Phase 1: restore simulation components before restoring connections
        // or ECS entities that reference them.
        for (const auto &op : std::views::reverse(snapshot.simOps)) {
            applySimOpRestore(sim, op, true);
        }
        for (const auto &op : std::views::reverse(snapshot.simOps)) {
            applySimOpConnect(sim, op, true);
        }

        HashMap<UUID, entt::entity> idMap;
        auto resolveEntity = [&](const UUID &entityId,
                                 bool createIfMissing) -> entt::entity {
            auto itr = idMap.find(entityId);
            if (itr != idMap.end() && reg->valid(itr->second)) {
                return itr->second;
            }

            entt::entity ent = sceneState->findEntity(entityId);
            if ((ent == entt::null || !reg->valid(ent)) && createIfMissing) {
                ent = reg->create();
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
                    if (change.typeId == idTid) {
                        sceneState->reindexEntity(ent);
                    }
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
                if (change.typeId == idTid) {
                    sceneState->reindexEntity(ent);
                }
            }
        }

        // Phase 2: disconnect/delete simulation objects after ECS entities are
        // removed, and rehydrate definition pointers for restored handles.
        for (const auto &op : std::views::reverse(snapshot.simOps)) {
            applySimOpDisconnect(sim, op, true);
        }
        for (const auto &op : std::views::reverse(snapshot.simOps)) {
            applySimOpDeleteComp(sim, op, true);
        }
        rehydrateSimHandles(*reg, sim);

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
        auto *sceneState = getSceneState(session, snapshot.sceneId);
        auto *reg = &sceneState->getRegistry();
        auto &sim = session->sim();
        const uint32_t idTid =
            Core::Canvas::ECS::Comps::getId<Core::Canvas::ECS::Comps::Id>();

        // Phase 1: re-add simulation components and connections before ECS
        // restores that reference them.
        for (const auto &op : snapshot.simOps) {
            applySimOpRestore(sim, op, false);
        }
        for (const auto &op : snapshot.simOps) {
            applySimOpConnect(sim, op, false);
        }

        HashMap<UUID, entt::entity> idMap;
        auto resolveEntity = [&](const UUID &entityId,
                                 bool createIfMissing) -> entt::entity {
            auto itr = idMap.find(entityId);
            if (itr != idMap.end() && reg->valid(itr->second)) {
                return itr->second;
            }

            entt::entity ent = sceneState->findEntity(entityId);
            if ((ent == entt::null || !reg->valid(ent)) && createIfMissing) {
                ent = reg->create();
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
                    if (change.typeId == idTid) {
                        sceneState->reindexEntity(ent);
                    }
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
                if (change.typeId == idTid) {
                    sceneState->reindexEntity(ent);
                }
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
                }
            }
        }

        // Phase 2: remove simulation connections/components after ECS entities
        // are removed, and rehydrate definition pointers for restored handles.
        for (const auto &op : snapshot.simOps) {
            applySimOpDisconnect(sim, op, false);
        }
        for (const auto &op : snapshot.simOps) {
            applySimOpDeleteComp(sim, op, false);
        }
        rehydrateSimHandles(*reg, sim);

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

    Core::Canvas::ISceneState *
    ProjectTxV2::getSceneState(ProjectSession *session, const UUID &scene) {
        auto scn = session->scenesV2().getSceneWithId(scene);
        if (!scn || !scn->getSceneState()) {
            throw std::runtime_error("Scene not found");
        }
        return scn->getSceneState().get();
    }

} // namespace Bess
