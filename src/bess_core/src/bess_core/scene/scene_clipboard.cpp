#include "bess_core/scene/scene_clipboard.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/components_scene.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/module_ops.h"
#include "common/logger.h"
#include "dig_module_def.h"
#include "simulation_engine.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <optional>
#include <utility>

namespace Bess::Core::Canvas {
    namespace {
        std::atomic<bool> g_sceneClipboardAlive{false};
        void collectWithDescendants(const ISceneState &state,
                                    const entt::registry &reg,
                                    const UUID &rootId,
                                    OrderedSet<UUID> &out) {
            if (rootId == UUID::null || out.contains(rootId)) {
                return;
            }
            const entt::entity ent = state.findEntity(rootId);
            if (ent == entt::null || !reg.valid(ent)) {
                return;
            }
            out.insert(rootId);
            if (const auto *children = reg.try_get<ECS::Comps::Children>(ent)) {
                for (const UUID &childId : children->children) {
                    collectWithDescendants(state, reg, childId, out);
                }
            }
            if (const auto *group = reg.try_get<ECS::Comps::GroupNode>(ent)) {
                for (const UUID &memberId : group->memberIds) {
                    const entt::entity memberEnt = state.findEntity(memberId);
                    if (memberEnt == entt::null || !reg.valid(memberEnt) ||
                        reg.all_of<ECS::Comps::ModuleBoundary>(memberEnt)) {
                        continue;
                    }
                    collectWithDescendants(state, reg, memberId, out);
                }
            }
        }

        void expandInternalConnections(const ISceneState &sceneState,
                                       const entt::registry &reg,
                                       OrderedSet<UUID> &copiedIds) {
            bool changed = true;
            while (changed) {
                changed = false;

                reg.view<ECS::Comps::Id, ECS::Comps::Connection>().each(
                    [&](entt::entity,
                        const ECS::Comps::Id &id,
                        const ECS::Comps::Connection &conn) {
                        if (copiedIds.contains(id.id) ||
                            !copiedIds.contains(conn.endPortId)) {
                            return;
                        }
                        if (copiedIds.contains(conn.startPortId)) {
                            copiedIds.insert(id.id);
                            changed = true;
                            return;
                        }
                        const entt::entity startEnt =
                            sceneState.findEntity(conn.startPortId);
                        if (startEnt != entt::null && reg.valid(startEnt)) {
                            if (const auto *joint =
                                    reg.try_get<ECS::Comps::ConnectionJoint>(
                                        startEnt);
                                joint &&
                                copiedIds.contains(joint->hostConnectionId)) {
                                copiedIds.insert(conn.startPortId);
                                copiedIds.insert(id.id);
                                changed = true;
                            }
                        }
                    });

                reg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>().each(
                    [&](entt::entity,
                        const ECS::Comps::Id &id,
                        const ECS::Comps::ConnectionJoint &joint) {
                        if (copiedIds.contains(id.id) ||
                            !copiedIds.contains(joint.hostConnectionId)) {
                            return;
                        }
                        for (const UUID &branchId : joint.branchConnections) {
                            if (copiedIds.contains(branchId)) {
                                copiedIds.insert(id.id);
                                changed = true;
                                break;
                            }
                        }
                    });
            }
        }

        UUID remapOrNull(const HashMap<UUID, UUID> &map, const UUID &orig) {
            if (orig == UUID::null) {
                return UUID::null;
            }
            if (const auto it = map.find(orig); it != map.end()) {
                return it->second;
            }
            return UUID::null;
        }

        template <typename TSet>
        void remapAndFilterSet(const HashMap<UUID, UUID> &map, TSet &set) {
            TSet remapped;
            for (const UUID &orig : set) {
                if (const auto it = map.find(orig); it != map.end()) {
                    remapped.insert(it->second);
                }
            }
            set = std::move(remapped);
        }

