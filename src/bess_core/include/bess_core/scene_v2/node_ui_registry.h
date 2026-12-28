#pragma once

#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/scene_state/scene_state.h"
#include "bess_core/scene/scene_ui/ui_scene_component.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/style/bess_theme.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "entt/entt.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Bess::Core::Canvas {
    struct BESS_API NodeUICtx {
        ISceneState *sceneState = nullptr;
        UUID sceneId = UUID::null;
        entt::entity entity = entt::null;
        UUID entityId = UUID::null;
        ::Bess::Canvas::SceneState *uiHostState = nullptr;
        std::shared_ptr<Core::Style::BessTheme> theme = nullptr;
        std::shared_ptr<Core::Renderer::IRenderer2D> renderer = nullptr;
        std::shared_ptr<ActionSystem::ActionSubSystem> actions = nullptr;
        std::shared_ptr<ProjectSession> session = nullptr;
        bool themeChanged = false;
    };

    // Describes how to build, sync, and position a Yoga/BessTheme UI subtree
    // for matching Scene V2 entities. Higher priority overrides built-in UIs
    // so C++ and Python plugins can customize any component cleanly.
    struct BESS_API NodeUIProvider {
        std::string id;
        int priority = 0;
        bool autoFitEntityScale = true;

        std::function<bool(const entt::registry &reg, entt::entity entity)>
            matches;

        std::function<std::shared_ptr<::Bess::Canvas::UI::UISceneComponent>(
            const NodeUICtx &ctx)>
            build;

        std::function<void(const NodeUICtx &ctx,
                           ::Bess::Canvas::UI::UISceneComponent &root,
                           uint64_t simRevision)>
            sync;

        std::function<glm::vec3(
            const NodeUICtx &ctx,
            const ::Bess::Canvas::UI::UISceneComponent &root)>
            computeAnchorPos;

        std::function<float(const NodeUICtx &ctx,
                            const ::Bess::Canvas::UI::UISceneComponent &root)>
            computeMinNodeWidth;
    };

    class BESS_API NodeUIRegistry {
      public:
        static NodeUIRegistry &instance();

        bool registerProvider(NodeUIProvider provider);
        bool unregisterProvider(const std::string &id);

        // Convenience hook for C++ and Python plugins to register custom UI
        // directly by simulation CompDef name.
        bool registerForCompDefName(
            const std::string &compDefName,
            std::function<std::shared_ptr<::Bess::Canvas::UI::UISceneComponent>(
                const NodeUICtx &ctx)> build,
            std::function<void(const NodeUICtx &ctx,
                               ::Bess::Canvas::UI::UISceneComponent &root,
                               uint64_t simRevision)> sync = nullptr,
            int priority = 100,
            bool autoFitEntityScale = true);

        const NodeUIProvider *resolve(const entt::registry &reg,
                                      entt::entity entity) const;

        void registerBuiltinProviders();

        uint64_t version() const noexcept {
            return m_version;
        }

        void clear();

      private:
        NodeUIRegistry() = default;

        std::vector<NodeUIProvider> m_providers;
        uint64_t m_version = 1;
        bool m_builtinsRegistered = false;
    };
} // namespace Bess::Core::Canvas
