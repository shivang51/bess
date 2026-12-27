#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/settings/viewport_theme.h"
#include "common/types.h"
#include "entt/fwd.hpp"
#include "shaders.h"

namespace Bess::Core::Canvas {
    uint32_t ComponentsScene::s_nodeShader = 0;
    uint32_t ComponentsScene::s_gridShader = 0;

    namespace {
#define INP_SLOT_TAG "i_slot"
#define OUT_SLOT_TAG "o_slot"
#define COMP_TAG "comp"

        inline float getYOff(bool reset = false) {
            static float yOff = 0.f;
            if (reset) {
                yOff = 0.f;
            }

            yOff += 20.f;
            return yOff;
        }

        Renderer::Color
        resolvePortColor(const ECS::Comps::PortStateCache *stateCache) {
            if (!stateCache) {
                return ViewportTheme::colors.stateLow;
            }

            const auto &portState = stateCache->state;
            if (portState.signalKind == ::Bess::SimEngine::SignalKind::digital) {
                switch (portState.getLogicState()) {
                case ::Bess::SimEngine::LogicState::high:
                    return ViewportTheme::colors.stateHigh;
                case ::Bess::SimEngine::LogicState::low:
                    return ViewportTheme::colors.stateLow;
                case ::Bess::SimEngine::LogicState::high_z:
                    return ViewportTheme::colors.stateHighZ;
                case ::Bess::SimEngine::LogicState::unknown:
                    return ViewportTheme::colors.stateUnknow;
                }
            }

            if (portState.signalKind == ::Bess::SimEngine::SignalKind::scalar) {
                return portState.scalarValue != 0.0
                           ? ViewportTheme::colors.stateHigh
                           : ViewportTheme::colors.stateLow;
            }

            return ViewportTheme::colors.stateLow;
        }
    } // namespace

    void ComponentsScene::init() {
        static bool isFirstInit = true;

        if (!m_sceneState) {
            m_sceneState = std::make_shared<ISceneState>();
            m_sceneState->init();
        }
        m_simSyncSystem.reset();
    }

    void ComponentsScene::destroy() {
        m_simSyncSystem.reset();
    }

    void ComponentsScene::update(TimeMs ts) {
    }

    void ComponentsScene::draw(View2D &view) {
        loadShaders(view.renderer);

        if (m_sceneState && view.simEngine) {
            m_simSyncSystem.sync(m_sceneState->getRegistry(), *view.simEngine);
        }

        view.beginFrame(ViewportTheme::colors.background);

        drawReg(m_sceneState->getRegistry(), view);
        drawConnections(m_sceneState->getRegistry(), view);
        drawJoints(m_sceneState->getRegistry(), view);
        if (view.viewportCtx && view.viewportCtx->connDrawCtx.isActive) {
            drawConnectionPreview(view);
        }

        view.renderer->drawCustomQuad(
            {.position = {0.f, 0.f},
             .size = view.camera->getSize(),
             .zIndex = -100.f,
             .color = {1.f, 1.f, 1.f, 1.f},
             .id = PickingId::invalid(),
             .renderPass = Core::Renderer::QuadRenderPass::Opaque},
            s_gridShader,
            {ViewportTheme::colors.gridMinorColor,
             ViewportTheme::colors.gridMajorColor,
             ViewportTheme::colors.gridAxisXColor,
             ViewportTheme::colors.gridAxisYColor},
            Core::Renderer::CustomQuadTransformMode::Screen);

        view.renderer->drawFont(
            std::format("{}", view.viewportCtx->inputCtx.pickingId.runtimeId),
            {
                .position = glm::vec3(-100.f, -100.f, 2.f),
                .color = ViewportTheme::colors.text,
            });

        if (view.viewportCtx->isFocused) {
            view.renderer->drawFont(
                std::format("{}", m_uuid),
                {
                    .position = glm::vec3(-100.f, -150.f, 2.f),
                    .color = ViewportTheme::colors.text,
                });
        }

        if (view.viewportCtx->selBoxCtx.draw) {
            const auto &selBoxCtx = view.viewportCtx->selBoxCtx;
            const auto start = view.camera->toWorldPos(selBoxCtx.start);
            const auto end = view.camera->toWorldPos(selBoxCtx.end);

            const glm::vec2 size = end - start;
            const auto pos = start + (size / 2.f);

            Core::Renderer::QuadProps quadProps;
            quadProps.position = pos;
            quadProps.size = glm::abs(size);
            quadProps.color = ViewportTheme::colors.selectionBoxFill;
            quadProps.zIndex = 6.f;
            quadProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            quadProps.borderColor = ViewportTheme::colors.selectionBoxBorder;
            quadProps.thickness = glm::vec4(1.f, 1.f, 1.f, 1.f);
            quadProps.id = PickingId::invalid();
            quadProps.writePicking = false;
            view.renderer->drawQuad(quadProps);
        }

        view.endFrame();
    }

