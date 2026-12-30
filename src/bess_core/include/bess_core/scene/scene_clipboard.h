#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/scene_base.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "glm.hpp"
#include "sim_driver/sim_driver.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas {
    // In-memory clipboard for Scene copy/cut/paste/duplicate.
    // Stores raw component bytes plus cloned CompDefs, input states, and
    // recursive inner-scene snapshots for Module entities.
    class BESS_API SceneClipboard {
      public:
        SceneClipboard() = default;
        ~SceneClipboard();

        static SceneClipboard &instance();
        static bool isAlive() noexcept;

        void clear();
        [[nodiscard]] bool empty() const noexcept;
        [[nodiscard]] size_t entityCount() const noexcept;

        // Snapshots the current selection. Leaves the existing clipboard intact
        // and returns 0 if nothing copyable is selected.
        size_t copySelection(ProjectSession &session,
                             const ISceneState &sceneState);

        // Inserts the snapshot into `sceneState` inside a single ProjectTx
        // transaction with fresh entity/sim UUIDs, and returns the pasted
        // roots.
        std::vector<UUID>
        paste(ProjectSession &session,
              const UUID &sceneId,
              ISceneState &sceneState,
              std::optional<glm::vec2> targetPos = std::nullopt);

      private:
        size_t copyIds(ProjectSession &session,
                       const ISceneState &sceneState,
                       const OrderedSet<UUID> &copiedIds);

        size_t copyEntireScene(ProjectSession &session,
                               const ISceneState &sceneState);

        std::vector<UUID> pasteInternal(ProjectSession &session,
                                        const UUID &sceneId,
                                        ISceneState &sceneState,
                                        bool applyOffset,
                                        std::optional<glm::vec2> targetPos,
                                        bool selectPasted,
                                        const UUID &boundaryOwnerSceneOverride,
                                        const UUID &boundaryOwnerModuleOverride,
                                        HashMap<UUID, UUID> *outEntityIdMap);

        struct ComponentBlob {
            uint32_t typeId = 0;
            Utils::Buffer bytes;
        };

        struct CopiedEntity {
            UUID origId = UUID::null;
            bool isRoot = true;
            std::vector<ComponentBlob> components;
            UUID origSimId = UUID::null;
            std::shared_ptr<::Bess::SimEngine::Drivers::CompDef> compDef;
            std::vector<std::pair<int, ::Bess::SimEngine::PortState>>
                inputPortStates;
            std::vector<std::pair<int, ::Bess::SimEngine::PortState>>
                nodeInputPortStates;
            std::unique_ptr<SceneClipboard> innerModuleClip;
            UUID origModuleInputEntityId = UUID::null;
            UUID origModuleOutputEntityId = UUID::null;
        };

        struct CopiedSimEdge {
            UUID origSrcSimId = UUID::null;
            int srcIdx = -1;
            ::Bess::SimEngine::SignalKind srcKind =
                ::Bess::SimEngine::SignalKind::digital;
            UUID origDstSimId = UUID::null;
            int dstIdx = -1;
            ::Bess::SimEngine::SignalKind dstKind =
                ::Bess::SimEngine::SignalKind::digital;

            bool operator==(const CopiedSimEdge &other) const = default;
        };

        explicit SceneClipboard(bool isSingleton);

        std::vector<CopiedEntity> m_entities;
        std::vector<CopiedSimEdge> m_simEdges;
        glm::vec2 m_anchorCenter{0.f, 0.f};
        uint32_t m_pasteCount = 0;
        bool m_isSingleton = false;
    };
} // namespace Bess::Core::Canvas
