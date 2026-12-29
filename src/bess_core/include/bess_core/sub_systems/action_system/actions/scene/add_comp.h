#pragma once
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "sim_driver/sim_driver.h"

namespace Bess::Core::ActionSystem::Actions {
    struct BESS_API AddCompAction : public ActionDesc {
      public:
        constexpr static const char *Name = "scene.add_comp";
        AddCompAction();

        struct BESS_API UserData {
            glm::vec3 pos{};
            std::shared_ptr<::Bess::SimEngine::Drivers::CompDef> compDef =
                nullptr;
            UUID existingSimId = UUID::null;
            std::string nameOverride;
        };
    };
} // namespace Bess::Core::ActionSystem::Actions