    void ComponentsScene::drawReg(entt::registry &reg, View2D &view) {
        auto regView = reg.view<ECS::Comps::Transform, ECS::Comps::Id>(
            entt::exclude<ECS::Comps::Parent>);

        for (auto entity : regView) {
            const auto &transform = regView.get<ECS::Comps::Transform>(entity);
            drawEntity(reg, entity, transform, view);
        }
    }

    void ComponentsScene::drawConnections(entt::registry &reg, View2D &view) {
        if (!m_sceneState) {
            return;
        }

        auto connView = reg.view<ECS::Comps::Id, ECS::Comps::Connection>();
        for (const auto entity : connView) {
            if (!ConnectionsV2::ensureConnectionRoute(
                    *m_sceneState, reg, entity)) {
                continue;
            }

            const auto &conn = connView.get<ECS::Comps::Connection>(entity);
            const auto &cache =
                reg.get<ECS::Comps::ConnectionRouteCache>(entity);

            const UUID sourcePortId = conn.sourcePortId != UUID::null
                                          ? conn.sourcePortId
                                          : conn.startPortId;
            const entt::entity sourceEnt =
                m_sceneState->findEntity(sourcePortId);
            const entt::entity startEnt =
                m_sceneState->findEntity(conn.startPortId);
            const entt::entity endEnt =
                m_sceneState->findEntity(conn.endPortId);

            const bool isSelected = reg.all_of<ECS::Comps::Selected>(entity);
            const auto *hoveredComp =
                reg.try_get<ECS::Comps::EntityHovered>(entity);
            const bool isHovered = hoveredComp != nullptr;
            const int32_t hoveredSegIdx =
                isHovered ? static_cast<int32_t>(hoveredComp->pickingInfo) : -1;

            Renderer::Color color = ViewportTheme::colors.wire;
            if (isSelected) {
                color = ViewportTheme::colors.selectedWire;
            } else if (conn.useCustomColor) {
                color = Renderer::Color(conn.customColor);
            } else if (sourceEnt != entt::null && reg.valid(sourceEnt)) {
                if (const auto *stateCache =
                        reg.try_get<ECS::Comps::PortStateCache>(sourceEnt)) {
                    color = resolvePortColor(stateCache);
                }
            }

            const float startZ =
                (startEnt != entt::null && reg.valid(startEnt))
                    ? ConnectionsV2::getEndpointWorldPos(
                          *m_sceneState, reg, startEnt)
                          .z
                    : 0.f;
            const float endZ =
                (endEnt != entt::null && reg.valid(endEnt))
                    ? ConnectionsV2::getEndpointWorldPos(
                          *m_sceneState, reg, endEnt)
                          .z
                    : 0.f;
            const float wireBaseZ = std::min(0.f, std::min(startZ, endZ));

            const float thickness = isSelected ? 3.2f : 2.4f;
            // Always render connections below components (0.0f) and ports
            // (+0.50f), and above the grid (-100.0f) and ghost preview (-0.60f).
            const float zIndex =
                wireBaseZ + ((isSelected || isHovered) ? -0.44f : -0.50f);
            ConnectionsV2::drawWirePath(
                view.renderer,
                cache.points,
                conn.routeMode,
                color,
                thickness,
                zIndex,
                PickingId{.runtimeId = static_cast<uint32_t>(entity)},
                hoveredSegIdx,
                isSelected || isHovered);
        }
    }

