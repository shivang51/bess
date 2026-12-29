#include "bess_core/scene_v2/scene_binary_serializer.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/entt_components.h"
#include "common/logger.h"
#include "simulation_engine.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::SceneBinarySerializer {
    namespace {
        template <typename TSet>
        void pruneMissingUuids(const ISceneState &state, TSet &uuids) {
            std::vector<UUID> stale;
            for (const UUID &id : uuids) {
                if (state.findEntity(id) == entt::null) {
                    stale.push_back(id);
                }
            }
            for (const UUID &id : stale) {
                uuids.erase(id);
            }
        }

        void hydrateDecodedScene(ISceneState &state,
                                 entt::registry &reg,
                                 ::Bess::SimEngine::SimulationEngine *sim) {
            // Rebuild cached entity handles from persisted parent UUIDs.
            reg.view<ECS::Comps::Parent>().each(
                [&](entt::entity, ECS::Comps::Parent &parent) {
                    parent.entId = state.findEntity(parent.parentId);
                });

            // Rebind CompDef pointers to the loaded SimulationEngine instances.
            if (sim) {
                reg.view<ECS::Comps::SimEngineHandle>().each(
                    [&](entt::entity, ECS::Comps::SimEngineHandle &handle) {
                        if (handle.simId != UUID::null) {
                            handle.def =
                                sim->getComponentDefinition(handle.simId);
                        }
                    });
            }

            // Recreate runtime-only caches and strip any dangling UUID refs.
            reg.view<ECS::Comps::Connection>().each(
                [&](entt::entity ent, ECS::Comps::Connection &conn) {
                    auto &cache =
                        reg.get_or_emplace<ECS::Comps::ConnectionRouteCache>(
                            ent);
                    cache.valid = false;
                    pruneMissingUuids(state, conn.joints);
                });

            reg.view<ECS::Comps::Port>().each(
                [&](entt::entity ent, const ECS::Comps::Port &port) {
                    if (!port.isResizeTrigger) {
                        (void)reg.get_or_emplace<ECS::Comps::PortStateCache>(
                            ent);
                    }
                });

            reg.view<ECS::Comps::PortProbe>().each(
                [&](entt::entity ent, ECS::Comps::PortProbe &probe) {
                    (void)reg.get_or_emplace<ECS::Comps::PortProbeHistory>(ent);
                    if (probe.probedPortId != UUID::null &&
                        state.findEntity(probe.probedPortId) == entt::null) {
                        probe.probedPortId = UUID::null;
                    }
                });

            reg.view<ECS::Comps::MonitorNode>().each(
                [&](entt::entity ent, ECS::Comps::MonitorNode &mon) {
                    (void)reg.get_or_emplace<ECS::Comps::MonitorTraceCache>(
                        ent);
                    pruneMissingUuids(state, mon.probedPortIds);
                    pruneMissingUuids(state, mon.hiddenPortIds);
                });

            reg.view<ECS::Comps::Children>().each(
                [&](entt::entity, ECS::Comps::Children &children) {
                    pruneMissingUuids(state, children.children);
                });

            reg.view<ECS::Comps::PortConnections>().each(
                [&](entt::entity, ECS::Comps::PortConnections &pc) {
                    pruneMissingUuids(state, pc.connections);
                });

            reg.view<ECS::Comps::ConnectionJoint>().each(
                [&](entt::entity, ECS::Comps::ConnectionJoint &joint) {
                    pruneMissingUuids(state, joint.branchConnections);
                });

            reg.view<ECS::Comps::GroupNode>().each(
                [&](entt::entity, ECS::Comps::GroupNode &group) {
                    pruneMissingUuids(state, group.memberIds);
                });
        }
    } // namespace

    void encodeScene(const ISceneBase &scene, Utils::Buffer &out) {
        ECS::Comps::registerBuiltinComponents();

        const uint64_t rawSceneId = static_cast<uint64_t>(scene.getSceneId());
        const uint64_t rawParentSceneId =
            static_cast<uint64_t>(scene.getParentSceneId());
        const uint64_t rawModuleEntityId =
            static_cast<uint64_t>(scene.getModuleEntityId());
        const std::string sceneType = "components";
        Utils::writeBytes(out, rawSceneId);
        Utils::writeBytes(out, sceneType);
        Utils::writeBytes(out, rawParentSceneId);
        Utils::writeBytes(out, rawModuleEntityId);

        const auto sceneState = scene.getSceneState();
        if (!sceneState) {
            const uint32_t zero = 0;
            Utils::writeBytes(out, zero);
            return;
        }

        auto &reg = sceneState->getRegistry();
        std::vector<std::pair<uint64_t, entt::entity>> orderedEntities;
        reg.view<ECS::Comps::Id>().each(
            [&](entt::entity ent, const ECS::Comps::Id &idComp) {
                if (idComp.id != UUID::null) {
                    orderedEntities.emplace_back(
                        static_cast<uint64_t>(idComp.id), ent);
                }
            });
        // Sort by UUID so repeated saves produce identical bytes.
        std::ranges::sort(orderedEntities, [](const auto &a, const auto &b) {
            return a.first < b.first;
        });

        const uint32_t entityCount =
            static_cast<uint32_t>(orderedEntities.size());
        Utils::writeBytes(out, entityCount);

        const auto &metas = ECS::Comps::getAllComponentMetas();
        const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();
        Utils::Buffer compBuf;
        std::vector<const ECS::Comps::ComponentMeta *> presentMetas;
        presentMetas.reserve(metas.size());

        for (const auto &[rawEntId, ent] : orderedEntities) {
            presentMetas.clear();
            const ECS::Comps::ComponentMeta *idMeta = nullptr;
            for (const auto &meta : metas) {
                if (!meta.serializable || !meta.persistToDisk || !meta.hasFn ||
                    !meta.writeBytesFn || !meta.hasFn(reg, ent)) {
                    continue;
                }
                if (meta.id == idTid) {
                    idMeta = &meta;
                } else {
                    presentMetas.push_back(&meta);
                }
            }
            if (idMeta) {
                presentMetas.insert(presentMetas.begin(), idMeta);
            }

            Utils::writeBytes(out, rawEntId);
            const uint16_t compCount =
                static_cast<uint16_t>(presentMetas.size());
            Utils::writeBytes(out, compCount);

            for (const auto *meta : presentMetas) {
                compBuf.clear();
                void *compPtr = meta->getFn(reg, ent);
                meta->writeBytesFn(compBuf, compPtr);

                Utils::writeBytes(out, meta->name);
                Utils::writeBytes(out, meta->schemaVersion);
                const uint32_t byteLen = static_cast<uint32_t>(compBuf.size());
                Utils::writeBytes(out, byteLen);
                if (byteLen > 0) {
                    out.write(compBuf.bytes(), byteLen);
                }
            }
        }
    }

    Status decodeScene(Utils::Buffer &in,
                       ISceneBase &scene,
                       ::Bess::SimEngine::SimulationEngine *sim) {
        ECS::Comps::registerBuiltinComponents();

        try {
            uint64_t rawSceneId = 0;
            std::string sceneType;
            uint64_t rawParentSceneId = 0;
            uint64_t rawModuleEntityId = 0;
            uint32_t entityCount = 0;
            Utils::readBytes(in, rawSceneId);
            Utils::readBytes(in, sceneType);
            Utils::readBytes(in, rawParentSceneId);
            Utils::readBytes(in, rawModuleEntityId);
            Utils::readBytes(in, entityCount);

            if (entityCount > in.remaining()) {
                return Status::fail(
                    Err::parse,
                    "Scene binary stream contains an invalid entity count");
            }

            if (!scene.getSceneState()) {
                auto state = std::make_shared<ISceneState>();
                state->init();
                scene.setSceneState(std::move(state));
            }
            scene.clear();
            if (rawSceneId != 0) {
                scene.setSceneId(UUID(rawSceneId));
            }
            scene.setParentSceneId(
                rawParentSceneId != 0 ? UUID(rawParentSceneId) : UUID::null);
            scene.setModuleEntityId(
                rawModuleEntityId != 0 ? UUID(rawModuleEntityId) : UUID::null);

            auto &state = *scene.getSceneState();
            auto &reg = state.getRegistry();
            const uint32_t idTid = ECS::Comps::getId<ECS::Comps::Id>();
            Utils::Buffer sliceBuf;

            for (uint32_t i = 0; i < entityCount; ++i) {
                uint64_t rawEntId = 0;
                uint16_t compCount = 0;
                Utils::readBytes(in, rawEntId);
                Utils::readBytes(in, compCount);

                if (compCount > in.remaining()) {
                    return Status::fail(
                        Err::parse,
                        "Scene binary stream contains an invalid component "
                        "count");
                }

                const entt::entity ent = reg.create();
                for (uint16_t c = 0; c < compCount; ++c) {
                    std::string compName;
                    uint16_t compVer = 0;
                    uint32_t byteLen = 0;
                    Utils::readBytes(in, compName);
                    Utils::readBytes(in, compVer);
                    Utils::readBytes(in, byteLen);

                    if (!in.canRead(byteLen)) {
                        return Status::fail(
                            Err::parse,
                            std::format(
                                "Truncated payload for component '{}'",
                                compName));
                    }

                    const auto *meta = ECS::Comps::getMetaByName(compName);
                    if (!meta || !meta->addFn) {
                        BESS_WARN(
                            "SceneBinarySerializer: skipping unknown component "
                            "'{}' (v{}, {} bytes)",
                            compName,
                            compVer,
                            byteLen);
                        in.skip(byteLen);
                        continue;
                    }

                    sliceBuf.assign(in.bytes() + in.readPos(), byteLen);
                    in.skip(byteLen);

                    void *valPtr = ECS::Comps::addCompByTId(meta->id, reg, ent);
                    if (!valPtr) {
                        return Status::fail(
                            Err::apply,
                            std::format("Failed to allocate component '{}'",
                                        compName));
                    }

                    if (!ECS::Comps::readBytesVersionedByTId(
                            meta->id, sliceBuf, compVer, valPtr)) {
                        return Status::fail(
                            Err::schema,
                            std::format("Unsupported schema version {} for "
                                        "component '{}'",
                                        compVer,
                                        compName));
                    }

                    if (sliceBuf.remaining() != 0) {
                        return Status::fail(
                            Err::parse,
                            std::format("Component '{}' payload size mismatch "
                                        "({} trailing bytes)",
                                        compName,
                                        sliceBuf.remaining()));
                    }

                    if (meta->id == idTid) {
                        auto &idComp = reg.get<ECS::Comps::Id>(ent);
                        if (idComp.id == UUID::null && rawEntId != 0) {
                            idComp.id = UUID(rawEntId);
                        }
                        if (idComp.id != UUID::null) {
                            state.reindexEntity(ent);
                        }
                    }
                }

                const auto *idComp = reg.try_get<ECS::Comps::Id>(ent);
                if (!idComp || idComp->id == UUID::null) {
                    if (rawEntId != 0) {
                        reg.emplace_or_replace<ECS::Comps::Id>(ent,
                                                               UUID(rawEntId));
                        state.reindexEntity(ent);
                    } else {
                        reg.destroy(ent);
                    }
                }
            }

            hydrateDecodedScene(state, reg, sim);
            return Status::ok();
        } catch (const std::exception &ex) {
            return Status::fail(
                Err::parse,
                std::string("Failed to decode Scene V2 binary stream: ") +
                    ex.what());
        }
    }

    void encodeSceneCollection(const Core::SceneDriverV2 &driver,
                               Utils::Buffer &out) {
        const uint64_t rootId = static_cast<uint64_t>(driver.getRootSceneId());
        const uint64_t activeId =
            static_cast<uint64_t>(driver.getActiveSceneId());

        std::vector<std::shared_ptr<ISceneBase>> validScenes;
        for (const auto &scene : driver.getScenes()) {
            if (scene) {
                validScenes.push_back(scene);
            }
        }

        Utils::writeBytes(out, rootId);
        Utils::writeBytes(out, activeId);
        const uint32_t count = static_cast<uint32_t>(validScenes.size());
        Utils::writeBytes(out, count);

        for (const auto &scene : validScenes) {
            encodeScene(*scene, out);
        }
    }

    Status decodeSceneCollection(Utils::Buffer &in,
                                 Core::SceneDriverV2 &driver,
                                 ::Bess::SimEngine::SimulationEngine *sim) {
        try {
            uint64_t rawRootId = 0;
            uint64_t rawActiveId = 0;
            uint32_t count = 0;
            Utils::readBytes(in, rawRootId);
            Utils::readBytes(in, rawActiveId);
            Utils::readBytes(in, count);

            if (count > in.remaining() && count > 0) {
                return Status::fail(
                    Err::parse,
                    "Scene collection stream contains an invalid scene count");
            }

            std::vector<std::shared_ptr<ISceneBase>> decodedScenes;
            decodedScenes.reserve(count);

            for (uint32_t i = 0; i < count; ++i) {
                auto scene = std::make_shared<ComponentsScene>();
                scene->init();
                const auto status = decodeScene(in, *scene, sim);
                if (!status) {
                    scene->destroy();
                    for (const auto &prev : decodedScenes) {
                        prev->destroy();
                    }
                    return status;
                }
                decodedScenes.push_back(std::move(scene));
            }

            driver.clearScenes();
            for (const auto &scene : decodedScenes) {
                driver.registerScene(scene);
            }

            if (decodedScenes.empty()) {
                auto fallback = std::make_shared<ComponentsScene>();
                fallback->init();
                driver.registerScene(fallback);
                driver.setRootSceneId(fallback->getSceneId());
                driver.setActiveSceneId(fallback->getSceneId());
                return Status::ok();
            }

            UUID rootId = rawRootId != 0 ? UUID(rawRootId) : UUID::null;
            if (rootId == UUID::null || !driver.getSceneWithId(rootId)) {
                rootId = decodedScenes.front()->getSceneId();
            }
            driver.setRootSceneId(rootId);

            UUID activeId = rawActiveId != 0 ? UUID(rawActiveId) : UUID::null;
            if (activeId == UUID::null || !driver.getSceneWithId(activeId)) {
                activeId = rootId;
            }
            driver.setActiveSceneId(activeId);

            return Status::ok();
        } catch (const std::exception &ex) {
            return Status::fail(
                Err::parse,
                std::string("Failed to decode Scene V2 collection: ") +
                    ex.what());
        }
    }
} // namespace Bess::Core::Canvas::SceneBinarySerializer
