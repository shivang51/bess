#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "common/logger.h"

namespace Bess::Core::ActionSystem {
    namespace {
        void collectEntityWithChildren(Canvas::ISceneState &sceneState,
                                       entt::registry &reg,
                                       const UUID &entityId,
                                       OrderedSet<UUID> &outIds) {
            if (outIds.contains(entityId)) {
                return;
            }
            const entt::entity ent = sceneState.findEntity(entityId);
            if (ent == entt::null || !reg.valid(ent)) {
                return;
            }
            outIds.insert(entityId);

            if (auto *children =
                    reg.try_get<Canvas::ECS::Comps::Children>(ent)) {
                for (const auto &childId : children->children) {
                    collectEntityWithChildren(sceneState, reg, childId, outIds);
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

            auto &sceneState = *ctx.sceneCtx.state;
            auto &reg = sceneState.getRegistry();

            OrderedSet<UUID> toDelete;
            reg.view<Canvas::ECS::Comps::Selected, Canvas::ECS::Comps::Id>()
                .each([&](entt::entity,
                          const Canvas::ECS::Comps::Selected &,
                          const Canvas::ECS::Comps::Id &id) {
                    collectEntityWithChildren(sceneState, reg, id.id, toDelete);
                });

            if (toDelete.empty()) {
                return;
            }

            // Cascade-delete any Connection entities attached to ports being
            // deleted so no dangling wires remain.
            const OrderedSet<UUID> attachedConns =
                Canvas::ConnectionsV2::collectAttachedConnections(
                    sceneState, reg, toDelete);
            for (const UUID &connId : attachedConns) {
                toDelete.insert(connId);
            }

            auto txnCtx = txn->begin(ctx.sceneCtx.sceneId);
            auto &sim = sess->sim();

            // Record and delete simulation connections/components for deleted
            // SimEngineHandles so Undo restores exact UUIDs and wiring.
            HashSet<UUID> deletedSimIds;
            for (const auto &entId : toDelete) {
                const entt::entity ent = sceneState.findEntity(entId);
                if (ent == entt::null || !reg.valid(ent)) {
                    continue;
                }
                if (auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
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

            // Record standalone Connection deletions and detach deleted wires
            // from any surviving Port or ConnectionJoint adjacency list.
            std::vector<
                std::pair<::Bess::SimEngine::PortRef, ::Bess::SimEngine::PortRef>>
                standaloneSimDisconnections;
            for (const auto &entId : toDelete) {
                const entt::entity ent = sceneState.findEntity(entId);
                if (ent == entt::null || !reg.valid(ent)) {
                    continue;
                }
                const auto *conn =
                    reg.try_get<Canvas::ECS::Comps::Connection>(ent);
                if (!conn) {
                    continue;
                }

                const UUID sourcePortId = conn->sourcePortId != UUID::null
                                              ? conn->sourcePortId
                                              : conn->startPortId;
                const entt::entity sourceEnt =
                    sceneState.findEntity(sourcePortId);
                const entt::entity startEnt =
                    sceneState.findEntity(conn->startPortId);
                const entt::entity endEnt =
                    sceneState.findEntity(conn->endPortId);
                const auto *srcPort =
                    (sourceEnt != entt::null && reg.valid(sourceEnt))
                        ? reg.try_get<Canvas::ECS::Comps::Port>(sourceEnt)
                        : nullptr;
                const auto *dstPort =
                    (endEnt != entt::null && reg.valid(endEnt))
                        ? reg.try_get<Canvas::ECS::Comps::Port>(endEnt)
                        : nullptr;

                if (srcPort && dstPort) {
                    const EdgeKey key{srcPort->simId,
                                      srcPort->idx,
                                      dstPort->simId,
                                      dstPort->idx};
                    const auto srcRef =
                        Canvas::ConnectionsV2::makePortRef(*srcPort);
                    const auto dstRef =
                        Canvas::ConnectionsV2::makePortRef(*dstPort);
                    if (!hasRecordedEdge(key)) {
                        recordedEdges.push_back(key);
                        txnCtx.recordSimOp(SimTxnOp{
                            .type = SimOpType::deleteConnection,
                            .src = srcRef,
                            .dst = dstRef,
                        });
                    }
                    if (!deletedSimIds.contains(srcPort->simId) &&
                        !deletedSimIds.contains(dstPort->simId)) {
                        standaloneSimDisconnections.emplace_back(srcRef,
                                                                 dstRef);
                    }
                }

                auto detachFromPort = [&](entt::entity portEnt,
                                          const UUID &portId) {
                    if (portEnt == entt::null || !reg.valid(portEnt) ||
                        toDelete.contains(portId)) {
                        return;
                    }
                    auto *pc =
                        reg.try_get<Canvas::ECS::Comps::PortConnections>(
                            portEnt);
                    if (!pc || !pc->connections.contains(entId)) {
                        return;
                    }
                    auto change =
                        txnCtx.initChange<Canvas::ECS::Comps::PortConnections>(
                            portId, ChangeType::update);
                    pc->connections.erase(entId);
                    change.valPtr = pc;
                    txnCtx.submitChange(change);
                };

                if (startEnt != entt::null && reg.valid(startEnt) &&
                    !toDelete.contains(conn->startPortId)) {
                    if (auto *joint =
                            reg.try_get<Canvas::ECS::Comps::ConnectionJoint>(
                                startEnt)) {
                        if (joint->branchConnections.contains(entId)) {
                            auto change = txnCtx.initChange<
                                Canvas::ECS::Comps::ConnectionJoint>(
                                conn->startPortId, ChangeType::update);
                            joint->branchConnections.erase(entId);
                            change.valPtr = joint;
                            txnCtx.submitChange(change);
                        }
                    } else {
                        detachFromPort(startEnt, conn->startPortId);
                    }
                }
                detachFromPort(endEnt, conn->endPortId);
            }

            // Detach any deleted ConnectionJoint from its surviving host
            // Connection::joints set.
            for (const auto &entId : toDelete) {
                const entt::entity ent = sceneState.findEntity(entId);
                if (ent == entt::null || !reg.valid(ent)) {
                    continue;
                }
                const auto *joint =
                    reg.try_get<Canvas::ECS::Comps::ConnectionJoint>(ent);
                if (!joint || joint->hostConnectionId == UUID::null ||
                    toDelete.contains(joint->hostConnectionId)) {
                    continue;
                }
                const entt::entity hostEnt =
                    sceneState.findEntity(joint->hostConnectionId);
                if (hostEnt == entt::null || !reg.valid(hostEnt)) {
                    continue;
                }
                auto *hostConn =
                    reg.try_get<Canvas::ECS::Comps::Connection>(hostEnt);
                if (hostConn && hostConn->joints.contains(entId)) {
                    auto change =
                        txnCtx.initChange<Canvas::ECS::Comps::Connection>(
                            joint->hostConnectionId, ChangeType::update);
                    hostConn->joints.erase(entId);
                    change.valPtr = hostConn;
                    txnCtx.submitChange(change);
                }
            }

            // Detach any deleted entity from surviving parents' Children sets.
            for (const auto &entId : toDelete) {
                const entt::entity ent = sceneState.findEntity(entId);
                if (ent == entt::null || !reg.valid(ent)) {
                    continue;
                }
                auto *parent = reg.try_get<Canvas::ECS::Comps::Parent>(ent);
                if (!parent || toDelete.contains(parent->parentId)) {
                    continue;
                }
                const entt::entity parentEnt =
                    sceneState.findEntity(parent->parentId);
                if (parentEnt == entt::null || !reg.valid(parentEnt)) {
                    continue;
                }
                auto *parentChildren =
                    reg.try_get<Canvas::ECS::Comps::Children>(parentEnt);
                if (parentChildren &&
                    parentChildren->children.contains(entId)) {
                    auto change =
                        txnCtx.initChange<Canvas::ECS::Comps::Children>(
                            parent->parentId, ChangeType::update);
                    parentChildren->children.erase(entId);
                    change.valPtr = parentChildren;
                    txnCtx.submitChange(change);
                }
            }

            // Capture and remove every registered component dynamically via
            // ECS::Comps metadata, skipping non-persistent transient components
            // from undo capture (e.g. EntityHovered, caches, Animations) and
            // removing Id last so lookups stay valid.
            const auto &metas = Canvas::ECS::Comps::getAllComponentMetas();
            const uint32_t idTid =
                Canvas::ECS::Comps::getId<Canvas::ECS::Comps::Id>();

            for (const auto &entId : toDelete) {
                const entt::entity ent = sceneState.findEntity(entId);
                if (ent == entt::null || !reg.valid(ent)) {
                    continue;
                }

                if (auto *anim =
                        reg.try_get<Canvas::ECS::Comps::Animations>(ent)) {
                    for (auto &[_, sceneAnims] : anim->animations) {
                        for (auto &[__, clips] : sceneAnims) {
                            for (auto &clip : clips) {
                                if (clip) {
                                    clip->stop();
                                }
                            }
                        }
                    }
                }

                for (const auto &meta : metas) {
                    if (meta.id == idTid) {
                        continue;
                    }
                    if (!Canvas::ECS::Comps::hasCompByTId(meta.id, reg, ent)) {
                        continue;
                    }
                    if (meta.serializable) {
                        txnCtx.captureRemoveByTId(meta.id, entId, reg, ent);
                    }
                    Canvas::ECS::Comps::removeCompByTId(meta.id, reg, ent);
                }

                if (txnCtx.captureRemoveByTId(idTid, entId, reg, ent)) {
                    Canvas::ECS::Comps::removeCompByTId(idTid, reg, ent);
                }

                if (reg.orphan(ent)) {
                    reg.destroy(ent);
                }
            }

            for (const auto &[srcRef, dstRef] : standaloneSimDisconnections) {
                sim.deleteConnection(srcRef, dstRef);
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

        ActionDesc connectPortsAction{
            .name = "scene.connect_ports",
            .description = "Connects two ports in SimulationEngine and Scene V2",
            .trigger = ActionTrigger::manual().withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    if (!ctx.userData) {
                        return;
                    }
                    auto *data =
                        static_cast<Canvas::ConnectionsV2::ConnectPortsUserData *>(
                            ctx.userData);
                    auto sess = ctx.projCtx.projSession;
                    if (!sess) {
                        sess = GAppContext::getInstance()
                                   .getSubSystem<ProjectSession>();
                    }
                    if (!sess) {
                        return;
                    }
                    data->createdConnectionId =
                        Canvas::ConnectionsV2::connectPortEntities(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->portAId,
                            data->portBId,
                            data->routeMode);
                },
        };

        registerAction(connectPortsAction);

        ActionDesc toggleWireRouteAction{
            .name = "scene.toggle_wire_route",
            .description =
                "Toggles routing mode (orthogonal/bezier) for selected "
                "connections",
            .trigger = ActionTrigger::manual().withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    if (!ctx.sceneCtx.state) {
                        return;
                    }
                    auto sess = ctx.projCtx.projSession;
                    if (!sess) {
                        sess = GAppContext::getInstance()
                                   .getSubSystem<ProjectSession>();
                    }
                    if (!sess) {
                        return;
                    }
                    auto txn = sess->getSubSystem<ProjectTxV2>();
                    if (!txn) {
                        return;
                    }

                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto selView =
                        reg.view<Canvas::ECS::Comps::Selected,
                                 Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::Connection>();

                    TxnContext txnCtx = txn->begin(ctx.sceneCtx.sceneId);
                    selView.each(
                        [&](entt::entity connEnt,
                            const Canvas::ECS::Comps::Selected &,
                            const Canvas::ECS::Comps::Id &id,
                            Canvas::ECS::Comps::Connection &conn) {
                            std::vector<std::pair<UUID, glm::vec2>> prevJoints;
                            prevJoints.reserve(conn.joints.size());
                            for (const UUID &jointId : conn.joints) {
                                const entt::entity jointEnt =
                                    ctx.sceneCtx.state->findEntity(jointId);
                                if (jointEnt != entt::null &&
                                    reg.valid(jointEnt)) {
                                    const glm::vec3 p =
                                        Canvas::ConnectionsV2::getJointWorldPos(
                                            *ctx.sceneCtx.state, reg, jointEnt);
                                    prevJoints.emplace_back(
                                        jointId, glm::vec2(p.x, p.y));
                                }
                            }

                            auto change = txnCtx.initChange<
                                Canvas::ECS::Comps::Connection>(
                                id.id, ChangeType::update);
                            conn.routeMode =
                                conn.routeMode ==
                                        Canvas::ECS::Comps::WireRouteMode::
                                            orthogonal
                                    ? Canvas::ECS::Comps::WireRouteMode::bezier
                                    : Canvas::ECS::Comps::WireRouteMode::
                                          orthogonal;
                            conn.hasCustomSegments = false;
                            conn.segments.clear();
                            change.valPtr = &conn;
                            txnCtx.submitChange(change);

                            Canvas::ConnectionsV2::reprojectConnectionJoints(
                                *ctx.sceneCtx.state,
                                reg,
                                connEnt,
                                prevJoints,
                                &txnCtx);
                        });

                    txn->end(txnCtx);
                },
        };

        registerAction(toggleWireRouteAction);

        ActionDesc createJointAction{
            .name = "scene.create_joint",
            .description = "Creates a connection joint on a wire segment",
            .trigger = ActionTrigger::manual().withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    auto *data =
                        static_cast<Canvas::ConnectionsV2::CreateJointUserData *>(
                            ctx.userData);
                    if (!data) {
                        return;
                    }
                    auto sess = ctx.projCtx.projSession;
                    if (!sess) {
                        sess = GAppContext::getInstance()
                                   .getSubSystem<ProjectSession>();
                    }
                    if (!sess) {
                        return;
                    }
                    data->createdJointId =
                        Canvas::ConnectionsV2::createJointOnConnection(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->hostConnId,
                            data->segIdx,
                            data->t);
                },
        };

        registerAction(createJointAction);

        ActionDesc createJointAndConnectAction{
            .name = "scene.create_joint_and_connect",
            .description =
                "Creates a connection joint on a wire and branches to an input port",
            .trigger = ActionTrigger::manual().withScope(ActionScope::scene),
            .executeCB =
                [](ActionExecCtx ctx) {
                    auto *data =
                        static_cast<Canvas::ConnectionsV2::CreateJointUserData *>(
                            ctx.userData);
                    if (!data) {
                        return;
                    }
                    auto sess = ctx.projCtx.projSession;
                    if (!sess) {
                        sess = GAppContext::getInstance()
                                   .getSubSystem<ProjectSession>();
                    }
                    if (!sess) {
                        return;
                    }
                    const auto [jointId, connId] =
                        Canvas::ConnectionsV2::createJointAndConnect(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->hostConnId,
                            data->segIdx,
                            data->t,
                            data->inputPortId);
                    data->createdJointId = jointId;
                    data->createdConnectionId = connId;
                },
        };

        registerAction(createJointAndConnectAction);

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
