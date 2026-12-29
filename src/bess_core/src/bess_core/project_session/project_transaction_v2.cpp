#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/module_ops.h"
#include "dig_module_def.h"
#include "json/json.h"
#include "simulation_engine.h"

#include <chrono>
#include <limits>
#include <memory>
#include <tuple>

namespace Bess {
    namespace {
        void rehydrateRestoredEntities(Core::Canvas::ISceneState &sceneState,
                                       entt::registry &reg,
                                       const SimEngine::SimulationEngine &sim) {
            namespace Comps = Core::Canvas::ECS::Comps;

            reg.view<Comps::Parent>().each([&](Comps::Parent &parent) {
                parent.entId = sceneState.findEntity(parent.parentId);
            });

            reg.view<Comps::SimEngineHandle>().each(
                [&sim](Comps::SimEngineHandle &handle) {
                    if (handle.simId != UUID::null) {
                        if (auto liveDef =
                                sim.getComponentDefinition(handle.simId)) {
                            handle.def = std::move(liveDef);
                        }
                    }
                });

            reg.view<Comps::Port>().each(
                [&](entt::entity ent, const Comps::Port &port) {
                    if (!port.isResizeTrigger) {
                        (void)reg.get_or_emplace<Comps::PortStateCache>(ent);
                    }
                });

            reg.view<Comps::Connection>().each(
                [&](entt::entity ent, const Comps::Connection &) {
                    auto &cache =
                        reg.get_or_emplace<Comps::ConnectionRouteCache>(ent);
                    cache.valid = false;
                });

            reg.view<Comps::PortProbe>().each(
                [&](entt::entity ent, const Comps::PortProbe &) {
                    (void)reg.get_or_emplace<Comps::PortProbeHistory>(ent);
                });

            reg.view<Comps::MonitorNode>().each(
                [&](entt::entity ent, const Comps::MonitorNode &) {
                    (void)reg.get_or_emplace<Comps::MonitorTraceCache>(ent);
                });
        }

        void applySimOpRestore(SimEngine::SimulationEngine &sim,
                               const SimTxnOp &op,
                               bool isUndo) {
            const bool shouldRestore =
                (isUndo && op.type == SimOpType::removeComp) ||
                (!isUndo && op.type == SimOpType::addComp);
            if (!shouldRestore || op.compId == UUID::null || !op.def) {
                return;
            }
            bool ok = false;
            if (const auto modDef =
                    std::dynamic_pointer_cast<SimEngine::ModuleDefinition>(
                        op.def)) {
                auto copy = modDef->shallowClone();
                copy->setEngine(&sim);
                ok = sim.addComponentWithId(op.compId, copy, false);
            } else {
                ok = sim.addComponentWithId(op.compId, op.def, true);
            }
            if (!ok) {
                BESS_WARN("ProjectTxV2: Failed to restore sim component {}",
                          static_cast<uint64_t>(op.compId));
                return;
            }
            for (const auto &[portIdx, state] : op.initialOutputStates) {
                sim.setOutputPortState(op.compId, portIdx, state);
            }
            for (const auto &[portIdx, state] : op.initialInputStates) {
                sim.setInputPortState(op.compId, portIdx, state);
            }
        }

