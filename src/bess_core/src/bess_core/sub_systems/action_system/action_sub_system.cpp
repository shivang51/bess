#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "common/logger.h"

namespace Bess::Core::ActionSystem {
    namespace {
        template <typename TComp>
        void captureAndRemoveComp(TxnContext &txnCtx,
                                  entt::registry &reg,
                                  entt::entity ent,
                                  const UUID &entityId) {
            if (!reg.all_of<TComp>(ent)) {
                return;
            }
            TxnChange change =
                txnCtx.initChange<TComp>(entityId, ChangeType::remove);
            txnCtx.submitChange(change);
            reg.remove<TComp>(ent);
        }

        void collectEntityWithChildren(entt::registry &reg,
                                       const UUID &entityId,
                                       const HashMap<UUID, entt::entity> &idMap,
                                       OrderedSet<UUID> &outIds) {
            if (outIds.contains(entityId)) {
                return;
            }
            auto it = idMap.find(entityId);
            if (it == idMap.end() || !reg.valid(it->second)) {
                return;
            }
            outIds.insert(entityId);

            if (auto *children =
                    reg.try_get<Canvas::ECS::Comps::Children>(it->second)) {
                for (const auto &childId : children->children) {
                    collectEntityWithChildren(reg, childId, idMap, outIds);
                }
            }
        }