    void ComponentsScene::drawJoints(entt::registry &reg, View2D &view) {
        if (!m_sceneState || !view.renderer) {
            return;
        }

        constexpr float kJointDiamondRotRad = 0.7853981633974483f; // 45 deg
        auto jointView =
            reg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>();
        for (const auto entity : jointView) {
            const auto &joint =
                jointView.get<ECS::Comps::ConnectionJoint>(entity);
            const glm::vec3 worldPos3 =
                ConnectionsV2::getJointWorldPos(*m_sceneState, reg, entity);

            const bool isSelected = reg.all_of<ECS::Comps::Selected>(entity);
            const bool isHovered =
                reg.all_of<ECS::Comps::EntityHovered>(entity);

            Renderer::Color fillColor = ViewportTheme::colors.stateLow;
            if (joint.sourcePortId != UUID::null) {
                const entt::entity srcEnt =
                    m_sceneState->findEntity(joint.sourcePortId);
                if (srcEnt != entt::null && reg.valid(srcEnt)) {
                    if (const auto *stateCache =
                            reg.try_get<ECS::Comps::PortStateCache>(srcEnt)) {
                        fillColor = resolvePortColor(stateCache);
                    }
                }
            }

            const Renderer::Color borderColor =
                (isSelected || isHovered) ? ViewportTheme::colors.selectedComp
                                          : ViewportTheme::colors.text;

            const float side = (isHovered || isSelected) ? 9.f : 7.f;
            // Render joints crisp above wires (-0.50..-0.44f) and below
            // components (0.0f).
            const float jointZ = (isHovered || isSelected) ? -0.34f : -0.40f;

            if (isHovered || isSelected) {
                Core::Renderer::QuadProps haloProps;
                haloProps.position = {worldPos3.x, worldPos3.y};
                haloProps.size = {side + 5.f, side + 5.f};
                haloProps.rotation = kJointDiamondRotRad;
                haloProps.zIndex = jointZ - 0.01f;
                haloProps.color =
                    (isSelected ? ViewportTheme::colors.selectedComp : fillColor)
                        .withAlpha(0.24f);
                haloProps.radius = glm::vec4(2.f);
                haloProps.renderPass =
                    Core::Renderer::QuadRenderPass::Transparent;
                haloProps.id = PickingId::invalid();
                haloProps.writePicking = false;
                view.renderer->drawQuad(haloProps);
            }

            Core::Renderer::QuadProps diamondProps;
            diamondProps.position = {worldPos3.x, worldPos3.y};
            diamondProps.size = {side, side};
            diamondProps.rotation = kJointDiamondRotRad;
            diamondProps.zIndex = jointZ;
            diamondProps.color = fillColor;
            diamondProps.borderColor = borderColor;
            diamondProps.thickness = glm::vec4(1.2f);
            diamondProps.radius = glm::vec4(1.5f);
            diamondProps.id =
                PickingId{.runtimeId = static_cast<uint32_t>(entity)};
            view.renderer->drawQuad(diamondProps);
        }
    }

    void ComponentsScene::drawConnectionPreview(View2D &view) {
        if (!view.viewportCtx || !view.renderer) {
            return;
        }
        const auto &connCtx = view.viewportCtx->connDrawCtx;
        if (!connCtx.isActive) {
            return;
        }

        ConnectionsV2::WireRouteInput routeIn;
        if (connCtx.isStartOutput) {
            routeIn.startPos = connCtx.startWorldPos;
            routeIn.endPos = connCtx.endWorldPos;
            routeIn.startParentPos = connCtx.startParentPos;
            routeIn.startParentSize = connCtx.startParentSize;
            routeIn.endParentPos = connCtx.endParentPos;
            routeIn.endParentSize = connCtx.endParentSize;
            routeIn.hasStartBounds =
                glm::length(connCtx.startParentSize) > 0.f;
            routeIn.hasEndBounds =
                connCtx.hasHoverTarget &&
                glm::length(connCtx.endParentSize) > 0.f;
        } else {
            // Flip so orthogonal stub exits right from source and enters left
            // into the dragged input port.
            routeIn.startPos = connCtx.endWorldPos;
            routeIn.endPos = connCtx.startWorldPos;
            routeIn.startParentPos = connCtx.endParentPos;
            routeIn.startParentSize = connCtx.endParentSize;
            routeIn.endParentPos = connCtx.startParentPos;
            routeIn.endParentSize = connCtx.startParentSize;
            routeIn.hasStartBounds =
                connCtx.hasHoverTarget &&
                glm::length(connCtx.endParentSize) > 0.f;
            routeIn.hasEndBounds = glm::length(connCtx.startParentSize) > 0.f;
        }
        routeIn.mode = ECS::Comps::WireRouteMode::orthogonal;

        std::vector<glm::vec2> previewPoints;
        ConnectionsV2::computeWireRoute(routeIn, previewPoints);

        Renderer::Color color = ViewportTheme::colors.ghostWire;
        if (connCtx.hasHoverTarget) {
            color = connCtx.canConnectTarget
                        ? ViewportTheme::colors.stateHigh.withAlpha(0.85f)
                        : ViewportTheme::colors.error.withAlpha(0.85f);
        }

        // Keep ghost preview translucent and below connected wires (-0.50f),
        // joints (-0.40f), components (0.0f), and ports (+0.50f) so GPU
        // picking always reads the target port, joint, or wire segment under
        // the cursor.
        constexpr float kPreviewZ = -0.60f;
        ConnectionsV2::drawWirePath(view.renderer,
                                    previewPoints,
                                    routeIn.mode,
                                    color,
                                    2.5f,
                                    kPreviewZ,
                                    PickingId::invalid());

        if (connCtx.isHoveringWireForJoint) {
            constexpr float kJointDiamondRotRad = 0.7853981633974483f;
            Core::Renderer::QuadProps previewJoint;
            previewJoint.position = connCtx.endWorldPos;
            previewJoint.size = {8.5f, 8.5f};
            previewJoint.rotation = kJointDiamondRotRad;
            previewJoint.zIndex = -0.32f;
            previewJoint.color = color;
            previewJoint.borderColor =
                ViewportTheme::colors.text.withAlpha(0.9f);
            previewJoint.thickness = glm::vec4(1.2f);
            previewJoint.radius = glm::vec4(1.5f);
            previewJoint.renderPass =
                Core::Renderer::QuadRenderPass::Transparent;
            previewJoint.id = PickingId::invalid();
            previewJoint.writePicking = false;
            view.renderer->drawQuad(previewJoint);
        }
    }

