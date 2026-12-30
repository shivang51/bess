#pragma once

#include "bess_core/renderer/renderer_types.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/entt_systems.h"
#include "bess_core/scene/scene_base.h"
#include "common/bess_api.h"
#include "common/types.h"

#include <utility>
#include <vector>

namespace Bess::Core::Canvas {
    // Alternate ISceneBase view that renders a shared ISceneState in IEEE
    // schematic style (gate symbols, pin leads, solder-dot junctions, signal
    // highlighting) without duplicating ECS state.
    class BESS_API SchematicScene : public ISceneBase {
      public:
        static constexpr float kNodeZBase = 0.0f;
        static constexpr float kEntityZStride = 0.10f;
        static constexpr float kPinLeadLength = 20.f;

        struct BESS_API BodyRect {
            glm::vec2 center{0.f};
            glm::vec2 size{0.f};
            float leftEdge = 0.f;
            float rightEdge = 0.f;
        };

        struct BESS_API SchematicPortGeom {
            entt::entity entity = entt::null;
            glm::vec2 anchorPos{0.f};
            glm::vec2 tipPos{0.f};
            bool isInput = true;
        };

        struct BESS_API SchematicNodeLayout {
            BodyRect body{};
            std::vector<SchematicPortGeom> ports;
        };

        static BodyRect computeBodyRect(const glm::vec2 &center,
                                        const glm::vec2 &scale,
                                        bool hasInputs,
                                        bool hasOutputs);

        static SchematicNodeLayout computeNodeLayout(const ISceneState &state,
                                                     const entt::registry &reg,
                                                     entt::entity entity);

        static bool getPortSchematicPos(const ISceneState &state,
                                        const entt::registry &reg,
                                        entt::entity portEnt,
                                        glm::vec2 &outTipPos,
                                        glm::vec2 *outParentCenter = nullptr,
                                        glm::vec2 *outParentSize = nullptr);

        static bool computeConnectionRoute(const ISceneState &state,
                                           const entt::registry &reg,
                                           entt::entity connEnt,
                                           std::vector<glm::vec2> &outPoints,
                                           int depth = 0);

        static glm::vec2 getJointSchematicPos(const ISceneState &state,
                                              const entt::registry &reg,
                                              entt::entity jointEnt,
                                              int depth = 0);

        void init() override;
        void destroy() override;
        void update(TimeMs ts) override;
        void draw(View2D &view) override;
        void clear() override;

        void updateDrawOrder(bool allowSelectionBoost = true);
        float getEntityDrawZ(entt::entity entity) const;

      private:
        void drawReg(entt::registry &reg, View2D &view);
        void drawConnections(entt::registry &reg, View2D &view);
        void drawJoints(entt::registry &reg, View2D &view);
        void drawConnectionPreview(View2D &view);
        void drawSimNode(entt::registry &reg,
                         entt::entity entity,
                         const ECS::Comps::Transform &transform,
                         bool isSelected,
                         float baseZ,
                         View2D &view);

        bool ensureSchematicRoute(entt::registry &reg,
                                  entt::entity connEnt,
                                  int depth = 0);
        glm::vec2 resolveEndpointSchematicPos(entt::registry &reg,
                                              entt::entity endpointEnt,
                                              int depth = 0);

        void initGridShader(
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer);
        void loadShaders(
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer);

      private:
        ECS::Systems::SimSyncSystem m_simSyncSystem;
        HashMap<UUID, uint64_t> m_drawOrder;
        OrderedSet<UUID> m_prevSelected;
        uint64_t m_nextDrawOrder = 1;
        HashMap<entt::entity, float> m_entityBaseZ;
        std::vector<std::pair<entt::entity, float>> m_orderedRoots;
        HashMap<entt::entity, ECS::Comps::ConnectionRouteCache>
            m_schematicWireCaches;
        HashMap<entt::entity, uint64_t> m_schematicWireCheckedFrame;
        uint64_t m_schematicFrameSeq = 0;
        uint64_t m_lastDrawOrderFp = 0;
        size_t m_lastDrawOrderCount = 0;
        bool m_hasDrawOrderCache = false;
        float m_groupSliceStride = 0.05f;
        float m_imageSliceStride = 0.05f;
        float m_topEntityZ = 0.f;
        static uint32_t s_gridShader;
        bool m_loadShaders = true;
    };
} // namespace Bess::Core::Canvas