        void rollbackInnerSceneRecursive(ProjectSession &session,
                                         const UUID &sceneId,
                                         OrderedSet<UUID> &visited) {
            if (sceneId == UUID::null || visited.contains(sceneId)) {
                return;
            }
            visited.insert(sceneId);
            auto &driver = session.scenes();
            auto &sim = session.sim();
            if (const auto scn = driver.getSceneWithId(sceneId);
                scn && scn->getSceneState()) {
                const auto &reg = scn->getSceneState()->getRegistry();
                std::vector<UUID> nestedScenes;
                reg.view<ECS::Comps::Module>().each(
                    [&](const ECS::Comps::Module &mod) {
                        if (mod.innerSceneId != UUID::null) {
                            nestedScenes.push_back(mod.innerSceneId);
                        }
                    });
                for (const UUID &nestedId : nestedScenes) {
                    rollbackInnerSceneRecursive(session, nestedId, visited);
                }
                reg.view<ECS::Comps::SimEngineHandle>().each(
                    [&](const ECS::Comps::SimEngineHandle &handle) {
                        if (handle.simId != UUID::null) {
                            sim.deleteComponent(handle.simId);
                        }
                    });
            }
            driver.removeScene(sceneId, true);
        }
    } // namespace

    SceneClipboard::SceneClipboard(bool isSingleton)
        : m_isSingleton(isSingleton) {
        if (m_isSingleton) {
            g_sceneClipboardAlive.store(true, std::memory_order_release);
        }
    }

    SceneClipboard::~SceneClipboard() {
        if (m_isSingleton) {
            g_sceneClipboardAlive.store(false, std::memory_order_release);
        }
    }

    bool SceneClipboard::isAlive() noexcept {
        return g_sceneClipboardAlive.load(std::memory_order_acquire);
    }

    SceneClipboard &SceneClipboard::instance() {
        static SceneClipboard inst(true);
        return inst;
    }

    void SceneClipboard::clear() {
        m_entities.clear();
        m_simEdges.clear();
        m_anchorCenter = {0.f, 0.f};
        m_pasteCount = 0;
    }

    bool SceneClipboard::empty() const noexcept {
        return m_entities.empty();
    }

    size_t SceneClipboard::entityCount() const noexcept {
        return m_entities.size();
    }

    size_t SceneClipboard::copySelection(ProjectSession &session,
                                         const ISceneState &sceneState) {
        ECS::Comps::registerBuiltinComponents();

        const auto &reg = sceneState.getRegistry();
        OrderedSet<UUID> copiedIds;

        // Seed from selected top-level items (nodes, modules, probes, etc.).
        // Skip bare ports, wires, joints, and module boundary portals so paste
        // never produces disconnected orphans or duplicate module boundaries.
        reg.view<ECS::Comps::Selected, ECS::Comps::Id>().each(
            [&](entt::entity ent,
                const ECS::Comps::Selected &,
                const ECS::Comps::Id &id) {
                if (reg.any_of<ECS::Comps::Port,
                               ECS::Comps::Connection,
                               ECS::Comps::ConnectionJoint,
                               ECS::Comps::ModuleBoundary>(ent)) {
                    return;
                }
                collectWithDescendants(sceneState, reg, id.id, copiedIds);
            });

        if (copiedIds.empty()) {
            return 0;
        }

        // Pull in internal wires and nested joints whose endpoints stay inside
        // the copied subgraph.
        expandInternalConnections(sceneState, reg, copiedIds);

        return copyIds(session, sceneState, copiedIds);
    }

    size_t SceneClipboard::copyEntireScene(ProjectSession &session,
                                           const ISceneState &sceneState) {
        ECS::Comps::registerBuiltinComponents();
        const auto &reg = sceneState.getRegistry();
        OrderedSet<UUID> allIds;
        reg.view<ECS::Comps::Id>().each(
            [&](entt::entity, const ECS::Comps::Id &id) {
                if (id.id != UUID::null) {
                    allIds.insert(id.id);
                }
            });
        if (allIds.empty()) {
            clear();
            return 0;
        }
        return copyIds(session, sceneState, allIds);
    }

