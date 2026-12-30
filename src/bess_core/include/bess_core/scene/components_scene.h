#pragma once

#include "bess_core/renderer/renderer_types.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/entt_systems.h"
#include "bess_core/scene/scene_ui_system.h"
#include "common/bess_api.h"

#include "bess_core/scene/scene_base.h"
#include "common/types.h"
#include <memory>

namespace Bess::Core::Canvas {
    namespace SceneRenderUtils {
        class TextMetricCache;
    }

    class BESS_API ComponentsScene : public ISceneBase {
      public:
        static constexpr float kNodeZBase = 0.0f;
        static constexpr float kEntityZStride = 0.10f;

        ComponentsScene();
        ~ComponentsScene() override;

        void init() override;
        void destroy() override;
        void update(TimeMs ts) override;
        void draw(View2D &view) override;
        void clear() override;
        void invalidateExtensionCaches() override;

        void updateDrawOrder(bool allowSelectionBoost = true);
        float getEntityDrawZ(entt::entity entity) const;

        SceneUISystem *getUISystem() override {
            return &m_uiSystem;
        }

      private:
        void drawReg(entt::registry &reg, View2D &view);

        void drawConnections(entt::registry &reg, View2D &view);

        void drawJoints(entt::registry &reg, View2D &view);

        void drawConnectionPreview(View2D &view);

        void drawEntity(entt::registry &reg,
                        entt::entity entity,
                        const ECS::Comps::Transform &transform,
                        View2D &view,
                        const glm::vec3 &parentPos = glm::vec3(0.f, 0.f, 0.f),
                        float baseZ = 0.f);

        void paintNodeBg(PickingId pickingId,
                         const glm::vec3 &pos,
                         const glm::vec2 &size,
                         View2D &view,
                         bool isSelected,
                         const Renderer::Color &headerColor);

        void paintSlot(PickingId pickingId,
                       const std::string &slotName,
                       const glm::vec3 &pos,
                       const Renderer::Color &color,
                       bool isLeftSlot,
                       bool isConnected,
                       View2D &view);

        void paintResizeSlot(PickingId pickingId,
                             const glm::vec3 &pos,
                             bool isHovered,
                             View2D &view);

        void initNodeShader(
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer);

        void initGridShader(
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer);

        void loadShaders(
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer);

      private:
        ECS::Systems::SimSyncSystem m_simSyncSystem;
        SceneUISystem m_uiSystem;
        HashMap<UUID, uint64_t> m_drawOrder;
        OrderedSet<UUID> m_prevSelected;
        uint64_t m_nextDrawOrder = 1;
        HashMap<entt::entity, float> m_entityBaseZ;
        std::vector<std::pair<entt::entity, float>> m_orderedRoots;
        float m_groupSliceStride = 0.05f;
        float m_imageSliceStride = 0.05f;
        float m_topEntityZ = 0.f;
        uint64_t m_lastDrawOrderFp = 0;
        size_t m_lastDrawOrderCount = 0;
        bool m_hasDrawOrderCache = false;
        std::unique_ptr<SceneRenderUtils::TextMetricCache> m_textCache;
        static uint32_t s_nodeShader;
        static uint32_t s_gridShader;
        bool m_loadShaders =
            true; // If false @loadShaders function will not load any shaders
    };
} // namespace Bess::Core::Canvas