        void deleteSelectedEntities(ActionExecCtx ctx) {
            if (!ctx.sceneCtx.state) {
                return;
            }

            auto sess = ctx.projCtx.projSession;
            if (!sess) {
                sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>();
            }
            if (!sess) {
                return;
            }

            auto txn = sess->getSubSystem<ProjectTxV2>();
            if (!txn) {
                return;
            }

            auto &reg = ctx.sceneCtx.state->getRegistry();

            HashMap<UUID, entt::entity> idMap;
            reg.view<Canvas::ECS::Comps::Id>().each(
                [&idMap](entt::entity ent, const Canvas::ECS::Comps::Id &id) {
                    idMap[id.id] = ent;
                });

            OrderedSet<UUID> toDelete;
            reg.view<Canvas::ECS::Comps::Selected, Canvas::ECS::Comps::Id>()
                .each([&](entt::entity,
                          const Canvas::ECS::Comps::Selected &,
                          const Canvas::ECS::Comps::Id &id) {
                    collectEntityWithChildren(reg, id.id, idMap, toDelete);
                });

            if (toDelete.empty()) {
                return;
            }

            auto txnCtx = txn->begin(ctx.sceneCtx.sceneId);
            auto &sim = sess->sim();

            // Record and delete simulation connections/components for deleted
            // SimEngineHandles so Undo restores exact UUIDs and wiring.
            HashSet<UUID> deletedSimIds;
            for (const auto &entId : toDelete) {
                auto it = idMap.find(entId);
                if (it == idMap.end() || !reg.valid(it->second)) {
                    continue;
                }
                if (auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(
                            it->second);
                    handle && handle->simId != UUID::null) {
                    deletedSimIds.insert(handle->simId);
                }
            }

            // Record outgoing connections once per unique edge before deleting
            // components (which drops back-references in drivers).
            struct EdgeKey {
                UUID srcComp;
                int srcIdx;
                UUID dstComp;
                int dstIdx;
                bool operator==(const EdgeKey &other) const = default;
            };
            std::vector<EdgeKey> recordedEdges;
            auto hasRecordedEdge = [&recordedEdges](const EdgeKey &key) {
                return std::find(recordedEdges.begin(),
                                 recordedEdges.end(),
                                 key) != recordedEdges.end();
            };

            for (const auto &simId : deletedSimIds) {
                const auto def = sim.getComponentDefinition(simId);
                if (!def) {
                    continue;
                }

                const auto inDesc = def->getInputPortDescriptor();
                const auto outDesc = def->getOutputPortDescriptor();
                const auto bundle = sim.getConnections(simId);

                for (size_t inIdx = 0; inIdx < bundle.inputs.size(); ++inIdx) {
                    for (const auto &[otherId, otherOutIdx] :
                         bundle.inputs[inIdx]) {
                        EdgeKey key{otherId, otherOutIdx, simId, (int)inIdx};
                        if (hasRecordedEdge(key)) {
                            continue;
                        }
                        const auto otherDef =
                            sim.getComponentDefinition(otherId);
                        if (!otherDef) {
                            continue;
                        }
                        recordedEdges.push_back(key);
                        txnCtx.recordSimOp(SimTxnOp{
                            .type = SimOpType::deleteConnection,
                                .src =
                                    {
                                        .componentId = otherId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::output,
                                        .signalKind =
                                            otherDef->getOutputPortDescriptor()
                                                .signalKind,
                                        .index = otherOutIdx,
                                    },
                                .dst =
                                    {
                                        .componentId = simId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::input,
                                        .signalKind = inDesc.signalKind,
                                        .index = (int)inIdx,
                                    },
                        });
                    }
                }

                for (size_t outIdx = 0; outIdx < bundle.outputs.size();
                     ++outIdx) {
                    for (const auto &[otherId, otherInIdx] :
                         bundle.outputs[outIdx]) {
                        EdgeKey key{simId, (int)outIdx, otherId, otherInIdx};
                        if (hasRecordedEdge(key)) {
                            continue;
                        }
                        const auto otherDef =
                            sim.getComponentDefinition(otherId);
                        if (!otherDef) {
                            continue;
                        }
                        recordedEdges.push_back(key);
                        txnCtx.recordSimOp(SimTxnOp{
                            .type = SimOpType::deleteConnection,
                                .src =
                                    {
                                        .componentId = simId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::output,
                                        .signalKind = outDesc.signalKind,
                                        .index = (int)outIdx,
                                    },
                                .dst =
                                    {
                                        .componentId = otherId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::input,
                                        .signalKind =
                                            otherDef->getInputPortDescriptor()
                                                .signalKind,
                                        .index = otherInIdx,
                                    },
                        });
                    }
                }
            }

            for (const auto &simId : deletedSimIds) {
                if (const auto def = sim.getComponentDefinition(simId)) {
                    txnCtx.recordSimOp(SimTxnOp{
                        .type = SimOpType::removeComp,
                        .compId = simId,
                        .def = def->clone(),
                    });
                }
            }

            // Detach any deleted entity from surviving parents' Children sets.
            for (const auto &entId : toDelete) {
                auto it = idMap.find(entId);
                if (it == idMap.end() || !reg.valid(it->second)) {
                    continue;
                }
                auto *parent =
                    reg.try_get<Canvas::ECS::Comps::Parent>(it->second);
                if (!parent || toDelete.contains(parent->parentId)) {
                    continue;
                }
                auto parentIt = idMap.find(parent->parentId);
                if (parentIt == idMap.end() || !reg.valid(parentIt->second)) {
                    continue;
                }
                auto *parentChildren =
                    reg.try_get<Canvas::ECS::Comps::Children>(parentIt->second);
                if (parentChildren &&
                    parentChildren->children.contains(entId)) {
                    auto change =
                        txnCtx.initChange<Canvas::ECS::Comps::Children>(
                            parent->parentId, ChangeType::update);
                    parentChildren->children.erase(entId);
                    txnCtx.submitChange(change);
                }
            }

            // Capture and remove every component from each entity, removing Id
            // last so lookup stays valid for every component capture.
            for (const auto &entId : toDelete) {
                auto it = idMap.find(entId);
                if (it == idMap.end() || !reg.valid(it->second)) {
                    continue;
                }
                entt::entity ent = it->second;

                captureAndRemoveComp<Canvas::ECS::Comps::Transform>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Label>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Visibility>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Parent>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Children>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Port>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::PortStateCache>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::NodePins>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::ImageNode>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::SimEngineHandle>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::EntityHovered>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::ParentHovered>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Animations>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::MouseEvents>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Dragable>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Selected>(
                    txnCtx, reg, ent, entId);
                captureAndRemoveComp<Canvas::ECS::Comps::Id>(
                    txnCtx, reg, ent, entId);

                if (reg.orphan(ent)) {
                    reg.destroy(ent);
                }
            }

            for (const auto &simId : deletedSimIds) {
                sim.deleteComponent(simId);
            }

            txn->end(txnCtx);
        }
    } // namespace

    void ActionSubSystem::onInit() {
        clear();

        ActionDesc action1{
            .name = "scene.sel_all",
            .description = "Selects all the root entites in the active scene",
            .trigger = ActionTrigger::newTrigger()
                           .withMetaKey(MetaKey::ctrl)
                           .withKey(KeyCode::a)
                           .withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    reg.view<Canvas::ECS::Comps::Id>(
                           entt::exclude<Canvas::ECS::Comps::Parent>)
                        .each([&reg](entt::entity entity,
                                     const Canvas::ECS::Comps::Id &id) {
                            reg.emplace_or_replace<
                                Canvas::ECS::Comps::Selected>(entity);
                        });
                },
        };

