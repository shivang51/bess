#include "bess_core/animator/animator.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "entt/entity/entity.hpp"
#include "entt/entity/fwd.hpp"
#include "entt/fwd.hpp"
#include "sim_driver/sim_driver.h"

namespace Bess::Canvas::EnttComp {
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
        SimEngine::PortDirection dir;
        SimEngine::SignalKind kind;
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

        std::shared_ptr<SimEngine::Drivers::CompDef> def = nullptr;
    };

    struct EntityHovered {
        bool justlikethis = true;
    };

    struct ParentHovered {
        // Child due to which parent got hovered
        entt::entity childEnt = entt::null;
    };

    struct Animations {
        HashMap<std::string, std::shared_ptr<Bess::Core::AnimationBase>> anims;

        // Plays the specified animation and stops all other animations in the
        // map.
        // If animation is not found, it will stop all other animations.
        void playAndStopOthers(const std::string &animName) {
            for (auto &[_, anim] : anims) {
                anim->stop();
            }

            const auto it = anims.find(animName);
            if (it != anims.end()) {
                it->second->play(true);
            }
        }

        bool hasAnimation(const std::string &animName) const {
            return anims.contains(animName);
        }
    };
}; // namespace Bess::Canvas::EnttComp
