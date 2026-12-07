#include "bess_core/scene_v2/scene_base.h"
#include "common/bess_assert.h"
#include "common/logger.h"
#include <algorithm>
#include <format>
#include <memory>
#include <queue>
#include <ranges>

namespace Bess::Core::Canvas {
    void ISceneState::init() {
    }

    void ISceneState::destroy() {
    }

    void ISceneState::clear() {
    }

    void ISceneBase::preInit() {
    }

    void ISceneBase::postInit() {
        BESS_ASSERT(m_sceneState != nullptr, "Scene state is not set");
    }

    void ISceneBase::preDestroy() {
    }

    void ISceneBase::postDestroy() {
    }

    void ISceneBase::clear() {
    }
} // namespace Bess::Core::Canvas
