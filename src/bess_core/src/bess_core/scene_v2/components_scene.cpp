#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/settings/viewport_theme.h"
#include "common/types.h"
#include "entt/fwd.hpp"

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
    } // namespace

    void ComponentsScene::init() {
        static bool isFirstInit = true;

        if (!m_sceneState) {
            m_sceneState = std::make_shared<ISceneState>();
            m_sceneState->init();
        }
    }

    void ComponentsScene::destroy() {
    }

    void ComponentsScene::update(TimeMs ts) {
    }

    void ComponentsScene::draw(View2D &view) {
        if (ComponentsScene::s_nodeShader == 0) {
            initNodeShader(view.renderer);
        }

        if (ComponentsScene::s_gridShader == 0) {
            initGridShader(view.renderer);
        }

        view.beginFrame(ViewportTheme::colors.background);

        drawReg(m_sceneState->getRegistry(), view);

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
            view.renderer->drawQuad(quadProps);
        }

        view.endFrame();
    }

    void ComponentsScene::drawReg(entt::registry &reg, View2D &view) {
        auto regView =
            reg.view<ECS::Comps::Transform>(entt::exclude<ECS::Comps::Parent>);

        for (auto entity : regView) {
            const auto &transform = regView.get<ECS::Comps::Transform>(entity);
            drawEntity(reg, entity, view);
        }
    }

    void ComponentsScene::drawEntity(entt::registry &reg,
                                     entt::entity entity,
                                     View2D &view,
                                     const glm::vec3 &parentPos) {
        const auto &transform = reg.get<ECS::Comps::Transform>(entity);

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
            const auto color = ViewportTheme::colors.stateLow;
            const auto isConnected = false;
            const auto isLeftSlot =
                port->dir == SimEngine::PortDirection::input;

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

        if (children) {
            for (const auto &child : children->children) {
                drawEntity(reg, child, view, parentPos + transform.position);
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

        Core::Renderer::CircleProps circleProps;
        circleProps.position = pos;
        circleProps.radius = slotRadius;
        circleProps.thickness = slotBorderSize / 2.f;
        circleProps.color = color;
        circleProps.id = pickingId;
        circleProps.zIndex = pos.z;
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
                    .zIndex = pos.z,
                    .id = pickingId,
                });
        }
    }

    void ComponentsScene::initGridShader(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (ComponentsScene::s_gridShader != 0) {
            return;
        }

        Core::Renderer::CustomQuadShaderDesc desc;

        desc.label = "viewport_grid";
        desc.fragmentSource = R"(
  fn viewport_grid_camera_offset(in: CustomQuadFragmentInput) -> vec2f {
      let sx = in.camera_transform[0][0];
      let sy = in.camera_transform[1][1];
      var camera_x = 0.0;
      var camera_y = 0.0;
      if (abs(sx) > 0.000001) {
          camera_x = -in.camera_transform[3][0] / sx;
      }
      if (abs(sy) > 0.000001) {
          camera_y = -in.camera_transform[3][1] / sy;
      }
      return vec2f(-camera_x, -camera_y);
  }

  fn viewport_grid_line(world_pos: vec2f, spacing: f32, thickness_px: f32,
                        zoom: f32) -> f32 {
      let spacing_vec = vec2f(spacing, spacing);
      var dist = abs(world_pos - floor(world_pos / spacing_vec) * spacing_vec);
      dist = min(dist, spacing_vec - dist);

      let thickness_world = thickness_px / zoom;
      let d = min(dist.x, dist.y);
      return smoothstep(thickness_world, 0.0, d);
  }

  fn custom_quad_fragment(in: CustomQuadFragmentInput) -> vec4f {
      let small_spacing = 10.0;
      let big_spacing = 100.0;
      let zoom = max(in.camera_zoom, 0.0001);
      let camera_offset = viewport_grid_camera_offset(in);
      let world_pos = ((in.frag_coord.xy - in.viewport * 0.5) / zoom) -
                      camera_offset;

      var small_grid = viewport_grid_line(world_pos, small_spacing, 1.0, zoom);
      let big_grid = viewport_grid_line(world_pos, big_spacing, 1.5, zoom);

      let small_fade = clamp((zoom - 0.5) * 2.0, 0.0, 1.0);
      small_grid *= small_fade;

      let intensity = max(small_grid * 0.3, big_grid * 0.6);
      if (intensity <= 0.0001) {
          discard;
      }

      var grid_color = in.data1;
      if (small_grid >= big_grid) {
          grid_color = in.data0;
      }

      let axis_thickness_world = 2.0 / zoom;
      if (abs(world_pos.x) < axis_thickness_world) {
          grid_color = in.data3;
      }
      if (abs(world_pos.y) < axis_thickness_world) {
          grid_color = in.data2;
      }

      return grid_color * in.color;
  }
	)";

        ComponentsScene::s_gridShader = renderer->createCustomQuadShader(desc);
    }

    void ComponentsScene::initNodeShader(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (ComponentsScene::s_nodeShader != 0) {
            return;
        }

        Core::Renderer::CustomQuadShaderDesc desc;

        desc.label = "MicaQuadShader";
        desc.fragmentSource = R"(
fn cornerRadiusForPoint(p: vec2f, radii: vec4f) -> f32 {
    var radius = radii.w;
    if (p.x < 0.0 && p.y < 0.0) {
        radius = radii.x;
    } else if (p.x >= 0.0 && p.y < 0.0) {
        radius = radii.y;
    } else if (p.x >= 0.0 && p.y >= 0.0) {
        radius = radii.z;
    }
    return radius;
}

fn sdRoundedRect(p: vec2f, halfSize: vec2f, radii: vec4f) -> f32 {
    let maxRadius = max(min(halfSize.x, halfSize.y), 0.0);
    let clampedRadii = clamp(radii, vec4f(0.0), vec4f(maxRadius));
    let radius = cornerRadiusForPoint(p, clampedRadii);
    let innerHalfSize = max(halfSize - vec2f(radius), vec2f(0.0));
    let d = abs(p) - innerHalfSize;
    return length(max(d, vec2f(0.0))) + min(max(d.x, d.y), 0.0) - radius;
}

fn borderWidthForPoint(p: vec2f, halfSize: vec2f, radii: vec4f, borderSize: vec4f) -> f32 {
    let maxRadius = max(min(halfSize.x, halfSize.y), 0.0);
    let clampedRadii = clamp(radii, vec4f(0.0), vec4f(maxRadius));
    let radius = cornerRadiusForPoint(p, clampedRadii);
    let inCorner = radius > 0.0 &&
                   abs(p.x) > halfSize.x - radius &&
                   abs(p.y) > halfSize.y - radius;

    if (inCorner) {
        if (p.x < 0.0 && p.y < 0.0) {
            return min(borderSize.x, borderSize.w);
        } else if (p.x >= 0.0 && p.y < 0.0) {
            return min(borderSize.x, borderSize.y);
        } else if (p.x >= 0.0 && p.y >= 0.0) {
            return min(borderSize.z, borderSize.y);
        }
        return min(borderSize.z, borderSize.w);
    }

    let distToTop = p.y + halfSize.y;
    let distToRight = halfSize.x - p.x;
    let distToBottom = halfSize.y - p.y;
    let distToLeft = p.x + halfSize.x;
    let nearestHorizontal = min(distToLeft, distToRight);
    let nearestVertical = min(distToTop, distToBottom);

    if (nearestVertical <= nearestHorizontal) {
        if (distToTop <= distToBottom) {
            return borderSize.x;
        }
        return borderSize.z;
    }
    if (distToRight <= distToLeft) {
        return borderSize.y;
    }
    return borderSize.w;
}

fn aaWidth(fw: vec2f) -> f32 {
    return max(length(fw) * 0.5, 0.000001);
}

fn shadeTintedGlass(base: vec4f, localUv: vec2f, style: vec4f, headerColor: vec4f, isDark: bool) -> vec4f {
    let uv = clamp(localUv, vec2f(0.0), vec2f(1.0));
    let headerHeight = clamp(style.x, 0.0, 1.0);
    
    let centeredUv = abs((uv * 2.0) - vec2f(1.0));
    let edge = smoothstep(0.15, 1.0, max(centeredUv.x, centeredUv.y));
    let cornerGlow = smoothstep(0.20, 0.6, length(centeredUv));

    // --- PROCEDURAL DESIGN REGIME TOKENS ---
    var rimTint = vec3f(0.0);
    var headerBase = vec3f(0.0);
    var headerColorMul = 0.0;
    var headerFalloffMul = 0.0;
    var bodyBase = vec3f(0.0);
    var bodyColorMul = 0.0;
    var bodyBleed = 0.0;
    var bodyShadow = 0.0;
    var alphaMin = 0.0;
    var alphaMax = 0.0;

    if (isDark) {
        rimTint           = vec3f(0.03); // Lightweight interior additive edge light
        headerBase        = vec3f(0.010, 0.012, 0.014); // Deep slate canvas floor
        headerColorMul    = 0.48;
        headerFalloffMul  = 0.35; // Rich dark gradient attenuation
        bodyBase          = max(base.rgb * 0.35, vec3f(0.018, 0.020, 0.024));
        bodyColorMul      = 0.55;
        bodyBleed         = 0.06;
        bodyShadow        = 0.008; // Bottom structural anchor shade
        alphaMin          = 0.62;
        alphaMax          = 0.74;
    } else {
        rimTint           = vec3f(-0.06); // Negative coefficients translate to structural drop-vignettes
        headerBase        = vec3f(0.95, 0.95, 0.96); // Clean, luminous bright background base
        headerColorMul    = 0.88; // Keep headers vibrant and punchy
        headerFalloffMul  = 0.92; // Extremely soft top-down shadow blend
        bodyBase          = min(base.rgb * 1.02, vec3f(0.98, 0.98, 0.99)); // Crisp paper look
        bodyColorMul      = 1.00;
        bodyBleed         = 0.01; // Restrained color bleeding to prevent looking messy
        bodyShadow        = 0.025; // Enhanced grounding ambient shadow profile
        alphaMin          = 0.84; // Elevated opacity to shield underlying grids and keep text readable
        alphaMax          = 0.94;
    }

    let headerBlend = 1.0 - smoothstep(headerHeight - 0.02, headerHeight + 0.06, uv.y);
    
    // --- HEADER SEGMENT ---
    let radialCenter = vec2f(0.5, 0.0);
    let radialDist = length(uv - radialCenter);
    let headerRadialGlow = smoothstep(0.85, 0.0, radialDist); 
    
    let topEdgeLight = smoothstep(0.025, 0.0, uv.y) * smoothstep(0.02, 0.08, uv.x) * smoothstep(0.98, 0.92, uv.x);
    let headerVerticalFalloff = smoothstep(0.0, headerHeight, uv.y);
    
    var headerRgb = mix(headerBase, headerColor.rgb * headerColorMul, headerRadialGlow);
    headerRgb = mix(headerRgb, headerRgb * headerFalloffMul, headerVerticalFalloff);
    
    // Specular reflections remain crisp and clean across light and dark profiles
    let specularColor = mix(vec3f(1.0), headerColor.rgb, 0.25);
    headerRgb += specularColor * 0.45 * topEdgeLight;
    headerRgb += headerColor.rgb * 0.12 * headerRadialGlow * (1.0 - headerVerticalFalloff);

    // --- BODY SEGMENT ---
    let bodyTopGlow = smoothstep(headerHeight + 0.30, headerHeight, uv.y);
    let bodyBottomShadow = smoothstep(0.75, 1.0, uv.y);
    
    var bodyRgb = mix(bodyBase, base.rgb * bodyColorMul, 0.22); 
    bodyRgb += headerColor.rgb * bodyBleed * bodyTopGlow; 
    bodyRgb -= vec3f(bodyBottomShadow * bodyShadow);

    // --- FINAL LAYER COMPOSITING ---
    var finalRgb = mix(bodyRgb, headerRgb, headerBlend);
    finalRgb += rimTint * ((edge * 0.055) + (cornerGlow * 0.020));

    let alpha = base.a * mix(alphaMin, alphaMax, headerBlend);
    return vec4f(clamp(finalRgb, vec3f(0.0), vec3f(1.0)), alpha);
}

fn shadeQuad(in: CustomQuadFragmentInput, fw: vec2f) -> vec4f {
    let halfSize = max(in.size * 0.5, vec2f(0.0001));
    let p = in.local_pos;
    let outerDistance = sdRoundedRect(p, halfSize, vec4f(in.data0.x));
    let aa = aaWidth(fw);
    let outerMask = 1.0 - smoothstep(-aa, aa, outerDistance);

    if (outerMask < 0.001) {
        discard;
    }

    // Capture the runtime environment flag safely 
    let isDark = in.data3.y > 0.5;

    let borderSizeIn = vec4f(in.data0.z);
    let borderSize = clamp(borderSizeIn, vec4f(0.0),
                           vec4f(halfSize.y, halfSize.x, halfSize.y, halfSize.x));
    let border = max(max(borderSize.x, borderSize.y),
                     max(borderSize.z, borderSize.w));
    let borderWidth = borderWidthForPoint(p, halfSize, in.data0, borderSize);
    let borderMask = smoothstep(-borderWidth - aa, -borderWidth + aa, outerDistance);

    // FIXED: Passed runtime context down to the rendering pipeline
    var color = shadeTintedGlass(in.color, in.local_uv, in.data3, in.data1, isDark);

    if (border > 0.0) {
        color = mix(color, in.data2, borderMask);
    }
    color.a *= outerMask;
    return color;
}

fn custom_quad_fragment(in: CustomQuadFragmentInput) -> vec4f {
    let fw_local_px = fwidth(in.local_pos);
    return shadeQuad(in, fw_local_px);
}
	)";

        s_nodeShader = renderer->createCustomQuadShader(desc);
    }

} // namespace Bess::Core::Canvas
