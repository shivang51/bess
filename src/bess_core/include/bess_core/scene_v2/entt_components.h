#pragma once

#include "bess_core/animator/animator.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "entt/entity/entity.hpp"
#include "entt/entity/fwd.hpp"
#include "entt/fwd.hpp"
#include "sim_driver/sim_driver.h"

namespace Bess::SimEngine::Drivers {
    class CompDef;
}

namespace Bess::Core::Canvas::ECS::Comps {
    using namespace ::Bess::SimEngine;
    using CompDef = ::Bess::SimEngine::Drivers::CompDef;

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
        OrderedSet<entt::entity> children;
    };

    struct Port {
        PortDirection dir;
        SignalKind kind;
        UUID simId = UUID::null;
        int idx = -1;
    };

    struct NodePins {
        std::vector<entt::entity> inputPins;
        std::vector<entt::entity> outputPins;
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
