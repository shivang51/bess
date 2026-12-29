#include "bess_core/scene/schematic_scene.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene/connection_ops.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/monitor_ops.h"
#include "bess_core/scene/schematic_symbol_registry.h"
#include "bess_core/scene/slot_ops.h"
#include "bess_core/settings/viewport_theme.h"
#include "scene_render_utils.h"
#include "shaders.h"

#include <algorithm>
#include <array>
#include <limits>
#include <tuple>

namespace Bess::Core::Canvas {
    uint32_t SchematicScene::s_gridShader = 0;

    namespace {
        // Non-overlapping z bands matching ComponentsScene so elements never
        // interleave across layers or overlapping entities.
        constexpr float kGridZ = -100.f;
        constexpr float kGroupZStart = -20.f;
        constexpr float kGroupZSpan = 15.f;
        constexpr float kImageZStart = -4.5f;
        constexpr float kImageZSpan = 3.0f;
        constexpr float kGhostWireZ = -1.20f;
        constexpr float kWireZ = -1.00f;
        constexpr float kProbeLeaderZ = -0.90f;
        constexpr float kWireHighlightZ = -0.85f;
        constexpr float kJointZ = -0.60f;
        constexpr float kJointHighlightZ = -0.45f;
        constexpr float kJointPreviewZ = -0.35f;

        // Per-entity sub-offsets strictly within kEntityZStride (0.10f).
        // Pin leads sit right behind the filled symbol body so any inward
        // inset into curved gates (OR/NOR/XOR/XNOR) gets cleanly occluded.
        constexpr float kPinLeadOffsetZ = 0.002f;
        constexpr float kBodyOffsetZ = 0.005f;
        constexpr float kInnerAccentOffsetZ = 0.008f;
        constexpr float kLabelOffsetZ = 0.015f;
        constexpr float kBadgeTextOffsetZ = 0.020f;
        constexpr float kPinDotOffsetZ = 0.030f;
        constexpr float kPinLabelOffsetZ = 0.034f;

        Renderer::Color
        resolveSchematicSignalColor(const ECS::Comps::PortStateCache *cache,
                                    bool isPin) {
            const auto &schem = ViewportTheme::schematicViewColors;
            if (!cache) {
                return isPin ? schem.pin : schem.connection;
            }
            const auto &st = cache->state;
            if (st.signalKind == ::Bess::SimEngine::SignalKind::digital) {
                switch (st.getLogicState()) {
                case ::Bess::SimEngine::LogicState::high:
                    return schem.activeSignal;
                case ::Bess::SimEngine::LogicState::low:
                    return isPin ? schem.pin : schem.connection;
                case ::Bess::SimEngine::LogicState::high_z:
                    return ViewportTheme::colors.stateHighZ;
                case ::Bess::SimEngine::LogicState::unknown:
                    return ViewportTheme::colors.stateUnknow;
                }
            }
            if (st.signalKind == ::Bess::SimEngine::SignalKind::scalar) {
                return st.scalarValue != 0.0
                           ? schem.activeSignal
                           : (isPin ? schem.pin : schem.connection);
            }
            return isPin ? schem.pin : schem.connection;
        }

        bool isPortStateActive(const ECS::Comps::PortStateCache *cache) {
            if (!cache) {
                return false;
            }
            const auto &st = cache->state;
            if (st.signalKind == ::Bess::SimEngine::SignalKind::digital) {
                return st.getLogicState() ==
                       ::Bess::SimEngine::LogicState::high;
            }
            if (st.signalKind == ::Bess::SimEngine::SignalKind::scalar) {
                return st.scalarValue != 0.0;
            }
            return false;
        }

        std::shared_ptr<const SchematicSymbolDesc>
        lookupSymbolForHandle(const ECS::Comps::SimEngineHandle &handle) {
            if (!handle.def) {
                return nullptr;
            }
            auto &symReg = SchematicSymbolRegistry::instance();
            symReg.registerBuiltinSymbols();
            if (const auto sym = symReg.findSymbol(handle.def->getName())) {
                return sym;
            }
            return symReg.findSymbol(handle.def->getTypeName());
        }

        const Renderer::Path2D &inputFlagPath() {
            static const Renderer::Path2D path = []() {
                Renderer::Path2D p;
                p.moveTo({0.f, 0.f});
                p.lineTo({0.80f, 0.f});
                p.lineTo({1.f, 0.5f});
                p.lineTo({0.80f, 1.f});
                p.lineTo({0.f, 1.f});
                p.close();
                return p;
            }();
            return path;
        }

        const Renderer::Path2D &outputFlagPath() {
            static const Renderer::Path2D path = []() {
                Renderer::Path2D p;
                p.moveTo({0.f, 0.5f});
                p.lineTo({0.20f, 0.f});
                p.lineTo({1.f, 0.f});
                p.lineTo({1.f, 1.f});
                p.lineTo({0.20f, 1.f});
                p.close();
                return p;
            }();
            return path;
        }

        void drawGroupNode(entt::registry &reg,
                           entt::entity entity,
                           const ECS::Comps::Transform &transform,
                           bool isSelected,
                           float baseZ,
                           float sliceStride,
                           View2D &view) {
            const auto &group = reg.get<ECS::Comps::GroupNode>(entity);
            const auto *label = reg.try_get<ECS::Comps::Label>(entity);
            const std::string title =
                (label && !label->text.empty()) ? label->text : "Block";
            const PickingId pickingId{static_cast<uint32_t>(entity), 0u};
            const glm::vec2 size =
                glm::max(transform.scale, glm::vec2(80.f, 60.f));

            const auto &schem = ViewportTheme::schematicViewColors;
            Core::Renderer::QuadProps frame;
            frame.position = {transform.position.x, transform.position.y};
            frame.size = size;
            frame.zIndex = baseZ;
            frame.color = Core::Renderer::Color(group.color).withAlpha(0.08f);
            frame.borderColor =
                isSelected ? ViewportTheme::colors.selectedComp
                           : schem.componentStroke.withAlpha(0.85f);
            frame.thickness = glm::vec4(isSelected ? 1.8f : 1.0f);
            frame.radius = glm::vec4(2.f);
            frame.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            frame.id = pickingId;
            view.renderer->drawQuad(frame);

            constexpr float kFontSize = 9.5f;
            const float textOffY = view.renderer->textCenterOffsetY(
                title, {.fontSize = kFontSize});
            view.renderer->drawFont(
                title,
                {
                    .position = {transform.position.x - (size.x * 0.5f) + 8.f,
                                 transform.position.y - (size.y * 0.5f) + 11.f +
                                     textOffY},
                    .fontSize = kFontSize,
                    .color = schem.text,
                    .zIndex = baseZ + (sliceStride * 0.4f),
                    .id = pickingId,
                });
        }

