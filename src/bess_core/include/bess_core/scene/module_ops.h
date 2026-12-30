#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/scene_base.h"
#include "bess_core/scene/scene_driver.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "glm.hpp"
#include "sim_driver/sim_driver.h"

#include <string>

namespace Bess::SimEngine {
    class SimulationEngine;
}

namespace Bess::Core::Canvas::Modules {
    // Hooks the inner Module Output's state changes into the enclosing module.
    BESS_API void bindModuleCallbacks(Core::SceneDriver &driver,
                                      ::Bess::SimEngine::SimulationEngine &sim,
                                      const UUID &ownerSceneId,
                                      const UUID &moduleEntityId);

    BESS_API void
    unbindModuleCallbacks(::Bess::SimEngine::SimulationEngine &sim,
                          const UUID &moduleEntityId,
                          const UUID &outputSimId);

    BESS_API void rebindAllModules(Core::SceneDriver &driver,
                                   ::Bess::SimEngine::SimulationEngine &sim);

    // Creates an empty module in `parentSceneId` with a paired inner scene.
    BESS_API UUID createEmptyModule(ProjectSession &session,
                                    const UUID &parentSceneId,
                                    const glm::vec3 &pos,
                                    const std::string &name = "New Module");

    // Wraps the current selection into a new module and rewires boundary edges.
    BESS_API UUID
    createModuleFromSelection(ProjectSession &session,
                              const UUID &parentSceneId,
                              const std::string &name = "New Module");

    // Recursively unregisters inner scenes and deletes inner sim components
    // for any Module entities in `toDelete`, recording undoable ops in
    // `txnCtx`.
    BESS_API void teardownModulesForDeletion(ProjectSession &session,
                                             const UUID &sceneId,
                                             const OrderedSet<UUID> &toDelete,
                                             TxnContext &txnCtx);

    // Mirrors port additions/removals/renames on inner Module Input/Output
    // boundaries onto the enclosing Module entity in the same transaction.
    BESS_API bool
    syncOuterModulePortGrow(ProjectSession &session,
                            const UUID &boundarySceneId,
                            entt::entity boundaryEnt,
                            ::Bess::SimEngine::PortDirection boundaryDir,
                            TxnContext *txnCtx);

    BESS_API bool
    syncOuterModulePortShrink(ProjectSession &session,
                              const UUID &boundarySceneId,
                              entt::entity boundaryEnt,
                              ::Bess::SimEngine::PortDirection boundaryDir,
                              TxnContext *txnCtx);

    BESS_API bool isOuterModulePortConnectedOrProbed(
        ProjectSession &session,
        const UUID &boundarySceneId,
        entt::entity boundaryEnt,
        ::Bess::SimEngine::PortDirection boundaryDir);

    BESS_API void syncOuterModulePortLabel(ProjectSession &session,
                                           const UUID &boundarySceneId,
                                           entt::entity boundaryPortEnt,
                                           const std::string &newLabel,
                                           TxnContext *txnCtx);

    // Mirrors a port rename on an outer Module entity onto its paired inner
    // Module Input/Output boundary port in the same transaction.
    BESS_API void syncInnerModulePortLabel(ProjectSession &session,
                                           const UUID &ownerSceneId,
                                           entt::entity modulePortEnt,
                                           const std::string &newLabel,
                                           TxnContext *txnCtx = nullptr);
} // namespace Bess::Core::Canvas::Modules