    size_t SceneClipboard::copyIds(ProjectSession &session,
                                   const ISceneState &sceneState,
                                   const OrderedSet<UUID> &copiedIds) {
        clear();

        const auto &reg = sceneState.getRegistry();
        OrderedSet<UUID> expandedIds;
        bool hadGroupExpansion = false;
        for (const UUID &entId : copiedIds) {
            const size_t before = expandedIds.size();
            collectWithDescendants(sceneState, reg, entId, expandedIds);
            const entt::entity ent = sceneState.findEntity(entId);
            if (ent != entt::null && reg.valid(ent) &&
                reg.all_of<ECS::Comps::GroupNode>(ent) &&
                expandedIds.size() > before + 1) {
                hadGroupExpansion = true;
            }
        }
        if (hadGroupExpansion) {
            expandInternalConnections(sceneState, reg, expandedIds);
        }

        const auto &metas = ECS::Comps::getAllComponentMetas();
        const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();
        auto &sim = session.sim();

        glm::vec2 minPos{std::numeric_limits<float>::max()};
        glm::vec2 maxPos{std::numeric_limits<float>::lowest()};
        bool hasBounds = false;

        m_entities.reserve(expandedIds.size());
        for (const UUID &entId : expandedIds) {
            const entt::entity ent = sceneState.findEntity(entId);
            if (ent == entt::null || !reg.valid(ent)) {
                continue;
            }

            CopiedEntity entry;
            entry.origId = entId;
            entry.isRoot = !reg.all_of<ECS::Comps::Parent>(ent);

            if (entry.isRoot) {
                if (const auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                    minPos.x = std::min(minPos.x, tf->position.x);
                    minPos.y = std::min(minPos.y, tf->position.y);
                    maxPos.x = std::max(maxPos.x, tf->position.x);
                    maxPos.y = std::max(maxPos.y, tf->position.y);
                    hasBounds = true;
                }
            }

            // Capture core.Id first so paste creates and indexes IDs up front.
            auto captureComp = [&](const ECS::Comps::ComponentMeta &meta) {
                if (!meta.serializable || !meta.persistToDisk || !meta.hasFn ||
                    !meta.writeBytesFn || !meta.hasFn(reg, ent)) {
                    return;
                }
                ComponentBlob blob;
                blob.typeId = meta.id;
                void *compPtr =
                    meta.getFn(const_cast<entt::registry &>(reg), ent);
                meta.writeBytesFn(blob.bytes, compPtr);
                entry.components.push_back(std::move(blob));
            };

            if (const auto *idMeta = ECS::Comps::getMetaByTId(idTid)) {
                captureComp(*idMeta);
            }
            for (const auto &meta : metas) {
                if (meta.id == idTid) {
                    continue;
                }
                captureComp(meta);
            }

            if (const auto *handle =
                    reg.try_get<ECS::Comps::SimEngineHandle>(ent);
                handle && handle->simId != UUID::null) {
                entry.origSimId = handle->simId;
                const auto liveDef = sim.getComponentDefinition(handle->simId);
                const auto &effectiveDef = liveDef ? liveDef : handle->def;
                if (effectiveDef) {
                    if (const auto modDef = std::dynamic_pointer_cast<
                            ::Bess::SimEngine::ModuleDefinition>(
                            effectiveDef)) {
                        entry.compDef = modDef->shallowClone();
                    } else {
                        entry.compDef = effectiveDef->clone();
                    }

                    if (effectiveDef->getBehaviorType() ==
                        ::Bess::SimEngine::ComponentBehaviorType::input) {
                        const auto outDesc =
                            effectiveDef->getOutputPortDescriptor();
                        const size_t count = outDesc.portCount();
                        entry.inputPortStates.reserve(count);
                        for (size_t idx = 0; idx < count; ++idx) {
                            const int portIdx = static_cast<int>(idx);
                            const ::Bess::SimEngine::PortRef ref{
                                .componentId = handle->simId,
                                .direction =
                                    ::Bess::SimEngine::PortDirection::output,
                                .signalKind = outDesc.signalKindAt(portIdx),
                                .index = portIdx,
                            };
                            entry.inputPortStates.emplace_back(
                                portIdx, sim.getPortState(ref));
                        }
                    }

                    const auto inDesc = effectiveDef->getInputPortDescriptor();
                    for (size_t idx = 0; idx < inDesc.portCount(); ++idx) {
                        const int portIdx = static_cast<int>(idx);
                        const auto kind = inDesc.signalKindAt(portIdx);
                        if (kind != ::Bess::SimEngine::SignalKind::scalar &&
                            kind != ::Bess::SimEngine::SignalKind::string) {
                            continue;
                        }
                        const ::Bess::SimEngine::PortRef ref{
                            .componentId = handle->simId,
                            .direction =
                                ::Bess::SimEngine::PortDirection::input,
                            .signalKind = kind,
                            .index = portIdx,
                        };
                        entry.nodeInputPortStates.emplace_back(
                            portIdx, sim.getPortState(ref));
                    }
                }
            }

            // Recursively snapshot the module's inner scene so pasted modules
            // remain self-contained even if the original is later deleted.
            if (const auto *modComp = reg.try_get<ECS::Comps::Module>(ent);
                modComp && modComp->innerSceneId != UUID::null) {
                if (const auto innerScene =
                        session.scenes().getSceneWithId(modComp->innerSceneId);
                    innerScene && innerScene->getSceneState()) {
                    entry.innerModuleClip = std::make_unique<SceneClipboard>();
                    entry.innerModuleClip->copyEntireScene(
                        session, *innerScene->getSceneState());
                    entry.origModuleInputEntityId = modComp->inputEntityId;
                    entry.origModuleOutputEntityId = modComp->outputEntityId;
                }
            }

            if (const auto *conn = reg.try_get<ECS::Comps::Connection>(ent)) {
                const UUID srcPortId = conn->sourcePortId != UUID::null
                                           ? conn->sourcePortId
                                           : conn->startPortId;
                const entt::entity srcEnt = sceneState.findEntity(srcPortId);
                const entt::entity dstEnt =
                    sceneState.findEntity(conn->endPortId);
                const auto *srcPort =
                    (srcEnt != entt::null && reg.valid(srcEnt))
                        ? reg.try_get<ECS::Comps::Port>(srcEnt)
                        : nullptr;
                const auto *dstPort =
                    (dstEnt != entt::null && reg.valid(dstEnt))
                        ? reg.try_get<ECS::Comps::Port>(dstEnt)
                        : nullptr;
                if (srcPort && dstPort && !srcPort->isResizeTrigger &&
                    !dstPort->isResizeTrigger) {
                    const CopiedSimEdge edge{
                        .origSrcSimId = srcPort->simId,
                        .srcIdx = srcPort->idx,
                        .srcKind = srcPort->kind,
                        .origDstSimId = dstPort->simId,
                        .dstIdx = dstPort->idx,
                        .dstKind = dstPort->kind,
                    };
                    if (std::ranges::find(m_simEdges, edge) ==
                        m_simEdges.end()) {
                        m_simEdges.push_back(edge);
                    }
                }
            }

            m_entities.push_back(std::move(entry));
        }

        if (hasBounds) {
            m_anchorCenter = (minPos + maxPos) * 0.5f;
        }
        m_pasteCount = 0;
        return m_entities.size();
    }

