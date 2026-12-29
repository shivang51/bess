#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/layout_ops.h"
#include "bess_core/scene/module_ops.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/scene_clipboard.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/logger.h"
#include "dig_module_def.h"
#include "json/json.h"

#include <chrono>
#include <thread>

namespace Bess::Core::ActionSystem {
    namespace {
        using Canvas::Groups::computeGroupFrameBounds;
        using Canvas::Groups::kDefaultGroupPad;
        using Canvas::Groups::kGroupHeaderExtra;

        bool sameUuidSet(const OrderedSet<UUID> &a, const OrderedSet<UUID> &b) {
            if (a.size() != b.size()) {
                return false;
            }
            for (const UUID &id : a) {
                if (!b.contains(id)) {
                    return false;
                }
            }
            return true;
        }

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

        ActionResult deleteSelectedEntities(ActionExecCtx ctx) {
            if (!ctx.sceneCtx.state) {
                return ActionResult::failure("No active scene state");
            }

            auto sess = ctx.resolveSession();
            if (!sess) {
                return ActionResult::failure("No active project session");
            }

            auto txn = sess->getSubSystem<ProjectTx>();
            if (!txn) {
                return ActionResult::failure("ProjectTx subsystem unavailable");
            }

            auto &sceneState = *ctx.sceneCtx.state;
            auto &reg = sceneState.getRegistry();

            OrderedSet<UUID> toDelete;
            reg.view<Canvas::ECS::Comps::Selected, Canvas::ECS::Comps::Id>()
                .each([&](entt::entity ent,
                          const Canvas::ECS::Comps::Selected &,
                          const Canvas::ECS::Comps::Id &id) {
                    if (reg.all_of<Canvas::ECS::Comps::ModuleBoundary>(ent)) {
                        return;
                    }
                    collectEntityWithChildren(sceneState, reg, id.id, toDelete);
                });

            if (toDelete.empty()) {
                return ActionResult::failure("No entities selected");
            }

            // Cascade-delete any Connection entities attached to ports being
            // deleted so no dangling wires remain.
            const OrderedSet<UUID> attachedConns =
                Canvas::Connections::collectAttachedConnections(
                    sceneState, reg, toDelete);
            for (const UUID &connId : attachedConns) {
                toDelete.insert(connId);
            }

            auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
            auto &txnCtx = txnScope.ctx();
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
                                                .signalKindAt(otherOutIdx),
                                        .index = otherOutIdx,
                                    },
                                .dst =
                                    {
                                        .componentId = simId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::input,
                                        .signalKind = inDesc.signalKindAt(
                                            static_cast<int>(inIdx)),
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
                                        .signalKind = outDesc.signalKindAt(
                                            static_cast<int>(outIdx)),
                                        .index = (int)outIdx,
                                    },
                                .dst =
                                    {
                                        .componentId = otherId,
                                        .direction = ::Bess::SimEngine::
                                            PortDirection::input,
                                        .signalKind =
                                            otherDef->getInputPortDescriptor()
                                                .signalKindAt(otherInIdx),
                                        .index = otherInIdx,
                                    },
                        });
                    }
                }
            }

            for (const auto &simId : deletedSimIds) {
                if (const auto def = sim.getComponentDefinition(simId)) {
                    std::shared_ptr<::Bess::SimEngine::Drivers::CompDef>
                        defSnap;
                    if (const auto modDef = std::dynamic_pointer_cast<
                            ::Bess::SimEngine::ModuleDefinition>(def)) {
                        defSnap = modDef->shallowClone();
                    } else {
                        defSnap = def->clone();
                    }
                    std::vector<std::pair<int, ::Bess::SimEngine::PortState>>
                        initStates;
                    if (def->getBehaviorType() ==
                        ::Bess::SimEngine::ComponentBehaviorType::input) {
                        const auto outDesc = def->getOutputPortDescriptor();
                        for (size_t idx = 0; idx < outDesc.portCount(); ++idx) {
                            const int pIdx = static_cast<int>(idx);
                            initStates.emplace_back(
                                pIdx,
                                sim.getPortState(::Bess::SimEngine::PortRef{
                                    .componentId = simId,
                                    .direction =
                                        ::Bess::SimEngine::PortDirection::output,
                                    .signalKind = outDesc.signalKindAt(pIdx),
                                    .index = pIdx,
                                }));
                        }
                    }
                    std::vector<std::pair<int, ::Bess::SimEngine::PortState>>
                        initInputStates;
                    const auto inDesc = def->getInputPortDescriptor();
                    for (size_t idx = 0; idx < inDesc.portCount(); ++idx) {
                        const int pIdx = static_cast<int>(idx);
                        const auto kind = inDesc.signalKindAt(pIdx);
                        if (kind != ::Bess::SimEngine::SignalKind::scalar &&
                            kind != ::Bess::SimEngine::SignalKind::string) {
                            continue;
                        }
                        initInputStates.emplace_back(
                            pIdx,
                            sim.getPortState(::Bess::SimEngine::PortRef{
                                .componentId = simId,
                                .direction =
                                    ::Bess::SimEngine::PortDirection::input,
                                .signalKind = kind,
                                .index = pIdx,
                            }));
                    }
                    txnCtx.recordSimOp(SimTxnOp{
                        .type = SimOpType::removeComp,
                        .compId = simId,
                        .def = std::move(defSnap),
                        .initialOutputStates = std::move(initStates),
                        .initialInputStates = std::move(initInputStates),
                    });
                }
            }

            // Record standalone Connection deletions before detaching and
            // destroying all deleted ECS entities.
            std::vector<
                std::pair<::Bess::SimEngine::PortRef, ::Bess::SimEngine::PortRef>>
                standaloneSimDisconnections;
            OrderedSet<UUID> affectedParentNodes;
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
                        Canvas::Connections::makePortRef(*srcPort);
                    const auto dstRef =
                        Canvas::Connections::makePortRef(*dstPort);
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
            }

            Canvas::Modules::teardownModulesForDeletion(
                *sess, ctx.sceneCtx.sceneId, toDelete, txnCtx);

            // Prune deleted member UUIDs from surviving groups inside the same
            // transaction so Undo restores group membership cleanly.
            reg.view<Canvas::ECS::Comps::Id, Canvas::ECS::Comps::GroupNode>()
                .each([&](entt::entity,
                          const Canvas::ECS::Comps::Id &gId,
                          Canvas::ECS::Comps::GroupNode &group) {
                    if (toDelete.contains(gId.id) || group.memberIds.empty()) {
                        return;
                    }
                    bool removedAny = false;
                    for (const UUID &delId : toDelete) {
                        if (group.memberIds.contains(delId)) {
                            removedAny = true;
                            break;
                        }
                    }
                    if (!removedAny) {
                        return;
                    }
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::GroupNode>(
                        gId.id, ChangeType::update);
                    for (const UUID &delId : toDelete) {
                        group.memberIds.erase(delId);
                    }
                    ch.valPtr = &group;
                    txnCtx.submitChange(ch);
                });

            Canvas::Connections::detachAndDestroyEntities(
                sceneState, reg, toDelete, &txnCtx, &affectedParentNodes);

            for (const auto &[srcRef, dstRef] : standaloneSimDisconnections) {
                sim.deleteConnection(srcRef, dstRef);
            }

            for (const auto &simId : deletedSimIds) {
                sim.deleteComponent(simId);
            }

            // Auto-shrink trailing unused resizable ports on surviving nodes
            // whose wires were just removed.
            for (const UUID &parentId : affectedParentNodes) {
                const entt::entity parentEnt = sceneState.findEntity(parentId);
                if (parentEnt != entt::null && reg.valid(parentEnt)) {
                    Canvas::Slots::shrinkTrailingUnusedPorts(
                        *sess, ctx.sceneCtx.sceneId, sceneState, parentEnt, &txnCtx);
                }
            }

            txnScope.commit();
            return ActionResult::success(toDelete.size());
        }

        std::vector<std::pair<UUID, glm::vec2>>
        snapshotConnectionJointPositions(
            const Canvas::ISceneState &sceneState,
            entt::registry &reg,
            const Canvas::ECS::Comps::Connection &conn) {
            std::vector<std::pair<UUID, glm::vec2>> prevJoints;
            prevJoints.reserve(conn.joints.size());
            for (const UUID &jointId : conn.joints) {
                const entt::entity jointEnt = sceneState.findEntity(jointId);
                if (jointEnt != entt::null && reg.valid(jointEnt)) {
                    const glm::vec3 p =
                        Canvas::Connections::getJointWorldPos(
                            sceneState, reg, jointEnt);
                    prevJoints.emplace_back(jointId, glm::vec2(p.x, p.y));
                }
            }
            return prevJoints;
        }
    } // namespace

    std::shared_ptr<ProjectSession> ActionExecCtx::resolveSession() const {
        if (projCtx.projSession) {
            return projCtx.projSession;
        }
        return GAppContext::getInstance().getSubSystem<ProjectSession>();
    }

    void ActionSubSystem::onInit() {
        clear();

        ActionDesc selectAllAction{
            .name = "scene.sel_all",
            .description = "Selects all the root entities in the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::a)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    size_t count = 0;
                    reg.view<Canvas::ECS::Comps::Id>(
                           entt::exclude<Canvas::ECS::Comps::Parent>)
                        .each([&reg, &count](entt::entity entity,
                                             const Canvas::ECS::Comps::Id &) {
                            reg.emplace_or_replace<
                                Canvas::ECS::Comps::Selected>(entity);
                            ++count;
                        });
                    return ActionResult::success(count);
                },
        };

        registerAction(std::move(selectAllAction));

        ActionDesc clearSelAction{
            .name = "scene.clear_sel",
            .description = "Clears selection in the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    return ActionResult::success();
                },
        };

        registerAction(std::move(clearSelAction));

        ActionDesc delSelAction{
            .name = "scene.del_sel",
            .description =
                "Deletes selected entities and their children from the active "
                "scene",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withKey(KeyCode::del)
                        .withScope(ActionScope::scene),
                    ActionTrigger::newTrigger()
                        .withKey(KeyCode::backspace)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state) {
                        return false;
                    }
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto view = reg.view<Canvas::ECS::Comps::Selected,
                                         Canvas::ECS::Comps::Id>();
                    return view.begin() != view.end();
                },
            .executeCB = deleteSelectedEntities,
        };

        registerAction(std::move(delSelAction));

        ActionDesc connectPortsAction{
            .name = "scene.connect_ports",
            .description = "Connects two ports in SimulationEngine and Scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data = ctx.getPayload<
                        Canvas::Connections::ConnectPortsUserData>();
                    return data != nullptr && data->portAId != UUID::null &&
                           data->portBId != UUID::null &&
                           ctx.sceneCtx.state != nullptr &&
                           ctx.sceneCtx.sceneId != UUID::null &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data = ctx.getPayload<
                        Canvas::Connections::ConnectPortsUserData>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.connect_ports");
                    }
                    const UUID connId =
                        Canvas::Connections::connectPortEntities(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->portAId,
                            data->portBId,
                            data->routeMode,
                            data->adoptExistingSimEdge);
                    if (connId == UUID::null) {
                        return ActionResult::failure(
                            "Failed to connect ports");
                    }
                    return ActionResult::success(connId);
                },
        };

        registerAction(std::move(connectPortsAction));

        ActionDesc toggleWireRouteAction{
            .name = "scene.toggle_wire_route",
            .description =
                "Toggles routing mode (orthogonal/bezier) for selected "
                "connections",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state) {
                        return false;
                    }
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto view = reg.view<Canvas::ECS::Comps::Selected,
                                         Canvas::ECS::Comps::Id,
                                         Canvas::ECS::Comps::Connection>();
                    return view.begin() != view.end();
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    if (!ctx.sceneCtx.state) {
                        return ActionResult::failure("No active scene state");
                    }
                    auto sess = ctx.resolveSession();
                    if (!sess) {
                        return ActionResult::failure("No active project session");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto selView =
                        reg.view<Canvas::ECS::Comps::Selected,
                                 Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::Connection>();

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    size_t toggledCount = 0;
                    selView.each(
                        [&](entt::entity connEnt,
                            const Canvas::ECS::Comps::Selected &,
                            const Canvas::ECS::Comps::Id &id,
                            Canvas::ECS::Comps::Connection &conn) {
                            const auto prevJoints =
                                snapshotConnectionJointPositions(
                                    *ctx.sceneCtx.state, reg, conn);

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

                            Canvas::Connections::reprojectConnectionJoints(
                                *ctx.sceneCtx.state,
                                reg,
                                connEnt,
                                prevJoints,
                                &txnCtx);
                            ++toggledCount;
                        });

                    txnScope.commit();
                    return ActionResult::success(toggledCount);
                },
        };

        registerAction(std::move(toggleWireRouteAction));

        ActionDesc createJointAction{
            .name = "scene.create_joint",
            .description = "Creates a connection joint on a wire segment",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.getPayload<
                               Canvas::Connections::CreateJointUserData>() !=
                               nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data = ctx.getPayload<
                        Canvas::Connections::CreateJointUserData>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.create_joint");
                    }
                    const UUID jointId =
                        Canvas::Connections::createJointOnConnection(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->hostConnId,
                            data->segIdx,
                            data->t);
                    if (jointId == UUID::null) {
                        return ActionResult::failure("Failed to create joint");
                    }
                    return ActionResult::success(jointId);
                },
        };

        registerAction(std::move(createJointAction));

        ActionDesc createJointAndConnectAction{
            .name = "scene.create_joint_and_connect",
            .description =
                "Creates a connection joint on a wire and branches to an input port",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.getPayload<
                               Canvas::Connections::CreateJointUserData>() !=
                               nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data = ctx.getPayload<
                        Canvas::Connections::CreateJointUserData>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.create_joint_and_connect");
                    }
                    const auto [jointId, connId] =
                        Canvas::Connections::createJointAndConnect(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            data->hostConnId,
                            data->segIdx,
                            data->t,
                            data->inputPortId);
                    if (jointId == UUID::null || connId == UUID::null) {
                        return ActionResult::failure(
                            "Failed to create joint and branch connection");
                    }
                    return ActionResult::success(
                        Canvas::Connections::CreateJointAndConnectResult{
                            .jointId = jointId,
                            .connectionId = connId,
                        });
                },
        };

        registerAction(std::move(createJointAndConnectAction));

        auto resolveInputHandle =
            [](const ActionExecCtx &ctx,
               const UUID &entityId,
               int portIdx) -> const Canvas::ECS::Comps::SimEngineHandle * {
            if (!ctx.sceneCtx.state || entityId == UUID::null || portIdx < 0) {
                return nullptr;
            }
            const auto &reg = ctx.sceneCtx.state->getRegistry();
            const entt::entity ent = ctx.sceneCtx.state->findEntity(entityId);
            if (ent == entt::null || !reg.valid(ent)) {
                return nullptr;
            }
            const auto *handle =
                reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
            if (!handle || handle->simId == UUID::null || !handle->def) {
                return nullptr;
            }
            auto sess = ctx.resolveSession();
            const auto liveDef =
                sess ? sess->sim().getComponentDefinition(handle->simId)
                     : nullptr;
            const auto &effectiveDef = liveDef ? liveDef : handle->def;
            if (effectiveDef->getBehaviorType() !=
                ::Bess::SimEngine::ComponentBehaviorType::input) {
                return nullptr;
            }
            if (portIdx >=
                static_cast<int>(
                    effectiveDef->getOutputPortDescriptor().portCount())) {
                return nullptr;
            }
            return handle;
        };

        ActionDesc toggleInputAction{
            .name = "sim.toggle_input",
            .description = "Toggles an interactive input component's output port",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [resolveInputHandle](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::ToggleInputPayload>();
                    if (!data || !ctx.resolveSession()) {
                        return false;
                    }
                    return resolveInputHandle(ctx, data->entityId,
                                              data->portIdx) != nullptr;
                },
            .executeCB =
                [resolveInputHandle](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::ToggleInputPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for sim.toggle_input");
                    }
                    const auto *handle = resolveInputHandle(
                        ctx, data->entityId, data->portIdx);
                    if (!handle) {
                        return ActionResult::failure(
                            "Target entity is not a toggleable input");
                    }

                    auto &sim = sess->sim();
                    const auto liveDef =
                        sim.getComponentDefinition(handle->simId);
                    const auto &effectiveDef = liveDef ? liveDef : handle->def;
                    const auto kind = effectiveDef->getOutputPortDescriptor()
                                          .signalKindAt(data->portIdx);
                    const ::Bess::SimEngine::PortRef ref{
                        .componentId = handle->simId,
                        .direction = ::Bess::SimEngine::PortDirection::output,
                        .signalKind = kind,
                        .index = data->portIdx,
                    };
                    const auto current = sim.getPortState(ref);

                    if (kind == ::Bess::SimEngine::SignalKind::digital) {
                        const auto nextLogic =
                            current.getLogicState() ==
                                    ::Bess::SimEngine::LogicState::high
                                ? ::Bess::SimEngine::LogicState::low
                                : ::Bess::SimEngine::LogicState::high;
                        sim.setOutputPortState(
                            handle->simId, data->portIdx, nextLogic);
                        return ActionResult::success(
                            ::Bess::SimEngine::PortState::digital(nextLogic));
                    }

                    if (kind == ::Bess::SimEngine::SignalKind::scalar) {
                        const auto nextState =
                            ::Bess::SimEngine::PortState::scalar(
                                current.scalarValue == 0.0 ? 1.0 : 0.0);
                        sim.setOutputPortState(
                            handle->simId, data->portIdx, nextState);
                        return ActionResult::success(nextState);
                    }

                    return ActionResult::failure(
                        "Signal kind does not support toggle");
                },
        };

        registerAction(std::move(toggleInputAction));

        ActionDesc setInputStateAction{
            .name = "sim.set_input_state",
            .description = "Sets an input component's output port state",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [resolveInputHandle](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetInputStatePayload>();
                    if (!data || !ctx.resolveSession()) {
                        return false;
                    }
                    return resolveInputHandle(ctx, data->entityId,
                                              data->portIdx) != nullptr;
                },
            .executeCB =
                [resolveInputHandle](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetInputStatePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for sim.set_input_state");
                    }
                    const auto *handle = resolveInputHandle(
                        ctx, data->entityId, data->portIdx);
                    if (!handle) {
                        return ActionResult::failure(
                            "Target entity is not an input component");
                    }

                    sess->sim().setOutputPortState(
                        handle->simId, data->portIdx, data->state);
                    return ActionResult::success(data->state);
                },
        };

        registerAction(std::move(setInputStateAction));

        auto resolveEditableInputPortHandle =
            [](const ActionExecCtx &ctx,
               const UUID &entityId,
               int portIdx,
               ::Bess::SimEngine::SignalKind expectedKind)
            -> const Canvas::ECS::Comps::SimEngineHandle * {
            if (!ctx.sceneCtx.state || entityId == UUID::null || portIdx < 0) {
                return nullptr;
            }
            if (expectedKind != ::Bess::SimEngine::SignalKind::scalar &&
                expectedKind != ::Bess::SimEngine::SignalKind::string) {
                return nullptr;
            }
            const auto &reg = ctx.sceneCtx.state->getRegistry();
            const entt::entity ent = ctx.sceneCtx.state->findEntity(entityId);
            if (ent == entt::null || !reg.valid(ent)) {
                return nullptr;
            }
            const auto *handle =
                reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
            if (!handle || handle->simId == UUID::null || !handle->def) {
                return nullptr;
            }
            auto sess = ctx.resolveSession();
            const auto liveDef =
                sess ? sess->sim().getComponentDefinition(handle->simId)
                     : nullptr;
            const auto &effectiveDef = liveDef ? liveDef : handle->def;
            const auto inDesc = effectiveDef->getInputPortDescriptor();
            if (static_cast<size_t>(portIdx) >= inDesc.portCount() ||
                inDesc.signalKindAt(portIdx) != expectedKind) {
                return nullptr;
            }
            return handle;
        };

        ActionDesc setInputPortValueAction{
            .name = "sim.set_input_port_value",
            .description = "Sets a component's unconnected input port value",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [resolveEditableInputPortHandle](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetInputPortValuePayload>();
                    if (!data || !ctx.resolveSession()) {
                        return false;
                    }
                    return resolveEditableInputPortHandle(
                               ctx,
                               data->entityId,
                               data->portIdx,
                               data->state.signalKind) != nullptr;
                },
            .executeCB =
                [resolveEditableInputPortHandle](
                    ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetInputPortValuePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "sim.set_input_port_value");
                    }
                    const auto *handle = resolveEditableInputPortHandle(
                        ctx,
                        data->entityId,
                        data->portIdx,
                        data->state.signalKind);
                    if (!handle) {
                        return ActionResult::failure(
                            "Target input port does not accept this value");
                    }

                    sess->sim().setInputPortState(
                        handle->simId, data->portIdx, data->state);
                    return ActionResult::success(data->state);
                },
        };

        registerAction(std::move(setInputPortValueAction));

        ActionDesc addProbeAction{
            .name = "scene.add_probe",
            .description = "Adds a port probe to the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    if (!ctx.sceneCtx.state) {
                        return ActionResult::failure("No active scene state");
                    }
                    auto sess = ctx.resolveSession();
                    if (!sess) {
                        return ActionResult::failure("No active project session");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Actions::AddProbePayload payload;
                    if (const auto *in =
                            ctx.getPayload<Actions::AddProbePayload>()) {
                        payload = *in;
                    }
                    if (payload.name.empty()) {
                        payload.name = "Probe";
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    UUID targetPortId = UUID::null;
                    entt::entity targetPortEnt = entt::null;
                    if (payload.probedPortId != UUID::null) {
                        const entt::entity ent =
                            sceneState.findEntity(payload.probedPortId);
                        if (ent != entt::null && reg.valid(ent) &&
                            reg.all_of<Canvas::ECS::Comps::Port>(ent)) {
                            targetPortId = payload.probedPortId;
                            targetPortEnt = ent;
                        }
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    const entt::entity probeEnt = reg.create();
                    auto &idComp = reg.emplace<Canvas::ECS::Comps::Id>(probeEnt);
                    const UUID probeId = idComp.id;

                    auto &transform =
                        reg.emplace<Canvas::ECS::Comps::Transform>(
                            probeEnt,
                            glm::vec2(72.f, 24.f),
                            payload.pos,
                            0.f);
                    auto &label = reg.emplace<Canvas::ECS::Comps::Label>(
                        probeEnt, payload.name);
                    auto &dragable =
                        reg.emplace<Canvas::ECS::Comps::Dragable>(probeEnt);
                    auto &probe = reg.emplace<Canvas::ECS::Comps::PortProbe>(
                        probeEnt, targetPortId);
                    auto &hist =
                        reg.emplace<Canvas::ECS::Comps::PortProbeHistory>(
                            probeEnt);

                    auto recordCreate = [&]<typename TComp>(TComp &comp) {
                        auto ch = txnCtx.initChange<TComp>(
                            probeId, ChangeType::create);
                        ch.valPtr = &comp;
                        txnCtx.submitChange(ch);
                    };
                    recordCreate(idComp);
                    recordCreate(transform);
                    recordCreate(label);
                    recordCreate(dragable);
                    recordCreate(probe);

                    if (targetPortEnt != entt::null) {
                        if (const auto *cache =
                                reg.try_get<Canvas::ECS::Comps::PortStateCache>(
                                    targetPortEnt)) {
                            hist.samples.push_back(
                                Canvas::ECS::Comps::PortProbeSample{
                                    .time = cache->state.lastChangeTime,
                                    .state = cache->state,
                                });
                        }
                    }

                    txnScope.commit();
                    return ActionResult::success(probeId);
                },
        };

        registerAction(std::move(addProbeAction));

        ActionDesc attachProbeAction{
            .name = "scene.attach_probe",
            .description = "Attaches or detaches a port probe to a port",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::AttachProbePayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->probeId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity probeEnt =
                        ctx.sceneCtx.state->findEntity(data->probeId);
                    if (probeEnt == entt::null || !reg.valid(probeEnt) ||
                        !reg.all_of<Canvas::ECS::Comps::PortProbe>(probeEnt)) {
                        return false;
                    }
                    if (data->portId != UUID::null) {
                        const entt::entity portEnt =
                            ctx.sceneCtx.state->findEntity(data->portId);
                        if (portEnt == entt::null || !reg.valid(portEnt) ||
                            !reg.all_of<Canvas::ECS::Comps::Port>(portEnt)) {
                            return false;
                        }
                        const auto &port =
                            reg.get<Canvas::ECS::Comps::Port>(portEnt);
                        if (port.isResizeTrigger || port.idx < 0) {
                            return false;
                        }
                    }
                    return true;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::AttachProbePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.attach_probe");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity probeEnt =
                        sceneState.findEntity(data->probeId);
                    if (probeEnt == entt::null || !reg.valid(probeEnt) ||
                        !reg.all_of<Canvas::ECS::Comps::PortProbe>(probeEnt)) {
                        return ActionResult::failure("Probe entity not found");
                    }

                    entt::entity portEnt = entt::null;
                    if (data->portId != UUID::null) {
                        portEnt = sceneState.findEntity(data->portId);
                        if (portEnt == entt::null || !reg.valid(portEnt) ||
                            !reg.all_of<Canvas::ECS::Comps::Port>(portEnt)) {
                            return ActionResult::failure(
                                "Target port entity not found");
                        }
                        const auto &port =
                            reg.get<Canvas::ECS::Comps::Port>(portEnt);
                        if (port.isResizeTrigger || port.idx < 0) {
                            return ActionResult::failure(
                                "Cannot attach a probe to a resize trigger");
                        }
                    }

                    auto &probe =
                        reg.get<Canvas::ECS::Comps::PortProbe>(probeEnt);
                    if (probe.probedPortId != data->portId) {
                        auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                        auto &txnCtx = txnScope.ctx();
                        auto ch =
                            txnCtx.initChange<Canvas::ECS::Comps::PortProbe>(
                                data->probeId, ChangeType::update);
                        probe.probedPortId = data->portId;
                        ch.valPtr = &probe;
                        txnCtx.submitChange(ch);
                        txnScope.commit();
                    }

                    auto &hist =
                        reg.get_or_emplace<Canvas::ECS::Comps::PortProbeHistory>(
                            probeEnt);
                    hist.samples.clear();
                    if (portEnt != entt::null) {
                        if (const auto *cache =
                                reg.try_get<Canvas::ECS::Comps::PortStateCache>(
                                    portEnt)) {
                            hist.samples.push_back(
                                Canvas::ECS::Comps::PortProbeSample{
                                    .time = cache->state.lastChangeTime,
                                    .state = cache->state,
                                });
                        }
                    }

                    return ActionResult::success(data->portId);
                },
        };

        registerAction(std::move(attachProbeAction));

        ActionDesc renameEntityAction{
            .name = "scene.rename_entity",
            .description = "Renames a Scene entity label",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::RenameEntityPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::Label>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::RenameEntityPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.rename_entity");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::Label>(ent)) {
                        return ActionResult::failure("Entity label not found");
                    }

                    auto &label = reg.get<Canvas::ECS::Comps::Label>(ent);
                    if (label.text == data->name) {
                        return ActionResult::success(data->name);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::Label>(
                        data->entityId, ChangeType::update);
                    label.text = data->name;
                    ch.valPtr = &label;
                    txnCtx.submitChange(ch);
                    if (reg.all_of<Canvas::ECS::Comps::Module>(ent)) {
                        if (const auto *h = reg.try_get<
                                Canvas::ECS::Comps::SimEngineHandle>(ent);
                            h && h->simId != UUID::null) {
                            if (const auto def =
                                    sess->sim().getComponentDefinition(
                                        h->simId)) {
                                def->setName(label.text);
                            }
                        }
                    }
                    if (reg.all_of<Canvas::ECS::Comps::SimEngineHandle>(ent)) {
                        Canvas::Slots::relayoutNodePorts(
                            sceneState, reg, ent, &txnCtx);
                    }
                    if (reg.all_of<Canvas::ECS::Comps::Port>(ent)) {
                        if (const auto *parent =
                                reg.try_get<Canvas::ECS::Comps::Parent>(ent);
                            parent && parent->parentId != UUID::null) {
                            const entt::entity parentEnt =
                                sceneState.findEntity(parent->parentId);
                            if (parentEnt != entt::null &&
                                reg.valid(parentEnt) &&
                                reg.all_of<Canvas::ECS::Comps::SimEngineHandle>(
                                    parentEnt)) {
                                Canvas::Slots::relayoutNodePorts(
                                    sceneState, reg, parentEnt, &txnCtx);
                            }
                        }
                        Canvas::Modules::syncOuterModulePortLabel(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            ent,
                            label.text,
                            &txnCtx);
                        Canvas::Modules::syncInnerModulePortLabel(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            ent,
                            label.text,
                            &txnCtx);
                    }
                    txnScope.commit();
                    return ActionResult::success(label.text);
                },
        };
        registerAction(std::move(renameEntityAction));

        ActionDesc setTransformAction{
            .name = "scene.set_transform",
            .description = "Updates a Scene entity transform",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetTransformPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::Transform>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetTransformPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.set_transform");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::Transform>(ent)) {
                        return ActionResult::failure(
                            "Entity transform not found");
                    }

                    auto &tf = reg.get<Canvas::ECS::Comps::Transform>(ent);
                    const glm::vec2 nextScale =
                        data->scale.value_or(tf.scale);
                    const float nextRot = data->rotation.value_or(tf.rotation);
                    if (tf.position == data->position &&
                        tf.scale == nextScale && tf.rotation == nextRot) {
                        return ActionResult::success(tf.position);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::Transform>(
                        data->entityId, ChangeType::update);
                    tf.position = data->position;
                    tf.scale = nextScale;
                    tf.rotation = nextRot;
                    ch.valPtr = &tf;
                    txnCtx.submitChange(ch);
                    txnScope.commit();
                    return ActionResult::success(tf.position);
                },
        };
        registerAction(std::move(setTransformAction));

        ActionDesc setConnectionStyleAction{
            .name = "scene.set_connection_style",
            .description = "Updates Scene connection style and routing",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetConnectionStylePayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->connectionId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->connectionId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::Connection>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetConnectionStylePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.set_connection_style");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->connectionId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::Connection>(ent)) {
                        return ActionResult::failure("Connection not found");
                    }

                    auto &conn = reg.get<Canvas::ECS::Comps::Connection>(ent);
                    const auto nextMode =
                        data->routeMode.value_or(conn.routeMode);
                    const bool nextUseColor =
                        data->useCustomColor.value_or(conn.useCustomColor);
                    const glm::vec4 nextColor =
                        data->customColor.value_or(conn.customColor);
                    const bool modeChanged = conn.routeMode != nextMode;
                    const bool willResetSegs =
                        data->resetCustomSegments &&
                        (conn.hasCustomSegments || !conn.segments.empty());
                    const bool clearSegments =
                        data->resetCustomSegments || modeChanged;

                    if (!modeChanged && conn.useCustomColor == nextUseColor &&
                        conn.customColor == nextColor && !willResetSegs) {
                        return ActionResult::success(data->connectionId);
                    }

                    std::vector<std::pair<UUID, glm::vec2>> prevJoints;
                    if (modeChanged || willResetSegs) {
                        prevJoints = snapshotConnectionJointPositions(
                            sceneState, reg, conn);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::Connection>(
                        data->connectionId, ChangeType::update);
                    conn.routeMode = nextMode;
                    conn.useCustomColor = nextUseColor;
                    conn.customColor = nextColor;
                    if (clearSegments) {
                        conn.hasCustomSegments = false;
                        conn.segments.clear();
                    }
                    ch.valPtr = &conn;
                    txnCtx.submitChange(ch);

                    if (auto *cache =
                            reg.try_get<Canvas::ECS::Comps::ConnectionRouteCache>(
                                ent)) {
                        cache->valid = false;
                    }

                    if (modeChanged || willResetSegs) {
                        Canvas::Connections::reprojectConnectionJoints(
                            sceneState, reg, ent, prevJoints, &txnCtx);
                    }

                    txnScope.commit();
                    return ActionResult::success(data->connectionId);
                },
        };
        registerAction(std::move(setConnectionStyleAction));

        ActionDesc selectEntitiesAction{
            .name = "scene.select_entities",
            .description = "Updates Scene entity selection",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.getPayload<Actions::SelectEntitiesPayload>() !=
                               nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SelectEntitiesPayload>();
                    if (!data || !ctx.sceneCtx.state) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.select_entities");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    if (data->clearExisting) {
                        reg.clear<Canvas::ECS::Comps::Selected>();
                    }

                    size_t selectedCount = 0;
                    for (const UUID &id : data->entityIds) {
                        const entt::entity ent = sceneState.findEntity(id);
                        if (ent == entt::null || !reg.valid(ent)) {
                            continue;
                        }
                        if (data->toggle) {
                            if (reg.all_of<Canvas::ECS::Comps::Selected>(ent)) {
                                reg.remove<Canvas::ECS::Comps::Selected>(ent);
                            } else {
                                reg.emplace<Canvas::ECS::Comps::Selected>(ent);
                                ++selectedCount;
                            }
                        } else {
                            reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                                ent);
                            ++selectedCount;
                        }
                    }

                    return ActionResult::success(selectedCount);
                },
        };
        registerAction(std::move(selectEntitiesAction));

        ActionDesc resizePortSideAction{
            .name = "scene.resize_port_side",
            .description = "Grows or shrinks a resizable port group by one pin",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::ResizePortSidePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess ||
                        data->entityId == UUID::null || data->delta == 0) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return false;
                    }
                    const auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
                    if (!handle || handle->simId == UUID::null) {
                        return false;
                    }
                    const auto liveDef =
                        sess->sim().getComponentDefinition(handle->simId);
                    if (!liveDef) {
                        return false;
                    }
                    if (data->delta > 0) {
                        return Canvas::Slots::canGrowSide(
                            *liveDef,
                            data->direction,
                            static_cast<size_t>(data->delta));
                    }
                    return Canvas::Slots::canShrinkSide(
                        *ctx.sceneCtx.state,
                        reg,
                        ent,
                        data->direction,
                        data->allowDisconnect,
                        1,
                        static_cast<size_t>(-data->delta));
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::ResizePortSidePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess ||
                        data->entityId == UUID::null || data->delta == 0) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.resize_port_side");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return ActionResult::failure("Entity not found");
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    if (data->delta > 0) {
                        const UUID createdPortId =
                            Canvas::Slots::growPortSide(
                                *sess,
                                ctx.sceneCtx.sceneId,
                                sceneState,
                                ent,
                                data->direction,
                                &txnCtx,
                                static_cast<size_t>(data->delta));
                        if (createdPortId == UUID::null) {
                            txnScope.cancel();
                            return ActionResult::failure(
                                "Could not expand port group");
                        }
                        txnScope.commit();
                        return ActionResult::success(createdPortId);
                    }

                    const size_t steps = static_cast<size_t>(-data->delta);
                    for (size_t step = 0; step < steps; ++step) {
                        const bool shrank = Canvas::Slots::shrinkPortSide(
                            *sess,
                            ctx.sceneCtx.sceneId,
                            sceneState,
                            ent,
                            data->direction,
                            data->allowDisconnect,
                            1,
                            &txnCtx);
                        if (!shrank) {
                            txnScope.cancel();
                            return ActionResult::failure(
                                "Could not shrink port group");
                        }
                    }
                    txnScope.commit();
                    return ActionResult::success(data->entityId);
                },
        };
        registerAction(std::move(resizePortSideAction));

        auto hasCopyableSelection = [](const ActionExecCtx &ctx) -> bool {
            if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                return false;
            }
            const auto &reg = ctx.sceneCtx.state->getRegistry();
            auto view = reg.view<Canvas::ECS::Comps::Selected,
                                 Canvas::ECS::Comps::Id>();
            for (const entt::entity ent : view) {
                if (!reg.any_of<Canvas::ECS::Comps::Port,
                                Canvas::ECS::Comps::Connection,
                                Canvas::ECS::Comps::ConnectionJoint,
                                Canvas::ECS::Comps::ModuleBoundary>(ent)) {
                    return true;
                }
            }
            return false;
        };

        ActionDesc copyAction{
            .name = "scene.copy",
            .description = "Copies selected entities to the scene clipboard",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::c)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB = hasCopyableSelection,
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "No active scene state or project session");
                    }
                    const size_t count =
                        Canvas::SceneClipboard::instance().copySelection(
                            *sess, *ctx.sceneCtx.state);
                    if (count == 0) {
                        return ActionResult::failure("No entities selected");
                    }
                    return ActionResult::success(count);
                },
        };
        registerAction(std::move(copyAction));

        ActionDesc cutAction{
            .name = "scene.cut",
            .description =
                "Copies selected entities to the clipboard and deletes them",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::x)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB = hasCopyableSelection,
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "No active scene state or project session");
                    }
                    const size_t count =
                        Canvas::SceneClipboard::instance().copySelection(
                            *sess, *ctx.sceneCtx.state);
                    if (count == 0) {
                        return ActionResult::failure("No entities selected");
                    }
                    return deleteSelectedEntities(ctx);
                },
        };
        registerAction(std::move(cutAction));

        ActionDesc pasteAction{
            .name = "scene.paste",
            .description = "Pastes entities from the scene clipboard",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::v)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.resolveSession() != nullptr &&
                           !Canvas::SceneClipboard::instance().empty();
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "No active scene state or project session");
                    }
                    if (Canvas::SceneClipboard::instance().empty()) {
                        return ActionResult::failure("Clipboard is empty");
                    }
                    std::optional<glm::vec2> targetPos =
                        ctx.sceneCtx.mouseWorldPos;
                    if (const auto *payload =
                            ctx.getPayload<Actions::PasteEntitiesPayload>();
                        payload && payload->targetPos.has_value()) {
                        targetPos = payload->targetPos;
                    }
                    auto pastedIds = Canvas::SceneClipboard::instance().paste(
                        *sess,
                        ctx.sceneCtx.sceneId,
                        *ctx.sceneCtx.state,
                        targetPos);
                    if (pastedIds.empty()) {
                        return ActionResult::failure(
                            "Could not paste clipboard entities");
                    }
                    return ActionResult::success(std::move(pastedIds));
                },
        };
        registerAction(std::move(pasteAction));

        ActionDesc duplicateAction{
            .name = "scene.duplicate",
            .description = "Duplicates selected entities in place with offset",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::d)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB = hasCopyableSelection,
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "No active scene state or project session");
                    }
                    // Keep Ctrl+D on a local clipboard so it doesn't overwrite
                    // whatever the user copied with Ctrl+C.
                    Canvas::SceneClipboard localClip;
                    if (localClip.copySelection(*sess, *ctx.sceneCtx.state) ==
                        0) {
                        return ActionResult::failure("No entities selected");
                    }
                    std::optional<glm::vec2> targetPos =
                        ctx.sceneCtx.mouseWorldPos;
                    if (const auto *payload =
                            ctx.getPayload<Actions::PasteEntitiesPayload>();
                        payload && payload->targetPos.has_value()) {
                        targetPos = payload->targetPos;
                    }
                    auto pastedIds = localClip.paste(*sess,
                                                     ctx.sceneCtx.sceneId,
                                                     *ctx.sceneCtx.state,
                                                     targetPos);
                    if (pastedIds.empty()) {
                        return ActionResult::failure(
                            "Could not duplicate selected entities");
                    }
                    return ActionResult::success(std::move(pastedIds));
                },
        };
        registerAction(std::move(duplicateAction));

        ActionDesc createModuleAction{
            .name = "scene.create_module",
            .description = "Creates a new empty module in the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.sceneCtx.sceneId != UUID::null &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state ||
                        ctx.sceneCtx.sceneId == UUID::null || !sess) {
                        return ActionResult::failure(
                            "No active scene or project session");
                    }
                    glm::vec3 pos{0.f, 0.f, 0.f};
                    std::string name = "New Module";
                    if (const auto *payload =
                            ctx.getPayload<Actions::CreateModulePayload>()) {
                        pos = payload->pos;
                        if (!payload->name.empty()) {
                            name = payload->name;
                        }
                    }
                    const UUID modId = Canvas::Modules::createEmptyModule(
                        *sess, ctx.sceneCtx.sceneId, pos, name);
                    if (modId == UUID::null) {
                        return ActionResult::failure(
                            "Failed to create empty module");
                    }
                    return ActionResult::success(modId);
                },
        };
        registerAction(std::move(createModuleAction));

        ActionDesc createModuleFromSelAction{
            .name = "scene.create_module_from_selection",
            .description =
                "Wraps the selected entities and internal wires into a module",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::m)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB = hasCopyableSelection,
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state ||
                        ctx.sceneCtx.sceneId == UUID::null || !sess) {
                        return ActionResult::failure(
                            "No active scene or project session");
                    }
                    std::string name = "New Module";
                    if (const auto *payload = ctx.getPayload<
                            Actions::CreateModuleFromSelectionPayload>();
                        payload && !payload->name.empty()) {
                        name = payload->name;
                    }
                    const UUID modId =
                        Canvas::Modules::createModuleFromSelection(
                            *sess, ctx.sceneCtx.sceneId, name);
                    if (modId == UUID::null) {
                        return ActionResult::failure(
                            "Could not wrap selection into a module");
                    }
                    return ActionResult::success(modId);
                },
        };
        registerAction(std::move(createModuleFromSelAction));

        ActionDesc enterModuleAction{
            .name = "scene.enter_module",
            .description = "Opens a Module entity's inner scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *payload =
                        ctx.getPayload<Actions::EnterModulePayload>();
                    auto sess = ctx.resolveSession();
                    if (!payload || !ctx.sceneCtx.state || !sess ||
                        payload->moduleEntityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(payload->moduleEntityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return false;
                    }
                    const auto *mod = reg.try_get<Canvas::ECS::Comps::Module>(ent);
                    return mod && mod->innerSceneId != UUID::null &&
                           sess->scenes().getSceneWithId(mod->innerSceneId) !=
                               nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *payload =
                        ctx.getPayload<Actions::EnterModulePayload>();
                    auto sess = ctx.resolveSession();
                    if (!payload || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for scene.enter_module");
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(payload->moduleEntityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return ActionResult::failure("Module entity not found");
                    }
                    const auto *mod = reg.try_get<Canvas::ECS::Comps::Module>(ent);
                    if (!mod || mod->innerSceneId == UUID::null ||
                        !sess->scenes().getSceneWithId(mod->innerSceneId)) {
                        return ActionResult::failure("Module scene not found");
                    }
                    sess->scenes().setActiveSceneId(mod->innerSceneId);
                    return ActionResult::success(mod->innerSceneId);
                },
        };
        registerAction(std::move(enterModuleAction));

        ActionDesc exitModuleAction{
            .name = "scene.exit_module",
            .description = "Returns to the parent scene of the active module",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::alt)
                        .withKey(KeyCode::arrowUp)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    auto sess = ctx.resolveSession();
                    if (!sess) {
                        return false;
                    }
                    const auto active = sess->scenes().getActiveScene();
                    return active && !active->isRootScene() &&
                           sess->scenes().getSceneWithId(
                               active->getParentSceneId()) != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!sess) {
                        return ActionResult::failure("No active project session");
                    }
                    const auto active = sess->scenes().getActiveScene();
                    if (!active || active->isRootScene()) {
                        return ActionResult::failure("Already at root scene");
                    }
                    const UUID parentId = active->getParentSceneId();
                    if (!sess->scenes().getSceneWithId(parentId)) {
                        return ActionResult::failure("Parent scene not found");
                    }
                    sess->scenes().setActiveSceneId(parentId);
                    return ActionResult::success(parentId);
                },
        };
        registerAction(std::move(exitModuleAction));

        ActionDesc openSceneAction{
            .name = "scene.open_scene",
            .description = "Activates a registered scene by ID",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *payload =
                        ctx.getPayload<Actions::OpenScenePayload>();
                    auto sess = ctx.resolveSession();
                    return payload && sess &&
                           payload->sceneId != UUID::null &&
                           sess->scenes().getSceneWithId(payload->sceneId) !=
                               nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *payload =
                        ctx.getPayload<Actions::OpenScenePayload>();
                    auto sess = ctx.resolveSession();
                    if (!payload || !sess || payload->sceneId == UUID::null ||
                        !sess->scenes().getSceneWithId(payload->sceneId)) {
                        return ActionResult::failure("Target scene not found");
                    }
                    sess->scenes().setActiveSceneId(payload->sceneId);
                    return ActionResult::success(payload->sceneId);
                },
        };
        registerAction(std::move(openSceneAction));

        ActionDesc selectNetAction{
            .name = "scene.select_net",
            .description = "Selects all nodes, wires, and joints connected to "
                           "the current selection",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto selView = reg.view<Canvas::ECS::Comps::Selected>();
                    for (const auto ent : selView) {
                        if (reg.any_of<Canvas::ECS::Comps::SimEngineHandle,
                                       Canvas::ECS::Comps::Connection,
                                       Canvas::ECS::Comps::ConnectionJoint>(
                                ent)) {
                            return true;
                        }
                    }
                    return false;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.select_net");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    // Build sim-node adjacency across active scene wires so
                    // Select Net works for both digital and math circuits even
                    // when simulation is stopped.
                    HashMap<UUID, std::vector<UUID>> nodeNeighbors;
                    HashMap<UUID, std::vector<UUID>> nodeWires;

                    auto ownerNodeOfPort = [&](const UUID &portId) -> UUID {
                        const entt::entity pEnt = sceneState.findEntity(portId);
                        if (pEnt == entt::null || !reg.valid(pEnt)) {
                            return UUID::null;
                        }
                        if (const auto *par =
                                reg.try_get<Canvas::ECS::Comps::Parent>(pEnt)) {
                            return par->parentId;
                        }
                        return UUID::null;
                    };

                    reg.view<Canvas::ECS::Comps::Id,
                             Canvas::ECS::Comps::Connection>()
                        .each([&](entt::entity,
                                  const Canvas::ECS::Comps::Id &cId,
                                  const Canvas::ECS::Comps::Connection &conn) {
                            const UUID srcPortId =
                                conn.sourcePortId != UUID::null
                                    ? conn.sourcePortId
                                    : conn.startPortId;
                            const UUID a = ownerNodeOfPort(srcPortId);
                            const UUID b = ownerNodeOfPort(conn.endPortId);
                            if (a != UUID::null) {
                                nodeWires[a].push_back(cId.id);
                            }
                            if (b != UUID::null && b != a) {
                                nodeWires[b].push_back(cId.id);
                            }
                            if (a != UUID::null && b != UUID::null && a != b) {
                                nodeNeighbors[a].push_back(b);
                                nodeNeighbors[b].push_back(a);
                            }
                        });

                    OrderedSet<UUID> visitedNodes;
                    std::vector<UUID> frontier;

                    auto enqueueNode = [&](const UUID &nodeId) {
                        if (nodeId != UUID::null &&
                            !visitedNodes.contains(nodeId)) {
                            visitedNodes.insert(nodeId);
                            frontier.push_back(nodeId);
                        }
                    };

                    reg.view<Canvas::ECS::Comps::Selected,
                             Canvas::ECS::Comps::Id>()
                        .each([&](entt::entity ent,
                                  const Canvas::ECS::Comps::Selected &,
                                  const Canvas::ECS::Comps::Id &id) {
                            if (reg.all_of<Canvas::ECS::Comps::SimEngineHandle>(
                                    ent)) {
                                enqueueNode(id.id);
                            } else if (const auto *conn = reg.try_get<
                                           Canvas::ECS::Comps::Connection>(
                                           ent)) {
                                const UUID srcPortId =
                                    conn->sourcePortId != UUID::null
                                        ? conn->sourcePortId
                                        : conn->startPortId;
                                enqueueNode(ownerNodeOfPort(srcPortId));
                                enqueueNode(ownerNodeOfPort(conn->endPortId));
                            } else if (const auto *joint = reg.try_get<
                                           Canvas::ECS::Comps::ConnectionJoint>(
                                           ent)) {
                                enqueueNode(
                                    ownerNodeOfPort(joint->sourcePortId));
                            }
                        });

                    // Also merge SimEngine net members when available.
                    HashMap<UUID, UUID> simToEnt;
                    reg.view<Canvas::ECS::Comps::Id,
                             Canvas::ECS::Comps::SimEngineHandle>()
                        .each([&](entt::entity,
                                  const Canvas::ECS::Comps::Id &id,
                                  const Canvas::ECS::Comps::SimEngineHandle &h) {
                            if (h.simId != UUID::null) {
                                simToEnt[h.simId] = id.id;
                            }
                        });

                    const auto &nets = sess->sim().getNetsMap();
                    for (size_t head = 0; head < frontier.size(); ++head) {
                        const UUID cur = frontier[head];
                        if (const auto it = nodeNeighbors.find(cur);
                            it != nodeNeighbors.end()) {
                            for (const UUID &nbr : it->second) {
                                enqueueNode(nbr);
                            }
                        }
                        const entt::entity curEnt = sceneState.findEntity(cur);
                        if (curEnt != entt::null && reg.valid(curEnt)) {
                            if (const auto *h = reg.try_get<
                                    Canvas::ECS::Comps::SimEngineHandle>(
                                    curEnt);
                                h && h->simId != UUID::null) {
                                for (const auto &[netId, net] : nets) {
                                    (void)netId;
                                    const auto &comps = net.getComponents();
                                    if (std::ranges::find(comps, h->simId) ==
                                        comps.end()) {
                                        continue;
                                    }
                                    for (const UUID &peerSim : comps) {
                                        if (const auto pIt =
                                                simToEnt.find(peerSim);
                                            pIt != simToEnt.end()) {
                                            enqueueNode(pIt->second);
                                        }
                                    }
                                }
                            }
                        }
                    }

                    OrderedSet<UUID> toSelect = visitedNodes;
                    for (const UUID &nodeId : visitedNodes) {
                        if (const auto wIt = nodeWires.find(nodeId);
                            wIt != nodeWires.end()) {
                            for (const UUID &wireId : wIt->second) {
                                toSelect.insert(wireId);
                                const entt::entity wEnt =
                                    sceneState.findEntity(wireId);
                                if (wEnt != entt::null && reg.valid(wEnt)) {
                                    if (const auto *conn = reg.try_get<
                                            Canvas::ECS::Comps::Connection>(
                                            wEnt)) {
                                        for (const UUID &jId : conn->joints) {
                                            toSelect.insert(jId);
                                        }
                                    }
                                }
                            }
                        }
                    }

                    for (const UUID &selId : toSelect) {
                        const entt::entity ent = sceneState.findEntity(selId);
                        if (ent != entt::null && reg.valid(ent)) {
                            reg.emplace_or_replace<
                                Canvas::ECS::Comps::Selected>(ent);
                        }
                    }
                    return ActionResult::success(toSelect.size());
                },
        };
        registerAction(std::move(selectNetAction));

        ActionDesc addTextAction{
            .name = "scene.add_text",
            .description = "Adds a text annotation to the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.add_text");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Actions::AddTextPayload payload;
                    if (const auto *in =
                            ctx.getPayload<Actions::AddTextPayload>()) {
                        payload = *in;
                    }
                    if (payload.text.empty()) {
                        payload.text = "New Text";
                    }
                    payload.fontSize = std::clamp(payload.fontSize, 6.f, 96.f);

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    const entt::entity ent = reg.create();
                    auto &idComp = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                    const UUID entId = idComp.id;
                    auto &lblComp = reg.emplace<Canvas::ECS::Comps::Label>(
                        ent, payload.text);
                    auto &dragComp =
                        reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
                    auto &tfComp = reg.emplace<Canvas::ECS::Comps::Transform>(
                        ent,
                        glm::vec2(84.f, payload.fontSize + 10.f),
                        glm::vec3(payload.pos.x, payload.pos.y, 0.05f),
                        0.f);
                    auto &txtComp = reg.emplace<Canvas::ECS::Comps::TextNode>(
                        ent,
                        Canvas::ECS::Comps::TextNode{
                            .text = payload.text,
                            .fontSize = payload.fontSize,
                            .color = glm::vec4(1.f),
                            .useThemeColor = true,
                        });

                    auto recordCreate = [&]<typename TComp>(TComp &comp) {
                        auto ch = txnCtx.initChange<TComp>(entId,
                                                           ChangeType::create);
                        ch.valPtr = &comp;
                        txnCtx.submitChange(ch);
                    };
                    recordCreate(idComp);
                    recordCreate(lblComp);
                    recordCreate(dragComp);
                    recordCreate(tfComp);
                    recordCreate(txtComp);

                    txnScope.commit();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
                    return ActionResult::success(entId);
                },
        };
        registerAction(std::move(addTextAction));

        ActionDesc setTextStyleAction{
            .name = "scene.set_text_style",
            .description = "Updates text content, size, or color of a TextNode",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetTextStylePayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::TextNode>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetTextStylePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.set_text_style");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::TextNode>(ent)) {
                        return ActionResult::failure("Text entity not found");
                    }

                    auto &txt = reg.get<Canvas::ECS::Comps::TextNode>(ent);
                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::TextNode>(
                        data->entityId, ChangeType::update);
                    if (data->text.has_value()) {
                        txt.text = *data->text;
                    }
                    if (data->fontSize.has_value()) {
                        txt.fontSize = std::clamp(*data->fontSize, 6.f, 96.f);
                    }
                    if (data->useThemeColor.has_value()) {
                        txt.useThemeColor = *data->useThemeColor;
                    }
                    if (data->color.has_value()) {
                        txt.color = *data->color;
                    }
                    ch.valPtr = &txt;
                    txnCtx.submitChange(ch);

                    if (data->text.has_value()) {
                        if (auto *lbl =
                                reg.try_get<Canvas::ECS::Comps::Label>(ent)) {
                            auto lch =
                                txnCtx.initChange<Canvas::ECS::Comps::Label>(
                                    data->entityId, ChangeType::update);
                            lbl->text = txt.text.empty() ? "Text" : txt.text;
                            lch.valPtr = lbl;
                            txnCtx.submitChange(lch);
                        }
                    }

                    txnScope.commit();
                    return ActionResult::success(data->entityId);
                },
        };
        registerAction(std::move(setTextStyleAction));

        ActionDesc addGroupAction{
            .name = "scene.add_group",
            .description = "Adds a visual group frame around selection or at a "
                           "position",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl)
                        .withKey(KeyCode::g)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    // Explicit payloads may create empty groups; keyboard
                    // triggers require at least one groupable selected item.
                    if (ctx.getPayload<Actions::AddGroupPayload>() != nullptr) {
                        return true;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto selView = reg.view<Canvas::ECS::Comps::Selected>();
                    for (const auto ent : selView) {
                        if (Canvas::Groups::isGroupableEntity(reg, ent)) {
                            return true;
                        }
                    }
                    return false;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.add_group");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Actions::AddGroupPayload payload;
                    if (const auto *in =
                            ctx.getPayload<Actions::AddGroupPayload>()) {
                        payload = *in;
                    }
                    if (payload.name.empty()) {
                        payload.name = "Group";
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    OrderedSet<UUID> members;
                    auto tryAddMember = [&](const UUID &mId) {
                        const entt::entity mEnt = sceneState.findEntity(mId);
                        if (!Canvas::Groups::isGroupableEntity(reg, mEnt)) {
                            return;
                        }
                        members.insert(mId);
                    };

                    for (const UUID &mId : payload.memberIds) {
                        tryAddMember(mId);
                    }
                    if (members.empty() && payload.wrapSelectionIfEmpty) {
                        reg.view<Canvas::ECS::Comps::Selected,
                                 Canvas::ECS::Comps::Id>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Selected &,
                                      const Canvas::ECS::Comps::Id &id) {
                                tryAddMember(id.id);
                            });
                    }

                    members = Canvas::Groups::pruneRedundantDescendants(
                        sceneState, reg, members);

                    // If every member belongs to the same existing parent group
                    // (and that parent is not itself being grouped), place the
                    // new sub-group inside that parent group.
                    UUID commonParentId = UUID::null;
                    if (!members.empty()) {
                        bool first = true;
                        for (const UUID &mId : members) {
                            const UUID pId = Canvas::Groups::findParentGroup(
                                sceneState, reg, mId);
                            if (first) {
                                commonParentId = pId;
                                first = false;
                            } else if (pId != commonParentId) {
                                commonParentId = UUID::null;
                                break;
                            }
                        }
                        if (commonParentId != UUID::null &&
                            members.contains(commonParentId)) {
                            commonParentId = UUID::null;
                        }
                    }

                    Canvas::Groups::updateAllGroupBounds(sceneState, reg);
                    const auto [framePos, frameScale] = computeGroupFrameBounds(
                        sceneState,
                        reg,
                        members,
                        kDefaultGroupPad,
                        {payload.pos.x, payload.pos.y});

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    const entt::entity ent = reg.create();
                    auto &idComp = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                    const UUID entId = idComp.id;

                    // Keep single-folder membership by removing newly grouped
                    // members from any existing group inside the same undo step
                    // (and linking into commonParentId if sub-grouping).
                    if (!members.empty()) {
                        reg.view<Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::GroupNode>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Id &gId,
                                      Canvas::ECS::Comps::GroupNode &existing) {
                                bool changedExisting = false;
                                for (const UUID &mId : members) {
                                    if (existing.memberIds.contains(mId)) {
                                        changedExisting = true;
                                        break;
                                    }
                                }
                                if (!changedExisting) {
                                    return;
                                }
                                auto ch = txnCtx.initChange<
                                    Canvas::ECS::Comps::GroupNode>(
                                    gId.id, ChangeType::update);
                                for (const UUID &mId : members) {
                                    existing.memberIds.erase(mId);
                                }
                                if (gId.id == commonParentId) {
                                    existing.memberIds.insert(entId);
                                }
                                ch.valPtr = &existing;
                                txnCtx.submitChange(ch);
                            });
                    }

                    auto &lblComp = reg.emplace<Canvas::ECS::Comps::Label>(
                        ent, payload.name);
                    auto &dragComp =
                        reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
                    auto &tfComp = reg.emplace<Canvas::ECS::Comps::Transform>(
                        ent,
                        frameScale,
                        glm::vec3(framePos.x, framePos.y, -0.70f),
                        0.f);
                    auto &groupComp = reg.emplace<Canvas::ECS::Comps::GroupNode>(
                        ent,
                        Canvas::ECS::Comps::GroupNode{
                            .padding = kDefaultGroupPad,
                            .memberIds = std::move(members),
                        });

                    auto recordCreate = [&]<typename TComp>(TComp &comp) {
                        auto ch = txnCtx.initChange<TComp>(entId,
                                                           ChangeType::create);
                        ch.valPtr = &comp;
                        txnCtx.submitChange(ch);
                    };
                    recordCreate(idComp);
                    recordCreate(lblComp);
                    recordCreate(dragComp);
                    recordCreate(tfComp);
                    recordCreate(groupComp);

                    txnScope.commit();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
                    return ActionResult::success(entId);
                },
        };
        registerAction(std::move(addGroupAction));

        ActionDesc groupOnNetsAction{
            .name = "scene.group_on_nets",
            .description =
                "Groups connected simulation components into net groups",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto connView = reg.view<Canvas::ECS::Comps::Connection>();
                    return connView.begin() != connView.end();
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.group_on_nets");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    OrderedSet<UUID> candidateNodes;
                    auto simView = reg.view<Canvas::ECS::Comps::Id,
                                            Canvas::ECS::Comps::SimEngineHandle>(
                        entt::exclude<Canvas::ECS::Comps::Parent,
                                      Canvas::ECS::Comps::ModuleBoundary>);
                    for (const entt::entity ent : simView) {
                        candidateNodes.insert(
                            simView.get<Canvas::ECS::Comps::Id>(ent).id);
                    }
                    if (candidateNodes.size() < 2) {
                        return ActionResult::success(static_cast<size_t>(0));
                    }

                    auto ownerNodeOfPort = [&](const UUID &portId) -> UUID {
                        const entt::entity pEnt = sceneState.findEntity(portId);
                        if (pEnt == entt::null || !reg.valid(pEnt)) {
                            return UUID::null;
                        }
                        if (const auto *par =
                                reg.try_get<Canvas::ECS::Comps::Parent>(pEnt);
                            par && candidateNodes.contains(par->parentId)) {
                            return par->parentId;
                        }
                        return UUID::null;
                    };

                    HashMap<UUID, std::vector<UUID>> adjacency;
                    reg.view<Canvas::ECS::Comps::Connection>().each(
                        [&](entt::entity,
                            const Canvas::ECS::Comps::Connection &conn) {
                            const UUID srcPortId =
                                conn.sourcePortId != UUID::null
                                    ? conn.sourcePortId
                                    : conn.startPortId;
                            const UUID a = ownerNodeOfPort(srcPortId);
                            const UUID b = ownerNodeOfPort(conn.endPortId);
                            if (a != UUID::null && b != UUID::null && a != b) {
                                adjacency[a].push_back(b);
                                adjacency[b].push_back(a);
                            }
                        });

                    // Partition connected simulation nodes into deterministic
                    // nets (connected components of size >= 2).
                    std::vector<UUID> sortedCandidates(candidateNodes.begin(),
                                                       candidateNodes.end());
                    std::ranges::sort(
                        sortedCandidates, [](const UUID &a, const UUID &b) {
                            return static_cast<uint64_t>(a) <
                                   static_cast<uint64_t>(b);
                        });

                    OrderedSet<UUID> visited;
                    std::vector<OrderedSet<UUID>> nets;
                    OrderedSet<UUID> allAssignedMembers;

                    for (const UUID &startId : sortedCandidates) {
                        if (visited.contains(startId) ||
                            !adjacency.contains(startId)) {
                            continue;
                        }

                        std::vector<UUID> queue{startId};
                        visited.insert(startId);
                        std::vector<UUID> compMembers;
                        for (size_t q = 0; q < queue.size(); ++q) {
                            const UUID cur = queue[q];
                            compMembers.push_back(cur);
                            if (const auto it = adjacency.find(cur);
                                it != adjacency.end()) {
                                for (const UUID &nbr : it->second) {
                                    if (!visited.contains(nbr)) {
                                        visited.insert(nbr);
                                        queue.push_back(nbr);
                                    }
                                }
                            }
                        }

                        if (compMembers.size() < 2) {
                            continue;
                        }

                        std::ranges::sort(
                            compMembers, [](const UUID &a, const UUID &b) {
                                return static_cast<uint64_t>(a) <
                                       static_cast<uint64_t>(b);
                            });
                        OrderedSet<UUID> memberSet;
                        for (const UUID &mId : compMembers) {
                            memberSet.insert(mId);
                            allAssignedMembers.insert(mId);
                        }
                        nets.push_back(std::move(memberSet));
                    }

                    if (nets.empty()) {
                        return ActionResult::success(static_cast<size_t>(0));
                    }

                    // Inspect existing groups so we can strip reassigned
                    // members and reuse groups that become (or already are)
                    // empty, updating each group at most once in ProjectTx.
                    struct ExistingGroupPlan {
                        entt::entity ent = entt::null;
                        UUID id = UUID::null;
                        OrderedSet<UUID> remainingMembers;
                        bool hadAssignedMember = false;
                        bool reusable = false;
                    };

                    std::vector<ExistingGroupPlan> existingGroups;
                    reg.view<Canvas::ECS::Comps::Id,
                             Canvas::ECS::Comps::GroupNode>()
                        .each([&](entt::entity gEnt,
                                  const Canvas::ECS::Comps::Id &gId,
                                  const Canvas::ECS::Comps::GroupNode &grp) {
                            ExistingGroupPlan plan;
                            plan.ent = gEnt;
                            plan.id = gId.id;
                            for (const UUID &mId : grp.memberIds) {
                                if (allAssignedMembers.contains(mId)) {
                                    plan.hadAssignedMember = true;
                                } else if (const entt::entity mEnt =
                                               sceneState.findEntity(mId);
                                           mEnt != entt::null &&
                                           reg.valid(mEnt)) {
                                    plan.remainingMembers.insert(mId);
                                }
                            }
                            plan.reusable = plan.remainingMembers.empty();
                            existingGroups.push_back(std::move(plan));
                        });

                    std::ranges::sort(
                        existingGroups,
                        [](const ExistingGroupPlan &a,
                           const ExistingGroupPlan &b) {
                            return static_cast<uint64_t>(a.id) <
                                   static_cast<uint64_t>(b.id);
                        });

                    std::vector<size_t> reusableIndices;
                    for (size_t idx = 0; idx < existingGroups.size(); ++idx) {
                        if (existingGroups[idx].reusable) {
                            reusableIndices.push_back(idx);
                        }
                    }

                    std::vector<bool> reusedFlags(existingGroups.size(), false);
                    constexpr size_t kUnmatched =
                        std::numeric_limits<size_t>::max();
                    std::vector<size_t> assignedGroupIdx(nets.size(),
                                                         kUnmatched);

                    // First preserve exact member-set matches so re-running
                    // group_on_nets keeps existing group identities stable and
                    // avoids swapping groups when UUIDs sort differently.
                    for (size_t netIdx = 0; netIdx < nets.size(); ++netIdx) {
                        for (const size_t gIdx : reusableIndices) {
                            if (reusedFlags[gIdx]) {
                                continue;
                            }
                            const auto &grp =
                                reg.get<Canvas::ECS::Comps::GroupNode>(
                                    existingGroups[gIdx].ent);
                            if (sameUuidSet(grp.memberIds, nets[netIdx])) {
                                assignedGroupIdx[netIdx] = gIdx;
                                reusedFlags[gIdx] = true;
                                break;
                            }
                        }
                    }

                    size_t reuseCursor = 0;
                    for (size_t netIdx = 0; netIdx < nets.size(); ++netIdx) {
                        if (assignedGroupIdx[netIdx] != kUnmatched) {
                            continue;
                        }
                        while (reuseCursor < reusableIndices.size() &&
                               reusedFlags[reusableIndices[reuseCursor]]) {
                            ++reuseCursor;
                        }
                        if (reuseCursor < reusableIndices.size()) {
                            const size_t gIdx = reusableIndices[reuseCursor++];
                            assignedGroupIdx[netIdx] = gIdx;
                            reusedFlags[gIdx] = true;
                        }
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    for (size_t netIdx = 0; netIdx < nets.size(); ++netIdx) {
                        const std::string netName =
                            std::format("Net {}", netIdx + 1);
                        if (assignedGroupIdx[netIdx] != kUnmatched) {
                            const size_t gIdx = assignedGroupIdx[netIdx];
                            const auto &plan = existingGroups[gIdx];
                            auto &grp =
                                reg.get<Canvas::ECS::Comps::GroupNode>(plan.ent);
                            const auto [framePos, frameScale] =
                                computeGroupFrameBounds(
                                    sceneState, reg, nets[netIdx], grp.padding);

                            if (!sameUuidSet(grp.memberIds, nets[netIdx])) {
                                auto grpCh = txnCtx.initChange<
                                    Canvas::ECS::Comps::GroupNode>(
                                    plan.id, ChangeType::update);
                                grp.memberIds = nets[netIdx];
                                grpCh.valPtr = &grp;
                                txnCtx.submitChange(grpCh);
                            }

                            if (auto *lbl =
                                    reg.try_get<Canvas::ECS::Comps::Label>(
                                        plan.ent)) {
                                if (lbl->text != netName) {
                                    auto lblCh = txnCtx.initChange<
                                        Canvas::ECS::Comps::Label>(
                                        plan.id, ChangeType::update);
                                    lbl->text = netName;
                                    lblCh.valPtr = lbl;
                                    txnCtx.submitChange(lblCh);
                                }
                            } else {
                                auto &newLbl =
                                    reg.emplace<Canvas::ECS::Comps::Label>(
                                        plan.ent, netName);
                                auto lblCh =
                                    txnCtx.initChange<Canvas::ECS::Comps::Label>(
                                        plan.id, ChangeType::create);
                                lblCh.valPtr = &newLbl;
                                txnCtx.submitChange(lblCh);
                            }

                            if (auto *tf =
                                    reg.try_get<Canvas::ECS::Comps::Transform>(
                                        plan.ent)) {
                                const glm::vec2 prevPos{
                                    tf->position.x, tf->position.y};
                                if (glm::length(prevPos - framePos) > 1e-3f ||
                                    glm::length(tf->scale - frameScale) >
                                        1e-3f) {
                                    auto tfCh = txnCtx.initChange<
                                        Canvas::ECS::Comps::Transform>(
                                        plan.id, ChangeType::update);
                                    tf->position = {
                                        framePos.x, framePos.y, tf->position.z};
                                    tf->scale = frameScale;
                                    tfCh.valPtr = tf;
                                    txnCtx.submitChange(tfCh);
                                }
                            }
                        } else {
                            const auto [framePos, frameScale] =
                                computeGroupFrameBounds(sceneState,
                                                        reg,
                                                        nets[netIdx],
                                                        kDefaultGroupPad);
                            const entt::entity ent = reg.create();
                            auto &idComp =
                                reg.emplace<Canvas::ECS::Comps::Id>(ent);
                            const UUID entId = idComp.id;
                            auto &lblComp =
                                reg.emplace<Canvas::ECS::Comps::Label>(ent,
                                                                       netName);
                            auto &dragComp =
                                reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
                            auto &tfComp =
                                reg.emplace<Canvas::ECS::Comps::Transform>(
                                    ent,
                                    frameScale,
                                    glm::vec3(framePos.x, framePos.y, -0.70f),
                                    0.f);
                            auto &groupComp =
                                reg.emplace<Canvas::ECS::Comps::GroupNode>(
                                    ent,
                                    Canvas::ECS::Comps::GroupNode{
                                        .padding = kDefaultGroupPad,
                                        .memberIds = nets[netIdx],
                                    });

                            auto recordCreate = [&]<typename TComp>(TComp &c) {
                                auto ch = txnCtx.initChange<TComp>(
                                    entId, ChangeType::create);
                                ch.valPtr = &c;
                                txnCtx.submitChange(ch);
                            };
                            recordCreate(idComp);
                            recordCreate(lblComp);
                            recordCreate(dragComp);
                            recordCreate(tfComp);
                            recordCreate(groupComp);
                        }
                    }

                    // Update surviving groups that lost members and remove
                    // surplus groups that became empty after net reassignment.
                    OrderedSet<UUID> emptiedGroupsToDestroy;
                    for (size_t idx = 0; idx < existingGroups.size(); ++idx) {
                        if (reusedFlags[idx] ||
                            !existingGroups[idx].hadAssignedMember) {
                            continue;
                        }
                        const auto &plan = existingGroups[idx];
                        if (plan.remainingMembers.empty()) {
                            emptiedGroupsToDestroy.insert(plan.id);
                            continue;
                        }
                        auto &grp =
                            reg.get<Canvas::ECS::Comps::GroupNode>(plan.ent);
                        auto grpCh =
                            txnCtx.initChange<Canvas::ECS::Comps::GroupNode>(
                                plan.id, ChangeType::update);
                        grp.memberIds = plan.remainingMembers;
                        grpCh.valPtr = &grp;
                        txnCtx.submitChange(grpCh);

                        if (auto *tf =
                                reg.try_get<Canvas::ECS::Comps::Transform>(
                                    plan.ent)) {
                            const auto [framePos, frameScale] =
                                computeGroupFrameBounds(sceneState,
                                                        reg,
                                                        plan.remainingMembers,
                                                        grp.padding);
                            const glm::vec2 prevPos{
                                tf->position.x, tf->position.y};
                            if (glm::length(prevPos - framePos) > 1e-3f ||
                                glm::length(tf->scale - frameScale) > 1e-3f) {
                                auto tfCh = txnCtx.initChange<
                                    Canvas::ECS::Comps::Transform>(
                                    plan.id, ChangeType::update);
                                tf->position = {
                                    framePos.x, framePos.y, tf->position.z};
                                tf->scale = frameScale;
                                tfCh.valPtr = tf;
                                txnCtx.submitChange(tfCh);
                            }
                        }
                    }

                    if (!emptiedGroupsToDestroy.empty()) {
                        Canvas::Connections::detachAndDestroyEntities(
                            sceneState, reg, emptiedGroupsToDestroy, &txnCtx);
                    }

                    if (!txnCtx.currentChanges.empty()) {
                        txnScope.commit();
                    }
                    return ActionResult::success(nets.size());
                },
        };
        registerAction(std::move(groupOnNetsAction));

        ActionDesc ungroupAction{
            .name = "scene.ungroup",
            .description =
                "Dissolves selected groups or removes selected items from "
                "their groups",
            .scope = ActionScope::scene,
            .defaultTriggers =
                {
                    ActionTrigger::newTrigger()
                        .withMetaKey(MetaKey::ctrl | MetaKey::shift)
                        .withKey(KeyCode::g)
                        .withScope(ActionScope::scene),
                },
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    OrderedSet<UUID> selectedIds;
                    bool hasGroupSelected = false;
                    reg.view<Canvas::ECS::Comps::Selected,
                             Canvas::ECS::Comps::Id>()
                        .each([&](entt::entity ent,
                                  const Canvas::ECS::Comps::Selected &,
                                  const Canvas::ECS::Comps::Id &id) {
                            if (reg.all_of<Canvas::ECS::Comps::GroupNode>(ent)) {
                                hasGroupSelected = true;
                            } else {
                                selectedIds.insert(id.id);
                            }
                        });
                    if (hasGroupSelected) {
                        return true;
                    }
                    if (selectedIds.empty()) {
                        return false;
                    }
                    bool hasGroupedMember = false;
                    reg.view<Canvas::ECS::Comps::GroupNode>().each(
                        [&](entt::entity,
                            const Canvas::ECS::Comps::GroupNode &group) {
                            if (hasGroupedMember) {
                                return;
                            }
                            for (const UUID &id : selectedIds) {
                                if (group.memberIds.contains(id)) {
                                    hasGroupedMember = true;
                                    break;
                                }
                            }
                        });
                    return hasGroupedMember;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.ungroup");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();

                    OrderedSet<UUID> groupsToDestroy;
                    OrderedSet<UUID> selectedMembers;
                    reg.view<Canvas::ECS::Comps::Selected,
                             Canvas::ECS::Comps::Id>()
                        .each([&](entt::entity ent,
                                  const Canvas::ECS::Comps::Selected &,
                                  const Canvas::ECS::Comps::Id &id) {
                            if (reg.all_of<Canvas::ECS::Comps::GroupNode>(ent)) {
                                groupsToDestroy.insert(id.id);
                            } else {
                                selectedMembers.insert(id.id);
                            }
                        });

                    OrderedSet<UUID> nextSelection;
                    for (const UUID &gId : groupsToDestroy) {
                        const entt::entity gEnt = sceneState.findEntity(gId);
                        if (gEnt == entt::null || !reg.valid(gEnt)) {
                            continue;
                        }
                        const auto *grp =
                            reg.try_get<Canvas::ECS::Comps::GroupNode>(gEnt);
                        if (!grp) {
                            continue;
                        }
                        for (const UUID &mId : grp->memberIds) {
                            if (groupsToDestroy.contains(mId)) {
                                continue;
                            }
                            const entt::entity mEnt = sceneState.findEntity(mId);
                            if (mEnt != entt::null && reg.valid(mEnt)) {
                                nextSelection.insert(mId);
                            }
                        }
                    }

                    bool anyMemberInSurvivingGroup = false;
                    if (!selectedMembers.empty()) {
                        reg.view<Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::GroupNode>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Id &gId,
                                      const Canvas::ECS::Comps::GroupNode &grp) {
                                if (anyMemberInSurvivingGroup ||
                                    groupsToDestroy.contains(gId.id)) {
                                    return;
                                }
                                for (const UUID &mId : selectedMembers) {
                                    if (grp.memberIds.contains(mId)) {
                                        anyMemberInSurvivingGroup = true;
                                        break;
                                    }
                                }
                            });
                    }

                    if (groupsToDestroy.empty() && !anyMemberInSurvivingGroup) {
                        return ActionResult::failure("Nothing to ungroup");
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    if (anyMemberInSurvivingGroup) {
                        std::vector<UUID> emptiedGroups;
                        reg.view<Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::GroupNode>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Id &gId,
                                      Canvas::ECS::Comps::GroupNode &group) {
                                if (groupsToDestroy.contains(gId.id)) {
                                    return;
                                }
                                std::vector<UUID> toRemove;
                                for (const UUID &mId : selectedMembers) {
                                    if (group.memberIds.contains(mId)) {
                                        toRemove.push_back(mId);
                                    }
                                }
                                if (toRemove.empty()) {
                                    return;
                                }
                                for (const UUID &mId : toRemove) {
                                    nextSelection.insert(mId);
                                }
                                if (toRemove.size() >= group.memberIds.size()) {
                                    emptiedGroups.push_back(gId.id);
                                    return;
                                }
                                auto ch = txnCtx.initChange<
                                    Canvas::ECS::Comps::GroupNode>(
                                    gId.id, ChangeType::update);
                                for (const UUID &mId : toRemove) {
                                    group.memberIds.erase(mId);
                                }
                                ch.valPtr = &group;
                                txnCtx.submitChange(ch);
                            });
                        for (const UUID &gId : emptiedGroups) {
                            groupsToDestroy.insert(gId);
                        }
                    }

                    // Promote direct members of dissolved nested groups up into
                    // any surviving parent group and prune destroyed group IDs.
                    if (!groupsToDestroy.empty()) {
                        std::vector<UUID> survivingParentIds;
                        reg.view<Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::GroupNode>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Id &gId,
                                      const Canvas::ECS::Comps::GroupNode &grp) {
                                if (groupsToDestroy.contains(gId.id)) {
                                    return;
                                }
                                for (const UUID &dId : groupsToDestroy) {
                                    if (grp.memberIds.contains(dId)) {
                                        survivingParentIds.push_back(gId.id);
                                        break;
                                    }
                                }
                            });

                        for (const UUID &parentId : survivingParentIds) {
                            const entt::entity pEnt =
                                sceneState.findEntity(parentId);
                            if (pEnt == entt::null || !reg.valid(pEnt)) {
                                continue;
                            }
                            auto &parentGrp =
                                reg.get<Canvas::ECS::Comps::GroupNode>(pEnt);
                            auto ch = txnCtx.initChange<
                                Canvas::ECS::Comps::GroupNode>(
                                parentId, ChangeType::update);

                            HashSet<UUID> expanded;
                            bool changed = true;
                            while (changed) {
                                changed = false;
                                std::vector<UUID> toExpand;
                                for (const UUID &mId : parentGrp.memberIds) {
                                    if (groupsToDestroy.contains(mId)) {
                                        toExpand.push_back(mId);
                                    }
                                }
                                for (const UUID &dId : toExpand) {
                                    parentGrp.memberIds.erase(dId);
                                    changed = true;
                                    if (!expanded.insert(dId).second) {
                                        continue;
                                    }
                                    const entt::entity dEnt =
                                        sceneState.findEntity(dId);
                                    if (dEnt == entt::null || !reg.valid(dEnt)) {
                                        continue;
                                    }
                                    const auto *dGrp = reg.try_get<
                                        Canvas::ECS::Comps::GroupNode>(dEnt);
                                    if (!dGrp) {
                                        continue;
                                    }
                                    for (const UUID &childId : dGrp->memberIds) {
                                        if (childId == parentId ||
                                            selectedMembers.contains(childId)) {
                                            continue;
                                        }
                                        const entt::entity cEnt =
                                            sceneState.findEntity(childId);
                                        if (cEnt != entt::null &&
                                            reg.valid(cEnt)) {
                                            parentGrp.memberIds.insert(childId);
                                        }
                                    }
                                }
                            }

                            ch.valPtr = &parentGrp;
                            txnCtx.submitChange(ch);
                        }

                        Canvas::Connections::detachAndDestroyEntities(
                            sceneState, reg, groupsToDestroy, &txnCtx);
                    }

                    txnScope.commit();

                    reg.clear<Canvas::ECS::Comps::Selected>();
                    for (const UUID &mId : nextSelection) {
                        const entt::entity mEnt = sceneState.findEntity(mId);
                        if (mEnt != entt::null && reg.valid(mEnt)) {
                            reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(
                                mEnt);
                        }
                    }
                    return ActionResult::success();
                },
        };
        registerAction(std::move(ungroupAction));

        ActionDesc setGroupStyleAction{
            .name = "scene.set_group_style",
            .description = "Updates visual style or membership of a GroupNode",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetGroupStylePayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::GroupNode>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetGroupStylePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.set_group_style");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::GroupNode>(ent)) {
                        return ActionResult::failure("Group entity not found");
                    }

                    auto &group = reg.get<Canvas::ECS::Comps::GroupNode>(ent);
                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::GroupNode>(
                        data->entityId, ChangeType::update);
                    if (data->color.has_value()) {
                        group.color = *data->color;
                    }
                    if (data->borderColor.has_value()) {
                        group.borderColor = *data->borderColor;
                    }
                    if (data->padding.has_value()) {
                        group.padding = std::clamp(*data->padding, 4.f, 80.f);
                    }
                    if (data->clearMembers) {
                        group.memberIds.clear();
                    }
                    if (data->removeMembers.has_value()) {
                        for (const UUID &mId : *data->removeMembers) {
                            group.memberIds.erase(mId);
                        }
                    }
                    std::vector<UUID> addedIds;
                    if (data->addMembers.has_value()) {
                        OrderedSet<UUID> candidates;
                        for (const UUID &mId : *data->addMembers) {
                            if (mId == data->entityId) {
                                continue;
                            }
                            const entt::entity mEnt = sceneState.findEntity(mId);
                            if (!Canvas::Groups::isGroupableEntity(reg, mEnt)) {
                                continue;
                            }
                            // Reject self-nesting or ancestor-into-descendant
                            // cycles.
                            if (Canvas::Groups::isGroupOrDescendant(
                                    sceneState, reg, mId, data->entityId)) {
                                continue;
                            }
                            candidates.insert(mId);
                        }
                        const OrderedSet<UUID> accepted =
                            Canvas::Groups::pruneRedundantDescendants(
                                sceneState, reg, candidates);
                        for (const UUID &mId : accepted) {
                            group.memberIds.insert(mId);
                            addedIds.push_back(mId);
                        }
                    }
                    ch.valPtr = &group;
                    txnCtx.submitChange(ch);

                    // Remove moved members from any other group atomically.
                    if (!addedIds.empty()) {
                        reg.view<Canvas::ECS::Comps::Id,
                                 Canvas::ECS::Comps::GroupNode>()
                            .each([&](entt::entity,
                                      const Canvas::ECS::Comps::Id &otherId,
                                      Canvas::ECS::Comps::GroupNode &otherGrp) {
                                if (otherId.id == data->entityId ||
                                    otherGrp.memberIds.empty()) {
                                    return;
                                }
                                bool changedOther = false;
                                for (const UUID &mId : addedIds) {
                                    if (otherGrp.memberIds.contains(mId)) {
                                        changedOther = true;
                                        break;
                                    }
                                }
                                if (!changedOther) {
                                    return;
                                }
                                auto otherCh = txnCtx.initChange<
                                    Canvas::ECS::Comps::GroupNode>(
                                    otherId.id, ChangeType::update);
                                for (const UUID &mId : addedIds) {
                                    otherGrp.memberIds.erase(mId);
                                }
                                otherCh.valPtr = &otherGrp;
                                txnCtx.submitChange(otherCh);
                            });
                    }
                    txnScope.commit();
                    return ActionResult::success(data->entityId);
                },
        };
        registerAction(std::move(setGroupStyleAction));

        auto computeInitialImageScale = [](uint32_t w, uint32_t h) -> glm::vec2 {
            if (w == 0u || h == 0u) {
                return {120.f, 120.f};
            }
            constexpr float kMaxSide = 360.f;
            glm::vec2 scale{static_cast<float>(w), static_cast<float>(h)};
            const float largest = std::max(scale.x, scale.y);
            if (largest > kMaxSide) {
                scale *= kMaxSide / largest;
            }
            scale.x = std::max(16.f, scale.x);
            scale.y = std::max(16.f, scale.y);
            return scale;
        };

        ActionDesc addImageAction{
            .name = "scene.add_image",
            .description = "Adds an image entity to the active scene",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [computeInitialImageScale](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.add_image");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Actions::AddImagePayload payload;
                    if (const auto *in =
                            ctx.getPayload<Actions::AddImagePayload>()) {
                        payload = *in;
                    }
                    if (payload.name.empty()) {
                        payload.name = "Image";
                    }

                    const bool validDims =
                        payload.width > 0u && payload.height > 0u &&
                        static_cast<size_t>(payload.width) <=
                            (std::numeric_limits<size_t>::max() / 4u) /
                                static_cast<size_t>(payload.height);
                    const size_t expectedBytes =
                        validDims ? static_cast<size_t>(payload.width) *
                                        static_cast<size_t>(payload.height) * 4u
                                  : 0u;
                    const bool validPixels =
                        validDims && payload.rgba8.size() >= expectedBytes;
                    if (!validPixels) {
                        payload.width = 0u;
                        payload.height = 0u;
                        payload.rgba8.clear();
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    const entt::entity ent = reg.create();
                    auto &idComp = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                    const UUID entId = idComp.id;
                    auto &lblComp = reg.emplace<Canvas::ECS::Comps::Label>(
                        ent, payload.name);
                    auto &dragComp =
                        reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
                    auto &tfComp = reg.emplace<Canvas::ECS::Comps::Transform>(
                        ent,
                        computeInitialImageScale(payload.width, payload.height),
                        glm::vec3(payload.pos.x, payload.pos.y, -0.55f),
                        0.f);
                    auto &imgComp = reg.emplace<Canvas::ECS::Comps::ImageNode>(
                        ent,
                        Canvas::ECS::Comps::ImageNode{
                            .width = payload.width,
                            .height = payload.height,
                            .maintainAspectRatio = payload.maintainAspectRatio,
                        });
                    auto &pxComp = reg.emplace<Canvas::ECS::Comps::ImagePixels>(
                        ent,
                        Canvas::ECS::Comps::ImagePixels{
                            .rgba8 = std::move(payload.rgba8),
                        });

                    auto recordCreate = [&]<typename TComp>(TComp &comp) {
                        auto ch = txnCtx.initChange<TComp>(entId,
                                                           ChangeType::create);
                        ch.valPtr = &comp;
                        txnCtx.submitChange(ch);
                    };
                    recordCreate(idComp);
                    recordCreate(lblComp);
                    recordCreate(dragComp);
                    recordCreate(tfComp);
                    recordCreate(imgComp);
                    recordCreate(pxComp);

                    txnScope.commit();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
                    return ActionResult::success(entId);
                },
        };
        registerAction(std::move(addImageAction));

        ActionDesc setImageDataAction{
            .name = "scene.set_image_data",
            .description = "Replaces pixel payload and dimensions on an "
                           "ImageNode",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetImageDataPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null || data->width == 0u ||
                        data->height == 0u ||
                        static_cast<size_t>(data->width) >
                            (std::numeric_limits<size_t>::max() / 4u) /
                                static_cast<size_t>(data->height)) {
                        return false;
                    }
                    const size_t expected =
                        static_cast<size_t>(data->width) *
                        static_cast<size_t>(data->height) * 4u;
                    if (data->rgba8.size() < expected) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::ImageNode>(ent);
                },
            .executeCB =
                [computeInitialImageScale](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetImageDataPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.set_image_data");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::ImageNode>(ent)) {
                        return ActionResult::failure("Image entity not found");
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    auto &img = reg.get<Canvas::ECS::Comps::ImageNode>(ent);
                    auto imgCh =
                        txnCtx.initChange<Canvas::ECS::Comps::ImageNode>(
                            data->entityId, ChangeType::update);
                    img.width = data->width;
                    img.height = data->height;
                    imgCh.valPtr = &img;
                    txnCtx.submitChange(imgCh);

                    if (reg.all_of<Canvas::ECS::Comps::ImagePixels>(ent)) {
                        auto &px =
                            reg.get<Canvas::ECS::Comps::ImagePixels>(ent);
                        auto pxCh =
                            txnCtx.initChange<Canvas::ECS::Comps::ImagePixels>(
                                data->entityId, ChangeType::update);
                        px.rgba8 = data->rgba8;
                        pxCh.valPtr = &px;
                        txnCtx.submitChange(pxCh);
                    } else {
                        auto &px =
                            reg.emplace<Canvas::ECS::Comps::ImagePixels>(ent);
                        px.rgba8 = data->rgba8;
                        auto pxCh =
                            txnCtx.initChange<Canvas::ECS::Comps::ImagePixels>(
                                data->entityId, ChangeType::create);
                        pxCh.valPtr = &px;
                        txnCtx.submitChange(pxCh);
                    }

                    if (auto *tf =
                            reg.try_get<Canvas::ECS::Comps::Transform>(ent)) {
                        auto tfCh =
                            txnCtx.initChange<Canvas::ECS::Comps::Transform>(
                                data->entityId, ChangeType::update);
                        tf->scale =
                            computeInitialImageScale(data->width, data->height);
                        tfCh.valPtr = tf;
                        txnCtx.submitChange(tfCh);
                    }

                    if (data->name.has_value() && !data->name->empty()) {
                        if (auto *lbl =
                                reg.try_get<Canvas::ECS::Comps::Label>(ent)) {
                            auto lch =
                                txnCtx.initChange<Canvas::ECS::Comps::Label>(
                                    data->entityId, ChangeType::update);
                            lbl->text = *data->name;
                            lch.valPtr = lbl;
                            txnCtx.submitChange(lch);
                        }
                    }

                    txnScope.commit();
                    return ActionResult::success(data->entityId);
                },
        };
        registerAction(std::move(setImageDataAction));

        ActionDesc setImageStyleAction{
            .name = "scene.set_image_style",
            .description = "Updates ImageNode aspect lock or display size",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SetImageStylePayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent) &&
                           reg.all_of<Canvas::ECS::Comps::ImageNode>(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::SetImageStylePayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.set_image_style");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent) ||
                        !reg.all_of<Canvas::ECS::Comps::ImageNode>(ent)) {
                        return ActionResult::failure("Image entity not found");
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    auto &img = reg.get<Canvas::ECS::Comps::ImageNode>(ent);
                    if (data->maintainAspectRatio.has_value()) {
                        auto ch =
                            txnCtx.initChange<Canvas::ECS::Comps::ImageNode>(
                                data->entityId, ChangeType::update);
                        img.maintainAspectRatio = *data->maintainAspectRatio;
                        ch.valPtr = &img;
                        txnCtx.submitChange(ch);
                    }
                    if (data->scale.has_value()) {
                        if (auto *tf =
                                reg.try_get<Canvas::ECS::Comps::Transform>(
                                    ent)) {
                            auto tfCh = txnCtx.initChange<
                                Canvas::ECS::Comps::Transform>(
                                data->entityId, ChangeType::update);
                            tf->scale.x =
                                std::clamp(data->scale->x, 16.f, 8192.f);
                            tf->scale.y =
                                std::clamp(data->scale->y, 16.f, 8192.f);
                            tfCh.valPtr = tf;
                            txnCtx.submitChange(tfCh);
                        }
                    }

                    txnScope.commit();
                    return ActionResult::success(data->entityId);
                },
        };
        registerAction(std::move(setImageStyleAction));

        ActionDesc autoLayoutAction{
            .name = "scene.auto_layout",
            .description =
                "Arranges simulated components in the active scene by signal "
                "rank",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    if (!ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    auto view = reg.view<Canvas::ECS::Comps::SimEngineHandle,
                                         Canvas::ECS::Comps::Transform,
                                         Canvas::ECS::Comps::Id>(
                        entt::exclude<Canvas::ECS::Comps::Parent>);
                    size_t count = 0;
                    for (const entt::entity ent : view) {
                        if (view.get<Canvas::ECS::Comps::SimEngineHandle>(ent)
                                .simId != UUID::null) {
                            if (++count >= 2) {
                                return true;
                            }
                        }
                    }
                    return false;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.auto_layout");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Canvas::Layout::HierarchicalLayoutOptions opts{};
                    if (const auto *payload =
                            ctx.getPayload<Actions::AutoLayoutPayload>()) {
                        opts = payload->options;
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    const auto res = Canvas::Layout::applyHierarchicalLayout(
                        *ctx.sceneCtx.state,
                        sess->sim(),
                        &txnScope.ctx(),
                        opts);
                    if (res.applied && !txnScope.ctx().currentChanges.empty()) {
                        txnScope.commit();
                    }
                    return ActionResult::success(res);
                },
        };
        registerAction(std::move(autoLayoutAction));

        registerAction(Actions::AddCompAction());

        ActionDesc updateCompDefAction{
            .name = "sim.update_comp_def",
            .description = "Commit CompDef property edits with undo/redo",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *payload =
                        ctx.getPayload<Actions::UpdateCompDefPayload>();
                    if (!payload || payload->entityId == UUID::null ||
                        !ctx.sceneCtx.state || !ctx.resolveSession()) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(payload->entityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return false;
                    }
                    const auto *handle =
                        reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
                    return handle && handle->simId != UUID::null;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                const auto *payload =
                    ctx.getPayload<Actions::UpdateCompDefPayload>();
                if (!payload || payload->entityId == UUID::null ||
                    !ctx.sceneCtx.state) {
                    return ActionResult::failure(
                        "Invalid payload for sim.update_comp_def");
                }

                auto sess = ctx.resolveSession();
                if (!sess) {
                    return ActionResult::failure("No active project session");
                }
                auto txn = sess->getSubSystem<ProjectTx>();
                if (!txn) {
                    return ActionResult::failure(
                        "ProjectTx subsystem unavailable");
                }

                auto &sceneState = *ctx.sceneCtx.state;
                auto &reg = sceneState.getRegistry();
                const entt::entity ent =
                    sceneState.findEntity(payload->entityId);
                if (ent == entt::null || !reg.valid(ent)) {
                    return ActionResult::failure("Target entity not found");
                }
                const auto *handle =
                    reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(ent);
                if (!handle || handle->simId == UUID::null) {
                    return ActionResult::failure(
                        "Target entity has no SimEngineHandle");
                }

                auto liveDef =
                    sess->sim().getComponentDefinition(handle->simId);
                if (!liveDef) {
                    return ActionResult::failure(
                        "Simulation component definition not found");
                }

                auto serializeCompact = [](const Json::Value &val) {
                    Json::StreamWriterBuilder writer;
                    writer["indentation"] = "";
                    return Json::writeString(writer, val);
                };

                std::string beforeStr = payload->beforeDefJson;
                if (beforeStr.empty()) {
                    beforeStr = serializeCompact(liveDef->toJson());
                }

                std::string afterStr = payload->afterDefJson;
                if (payload->applyAfter && !afterStr.empty()) {
                    Json::CharReaderBuilder readerBuilder;
                    std::unique_ptr<Json::CharReader> reader(
                        readerBuilder.newCharReader());
                    Json::Value parsed;
                    std::string errs;
                    if (!reader->parse(afterStr.data(),
                                       afterStr.data() + afterStr.size(),
                                       &parsed,
                                       &errs)) {
                        return ActionResult::failure(
                            "Invalid CompDef JSON: " + errs);
                    }
                    try {
                        liveDef->loadJson(parsed);
                    } catch (const std::exception &ex) {
                        return ActionResult::failure(
                            std::string("Failed to apply CompDef JSON: ") +
                            ex.what());
                    }
                    afterStr = serializeCompact(liveDef->toJson());
                } else if (afterStr.empty()) {
                    afterStr = serializeCompact(liveDef->toJson());
                }

                if (beforeStr == afterStr) {
                    return ActionResult::success(false);
                }

                auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                if (!payload->mergeKey.empty()) {
                    txnScope.setMergeKey(payload->mergeKey);
                }
                txnScope.ctx().recordSimOp(SimTxnOp{
                    .type = SimOpType::updateCompDef,
                    .compId = handle->simId,
                    .beforeDefJson = std::move(beforeStr),
                    .afterDefJson = std::move(afterStr),
                });
                txnScope.commit();

                if (auto *ui = reg.try_get<Canvas::ECS::Comps::EntityUI>(ent)) {
                    ui->forceSync = true;
                }
                return ActionResult::success(true);
            },
        };
        registerAction(std::move(updateCompDefAction));

        auto isValidMonitorTargetPort = [](const Canvas::ISceneState &state,
                                           const entt::registry &reg,
                                           const UUID &portId) -> bool {
            if (portId == UUID::null) {
                return false;
            }
            const entt::entity portEnt = state.findEntity(portId);
            if (portEnt == entt::null || !reg.valid(portEnt)) {
                return false;
            }
            const auto *port = reg.try_get<Canvas::ECS::Comps::Port>(portEnt);
            return port && !port->isResizeTrigger &&
                   port->simId != UUID::null && port->idx >= 0;
        };

        ActionDesc addMonitorAction{
            .name = "scene.add_monitor",
            .description = "Adds an in-canvas MonitorNode oscilloscope entity",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.sceneCtx.state != nullptr &&
                           ctx.resolveSession() != nullptr;
                },
            .executeCB =
                [isValidMonitorTargetPort](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context for scene.add_monitor");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    Actions::AddMonitorPayload payload;
                    if (const auto *in =
                            ctx.getPayload<Actions::AddMonitorPayload>()) {
                        payload = *in;
                    }
                    if (payload.name.empty()) {
                        payload.name = "Monitor Node";
                    }
                    const glm::vec2 scale{
                        std::max(payload.scale.x,
                                 Canvas::MonitorOps::kMinMonitorWidth),
                        std::max(payload.scale.y,
                                 Canvas::MonitorOps::kMinMonitorHeight),
                    };

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();

                    const entt::entity ent = reg.create();
                    auto &idComp = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                    const UUID entId = idComp.id;
                    auto &lblComp = reg.emplace<Canvas::ECS::Comps::Label>(
                        ent, payload.name);
                    auto &visComp =
                        reg.emplace<Canvas::ECS::Comps::Visibility>(ent);
                    auto &dragComp =
                        reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
                    auto &tfComp = reg.emplace<Canvas::ECS::Comps::Transform>(
                        ent,
                        scale,
                        glm::vec3(payload.pos.x, payload.pos.y, 0.f),
                        0.f);
                    auto &monComp =
                        reg.emplace<Canvas::ECS::Comps::MonitorNode>(ent);
                    for (const UUID &portId : payload.probedPortIds) {
                        if (isValidMonitorTargetPort(sceneState, reg, portId)) {
                            monComp.probedPortIds.insert(portId);
                        }
                    }
                    (void)reg.emplace<Canvas::ECS::Comps::MonitorTraceCache>(
                        ent);

                    auto recordCreate = [&]<typename TComp>(TComp &comp) {
                        auto ch = txnCtx.initChange<TComp>(entId,
                                                           ChangeType::create);
                        ch.valPtr = &comp;
                        txnCtx.submitChange(ch);
                    };
                    recordCreate(idComp);
                    recordCreate(lblComp);
                    recordCreate(visComp);
                    recordCreate(dragComp);
                    recordCreate(tfComp);
                    recordCreate(monComp);

                    txnScope.commit();
                    reg.clear<Canvas::ECS::Comps::Selected>();
                    reg.emplace_or_replace<Canvas::ECS::Comps::Selected>(ent);
                    return ActionResult::success(entId);
                },
        };
        registerAction(std::move(addMonitorAction));

        ActionDesc monitorAddPortAction{
            .name = "scene.monitor_add_port",
            .description = "Attaches a port trace to a MonitorNode",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [isValidMonitorTargetPort](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::MonitorPortPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->monitorId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity monEnt =
                        ctx.sceneCtx.state->findEntity(data->monitorId);
                    return monEnt != entt::null && reg.valid(monEnt) &&
                           reg.all_of<Canvas::ECS::Comps::MonitorNode>(
                               monEnt) &&
                           isValidMonitorTargetPort(
                               *ctx.sceneCtx.state, reg, data->portId);
                },
            .executeCB =
                [isValidMonitorTargetPort](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::MonitorPortPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.monitor_add_port");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity monEnt =
                        sceneState.findEntity(data->monitorId);
                    if (monEnt == entt::null || !reg.valid(monEnt) ||
                        !reg.all_of<Canvas::ECS::Comps::MonitorNode>(monEnt)) {
                        return ActionResult::failure("Monitor entity not found");
                    }
                    if (!isValidMonitorTargetPort(
                            sceneState, reg, data->portId)) {
                        return ActionResult::failure("Target port not valid");
                    }

                    auto &mon = reg.get<Canvas::ECS::Comps::MonitorNode>(monEnt);
                    const bool alreadyProbed =
                        mon.probedPortIds.contains(data->portId);
                    const bool wasHidden =
                        mon.hiddenPortIds.contains(data->portId);
                    if (alreadyProbed && !wasHidden) {
                        return ActionResult::success(data->monitorId);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::MonitorNode>(
                        data->monitorId, ChangeType::update);
                    mon.probedPortIds.insert(data->portId);
                    mon.hiddenPortIds.erase(data->portId);
                    ch.valPtr = &mon;
                    txnCtx.submitChange(ch);
                    txnScope.commit();
                    return ActionResult::success(data->monitorId);
                },
        };
        registerAction(std::move(monitorAddPortAction));

        ActionDesc monitorRemovePortAction{
            .name = "scene.monitor_remove_port",
            .description = "Removes a port trace from a MonitorNode",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::MonitorPortPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->monitorId == UUID::null ||
                        data->portId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity monEnt =
                        ctx.sceneCtx.state->findEntity(data->monitorId);
                    return monEnt != entt::null && reg.valid(monEnt) &&
                           reg.all_of<Canvas::ECS::Comps::MonitorNode>(monEnt);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::MonitorPortPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.monitor_remove_port");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity monEnt =
                        sceneState.findEntity(data->monitorId);
                    if (monEnt == entt::null || !reg.valid(monEnt) ||
                        !reg.all_of<Canvas::ECS::Comps::MonitorNode>(monEnt)) {
                        return ActionResult::failure("Monitor entity not found");
                    }

                    auto &mon = reg.get<Canvas::ECS::Comps::MonitorNode>(monEnt);
                    if (!mon.probedPortIds.contains(data->portId) &&
                        !mon.hiddenPortIds.contains(data->portId)) {
                        return ActionResult::success(data->monitorId);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::MonitorNode>(
                        data->monitorId, ChangeType::update);
                    mon.probedPortIds.erase(data->portId);
                    mon.hiddenPortIds.erase(data->portId);
                    ch.valPtr = &mon;
                    txnCtx.submitChange(ch);
                    txnScope.commit();

                    if (auto *cache =
                            reg.try_get<Canvas::ECS::Comps::MonitorTraceCache>(
                                monEnt)) {
                        cache->traces.erase(data->portId);
                    }
                    return ActionResult::success(data->monitorId);
                },
        };
        registerAction(std::move(monitorRemovePortAction));

        ActionDesc monitorUpdateAction{
            .name = "scene.monitor_update",
            .description = "Updates MonitorNode settings, view, or trace state",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::UpdateMonitorPayload>();
                    if (!data || !ctx.sceneCtx.state || !ctx.resolveSession() ||
                        data->monitorId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity monEnt =
                        ctx.sceneCtx.state->findEntity(data->monitorId);
                    return monEnt != entt::null && reg.valid(monEnt) &&
                           reg.all_of<Canvas::ECS::Comps::MonitorNode>(monEnt);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::UpdateMonitorPayload>();
                    auto sess = ctx.resolveSession();
                    if (!data || !ctx.sceneCtx.state || !sess) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.monitor_update");
                    }
                    auto txn = sess->getSubSystem<ProjectTx>();
                    if (!txn) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }

                    auto &sceneState = *ctx.sceneCtx.state;
                    auto &reg = sceneState.getRegistry();
                    const entt::entity monEnt =
                        sceneState.findEntity(data->monitorId);
                    if (monEnt == entt::null || !reg.valid(monEnt) ||
                        !reg.all_of<Canvas::ECS::Comps::MonitorNode>(monEnt)) {
                        return ActionResult::failure("Monitor entity not found");
                    }

                    auto &mon = reg.get<Canvas::ECS::Comps::MonitorNode>(monEnt);
                    Canvas::ECS::Comps::MonitorNode next = mon;

                    if (data->resetView) {
                        Canvas::MonitorOps::resetMonitorView(next);
                    }
                    if (data->timeScale.has_value() &&
                        std::isfinite(*data->timeScale)) {
                        next.timeScale =
                            Canvas::MonitorOps::sanitizeTimeScale(
                                *data->timeScale);
                    }
                    if (data->voltageScale.has_value() &&
                        std::isfinite(*data->voltageScale)) {
                        next.voltageScale =
                            Canvas::MonitorOps::sanitizeVoltageScale(
                                *data->voltageScale);
                    }
                    if (data->followLatest.has_value()) {
                        const bool wasFollowing = next.followLatest;
                        next.followLatest = *data->followLatest;
                        if (next.followLatest &&
                            !data->viewEndTimeSeconds.has_value() &&
                            !data->viewTimeSpanSeconds.has_value()) {
                            next.viewEndTimeSeconds = 0.0;
                            next.viewTimeSpanSeconds = 0.0;
                        } else if (!next.followLatest && wasFollowing &&
                                   !data->viewEndTimeSeconds.has_value() &&
                                   !data->viewTimeSpanSeconds.has_value()) {
                            // Freeze the currently visible window on LIVE->HOLD.
                            if (const auto *tf =
                                    reg.try_get<Canvas::ECS::Comps::Transform>(
                                        monEnt)) {
                                const auto *cache = reg.try_get<
                                    Canvas::ECS::Comps::MonitorTraceCache>(
                                    monEnt);
                                const auto layout =
                                    Canvas::MonitorOps::computePlotLayout(
                                        *tf, mon, cache);
                                if (layout.hasData) {
                                    next.viewEndTimeSeconds = layout.timeEndSec;
                                    next.viewTimeSpanSeconds =
                                        layout.visibleTimeSpanSec;
                                }
                            }
                        }
                    }
                    if (data->viewEndTimeSeconds.has_value() &&
                        std::isfinite(*data->viewEndTimeSeconds)) {
                        next.viewEndTimeSeconds = *data->viewEndTimeSeconds;
                    }
                    if (data->viewTimeSpanSeconds.has_value() &&
                        std::isfinite(*data->viewTimeSpanSeconds) &&
                        *data->viewTimeSpanSeconds >= 0.0) {
                        next.viewTimeSpanSeconds = *data->viewTimeSpanSeconds;
                    }
                    if (data->showGrid.has_value()) {
                        next.showGrid = *data->showGrid;
                    }
                    if (data->showLegend.has_value()) {
                        next.showLegend = *data->showLegend;
                    }
                    if (data->showProbeLinks.has_value()) {
                        next.showProbeLinks = *data->showProbeLinks;
                    }
                    if (data->clearPorts) {
                        next.probedPortIds.clear();
                        next.hiddenPortIds.clear();
                    }
                    if (data->toggleHiddenPortId.has_value() &&
                        next.probedPortIds.contains(
                            *data->toggleHiddenPortId)) {
                        if (next.hiddenPortIds.contains(
                                *data->toggleHiddenPortId)) {
                            next.hiddenPortIds.erase(*data->toggleHiddenPortId);
                        } else {
                            next.hiddenPortIds.insert(
                                *data->toggleHiddenPortId);
                        }
                    }

                    const bool changed =
                        next.probedPortIds != mon.probedPortIds ||
                        next.hiddenPortIds != mon.hiddenPortIds ||
                        next.timeScale != mon.timeScale ||
                        next.voltageScale != mon.voltageScale ||
                        next.followLatest != mon.followLatest ||
                        next.viewEndTimeSeconds != mon.viewEndTimeSeconds ||
                        next.viewTimeSpanSeconds != mon.viewTimeSpanSeconds ||
                        next.showGrid != mon.showGrid ||
                        next.showLegend != mon.showLegend ||
                        next.showProbeLinks != mon.showProbeLinks;
                    if (!changed) {
                        return ActionResult::success(data->monitorId);
                    }

                    auto txnScope = txn->beginScope(ctx.sceneCtx.sceneId);
                    auto &txnCtx = txnScope.ctx();
                    auto ch = txnCtx.initChange<Canvas::ECS::Comps::MonitorNode>(
                        data->monitorId, ChangeType::update);
                    mon = std::move(next);
                    ch.valPtr = &mon;
                    txnCtx.submitChange(ch);
                    txnScope.commit();

                    if (data->clearPorts) {
                        if (auto *cache = reg.try_get<
                                Canvas::ECS::Comps::MonitorTraceCache>(
                                monEnt)) {
                            cache->traces.clear();
                        }
                    }
                    return ActionResult::success(data->monitorId);
                },
        };
        registerAction(std::move(monitorUpdateAction));

        ActionDesc getRootSceneIdAction{
            .name = "scene.get_root_scene_id",
            .description = "Returns the root Scene UUID for the session",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    auto sess = ctx.resolveSession();
                    return sess != nullptr &&
                           sess->scenes().getRootSceneId() != UUID::null;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!sess) {
                        return ActionResult::failure(
                            "No active project session");
                    }
                    const UUID rootId = sess->scenes().getRootSceneId();
                    if (rootId == UUID::null) {
                        return ActionResult::failure("No root scene available");
                    }
                    return ActionResult::success(rootId);
                },
        };
        registerAction(std::move(getRootSceneIdAction));

        ActionDesc getNodeInfoAction{
            .name = "scene.get_node_info",
            .description = "Reads sim handle, module metadata, and ordered "
                           "port IDs for a Scene node",
            .scope = ActionScope::scene,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::GetNodeInfoPayload>();
                    if (!data || !ctx.sceneCtx.state ||
                        data->entityId == UUID::null) {
                        return false;
                    }
                    const auto &reg = ctx.sceneCtx.state->getRegistry();
                    const entt::entity ent =
                        ctx.sceneCtx.state->findEntity(data->entityId);
                    return ent != entt::null && reg.valid(ent);
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    const auto *data =
                        ctx.getPayload<Actions::GetNodeInfoPayload>();
                    if (!data || !ctx.sceneCtx.state ||
                        data->entityId == UUID::null) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "scene.get_node_info");
                    }
                    auto &sceneState = *ctx.sceneCtx.state;
                    const auto &reg = sceneState.getRegistry();
                    const entt::entity ent =
                        sceneState.findEntity(data->entityId);
                    if (ent == entt::null || !reg.valid(ent)) {
                        return ActionResult::failure("Entity not found");
                    }

                    Actions::SceneNodeInfo info;
                    info.entityId = data->entityId;
                    if (const auto *handle =
                            reg.try_get<Canvas::ECS::Comps::SimEngineHandle>(
                                ent)) {
                        info.simId = handle->simId;
                    }
                    if (const auto *mod =
                            reg.try_get<Canvas::ECS::Comps::Module>(ent)) {
                        info.innerSceneId = mod->innerSceneId;
                        info.inputEntityId = mod->inputEntityId;
                        info.outputEntityId = mod->outputEntityId;
                    }

                    const auto inPorts = Canvas::Slots::collectOrderedPorts(
                        sceneState,
                        reg,
                        ent,
                        ::Bess::SimEngine::PortDirection::input);
                    info.inputPortIds.reserve(inPorts.size());
                    for (const entt::entity pEnt : inPorts) {
                        if (const auto *pId =
                                reg.try_get<Canvas::ECS::Comps::Id>(pEnt)) {
                            info.inputPortIds.push_back(pId->id);
                        }
                    }

                    const auto outPorts = Canvas::Slots::collectOrderedPorts(
                        sceneState,
                        reg,
                        ent,
                        ::Bess::SimEngine::PortDirection::output);
                    info.outputPortIds.reserve(outPorts.size());
                    for (const entt::entity pEnt : outPorts) {
                        if (const auto *pId =
                                reg.try_get<Canvas::ECS::Comps::Id>(pEnt)) {
                            info.outputPortIds.push_back(pId->id);
                        }
                    }

                    return ActionResult::success(std::move(info));
                },
        };
        registerAction(std::move(getNodeInfoAction));

        ActionDesc clearHistoryAction{
            .name = "scene.clear_history",
            .description = "Clears Scene undo and redo history",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    auto sess = ctx.resolveSession();
                    return sess != nullptr &&
                           sess->hasSubSystem<ProjectTx>();
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    if (!sess || !sess->hasSubSystem<ProjectTx>()) {
                        return ActionResult::failure(
                            "ProjectTx subsystem unavailable");
                    }
                    bool markClean = false;
                    if (const auto *data =
                            ctx.getPayload<Actions::ClearHistoryPayload>()) {
                        markClean = data->markClean;
                    }
                    sess->getSubSystem<ProjectTx>()->clear(markClean);
                    return ActionResult::success();
                },
        };
        registerAction(std::move(clearHistoryAction));

        ActionDesc setSimStateAction{
            .name = "sim.set_state",
            .description =
                "Changes SimulationEngine run state and returns the previous "
                "state",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    return ctx.resolveSession() != nullptr &&
                           ctx.getPayload<Actions::SetSimStatePayload>() !=
                               nullptr;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    const auto *data =
                        ctx.getPayload<Actions::SetSimStatePayload>();
                    if (!sess || !data) {
                        return ActionResult::failure(
                            "Invalid context or payload for sim.set_state");
                    }
                    auto &sim = sess->sim();
                    const auto prev = sim.getSimulationState();
                    sim.setSimulationState(data->state);
                    const int clampedWaitMs =
                        std::clamp(data->maxWaitMs, 0, 5000);
                    if (data->waitUntilStable && clampedWaitMs > 0) {
                        for (int i = 0;
                             i < clampedWaitMs && !sim.isSimStable();
                             ++i) {
                            std::this_thread::sleep_for(
                                std::chrono::milliseconds(1));
                        }
                    }
                    return ActionResult::success(prev);
                },
        };
        registerAction(std::move(setSimStateAction));

        ActionDesc getSimConnsAction{
            .name = "sim.get_connections",
            .description =
                "Reads a simulation component's input and output connections",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::GetSimConnectionsPayload>();
                    return ctx.resolveSession() != nullptr && data != nullptr &&
                           data->simId != UUID::null;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    const auto *data =
                        ctx.getPayload<Actions::GetSimConnectionsPayload>();
                    if (!sess || !data || data->simId == UUID::null) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "sim.get_connections");
                    }
                    return ActionResult::success(
                        sess->sim().getConnections(data->simId));
                },
        };
        registerAction(std::move(getSimConnsAction));

        ActionDesc simConnectPortsAction{
            .name = "sim.connect_ports",
            .description =
                "Connects two ports directly in SimulationEngine (recorded in "
                "transaction when active)",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SimPortConnectionPayload>();
                    return ctx.resolveSession() != nullptr && data != nullptr &&
                           data->src.componentId != UUID::null &&
                           data->dst.componentId != UUID::null;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    const auto *data =
                        ctx.getPayload<Actions::SimPortConnectionPayload>();
                    if (!sess || !data) {
                        return ActionResult::failure(
                            "Invalid context or payload for sim.connect_ports");
                    }
                    if (!sess->sim().connectPorts(
                            data->src, data->dst, data->overrideExisting)) {
                        return ActionResult::failure(
                            "SimulationEngine rejected port connection");
                    }
                    if (sess->hasSubSystem<ProjectTx>()) {
                        auto txn = sess->getSubSystem<ProjectTx>();
                        const UUID txnSceneId =
                            ctx.sceneCtx.sceneId != UUID::null
                                ? ctx.sceneCtx.sceneId
                                : sess->scenes().getRootSceneId();
                        if (txnSceneId != UUID::null) {
                            auto scope = txn->beginScope(txnSceneId);
                            scope->recordSimOp(SimTxnOp{
                                .type = SimOpType::connectPorts,
                                .src = data->src,
                                .dst = data->dst,
                            });
                            scope.commit();
                        }
                    }
                    return ActionResult::success();
                },
        };
        registerAction(std::move(simConnectPortsAction));

        ActionDesc simDisconnectPortsAction{
            .name = "sim.disconnect_ports",
            .description =
                "Disconnects two ports directly in SimulationEngine (recorded "
                "in transaction when active)",
            .scope = ActionScope::project,
            .defaultTriggers = {},
            .canExecuteCB =
                [](const ActionExecCtx &ctx) {
                    const auto *data =
                        ctx.getPayload<Actions::SimPortConnectionPayload>();
                    return ctx.resolveSession() != nullptr && data != nullptr &&
                           data->src.componentId != UUID::null &&
                           data->dst.componentId != UUID::null;
                },
            .executeCB =
                [](ActionExecCtx ctx) -> ActionResult {
                    auto sess = ctx.resolveSession();
                    const auto *data =
                        ctx.getPayload<Actions::SimPortConnectionPayload>();
                    if (!sess || !data) {
                        return ActionResult::failure(
                            "Invalid context or payload for "
                            "sim.disconnect_ports");
                    }
                    auto outRef = data->src;
                    auto inRef = data->dst;
                    if (outRef.direction ==
                            ::Bess::SimEngine::PortDirection::input &&
                        inRef.direction ==
                            ::Bess::SimEngine::PortDirection::output) {
                        std::swap(outRef, inRef);
                    }

                    bool existed = false;
                    if (outRef.index >= 0) {
                        const auto bundle =
                            sess->sim().getConnections(outRef.componentId);
                        if (static_cast<size_t>(outRef.index) <
                            bundle.outputs.size()) {
                            for (const auto &[otherId, otherIdx] :
                                 bundle.outputs[static_cast<size_t>(
                                     outRef.index)]) {
                                if (otherId == inRef.componentId &&
                                    otherIdx == inRef.index) {
                                    existed = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (!existed) {
                        return ActionResult::success(false);
                    }

                    sess->sim().deleteConnection(outRef, inRef);
                    if (sess->hasSubSystem<ProjectTx>()) {
                        auto txn = sess->getSubSystem<ProjectTx>();
                        const UUID txnSceneId =
                            ctx.sceneCtx.sceneId != UUID::null
                                ? ctx.sceneCtx.sceneId
                                : sess->scenes().getRootSceneId();
                        if (txnSceneId != UUID::null) {
                            auto scope = txn->beginScope(txnSceneId);
                            scope->recordSimOp(SimTxnOp{
                                .type = SimOpType::deleteConnection,
                                .src = outRef,
                                .dst = inRef,
                            });
                            scope.commit();
                        }
                    }
                    return ActionResult::success(true);
                },
        };
        registerAction(std::move(simDisconnectPortsAction));
    }

    void ActionSubSystem::onDestroy() {
        clear();
    }

    bool ActionSubSystem::registerAction(ActionDesc action) {
        if (action.name.empty()) {
            BESS_ERROR("Action name cannot be empty");
            return false;
        }

        if (action.executeCB == nullptr) {
            BESS_ERROR("Action {} execute callback cannot be null",
                       action.name);
            return false;
        }

        if (action.scope == ActionScope::none) {
            BESS_ERROR("Action '{}' must declare a valid scope", action.name);
            return false;
        }

        if (m_actions.contains(action.name)) {
            BESS_ERROR("Action with name '{}' already exists", action.name);
            return false;
        }

        std::vector<ActionTrigger> normalizedTriggers;
        normalizedTriggers.reserve(action.defaultTriggers.size());
        HashSet<uint64_t> seenHashes;
        for (ActionTrigger trigger : action.defaultTriggers) {
            if (trigger.manualTrigger) {
                continue;
            }
            if (trigger.scope == ActionScope::none) {
                trigger.scope = action.scope;
            }
            const uint64_t hash = trigger.toUint64();
            if (seenHashes.contains(hash)) {
                BESS_ERROR("Action '{}' specifies duplicate trigger '{}'",
                           action.name,
                           hash);
                return false;
            }
            if (m_triggerToActionNameMap.contains(hash)) {
                BESS_ERROR("Action '{}' trigger '{}' conflicts with '{}'",
                           action.name,
                           hash,
                           m_triggerToActionNameMap.at(hash));
                return false;
            }
            seenHashes.insert(hash);
            normalizedTriggers.push_back(trigger);
        }

        const std::string actionName = action.name;
        action.defaultTriggers = normalizedTriggers;
        m_actions.emplace(actionName, std::move(action));

        for (const auto &trigger : normalizedTriggers) {
            m_triggerToActionNameMap[trigger.toUint64()] = actionName;
        }
        m_actionToTriggersMap[actionName] = std::move(normalizedTriggers);

        return true;
    }

    bool ActionSubSystem::unregisterAction(const std::string &actionName) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return false;
        }

        unbindAllTriggers(actionName);
        m_actionToTriggersMap.erase(actionName);
        m_actions.erase(it);

        return true;
    }

    bool ActionSubSystem::bindTrigger(const std::string &actionName,
                                      ActionTrigger trigger,
                                      bool replaceConflict) {
        auto actionIt = m_actions.find(actionName);
        if (actionIt == m_actions.end()) {
            BESS_ERROR("Cannot bind trigger to unknown action '{}'", actionName);
            return false;
        }

        if (trigger.manualTrigger) {
            BESS_WARN("Cannot bind a manual trigger to action '{}'", actionName);
            return false;
        }

        if (trigger.scope == ActionScope::none) {
            trigger.scope = actionIt->second.scope;
        }

        const uint64_t hash = trigger.toUint64();
        if (auto existing = m_triggerToActionNameMap.find(hash);
            existing != m_triggerToActionNameMap.end()) {
            if (existing->second == actionName) {
                return true;
            }
            if (!replaceConflict) {
                BESS_WARN("Trigger '{}' is already bound to action '{}'",
                          hash,
                          existing->second);
                return false;
            }
            unbindTrigger(hash);
        }

        m_triggerToActionNameMap[hash] = actionName;
        m_actionToTriggersMap[actionName].push_back(trigger);
        return true;
    }

    bool ActionSubSystem::unbindTrigger(uint64_t triggerHash) {
        auto mapIt = m_triggerToActionNameMap.find(triggerHash);
        if (mapIt == m_triggerToActionNameMap.end()) {
            return false;
        }

        const std::string actionName = mapIt->second;
        m_triggerToActionNameMap.erase(mapIt);

        if (auto listIt = m_actionToTriggersMap.find(actionName);
            listIt != m_actionToTriggersMap.end()) {
            std::erase_if(listIt->second, [triggerHash](const ActionTrigger &t) {
                return t.toUint64() == triggerHash;
            });
        }
        return true;
    }

    void ActionSubSystem::unbindAllTriggers(const std::string &actionName) {
        auto listIt = m_actionToTriggersMap.find(actionName);
        if (listIt == m_actionToTriggersMap.end()) {
            return;
        }

        for (const auto &trigger : listIt->second) {
            const uint64_t hash = trigger.toUint64();
            if (auto mapIt = m_triggerToActionNameMap.find(hash);
                mapIt != m_triggerToActionNameMap.end() &&
                mapIt->second == actionName) {
                m_triggerToActionNameMap.erase(mapIt);
            }
        }
        listIt->second.clear();
    }

    bool ActionSubSystem::rebindAction(
        const std::string &actionName,
        const std::vector<ActionTrigger> &triggers,
        bool replaceConflict) {
        auto actionIt = m_actions.find(actionName);
        if (actionIt == m_actions.end()) {
            BESS_ERROR("Cannot rebind unknown action '{}'", actionName);
            return false;
        }

        std::vector<ActionTrigger> normalized;
        normalized.reserve(triggers.size());
        HashSet<uint64_t> seenHashes;
        for (ActionTrigger trigger : triggers) {
            if (trigger.manualTrigger) {
                continue;
            }
            if (trigger.scope == ActionScope::none) {
                trigger.scope = actionIt->second.scope;
            }
            const uint64_t hash = trigger.toUint64();
            if (seenHashes.contains(hash)) {
                continue;
            }
            if (!replaceConflict) {
                if (auto existing = m_triggerToActionNameMap.find(hash);
                    existing != m_triggerToActionNameMap.end() &&
                    existing->second != actionName) {
                    BESS_WARN("Cannot rebind '{}': trigger '{}' is already "
                              "bound to '{}'",
                              actionName,
                              hash,
                              existing->second);
                    return false;
                }
            }
            seenHashes.insert(hash);
            normalized.push_back(trigger);
        }

        unbindAllTriggers(actionName);
        for (const auto &trigger : normalized) {
            bindTrigger(actionName, trigger, replaceConflict);
        }
        return true;
    }

    const std::vector<ActionTrigger> &
    ActionSubSystem::getTriggers(const std::string &actionName) const {
        static const std::vector<ActionTrigger> kEmpty{};
        auto it = m_actionToTriggersMap.find(actionName);
        if (it == m_actionToTriggersMap.end()) {
            return kEmpty;
        }
        return it->second;
    }

    const std::string *
    ActionSubSystem::findActionByTrigger(uint64_t triggerHash) const {
        auto it = m_triggerToActionNameMap.find(triggerHash);
        if (it == m_triggerToActionNameMap.end()) {
            return nullptr;
        }
        return &it->second;
    }

    bool ActionSubSystem::canExecute(const std::string &actionName,
                                     const ActionExecCtx &ctx) const {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end() || !it->second.executeCB) {
            return false;
        }
        if (it->second.canExecuteCB) {
            if (ctx.sceneCtx.state == nullptr &&
                ctx.sceneCtx.sceneId != UUID::null) {
                ActionExecCtx resolved = ctx;
                if (auto sess = resolved.resolveSession()) {
                    if (const auto scene = sess->scenes().getSceneWithId(
                            resolved.sceneCtx.sceneId)) {
                        resolved.sceneCtx.state = scene->getSceneState().get();
                    }
                }
                return it->second.canExecuteCB(resolved);
            }
            return it->second.canExecuteCB(ctx);
        }
        return true;
    }

    bool ActionSubSystem::canExecute(uint64_t triggerHash,
                                     const ActionExecCtx &ctx) const {
        const std::string *name = findActionByTrigger(triggerHash);
        if (!name) {
            return false;
        }
        return canExecute(*name, ctx);
    }

    ActionResult ActionSubSystem::executeAction(const std::string &actionName,
                                                ActionExecCtx ctx) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return ActionResult::failure("Action '" + actionName +
                                         "' does not exist");
        }

        if (!it->second.executeCB) {
            BESS_ERROR("No callback found for action '{}'", actionName);
            return ActionResult::failure("No callback found for action '" +
                                         actionName + "'");
        }

        if (ctx.sceneCtx.state == nullptr &&
            ctx.sceneCtx.sceneId != UUID::null) {
            if (auto sess = ctx.resolveSession()) {
                if (const auto scene =
                        sess->scenes().getSceneWithId(ctx.sceneCtx.sceneId)) {
                    ctx.sceneCtx.state = scene->getSceneState().get();
                }
            }
        }

        if (it->second.canExecuteCB && !it->second.canExecuteCB(ctx)) {
            return ActionResult::failure("Action '" + actionName +
                                         "' cannot execute in current context");
        }

        return it->second.executeCB(std::move(ctx));
    }

    ActionResult ActionSubSystem::executeAction(uint64_t triggerHash,
                                                ActionExecCtx ctx) {
        const std::string *name = findActionByTrigger(triggerHash);
        if (!name) {
            return ActionResult::failure("No action bound to trigger");
        }

        return executeAction(*name, std::move(ctx));
    }

    ActionResult ActionSubSystem::runAtomic(
        const std::shared_ptr<ProjectSession> &session,
        const UUID &sceneId,
        const std::function<ActionResult()> &fn) {
        if (!fn) {
            return ActionResult::failure("No callback provided for runAtomic");
        }

        std::shared_ptr<ProjectSession> sess = session;
        if (!sess && GAppContext::getInstance().hasSubSystem<ProjectSession>()) {
            sess = GAppContext::getInstance().getSubSystem<ProjectSession>();
        }

        if (!sess || !sess->hasSubSystem<ProjectTx>()) {
            return fn();
        }

        const UUID txnSceneId =
            sceneId != UUID::null ? sceneId : sess->scenes().getRootSceneId();
        if (txnSceneId == UUID::null) {
            return fn();
        }

        auto scope = sess->getSubSystem<ProjectTx>()->beginScope(txnSceneId);
        ActionResult res = fn();
        if (res.ok) {
            scope.commit();
        } else {
            scope.cancel();
        }
        return res;
    }

    bool ActionSubSystem::hasAction(const uint64_t &triggerHash) const {
        auto it = m_triggerToActionNameMap.find(triggerHash);
        return it != m_triggerToActionNameMap.end() &&
               m_actions.contains(it->second);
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

        auto actionIt = m_actions.find(it->second);
        if (actionIt == m_actions.end()) {
            return false;
        }

        return actionIt->second.scope == scope;
    }

    ActionScope ActionSubSystem::getScope(uint64_t triggerHash) const {
        if (!hasAction(triggerHash)) {
            throw std::runtime_error("Action with trigger hash does not exist");
        }

        const std::string &actionName = m_triggerToActionNameMap.at(triggerHash);
        return m_actions.at(actionName).scope;
    }

    void ActionSubSystem::clear() {
        m_actions.clear();
        m_triggerToActionNameMap.clear();
        m_actionToTriggersMap.clear();
    }

} // namespace Bess::Core::ActionSystem
