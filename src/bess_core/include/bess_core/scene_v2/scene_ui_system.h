#pragma once

#include "bess_core/scene/layers/ui_components_layer.h"
#include "bess_core/scene/scene.h"
#include "bess_core/scene/scene_state/scene_state.h"
#include "bess_core/scene/scene_ui/ui_scene_component.h"
#include "bess_core/scene_v2/node_ui_registry.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/style/bess_theme.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Bess::Core::Canvas {
    struct BESS_API UIInputResult {
        bool consumedPointer = false;
        bool consumedKeyboard = false;
    };

    // Hosts Yoga-laid-out, BessTheme-styled UISceneComponent subtrees for
    // Scene V2 entities and standalone overlays without polluting the ECS
    // picking or serialization namespaces.
    class BESS_API SceneUISystem {
      public:
        static constexpr uint32_t kUIRuntimeIdBase = 0x80000000u;
        static constexpr float kMountedUIOffsetZ = 0.045f;

        SceneUISystem() = default;
        ~SceneUISystem();

        SceneUISystem(const SceneUISystem &) = delete;
        SceneUISystem &operator=(const SceneUISystem &) = delete;

        void init(const std::shared_ptr<ISceneState> &sceneState);
        void destroy();

        void update(TimeMs ts);

        // Mounts, syncs, and (when renderer is available) lays out entity UI
        // trees. Callable headlessly in tests without a GPU renderer.
        void syncEntities(
            ISceneState &sceneState,
            const UUID &sceneId,
            uint64_t simRevision,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer =
                nullptr,
            const HashMap<entt::entity, float> *entityBaseZ = nullptr);

        void drawMounted(ISceneState &sceneState, View2D &view);

        void draw(ISceneState &sceneState,
                  const UUID &sceneId,
                  View2D &view,
                  uint64_t simRevision);

        UIInputResult
        handleInput(const InputSubSystem &inp,
                    const ::Bess::Canvas::ViewportUpdateContext &ctx,
                    const PickingId &pickingId);

        void mountOverlay(
            const std::shared_ptr<::Bess::Canvas::UI::UISceneComponent> &root);
        void unmountOverlay(const UUID &rootId);

        bool isUIPickingId(const PickingId &id) const;
        bool hasFocusedWidget() const;
        void clearFocus();

        ::Bess::Canvas::SceneState &getUIHostState() {
            return m_uiHostState;
        }

        const ::Bess::Canvas::SceneState &getUIHostState() const {
            return m_uiHostState;
        }

      private:
        void onEntityUIDestroy(entt::registry &reg, entt::entity ent);
        std::shared_ptr<Core::Style::BessTheme> resolveTheme();
        void unmountRootWidget(const UUID &rootWidgetId);

      private:
        std::weak_ptr<ISceneState> m_boundSceneState;
        ::Bess::Canvas::SceneState m_uiHostState;
        ::Bess::Canvas::UIComponentsLayer m_uiLayer;
        std::shared_ptr<Core::Style::BessTheme> m_theme;
        std::vector<UUID> m_overlayRootIds;
        uint64_t m_lastRegistryVersion = 0;
        bool m_hooksAttached = false;
        bool m_destroying = false;
    };
} // namespace Bess::Core::Canvas