        void drawImageNode(entt::registry &reg,
                           entt::entity entity,
                           const ECS::Comps::Transform &transform,
                           bool isSelected,
                           float baseZ,
                           float sliceStride,
                           View2D &view) {
            const auto &img = reg.get<ECS::Comps::ImageNode>(entity);
            const auto *px = reg.try_get<ECS::Comps::ImagePixels>(entity);
            const PickingId bodyId{static_cast<uint32_t>(entity), 0u};
            const glm::vec2 size =
                glm::max(transform.scale, glm::vec2(16.f, 16.f));

            const bool validDims =
                img.width > 0u && img.height > 0u &&
                static_cast<size_t>(img.width) <=
                    (std::numeric_limits<size_t>::max() / 4u) /
                        static_cast<size_t>(img.height);
            const size_t expectedBytes =
                validDims ? static_cast<size_t>(img.width) *
                                static_cast<size_t>(img.height) * 4u
                          : 0u;
            const bool hasPixels =
                validDims && px && px->rgba8.size() >= expectedBytes;

            Core::Renderer::TextureHandle texHandle = 0;
            if (hasPixels) {
                auto &cache =
                    reg.get_or_emplace<ECS::Comps::ImageTextureCache>(entity);
                const uint64_t h = SceneRenderUtils::computePixelHash(
                    img.width, img.height, px->rgba8);
                if (!cache.texture || cache.uploadedWidth != img.width ||
                    cache.uploadedHeight != img.height ||
                    cache.uploadedByteCount != px->rgba8.size() ||
                    cache.uploadedHash != h) {
                    cache.texture = view.renderer->createTextureFromPixels(
                        px->rgba8.data(), img.width, img.height);
                    cache.uploadedWidth = img.width;
                    cache.uploadedHeight = img.height;
                    cache.uploadedByteCount = px->rgba8.size();
                    cache.uploadedHash = h;
                }
                if (cache.texture) {
                    texHandle = cache.texture->getHandle();
                }
            } else {
                reg.remove<ECS::Comps::ImageTextureCache>(entity);
            }

            if (texHandle != 0) {
                Core::Renderer::QuadProps props;
                props.position = {transform.position.x, transform.position.y};
                props.size = size;
                props.zIndex = baseZ;
                props.color = Core::Renderer::Color(1.f, 1.f, 1.f, 1.f);
                props.texture = texHandle;
                props.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                props.id = bodyId;
                view.renderer->drawQuad(props);
            } else {
                Core::Renderer::QuadProps bg;
                bg.position = {transform.position.x, transform.position.y};
                bg.size = size;
                bg.zIndex = baseZ;
                bg.color = ViewportTheme::schematicViewColors.componentFill;
                bg.borderColor =
                    isSelected
                        ? ViewportTheme::colors.selectedComp
                        : ViewportTheme::schematicViewColors.componentStroke;
                bg.thickness = glm::vec4(1.2f);
                bg.radius = glm::vec4(2.f);
                bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                bg.id = bodyId;
                view.renderer->drawQuad(bg);
            }

            if (isSelected) {
                Core::Renderer::QuadProps outline;
                outline.position = {transform.position.x, transform.position.y};
                outline.size = size;
                outline.zIndex = baseZ + (sliceStride * 0.4f);
                outline.color = Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
                outline.borderColor = ViewportTheme::colors.selectedComp;
                outline.thickness = glm::vec4(1.5f);
                outline.renderPass =
                    Core::Renderer::QuadRenderPass::Transparent;
                outline.id = PickingId::invalid();
                outline.writePicking = false;
                view.renderer->drawQuad(outline);

                const float zoom =
                    view.camera ? std::max(0.05f, view.camera->getZoom()) : 1.f;
                const float handleSide = 8.f / zoom;
                const glm::vec2 half = size * 0.5f;
                const std::array<std::pair<glm::vec2, uint32_t>, 4> corners{{
                    {{-half.x, -half.y}, ECS::PickingTags::kBoxResizeTL},
                    {{half.x, -half.y}, ECS::PickingTags::kBoxResizeTR},
                    {{half.x, half.y}, ECS::PickingTags::kBoxResizeBR},
                    {{-half.x, half.y}, ECS::PickingTags::kBoxResizeBL},
                }};
                for (const auto &[offset, tag] : corners) {
                    Core::Renderer::QuadProps handle;
                    handle.position = {transform.position.x + offset.x,
                                       transform.position.y + offset.y};
                    handle.size = {handleSide, handleSide};
                    handle.zIndex = baseZ + (sliceStride * 0.6f);
                    handle.color =
                        ViewportTheme::schematicViewColors.componentFill;
                    handle.borderColor = ViewportTheme::colors.selectedComp;
                    handle.thickness = glm::vec4(1.4f / zoom);
                    handle.radius = glm::vec4(1.5f / zoom);
                    handle.renderPass =
                        Core::Renderer::QuadRenderPass::Transparent;
                    handle.id = PickingId{static_cast<uint32_t>(entity), tag};
                    view.renderer->drawQuad(handle);
                }
            }
        }

        void drawTextNode(entt::registry &reg,
                          entt::entity entity,
                          const ECS::Comps::Transform &transform,
                          bool isSelected,
                          float baseZ,
                          View2D &view) {
            const auto &txt = reg.get<ECS::Comps::TextNode>(entity);
            const std::string &str =
                txt.text.empty() ? std::string("Text") : txt.text;
            const PickingId pickingId{static_cast<uint32_t>(entity), 0u};
            const glm::vec2 size =
                glm::max(transform.scale, glm::vec2(28.f, 18.f));

            Core::Renderer::QuadProps bg;
            bg.position = {transform.position.x, transform.position.y};
            bg.size = size;
            bg.zIndex = baseZ;
            bg.color = isSelected
                           ? ViewportTheme::schematicViewColors.componentFill
                                 .withAlpha(0.85f)
                           : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
            bg.borderColor =
                isSelected ? ViewportTheme::colors.selectedComp
                           : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
            bg.thickness = glm::vec4(isSelected ? 1.2f : 0.f);
            bg.radius = glm::vec4(2.f);
            bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            bg.id = pickingId;
            view.renderer->drawQuad(bg);

            const glm::vec2 textSz =
                view.renderer->measureText(str, {.fontSize = txt.fontSize});
            const float textOffY = view.renderer->textCenterOffsetY(
                str, {.fontSize = txt.fontSize});
            const Core::Renderer::Color textColor =
                txt.useThemeColor ? ViewportTheme::schematicViewColors.text
                                  : Core::Renderer::Color(txt.color);

            view.renderer->drawFont(
                str,
                {
                    .position = {transform.position.x - (textSz.x * 0.5f),
                                 transform.position.y + textOffY},
                    .fontSize = txt.fontSize,
                    .color = textColor,
                    .zIndex = baseZ + kLabelOffsetZ,
                    .id = pickingId,
                });
        }

        void drawPortProbe(entt::registry &reg,
                           const ISceneState &sceneState,
                           entt::entity entity,
                           const ECS::Comps::Transform &transform,
                           bool isSelected,
                           float baseZ,
                           View2D &view) {
            const auto &probe = reg.get<ECS::Comps::PortProbe>(entity);
            const auto *label = reg.try_get<ECS::Comps::Label>(entity);
            const std::string name =
                (label && !label->text.empty()) ? label->text : "TP";

            entt::entity portEnt = entt::null;
            if (probe.probedPortId != UUID::null) {
                const entt::entity candidate =
                    sceneState.findEntity(probe.probedPortId);
                if (candidate != entt::null && reg.valid(candidate) &&
                    reg.all_of<ECS::Comps::Port>(candidate)) {
                    portEnt = candidate;
                }
            }

            const bool isAttached = portEnt != entt::null;
            const auto *stateCache =
                isAttached ? reg.try_get<ECS::Comps::PortStateCache>(portEnt)
                           : nullptr;
            const std::string valText =
                isAttached
                    ? (stateCache ? formatPortState(stateCache->state,
                                                    PortStateFormat::badge)
                                  : "0")
                    : "--";
            const std::string caption = std::format("{}: {}", name, valText);

            const auto &schem = ViewportTheme::schematicViewColors;
            const Renderer::Color sigColor =
                isAttached ? resolveSchematicSignalColor(stateCache, false)
                           : schem.componentStroke;

            constexpr float kFontSize = 8.5f;
            const glm::vec2 txtSize =
                view.renderer->measureText(caption, {.fontSize = kFontSize});
            const float pillW = std::max(transform.scale.x, txtSize.x + 28.f);
            const float pillH =
                transform.scale.y > 0.f ? transform.scale.y : 24.f;
            const glm::vec2 pos{transform.position.x, transform.position.y};

            const PickingId bodyId{static_cast<uint32_t>(entity), 0u};
            const PickingId anchorId{static_cast<uint32_t>(entity),
                                     ECS::PickingTags::kProbeAnchorInfo};
            const auto *hoveredComp =
                reg.try_get<ECS::Comps::EntityHovered>(entity);
            const bool anchorHovered =
                hoveredComp &&
                hoveredComp->pickingInfo == ECS::PickingTags::kProbeAnchorInfo;

            Core::Renderer::QuadProps card;
            card.position = pos;
            card.size = {pillW, pillH};
            card.zIndex = baseZ;
            card.color = schem.componentFill;
            card.borderColor =
                isSelected ? ViewportTheme::colors.selectedComp : sigColor;
            card.thickness = glm::vec4(isSelected ? 1.6f : 1.1f);
            card.radius = glm::vec4(3.f);
            card.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            card.id = bodyId;
            view.renderer->drawQuad(card);

            const float leftEdge = pos.x - (pillW * 0.5f);
            const float txtOffY = view.renderer->textCenterOffsetY(
                caption, {.fontSize = kFontSize});
            view.renderer->drawFont(
                caption,
                {
                    .position = {leftEdge + 22.f, pos.y + txtOffY},
                    .fontSize = kFontSize,
                    .color = schem.text,
                    .zIndex = baseZ + kBadgeTextOffsetZ,
                    .id = bodyId,
                });

            const glm::vec2 anchorPos{leftEdge + 10.f, pos.y};
            Core::Renderer::CircleProps hit;
            hit.position = anchorPos;
            hit.radius = 6.f;
            hit.thickness = 0.f;
            hit.color = sigColor.withAlpha(0.f);
            hit.zIndex = baseZ + kPinDotOffsetZ;
            hit.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            hit.id = anchorId;
            view.renderer->drawCircle(hit);

            Core::Renderer::CircleProps ring;
            ring.position = anchorPos;
            ring.radius = anchorHovered ? 4.4f : 3.6f;
            ring.thickness = 1.3f;
            ring.color =
                anchorHovered ? ViewportTheme::colors.selectedComp : sigColor;
            ring.zIndex = baseZ + kPinDotOffsetZ;
            ring.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            ring.id = anchorId;
            view.renderer->drawCircle(ring);

            if (isAttached) {
                glm::vec2 p1{0.f};
                if (!SchematicScene::getPortSchematicPos(
                        sceneState, reg, portEnt, p1)) {
                    const glm::vec3 fallback3 =
                        Connections::getEntityWorldPos(
                            sceneState, reg, portEnt);
                    p1 = {fallback3.x, fallback3.y};
                }
                const std::vector<glm::vec2> leaderPts{
                    anchorPos, {p1.x, anchorPos.y}, p1};
                Connections::drawWirePath(
                    view.renderer,
                    leaderPts,
                    ECS::Comps::WireRouteMode::orthogonal,
                    sigColor.withAlpha(0.80f),
                    1.3f,
                    kProbeLeaderZ,
                    PickingId::invalid());
            }
        }
    } // namespace

