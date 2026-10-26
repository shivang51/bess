#pragma once
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "simulation_engine.h"

namespace Bess::Core::ActionSystem::Actions {
    struct BESS_API AddCompAction : public ActionDesc {
      public:
        constexpr static const char *Name = "scene.add_comp";
        AddCompAction();

        struct BESS_API UserData {
            glm::vec3 pos;
            std::shared_ptr<SimEngine::ComponentDefinition> compDef;
        };
    };
} // namespace Bess::Core::ActionSystem::Actions
