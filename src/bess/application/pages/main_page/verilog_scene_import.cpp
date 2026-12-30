#include "pages/main_page/verilog_scene_import.h"

#include "bess_core/scene/connection_ops.h"
#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/sub_systems/action_system/actions/scene/scene_action_payloads.h"
#include "common/logger.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Bess::Pages {
    namespace {
        namespace Act = Core::ActionSystem;
        namespace ActPayloads = Core::ActionSystem::Actions;
        using SimEngine::ConnectionBundle;
        using SimEngine::PortDirection;
        using SimEngine::PortRef;
        using SimEngine::SignalKind;
        using SimEngine::SimulationState;
        using Verilog::ImportedModuleInstance;
        using Verilog::ImportedSlotEndpoint;
        using Verilog::SimEngineImportResult;

        struct ImportedModuleRecord {
            std::string instancePath;
            UUID ownerSceneId = UUID::null;
            UUID modEntityId = UUID::null;
            UUID wrapperSimId = UUID::null;
            UUID innerSceneId = UUID::null;
            UUID inputEntityId = UUID::null;
            UUID outputEntityId = UUID::null;
            UUID moduleInputSimId = UUID::null;
            UUID moduleOutputSimId = UUID::null;
        };

        struct SimStateRestoreGuard {
            std::shared_ptr<ProjectSession> session;
            Act::ActionSubSystem *actionSys = nullptr;
            SimulationState previousState = SimulationState::paused;
            bool active = false;

            ~SimStateRestoreGuard() {
                if (!active || !actionSys || !session) {
                    return;
                }
                actionSys->executeAction(
                    "sim.set_state",
                    Act::ActionExecCtx::forProject(session),
                    ActPayloads::SetSimStatePayload{
                        .state = previousState,
                        .waitUntilStable = false,
                    });
            }
        };

        size_t instanceDepth(std::string_view path) {
            return static_cast<size_t>(std::ranges::count(path, '/'));
        }

        std::string instanceDisplayName(std::string_view path) {
            const size_t slash = path.find_last_of('/');
            if (slash == std::string_view::npos) {
                return std::string(path);
            }
            return std::string(path.substr(slash + 1));
        }

        bool isInstancePathOrDescendant(std::string_view path,
                                        std::string_view instancePath) {
            if (path == instancePath) {
                return true;
            }
            if (!path.starts_with(instancePath)) {
                return false;
            }
            return path.size() > instancePath.size() &&
                   path[instancePath.size()] == '/';
        }

        std::string endpointKey(UUID componentId,
                                PortDirection direction,
                                int portIndex,
                                SignalKind signalKind = SignalKind::digital) {
            return std::to_string(static_cast<uint64_t>(componentId)) + ":" +
                   std::to_string(static_cast<int>(direction)) + ":" +
                   std::to_string(static_cast<int>(signalKind)) + ":" +
                   std::to_string(portIndex);
        }

        std::string endpointKey(const ImportedSlotEndpoint &endpoint) {
            return endpointKey(endpoint.componentId,
                               endpoint.direction,
                               endpoint.portIndex,
                               endpoint.signalKind);
        }

        PortRef makeDigitalPortRef(UUID componentId,
                                   PortDirection direction,
                                   int index) {
            return PortRef{
                .componentId = componentId,
                .direction = direction,
                .signalKind = SignalKind::digital,
                .index = index,
            };
        }

        std::optional<size_t>
        findBoundarySlotIndex(const std::vector<std::string> &slotNames,
                              const std::string &portName,
                              size_t bitIndex) {
            if (slotNames.empty()) {
                return std::nullopt;
            }

            if (bitIndex == 0) {
                const auto it = std::ranges::find(slotNames, portName);
                if (it != slotNames.end()) {
                    return static_cast<size_t>(
                        std::distance(slotNames.begin(), it));
                }
            }

            const std::string bitName =
                portName + "[" + std::to_string(bitIndex) + "]";
            const auto bitIt = std::ranges::find(slotNames, bitName);
            if (bitIt != slotNames.end()) {
                return static_cast<size_t>(
                    std::distance(slotNames.begin(), bitIt));
            }

            return std::nullopt;
        }

        bool isOwnedByInstance(const SimEngineImportResult &result,
                               const std::unordered_set<UUID> &topIoSimIds,
                               const std::unordered_map<UUID, std::string>
                                   &modulePathByWrapperSimId,
                               const UUID &componentId,
                               std::string_view instancePath) {
            // Top IO components live in the root scene so their nets bridge
            // cleanly through the top module wrapper.
            if (topIoSimIds.contains(componentId)) {
                return false;
            }

            const auto it = result.componentInstancePathById.find(componentId);
            if (it != result.componentInstancePathById.end() &&
                isInstancePathOrDescendant(it->second, instancePath)) {
                return true;
            }

            if (const auto modIt = modulePathByWrapperSimId.find(componentId);
                modIt != modulePathByWrapperSimId.end() &&
                isInstancePathOrDescendant(modIt->second, instancePath)) {
                return true;
            }

            return false;
        }

        ActPayloads::SceneNodeInfo
        queryNodeInfo(const std::shared_ptr<ProjectSession> &session,
                      Act::ActionSubSystem &actionSys,
                      const UUID &sceneId,
                      const UUID &entityId) {
            const auto res = actionSys.executeAction(
                "scene.get_node_info",
                Act::ActionExecCtx::forSceneId(session, sceneId),
                ActPayloads::GetNodeInfoPayload{.entityId = entityId});
            if (!res.ok) {
                throw std::runtime_error("scene.get_node_info failed: " +
                                         res.message);
            }
            const auto *info = res.getValue<ActPayloads::SceneNodeInfo>();
            if (!info) {
                throw std::runtime_error(
                    "scene.get_node_info returned no SceneNodeInfo payload");
            }
            return *info;
        }

        ConnectionBundle
        querySimConnections(const std::shared_ptr<ProjectSession> &session,
                            Act::ActionSubSystem &actionSys,
                            const UUID &simId) {
            const auto res = actionSys.executeAction(
                "sim.get_connections",
                Act::ActionExecCtx::forProject(session),
                ActPayloads::GetSimConnectionsPayload{.simId = simId});
            if (!res.ok) {
                throw std::runtime_error("sim.get_connections failed: " +
                                         res.message);
            }
            const auto *bundle = res.getValue<ConnectionBundle>();
            if (!bundle) {
                throw std::runtime_error(
                    "sim.get_connections returned no ConnectionBundle payload");
            }
            return *bundle;
        }

        void connectSimEdge(const std::shared_ptr<ProjectSession> &session,
                            Act::ActionSubSystem &actionSys,
                            const UUID &sceneId,
                            const PortRef &src,
                            const PortRef &dst) {
            const auto res = actionSys.executeAction(
                "sim.connect_ports",
                Act::ActionExecCtx::forSceneId(session, sceneId),
                ActPayloads::SimPortConnectionPayload{
                    .src = src,
                    .dst = dst,
                    .overrideExisting = false,
                });
            if (!res.ok) {
                BESS_TRACE("[VerilogImport] sim.connect_ports skipped: {}",
                           res.message);
            }
        }

        void disconnectSimEdge(const std::shared_ptr<ProjectSession> &session,
                               Act::ActionSubSystem &actionSys,
                               const UUID &sceneId,
                               const PortRef &src,
                               const PortRef &dst) {
            const auto res = actionSys.executeAction(
                "sim.disconnect_ports",
                Act::ActionExecCtx::forSceneId(session, sceneId),
                ActPayloads::SimPortConnectionPayload{
                    .src = src,
                    .dst = dst,
                });
            if (!res.ok) {
                BESS_WARN("[VerilogImport] sim.disconnect_ports failed: {}",
                          res.message);
            }
        }

        void configureModulePortsViaActions(
            const std::shared_ptr<ProjectSession> &session,
            Act::ActionSubSystem &actionSys,
            const ImportedModuleRecord &modRec,
            const ImportedModuleInstance &instance) {
            const size_t targetInCount =
                std::max<size_t>(1, instance.inputSlotNames.size());
            const size_t targetOutCount =
                std::max<size_t>(1, instance.outputSlotNames.size());

            auto inputInfo = queryNodeInfo(
                session, actionSys, modRec.innerSceneId, modRec.inputEntityId);
            if (inputInfo.outputPortIds.size() < targetInCount) {
                const int growBy = static_cast<int>(
                    targetInCount - inputInfo.outputPortIds.size());
                const auto res = actionSys.executeAction(
                    "scene.resize_port_side",
                    Act::ActionExecCtx::forSceneId(session,
                                                   modRec.innerSceneId),
                    ActPayloads::ResizePortSidePayload{
                        .entityId = modRec.inputEntityId,
                        .direction = PortDirection::output,
                        .delta = growBy,
                    });
                if (!res.ok) {
                    throw std::runtime_error(
                        "Failed to grow module input boundary for '" +
                        modRec.instancePath + "': " + res.message);
                }
                inputInfo = queryNodeInfo(session,
                                          actionSys,
                                          modRec.innerSceneId,
                                          modRec.inputEntityId);
            }

            auto outputInfo = queryNodeInfo(
                session, actionSys, modRec.innerSceneId, modRec.outputEntityId);
            if (outputInfo.inputPortIds.size() < targetOutCount) {
                const int growBy = static_cast<int>(
                    targetOutCount - outputInfo.inputPortIds.size());
                const auto res = actionSys.executeAction(
                    "scene.resize_port_side",
                    Act::ActionExecCtx::forSceneId(session,
                                                   modRec.innerSceneId),
                    ActPayloads::ResizePortSidePayload{
                        .entityId = modRec.outputEntityId,
                        .direction = PortDirection::input,
                        .delta = growBy,
                    });
                if (!res.ok) {
                    throw std::runtime_error(
                        "Failed to grow module output boundary for '" +
                        modRec.instancePath + "': " + res.message);
                }
                outputInfo = queryNodeInfo(session,
                                           actionSys,
                                           modRec.innerSceneId,
                                           modRec.outputEntityId);
            }

            // Renaming inner boundary ports automatically mirrors labels and
            // node widths to the enclosing Module wrapper.
            const size_t inLabelCount = std::min(
                instance.inputSlotNames.size(), inputInfo.outputPortIds.size());
            for (size_t i = 0; i < inLabelCount; ++i) {
                const auto res = actionSys.executeAction(
                    "scene.rename_entity",
                    Act::ActionExecCtx::forSceneId(session,
                                                   modRec.innerSceneId),
                    ActPayloads::RenameEntityPayload{
                        .entityId = inputInfo.outputPortIds[i],
                        .name = instance.inputSlotNames[i],
                    });
                if (!res.ok) {
                    throw std::runtime_error(
                        "Failed to rename module input port: " + res.message);
                }
            }

            const size_t outLabelCount =
                std::min(instance.outputSlotNames.size(),
                         outputInfo.inputPortIds.size());
            for (size_t i = 0; i < outLabelCount; ++i) {
                const auto res = actionSys.executeAction(
                    "scene.rename_entity",
                    Act::ActionExecCtx::forSceneId(session,
                                                   modRec.innerSceneId),
                    ActPayloads::RenameEntityPayload{
                        .entityId = outputInfo.inputPortIds[i],
                        .name = instance.outputSlotNames[i],
                    });
                if (!res.ok) {
                    throw std::runtime_error(
                        "Failed to rename module output port: " + res.message);
                }
            }
        }

        void bridgeModuleBoundaryViaActions(
            const SimEngineImportResult &result,
            const std::unordered_set<UUID> &topIoSimIds,
            const ImportedModuleInstance &instance,
            const ImportedModuleRecord &modRec,
            const std::unordered_map<UUID, std::string>
                &modulePathByWrapperSimId,
            const std::shared_ptr<ProjectSession> &session,
            Act::ActionSubSystem &actionSys) {
            const UUID wrapperId = modRec.wrapperSimId;
            const UUID moduleInputId = modRec.moduleInputSimId;
            const UUID moduleOutputId = modRec.moduleOutputSimId;

            auto inputBoundarySinks = instance.internalInputSinks;
            auto outputBoundaryDrivers = instance.internalOutputDrivers;
            std::unordered_map<std::string, size_t>
                topOutputTargetToBoundarySlot;

            if (instance.instancePath == result.topModuleName) {
                std::vector<std::unordered_set<std::string>> seenInputSinks(
                    inputBoundarySinks.size());
                std::vector<std::unordered_set<std::string>> seenOutputDrivers(
                    outputBoundaryDrivers.size());

                for (size_t i = 0; i < inputBoundarySinks.size(); ++i) {
                    for (const auto &ep : inputBoundarySinks[i]) {
                        seenInputSinks[i].insert(endpointKey(ep));
                    }
                }
                for (size_t i = 0; i < outputBoundaryDrivers.size(); ++i) {
                    for (const auto &ep : outputBoundaryDrivers[i]) {
                        seenOutputDrivers[i].insert(endpointKey(ep));
                    }
                }

                for (const auto &[portName, topInputId] :
                     result.topInputComponents) {
                    const auto topInputConns =
                        querySimConnections(session, actionSys, topInputId);
                    for (size_t srcSlot = 0;
                         srcSlot < topInputConns.outputs.size();
                         ++srcSlot) {
                        const auto portIndex = findBoundarySlotIndex(
                            instance.inputSlotNames, portName, srcSlot);
                        if (!portIndex.has_value() ||
                            *portIndex >= inputBoundarySinks.size()) {
                            continue;
                        }

                        for (const auto &[dstId, dstSlot] :
                             topInputConns.outputs[srcSlot]) {
                            if (dstId == wrapperId || dstId == moduleInputId) {
                                continue;
                            }
                            if (!isOwnedByInstance(result,
                                                   topIoSimIds,
                                                   modulePathByWrapperSimId,
                                                   dstId,
                                                   instance.instancePath)) {
                                continue;
                            }

                            const ImportedSlotEndpoint endpoint{
                                .componentId = dstId,
                                .direction = PortDirection::input,
                                .portIndex = dstSlot,
                            };
                            if (seenInputSinks[*portIndex]
                                    .insert(endpointKey(endpoint))
                                    .second) {
                                inputBoundarySinks[*portIndex].push_back(
                                    endpoint);
                            }
                        }
                    }
                }

                for (const auto &[portName, topOutputId] :
                     result.topOutputComponents) {
                    const auto topOutputConns =
                        querySimConnections(session, actionSys, topOutputId);
                    for (size_t dstSlot = 0;
                         dstSlot < topOutputConns.inputs.size();
                         ++dstSlot) {
                        const auto portIndex = findBoundarySlotIndex(
                            instance.outputSlotNames, portName, dstSlot);
                        if (!portIndex.has_value() ||
                            *portIndex >= outputBoundaryDrivers.size()) {
                            continue;
                        }

                        topOutputTargetToBoundarySlot[endpointKey(
                            topOutputId,
                            PortDirection::input,
                            static_cast<int>(dstSlot))] = *portIndex;

                        for (const auto &[srcId, srcSlot] :
                             topOutputConns.inputs[dstSlot]) {
                            if (srcId == wrapperId || srcId == moduleOutputId) {
                                continue;
                            }
                            if (!isOwnedByInstance(result,
                                                   topIoSimIds,
                                                   modulePathByWrapperSimId,
                                                   srcId,
                                                   instance.instancePath)) {
                                continue;
                            }

                            const ImportedSlotEndpoint endpoint{
                                .componentId = srcId,
                                .direction = PortDirection::output,
                                .portIndex = srcSlot,
                            };
                            if (seenOutputDrivers[*portIndex]
                                    .insert(endpointKey(endpoint))
                                    .second) {
                                outputBoundaryDrivers[*portIndex].push_back(
                                    endpoint);
                            }
                        }
                    }
                }
            }

            for (size_t portIndex = 0; portIndex < inputBoundarySinks.size();
                 ++portIndex) {
                std::unordered_set<std::string> seenSources;
                for (const auto &sink : inputBoundarySinks[portIndex]) {
                    const auto connections = querySimConnections(
                        session, actionSys, sink.componentId);
                    if (sink.portIndex < 0 ||
                        sink.portIndex >=
                            static_cast<int>(connections.inputs.size())) {
                        continue;
                    }

                    const auto incomingConnections =
                        connections.inputs[sink.portIndex];
                    const PortRef sinkRef{
                        .componentId = sink.componentId,
                        .direction = sink.direction,
                        .signalKind = sink.signalKind,
                        .index = sink.portIndex,
                    };

                    for (const auto &[srcId, srcSlotIndex] :
                         incomingConnections) {
                        if (srcId == moduleInputId || srcId == wrapperId) {
                            continue;
                        }
                        if (isOwnedByInstance(result,
                                              topIoSimIds,
                                              modulePathByWrapperSimId,
                                              srcId,
                                              instance.instancePath)) {
                            continue;
                        }

                        const PortRef extSrcRef = makeDigitalPortRef(
                            srcId, PortDirection::output, srcSlotIndex);
                        disconnectSimEdge(session,
                                          actionSys,
                                          modRec.ownerSceneId,
                                          extSrcRef,
                                          sinkRef);

                        const std::string key = endpointKey(
                            srcId, PortDirection::output, srcSlotIndex);
                        if (!seenSources.insert(key).second) {
                            continue;
                        }

                        connectSimEdge(
                            session,
                            actionSys,
                            modRec.ownerSceneId,
                            extSrcRef,
                            makeDigitalPortRef(wrapperId,
                                               PortDirection::input,
                                               static_cast<int>(portIndex)));
                    }

                    connectSimEdge(
                        session,
                        actionSys,
                        modRec.innerSceneId,
                        makeDigitalPortRef(moduleInputId,
                                           PortDirection::output,
                                           static_cast<int>(portIndex)),
                        sinkRef);
                }
            }

            for (size_t portIndex = 0; portIndex < outputBoundaryDrivers.size();
                 ++portIndex) {
                std::unordered_set<std::string> seenTargets;
                for (const auto &driver : outputBoundaryDrivers[portIndex]) {
                    const PortRef driverRef{
                        .componentId = driver.componentId,
                        .direction = driver.direction,
                        .signalKind = driver.signalKind,
                        .index = driver.portIndex,
                    };

                    connectSimEdge(
                        session,
                        actionSys,
                        modRec.innerSceneId,
                        driverRef,
                        makeDigitalPortRef(moduleOutputId,
                                           PortDirection::input,
                                           static_cast<int>(portIndex)));

                    const auto connections = querySimConnections(
                        session, actionSys, driver.componentId);
                    if (driver.portIndex < 0 ||
                        driver.portIndex >=
                            static_cast<int>(connections.outputs.size())) {
                        continue;
                    }

                    const auto outgoingConnections =
                        connections.outputs[driver.portIndex];
                    for (const auto &[dstId, dstSlotIndex] :
                         outgoingConnections) {
                        if (dstId == moduleOutputId || dstId == wrapperId) {
                            continue;
                        }

                        if (!topOutputTargetToBoundarySlot.empty()) {
                            const std::string targetKey = endpointKey(
                                dstId, PortDirection::input, dstSlotIndex);
                            const auto mappedIt =
                                topOutputTargetToBoundarySlot.find(targetKey);
                            if (mappedIt !=
                                    topOutputTargetToBoundarySlot.end() &&
                                mappedIt->second != portIndex) {
                                continue;
                            }
                        }

                        if (isOwnedByInstance(result,
                                              topIoSimIds,
                                              modulePathByWrapperSimId,
                                              dstId,
                                              instance.instancePath)) {
                            continue;
                        }

                        const PortRef extDstRef = makeDigitalPortRef(
                            dstId, PortDirection::input, dstSlotIndex);
                        disconnectSimEdge(session,
                                          actionSys,
                                          modRec.ownerSceneId,
                                          driverRef,
                                          extDstRef);

                        const std::string key = endpointKey(
                            dstId, PortDirection::input, dstSlotIndex);
                        if (!seenTargets.insert(key).second) {
                            continue;
                        }

                        connectSimEdge(
                            session,
                            actionSys,
                            modRec.ownerSceneId,
                            makeDigitalPortRef(wrapperId,
                                               PortDirection::output,
                                               static_cast<int>(portIndex)),
                            extDstRef);
                    }
                }
            }
        }

        void connectVisibleSceneEdgesViaActions(
            const std::shared_ptr<ProjectSession> &session,
            Act::ActionSubSystem &actionSys,
            const UUID &sceneId,
            const std::unordered_map<UUID, ActPayloads::SceneNodeInfo>
                &nodesBySimId) {
            std::unordered_set<std::string> createdEdges;

            for (const auto &[srcSimId, srcInfo] : nodesBySimId) {
                const auto bundle =
                    querySimConnections(session, actionSys, srcSimId);
                for (size_t srcSlot = 0; srcSlot < bundle.outputs.size();
                     ++srcSlot) {
                    if (srcSlot >= srcInfo.outputPortIds.size()) {
                        continue;
                    }
                    const UUID startPortId = srcInfo.outputPortIds[srcSlot];
                    if (startPortId == UUID::null) {
                        continue;
                    }

                    for (const auto &[dstSimId, dstSlot] :
                         bundle.outputs[srcSlot]) {
                        const auto dstIt = nodesBySimId.find(dstSimId);
                        if (dstIt == nodesBySimId.end() || dstSlot < 0 ||
                            static_cast<size_t>(dstSlot) >=
                                dstIt->second.inputPortIds.size()) {
                            continue;
                        }

                        const UUID endPortId =
                            dstIt->second
                                .inputPortIds[static_cast<size_t>(dstSlot)];
                        if (endPortId == UUID::null ||
                            startPortId == endPortId) {
                            continue;
                        }

                        const std::string key =
                            std::to_string(static_cast<uint64_t>(startPortId)) +
                            ":" +
                            std::to_string(static_cast<uint64_t>(endPortId));
                        if (!createdEdges.insert(key).second) {
                            continue;
                        }

                        const auto connRes = actionSys.executeAction(
                            "scene.connect_ports",
                            Act::ActionExecCtx::forSceneId(session, sceneId),
                            Core::Canvas::Connections::ConnectPortsUserData{
                                .portAId = startPortId,
                                .portBId = endPortId,
                                .adoptExistingSimEdge = true,
                            });
                        if (!connRes.ok) {
                            BESS_WARN("[VerilogImport] Failed to adopt visual "
                                      "wire in scene {}: {}",
                                      static_cast<uint64_t>(sceneId),
                                      connRes.message);
                        }
                    }
                }
            }
        }

        UUID addExistingSimComponentViaAction(
            const std::shared_ptr<ProjectSession> &session,
            Act::ActionSubSystem &actionSys,
            const UUID &sceneId,
            const UUID &simId,
            const std::string &nameOverride) {
            const auto res = actionSys.executeAction(
                ActPayloads::AddCompAction::Name,
                Act::ActionExecCtx::forSceneId(session, sceneId),
                ActPayloads::AddCompAction::UserData{
                    .pos = glm::vec3{0.f, 0.f, 0.f},
                    .compDef = nullptr,
                    .existingSimId = simId,
                    .nameOverride = nameOverride,
                });
            if (!res.ok) {
                throw std::runtime_error(
                    "scene.add_comp failed for imported sim ID: " +
                    res.message);
            }
            const UUID entityId = res.valueOr(UUID::null);
            if (entityId == UUID::null) {
                throw std::runtime_error(
                    "scene.add_comp returned null entity UUID");
            }
            return entityId;
        }
    } // namespace

    void populateSceneFromVerilogImportResult(
        const Verilog::SimEngineImportResult &result,
        const std::shared_ptr<ProjectSession> &session,
        Core::ActionSystem::ActionSubSystem &actionSys,
        const UUID &requestedRootSceneId) {
        if (!session) {
            throw std::runtime_error(
                "ProjectSession is required for Verilog scene import");
        }

        UUID rootSceneId = requestedRootSceneId;
        if (rootSceneId == UUID::null) {
            const auto rootRes = actionSys.executeAction(
                "scene.get_root_scene_id",
                Act::ActionExecCtx::forProject(session));
            if (!rootRes.ok) {
                throw std::runtime_error("Could not resolve root Scene ID: " +
                                         rootRes.message);
            }
            rootSceneId = rootRes.valueOr(UUID::null);
        }
        if (rootSceneId == UUID::null) {
            throw std::runtime_error("Root Scene ID is null");
        }

        // Pause and quiesce the simulation loop before mutating graph topology.
        SimStateRestoreGuard simGuard;
        simGuard.session = session;
        simGuard.actionSys = &actionSys;
        if (const auto pauseRes =
                actionSys.executeAction("sim.set_state",
                                        Act::ActionExecCtx::forProject(session),
                                        ActPayloads::SetSimStatePayload{
                                            .state = SimulationState::paused,
                                            .waitUntilStable = true,
                                            .maxWaitMs = 200,
                                        });
            pauseRes.ok) {
            simGuard.previousState = pauseRes.valueOr(SimulationState::paused);
            simGuard.active = true;
        }

        const auto importRes = actionSys.runAtomic(
            session, rootSceneId, [&]() -> Act::ActionResult {
                std::unordered_map<UUID, std::string> topIoNameBySimId;
                std::unordered_set<UUID> topIoSimIds;
                for (const auto &[portName, simId] :
                     result.topInputComponents) {
                    topIoNameBySimId[simId] = portName;
                    topIoSimIds.insert(simId);
                }
                for (const auto &[portName, simId] :
                     result.topOutputComponents) {
                    topIoNameBySimId[simId] = portName;
                    topIoSimIds.insert(simId);
                }

                std::vector<std::pair<std::string, ImportedModuleInstance>>
                    modulePaths;
                modulePaths.reserve(result.instancesByPath.size());
                for (const auto &[path, instance] : result.instancesByPath) {
                    modulePaths.emplace_back(path, instance);
                }
                std::ranges::sort(
                    modulePaths, [](const auto &lhs, const auto &rhs) {
                        const size_t lhsDepth = instanceDepth(lhs.first);
                        const size_t rhsDepth = instanceDepth(rhs.first);
                        if (lhsDepth != rhsDepth) {
                            return lhsDepth < rhsDepth;
                        }
                        return lhs.first < rhs.first;
                    });

                // 1. Create the nested module hierarchy top-down.
                std::unordered_map<std::string, ImportedModuleRecord>
                    moduleByPath;
                std::unordered_map<UUID, std::string> modulePathByWrapperSimId;
                moduleByPath.reserve(modulePaths.size());
                modulePathByWrapperSimId.reserve(modulePaths.size());
                for (const auto &[path, instance] : modulePaths) {
                    UUID ownerSceneId = rootSceneId;
                    if (!instance.parentInstancePath.empty()) {
                        if (const auto parentIt =
                                moduleByPath.find(instance.parentInstancePath);
                            parentIt != moduleByPath.end()) {
                            ownerSceneId = parentIt->second.innerSceneId;
                        }
                    }

                    const auto modRes = actionSys.executeAction(
                        "scene.create_module",
                        Act::ActionExecCtx::forSceneId(session, ownerSceneId),
                        ActPayloads::CreateModulePayload{
                            .pos = glm::vec3{0.f, 0.f, 0.f},
                            .name = instanceDisplayName(path),
                        });
                    if (!modRes.ok) {
                        throw std::runtime_error(
                            "scene.create_module failed for '" + path +
                            "': " + modRes.message);
                    }
                    const UUID modEntityId = modRes.valueOr(UUID::null);
                    const auto modInfo = queryNodeInfo(
                        session, actionSys, ownerSceneId, modEntityId);
                    const auto inBndInfo = queryNodeInfo(session,
                                                         actionSys,
                                                         modInfo.innerSceneId,
                                                         modInfo.inputEntityId);
                    const auto outBndInfo =
                        queryNodeInfo(session,
                                      actionSys,
                                      modInfo.innerSceneId,
                                      modInfo.outputEntityId);

                    modulePathByWrapperSimId[modInfo.simId] = path;
                    moduleByPath.emplace(
                        path,
                        ImportedModuleRecord{
                            .instancePath = path,
                            .ownerSceneId = ownerSceneId,
                            .modEntityId = modEntityId,
                            .wrapperSimId = modInfo.simId,
                            .innerSceneId = modInfo.innerSceneId,
                            .inputEntityId = modInfo.inputEntityId,
                            .outputEntityId = modInfo.outputEntityId,
                            .moduleInputSimId = inBndInfo.simId,
                            .moduleOutputSimId = outBndInfo.simId,
                        });
                }

                // 2. Configure interfaces, bridge boundaries, populate inner
                // scenes, connect visual wires, and lay out bottom-up.
                for (auto it = modulePaths.rbegin(); it != modulePaths.rend();
                     ++it) {
                    const auto &path = it->first;
                    const auto &instance = it->second;
                    const auto &modRec = moduleByPath.at(path);

                    configureModulePortsViaActions(
                        session, actionSys, modRec, instance);
                    bridgeModuleBoundaryViaActions(result,
                                                   topIoSimIds,
                                                   instance,
                                                   modRec,
                                                   modulePathByWrapperSimId,
                                                   session,
                                                   actionSys);

                    std::unordered_map<UUID, ActPayloads::SceneNodeInfo>
                        innerNodesBySimId;
                    const auto inBndInfo = queryNodeInfo(session,
                                                         actionSys,
                                                         modRec.innerSceneId,
                                                         modRec.inputEntityId);
                    const auto outBndInfo =
                        queryNodeInfo(session,
                                      actionSys,
                                      modRec.innerSceneId,
                                      modRec.outputEntityId);
                    innerNodesBySimId[inBndInfo.simId] = inBndInfo;
                    innerNodesBySimId[outBndInfo.simId] = outBndInfo;

                    for (const UUID &simId : result.createdComponentIds) {
                        const auto ownerIt =
                            result.componentInstancePathById.find(simId);
                        if (ownerIt == result.componentInstancePathById.end() ||
                            ownerIt->second != instance.instancePath) {
                            continue;
                        }
                        if (instance.instancePath == result.topModuleName &&
                            topIoSimIds.contains(simId)) {
                            continue;
                        }

                        const UUID entId = addExistingSimComponentViaAction(
                            session, actionSys, modRec.innerSceneId, simId, {});
                        innerNodesBySimId[simId] = queryNodeInfo(
                            session, actionSys, modRec.innerSceneId, entId);
                    }

                    for (const auto &[childPath, childInstance] :
                         result.instancesByPath) {
                        if (childInstance.parentInstancePath !=
                            instance.instancePath) {
                            continue;
                        }
                        const auto childIt = moduleByPath.find(childPath);
                        if (childIt == moduleByPath.end()) {
                            continue;
                        }
                        const auto childInfo =
                            queryNodeInfo(session,
                                          actionSys,
                                          modRec.innerSceneId,
                                          childIt->second.modEntityId);
                        innerNodesBySimId[childInfo.simId] = childInfo;
                    }

                    connectVisibleSceneEdgesViaActions(session,
                                                       actionSys,
                                                       modRec.innerSceneId,
                                                       innerNodesBySimId);

                    (void)actionSys.executeAction(
                        "scene.auto_layout",
                        Act::ActionExecCtx::forSceneId(session,
                                                       modRec.innerSceneId));
                }

                // 3. Populate root scene, connect root wires, and lay out.
                std::unordered_map<UUID, ActPayloads::SceneNodeInfo>
                    rootNodesBySimId;
                const bool hasModules = !modulePaths.empty();

                for (const UUID &simId : result.createdComponentIds) {
                    const bool isTopIo = topIoSimIds.contains(simId);
                    const bool isUnowned =
                        !result.componentInstancePathById.contains(simId);
                    if (hasModules && !isTopIo && !isUnowned) {
                        continue;
                    }

                    std::string nameOverride;
                    if (const auto nameIt = topIoNameBySimId.find(simId);
                        nameIt != topIoNameBySimId.end()) {
                        nameOverride = nameIt->second;
                    }

                    const UUID entId = addExistingSimComponentViaAction(
                        session, actionSys, rootSceneId, simId, nameOverride);
                    rootNodesBySimId[simId] =
                        queryNodeInfo(session, actionSys, rootSceneId, entId);
                }

                for (const auto &[path, modRec] : moduleByPath) {
                    (void)path;
                    if (modRec.ownerSceneId != rootSceneId) {
                        continue;
                    }
                    const auto modInfo = queryNodeInfo(
                        session, actionSys, rootSceneId, modRec.modEntityId);
                    rootNodesBySimId[modInfo.simId] = modInfo;
                }

                connectVisibleSceneEdgesViaActions(
                    session, actionSys, rootSceneId, rootNodesBySimId);

                (void)actionSys.executeAction(
                    "scene.auto_layout",
                    Act::ActionExecCtx::forSceneId(session, rootSceneId));

                if (const auto openRes = actionSys.executeAction(
                        "scene.open_scene",
                        Act::ActionExecCtx::forProject(session),
                        ActPayloads::OpenScenePayload{.sceneId = rootSceneId});
                    !openRes.ok) {
                    BESS_WARN("[VerilogImport] Failed to activate root scene: "
                              "{}",
                              openRes.message);
                }

                return Act::ActionResult::success();
            });
        if (!importRes.ok) {
            throw std::runtime_error("Verilog scene import failed: " +
                                     importRes.message);
        }
    }
} // namespace Bess::Pages