    SchematicScene::BodyRect
    SchematicScene::computeBodyRect(const glm::vec2 &center,
                                    const glm::vec2 &scale,
                                    bool hasInputs,
                                    bool hasOutputs) {
        const float w = std::max(28.f, scale.x);
        const float h = std::max(26.f, scale.y);
        float leftInset = hasInputs ? kPinLeadLength : 0.f;
        float rightInset = hasOutputs ? kPinLeadLength : 0.f;

        constexpr float kMinBodyW = 28.f;
        const float totalInset = leftInset + rightInset;
        if (totalInset > 0.f && (w - totalInset) < kMinBodyW) {
            const float avail = std::max(0.f, w - kMinBodyW);
            const float ratio = avail / totalInset;
            leftInset *= ratio;
            rightInset *= ratio;
        }

        const float leftEdge = (center.x - (w * 0.5f)) + leftInset;
        const float rightEdge = (center.x + (w * 0.5f)) - rightInset;
        return {
            .center = {(leftEdge + rightEdge) * 0.5f, center.y},
            .size = {std::max(16.f, rightEdge - leftEdge), h},
            .leftEdge = leftEdge,
            .rightEdge = rightEdge,
        };
    }

    SchematicScene::SchematicNodeLayout
    SchematicScene::computeNodeLayout(const ISceneState &state,
                                      const entt::registry &reg,
                                      entt::entity entity) {
        SchematicNodeLayout layout{};
        if (entity == entt::null || !reg.valid(entity)) {
            return layout;
        }
        const auto *tf = reg.try_get<ECS::Comps::Transform>(entity);
        if (!tf) {
            return layout;
        }

        glm::vec2 drawScale = tf->scale;
        if (const auto *fx = reg.try_get<ECS::Comps::VisualEffect>(entity)) {
            drawScale += fx->scaleOffset;
        }

        struct RawPort {
            entt::entity entity = entt::null;
            int idx = 0;
        };
        std::vector<RawPort> inPorts;
        std::vector<RawPort> outPorts;

        if (const auto *children = reg.try_get<ECS::Comps::Children>(entity)) {
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = state.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (!port || port->isResizeTrigger) {
                    continue;
                }
                if (port->dir == ::Bess::SimEngine::PortDirection::input) {
                    inPorts.push_back({cEnt, port->idx});
                } else {
                    outPorts.push_back({cEnt, port->idx});
                }
            }
        }
        auto byIdx = [](const RawPort &a, const RawPort &b) {
            return a.idx < b.idx;
        };
        std::ranges::sort(inPorts, byIdx);
        std::ranges::sort(outPorts, byIdx);

        const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(entity);
        const auto sym = handle ? lookupSymbolForHandle(*handle) : nullptr;
        const auto *boundary = reg.try_get<ECS::Comps::ModuleBoundary>(entity);
        const bool isTerminal =
            boundary != nullptr ||
            (handle && handle->def &&
             (handle->def->getBehaviorType() ==
                  ::Bess::SimEngine::ComponentBehaviorType::input ||
              handle->def->getBehaviorType() ==
                  ::Bess::SimEngine::ComponentBehaviorType::output));

        const size_t maxRows =
            std::max<size_t>(1, std::max(inPorts.size(), outPorts.size()));
        const glm::vec2 center{tf->position.x, tf->position.y};

        float bodyW = 48.f;
        float bodyH = 44.f;
        if (sym != nullptr) {
            bodyH = std::max(44.f, static_cast<float>(maxRows) * 20.f);
            const glm::vec2 symSz = sym->diagram.getSize();
            const float aspect =
                (symSz.x > 0.f && symSz.y > 0.f) ? (symSz.x / symSz.y) : 1.0f;
            bodyW = bodyH * aspect;
        } else if (isTerminal) {
            bodyW = std::max(68.f, std::min(140.f, drawScale.x * 0.85f));
            bodyH = std::max(28.f, static_cast<float>(maxRows) * 22.f);
        } else {
            const float minW = std::max(76.f, drawScale.x - 16.f);
            bodyW = minW;
            bodyH = std::max(44.f, (static_cast<float>(maxRows) * 22.f) + 12.f);
        }

        const float bodyLeft = center.x - (bodyW * 0.5f);
        const float bodyRight = center.x + (bodyW * 0.5f);
        const float bodyTop = center.y - (bodyH * 0.5f);

        layout.body = {
            .center = center,
            .size = {bodyW, bodyH},
            .leftEdge = bodyLeft,
            .rightEdge = bodyRight,
        };

        const float leftInsetPx = sym ? (sym->leftPinInset * bodyW) : 0.f;
        const float rightInsetPx = sym ? (sym->rightPinInset * bodyW) : 0.f;

        layout.ports.reserve(inPorts.size() + outPorts.size());
        if (!inPorts.empty()) {
            const float stepY = bodyH / static_cast<float>(inPorts.size() + 1);
            for (size_t i = 0; i < inPorts.size(); ++i) {
                const float y = bodyTop + (stepY * static_cast<float>(i + 1));
                layout.ports.push_back({
                    .entity = inPorts[i].entity,
                    .anchorPos = {bodyLeft + leftInsetPx, y},
                    .tipPos = {bodyLeft - kPinLeadLength, y},
                    .isInput = true,
                });
            }
        }
        if (!outPorts.empty()) {
            const float stepY = bodyH / static_cast<float>(outPorts.size() + 1);
            for (size_t i = 0; i < outPorts.size(); ++i) {
                const float y = bodyTop + (stepY * static_cast<float>(i + 1));
                layout.ports.push_back({
                    .entity = outPorts[i].entity,
                    .anchorPos = {bodyRight - rightInsetPx, y},
                    .tipPos = {bodyRight + kPinLeadLength, y},
                    .isInput = false,
                });
            }
        }

