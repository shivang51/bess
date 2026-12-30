#include "bess_core/scene/module_ops.h"
#include "bess_core/scene/components_scene.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/scene_state/components/styles/comp_style.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/slot_ops.h"
#include "common/logger.h"
#include "dig_module_def.h"
#include "dig_sim_driver.h"
#include "simulation_engine.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::Modules {
    namespace {
        using ::Bess::SimEngine::ComponentBehaviorType;
        using ::Bess::SimEngine::ModuleDefinition;
        using ::Bess::SimEngine::PortDirection;
        using ::Bess::SimEngine::PortRef;
        using ::Bess::SimEngine::PortState;
        using ::Bess::SimEngine::SignalKind;
        using ::Bess::SimEngine::SimulationEngine;
        using ::Bess::SimEngine::Drivers::CompDef;
        using ::Bess::SimEngine::Drivers::Digital::DigSimComp;

        std::shared_ptr<CompDef>
        snapshotDefSafe(const std::shared_ptr<CompDef> &def) {
            if (!def) {
                return nullptr;
            }
            if (const auto modDef =
                    std::dynamic_pointer_cast<ModuleDefinition>(def)) {
                return modDef->shallowClone();
            }
            return def->clone();
        }

        std::vector<std::pair<int, PortState>>
        captureInputPortStates(SimulationEngine &sim,
                               const UUID &simId,
                               const std::shared_ptr<CompDef> &def) {
            std::vector<std::pair<int, PortState>> states;
            if (!def ||
                def->getBehaviorType() != ComponentBehaviorType::input) {
                return states;
            }
            const auto outDesc = def->getOutputPortDescriptor();
            const size_t count = outDesc.portCount();
            states.reserve(count);
            for (size_t idx = 0; idx < count; ++idx) {
                const int portIdx = static_cast<int>(idx);
                const PortRef ref{
                    .componentId = simId,
                    .direction = PortDirection::output,
                    .signalKind = outDesc.signalKindAt(portIdx),
                    .index = portIdx,
                };
                states.emplace_back(portIdx, sim.getPortState(ref));
            }
            return states;
        }

        std::vector<std::pair<int, PortState>>
        captureNodeInputPortStates(SimulationEngine &sim,
                                   const UUID &simId,
                                   const std::shared_ptr<CompDef> &def) {
            std::vector<std::pair<int, PortState>> states;
            if (!def) {
                return states;
            }
            const auto inDesc = def->getInputPortDescriptor();
            const size_t count = inDesc.portCount();
            for (size_t idx = 0; idx < count; ++idx) {
                const int portIdx = static_cast<int>(idx);
                const auto kind = inDesc.signalKindAt(portIdx);
                if (kind != SignalKind::scalar && kind != SignalKind::string) {
                    continue;
                }
                const PortRef ref{
                    .componentId = simId,
                    .direction = PortDirection::input,
                    .signalKind = kind,
                    .index = portIdx,
                };
                states.emplace_back(portIdx, sim.getPortState(ref));
            }
            return states;
        }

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
        }

        struct ComponentBlob {
            uint32_t typeId = 0;
            Utils::Buffer bytes;
        };

        struct MovedEntitySnap {
            UUID id = UUID::null;
            bool isRoot = true;
            std::vector<ComponentBlob> components;
        };

        // Spawns a SimEngine-backed node and all its ports/resize triggers
        // inside `targetSceneId`, recording undoable create changes when a
        // transaction is active.
        UUID spawnSimNodeEntity(
            ProjectSession &session,
            const UUID &targetSceneId,
            ISceneState &state,
            const UUID &forcedEntityId,
            const UUID &simId,
            const std::shared_ptr<CompDef> &def,
            const std::string &labelText,
            const glm::vec3 &pos,
            const std::optional<ECS::Comps::Module> &moduleComp,
            const std::optional<ECS::Comps::ModuleBoundary> &boundaryComp,
            bool recordTxn) {
            auto &reg = state.getRegistry();
            auto txn = (recordTxn && session.hasSubSystem<ProjectTx>())
                           ? session.getSubSystem<ProjectTx>()
                           : nullptr;
            std::optional<ProjectTx::ScopedTxn> scope;
            if (txn) {
                scope.emplace(txn->beginScope(targetSceneId));
            }
            TxnContext *txnCtx = scope ? &scope->ctx() : nullptr;

            const auto liveDef = session.sim().getComponentDefinition(simId);
            const auto &effectiveDef = liveDef ? liveDef : def;
            const auto inpDesc = effectiveDef->getInputPortDescriptor();
            const auto outDesc = effectiveDef->getOutputPortDescriptor();

            const entt::entity nodeEnt = reg.create();
            const UUID nodeId =
                forcedEntityId != UUID::null ? forcedEntityId : UUID{};

            auto &idComp = reg.emplace<ECS::Comps::Id>(nodeEnt, nodeId);
            auto &childrenComp = reg.emplace<ECS::Comps::Children>(nodeEnt);
            auto &dragComp = reg.emplace<ECS::Comps::Dragable>(nodeEnt);

            const size_t maxVisualRows =
                std::max(Slots::countVisualRows(inpDesc),
                         Slots::countVisualRows(outDesc));
            const float nodeH = Slots::computeNodeHeightForRows(maxVisualRows);
            auto &tfComp = reg.emplace<ECS::Comps::Transform>(
                nodeEnt, glm::vec2(120.f, nodeH), pos, 0.f);
            auto &labelComp = reg.emplace<ECS::Comps::Label>(
                nodeEnt,
                labelText.empty() ? effectiveDef->getName() : labelText);
            auto &handleComp =
                reg.emplace<ECS::Comps::SimEngineHandle>(nodeEnt);
            handleComp.simId = simId;
            handleComp.def = effectiveDef;

            ECS::Comps::Module *modPtr = nullptr;
            if (moduleComp.has_value()) {
                modPtr = &reg.emplace<ECS::Comps::Module>(nodeEnt, *moduleComp);
            }
            ECS::Comps::ModuleBoundary *bndPtr = nullptr;
            if (boundaryComp.has_value()) {
                bndPtr = &reg.emplace<ECS::Comps::ModuleBoundary>(
                    nodeEnt, *boundaryComp);
            }

            auto recordCreate = [&]<typename TComp>(const UUID &entId,
                                                    TComp &comp) {
                if (!txnCtx || !txnCtx->started) {
                    return;
                }
                auto ch = txnCtx->initChange<TComp>(entId, ChangeType::create);
                ch.valPtr = &comp;
                txnCtx->submitChange(ch);
            };

            auto spawnPort = [&](PortDirection dir,
                                 SignalKind kind,
                                 int idx,
                                 const std::string &portName,
                                 bool isTrigger) {
                const entt::entity portEnt = reg.create();
                auto &pId = reg.emplace<ECS::Comps::Id>(portEnt);
                auto &pLbl = reg.emplace<ECS::Comps::Label>(portEnt, portName);
                auto &pTf = reg.emplace<ECS::Comps::Transform>(
                    portEnt,
                    glm::vec2(4.f, 4.f),
                    glm::vec3(0.f, 0.f, 0.001f),
                    0.f);
                auto &pPar =
                    reg.emplace<ECS::Comps::Parent>(portEnt, nodeId, nodeEnt);
                auto &pPort = reg.emplace<ECS::Comps::Port>(
                    portEnt, dir, kind, simId, idx, isTrigger);
                ECS::Comps::PortConnections *pConns = nullptr;
                if (!isTrigger) {
                    pConns = &reg.emplace<ECS::Comps::PortConnections>(portEnt);
                    (void)reg.get_or_emplace<ECS::Comps::PortStateCache>(
                        portEnt);
                }

                childrenComp.children.insert(pId.id);

                recordCreate(pId.id, pId);
                recordCreate(pId.id, pLbl);
                recordCreate(pId.id, pTf);
                recordCreate(pId.id, pPar);
                recordCreate(pId.id, pPort);
                if (pConns) {
                    recordCreate(pId.id, *pConns);
                }
            };

            // Record parent Id before child ports so reverse Undo removes
            // children and parent cleanly.
            recordCreate(nodeId, idComp);
            recordCreate(nodeId, dragComp);
            recordCreate(nodeId, tfComp);
            recordCreate(nodeId, labelComp);
            recordCreate(nodeId, handleComp);
            if (modPtr) {
                recordCreate(nodeId, *modPtr);
            }
            if (bndPtr) {
                recordCreate(nodeId, *bndPtr);
            }

            for (size_t i = 0; i < inpDesc.portCount(); ++i) {
                spawnPort(PortDirection::input,
                          inpDesc.signalKindAt(i),
                          static_cast<int>(i),
                          inpDesc.nameAt(i),
                          false);
            }
            if (inpDesc.isResizeable &&
                inpDesc.resizePortSpec().signalKind != SignalKind::none) {
                spawnPort(PortDirection::input,
                          inpDesc.resizePortSpec().signalKind,
                          -1,
                          "",
                          true);
            }

            for (size_t i = 0; i < outDesc.portCount(); ++i) {
                spawnPort(PortDirection::output,
                          outDesc.signalKindAt(i),
                          static_cast<int>(i),
                          outDesc.nameAt(i),
                          false);
            }
            if (outDesc.isResizeable &&
                outDesc.resizePortSpec().signalKind != SignalKind::none) {
                spawnPort(PortDirection::output,
                          outDesc.resizePortSpec().signalKind,
                          -1,
                          "",
                          true);
            }

            recordCreate(nodeId, childrenComp);
            Slots::relayoutNodePorts(state, reg, nodeEnt, txnCtx, 0.f, false);

            if (scope) {
                scope->commit();
            }
            return nodeId;
        }

        UUID spawnOuterPortEntity(entt::registry &reg,
                                  const UUID &parentId,
                                  entt::entity parentEnt,
                                  const UUID &simId,
                                  PortDirection dir,
                                  SignalKind kind,
                                  int idx,
                                  const std::string &name,
                                  TxnContext *txnCtx) {
            const entt::entity portEnt = reg.create();
            auto &idComp = reg.emplace<ECS::Comps::Id>(portEnt);
            const UUID portId = idComp.id;
            auto &lblComp = reg.emplace<ECS::Comps::Label>(portEnt, name);
            auto &tfComp = reg.emplace<ECS::Comps::Transform>(
                portEnt, glm::vec2(4.f, 4.f), glm::vec3(0.f, 0.f, 0.001f), 0.f);
            auto &parentComp =
                reg.emplace<ECS::Comps::Parent>(portEnt, parentId, parentEnt);
            auto &portComp = reg.emplace<ECS::Comps::Port>(
                portEnt, dir, kind, simId, idx, false);
            auto &connsComp = reg.emplace<ECS::Comps::PortConnections>(portEnt);
            (void)reg.get_or_emplace<ECS::Comps::PortStateCache>(portEnt);

            if (txnCtx && txnCtx->started) {
                auto recordCreate = [&]<typename TComp>(TComp &comp) {
                    auto ch =
                        txnCtx->initChange<TComp>(portId, ChangeType::create);
                    ch.valPtr = &comp;
                    txnCtx->submitChange(ch);
                };
                recordCreate(idComp);
                recordCreate(lblComp);
                recordCreate(tfComp);
                recordCreate(parentComp);
                recordCreate(portComp);
                recordCreate(connsComp);
            }

            return portId;
        }

        struct EdgeKey {
            UUID srcSim;
            int srcIdx;
            UUID dstSim;
            int dstIdx;

            bool operator==(const EdgeKey &other) const = default;
        };

        // Recursively tears down inner module scenes deepest-first so nested
        // modules unregister cleanly and restore in exact reverse order on
        // Undo.
        void teardownModuleRecursive(ProjectSession &session,
                                     const UUID &ownerSceneId,
                                     const UUID &modEntityId,
                                     OrderedSet<UUID> &visitedScenes,
                                     TxnContext &txnCtx) {
            auto &driver = session.scenes();
            auto &sim = session.sim();

            const auto ownerScene = driver.getSceneWithId(ownerSceneId);
            if (!ownerScene || !ownerScene->getSceneState()) {
                return;
            }
            auto &ownerState = *ownerScene->getSceneState();
            auto &ownerReg = ownerState.getRegistry();
            const entt::entity modEnt = ownerState.findEntity(modEntityId);
            if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
                return;
            }
            const auto *modComp = ownerReg.try_get<ECS::Comps::Module>(modEnt);
            if (!modComp || modComp->innerSceneId == UUID::null ||
                visitedScenes.contains(modComp->innerSceneId)) {
                return;
            }
            visitedScenes.insert(modComp->innerSceneId);

            if (const auto *modHandle =
                    ownerReg.try_get<ECS::Comps::SimEngineHandle>(modEnt);
                modHandle && modHandle->simId != UUID::null) {
                if (const auto modDef =
                        std::dynamic_pointer_cast<ModuleDefinition>(
                            sim.getComponentDefinition(modHandle->simId))) {
                    unbindModuleCallbacks(
                        sim, modEntityId, modDef->getOutputId());
                }
            }

            const auto innerScene =
                driver.getSceneWithId(modComp->innerSceneId);
            if (!innerScene || !innerScene->getSceneState()) {
                return;
            }
            auto &innerState = *innerScene->getSceneState();
            auto &innerReg = innerState.getRegistry();

            // Tear down nested sub-modules first.
            std::vector<UUID> nestedModuleIds;
            innerReg.view<ECS::Comps::Module, ECS::Comps::Id>().each(
                [&](entt::entity,
                    const ECS::Comps::Module &,
                    const ECS::Comps::Id &id) {
                    nestedModuleIds.push_back(id.id);
                });
            for (const UUID &nestedId : nestedModuleIds) {
                teardownModuleRecursive(session,
                                        modComp->innerSceneId,
                                        nestedId,
                                        visitedScenes,
                                        txnCtx);
            }

            // Record all inner sim edges and sim components for Undo.
            OrderedSet<UUID> innerSimIds;
            innerReg.view<ECS::Comps::SimEngineHandle>().each(
                [&](const ECS::Comps::SimEngineHandle &handle) {
                    if (handle.simId != UUID::null) {
                        innerSimIds.insert(handle.simId);
                    }
                });

            std::vector<EdgeKey> recordedEdges;
            auto hasRecordedEdge = [&](const EdgeKey &key) {
                return std::ranges::find(recordedEdges, key) !=
                       recordedEdges.end();
            };

            for (const UUID &simId : innerSimIds) {
                const auto def = sim.getComponentDefinition(simId);
                if (!def) {
                    continue;
                }
                const auto bundle = sim.getConnections(simId);
                const auto &inConns = bundle.inputs;
                const auto &outConns = bundle.outputs;
                const auto inDesc = def->getInputPortDescriptor();
                const auto outDesc = def->getOutputPortDescriptor();

                for (size_t inIdx = 0; inIdx < inConns.size(); ++inIdx) {
                    for (const auto &[otherId, otherOutIdx] : inConns[inIdx]) {
                        const auto otherDef =
                            sim.getComponentDefinition(otherId);
                        if (!otherDef) {
                            continue;
                        }
                        const EdgeKey key{otherId,
                                          otherOutIdx,
                                          simId,
                                          static_cast<int>(inIdx)};
                        if (hasRecordedEdge(key)) {
                            continue;
                        }
                        recordedEdges.push_back(key);
                        txnCtx.recordSimOp(SimTxnOp{
                            .type = SimOpType::deleteConnection,
                            .src =
                                {
                                    .componentId = otherId,
                                    .direction = PortDirection::output,
                                    .signalKind =
                                        otherDef->getOutputPortDescriptor()
                                            .signalKindAt(otherOutIdx),
                                    .index = otherOutIdx,
                                },
                            .dst =
                                {
                                    .componentId = simId,
                                    .direction = PortDirection::input,
                                    .signalKind = inDesc.signalKindAt(
                                        static_cast<int>(inIdx)),
                                    .index = static_cast<int>(inIdx),
                                },
                        });
                    }
                }

                for (size_t outIdx = 0; outIdx < outConns.size(); ++outIdx) {
                    for (const auto &[otherId, otherInIdx] : outConns[outIdx]) {
                        const auto otherDef =
                            sim.getComponentDefinition(otherId);
                        if (!otherDef) {
                            continue;
                        }
                        const EdgeKey key{simId,
                                          static_cast<int>(outIdx),
                                          otherId,
                                          otherInIdx};
                        if (hasRecordedEdge(key)) {
                            continue;
                        }
                        recordedEdges.push_back(key);
                        txnCtx.recordSimOp(SimTxnOp{
                            .type = SimOpType::deleteConnection,
                            .src =
                                {
                                    .componentId = simId,
                                    .direction = PortDirection::output,
                                    .signalKind = outDesc.signalKindAt(
                                        static_cast<int>(outIdx)),
                                    .index = static_cast<int>(outIdx),
                                },
                            .dst =
                                {
                                    .componentId = otherId,
                                    .direction = PortDirection::input,
                                    .signalKind =
                                        otherDef->getInputPortDescriptor()
                                            .signalKindAt(otherInIdx),
                                    .index = otherInIdx,
                                },
                        });
                    }
                }
            }

            for (const UUID &simId : innerSimIds) {
                if (const auto def = sim.getComponentDefinition(simId)) {
                    txnCtx.recordSimOp(SimTxnOp{
                        .type = SimOpType::removeComp,
                        .compId = simId,
                        .def = snapshotDefSafe(def),
                        .initialOutputStates =
                            captureInputPortStates(sim, simId, def),
                        .initialInputStates =
                            captureNodeInputPortStates(sim, simId, def),
                    });
                }
            }

            txnCtx.recordSceneOp(SceneTxnOp{
                .type = SceneOpType::unregisterScene,
                .sceneId = modComp->innerSceneId,
                .scene = innerScene,
            });

            for (const UUID &simId : innerSimIds) {
                sim.deleteComponent(simId);
            }

            // Keep the scene object alive inside SceneTxnOp so Undo restores it
            // in O(1) without re-serializing every inner entity.
            driver.removeScene(modComp->innerSceneId, false);
        }
    } // namespace

    void bindModuleCallbacks(Core::SceneDriver &driver,
                             SimulationEngine &sim,
                             const UUID &ownerSceneId,
                             const UUID &moduleEntityId) {
        const auto ownerScene = driver.getSceneWithId(ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return;
        }
        auto &state = *ownerScene->getSceneState();
        auto &reg = state.getRegistry();
        const entt::entity modEnt = state.findEntity(moduleEntityId);
        if (modEnt == entt::null || !reg.valid(modEnt)) {
            return;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(modEnt);
        if (!handle || handle->simId == UUID::null) {
            return;
        }

        auto modDef = std::dynamic_pointer_cast<ModuleDefinition>(
            sim.getComponentDefinition(handle->simId));
        if (!modDef) {
            return;
        }
        modDef->setEngine(&sim);
        handle->def = modDef;

        const auto outputDigComp =
            sim.getComponent<DigSimComp>(modDef->getOutputId());
        const auto moduleDigComp = sim.getComponent<DigSimComp>(handle->simId);
        if (!outputDigComp || !moduleDigComp) {
            return;
        }

        const UUID moduleSimId = handle->simId;
        SimulationEngine *simPtr = &sim;

        auto forwardOutputs =
            [moduleSimId, simPtr](const std::vector<PortState> &inputStates,
                                  const std::vector<PortState> &) {
                auto modComp = simPtr->getComponent<DigSimComp>(moduleSimId);
                if (!modComp) {
                    return;
                }
                auto &outputs = modComp->getOutputStates();
                const size_t copyCount =
                    std::min(outputs.size(), inputStates.size());
                int firstChanged = -1;
                for (size_t i = 0; i < copyCount; ++i) {
                    if (outputs[i].getLogicState() !=
                        inputStates[i].getLogicState()) {
                        if (firstChanged < 0) {
                            firstChanged = static_cast<int>(i);
                        }
                    }
                    outputs[i] = inputStates[i];
                }
                if (firstChanged >= 0) {
                    simPtr->setOutputPortState(
                        moduleSimId, firstChanged, outputs[firstChanged]);
                }
            };

        outputDigComp->removeOnStateChangeCB(moduleEntityId);
        outputDigComp->addOnStateChangeCB(moduleEntityId, forwardOutputs);

        // Push current inner output states once so freshly bound modules start
        // in sync before the next simulation tick.
        forwardOutputs(outputDigComp->getInputStates(),
                       outputDigComp->getOutputStates());
    }

    void unbindModuleCallbacks(SimulationEngine &sim,
                               const UUID &moduleEntityId,
                               const UUID &outputSimId) {
        if (moduleEntityId == UUID::null || outputSimId == UUID::null) {
            return;
        }
        if (const auto outputDigComp =
                sim.getComponent<DigSimComp>(outputSimId)) {
            outputDigComp->removeOnStateChangeCB(moduleEntityId);
        }
    }

    void rebindAllModules(Core::SceneDriver &driver, SimulationEngine &sim) {
        for (const auto &scene : driver.getScenes()) {
            if (!scene || !scene->getSceneState()) {
                continue;
            }
            auto &reg = scene->getSceneState()->getRegistry();
            const UUID sceneId = scene->getSceneId();
            reg.view<ECS::Comps::Module, ECS::Comps::Id>().each(
                [&](entt::entity,
                    const ECS::Comps::Module &,
                    const ECS::Comps::Id &id) {
                    bindModuleCallbacks(driver, sim, sceneId, id.id);
                });
        }
    }

    UUID createEmptyModule(ProjectSession &session,
                           const UUID &parentSceneId,
                           const glm::vec3 &pos,
                           const std::string &name) {
        ECS::Comps::registerBuiltinComponents();
        auto &driver = session.scenes();
        const auto parentScene = driver.getSceneWithId(parentSceneId);
        if (!parentScene || !parentScene->getSceneState()) {
            return UUID::null;
        }

        auto &sim = session.sim();
        auto modDef = ModuleDefinition::createNew(sim);
        if (!modDef) {
            return UUID::null;
        }

        const std::string cleanName = name.empty() ? "New Module" : name;
        modDef->setName(cleanName);

        const UUID inpSimId = modDef->getInputId();
        const UUID outSimId = modDef->getOutputId();
        const UUID modSimId{};
        if (!sim.addComponentWithId(modSimId, modDef, false)) {
            sim.deleteComponent(inpSimId);
            sim.deleteComponent(outSimId);
            return UUID::null;
        }

        auto txn = session.hasSubSystem<ProjectTx>()
                       ? session.getSubSystem<ProjectTx>()
                       : nullptr;
        std::optional<ProjectTx::ScopedTxn> outerScope;
        if (txn) {
            outerScope.emplace(txn->beginScope(parentSceneId));
        }
        TxnContext *outerCtx = outerScope ? &outerScope->ctx() : nullptr;

        if (outerCtx && outerCtx->started) {
            if (const auto inpDef = sim.getComponentDefinition(inpSimId)) {
                outerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = inpSimId,
                    .def = inpDef->clone(),
                });
            }
            if (const auto outDef = sim.getComponentDefinition(outSimId)) {
                outerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = outSimId,
                    .def = outDef->clone(),
                });
            }
            outerCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::addComp,
                .compId = modSimId,
                .def = modDef->shallowClone(),
            });
        }

        const UUID modEntityId{};
        auto innerScene = std::make_shared<ComponentsScene>();
        innerScene->init();
        innerScene->setParentSceneId(parentSceneId);
        innerScene->setModuleEntityId(modEntityId);
        const UUID innerSceneId = innerScene->getSceneId();

        driver.registerScene(innerScene);
        if (outerCtx && outerCtx->started) {
            outerCtx->recordSceneOp(SceneTxnOp{
                .type = SceneOpType::registerScene,
                .sceneId = innerSceneId,
                .scene = innerScene,
            });
        }

        const auto inpDef = sim.getComponentDefinition(inpSimId);
        const auto outDef = sim.getComponentDefinition(outSimId);
        const UUID inpEntityId = spawnSimNodeEntity(
            session,
            innerSceneId,
            *innerScene->getSceneState(),
            UUID::null,
            inpSimId,
            inpDef,
            "Module Input",
            glm::vec3(-220.f, 0.f, 0.f),
            std::nullopt,
            ECS::Comps::ModuleBoundary{
                .ownerSceneId = parentSceneId,
                .ownerModuleId = modEntityId,
                .role = ECS::Comps::ModuleBoundaryRole::input,
            },
            outerCtx != nullptr);

        const UUID outEntityId = spawnSimNodeEntity(
            session,
            innerSceneId,
            *innerScene->getSceneState(),
            UUID::null,
            outSimId,
            outDef,
            "Module Output",
            glm::vec3(220.f, 0.f, 0.f),
            std::nullopt,
            ECS::Comps::ModuleBoundary{
                .ownerSceneId = parentSceneId,
                .ownerModuleId = modEntityId,
                .role = ECS::Comps::ModuleBoundaryRole::output,
            },
            outerCtx != nullptr);

        spawnSimNodeEntity(session,
                           parentSceneId,
                           *parentScene->getSceneState(),
                           modEntityId,
                           modSimId,
                           modDef,
                           cleanName,
                           pos,
                           ECS::Comps::Module{
                               .innerSceneId = innerSceneId,
                               .inputEntityId = inpEntityId,
                               .outputEntityId = outEntityId,
                           },
                           std::nullopt,
                           outerCtx != nullptr);

        bindModuleCallbacks(driver, sim, parentSceneId, modEntityId);

        if (outerScope) {
            outerScope->commit();
        }
        return modEntityId;
    }

    UUID createModuleFromSelection(ProjectSession &session,
                                   const UUID &parentSceneId,
                                   const std::string &name) {
        ECS::Comps::registerBuiltinComponents();
        auto &driver = session.scenes();
        auto &sim = session.sim();
        const auto parentScene = driver.getSceneWithId(parentSceneId);
        if (!parentScene || !parentScene->getSceneState()) {
            return UUID::null;
        }

        auto &parentState = *parentScene->getSceneState();
        auto &parentReg = parentState.getRegistry();

        OrderedSet<UUID> movedIds;
        parentReg.view<ECS::Comps::Selected, ECS::Comps::Id>().each(
            [&](entt::entity ent,
                const ECS::Comps::Selected &,
                const ECS::Comps::Id &id) {
                if (parentReg.any_of<ECS::Comps::Port,
                                     ECS::Comps::Connection,
                                     ECS::Comps::ConnectionJoint,
                                     ECS::Comps::ModuleBoundary>(ent)) {
                    return;
                }
                collectWithDescendants(parentState, parentReg, id.id, movedIds);
            });

        if (movedIds.empty()) {
            return UUID::null;
        }

        // Pull in internal connections and nested joints whose endpoints both
        // stay inside the wrapped subgraph.
        bool changed = true;
        while (changed) {
            changed = false;

            parentReg.view<ECS::Comps::Id, ECS::Comps::Connection>().each(
                [&](entt::entity,
                    const ECS::Comps::Id &id,
                    const ECS::Comps::Connection &conn) {
                    if (movedIds.contains(id.id) ||
                        !movedIds.contains(conn.endPortId)) {
                        return;
                    }
                    if (movedIds.contains(conn.startPortId)) {
                        movedIds.insert(id.id);
                        changed = true;
                        return;
                    }
                    const entt::entity startEnt =
                        parentState.findEntity(conn.startPortId);
                    if (startEnt != entt::null && parentReg.valid(startEnt)) {
                        if (const auto *joint =
                                parentReg.try_get<ECS::Comps::ConnectionJoint>(
                                    startEnt);
                            joint &&
                            movedIds.contains(joint->hostConnectionId)) {
                            movedIds.insert(conn.startPortId);
                            movedIds.insert(id.id);
                            changed = true;
                        }
                    }
                });

            parentReg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>().each(
                [&](entt::entity,
                    const ECS::Comps::Id &id,
                    const ECS::Comps::ConnectionJoint &joint) {
                    if (movedIds.contains(id.id) ||
                        !movedIds.contains(joint.hostConnectionId)) {
                        return;
                    }
                    for (const UUID &branchId : joint.branchConnections) {
                        if (movedIds.contains(branchId)) {
                            movedIds.insert(id.id);
                            changed = true;
                            break;
                        }
                    }
                });
        }

        // Classify wires crossing the selection boundary and group by unique
        // driving port so fan-out wires share one module pin.
        struct IncomingGroup {
            UUID outerSourcePortId = UUID::null;
            std::vector<UUID> innerDstPortIds;
        };
        struct OutgoingGroup {
            UUID innerSourcePortId = UUID::null;
            std::vector<UUID> outerDstPortIds;
        };

        std::vector<IncomingGroup> incomingGroups;
        std::vector<OutgoingGroup> outgoingGroups;
        OrderedSet<UUID> crossedWireIds;

        bool hasUnsupportedBoundarySignal = false;
        parentReg.view<ECS::Comps::Id, ECS::Comps::Connection>().each(
            [&](entt::entity,
                const ECS::Comps::Id &id,
                const ECS::Comps::Connection &conn) {
                if (movedIds.contains(id.id)) {
                    return;
                }
                const UUID srcPortId = conn.sourcePortId != UUID::null
                                           ? conn.sourcePortId
                                           : conn.startPortId;
                const UUID dstPortId = conn.endPortId;
                const bool srcIn = movedIds.contains(srcPortId);
                const bool dstIn = movedIds.contains(dstPortId);
                if (srcIn == dstIn) {
                    return;
                }

                const entt::entity srcEnt = parentState.findEntity(srcPortId);
                const entt::entity dstEnt = parentState.findEntity(dstPortId);
                const auto *srcPort =
                    (srcEnt != entt::null && parentReg.valid(srcEnt))
                        ? parentReg.try_get<ECS::Comps::Port>(srcEnt)
                        : nullptr;
                const auto *dstPort =
                    (dstEnt != entt::null && parentReg.valid(dstEnt))
                        ? parentReg.try_get<ECS::Comps::Port>(dstEnt)
                        : nullptr;
                if (!srcPort || !dstPort ||
                    srcPort->kind != SignalKind::digital ||
                    dstPort->kind != SignalKind::digital) {
                    hasUnsupportedBoundarySignal = true;
                    return;
                }

                crossedWireIds.insert(id.id);

                if (!srcIn && dstIn) {
                    auto it = std::ranges::find_if(
                        incomingGroups, [&](const IncomingGroup &g) {
                            return g.outerSourcePortId == srcPortId;
                        });
                    if (it == incomingGroups.end()) {
                        incomingGroups.push_back(
                            IncomingGroup{srcPortId, {dstPortId}});
                    } else if (std::ranges::find(it->innerDstPortIds,
                                                 dstPortId) ==
                               it->innerDstPortIds.end()) {
                        it->innerDstPortIds.push_back(dstPortId);
                    }
                } else {
                    auto it = std::ranges::find_if(
                        outgoingGroups, [&](const OutgoingGroup &g) {
                            return g.innerSourcePortId == srcPortId;
                        });
                    if (it == outgoingGroups.end()) {
                        outgoingGroups.push_back(
                            OutgoingGroup{srcPortId, {dstPortId}});
                    } else if (std::ranges::find(it->outerDstPortIds,
                                                 dstPortId) ==
                               it->outerDstPortIds.end()) {
                        it->outerDstPortIds.push_back(dstPortId);
                    }
                }
            });

        if (hasUnsupportedBoundarySignal) {
            BESS_WARN("Modules::createModuleFromSelection only supports "
                      "digital boundary connections");
            return UUID::null;
        }

        // Compute visual bounds of moved root nodes so the module spawns at
        // their center and inner entities sit centered around (0, 0).
        glm::vec2 minPos{std::numeric_limits<float>::max()};
        glm::vec2 maxPos{std::numeric_limits<float>::lowest()};
        bool hasBounds = false;
        for (const UUID &entId : movedIds) {
            const entt::entity ent = parentState.findEntity(entId);
            if (ent == entt::null || !parentReg.valid(ent) ||
                parentReg.any_of<ECS::Comps::Parent,
                                 ECS::Comps::Connection,
                                 ECS::Comps::ConnectionJoint>(ent)) {
                continue;
            }
            if (const auto *tf =
                    parentReg.try_get<ECS::Comps::Transform>(ent)) {
                minPos.x = std::min(minPos.x, tf->position.x);
                minPos.y = std::min(minPos.y, tf->position.y);
                maxPos.x = std::max(maxPos.x, tf->position.x);
                maxPos.y = std::max(maxPos.y, tf->position.y);
                hasBounds = true;
            }
        }
        const glm::vec2 center2D =
            hasBounds ? (minPos + maxPos) * 0.5f : glm::vec2(0.f, 0.f);
        const float halfSpanX =
            hasBounds ? std::max(120.f, (maxPos.x - minPos.x) * 0.5f) : 120.f;

        // Snapshot all moved entities' persisted component bytes and collect
        // any nested modules that will need their parentSceneId reparented.
        const auto &metas = ECS::Comps::getAllComponentMetas();
        const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();
        std::vector<MovedEntitySnap> movedSnaps;
        movedSnaps.reserve(movedIds.size());
        std::vector<UUID> nestedInnerSceneIds;

        for (const UUID &entId : movedIds) {
            const entt::entity ent = parentState.findEntity(entId);
            if (ent == entt::null || !parentReg.valid(ent)) {
                continue;
            }
            if (const auto *nestedMod =
                    parentReg.try_get<ECS::Comps::Module>(ent);
                nestedMod && nestedMod->innerSceneId != UUID::null) {
                nestedInnerSceneIds.push_back(nestedMod->innerSceneId);
            }

            MovedEntitySnap snap;
            snap.id = entId;
            snap.isRoot = !parentReg.all_of<ECS::Comps::Parent>(ent);

            auto captureMeta = [&](const ECS::Comps::ComponentMeta &meta) {
                if (!meta.serializable || !meta.persistToDisk || !meta.hasFn ||
                    !meta.writeBytesFn || !meta.hasFn(parentReg, ent)) {
                    return;
                }
                ComponentBlob blob;
                blob.typeId = meta.id;
                void *ptr = meta.getFn(parentReg, ent);
                meta.writeBytesFn(blob.bytes, ptr);
                snap.components.push_back(std::move(blob));
            };

            if (const auto *idMeta = ECS::Comps::getMetaByTId(idTid)) {
                captureMeta(*idMeta);
            }
            for (const auto &meta : metas) {
                if (meta.id == idTid) {
                    continue;
                }
                captureMeta(meta);
            }
            movedSnaps.push_back(std::move(snap));
        }

        // Snapshot crossed sim edges before removing boundary wires.
        const OrderedSet<UUID> boundaryToRemove =
            Connections::collectAttachedConnections(
                parentState, parentReg, crossedWireIds);
        std::vector<std::pair<PortRef, PortRef>> removedBoundarySimEdges;
        std::vector<EdgeKey> seenBoundaryEdges;
        for (const UUID &wireId : boundaryToRemove) {
            const entt::entity wEnt = parentState.findEntity(wireId);
            if (wEnt == entt::null || !parentReg.valid(wEnt)) {
                continue;
            }
            const auto *conn = parentReg.try_get<ECS::Comps::Connection>(wEnt);
            if (!conn) {
                continue;
            }
            const UUID srcId = conn->sourcePortId != UUID::null
                                   ? conn->sourcePortId
                                   : conn->startPortId;
            const entt::entity sEnt = parentState.findEntity(srcId);
            const entt::entity dEnt = parentState.findEntity(conn->endPortId);
            const auto *sPort = (sEnt != entt::null && parentReg.valid(sEnt))
                                    ? parentReg.try_get<ECS::Comps::Port>(sEnt)
                                    : nullptr;
            const auto *dPort = (dEnt != entt::null && parentReg.valid(dEnt))
                                    ? parentReg.try_get<ECS::Comps::Port>(dEnt)
                                    : nullptr;
            if (!sPort || !dPort) {
                continue;
            }
            const EdgeKey key{
                sPort->simId, sPort->idx, dPort->simId, dPort->idx};
            if (std::ranges::find(seenBoundaryEdges, key) ==
                seenBoundaryEdges.end()) {
                seenBoundaryEdges.push_back(key);
                removedBoundarySimEdges.emplace_back(
                    Connections::makePortRef(*sPort),
                    Connections::makePortRef(*dPort));
            }
        }

        auto modDef = ModuleDefinition::createNew(sim);
        if (!modDef) {
            return UUID::null;
        }
        const std::string cleanName = name.empty() ? "New Module" : name;
        modDef->setName(cleanName);

        const UUID inpSimId = modDef->getInputId();
        const UUID outSimId = modDef->getOutputId();
        const UUID modSimId{};
        if (!sim.addComponentWithId(modSimId, modDef, false)) {
            sim.deleteComponent(inpSimId);
            sim.deleteComponent(outSimId);
            return UUID::null;
        }

        auto txn = session.hasSubSystem<ProjectTx>()
                       ? session.getSubSystem<ProjectTx>()
                       : nullptr;
        std::optional<ProjectTx::ScopedTxn> outerScope;
        if (txn) {
            outerScope.emplace(txn->beginScope(parentSceneId));
        }
        TxnContext *outerCtx = outerScope ? &outerScope->ctx() : nullptr;

        if (outerCtx && outerCtx->started) {
            if (const auto inpDef = sim.getComponentDefinition(inpSimId)) {
                outerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = inpSimId,
                    .def = inpDef->clone(),
                });
            }
            if (const auto outDef = sim.getComponentDefinition(outSimId)) {
                outerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = outSimId,
                    .def = outDef->clone(),
                });
            }
            outerCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::addComp,
                .compId = modSimId,
                .def = modDef->shallowClone(),
            });
        }

        // Remove crossed boundary wires (in sim + ECS) and move selected ECS
        // entities out of parentScene without touching their live sim
        // instances.
        for (const auto &[srcRef, dstRef] : removedBoundarySimEdges) {
            sim.deleteConnection(srcRef, dstRef);
            if (outerCtx && outerCtx->started) {
                outerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::deleteConnection,
                    .src = srcRef,
                    .dst = dstRef,
                });
            }
        }

        OrderedSet<UUID> parentRemovals = boundaryToRemove;
        for (const UUID &id : movedIds) {
            parentRemovals.insert(id);
        }
        Connections::detachAndDestroyEntities(
            parentState, parentReg, parentRemovals, outerCtx);

        // Create and register the inner scene.
        const UUID modEntityId{};
        auto innerScene = std::make_shared<ComponentsScene>();
        innerScene->init();
        innerScene->setParentSceneId(parentSceneId);
        innerScene->setModuleEntityId(modEntityId);
        const UUID innerSceneId = innerScene->getSceneId();

        driver.registerScene(innerScene);
        if (outerCtx && outerCtx->started) {
            outerCtx->recordSceneOp(SceneTxnOp{
                .type = SceneOpType::registerScene,
                .sceneId = innerSceneId,
                .scene = innerScene,
            });
        }

        auto &innerState = *innerScene->getSceneState();
        auto &innerReg = innerState.getRegistry();

        // Spawn Module Input / Output portals outside the moved bounds.
        const UUID inpEntityId = spawnSimNodeEntity(
            session,
            innerSceneId,
            innerState,
            UUID::null,
            inpSimId,
            sim.getComponentDefinition(inpSimId),
            "Module Input",
            glm::vec3(-(halfSpanX + 180.f), 0.f, 0.f),
            std::nullopt,
            ECS::Comps::ModuleBoundary{
                .ownerSceneId = parentSceneId,
                .ownerModuleId = modEntityId,
                .role = ECS::Comps::ModuleBoundaryRole::input,
            },
            outerCtx != nullptr);

        const UUID outEntityId = spawnSimNodeEntity(
            session,
            innerSceneId,
            innerState,
            UUID::null,
            outSimId,
            sim.getComponentDefinition(outSimId),
            "Module Output",
            glm::vec3(halfSpanX + 180.f, 0.f, 0.f),
            std::nullopt,
            ECS::Comps::ModuleBoundary{
                .ownerSceneId = parentSceneId,
                .ownerModuleId = modEntityId,
                .role = ECS::Comps::ModuleBoundaryRole::output,
            },
            outerCtx != nullptr);

        // Rebuild the moved subgraph inside innerScene with centered
        // transforms.
        {
            std::optional<ProjectTx::ScopedTxn> innerScope;
            if (txn) {
                innerScope.emplace(txn->beginScope(innerSceneId));
            }
            TxnContext *innerCtx = innerScope ? &innerScope->ctx() : nullptr;

            std::vector<std::pair<UUID, entt::entity>> recreated;
            recreated.reserve(movedSnaps.size());

            for (const auto &snap : movedSnaps) {
                const entt::entity ent = innerReg.create();
                for (const auto &blob : snap.components) {
                    void *valPtr =
                        ECS::Comps::addCompByTId(blob.typeId, innerReg, ent);
                    if (!valPtr) {
                        continue;
                    }
                    Utils::Buffer readBuf;
                    readBuf.assign(blob.bytes.bytes(), blob.bytes.size());
                    ECS::Comps::readBytesByTid(blob.typeId, readBuf, valPtr);
                    if (blob.typeId == idTid) {
                        innerState.reindexEntity(ent);
                    }
                }
                if (!innerReg.all_of<ECS::Comps::Id>(ent)) {
                    innerReg.emplace<ECS::Comps::Id>(ent, snap.id);
                    innerState.reindexEntity(ent);
                }
                recreated.emplace_back(snap.id, ent);
            }

            // Rehydrate pointers, prune removed boundary wires, center roots.
            for (const auto &[entId, ent] : recreated) {
                (void)entId;
                if (auto *parent = innerReg.try_get<ECS::Comps::Parent>(ent)) {
                    parent->entId = innerState.findEntity(parent->parentId);
                } else if (auto *tf =
                               innerReg.try_get<ECS::Comps::Transform>(ent)) {
                    tf->position.x -= center2D.x;
                    tf->position.y -= center2D.y;
                }
                if (auto *port = innerReg.try_get<ECS::Comps::Port>(ent)) {
                    if (!port->isResizeTrigger) {
                        (void)innerReg
                            .get_or_emplace<ECS::Comps::PortStateCache>(ent);
                    }
                }
                if (auto *pc =
                        innerReg.try_get<ECS::Comps::PortConnections>(ent)) {
                    OrderedSet<UUID> kept;
                    for (const UUID &cid : pc->connections) {
                        if (movedIds.contains(cid)) {
                            kept.insert(cid);
                        }
                    }
                    pc->connections = std::move(kept);
                }
                if (auto *conn =
                        innerReg.try_get<ECS::Comps::Connection>(ent)) {
                    OrderedSet<UUID> kept;
                    for (const UUID &jid : conn->joints) {
                        if (movedIds.contains(jid)) {
                            kept.insert(jid);
                        }
                    }
                    conn->joints = std::move(kept);
                    auto &cache =
                        innerReg
                            .get_or_emplace<ECS::Comps::ConnectionRouteCache>(
                                ent);
                    cache.valid = false;
                }
                if (auto *joint =
                        innerReg.try_get<ECS::Comps::ConnectionJoint>(ent)) {
                    OrderedSet<UUID> kept;
                    for (const UUID &bid : joint->branchConnections) {
                        if (movedIds.contains(bid)) {
                            kept.insert(bid);
                        }
                    }
                    joint->branchConnections = std::move(kept);
                }
                if (auto *handle =
                        innerReg.try_get<ECS::Comps::SimEngineHandle>(ent)) {
                    handle->def =
                        handle->simId != UUID::null
                            ? sim.getComponentDefinition(handle->simId)
                            : nullptr;
                }
                if (auto *probe =
                        innerReg.try_get<ECS::Comps::PortProbe>(ent)) {
                    if (probe->probedPortId != UUID::null &&
                        !movedIds.contains(probe->probedPortId)) {
                        probe->probedPortId = UUID::null;
                    }
                    (void)innerReg.get_or_emplace<ECS::Comps::PortProbeHistory>(
                        ent);
                }
            }

            if (innerCtx && innerCtx->started) {
                for (const auto &[entId, ent] : recreated) {
                    auto recordMeta =
                        [&](const ECS::Comps::ComponentMeta &meta) {
                            if (!meta.serializable || !meta.persistToDisk ||
                                !meta.hasFn || !meta.hasFn(innerReg, ent)) {
                                return;
                            }
                            TxnChange ch;
                            ch.changeType = ChangeType::create;
                            ch.typeId = meta.id;
                            ch.entityId = entId;
                            ch.valPtr = meta.getFn(innerReg, ent);
                            innerCtx->submitChange(ch);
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

            if (innerScope) {
                innerScope->commit();
            }
        }

        // Reparent any nested module scenes so breadcrumbs and port-sync point
        // to the newly created enclosing module scene.
        for (const UUID &nestedSceneId : nestedInnerSceneIds) {
            const auto nestedScene = driver.getSceneWithId(nestedSceneId);
            if (!nestedScene || !nestedScene->getSceneState()) {
                continue;
            }
            const UUID prevParent = nestedScene->getParentSceneId();
            nestedScene->setParentSceneId(innerSceneId);
            if (outerCtx && outerCtx->started) {
                outerCtx->recordSceneOp(SceneTxnOp{
                    .type = SceneOpType::reparentScene,
                    .sceneId = nestedSceneId,
                    .scene = nestedScene,
                    .prevParentSceneId = prevParent,
                    .nextParentSceneId = innerSceneId,
                });
            }

            auto &nState = *nestedScene->getSceneState();
            auto &nReg = nState.getRegistry();
            std::optional<ProjectTx::ScopedTxn> nestedScope;
            if (txn) {
                nestedScope.emplace(txn->beginScope(nestedSceneId));
            }
            TxnContext *nestedCtx = nestedScope ? &nestedScope->ctx() : nullptr;

            nReg.view<ECS::Comps::ModuleBoundary, ECS::Comps::Id>().each(
                [&](entt::entity,
                    ECS::Comps::ModuleBoundary &bnd,
                    const ECS::Comps::Id &id) {
                    if (bnd.ownerSceneId != prevParent) {
                        return;
                    }
                    if (nestedCtx && nestedCtx->started) {
                        auto ch =
                            nestedCtx->initChange<ECS::Comps::ModuleBoundary>(
                                id.id, ChangeType::update);
                        bnd.ownerSceneId = innerSceneId;
                        ch.valPtr = &bnd;
                        nestedCtx->submitChange(ch);
                    } else {
                        bnd.ownerSceneId = innerSceneId;
                    }
                });

            if (nestedScope) {
                nestedScope->commit();
            }
        }

        // Spawn the outer Module entity at the selection's centroid.
        spawnSimNodeEntity(session,
                           parentSceneId,
                           parentState,
                           modEntityId,
                           modSimId,
                           modDef,
                           cleanName,
                           glm::vec3(center2D.x, center2D.y, 0.f),
                           ECS::Comps::Module{
                               .innerSceneId = innerSceneId,
                               .inputEntityId = inpEntityId,
                               .outputEntityId = outEntityId,
                           },
                           std::nullopt,
                           outerCtx != nullptr);

        // Grow Module Input / Output portals (which auto-syncs outer Module
        // ports in the same transaction) to match boundary wire groups.
        const entt::entity inpEnt = innerState.findEntity(inpEntityId);
        const entt::entity outEnt = innerState.findEntity(outEntityId);
        {
            std::optional<ProjectTx::ScopedTxn> innerGrowScope;
            if (txn) {
                innerGrowScope.emplace(txn->beginScope(innerSceneId));
            }
            TxnContext *innerGrowCtx =
                innerGrowScope ? &innerGrowScope->ctx() : nullptr;

            for (size_t i = 1; i < incomingGroups.size(); ++i) {
                (void)Slots::growPortSide(session,
                                          innerSceneId,
                                          innerState,
                                          inpEnt,
                                          PortDirection::output,
                                          innerGrowCtx);
            }
            for (size_t j = 1; j < outgoingGroups.size(); ++j) {
                (void)Slots::growPortSide(session,
                                          innerSceneId,
                                          innerState,
                                          outEnt,
                                          PortDirection::input,
                                          innerGrowCtx);
            }
            if (innerGrowScope) {
                innerGrowScope->commit();
            }
        }

        // Reconnect inner and outer boundary wires using the new module pins.
        const entt::entity modEnt = parentState.findEntity(modEntityId);
        const auto modInPorts = Slots::collectOrderedPorts(
            parentState, parentReg, modEnt, PortDirection::input);
        const auto modOutPorts = Slots::collectOrderedPorts(
            parentState, parentReg, modEnt, PortDirection::output);
        const auto innerInpOutPorts = Slots::collectOrderedPorts(
            innerState, innerReg, inpEnt, PortDirection::output);
        const auto innerOutInPorts = Slots::collectOrderedPorts(
            innerState, innerReg, outEnt, PortDirection::input);

        for (size_t i = 0; i < incomingGroups.size(); ++i) {
            if (i >= modInPorts.size() || i >= innerInpOutPorts.size()) {
                break;
            }
            const UUID outerModInId =
                parentReg.get<ECS::Comps::Id>(modInPorts[i]).id;
            const UUID innerPortalOutId =
                innerReg.get<ECS::Comps::Id>(innerInpOutPorts[i]).id;

            (void)Connections::connectPortEntities(
                session,
                parentSceneId,
                incomingGroups[i].outerSourcePortId,
                outerModInId);

            for (const UUID &dstId : incomingGroups[i].innerDstPortIds) {
                (void)Connections::connectPortEntities(
                    session, innerSceneId, innerPortalOutId, dstId);
            }
        }

        for (size_t j = 0; j < outgoingGroups.size(); ++j) {
            if (j >= modOutPorts.size() || j >= innerOutInPorts.size()) {
                break;
            }
            const UUID outerModOutId =
                parentReg.get<ECS::Comps::Id>(modOutPorts[j]).id;
            const UUID innerPortalInId =
                innerReg.get<ECS::Comps::Id>(innerOutInPorts[j]).id;

            (void)Connections::connectPortEntities(
                session,
                innerSceneId,
                outgoingGroups[j].innerSourcePortId,
                innerPortalInId);

            for (const UUID &dstId : outgoingGroups[j].outerDstPortIds) {
                (void)Connections::connectPortEntities(
                    session, parentSceneId, outerModOutId, dstId);
            }
        }

        bindModuleCallbacks(driver, sim, parentSceneId, modEntityId);

        if (outerScope) {
            outerScope->commit();
        }

        parentReg.clear<ECS::Comps::Selected>();
        if (modEnt != entt::null && parentReg.valid(modEnt)) {
            parentReg.emplace_or_replace<ECS::Comps::Selected>(modEnt);
        }
        return modEntityId;
    }

    void teardownModulesForDeletion(ProjectSession &session,
                                    const UUID &sceneId,
                                    const OrderedSet<UUID> &toDelete,
                                    TxnContext &txnCtx) {
        OrderedSet<UUID> visitedScenes;
        for (const UUID &entId : toDelete) {
            teardownModuleRecursive(
                session, sceneId, entId, visitedScenes, txnCtx);
        }
    }

    bool syncOuterModulePortGrow(ProjectSession &session,
                                 const UUID &boundarySceneId,
                                 entt::entity boundaryEnt,
                                 PortDirection boundaryDir,
                                 TxnContext *txnCtx) {
        auto &driver = session.scenes();
        const auto bndScene = driver.getSceneWithId(boundarySceneId);
        if (!bndScene || !bndScene->getSceneState()) {
            return false;
        }
        auto &bndReg = bndScene->getSceneState()->getRegistry();
        if (boundaryEnt == entt::null || !bndReg.valid(boundaryEnt)) {
            return false;
        }
        const auto *bnd =
            bndReg.try_get<ECS::Comps::ModuleBoundary>(boundaryEnt);
        const auto *bndHandle =
            bndReg.try_get<ECS::Comps::SimEngineHandle>(boundaryEnt);
        if (!bnd || !bndHandle || bndHandle->simId == UUID::null) {
            return false;
        }

        const bool isInputBoundary =
            bnd->role == ECS::Comps::ModuleBoundaryRole::input;
        if (isInputBoundary && boundaryDir != PortDirection::output) {
            return false;
        }
        if (!isInputBoundary && boundaryDir != PortDirection::input) {
            return false;
        }
        const PortDirection outerDir =
            isInputBoundary ? PortDirection::input : PortDirection::output;

        const auto ownerScene = driver.getSceneWithId(bnd->ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return false;
        }
        auto &ownerState = *ownerScene->getSceneState();
        auto &ownerReg = ownerState.getRegistry();
        const entt::entity modEnt = ownerState.findEntity(bnd->ownerModuleId);
        if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
            return false;
        }
        auto *modHandle = ownerReg.try_get<ECS::Comps::SimEngineHandle>(modEnt);
        auto *modChildren = ownerReg.try_get<ECS::Comps::Children>(modEnt);
        if (!modHandle || !modChildren || modHandle->simId == UUID::null) {
            return false;
        }

        auto &sim = session.sim();
        const auto bndDef = sim.getComponentDefinition(bndHandle->simId);
        const auto modDef = sim.getComponentDefinition(modHandle->simId);
        if (!bndDef || !modDef) {
            return false;
        }
        modHandle->def = modDef;

        const size_t targetCount =
            isInputBoundary ? bndDef->getOutputPortDescriptor().portCount()
                            : bndDef->getInputPortDescriptor().portCount();
        const size_t currCount =
            isInputBoundary ? modDef->getInputPortDescriptor().portCount()
                            : modDef->getOutputPortDescriptor().portCount();
        if (targetCount <= currCount) {
            return true;
        }

        auto txn =
            (txnCtx && txnCtx->started && session.hasSubSystem<ProjectTx>())
                ? session.getSubSystem<ProjectTx>()
                : nullptr;
        std::optional<ProjectTx::ScopedTxn> ownerScope;
        if (txn) {
            ownerScope.emplace(txn->beginScope(bnd->ownerSceneId));
        }
        TxnContext *ownerCtx = ownerScope ? &ownerScope->ctx() : nullptr;

        TxnChange childrenChange;
        if (ownerCtx && ownerCtx->started) {
            childrenChange = ownerCtx->initChange<ECS::Comps::Children>(
                bnd->ownerModuleId, ChangeType::update);
        }

        const auto bndPorts = Slots::collectOrderedPorts(
            *bndScene->getSceneState(), bndReg, boundaryEnt, boundaryDir);

        for (size_t idx = currCount; idx < targetCount; ++idx) {
            const PortRef outerRef{
                .componentId = modHandle->simId,
                .direction = outerDir,
                .signalKind = SignalKind::digital,
                .index = static_cast<int>(idx),
            };
            if (!sim.addPort(outerRef, true)) {
                if (ownerScope) {
                    ownerScope->cancel();
                }
                return false;
            }
            if (ownerCtx && ownerCtx->started) {
                ownerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addPort,
                    .compId = modHandle->simId,
                    .port = outerRef,
                });
            }

            std::string portName;
            if (idx < bndPorts.size()) {
                if (const auto *lbl =
                        bndReg.try_get<ECS::Comps::Label>(bndPorts[idx])) {
                    portName = lbl->text;
                }
            }

            const UUID portId = spawnOuterPortEntity(ownerReg,
                                                     bnd->ownerModuleId,
                                                     modEnt,
                                                     modHandle->simId,
                                                     outerDir,
                                                     SignalKind::digital,
                                                     static_cast<int>(idx),
                                                     portName,
                                                     ownerCtx);
            ownerReg.get<ECS::Comps::Children>(modEnt).children.insert(portId);
        }

        if (ownerCtx && ownerCtx->started) {
            childrenChange.valPtr =
                ownerReg.try_get<ECS::Comps::Children>(modEnt);
            ownerCtx->submitChange(childrenChange);
        }

        Slots::relayoutNodePorts(ownerState, ownerReg, modEnt, ownerCtx);
        bindModuleCallbacks(driver, sim, bnd->ownerSceneId, bnd->ownerModuleId);

        if (ownerScope) {
            ownerScope->commit();
        }
        return true;
    }

    bool syncOuterModulePortShrink(ProjectSession &session,
                                   const UUID &boundarySceneId,
                                   entt::entity boundaryEnt,
                                   PortDirection boundaryDir,
                                   TxnContext *txnCtx) {
        auto &driver = session.scenes();
        const auto bndScene = driver.getSceneWithId(boundarySceneId);
        if (!bndScene || !bndScene->getSceneState()) {
            return false;
        }
        auto &bndReg = bndScene->getSceneState()->getRegistry();
        if (boundaryEnt == entt::null || !bndReg.valid(boundaryEnt)) {
            return false;
        }
        const auto *bnd =
            bndReg.try_get<ECS::Comps::ModuleBoundary>(boundaryEnt);
        const auto *bndHandle =
            bndReg.try_get<ECS::Comps::SimEngineHandle>(boundaryEnt);
        if (!bnd || !bndHandle || bndHandle->simId == UUID::null) {
            return false;
        }

        const bool isInputBoundary =
            bnd->role == ECS::Comps::ModuleBoundaryRole::input;
        if (isInputBoundary && boundaryDir != PortDirection::output) {
            return false;
        }
        if (!isInputBoundary && boundaryDir != PortDirection::input) {
            return false;
        }
        const PortDirection outerDir =
            isInputBoundary ? PortDirection::input : PortDirection::output;

        const auto ownerScene = driver.getSceneWithId(bnd->ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return false;
        }
        auto &ownerState = *ownerScene->getSceneState();
        auto &ownerReg = ownerState.getRegistry();
        const entt::entity modEnt = ownerState.findEntity(bnd->ownerModuleId);
        if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
            return false;
        }
        auto *modHandle = ownerReg.try_get<ECS::Comps::SimEngineHandle>(modEnt);
        if (!modHandle || modHandle->simId == UUID::null) {
            return false;
        }

        auto &sim = session.sim();
        const auto bndDef = sim.getComponentDefinition(bndHandle->simId);
        const auto modDef = sim.getComponentDefinition(modHandle->simId);
        if (!bndDef || !modDef) {
            return false;
        }
        modHandle->def = modDef;

        const size_t targetCount =
            isInputBoundary ? bndDef->getOutputPortDescriptor().portCount()
                            : bndDef->getInputPortDescriptor().portCount();
        size_t currCount = isInputBoundary
                               ? modDef->getInputPortDescriptor().portCount()
                               : modDef->getOutputPortDescriptor().portCount();
        if (targetCount >= currCount) {
            return true;
        }

        auto txn =
            (txnCtx && txnCtx->started && session.hasSubSystem<ProjectTx>())
                ? session.getSubSystem<ProjectTx>()
                : nullptr;
        std::optional<ProjectTx::ScopedTxn> ownerScope;
        if (txn) {
            ownerScope.emplace(txn->beginScope(bnd->ownerSceneId));
        }
        TxnContext *ownerCtx = ownerScope ? &ownerScope->ctx() : nullptr;

        while (currCount > targetCount) {
            const int trailingIdx = static_cast<int>(currCount - 1);
            const auto outerPorts = Slots::collectOrderedPorts(
                ownerState, ownerReg, modEnt, outerDir);
            entt::entity trailingEnt = entt::null;
            UUID trailingId = UUID::null;
            for (const entt::entity pEnt : outerPorts) {
                if (ownerReg.get<ECS::Comps::Port>(pEnt).idx == trailingIdx) {
                    trailingEnt = pEnt;
                    trailingId = ownerReg.get<ECS::Comps::Id>(pEnt).id;
                    break;
                }
            }

            OrderedSet<UUID> toDelete;
            if (trailingId != UUID::null) {
                OrderedSet<UUID> portSet;
                portSet.insert(trailingId);
                toDelete = Connections::collectAttachedConnections(
                    ownerState, ownerReg, portSet);
                toDelete.insert(trailingId);
            }

            // Capture outer wires attached to this port before removing it.
            std::vector<std::pair<PortRef, PortRef>> removedEdges;
            for (const UUID &depId : toDelete) {
                const entt::entity depEnt = ownerState.findEntity(depId);
                if (depEnt == entt::null || !ownerReg.valid(depEnt)) {
                    continue;
                }
                const auto *conn =
                    ownerReg.try_get<ECS::Comps::Connection>(depEnt);
                if (!conn) {
                    continue;
                }
                const UUID srcId = conn->sourcePortId != UUID::null
                                       ? conn->sourcePortId
                                       : conn->startPortId;
                const entt::entity sEnt = ownerState.findEntity(srcId);
                const entt::entity dEnt =
                    ownerState.findEntity(conn->endPortId);
                const auto *sPort =
                    (sEnt != entt::null && ownerReg.valid(sEnt))
                        ? ownerReg.try_get<ECS::Comps::Port>(sEnt)
                        : nullptr;
                const auto *dPort =
                    (dEnt != entt::null && ownerReg.valid(dEnt))
                        ? ownerReg.try_get<ECS::Comps::Port>(dEnt)
                        : nullptr;
                if (sPort && dPort) {
                    removedEdges.emplace_back(Connections::makePortRef(*sPort),
                                              Connections::makePortRef(*dPort));
                }
            }

            const PortRef remRef{
                .componentId = modHandle->simId,
                .direction = outerDir,
                .signalKind = SignalKind::digital,
                .index = trailingIdx,
            };
            if (!sim.removePort(remRef, true)) {
                if (ownerScope) {
                    ownerScope->cancel();
                }
                return false;
            }

            for (const auto &[srcRef, dstRef] : removedEdges) {
                sim.deleteConnection(srcRef, dstRef);
                if (ownerCtx && ownerCtx->started) {
                    ownerCtx->recordSimOp(SimTxnOp{
                        .type = SimOpType::deleteConnection,
                        .src = srcRef,
                        .dst = dstRef,
                    });
                }
            }
            if (ownerCtx && ownerCtx->started) {
                ownerCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::removePort,
                    .compId = modHandle->simId,
                    .port = remRef,
                });
            }

            if (!toDelete.empty()) {
                Connections::detachAndDestroyEntities(
                    ownerState, ownerReg, toDelete, ownerCtx);
            }
            (void)trailingEnt;
            --currCount;
        }

        Slots::relayoutNodePorts(ownerState, ownerReg, modEnt, ownerCtx);
        bindModuleCallbacks(driver, sim, bnd->ownerSceneId, bnd->ownerModuleId);

        if (ownerScope) {
            ownerScope->commit();
        }
        return true;
    }

    bool isOuterModulePortConnectedOrProbed(ProjectSession &session,
                                            const UUID &boundarySceneId,
                                            entt::entity boundaryEnt,
                                            PortDirection boundaryDir) {
        auto &driver = session.scenes();
        const auto bndScene = driver.getSceneWithId(boundarySceneId);
        if (!bndScene || !bndScene->getSceneState()) {
            return false;
        }
        const auto &bndReg = bndScene->getSceneState()->getRegistry();
        if (boundaryEnt == entt::null || !bndReg.valid(boundaryEnt)) {
            return false;
        }
        const auto *bnd =
            bndReg.try_get<ECS::Comps::ModuleBoundary>(boundaryEnt);
        if (!bnd) {
            return false;
        }

        const bool isInputBoundary =
            bnd->role == ECS::Comps::ModuleBoundaryRole::input;
        if ((isInputBoundary && boundaryDir != PortDirection::output) ||
            (!isInputBoundary && boundaryDir != PortDirection::input)) {
            return false;
        }
        const PortDirection outerDir =
            isInputBoundary ? PortDirection::input : PortDirection::output;

        const auto ownerScene = driver.getSceneWithId(bnd->ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return false;
        }
        const auto &ownerState = *ownerScene->getSceneState();
        const auto &ownerReg = ownerState.getRegistry();
        const entt::entity modEnt = ownerState.findEntity(bnd->ownerModuleId);
        if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
            return false;
        }

        const auto outerPorts =
            Slots::collectOrderedPorts(ownerState, ownerReg, modEnt, outerDir);
        if (outerPorts.empty()) {
            return false;
        }
        const entt::entity trailingEnt = outerPorts.back();
        if (trailingEnt == entt::null || !ownerReg.valid(trailingEnt)) {
            return false;
        }
        if (const auto *pc =
                ownerReg.try_get<ECS::Comps::PortConnections>(trailingEnt);
            pc && !pc->connections.empty()) {
            return true;
        }
        const auto *idComp = ownerReg.try_get<ECS::Comps::Id>(trailingEnt);
        if (!idComp || idComp->id == UUID::null) {
            return false;
        }
        bool probed = false;
        ownerReg.view<ECS::Comps::PortProbe>().each(
            [&](const ECS::Comps::PortProbe &probe) {
                if (probe.probedPortId == idComp->id) {
                    probed = true;
                }
            });
        return probed;
    }

    void syncOuterModulePortLabel(ProjectSession &session,
                                  const UUID &boundarySceneId,
                                  entt::entity boundaryPortEnt,
                                  const std::string &newLabel,
                                  TxnContext *txnCtx) {
        auto &driver = session.scenes();
        const auto bndScene = driver.getSceneWithId(boundarySceneId);
        if (!bndScene || !bndScene->getSceneState()) {
            return;
        }
        auto &bndState = *bndScene->getSceneState();
        auto &bndReg = bndState.getRegistry();
        if (boundaryPortEnt == entt::null || !bndReg.valid(boundaryPortEnt)) {
            return;
        }
        const auto *port = bndReg.try_get<ECS::Comps::Port>(boundaryPortEnt);
        const auto *parent =
            bndReg.try_get<ECS::Comps::Parent>(boundaryPortEnt);
        if (!port || port->isResizeTrigger || !parent ||
            parent->parentId == UUID::null) {
            return;
        }
        const entt::entity bndEnt = bndState.findEntity(parent->parentId);
        if (bndEnt == entt::null || !bndReg.valid(bndEnt)) {
            return;
        }
        const auto *bnd = bndReg.try_get<ECS::Comps::ModuleBoundary>(bndEnt);
        if (!bnd) {
            return;
        }

        const bool isInputBoundary =
            bnd->role == ECS::Comps::ModuleBoundaryRole::input;
        const PortDirection outerDir =
            isInputBoundary ? PortDirection::input : PortDirection::output;

        const auto ownerScene = driver.getSceneWithId(bnd->ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return;
        }
        auto &ownerState = *ownerScene->getSceneState();
        auto &ownerReg = ownerState.getRegistry();
        const entt::entity modEnt = ownerState.findEntity(bnd->ownerModuleId);
        if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
            return;
        }

        const auto outerPorts =
            Slots::collectOrderedPorts(ownerState, ownerReg, modEnt, outerDir);
        for (const entt::entity outerPortEnt : outerPorts) {
            if (ownerReg.get<ECS::Comps::Port>(outerPortEnt).idx != port->idx) {
                continue;
            }
            auto *outerLbl = ownerReg.try_get<ECS::Comps::Label>(outerPortEnt);
            if (!outerLbl || outerLbl->text == newLabel) {
                return;
            }
            const UUID outerPortId =
                ownerReg.get<ECS::Comps::Id>(outerPortEnt).id;
            auto txn =
                (txnCtx && txnCtx->started && session.hasSubSystem<ProjectTx>())
                    ? session.getSubSystem<ProjectTx>()
                    : nullptr;
            if (txn) {
                auto ownerScope = txn->beginScope(bnd->ownerSceneId);
                auto ch = ownerScope->initChange<ECS::Comps::Label>(
                    outerPortId, ChangeType::update);
                outerLbl->text = newLabel;
                ch.valPtr = outerLbl;
                ownerScope->submitChange(ch);
                Slots::relayoutNodePorts(
                    ownerState, ownerReg, modEnt, &ownerScope.ctx());
                ownerScope.commit();
            } else {
                outerLbl->text = newLabel;
                Slots::relayoutNodePorts(ownerState, ownerReg, modEnt, nullptr);
            }
            return;
        }
    }

    void syncInnerModulePortLabel(ProjectSession &session,
                                  const UUID &ownerSceneId,
                                  entt::entity modulePortEnt,
                                  const std::string &newLabel,
                                  TxnContext *txnCtx) {
        auto &driver = session.scenes();
        const auto ownerScene = driver.getSceneWithId(ownerSceneId);
        if (!ownerScene || !ownerScene->getSceneState()) {
            return;
        }
        auto &ownerState = *ownerScene->getSceneState();
        auto &ownerReg = ownerState.getRegistry();
        if (modulePortEnt == entt::null || !ownerReg.valid(modulePortEnt)) {
            return;
        }
        const auto *port = ownerReg.try_get<ECS::Comps::Port>(modulePortEnt);
        const auto *parent =
            ownerReg.try_get<ECS::Comps::Parent>(modulePortEnt);
        if (!port || port->isResizeTrigger || !parent ||
            parent->parentId == UUID::null) {
            return;
        }
        const entt::entity modEnt = ownerState.findEntity(parent->parentId);
        if (modEnt == entt::null || !ownerReg.valid(modEnt)) {
            return;
        }
        const auto *mod = ownerReg.try_get<ECS::Comps::Module>(modEnt);
        if (!mod || mod->innerSceneId == UUID::null) {
            return;
        }

        const bool isModuleInput = (port->dir == PortDirection::input);
        const UUID targetBoundaryId =
            isModuleInput ? mod->inputEntityId : mod->outputEntityId;
        const PortDirection innerDir =
            isModuleInput ? PortDirection::output : PortDirection::input;
        if (targetBoundaryId == UUID::null) {
            return;
        }

        const auto innerScene = driver.getSceneWithId(mod->innerSceneId);
        if (!innerScene || !innerScene->getSceneState()) {
            return;
        }
        auto &innerState = *innerScene->getSceneState();
        auto &innerReg = innerState.getRegistry();
        const entt::entity bndEnt = innerState.findEntity(targetBoundaryId);
        if (bndEnt == entt::null || !innerReg.valid(bndEnt)) {
            return;
        }

        const auto innerPorts =
            Slots::collectOrderedPorts(innerState, innerReg, bndEnt, innerDir);
        for (const entt::entity innerPortEnt : innerPorts) {
            if (innerReg.get<ECS::Comps::Port>(innerPortEnt).idx != port->idx) {
                continue;
            }
            auto *innerLbl = innerReg.try_get<ECS::Comps::Label>(innerPortEnt);
            if (!innerLbl || innerLbl->text == newLabel) {
                return;
            }
            const UUID innerPortId =
                innerReg.get<ECS::Comps::Id>(innerPortEnt).id;
            auto txn =
                (txnCtx && txnCtx->started && session.hasSubSystem<ProjectTx>())
                    ? session.getSubSystem<ProjectTx>()
                    : nullptr;
            if (txn) {
                auto innerScope = txn->beginScope(mod->innerSceneId);
                auto ch = innerScope->initChange<ECS::Comps::Label>(
                    innerPortId, ChangeType::update);
                innerLbl->text = newLabel;
                ch.valPtr = innerLbl;
                innerScope->submitChange(ch);
                Slots::relayoutNodePorts(
                    innerState, innerReg, bndEnt, &innerScope.ctx());
                innerScope.commit();
            } else {
                innerLbl->text = newLabel;
                Slots::relayoutNodePorts(innerState, innerReg, bndEnt, nullptr);
            }
            return;
        }
    }
} // namespace Bess::Core::Canvas::Modules
