#pragma once

#include "common/bess_api.h"

#include <cstddef>
#include <string>

namespace Bess::SimEngine {
    class SimulationEngine;
} // namespace Bess::SimEngine

namespace Bess::UI::Proj {
    struct Res {
        bool ok = false;
        std::string msg;

        explicit operator bool() const noexcept {
            return ok;
        }
    };

    struct LayoutRes {
        bool applied = false;
        std::size_t count = 0;
    };

    BESS_API SimEngine::SimulationEngine &sim();
    BESS_API Res newProj();
    BESS_API LayoutRes layout();
} // namespace Bess::UI::Proj