        return layout;
    }

    bool SchematicScene::getPortSchematicPos(const ISceneState &state,
                                             const entt::registry &reg,
                                             entt::entity portEnt,
                                             glm::vec2 &outTipPos,
                                             glm::vec2 *outParentCenter,
                                             glm::vec2 *outParentSize) {
        if (portEnt == entt::null || !reg.valid(portEnt)) {
            return false;
        }
        const auto *parent = reg.try_get<ECS::Comps::Parent>(portEnt);
        if (!parent || parent->parentId == UUID::null) {
            return false;
        }
        const entt::entity parentEnt = state.findEntity(parent->parentId);
        if (parentEnt == entt::null || !reg.valid(parentEnt)) {
            return false;
        }
        const auto layout = computeNodeLayout(state, reg, parentEnt);
        bool hasIn = false;
        bool hasOut = false;
        bool found = false;
        for (const auto &p : layout.ports) {
            hasIn = hasIn || p.isInput;
            hasOut = hasOut || !p.isInput;
            if (p.entity == portEnt) {
                outTipPos = p.tipPos;
                found = true;
            }
        }
        if (!found) {
            return false;
        }
        if (outParentCenter) {
            *outParentCenter = layout.body.center;
        }
        if (outParentSize) {
            *outParentSize = {
                layout.body.size.x + (hasIn ? kPinLeadLength : 0.f) +
                    (hasOut ? kPinLeadLength : 0.f),
                layout.body.size.y,
            };
        }
        return true;
    }

    void SchematicScene::init() {
        SchematicSymbolRegistry::instance().registerBuiltinSymbols();
        if (!m_sceneState) {
            m_sceneState = std::make_shared<ISceneState>();
            m_sceneState->init();
        }
        m_simSyncSystem.reset();
        m_hasDrawOrderCache = false;
    }

    void SchematicScene::destroy() {
        // Shared m_sceneState is owned by the backing ComponentsScene; only
        // clear view-local caches.
        m_simSyncSystem.reset();
        m_drawOrder.clear();
        m_prevSelected.clear();
        m_entityBaseZ.clear();
        m_orderedRoots.clear();
        m_schematicWireCaches.clear();
        m_schematicWireCheckedFrame.clear();
        m_schematicFrameSeq = 0;
        m_hasDrawOrderCache = false;
        m_nextDrawOrder = 1;
        m_groupSliceStride = 0.05f;
        m_imageSliceStride = 0.05f;
        m_topEntityZ = 0.f;
    }

    void SchematicScene::clear() {
        destroy();
    }

    void SchematicScene::update(TimeMs /*ts*/) {
    }

    void SchematicScene::updateDrawOrder(bool allowSelectionBoost) {
        if (!m_sceneState) {
            m_entityBaseZ.clear();
            m_orderedRoots.clear();
            m_topEntityZ = 0.f;
            m_hasDrawOrderCache = false;
            return;
        }

        auto &reg = m_sceneState->getRegistry();
        size_t rootCount = 0;
        const uint64_t fp = SceneRenderUtils::computeDrawOrderFingerprint(
            reg, allowSelectionBoost, rootCount);
        if (m_hasDrawOrderCache && fp == m_lastDrawOrderFp &&
            rootCount == m_lastDrawOrderCount) {
            return;
        }

        m_entityBaseZ.clear();
        m_orderedRoots.clear();
        m_topEntityZ = 0.f;
        m_groupSliceStride = 0.05f;
        m_imageSliceStride = 0.05f;

        auto rootView = reg.view<ECS::Comps::Transform, ECS::Comps::Id>(
            entt::exclude<ECS::Comps::Parent,
                          ECS::Comps::Connection,
                          ECS::Comps::ConnectionJoint>);

        OrderedSet<UUID> liveIds;
        liveIds.reserve(rootCount);
        std::vector<UUID> newlySelected;
        OrderedSet<UUID> currentSelected;

        for (const entt::entity entity : rootView) {
            const UUID &id = rootView.get<ECS::Comps::Id>(entity).id;
            liveIds.insert(id);
            if (!m_drawOrder.contains(id)) {
                m_drawOrder[id] = m_nextDrawOrder++;
            }
            if (allowSelectionBoost &&
                reg.all_of<ECS::Comps::Selected>(entity)) {
                currentSelected.insert(id);
                if (!m_prevSelected.contains(id)) {
                    newlySelected.push_back(id);
                }
            }
        }

        for (auto it = m_drawOrder.begin(); it != m_drawOrder.end();) {
            if (!liveIds.contains(it->first)) {
                m_drawOrder.erase(it++);
            } else {
                ++it;
            }
        }

        if (allowSelectionBoost) {
            std::ranges::sort(newlySelected, [](const UUID &a, const UUID &b) {
                return static_cast<uint64_t>(a) < static_cast<uint64_t>(b);
            });
            for (const UUID &id : newlySelected) {
                m_drawOrder[id] = m_nextDrawOrder++;
            }
            m_prevSelected = std::move(currentSelected);
        }

        struct OrderEntry {
            entt::entity entity = entt::null;
            UUID id = UUID::null;
            glm::vec2 pos{0.f};
            glm::vec2 scale{0.f};
            float storedZ = 0.f;
            float area = 0.f;
            uint64_t order = 0;
            int groupDepth = 0;
            bool isSelected = false;
        };

        std::vector<OrderEntry> groups;
        std::vector<OrderEntry> images;
        std::vector<OrderEntry> foreground;
        foreground.reserve(rootCount);

        for (const entt::entity entity : rootView) {
            const auto &tf = rootView.get<ECS::Comps::Transform>(entity);
            const UUID &id = rootView.get<ECS::Comps::Id>(entity).id;
            const bool isGroup = reg.all_of<ECS::Comps::GroupNode>(entity);
            OrderEntry entry{
                .entity = entity,
                .id = id,
                .pos = {tf.position.x, tf.position.y},
                .scale = tf.scale,
                .storedZ = tf.position.z,
                .area = std::max(0.f, tf.scale.x) * std::max(0.f, tf.scale.y),
                .order = m_drawOrder[id],
                .groupDepth = isGroup ? Groups::computeGroupDepth(
                                            *m_sceneState, reg, id)
                                      : 0,
                .isSelected = allowSelectionBoost &&
                              reg.all_of<ECS::Comps::Selected>(entity),
            };
            if (isGroup) {
                groups.push_back(entry);
            } else if (reg.all_of<ECS::Comps::ImageNode>(entity)) {
                images.push_back(entry);
            } else {
                foreground.push_back(entry);
            }
        }

        // Outer groups always render behind inner nested groups even when
        // selected so child groups remain visible and pickable.
        std::ranges::sort(groups, [](const OrderEntry &a, const OrderEntry &b) {
            return std::tuple(a.groupDepth,
                              -a.area,
                              a.isSelected ? 1 : 0,
                              a.order,
                              static_cast<uint64_t>(a.id)) <
                   std::tuple(b.groupDepth,
                              -b.area,
                              b.isSelected ? 1 : 0,
                              b.order,
                              static_cast<uint64_t>(b.id));
        });

        auto byZSelectionAndRecency = [](const OrderEntry &a,
                                         const OrderEntry &b) {
            return std::tuple(a.storedZ,
                              a.isSelected ? 1 : 0,
                              a.order,
                              static_cast<uint64_t>(a.id)) <
                   std::tuple(b.storedZ,
                              b.isSelected ? 1 : 0,
                              b.order,
                              static_cast<uint64_t>(b.id));
        };
        std::ranges::sort(images, byZSelectionAndRecency);
        std::ranges::sort(foreground, byZSelectionAndRecency);

        m_orderedRoots.reserve(groups.size() + images.size() +
                               foreground.size());
        m_entityBaseZ.reserve(groups.size() + images.size() +
                              foreground.size());

        if (!groups.empty()) {
            m_groupSliceStride = std::min(
                0.05f, kGroupZSpan / static_cast<float>(groups.size()));
            for (size_t i = 0; i < groups.size(); ++i) {
                const float z =
                    kGroupZStart + (static_cast<float>(i) * m_groupSliceStride);
                m_entityBaseZ[groups[i].entity] = z;
                m_orderedRoots.emplace_back(groups[i].entity, z);
            }
        }

        if (!images.empty()) {
            m_imageSliceStride = std::min(
                0.05f, kImageZSpan / static_cast<float>(images.size()));
            for (size_t i = 0; i < images.size(); ++i) {
                const float z =
                    kImageZStart + (static_cast<float>(i) * m_imageSliceStride);
                m_entityBaseZ[images[i].entity] = z;
                m_orderedRoots.emplace_back(images[i].entity, z);
            }
        }

        if (!foreground.empty()) {
            constexpr float kSchematicOverlapPad = 26.f;
            std::vector<SceneRenderUtils::OverlapBox> boxes;
            std::vector<uint8_t> selectedFlags;
            boxes.reserve(foreground.size());
            selectedFlags.reserve(foreground.size());
            for (const auto &entry : foreground) {
                const glm::vec2 half =
                    glm::max(glm::abs(entry.scale) * 0.5f,
                             glm::vec2(24.f, 14.f)) +
                    glm::vec2(kSchematicOverlapPad);
                boxes.push_back(
                    {.min = entry.pos - half, .max = entry.pos + half});
                selectedFlags.push_back(entry.isSelected ? 1u : 0u);
            }

            const std::vector<uint32_t> layers =
                SceneRenderUtils::assignOverlapLayers(
                    boxes, selectedFlags, allowSelectionBoost);
            for (size_t i = 0; i < foreground.size(); ++i) {
                const float z =
                    kNodeZBase + (static_cast<float>(layers[i]) * kEntityZStride);
                m_entityBaseZ[foreground[i].entity] = z;
                m_orderedRoots.emplace_back(foreground[i].entity, z);
                m_topEntityZ = std::max(m_topEntityZ, z + kEntityZStride);
            }
        }

        m_lastDrawOrderFp = fp;
        m_lastDrawOrderCount = rootCount;
        m_hasDrawOrderCache = true;
    }

    float SchematicScene::getEntityDrawZ(entt::entity entity) const {
        if (const auto it = m_entityBaseZ.find(entity);
            it != m_entityBaseZ.end()) {
            return it->second;
        }
        return 0.f;
    }

    void SchematicScene::draw(View2D &view) {
        if (!m_sceneState || !view.renderer) {
            return;
        }
        SchematicSymbolRegistry::instance().registerBuiltinSymbols();
        loadShaders(view.renderer);

        if (view.simEngine) {
            m_simSyncSystem.sync(m_sceneState->getRegistry(),
                                 *view.simEngine,
                                 m_sceneState.get());
            MonitorOps::syncMonitors(*m_sceneState, *view.simEngine);
        }

        Groups::updateAllGroupBounds(*m_sceneState,
                                     m_sceneState->getRegistry());
        updateDrawOrder(view.viewportCtx != nullptr);
        ++m_schematicFrameSeq;
        if (m_schematicFrameSeq == 0) {
            m_schematicWireCheckedFrame.clear();
            m_schematicFrameSeq = 1;
        }

        view.beginFrame(ViewportTheme::colors.background);

        auto &reg = m_sceneState->getRegistry();
        drawReg(reg, view);
        drawConnections(reg, view);
        drawJoints(reg, view);
        if (view.viewportCtx && view.viewportCtx->connDrawCtx.isActive) {
            drawConnectionPreview(view);
        }

        view.renderer->drawCustomQuad(
            {.position = {0.f, 0.f},
             .size = view.camera->getSize(),
             .zIndex = kGridZ,
             .color = {1.f, 1.f, 1.f, 1.f},
             .id = PickingId::invalid(),
             .renderPass = Core::Renderer::QuadRenderPass::Opaque},
            s_gridShader,
            {ViewportTheme::colors.gridMinorColor,
             ViewportTheme::colors.gridMajorColor,
             ViewportTheme::colors.gridAxisXColor,
             ViewportTheme::colors.gridAxisYColor},
            Core::Renderer::CustomQuadTransformMode::Screen);

        const float overlayZ = std::max(100.f, m_topEntityZ + 10.f);
        if (view.viewportCtx && view.viewportCtx->selBoxCtx.draw) {
            const auto &selBoxCtx = view.viewportCtx->selBoxCtx;
            const auto start = view.camera->toWorldPos(selBoxCtx.start);
            const auto end = view.camera->toWorldPos(selBoxCtx.end);
            const glm::vec2 size = end - start;

            Core::Renderer::QuadProps quadProps;
            quadProps.position = start + (size * 0.5f);
            quadProps.size = glm::abs(size);
            quadProps.color = ViewportTheme::colors.selectionBoxFill;
            quadProps.zIndex = overlayZ;
            quadProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            quadProps.borderColor = ViewportTheme::colors.selectionBoxBorder;
            quadProps.thickness = glm::vec4(1.f);
            quadProps.id = PickingId::invalid();
            quadProps.writePicking = false;
            view.renderer->drawQuad(quadProps);
        }

        view.endFrame();
    }

    void SchematicScene::drawReg(entt::registry &reg, View2D &view) {
        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        for (const auto &[entity, baseZ] : m_orderedRoots) {
            if (!reg.valid(entity) ||
                !reg.all_of<ECS::Comps::Transform>(entity)) {
                continue;
            }
            const auto &tf = reg.get<ECS::Comps::Transform>(entity);
            if (!reg.all_of<ECS::Comps::PortProbe>(entity) &&
                !frustum.intersectsCenterSize({tf.position.x, tf.position.y},
                                              tf.scale + glm::vec2(40.f))) {
                continue;
            }
            const bool isSelected =
                view.viewportCtx != nullptr &&
                reg.all_of<ECS::Comps::Selected>(entity);

            if (reg.all_of<ECS::Comps::SimEngineHandle>(entity)) {
                drawSimNode(reg, entity, tf, isSelected, baseZ, view);
            } else if (reg.all_of<ECS::Comps::PortProbe>(entity)) {
                drawPortProbe(
                    reg, *m_sceneState, entity, tf, isSelected, baseZ, view);
            } else if (reg.all_of<ECS::Comps::GroupNode>(entity)) {
                drawGroupNode(reg,
                              entity,
                              tf,
                              isSelected,
                              baseZ,
                              m_groupSliceStride,
                              view);
            } else if (reg.all_of<ECS::Comps::TextNode>(entity)) {
                drawTextNode(reg, entity, tf, isSelected, baseZ, view);
            } else if (reg.all_of<ECS::Comps::ImageNode>(entity)) {
                drawImageNode(reg,
                              entity,
                              tf,
                              isSelected,
                              baseZ,
                              m_imageSliceStride,
                              view);
            } else if (reg.all_of<ECS::Comps::MonitorNode>(entity)) {
                MonitorOps::drawMonitor(
                    *m_sceneState, reg, entity, tf, isSelected, baseZ, view, false);
            }
        }
    }

    void SchematicScene::drawSimNode(entt::registry &reg,
                                     entt::entity entity,
                                     const ECS::Comps::Transform & /*transform*/,
                                     bool isSelected,
                                     float baseZ,
                                     View2D &view) {
        const auto &handle = reg.get<ECS::Comps::SimEngineHandle>(entity);
        const auto *labelComp = reg.try_get<ECS::Comps::Label>(entity);
        const std::string displayName =
            (labelComp && !labelComp->text.empty())
                ? labelComp->text
                : (handle.def ? handle.def->getName() : std::string("Node"));
        const PickingId bodyPickId{.runtimeId = static_cast<uint32_t>(entity)};
        const auto &schem = ViewportTheme::schematicViewColors;

        const SchematicNodeLayout layout =
            computeNodeLayout(*m_sceneState, reg, entity);
        const BodyRect &body = layout.body;

        const auto sym = lookupSymbolForHandle(handle);
        const auto *boundary = reg.try_get<ECS::Comps::ModuleBoundary>(entity);
        const bool isInputTerm =
            (boundary &&
             boundary->role == ECS::Comps::ModuleBoundaryRole::input) ||
            (!boundary && handle.def &&
             handle.def->getBehaviorType() ==
                 ::Bess::SimEngine::ComponentBehaviorType::input);
        const bool isOutputTerm =
            (boundary &&
             boundary->role == ECS::Comps::ModuleBoundaryRole::output) ||
            (!boundary && handle.def &&
             handle.def->getBehaviorType() ==
                 ::Bess::SimEngine::ComponentBehaviorType::output);

        bool anyPortActive = false;
        const ECS::Comps::PortStateCache *firstPortState = nullptr;
        for (const auto &p : layout.ports) {
            const auto *cache =
                reg.try_get<ECS::Comps::PortStateCache>(p.entity);
            if (!firstPortState && cache) {
                firstPortState = cache;
            }
            anyPortActive = anyPortActive || isPortStateActive(cache);
        }

        // Invisible hit quad covering the symbol body for easy selection.
        Core::Renderer::QuadProps hitQuad;
        hitQuad.position = body.center;
        hitQuad.size = body.size;
        hitQuad.zIndex = baseZ;
        hitQuad.color = Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
        hitQuad.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        hitQuad.id = bodyPickId;
        view.renderer->drawQuad(hitQuad);

        const bool isWiring =
            view.viewportCtx && view.viewportCtx->connDrawCtx.isActive;
        bool drawPinLabelsInsideBody = false;

        // Draw pin leads slightly behind the filled symbol body so any inward
        // inset into curved gates (OR/NOR/XOR/XNOR) meets flush with zero gap.
        for (const auto &p : layout.ports) {
            const PickingId portPickId{
                .runtimeId = static_cast<uint32_t>(p.entity)};
            const auto *stateCache =
                reg.try_get<ECS::Comps::PortStateCache>(p.entity);
            const bool isHovered =
                reg.all_of<ECS::Comps::EntityHovered>(p.entity);

            const Renderer::Color pinColor =
                isHovered
                    ? ViewportTheme::colors.selectedComp
                    : resolveSchematicSignalColor(stateCache, true);

            // Slight alpha (< 1.0) keeps pin leads in the unified sorted
            // transparent pass right below the filled body.
            view.renderer->drawLine({
                .p0 = p.anchorPos,
                .p1 = p.tipPos,
                .thickness = isHovered ? 2.4f : 1.4f,
                .zIndex = baseZ + kPinLeadOffsetZ,
                .color = pinColor.withAlpha(0.995f),
                .id = portPickId,
            });

            // Forgiving invisible hit disc at the pin tip for effortless wiring.
            Core::Renderer::CircleProps hit;
            hit.position = p.tipPos;
            hit.radius = 6.f;
            hit.thickness = 0.f;
            hit.color = pinColor.withAlpha(0.f);
            hit.zIndex = baseZ + kPinDotOffsetZ;
            hit.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            hit.id = portPickId;
            view.renderer->drawCircle(hit);

            // Show subtle terminal tip marker only when hovered or while wiring.
            if (isHovered || isWiring) {
                Core::Renderer::CircleProps tip;
                tip.position = p.tipPos;
                tip.radius = isHovered ? 3.4f : 2.3f;
                tip.thickness = isHovered ? 0.f : 1.0f;
                tip.color = pinColor.withAlpha(isHovered ? 0.995f : 0.75f);
                tip.zIndex = baseZ + kPinDotOffsetZ;
                tip.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                tip.id = portPickId;
                view.renderer->drawCircle(tip);
            }
        }

        const Renderer::Color strokeColor =
            isSelected ? ViewportTheme::colors.selectedComp
                       : schem.componentStroke;

        if (sym != nullptr) {
            Core::Renderer::PathProps pathProps;
            pathProps.strokeColor = strokeColor;
            pathProps.fillColor = schem.componentFill;
            pathProps.strokeSize = isSelected ? 2.0f : 1.4f;
            pathProps.lineJoin = Core::Renderer::PathLineJoin::Round;
            pathProps.id = bodyPickId;
            pathProps.closePath = false;
            pathProps.zIndex = baseZ + kBodyOffsetZ;
            pathProps.position = body.center - (body.size * 0.5f);
            pathProps.scale = body.size;

            for (const auto &path : sym->diagram.getPaths()) {
                pathProps.renderFill = path.getFill();
                view.renderer->drawPath(path, pathProps);
            }

            const bool hasCustomLabel =
                handle.def && displayName != handle.def->getName();
            if (sym->showName || hasCustomLabel) {
                constexpr float kCaptionSize = 8.5f;
                const glm::vec2 sz = view.renderer->measureText(
                    displayName, {.fontSize = kCaptionSize});
                const float offY = view.renderer->textCenterOffsetY(
                    displayName, {.fontSize = kCaptionSize});
                view.renderer->drawFont(
                    displayName,
                    {
                        .position = {body.center.x - (sz.x * 0.5f),
                                     body.center.y + (body.size.y * 0.5f) +
                                         8.f + offY},
                        .fontSize = kCaptionSize,
                        .color = schem.text,
                        .zIndex = baseZ + kLabelOffsetZ,
                        .id = bodyPickId,
                    });
            }
        } else if (isInputTerm || isOutputTerm) {
            const Renderer::Color flagStroke =
                isSelected ? ViewportTheme::colors.selectedComp
                           : (anyPortActive ? schem.activeSignal
                                            : schem.componentStroke);

            Core::Renderer::PathProps pathProps;
            pathProps.strokeColor = flagStroke;
            pathProps.fillColor = schem.componentFill;
            pathProps.strokeSize = isSelected ? 2.0f : 1.4f;
            pathProps.renderFill = true;
            pathProps.lineJoin = Core::Renderer::PathLineJoin::Round;
            pathProps.id = bodyPickId;
            pathProps.closePath = false;
            pathProps.zIndex = baseZ + kBodyOffsetZ;
            pathProps.position = body.center - (body.size * 0.5f);
            pathProps.scale = body.size;

            view.renderer->drawPath(
                isInputTerm ? inputFlagPath() : outputFlagPath(), pathProps);

            std::string valueText;
            if (firstPortState) {
                valueText = formatPortState(firstPortState->state,
                                            PortStateFormat::badge);
            }
            const std::string text =
                valueText.empty()
                    ? displayName
                    : std::format("{} [{}]", displayName, valueText);

            constexpr float kTermFontSize = 8.5f;
            const glm::vec2 txtSz = view.renderer->measureText(
                text, {.fontSize = kTermFontSize});
            const float txtOffY = view.renderer->textCenterOffsetY(
                text, {.fontSize = kTermFontSize});
            const float xShift = isInputTerm ? -body.size.x * 0.06f
                                             : body.size.x * 0.06f;
            view.renderer->drawFont(
                text,
                {
                    .position = {body.center.x + xShift - (txtSz.x * 0.5f),
                                 body.center.y + txtOffY},
                    .fontSize = kTermFontSize,
                    .color = anyPortActive ? schem.activeSignal : schem.text,
                    .zIndex = baseZ + kLabelOffsetZ,
                    .id = bodyPickId,
                });
        } else {
            drawPinLabelsInsideBody = true;
            const bool isModule = reg.all_of<ECS::Comps::Module>(entity);

            Core::Renderer::QuadProps box;
            box.position = body.center;
            box.size = body.size;
            box.zIndex = baseZ + kBodyOffsetZ;
            box.color = schem.componentFill;
            box.borderColor =
                isSelected ? ViewportTheme::colors.selectedComp
                           : (isModule ? ViewportTheme::colors.moduleColor
                                       : schem.componentStroke);
            box.thickness = glm::vec4(isSelected ? 2.0f : 1.4f);
            box.radius = glm::vec4(2.f);
            box.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            box.id = bodyPickId;
            view.renderer->drawQuad(box);

            if (isModule && body.size.x > 16.f && body.size.y > 16.f) {
                Core::Renderer::QuadProps inner;
                inner.position = body.center;
                inner.size = body.size - glm::vec2(6.f, 6.f);
                inner.zIndex = baseZ + kInnerAccentOffsetZ;
                inner.color = Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
                inner.borderColor =
                    ViewportTheme::colors.moduleColor.withAlpha(0.55f);
                inner.thickness = glm::vec4(0.9f);
                inner.radius = glm::vec4(1.f);
                inner.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                inner.id = PickingId::invalid();
                inner.writePicking = false;
                view.renderer->drawQuad(inner);
            }

            constexpr float kIcFontSize = 9.f;
            const glm::vec2 txtSz = view.renderer->measureText(
                displayName, {.fontSize = kIcFontSize});
            const float txtOffY = view.renderer->textCenterOffsetY(
                displayName, {.fontSize = kIcFontSize});
            view.renderer->drawFont(
                displayName,
                {
                    .position = {body.center.x - (txtSz.x * 0.5f),
                                 body.center.y + txtOffY},
                    .fontSize = kIcFontSize,
                    .color = schem.text,
                    .zIndex = baseZ + kLabelOffsetZ,
                    .id = bodyPickId,
                });
        }

        if (drawPinLabelsInsideBody) {
            constexpr float kPinFontSize = 8.f;
            for (const auto &p : layout.ports) {
                const auto *pLbl = reg.try_get<ECS::Comps::Label>(p.entity);
                if (!pLbl || pLbl->text.empty()) {
                    continue;
                }
                const glm::vec2 lblSz = view.renderer->measureText(
                    pLbl->text, {.fontSize = kPinFontSize});
                const float offY = view.renderer->textCenterOffsetY(
                    pLbl->text, {.fontSize = kPinFontSize});
                const float lblX =
                    p.isInput ? (body.leftEdge + 4.f)
                              : (body.rightEdge - 4.f - lblSz.x);
                view.renderer->drawFont(
                    pLbl->text,
                    {
                        .position = {lblX, p.tipPos.y + offY},
                        .fontSize = kPinFontSize,
                        .color = schem.text.withAlpha(0.85f),
                        .zIndex = baseZ + kPinLabelOffsetZ,
                        .id = bodyPickId,
                    });
            }
        }
    }

    namespace {
        glm::vec2 getEntityWorldPos2D(const ISceneState &state,
                                      const entt::registry &reg,
                                      entt::entity ent) {
            glm::vec2 pos{0.f};
            int depthGuard = 0;
            while (ent != entt::null && reg.valid(ent) && depthGuard++ < 32) {
                if (const auto *tf = reg.try_get<ECS::Comps::Transform>(ent)) {
                    pos.x += tf->position.x;
                    pos.y += tf->position.y;
                }
                const auto *parent = reg.try_get<ECS::Comps::Parent>(ent);
                if (!parent || parent->parentId == UUID::null) {
                    break;
                }
                ent = state.findEntity(parent->parentId);
            }
            return pos;
        }

        template <typename TResolveEndpoint>
        bool buildSchematicWireRouteInput(const ISceneState &state,
                                          const entt::registry &reg,
                                          entt::entity connEnt,
                                          Connections::WireRouteInput &routeIn,
                                          TResolveEndpoint &&resolveEndpoint) {
            const auto *conn = reg.try_get<ECS::Comps::Connection>(connEnt);
            if (!conn) {
                return false;
            }
            const entt::entity startEnt = state.findEntity(conn->startPortId);
            const entt::entity endEnt = state.findEntity(conn->endPortId);
            if (startEnt == entt::null || endEnt == entt::null ||
                !reg.valid(startEnt) || !reg.valid(endEnt)) {
                return false;
            }

            routeIn = {};
            routeIn.mode = conn->routeMode;
            routeIn.hasCustomSegments = conn->hasCustomSegments;
            routeIn.segments = conn->segments;

            if (reg.all_of<ECS::Comps::Port>(startEnt)) {
                routeIn.hasStartBounds = SchematicScene::getPortSchematicPos(
                    state,
                    reg,
                    startEnt,
                    routeIn.startPos,
                    &routeIn.startParentPos,
                    &routeIn.startParentSize);
                if (!routeIn.hasStartBounds) {
                    routeIn.startPos = resolveEndpoint(startEnt);
                }
            } else {
                routeIn.startPos = resolveEndpoint(startEnt);
            }

            if (reg.all_of<ECS::Comps::Port>(endEnt)) {
                routeIn.hasEndBounds = SchematicScene::getPortSchematicPos(
                    state,
                    reg,
                    endEnt,
                    routeIn.endPos,
                    &routeIn.endParentPos,
                    &routeIn.endParentSize);
                if (!routeIn.hasEndBounds) {
                    routeIn.endPos = resolveEndpoint(endEnt);
                }
            } else {
                routeIn.endPos = resolveEndpoint(endEnt);
            }

            return true;
        }
    } // namespace

    glm::vec2 SchematicScene::getJointSchematicPos(const ISceneState &state,
                                                   const entt::registry &reg,
                                                   entt::entity jointEnt,
                                                   int depth) {
        if (depth >= 16 || jointEnt == entt::null || !reg.valid(jointEnt)) {
            return {0.f, 0.f};
        }
        if (const auto *joint =
                reg.try_get<ECS::Comps::ConnectionJoint>(jointEnt)) {
            const entt::entity hostEnt =
                state.findEntity(joint->hostConnectionId);
            if (hostEnt != entt::null && reg.valid(hostEnt)) {
                std::vector<glm::vec2> hostPts;
                const auto *hostConn =
                    reg.try_get<ECS::Comps::Connection>(hostEnt);
                if (hostConn &&
                    computeConnectionRoute(
                        state, reg, hostEnt, hostPts, depth + 1) &&
                    hostPts.size() >= 2) {
                    return Connections::evalRoutePoint(
                        hostPts, hostConn->routeMode, joint->segIdx, joint->t);
                }
            }
        }
        return getEntityWorldPos2D(state, reg, jointEnt);
    }

    bool SchematicScene::computeConnectionRoute(
        const ISceneState &state,
        const entt::registry &reg,
        entt::entity connEnt,
        std::vector<glm::vec2> &outPoints,
        int depth) {
        outPoints.clear();
        if (depth >= 16 || connEnt == entt::null || !reg.valid(connEnt)) {
            return false;
        }

        auto resolveEndpoint = [&](entt::entity endpointEnt) -> glm::vec2 {
            if (reg.all_of<ECS::Comps::Port>(endpointEnt)) {
                glm::vec2 tip{0.f};
                if (getPortSchematicPos(state, reg, endpointEnt, tip)) {
                    return tip;
                }
            } else if (reg.all_of<ECS::Comps::ConnectionJoint>(endpointEnt)) {
                return getJointSchematicPos(state, reg, endpointEnt, depth + 1);
            }
            return getEntityWorldPos2D(state, reg, endpointEnt);
        };

        Connections::WireRouteInput routeIn;
        if (!buildSchematicWireRouteInput(
                state, reg, connEnt, routeIn, resolveEndpoint)) {
            return false;
        }
        Connections::computeWireRoute(routeIn, outPoints);
        return outPoints.size() >= 2;
    }

    glm::vec2 SchematicScene::resolveEndpointSchematicPos(
        entt::registry &reg, entt::entity endpointEnt, int depth) {
        if (!m_sceneState || depth >= 16 || endpointEnt == entt::null ||
            !reg.valid(endpointEnt)) {
            return {0.f, 0.f};
        }
        if (reg.all_of<ECS::Comps::Port>(endpointEnt)) {
            glm::vec2 tip{0.f};
            if (getPortSchematicPos(*m_sceneState, reg, endpointEnt, tip)) {
                return tip;
            }
            const glm::vec3 fallback = Connections::getEntityWorldPos(
                *m_sceneState, reg, endpointEnt);
            return {fallback.x, fallback.y};
        }
        if (const auto *joint =
                reg.try_get<ECS::Comps::ConnectionJoint>(endpointEnt)) {
            const entt::entity hostEnt =
                m_sceneState->findEntity(joint->hostConnectionId);
            if (hostEnt != entt::null && reg.valid(hostEnt) &&
                ensureSchematicRoute(reg, hostEnt, depth + 1)) {
                const auto it = m_schematicWireCaches.find(hostEnt);
                const auto *hostConn =
                    reg.try_get<ECS::Comps::Connection>(hostEnt);
                if (it != m_schematicWireCaches.end() &&
                    it->second.points.size() >= 2 && hostConn) {
                    return Connections::evalRoutePoint(it->second.points,
                                                         hostConn->routeMode,
                                                         joint->segIdx,
                                                         joint->t);
                }
            }
            const glm::vec3 fallback = Connections::getJointWorldPos(
                *m_sceneState, reg, endpointEnt);
            return {fallback.x, fallback.y};
        }
        const glm::vec3 fallback =
            Connections::getEntityWorldPos(*m_sceneState, reg, endpointEnt);
        return {fallback.x, fallback.y};
    }

    bool SchematicScene::ensureSchematicRoute(entt::registry &reg,
                                              entt::entity connEnt,
                                              int depth) {
        if (!m_sceneState || depth >= 16 || connEnt == entt::null ||
            !reg.valid(connEnt)) {
            return false;
        }
        if (const auto checkedIt = m_schematicWireCheckedFrame.find(connEnt);
            checkedIt != m_schematicWireCheckedFrame.end() &&
            checkedIt->second == m_schematicFrameSeq) {
            const auto cacheIt = m_schematicWireCaches.find(connEnt);
            return cacheIt != m_schematicWireCaches.end() &&
                   cacheIt->second.points.size() >= 2;
        }

        const auto *conn = reg.try_get<ECS::Comps::Connection>(connEnt);
        if (!conn) {
            return false;
        }

        Connections::WireRouteInput routeIn;
        if (!buildSchematicWireRouteInput(
                *m_sceneState,
                reg,
                connEnt,
                routeIn,
                [&](entt::entity endpointEnt) {
                    return resolveEndpointSchematicPos(
                        reg, endpointEnt, depth + 1);
                })) {
            return false;
        }

        auto &cache = m_schematicWireCaches[connEnt];
        constexpr float kDirtyEps = 0.01f;
        const bool dirty =
            !cache.valid || cache.cachedMode != conn->routeMode ||
            cache.cachedHasCustomSegments != conn->hasCustomSegments ||
            cache.cachedSegments != conn->segments ||
            glm::length(cache.cachedStart - routeIn.startPos) > kDirtyEps ||
            glm::length(cache.cachedEnd - routeIn.endPos) > kDirtyEps ||
            glm::length(cache.cachedStartParentPos - routeIn.startParentPos) >
                kDirtyEps ||
            glm::length(cache.cachedEndParentPos - routeIn.endParentPos) >
                kDirtyEps ||
            glm::length(cache.cachedStartParentSize - routeIn.startParentSize) >
                kDirtyEps ||
            glm::length(cache.cachedEndParentSize - routeIn.endParentSize) >
                kDirtyEps;

        if (dirty) {
            Connections::computeWireRoute(routeIn, cache.points);
            if (!cache.points.empty()) {
                glm::vec2 mn = cache.points.front();
                glm::vec2 mx = cache.points.front();
                for (size_t i = 1; i < cache.points.size(); ++i) {
                    mn = glm::min(mn, cache.points[i]);
                    mx = glm::max(mx, cache.points[i]);
                }
                cache.boundsMin = mn - glm::vec2(12.f);
                cache.boundsMax = mx + glm::vec2(12.f);
            }
            cache.cachedStart = routeIn.startPos;
            cache.cachedEnd = routeIn.endPos;
            cache.cachedStartParentPos = routeIn.startParentPos;
            cache.cachedEndParentPos = routeIn.endParentPos;
            cache.cachedStartParentSize = routeIn.startParentSize;
            cache.cachedEndParentSize = routeIn.endParentSize;
            cache.cachedMode = conn->routeMode;
            cache.cachedHasCustomSegments = conn->hasCustomSegments;
            cache.cachedSegments = conn->segments;
            cache.valid = true;
            ++cache.routeVersion;
        }

        m_schematicWireCheckedFrame[connEnt] = m_schematicFrameSeq;
        return cache.points.size() >= 2;
    }

    void SchematicScene::drawConnections(entt::registry &reg, View2D &view) {
        if (!m_sceneState) {
            return;
        }

        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        auto connView = reg.view<ECS::Comps::Id, ECS::Comps::Connection>();
        for (const auto entity : connView) {
            if (!ensureSchematicRoute(reg, entity)) {
                continue;
            }
            auto &cache = m_schematicWireCaches[entity];
            if (!frustum.intersectsAabb(cache.boundsMin, cache.boundsMax)) {
                continue;
            }
            const auto &conn = connView.get<ECS::Comps::Connection>(entity);

            const UUID sourcePortId = conn.sourcePortId != UUID::null
                                          ? conn.sourcePortId
                                          : conn.startPortId;
            entt::entity sourceEnt = entt::null;
            if (sourcePortId != UUID::null) {
                if (cache.cachedSourceEnt != entt::null &&
                    reg.valid(cache.cachedSourceEnt)) {
                    if (const auto *srcId =
                            reg.try_get<ECS::Comps::Id>(cache.cachedSourceEnt);
                        srcId && srcId->id == sourcePortId) {
                        sourceEnt = cache.cachedSourceEnt;
                    }
                }
                if (sourceEnt == entt::null) {
                    sourceEnt = m_sceneState->findEntity(sourcePortId);
                    cache.cachedSourceEnt = sourceEnt;
                }
            }

            const bool isSelected =
                view.viewportCtx != nullptr &&
                reg.all_of<ECS::Comps::Selected>(entity);
            const auto *hoveredComp =
                reg.try_get<ECS::Comps::EntityHovered>(entity);
            const bool isHovered = hoveredComp != nullptr;
            const int32_t hoveredSegIdx =
                isHovered ? static_cast<int32_t>(hoveredComp->pickingInfo) : -1;

            Renderer::Color color =
                ViewportTheme::schematicViewColors.connection;
            if (isSelected) {
                color = ViewportTheme::colors.selectedWire;
            } else if (conn.useCustomColor) {
                color = Renderer::Color(conn.customColor);
            } else if (sourceEnt != entt::null && reg.valid(sourceEnt)) {
                color = resolveSchematicSignalColor(
                    reg.try_get<ECS::Comps::PortStateCache>(sourceEnt), false);
            }

            const float thickness = isSelected ? 2.4f : 1.6f;
            const float zIndex =
                (isSelected || isHovered) ? kWireHighlightZ : kWireZ;
            Connections::drawCachedWirePath(
                view.renderer,
                cache,
                conn.routeMode,
                color,
                thickness,
                zIndex,
                PickingId{.runtimeId = static_cast<uint32_t>(entity)},
                hoveredSegIdx,
                isSelected || isHovered);
        }

        if (m_schematicWireCaches.size() > connView.size_hint() + 64) {
            for (auto it = m_schematicWireCaches.begin();
                 it != m_schematicWireCaches.end();) {
                if (!reg.valid(it->first) ||
                    !reg.all_of<ECS::Comps::Connection>(it->first)) {
                    m_schematicWireCheckedFrame.erase(it->first);
                    m_schematicWireCaches.erase(it++);
                } else {
                    ++it;
                }
            }
        }
    }

    void SchematicScene::drawJoints(entt::registry &reg, View2D &view) {
        if (!m_sceneState || !view.renderer) {
            return;
        }

        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        auto jointView =
            reg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>();
        for (const auto entity : jointView) {
            const auto &joint =
                jointView.get<ECS::Comps::ConnectionJoint>(entity);
            const glm::vec2 worldPos =
                resolveEndpointSchematicPos(reg, entity, 0);
            if (!frustum.containsPoint(worldPos, 16.f)) {
                continue;
            }

            const bool isSelected =
                view.viewportCtx != nullptr &&
                reg.all_of<ECS::Comps::Selected>(entity);
            const bool isHovered =
                reg.all_of<ECS::Comps::EntityHovered>(entity);

            Renderer::Color dotColor =
                ViewportTheme::schematicViewColors.connection;
            if (isSelected) {
                dotColor = ViewportTheme::colors.selectedComp;
            } else if (joint.sourcePortId != UUID::null) {
                const entt::entity srcEnt =
                    m_sceneState->findEntity(joint.sourcePortId);
                if (srcEnt != entt::null && reg.valid(srcEnt)) {
                    dotColor = resolveSchematicSignalColor(
                        reg.try_get<ECS::Comps::PortStateCache>(srcEnt), false);
                }
            }

            const float radius = (isHovered || isSelected) ? 4.4f : 3.2f;
            const float jointZ =
                (isHovered || isSelected) ? kJointHighlightZ : kJointZ;

            if (isHovered || isSelected) {
                Core::Renderer::CircleProps halo;
                halo.position = worldPos;
                halo.radius = radius + 2.6f;
                halo.thickness = 0.f;
                halo.zIndex = jointZ - 0.02f;
                halo.color =
                    (isSelected ? ViewportTheme::colors.selectedComp : dotColor)
                        .withAlpha(0.24f);
                halo.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                halo.id = PickingId::invalid();
                halo.writePicking = false;
                view.renderer->drawCircle(halo);
            }

            Core::Renderer::CircleProps dot;
            dot.position = worldPos;
            dot.radius = radius;
            dot.thickness = 0.f;
            dot.zIndex = jointZ;
            dot.color = dotColor.withAlpha(0.995f);
            dot.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            dot.id = PickingId{.runtimeId = static_cast<uint32_t>(entity)};
            view.renderer->drawCircle(dot);
        }
    }

    void SchematicScene::drawConnectionPreview(View2D &view) {
        if (!view.viewportCtx || !view.renderer) {
            return;
        }
        const auto &connCtx = view.viewportCtx->connDrawCtx;
        if (!connCtx.isActive) {
            return;
        }

        Connections::WireRouteInput routeIn;
        if (connCtx.isStartOutput) {
            routeIn.startPos = connCtx.startWorldPos;
            routeIn.endPos = connCtx.endWorldPos;
            routeIn.startParentPos = connCtx.startParentPos;
            routeIn.startParentSize = connCtx.startParentSize;
            routeIn.endParentPos = connCtx.endParentPos;
            routeIn.endParentSize = connCtx.endParentSize;
            routeIn.hasStartBounds = glm::length(connCtx.startParentSize) > 0.f;
            routeIn.hasEndBounds =
                connCtx.hasHoverTarget &&
                glm::length(connCtx.endParentSize) > 0.f;
        } else {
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
        const bool hasPreviewWire = Connections::computeConnectionPreviewRoute(
            routeIn,
            connCtx.hasHoverTarget,
            connCtx.startWorldPos,
            connCtx.endWorldPos,
            previewPoints);

        Renderer::Color color = ViewportTheme::colors.ghostWire;
        if (connCtx.hasHoverTarget) {
            color = connCtx.canConnectTarget
                        ? ViewportTheme::schematicViewColors.activeSignal
                              .withAlpha(0.85f)
                        : ViewportTheme::colors.error.withAlpha(0.85f);
        }

        if (hasPreviewWire) {
            Connections::drawWirePath(view.renderer,
                                      previewPoints,
                                      routeIn.mode,
                                      color,
                                      1.8f,
                                      kGhostWireZ,
                                      PickingId::invalid());
        }

        if (connCtx.isHoveringWireForJoint) {
            Core::Renderer::CircleProps previewDot;
            previewDot.position = connCtx.endWorldPos;
            previewDot.radius = 4.0f;
            previewDot.thickness = 0.f;
            previewDot.zIndex = kJointPreviewZ;
            previewDot.color = color;
            previewDot.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            previewDot.id = PickingId::invalid();
            previewDot.writePicking = false;
            view.renderer->drawCircle(previewDot);
        }
    }

    void SchematicScene::loadShaders(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (!m_loadShaders) {
            return;
        }
        initGridShader(renderer);
        m_loadShaders = false;
    }

    void SchematicScene::initGridShader(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
        if (SchematicScene::s_gridShader != 0) {
            return;
        }
        Core::Renderer::CustomQuadShaderDesc desc;
        desc.label = "schematic_viewport_grid";
        desc.fragmentSource = GRID_SHADER;
        SchematicScene::s_gridShader = renderer->createCustomQuadShader(desc);
    }
} // namespace Bess::Core::Canvas