        void applySimOpAddPort(SimEngine::SimulationEngine &sim,
                               const SimTxnOp &op,
                               bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::removePort && op.port.isValid()) {
                    if (!sim.addPort(op.port, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to restore sim port {}[{}]",
                            static_cast<uint64_t>(op.port.componentId),
                            op.port.index);
                    }
                }
            } else {
                if (op.type == SimOpType::addPort && op.port.isValid()) {
                    if (!sim.addPort(op.port, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to re-add sim port {}[{}]",
                            static_cast<uint64_t>(op.port.componentId),
                            op.port.index);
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

        void applySimOpRemovePort(SimEngine::SimulationEngine &sim,
                                  const SimTxnOp &op,
                                  bool isUndo) {
            if (isUndo) {
                if (op.type == SimOpType::addPort && op.port.isValid()) {
                    if (!sim.removePort(op.port, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to undo added sim port {}[{}]",
                            static_cast<uint64_t>(op.port.componentId),
                            op.port.index);
                    }
                }
            } else {
                if (op.type == SimOpType::removePort && op.port.isValid()) {
                    if (!sim.removePort(op.port, true)) {
                        BESS_WARN(
                            "ProjectTxV2: Failed to redo removed sim port {}[{}]",
                            static_cast<uint64_t>(op.port.componentId),
                            op.port.index);
                    }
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

        bool applySimOpUpdateCompDef(SimEngine::SimulationEngine &sim,
                                     const SimTxnOp &op,
                                     bool isUndo) {
            if (op.type != SimOpType::updateCompDef ||
                op.compId == UUID::null) {
                return false;
            }
            const std::string &payload =
                isUndo ? op.beforeDefJson : op.afterDefJson;
            if (payload.empty()) {
                return false;
            }
            auto def = sim.getComponentDefinition(op.compId);
            if (!def) {
                BESS_WARN("ProjectTxV2: Missing CompDef for sim component {}",
                          static_cast<uint64_t>(op.compId));
                return false;
            }

            Json::CharReaderBuilder builder;
            std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
            Json::Value parsed;
            std::string errs;
            if (!reader->parse(payload.data(),
                               payload.data() + payload.size(),
                               &parsed,
                               &errs)) {
                BESS_ERROR("ProjectTxV2: Failed to parse CompDef snapshot: {}",
                           errs);
                return false;
            }
            try {
                def->loadJson(parsed);
                return true;
            } catch (const std::exception &ex) {
                BESS_ERROR("ProjectTxV2: Failed to apply CompDef snapshot: {}",
                           ex.what());
                return false;
            }
        }

        bool canCoalesceCompDefEdit(
            const TxnEntry &top,
            const TxnEntry &incoming,
            std::chrono::steady_clock::time_point now) {
            constexpr int64_t kCoalesceWindowMs = 800;
            if (incoming.mergeKey.empty() || top.mergeKey != incoming.mergeKey ||
                top.sceneId != incoming.sceneId) {
                return false;
            }
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - top.committedAt);
            return elapsed.count() <= kCoalesceWindowMs &&
                   top.changes.empty() && incoming.changes.empty() &&
                   top.sceneOps.empty() && incoming.sceneOps.empty() &&
                   top.simOps.size() == 1 && incoming.simOps.size() == 1 &&
                   top.simOps[0].type == SimOpType::updateCompDef &&
                   incoming.simOps[0].type == SimOpType::updateCompDef &&
                   top.simOps[0].compId == incoming.simOps[0].compId;
        }
    } // namespace

    std::vector<TxnChange> &TxnContext::changesTarget() {
        return m_targetEntry ? m_targetEntry->changes : currentChanges;
    }

    std::vector<SimTxnOp> &TxnContext::simOpsTarget() {
        return m_targetEntry ? m_targetEntry->simOps : currentSimOps;
    }

    std::vector<SceneTxnOp> &TxnContext::sceneOpsTarget() {
        return m_targetEntry ? m_targetEntry->sceneOps : currentSceneOps;
    }

    void TxnContext::recordSimOp(SimTxnOp op) {
        if (op.type == SimOpType::none) {
            return;
        }
        simOpsTarget().push_back(std::move(op));
    }

    void TxnContext::recordSceneOp(SceneTxnOp op) {
        if (op.type == SceneOpType::none) {
            return;
        }
        sceneOpsTarget().push_back(std::move(op));
    }

    bool TxnContext::captureRemoveByTId(uint32_t tid,
                                        const UUID &entityId,
                                        entt::registry &reg,
                                        entt::entity ent) {
        return captureRemoveByTIdInScene(sceneId, tid, entityId, reg, ent);
    }

    bool TxnContext::captureRemoveByTIdInScene(const UUID &targetSceneId,
                                               uint32_t tid,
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
        const UUID baseScene =
            m_targetEntry ? m_targetEntry->sceneId : sceneId;
        if (targetSceneId != UUID::null && targetSceneId != baseScene) {
            change.sceneId = targetSceneId;
        }
        Core::Canvas::ECS::Comps::writeBytesByTid(
            tid, change.before.buffer, compPtr);
        changesTarget().push_back(std::move(change));
        return true;
    }

    void TxnContext::submitChange(TxnChange &change) {
        if (change.sceneId == UUID::null && m_targetEntry &&
            sceneId != m_targetEntry->sceneId) {
            change.sceneId = sceneId;
        }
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

        changesTarget().push_back(std::move(change));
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

    ProjectTxV2::ScopedTxn::ScopedTxn(ProjectTxV2 *txn, const UUID &sceneId)
        : m_txn(txn),
          m_uncaughtExceptions(std::uncaught_exceptions()) {
        if (!m_txn) {
            return;
        }

        if (m_txn->m_scopeDepth == 0) {
            m_txn->m_activeEntry = TxnEntry{{}, {}, {}, sceneId};
            m_txn->m_scopeDepth = 1;
            m_nestedInActive = true;
            m_startChangeIdx = 0;
            m_startSimOpIdx = 0;
            m_startSceneOpIdx = 0;
            m_ctx.start(sceneId);
            m_ctx.m_targetEntry = &m_txn->m_activeEntry;
            m_active = true;
        } else {
            m_txn->m_scopeDepth++;
            m_nestedInActive = true;
            m_startChangeIdx = m_txn->m_activeEntry.changes.size();
            m_startSimOpIdx = m_txn->m_activeEntry.simOps.size();
            m_startSceneOpIdx = m_txn->m_activeEntry.sceneOps.size();
            m_ctx.start(sceneId);
            m_ctx.m_targetEntry = &m_txn->m_activeEntry;
            m_active = true;
        }
    }

    ProjectTxV2::ScopedTxn::~ScopedTxn() {
        if (!m_active) {
            return;
        }
        if (std::uncaught_exceptions() > m_uncaughtExceptions) {
            cancel();
        } else {
            commit();
        }
    }

    ProjectTxV2::ScopedTxn::ScopedTxn(ScopedTxn &&other) noexcept
        : m_txn(other.m_txn),
          m_ctx(std::move(other.m_ctx)),
          m_active(other.m_active),
          m_nestedInActive(other.m_nestedInActive),
          m_startChangeIdx(other.m_startChangeIdx),
          m_startSimOpIdx(other.m_startSimOpIdx),
          m_startSceneOpIdx(other.m_startSceneOpIdx),
          m_uncaughtExceptions(other.m_uncaughtExceptions) {
        other.m_txn = nullptr;
        other.m_active = false;
        other.m_nestedInActive = false;
        other.m_startChangeIdx = 0;
        other.m_startSimOpIdx = 0;
        other.m_startSceneOpIdx = 0;
    }

    ProjectTxV2::ScopedTxn &
    ProjectTxV2::ScopedTxn::operator=(ScopedTxn &&other) noexcept {
        if (this == &other) {
            return *this;
        }
        if (m_active) {
            commit();
        }
        m_txn = other.m_txn;
        m_ctx = std::move(other.m_ctx);
        m_active = other.m_active;
        m_nestedInActive = other.m_nestedInActive;
        m_startChangeIdx = other.m_startChangeIdx;
        m_startSimOpIdx = other.m_startSimOpIdx;
        m_startSceneOpIdx = other.m_startSceneOpIdx;
        m_uncaughtExceptions = other.m_uncaughtExceptions;
        other.m_txn = nullptr;
        other.m_active = false;
        other.m_nestedInActive = false;
        other.m_startChangeIdx = 0;
        other.m_startSimOpIdx = 0;
        other.m_startSceneOpIdx = 0;
        return *this;
    }

    void ProjectTxV2::ScopedTxn::commit() {
        if (!m_active) {
            return;
        }
        m_active = false;

        if (!m_txn) {
            m_ctx.end();
            return;
        }

        if (m_nestedInActive) {
            if (!m_ctx.mergeKey.empty() && m_txn->m_activeEntry.mergeKey.empty()) {
                m_txn->m_activeEntry.mergeKey = m_ctx.mergeKey;
            }
            m_ctx.end();
            if (m_txn->m_scopeDepth > 0) {
                m_txn->m_scopeDepth--;
            }
            if (m_txn->m_scopeDepth == 0) {
                if (!m_txn->m_activeEntry.changes.empty() ||
                    !m_txn->m_activeEntry.simOps.empty() ||
                    !m_txn->m_activeEntry.sceneOps.empty()) {
                    m_txn->clearRedo();
                    m_txn->pushUndo(std::move(m_txn->m_activeEntry));
                }
                m_txn->m_activeEntry = TxnEntry{};
            }
        } else {
            m_txn->end(m_ctx);
        }
    }

    void ProjectTxV2::ScopedTxn::cancel() {
        if (!m_active) {
            return;
        }
        m_active = false;

        if (!m_txn) {
            m_ctx.end();
            return;
        }

        if (m_nestedInActive) {
            if (m_startChangeIdx <= m_txn->m_activeEntry.changes.size()) {
                m_txn->m_activeEntry.changes.resize(m_startChangeIdx);
            }
            if (m_startSimOpIdx <= m_txn->m_activeEntry.simOps.size()) {
                m_txn->m_activeEntry.simOps.resize(m_startSimOpIdx);
            }
            if (m_startSceneOpIdx <= m_txn->m_activeEntry.sceneOps.size()) {
                m_txn->m_activeEntry.sceneOps.resize(m_startSceneOpIdx);
            }
            m_ctx.end();
            if (m_txn->m_scopeDepth > 0) {
                m_txn->m_scopeDepth--;
            }
            if (m_txn->m_scopeDepth == 0) {
                m_txn->m_activeEntry = TxnEntry{};
            }
        } else {
            m_ctx.end();
        }
    }

    void ProjectTxV2::onInit() {
    }

    void ProjectTxV2::onShutdown() {
        clear();
    }

    void ProjectTxV2::onDestroy() {
    }

    TxnContext ProjectTxV2::begin(const UUID &scene) {
        TxnContext ctx;
        ctx.start(scene);
        return ctx;
    }

    void ProjectTxV2::end(TxnContext &ctx) {
        if (ctx.m_targetEntry != nullptr) {
            BESS_WARN("ProjectTxV2::end called on a TxnContext owned by "
                      "ScopedTxn; use ScopedTxn::commit() instead");
            return;
        }

        if (m_scopeDepth > 0) {
            m_activeEntry.changes.reserve(m_activeEntry.changes.size() +
                                          ctx.currentChanges.size());
            for (auto &change : ctx.currentChanges) {
                if (change.sceneId == UUID::null &&
                    ctx.sceneId != m_activeEntry.sceneId) {
                    change.sceneId = ctx.sceneId;
                }
                m_activeEntry.changes.push_back(std::move(change));
            }
            m_activeEntry.simOps.reserve(m_activeEntry.simOps.size() +
                                         ctx.currentSimOps.size());
            for (auto &op : ctx.currentSimOps) {
                m_activeEntry.simOps.push_back(std::move(op));
            }
            m_activeEntry.sceneOps.reserve(m_activeEntry.sceneOps.size() +
                                           ctx.currentSceneOps.size());
            for (auto &op : ctx.currentSceneOps) {
                m_activeEntry.sceneOps.push_back(std::move(op));
            }
            ctx.end();
            return;
        }

        if (!ctx.currentChanges.empty() || !ctx.currentSimOps.empty() ||
            !ctx.currentSceneOps.empty()) {
            clearRedo();
            TxnEntry entry{};
            entry.changes = std::move(ctx.currentChanges);
            entry.simOps = std::move(ctx.currentSimOps);
            entry.sceneOps = std::move(ctx.currentSceneOps);
            entry.sceneId = ctx.sceneId;
            entry.mergeKey = std::move(ctx.mergeKey);
            pushUndo(std::move(entry));
        }
        ctx.end();
    }

    ProjectTxV2::ScopedTxn ProjectTxV2::beginScope(const UUID &scene) {
        return ScopedTxn(this, scene);
    }

    void ProjectTxV2::applySnapshot(TxnEntry &snapshot, bool isUndo) {
        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>().get();
        auto &scenesV2 = session->scenesV2();
        auto &sim = session->sim();
        const uint32_t idTid =
            Core::Canvas::ECS::Comps::getId<Core::Canvas::ECS::Comps::Id>();

        auto forEachSceneOp = [&](auto &&fn) {
            if (isUndo) {
                for (const auto &op : std::views::reverse(snapshot.sceneOps)) {
                    fn(op);
                }
            } else {
                for (const auto &op : snapshot.sceneOps) {
                    fn(op);
                }
            }
        };

        auto forEachSimOp = [&](auto &&fn) {
            if (isUndo) {
                for (const auto &op : std::views::reverse(snapshot.simOps)) {
                    fn(op);
                }
            } else {
                for (const auto &op : snapshot.simOps) {
                    fn(op);
                }
            }
        };

        // Re-register scenes and apply reparenting before restoring entities.
        forEachSceneOp([&](const SceneTxnOp &op) {
            const bool shouldRegister =
                (isUndo && op.type == SceneOpType::unregisterScene) ||
                (!isUndo && op.type == SceneOpType::registerScene);
            if (shouldRegister && op.scene) {
                scenesV2.registerScene(op.scene);
            } else if (op.type == SceneOpType::reparentScene) {
                auto scn = op.scene ? op.scene
                                    : scenesV2.getSceneWithId(op.sceneId);
                if (scn) {
                    scn->setParentSceneId(isUndo ? op.prevParentSceneId
                                                 : op.nextParentSceneId);
                }
            }
        });

        // Restore simulation components and ports, then replay edge edits in
        // exact chronological order (reversed on Undo) so multi-step rewires
        // within one transaction (e.g. nested module bridging) never resurrect
        // intermediate edges.
        forEachSimOp([&](const SimTxnOp &op) {
            applySimOpRestore(sim, op, isUndo);
        });
        forEachSimOp([&](const SimTxnOp &op) {
            applySimOpAddPort(sim, op, isUndo);
        });
        forEachSimOp([&](const SimTxnOp &op) {
            applySimOpDisconnect(sim, op, isUndo);
            applySimOpConnect(sim, op, isUndo);
        });
        HashSet<UUID> updatedCompDefSimIds;
        forEachSimOp([&](const SimTxnOp &op) {
            if (applySimOpUpdateCompDef(sim, op, isUndo)) {
                updatedCompDefSimIds.insert(op.compId);
            }
        });

        HashMap<UUID, Core::Canvas::ISceneState *> stateCache;
        HashMap<UUID, HashMap<UUID, entt::entity>> idMaps;
        auto resolveSceneState =
            [&](const UUID &targetSceneId) -> Core::Canvas::ISceneState * {
            const UUID resolvedId =
                targetSceneId != UUID::null ? targetSceneId : snapshot.sceneId;
            if (const auto it = stateCache.find(resolvedId);
                it != stateCache.end()) {
                return it->second;
            }
            auto *st = getSceneState(session, resolvedId);
            stateCache[resolvedId] = st;
            return st;
        };

        if (snapshot.sceneId != UUID::null &&
            scenesV2.getSceneWithId(snapshot.sceneId)) {
            (void)resolveSceneState(snapshot.sceneId);
        }

        auto resolveEntity = [&](const UUID &targetSceneId,
                                 Core::Canvas::ISceneState &sceneState,
                                 const UUID &entityId,
                                 bool createIfMissing) -> entt::entity {
            auto &reg = sceneState.getRegistry();
            auto &idMap = idMaps[targetSceneId];
            auto itr = idMap.find(entityId);
            if (itr != idMap.end() && reg.valid(itr->second)) {
                return itr->second;
            }

            entt::entity ent = sceneState.findEntity(entityId);
            if ((ent == entt::null || !reg.valid(ent)) && createIfMissing) {
                ent = reg.create();
            }

            if (ent != entt::null && reg.valid(ent)) {
                idMap[entityId] = ent;
            }
            return ent;
        };

        std::vector<std::tuple<UUID, UUID, entt::entity>> removedIdEntities;

        auto applyChange = [&](TxnChange &change) {
            const UUID targetSceneId = change.sceneId != UUID::null
                                           ? change.sceneId
                                           : snapshot.sceneId;
            auto *sceneState = resolveSceneState(targetSceneId);
            auto &reg = sceneState->getRegistry();

            if (change.changeType == ChangeType::update) {
                entt::entity ent = resolveEntity(
                    targetSceneId, *sceneState, change.entityId, false);
                auto *comp =
                    ent != entt::null
                        ? Core::Canvas::ECS::Comps::getCompByTId(
                              change.typeId, reg, ent)
                        : nullptr;
                if (comp) {
                    auto &bytes = isUndo ? change.before.buffer
                                         : change.after.buffer;
                    bytes.resetReadHead();
                    Core::Canvas::ECS::Comps::readBytesByTid(
                        change.typeId, bytes, comp);
                    bytes.resetReadHead();
                    if (change.typeId == idTid) {
                        sceneState->reindexEntity(ent);
                    }
                } else if (isUndo) {
                    BESS_ERROR("Component not found for entity: {}",
                               change.entityId);
                }
                return;
            }

            const bool shouldRemove =
                (isUndo && change.changeType == ChangeType::create) ||
                (!isUndo && change.changeType == ChangeType::remove);
            const bool shouldRestore =
                (isUndo && change.changeType == ChangeType::remove) ||
                (!isUndo && change.changeType == ChangeType::create);

            if (shouldRemove) {
                entt::entity ent = resolveEntity(
                    targetSceneId, *sceneState, change.entityId, false);
                if (ent == entt::null || !reg.valid(ent)) {
                    return;
                }
                Core::Canvas::ECS::Comps::removeCompByTId(
                    change.typeId, reg, ent);
                if (change.typeId == idTid) {
                    removedIdEntities.emplace_back(
                        targetSceneId, change.entityId, ent);
                }
                if (reg.orphan(ent)) {
                    reg.destroy(ent);
                    idMaps[targetSceneId].erase(change.entityId);
                }
            } else if (shouldRestore) {
                entt::entity ent = resolveEntity(
                    targetSceneId, *sceneState, change.entityId, true);
                auto *valPtr = Core::Canvas::ECS::Comps::addCompByTId(
                    change.typeId, reg, ent);
                BESS_ASSERT(valPtr != nullptr,
                            "Failed to restore component for entity: {}",
                            change.entityId);
                auto &bytes = isUndo ? change.before.buffer
                                     : change.after.buffer;
                bytes.resetReadHead();
                Core::Canvas::ECS::Comps::readBytesByTid(
                    change.typeId, bytes, valPtr);
                bytes.resetReadHead();
                if (change.typeId == idTid) {
                    sceneState->reindexEntity(ent);
                }
            }
        };

        if (isUndo) {
            for (auto &change : std::views::reverse(snapshot.changes)) {
                applyChange(change);
            }
        } else {
            for (auto &change : snapshot.changes) {
                applyChange(change);
            }
        }

        // Destroy any entities whose Id was removed even if transient
        // runtime components remain on them.
        for (const auto &[targetSceneId, entityId, ent] : removedIdEntities) {
            auto *sceneState = resolveSceneState(targetSceneId);
            auto &reg = sceneState->getRegistry();
            if (!reg.valid(ent) ||
                reg.all_of<Core::Canvas::ECS::Comps::Id>(ent)) {
                continue;
            }
            if (auto *anims =
                    reg.try_get<Core::Canvas::ECS::Comps::Animations>(ent)) {
                for (auto &[_, sceneAnims] : anims->animations) {
                    for (auto &[__, clips] : sceneAnims) {
                        for (auto &clip : clips) {
                            if (clip) {
                                clip->stop();
                            }
                        }
                    }
                }
            }
            reg.destroy(ent);
            idMaps[targetSceneId].erase(entityId);
        }

        // Remove simulation ports and components after ECS entities are
        // removed, then rehydrate all touched scenes.
        forEachSimOp([&](const SimTxnOp &op) {
            applySimOpRemovePort(sim, op, isUndo);
        });
        forEachSimOp([&](const SimTxnOp &op) {
            applySimOpDeleteComp(sim, op, isUndo);
        });

        for (auto &[scnId, sceneState] : stateCache) {
            (void)scnId;
            if (sceneState) {
                auto &reg = sceneState->getRegistry();
                rehydrateRestoredEntities(*sceneState, reg, sim);
                if (!updatedCompDefSimIds.empty()) {
                    namespace Comps = Core::Canvas::ECS::Comps;
                    reg.view<Comps::SimEngineHandle, Comps::EntityUI>().each(
                        [&](const Comps::SimEngineHandle &handle,
                            Comps::EntityUI &ui) {
                            if (updatedCompDefSimIds.contains(handle.simId)) {
                                ui.forceSync = true;
                            }
                        });
                }
            }
        }

        // Unregister scenes after ECS/sim cleanup without destroying them so
        // the undo/redo entry keeps them intact for replay.
        forEachSceneOp([&](const SceneTxnOp &op) {
            const bool shouldUnregister =
                (isUndo && op.type == SceneOpType::registerScene) ||
                (!isUndo && op.type == SceneOpType::unregisterScene);
            if (shouldUnregister) {
                const UUID targetId =
                    op.sceneId != UUID::null
                        ? op.sceneId
                        : (op.scene ? op.scene->getSceneId() : UUID::null);
                if (targetId != UUID::null) {
                    scenesV2.removeScene(targetId, false);
                }
            }
        });

        // Rehydrate any surviving scenes whose inner modules were re-registered
        // without direct ECS changes (e.g. undoing a module deletion).
        for (const auto &scn : scenesV2.getScenes()) {
            if (scn && scn->getSceneState() &&
                !stateCache.contains(scn->getSceneId())) {
                rehydrateRestoredEntities(
                    *scn->getSceneState(),
                    scn->getSceneState()->getRegistry(),
                    sim);
            }
        }

        Core::Canvas::ModulesV2::rebindAllModules(scenesV2, sim);
    }

    void ProjectTxV2::undo() {
        if (m_scopeDepth > 0) {
            BESS_WARN("ProjectTxV2::undo refused while transaction scope is "
                      "active (depth={})",
                      m_scopeDepth);
            return;
        }
        if (m_undoStack.empty()) {
            return;
        }

        TxnEntry snapshot = popUndo();
        applySnapshot(snapshot, true);
        m_currentVersion = snapshot.beforeVersion;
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
        if (m_scopeDepth > 0) {
            BESS_WARN("ProjectTxV2::redo refused while transaction scope is "
                      "active (depth={})",
                      m_scopeDepth);
            return;
        }
        if (m_redoStack.empty()) {
            return;
        }

        TxnEntry snapshot = popRedo();
        applySnapshot(snapshot, false);
        m_currentVersion = snapshot.afterVersion;
        pushUndo(std::move(snapshot), false);
    }

    bool ProjectTxV2::canRedo() const {
        return !m_redoStack.empty();
    }

    void ProjectTxV2::clear(bool markClean) {
        m_scopeDepth = 0;
        m_activeEntry = TxnEntry{};
        m_undoStack = std::stack<TxnEntry>();
        m_redoStack = std::stack<TxnEntry>();
        if (markClean) {
            m_versionCounter = 0;
            m_currentVersion = 0;
            m_savedVersion = 0;
        } else if (m_currentVersion != m_savedVersion) {
            // Once history is cleared, we can no longer undo back to the last
            // saved version, so keep the session marked dirty.
            m_savedVersion = std::numeric_limits<uint64_t>::max();
        }
    }

    void ProjectTxV2::markSaved() {
        m_savedVersion = m_currentVersion;
    }

    bool ProjectTxV2::isDirty() const {
        return m_currentVersion != m_savedVersion;
    }

    void ProjectTxV2::pushUndo(TxnEntry snapshot, bool assignVersion) {
        const auto now = std::chrono::steady_clock::now();
        if (assignVersion) {
            // Coalesce consecutive CompDef slider/drag edits sharing the same
            // mergeKey into one undo step within a short interactive window.
            if (!m_undoStack.empty() &&
                canCoalesceCompDefEdit(m_undoStack.top(), snapshot, now)) {
                auto &top = m_undoStack.top();
                top.simOps[0].afterDefJson =
                    std::move(snapshot.simOps[0].afterDefJson);
                top.afterVersion = ++m_versionCounter;
                top.committedAt = now;
                m_currentVersion = top.afterVersion;
                return;
            }
            snapshot.beforeVersion = m_currentVersion;
            snapshot.afterVersion = ++m_versionCounter;
            snapshot.committedAt = now;
            m_currentVersion = snapshot.afterVersion;
        }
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