    std::vector<UUID>
    SceneClipboard::paste(ProjectSession &session,
                          const UUID &sceneId,
                          ISceneState &sceneState,
                          std::optional<glm::vec2> targetPos) {
        return pasteInternal(session,
                             sceneId,
                             sceneState,
                             true,
                             targetPos,
                             true,
                             UUID::null,
                             UUID::null,
                             nullptr);
    }

    std::vector<UUID>
    SceneClipboard::pasteInternal(ProjectSession &session,
                                  const UUID &sceneId,
                                  ISceneState &sceneState,
                                  bool applyOffset,
                                  std::optional<glm::vec2> targetPos,
                                  bool selectPasted,
                                  const UUID &boundaryOwnerSceneOverride,
                                  const UUID &boundaryOwnerModuleOverride,
                                  HashMap<UUID, UUID> *outEntityIdMap) {
        if (m_entities.empty()) {
            return {};
        }

        ECS::Comps::registerBuiltinComponents();
        auto &reg = sceneState.getRegistry();
        auto &sim = session.sim();

        glm::vec2 delta{0.f, 0.f};
        if (applyOffset) {
            if (targetPos.has_value()) {
                delta = *targetPos - m_anchorCenter;
            } else {
                ++m_pasteCount;
                delta =
                    glm::vec2(28.f, 28.f) * static_cast<float>(m_pasteCount);
            }
        }

        HashMap<UUID, UUID> entityIdMap;
        HashMap<UUID, UUID> simIdMap;
        entityIdMap.reserve(m_entities.size());

        for (const auto &entry : m_entities) {
            entityIdMap[entry.origId] = UUID{};
            if (entry.origSimId != UUID::null &&
                !simIdMap.contains(entry.origSimId)) {
                simIdMap[entry.origSimId] = UUID{};
            }
        }

        auto txn = session.hasSubSystem<ProjectTx>()
                       ? session.getSubSystem<ProjectTx>()
                       : nullptr;
        std::optional<ProjectTx::ScopedTxn> txnScope;
        if (txn) {
            txnScope.emplace(txn->beginScope(sceneId));
        }
        TxnContext *txnCtx = txnScope ? &txnScope->ctx() : nullptr;

        struct PastedModuleInfo {
            UUID innerSceneId = UUID::null;
            UUID inputEntityId = UUID::null;
            UUID outputEntityId = UUID::null;
        };
        HashMap<UUID, PastedModuleInfo> pastedModules;

        // Add simulation components first (recursively cloning inner module
        // scenes before creating outer ModuleDefinitions) so we can bail out
        // cleanly if a driver refuses any component.
        std::vector<UUID> createdSimIds;
        std::vector<UUID> createdInnerScenes;
        auto rollbackCreated = [&]() {
            for (const UUID &simId : createdSimIds) {
                sim.deleteComponent(simId);
            }
            OrderedSet<UUID> visitedRollback;
            for (const UUID &innerId : createdInnerScenes) {
                rollbackInnerSceneRecursive(session, innerId, visitedRollback);
            }
            if (txnScope) {
                txnScope->cancel();
            }
        };

        for (const auto &entry : m_entities) {
            if (entry.origSimId == UUID::null || !entry.compDef) {
                continue;
            }
            const UUID newEntId = entityIdMap.at(entry.origId);
            const UUID newSimId = simIdMap.at(entry.origSimId);

            if (const auto modDef = std::dynamic_pointer_cast<
                    ::Bess::SimEngine::ModuleDefinition>(entry.compDef)) {
                if (!entry.innerModuleClip) {
                    rollbackCreated();
                    return {};
                }
                auto innerScene = std::make_shared<ComponentsScene>();
                innerScene->init();
                innerScene->setParentSceneId(sceneId);
                innerScene->setModuleEntityId(newEntId);
                const UUID innerSceneId = innerScene->getSceneId();
                session.scenes().registerScene(innerScene);
                createdInnerScenes.push_back(innerSceneId);

                if (txnCtx && txnCtx->started) {
                    txnCtx->recordSceneOp(SceneTxnOp{
                        .type = SceneOpType::registerScene,
                        .sceneId = innerSceneId,
                        .scene = innerScene,
                    });
                }

                HashMap<UUID, UUID> innerEntityMap;
                entry.innerModuleClip->pasteInternal(
                    session,
                    innerSceneId,
                    *innerScene->getSceneState(),
                    false,
                    std::nullopt,
                    false,
                    sceneId,
                    newEntId,
                    &innerEntityMap);
                if (!entry.innerModuleClip->empty() && innerEntityMap.empty()) {
                    rollbackCreated();
                    return {};
                }

                const UUID newInpEntId =
                    remapOrNull(innerEntityMap, entry.origModuleInputEntityId);
                const UUID newOutEntId =
                    remapOrNull(innerEntityMap, entry.origModuleOutputEntityId);

                auto &innerState = *innerScene->getSceneState();
                auto &innerReg = innerState.getRegistry();
                const entt::entity newInpEnt =
                    innerState.findEntity(newInpEntId);
                const entt::entity newOutEnt =
                    innerState.findEntity(newOutEntId);
                const UUID newInpSimId =
                    (newInpEnt != entt::null && innerReg.valid(newInpEnt) &&
                     innerReg.all_of<ECS::Comps::SimEngineHandle>(newInpEnt))
                        ? innerReg.get<ECS::Comps::SimEngineHandle>(newInpEnt)
                              .simId
                        : UUID::null;
                const UUID newOutSimId =
                    (newOutEnt != entt::null && innerReg.valid(newOutEnt) &&
                     innerReg.all_of<ECS::Comps::SimEngineHandle>(newOutEnt))
                        ? innerReg.get<ECS::Comps::SimEngineHandle>(newOutEnt)
                              .simId
                        : UUID::null;

                auto clonedModDef = modDef->shallowClone();
                clonedModDef->setEngine(&sim);
                clonedModDef->setInputId(newInpSimId);
                clonedModDef->setOutputId(newOutSimId);

                if (!sim.addComponentWithId(newSimId, clonedModDef, false)) {
                    BESS_WARN("SceneClipboard::paste failed to add cloned "
                              "module '{}'",
                              clonedModDef->getName());
                    rollbackCreated();
                    return {};
                }
                createdSimIds.push_back(newSimId);

                if (txnCtx && txnCtx->started) {
                    txnCtx->recordSimOp(SimTxnOp{
                        .type = SimOpType::addComp,
                        .compId = newSimId,
                        .def = clonedModDef->shallowClone(),
                    });
                }

                pastedModules[newEntId] = PastedModuleInfo{
                    .innerSceneId = innerSceneId,
                    .inputEntityId = newInpEntId,
                    .outputEntityId = newOutEntId,
                };
                continue;
            }

            auto clonedDef = entry.compDef->clone();
            if (!sim.addComponentWithId(newSimId, clonedDef)) {
                BESS_WARN("SceneClipboard::paste failed to add cloned sim "
                          "component '{}'",
                          entry.compDef->getName());
                rollbackCreated();
                return {};
            }
            createdSimIds.push_back(newSimId);

            if (txnCtx && txnCtx->started) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = newSimId,
                    .def = clonedDef->clone(),
                    .initialOutputStates = entry.inputPortStates,
                    .initialInputStates = entry.nodeInputPortStates,
                });
            }

            for (const auto &[portIdx, state] : entry.inputPortStates) {
                sim.setOutputPortState(newSimId, portIdx, state);
            }
            for (const auto &[portIdx, state] : entry.nodeInputPortStates) {
                sim.setInputPortState(newSimId, portIdx, state);
            }
        }

        // Create entities with fresh UUIDs and unpack raw component bytes.
        const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();
        std::vector<std::pair<UUID, entt::entity>> createdEntities;
        createdEntities.reserve(m_entities.size());
        std::vector<UUID> pastedRootIds;

        for (const auto &entry : m_entities) {
            const UUID newId = entityIdMap.at(entry.origId);
            const entt::entity ent = reg.create();

            for (const auto &blob : entry.components) {
                void *valPtr = ECS::Comps::addCompByTId(blob.typeId, reg, ent);
                if (!valPtr) {
                    continue;
                }
                Utils::Buffer readBuf;
                readBuf.assign(blob.bytes.bytes(), blob.bytes.size());
                ECS::Comps::readBytesByTid(blob.typeId, readBuf, valPtr);
                if (blob.typeId == idTid) {
                    reg.get<ECS::Comps::Id>(ent).id = newId;
                    sceneState.reindexEntity(ent);
                }
            }

            if (!reg.all_of<ECS::Comps::Id>(ent)) {
                reg.emplace<ECS::Comps::Id>(ent, newId);
                sceneState.reindexEntity(ent);
            }

            createdEntities.emplace_back(newId, ent);
            if (entry.isRoot) {
                pastedRootIds.push_back(newId);
            }
        }

        // Remap internal UUID/sim links, offset pasted roots, update module
        // links, and drop external links outside the copied subgraph.
        for (const auto &[newId, ent] : createdEntities) {
            if (auto *parent = reg.try_get<ECS::Comps::Parent>(ent)) {
                parent->parentId = remapOrNull(entityIdMap, parent->parentId);
                parent->entId = sceneState.findEntity(parent->parentId);
            } else if (auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                tf->position.x += delta.x;
                tf->position.y += delta.y;
            }

            if (auto *children = reg.try_get<ECS::Comps::Children>(ent)) {
                remapAndFilterSet(entityIdMap, children->children);
            }

            if (auto *port = reg.try_get<ECS::Comps::Port>(ent)) {
                port->simId = remapOrNull(simIdMap, port->simId);
                if (!port->isResizeTrigger) {
                    (void)reg.get_or_emplace<ECS::Comps::PortStateCache>(ent);
                }
            }

            if (auto *pc = reg.try_get<ECS::Comps::PortConnections>(ent)) {
                remapAndFilterSet(entityIdMap, pc->connections);
            }

            if (auto *conn = reg.try_get<ECS::Comps::Connection>(ent)) {
                conn->startPortId = remapOrNull(entityIdMap, conn->startPortId);
                conn->endPortId = remapOrNull(entityIdMap, conn->endPortId);
                conn->sourcePortId =
                    remapOrNull(entityIdMap, conn->sourcePortId);
                remapAndFilterSet(entityIdMap, conn->joints);
                auto &cache =
                    reg.get_or_emplace<ECS::Comps::ConnectionRouteCache>(ent);
                cache.valid = false;
            }

            if (auto *joint = reg.try_get<ECS::Comps::ConnectionJoint>(ent)) {
                joint->hostConnectionId =
                    remapOrNull(entityIdMap, joint->hostConnectionId);
                joint->sourcePortId =
                    remapOrNull(entityIdMap, joint->sourcePortId);
                remapAndFilterSet(entityIdMap, joint->branchConnections);
            }

            if (auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                handle->simId = remapOrNull(simIdMap, handle->simId);
                handle->netId = UUID::null;
                handle->def = handle->simId != UUID::null
                                  ? sim.getComponentDefinition(handle->simId)
                                  : nullptr;
            }

            if (auto *modComp = reg.try_get<ECS::Comps::Module>(ent)) {
                if (const auto it = pastedModules.find(newId);
                    it != pastedModules.end()) {
                    modComp->innerSceneId = it->second.innerSceneId;
                    modComp->inputEntityId = it->second.inputEntityId;
                    modComp->outputEntityId = it->second.outputEntityId;
                }
            }

            if (auto *bnd = reg.try_get<ECS::Comps::ModuleBoundary>(ent)) {
                if (boundaryOwnerSceneOverride != UUID::null) {
                    bnd->ownerSceneId = boundaryOwnerSceneOverride;
                }
                if (boundaryOwnerModuleOverride != UUID::null) {
                    bnd->ownerModuleId = boundaryOwnerModuleOverride;
                }
            }

            if (auto *probe = reg.try_get<ECS::Comps::PortProbe>(ent)) {
                probe->probedPortId =
                    remapOrNull(entityIdMap, probe->probedPortId);
                (void)reg.get_or_emplace<ECS::Comps::PortProbeHistory>(ent);
            }

            if (auto *mon = reg.try_get<ECS::Comps::MonitorNode>(ent)) {
                remapAndFilterSet(entityIdMap, mon->probedPortIds);
                remapAndFilterSet(entityIdMap, mon->hiddenPortIds);
                (void)reg.get_or_emplace<ECS::Comps::MonitorTraceCache>(ent);
            }

            if (auto *group = reg.try_get<ECS::Comps::GroupNode>(ent)) {
                remapAndFilterSet(entityIdMap, group->memberIds);
            }
        }

        // Snapshot final post-remap components for undo (core.Id first so
        // reverse playback deletes entities cleanly).
        if (txnCtx && txnCtx->started) {
            const auto &metas = ECS::Comps::getAllComponentMetas();
            for (const auto &[newId, ent] : createdEntities) {
                auto recordMeta = [&](const ECS::Comps::ComponentMeta &meta) {
                    if (!meta.serializable || !meta.persistToDisk ||
                        !meta.hasFn || !meta.hasFn(reg, ent)) {
                        return;
                    }
                    TxnChange ch;
                    ch.changeType = ChangeType::create;
                    ch.typeId = meta.id;
                    ch.entityId = newId;
                    ch.valPtr = meta.getFn(reg, ent);
                    txnCtx->submitChange(ch);
                };

                if (const auto *idMeta = ECS::Comps::getMetaByTId(idTid)) {
                    recordMeta(*idMeta);
                }
                for (const auto &meta : metas) {
                    if (meta.id == idTid) {
                        continue;
                    }
                    recordMeta(meta);
                }
            }
        }

        for (const auto &edge : m_simEdges) {
            const UUID newSrcSimId = remapOrNull(simIdMap, edge.origSrcSimId);
            const UUID newDstSimId = remapOrNull(simIdMap, edge.origDstSimId);
            if (newSrcSimId == UUID::null || newDstSimId == UUID::null) {
                continue;
            }
            const ::Bess::SimEngine::PortRef srcRef{
                .componentId = newSrcSimId,
                .direction = ::Bess::SimEngine::PortDirection::output,
                .signalKind = edge.srcKind,
                .index = edge.srcIdx,
            };
            const ::Bess::SimEngine::PortRef dstRef{
                .componentId = newDstSimId,
                .direction = ::Bess::SimEngine::PortDirection::input,
                .signalKind = edge.dstKind,
                .index = edge.dstIdx,
            };
            if (sim.connectPorts(srcRef, dstRef, false) && txnCtx &&
                txnCtx->started) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::connectPorts,
                    .src = srcRef,
                    .dst = dstRef,
                });
            }
        }

        for (const auto &[modEntId, _] : pastedModules) {
            Modules::bindModuleCallbacks(
                session.scenes(), sim, sceneId, modEntId);
        }

        if (txnScope) {
            txnScope->commit();
        }

        if (selectPasted) {
            reg.clear<ECS::Comps::Selected>();
            for (const UUID &rootId : pastedRootIds) {
                const entt::entity ent = sceneState.findEntity(rootId);
                if (ent != entt::null && reg.valid(ent)) {
                    reg.emplace_or_replace<ECS::Comps::Selected>(ent);
                }
            }
        }

        if (outEntityIdMap) {
            *outEntityIdMap = std::move(entityIdMap);
        }
        return pastedRootIds;
    }
} // namespace Bess::Core::Canvas