        registerAction(action1);

        ActionDesc clearSelAction{
            .name = "scene.clear_sel",
            .description = "Clears selection in the active scene",
            .trigger = ActionTrigger::manual().withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    if (!ctx.sceneCtx.state) {
                        return;
                    }
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                },
        };

        registerAction(clearSelAction);

        ActionDesc delSelAction{
            .name = "scene.del_sel",
            .description =
                "Deletes selected entities and their children from the active "
                "scene",
            .trigger = ActionTrigger::newTrigger()
                           .withKey(KeyCode::del)
                           .withScope(ActionScope::scene),
            .executeCB = deleteSelectedEntities,
        };

        registerAction(delSelAction);

        registerAction(Actions::AddCompAction());
    }

    void ActionSubSystem::onDestroy() {
        clear();
    }

    bool ActionSubSystem::registerAction(const ActionDesc &action) {
        if (action.name.empty()) {
            BESS_ERROR("Action name cannot be empty");
            return false;
        }

        if (action.executeCB == nullptr) {
            BESS_ERROR("Action {} execute callback cannot be null",
                       action.name);
            return false;
        }

        if (m_actions.contains(action.name)) {
            BESS_ERROR("Action with name '{}' already exists", action.name);
            return false;
        }

        const uint64_t triggerHash = action.trigger.toUint64();

        if (m_actionMap.contains(triggerHash)) {
            BESS_ERROR("Action with trigger '{}' already exists", triggerHash);
            return false;
        }

        m_actions[action.name] = action;

        if (!action.trigger.manualTrigger) {
            m_actionMap[triggerHash] = action.executeCB;
            m_triggerToActionNameMap[triggerHash] = action.name;
        }

        return true;
    }

    bool ActionSubSystem::unregisterAction(const std::string &actionName) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return false;
        }

        const uint64_t triggerHash = it->second.trigger.toUint64();
        m_actionMap.erase(triggerHash);
        m_actions.erase(it);
        m_triggerToActionNameMap.erase(triggerHash);

        return true;
    }

    bool ActionSubSystem::executeAction(const std::string &actionName,
                                        ActionExecCtx ctx) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return false;
        }

        if (!it->second.executeCB) {
            BESS_ERROR("No callback found for action '{}'", actionName);
            return false;
        }

        it->second.executeCB(ctx); // Execute the callback
        return true;
    }

    bool ActionSubSystem::executeAction(uint64_t triggerHash,
                                        ActionExecCtx ctx) {
        auto cbIt = m_actionMap.find(triggerHash);
        if (cbIt == m_actionMap.end()) {
            return false;
        }

        cbIt->second(ctx); // Execute the callback
        return true;
    }

    bool ActionSubSystem::hasAction(const uint64_t &triggerHash) const {
        return m_actionMap.contains(triggerHash) &&
               m_triggerToActionNameMap.contains(triggerHash) &&
               m_actions.contains(m_triggerToActionNameMap.at(triggerHash));
    }

    bool ActionSubSystem::hasAction(const std::string &actionName) const {
        return m_actions.contains(actionName);
    }

    const ActionDesc *
    ActionSubSystem::getAction(const std::string &actionName) const {
        auto it = m_actions.find(actionName);
        if (it != m_actions.end()) {
            return &it->second;
        }
        return nullptr;
    }

    const HashMap<std::string, ActionDesc> &
    ActionSubSystem::getActions() const {
        return m_actions;
    }

    bool ActionSubSystem::hasScope(uint64_t triggerHash,
                                   ActionScope scope) const {
        auto it = m_triggerToActionNameMap.find(triggerHash);
        if (it == m_triggerToActionNameMap.end()) {
            return false;
        }

        const std::string &actionName = it->second;
        auto actionIt = m_actions.find(actionName);
        if (actionIt == m_actions.end()) {
            return false;
        }

        return actionIt->second.trigger.scope == scope;
    }

    ActionScope ActionSubSystem::getScope(uint64_t triggerHash) const {
        if (!hasAction(triggerHash)) {
            throw std::runtime_error("Action with trigger hash does not exist");
        }

        auto it = m_triggerToActionNameMap.find(triggerHash);

        const std::string &actionName = it->second;
        auto actionIt = m_actions.find(actionName);

        return actionIt->second.trigger.scope;
    }

    void ActionSubSystem::clear() {
        m_actions.clear();
        m_actionMap.clear();
        m_triggerToActionNameMap.clear();
    }

} // namespace Bess::Core::ActionSystem