    void ComponentsScene::drawEntity(entt::registry &reg,
                                     entt::entity entity,
                                     const ECS::Comps::Transform &transform,
                                     View2D &view,
                                     const glm::vec3 &parentPos) {
        const bool isSelected = reg.all_of<ECS::Comps::Selected>(entity);

        if (reg.all_of<ECS::Comps::SimEngineHandle>(entity)) {
            const auto pickingId = PickingId{.runtimeId = (uint32_t)entity};
            const auto pos = transform.position + parentPos;
            paintNodeBg(pickingId, pos, transform.scale, view, isSelected);

            const auto &label = reg.get<ECS::Comps::Label>(entity);
            const auto labelPos =
                pos + glm::vec3(-transform.scale / 2.f, 0.0001f) +
                glm::vec3(
                    ::Bess::Canvas::Styles::simCompStyles.paddingX,
                    ::Bess::Canvas::Styles::simCompStyles.paddingY +
                        (::Bess::Canvas::Styles::simCompStyles.headerFontSize /
                         2.f) +
                        view.renderer->textCenterOffsetY(
                            label.text,
                            {.fontSize = ::Bess::Canvas::Styles::simCompStyles
                                             .headerFontSize}),
                    0.f);
            view.renderer->drawFont(
                label.text,
                {
                    .position = labelPos,
                    .fontSize =
                        ::Bess::Canvas::Styles::simCompStyles.headerFontSize,
                    .color = ViewportTheme::colors.text,
                    .zIndex = labelPos.z,
                    .id = pickingId,
                });

        } else if (auto *port = reg.try_get<ECS::Comps::Port>(entity)) {
            const auto pickingId = PickingId{.runtimeId = (uint32_t)entity};
            const auto pos = transform.position + parentPos;
            const auto *stateCache =
                reg.try_get<ECS::Comps::PortStateCache>(entity);
            const auto color = resolvePortColor(stateCache);
            const auto *portConns =
                reg.try_get<ECS::Comps::PortConnections>(entity);
            const bool isConnected =
                portConns && !portConns->connections.empty();
            const auto isLeftSlot =
                port->dir == ::Bess::SimEngine::PortDirection::input;

            auto *label = reg.try_get<ECS::Comps::Label>(entity);

            paintSlot(pickingId,
                      label ? label->text : "",
                      pos,
                      color,
                      isLeftSlot,
                      isConnected,
                      view);
        }

        const auto &children = reg.try_get<ECS::Comps::Children>(entity);

        if (children && !children->children.empty() && m_sceneState) {
            const auto parentPos_ = parentPos + transform.position;
            for (const auto &child : children->children) {
                const entt::entity ent = m_sceneState->findEntity(child);
                if (ent == entt::null)
                    continue;

                drawEntity(reg,
                           ent,
                           reg.get<ECS::Comps::Transform>(ent),
                           view,
                           parentPos_);
            }
        }
    }

