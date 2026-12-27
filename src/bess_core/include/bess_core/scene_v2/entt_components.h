#pragma once

#include "bess_core/animator/animator.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "entt/entity/entity.hpp"
#include "entt/entt.hpp"
#include "entt/fwd.hpp"
#include "sim_driver/sim_driver.h"
#include <typeindex>

namespace Bess::SimEngine::Drivers {
    class CompDef;
}

namespace Bess::Core::Canvas::ECS::Comps {
    using namespace ::Bess::SimEngine;
    using ::Bess::SimEngine::Drivers::CompDef;

    namespace _ {
        typedef std::function<bool(entt::registry &, entt::entity)>
            TRemoveCompFn;

        typedef std::function<void *(entt::registry &, entt::entity)>
            TAddCompFn;

        typedef std::function<void(Utils::Buffer &, void *)> TReadBytesFn;

        typedef std::function<void(Utils::Buffer &, void *)> TWriteBytesFn;

        BESS_API uint32_t getOrCreateTypeId(std::type_index typeIndex,
                                            TRemoveCompFn removeFn,
                                            TAddCompFn addFn,
                                            TReadBytesFn readFn,
                                            TWriteBytesFn writeFn);
    } // namespace _

    template <typename TComp> BESS_API uint32_t getId() {
        // Remove const and ref qualifier so
        // const TComp& and TComp& will have the same id
        // i.e. of TComp
        using CleanT = std::remove_cvref_t<TComp>;

        _::TRemoveCompFn removeFn = [](entt::registry &reg,
                                       entt::entity ent) -> bool {
            if (reg.all_of<CleanT>(ent)) {
                reg.remove<CleanT>(ent);
                return true;
            }
            return false;
        };

        _::TAddCompFn addFn = [](entt::registry &reg,
                                 entt::entity ent) -> void * {
            reg.emplace<CleanT>(ent);
            return reg.try_get<CleanT>(ent);
        };

        _::TReadBytesFn readFn = [](Utils::Buffer &buf, void *valPtr) {
            CleanT *comp = static_cast<CleanT *>(valPtr);
            using ::Bess::Core::Utils::readBytes;
            readBytes(buf, *comp);
        };

        _::TWriteBytesFn writeFn = [](Utils::Buffer &buf, void *valPtr) {
            CleanT *comp = static_cast<CleanT *>(valPtr);
            using ::Bess::Core::Utils::writeBytes;
            writeBytes(buf, *comp);
        };

        static const uint32_t id = _::getOrCreateTypeId(
            std::type_index(typeid(CleanT)), removeFn, addFn, readFn, writeFn);
        return id;
    }

    BESS_API bool
    removeCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent);

    BESS_API void *
    addCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent);

    /// Reads the bytes of the component identified by the type id from the
    /// buffer into the provided value pointer.
    BESS_API void
    readBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr);

    /// Writes the bytes of the component identified by the type id to the
    /// buffer.
    BESS_API void
    writeBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr);

    struct Id {
        UUID id;
    };

    struct Transform {
        glm::vec2 scale;
        glm::vec3 position;
        float rotation = 0.f;
    };

    struct Label {
        std::string text;
    };

    struct Visibility {
        bool isVisible = true;
    };

    struct Parent {
        UUID parentId = UUID::null;
        entt::entity entId = entt::null;
    };

    struct Children {
        OrderedSet<UUID> children;
    };

    struct Port {
        PortDirection dir;
        SignalKind kind;
        UUID simId = UUID::null;
        int idx = -1;
    };

    // Runtime-only snapshot updated once per frame by SimSyncSystem so draw()
    // reads live signal state with zero simulation locks.
    struct PortStateCache {
        PortState state = {};
        uint64_t revision = 0;
    };

    struct NodePins {
        std::vector<UUID> inputPins;
        std::vector<UUID> outputPins;
    };

    struct ImageNode {
        UUID assetId = UUID::null;
    };

    struct SimEngineHandle {
        UUID simId = UUID::null; // ID of the component in the simulation engine
        UUID netId = UUID::null;

        std::shared_ptr<Drivers::CompDef> def = nullptr;
    };

    struct EntityHovered {
        UUID sceneId = UUID::null;
    };

    struct ParentHovered {
        // Child due to which parent got hovered
        entt::entity childEnt = entt::null;
    };

    struct Animations {
        typedef std::vector<std::shared_ptr<Bess::Core::AnimationBase>>
            TAnimClips;

        // Map of <sceneId, map<animationName, clips>>
        HashMap<UUID, HashMap<std::string, TAnimClips>> animations;

        // Plays the specified clips for a scene and stops all other animations
        // in that scene in the map. If animation is not found, it will stop all
        // other animations.
        void playAndStopOthers(const UUID &sceneId,
                               const std::string &animName) {
            if (!animations.contains(sceneId)) {
                return;
            }

            const auto &anims = animations.at(sceneId);
            for (const auto &[name, clips] : anims) {
                for (const auto &clip : clips) {
                    clip->stop();
                }
            }

            const auto it = anims.find(animName);
            if (it != anims.end()) {
                for (const auto &clip : it->second) {
                    clip->play(true);
                }
            }
        }
    };

    struct Selected {
        bool justlikethat = false;
    };

    // Use this if we wish the component to receive mouse events.
    struct MouseEvents {
        bool (*onMouseMove)(const glm::vec2 &pos,
                            const glm::vec2 &delta,
                            const PickingId &info) = nullptr;

        bool (*onMouseWheel)(const glm::vec2 &pos,
                             const glm::vec2 &offset,
                             const PickingId &info) = nullptr;

        bool (*onMouseButton)(const glm::vec2 &pos,
                              MouseButton button,
                              MouseButtonAction action,
                              const PickingId &info) = nullptr;
    };

    struct Dragable {
        bool justlikethat = false;
    };
}; // namespace Bess::Core::Canvas::ECS::Comps

namespace Bess::Core::Canvas::ECS::Comps {

    REFLECT_BYTES(Id, id)

    REFLECT_BYTES(Transform, scale, position, rotation)

    REFLECT_BYTES(Label, text)

    REFLECT_BYTES(Visibility, isVisible)

    REFLECT_BYTES(Parent, parentId)

    REFLECT_BYTES(Children, children)

    REFLECT_BYTES(Port, dir, kind, simId, idx)

    REFLECT_BYTES_EMPTY(PortStateCache)

    REFLECT_BYTES(NodePins, inputPins, outputPins)

    REFLECT_BYTES(ImageNode, assetId)

    REFLECT_BYTES(SimEngineHandle, simId, netId)

    REFLECT_BYTES(EntityHovered, sceneId)

    REFLECT_BYTES_EMPTY(ParentHovered)

    REFLECT_BYTES_EMPTY(Animations)

    REFLECT_BYTES(Selected, justlikethat)

    REFLECT_BYTES_EMPTY(MouseEvents)

    REFLECT_BYTES(Dragable, justlikethat)

} // namespace Bess::Core::Canvas::ECS::Comps
