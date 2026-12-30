#pragma once

#include "bess_core/project_session/status.h"
#include "bess_core/scene/scene_base.h"
#include "bess_core/scene/scene_driver.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_api.h"

namespace Bess::SimEngine {
    class SimulationEngine;
}

namespace Bess::Core::Canvas::SceneBinarySerializer {
    // Writes a Scene registry as a binary stream where every persisted
    // component is framed with its registered name, schema version, and size.
    BESS_API void encodeScene(const ISceneBase &scene, Utils::Buffer &out);

    // Restores a Scene registry from a binary stream. Unknown components
    // (for example, from an unloaded plugin) are skipped, version mismatches go
    // through registered migrators, and runtime caches/handles are rebuilt.
    BESS_API Status
    decodeScene(Utils::Buffer &in,
                ISceneBase &scene,
                ::Bess::SimEngine::SimulationEngine *sim = nullptr);

    // Serializes all scenes registered in `driver` plus root/active scene IDs.
    BESS_API void encodeSceneCollection(const Core::SceneDriver &driver,
                                        Utils::Buffer &out);

    // Replaces all scenes in `driver` with the decoded Scene collection.
    BESS_API Status
    decodeSceneCollection(Utils::Buffer &in,
                          Core::SceneDriver &driver,
                          ::Bess::SimEngine::SimulationEngine *sim = nullptr);
} // namespace Bess::Core::Canvas::SceneBinarySerializer