    void ComponentsScene::paintNodeBg(PickingId pickingId,
                                      const glm::vec3 &pos,
                                      const glm::vec2 &size,
                                      View2D &view,
                                      bool isSelected) {
        Core::Renderer::QuadProps quadProps;
        quadProps.position = pos;
        quadProps.size = size;
        quadProps.color = ViewportTheme::colors.componentBG;
        quadProps.id = pickingId;
        quadProps.zIndex = pos.z;
        quadProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        quadProps.radius = ::Bess::Canvas::Styles::componentStyles.borderRadius;

        const auto &borderColor = isSelected
                                      ? ViewportTheme::colors.selectedComp
                                      : ViewportTheme::colors.componentBorder;

        const float headerHeight =
            ::Bess::Canvas::Styles::componentStyles.headerHeight;
        const float headerRatio =
            headerHeight / std::max(quadProps.size.y, 1.f);

        view.renderer->drawCustomQuad({
            .quad = quadProps,
            .shader = ComponentsScene::s_nodeShader,
            .data =
                {
                    glm::vec4{
                        ::Bess::Canvas::Styles::componentStyles.borderRadius
                            .x, // border raidus
                        ::Bess::Canvas::Styles::componentStyles.borderRadius.y,
                        ::Bess::Canvas::Styles::componentStyles.borderSize
                            .x, // border size
                        ::Bess::Canvas::Styles::componentStyles.borderSize.y,
                    },
                    Core::Renderer::Colors::gold,
                    borderColor,
                    glm::vec4(
                        headerRatio, (int)ViewportTheme::isDark, 0.f, 0.f),
                },
        });
    }

    void ComponentsScene::paintSlot(PickingId pickingId,
                                    const std::string &slotName,
                                    const glm::vec3 &pos,
                                    const Renderer::Color &color,
                                    bool isLeftSlot,
                                    bool isConnected,
                                    View2D &view) {

        const float slotBorderSize =
            ::Bess::Canvas::Styles::simCompStyles.slotBorderSize;
        const float slotRadius =
            ::Bess::Canvas::Styles::simCompStyles.slotRadius;
        // Render ports above gate backgrounds (0.0f), ghost preview (+0.15f),
        // and connected wires (+0.20f..+0.28f) so ports always remain directly
        // pickable.
        const float slotZ = pos.z + 0.50f;

        // Invisible interior picking hit disc so clicking/hovering the hollow
        // center of a slot writes the slot's PickingId without altering visuals.
        Core::Renderer::CircleProps hitProps;
        hitProps.position = pos;
        hitProps.radius = slotRadius;
        hitProps.thickness = 0.f;
        hitProps.color = color.withAlpha(0.f);
        hitProps.id = pickingId;
        hitProps.zIndex = slotZ;
        view.renderer->drawCircle(hitProps);

        Core::Renderer::CircleProps circleProps;
        circleProps.position = pos;
        circleProps.radius = slotRadius;
        circleProps.thickness = slotBorderSize / 2.f;
        circleProps.color = color;
        circleProps.id = pickingId;
        circleProps.zIndex = slotZ;
        view.renderer->drawCircle(circleProps);

        if (isConnected) {
            circleProps.radius = slotRadius - (slotBorderSize * 3.f);
            circleProps.thickness = 0.f;
            view.renderer->drawCircle(circleProps);
        }

        if (!slotName.empty()) {
            const float fontSize =
                ::Bess::Canvas::Styles::simCompStyles.slotLabelSize;
            const auto textSize =
                view.renderer->measureText(slotName,
                                           {
                                               .fontSize = fontSize,
                                           });

            const float textOffsetY = view.renderer->textCenterOffsetY(
                slotName, {.fontSize = fontSize});

            const float textOffsetX =
                isLeftSlot ? slotRadius + 4.f : -slotRadius - 4.f - textSize.x;

            view.renderer->drawFont(
                slotName,
                {
                    .position = {pos.x + textOffsetX, pos.y + textOffsetY},
                    .fontSize = fontSize,
                    .color = ViewportTheme::colors.text,
                    .zIndex = slotZ,
                    .id = pickingId,
                });
        }
    }

    void ComponentsScene::loadShaders(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (!m_loadShaders) {
            return;
        }

        initNodeShader(renderer);
        initGridShader(renderer);

        m_loadShaders = false;
    }

    void ComponentsScene::initGridShader(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (ComponentsScene::s_gridShader != 0) {
            return;
        }

        Core::Renderer::CustomQuadShaderDesc desc;

        desc.label = "viewport_grid";
        desc.fragmentSource = GRID_SHADER;

        ComponentsScene::s_gridShader = renderer->createCustomQuadShader(desc);
    }

    void ComponentsScene::initNodeShader(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (ComponentsScene::s_nodeShader != 0) {
            return;
        }

        Core::Renderer::CustomQuadShaderDesc desc;

        desc.label = "node_shader";
        desc.fragmentSource = NODE_SHADER;

        ComponentsScene::s_nodeShader = renderer->createCustomQuadShader(desc);
    }

} // namespace Bess::Core::Canvas
