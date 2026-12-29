#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/component_extension_registry.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/monitor_ops.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/settings/viewport_theme.h"
#include "common/types.h"
#include "entt/fwd.hpp"
#include "scene_render_utils.h"
#include "shaders.h"

#include <algorithm>
#include <format>
#include <tuple>

namespace Bess::Core::Canvas {
    uint32_t ComponentsScene::s_nodeShader = 0;
    uint32_t ComponentsScene::s_gridShader = 0;

    namespace {
        // Non-overlapping z bands from back to front.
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

        // Per-entity sub-element offsets stay strictly inside kEntityZStride
        // (0.10f) so overlapping components never interleave text, ports, or
        // UI.
        constexpr float kEntityHeaderTextOffsetZ = 0.010f;
        constexpr float kProbeBadgeTextOffsetZ = 0.015f;
        constexpr float kEntityCustomBodyOffsetZ = 0.016f;
        constexpr float kIndicatorGlowOffsetZ = 0.018f;
        constexpr float kIndicatorLedOffsetZ = 0.020f;
        constexpr float kIndicatorRingOffsetZ = 0.022f;
        constexpr float kIndicatorTextOffsetZ = 0.024f;
        constexpr float kPortOffsetZ = 0.030f;
        constexpr float kPortInnerOffsetZ = 0.032f;
        constexpr float kPortLabelOffsetZ = 0.034f;
        Renderer::Color
        resolvePortColor(const ECS::Comps::PortStateCache *stateCache) {
            if (!stateCache) {
                return ViewportTheme::colors.stateLow;
            }

            const auto &portState = stateCache->state;
            if (portState.signalKind ==
                ::Bess::SimEngine::SignalKind::digital) {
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

        std::vector<::Bess::SimEngine::PortState>
        collectOrderedPortStates(const ISceneState &sceneState,
                                 const entt::registry &reg,
                                 entt::entity entity,
                                 ::Bess::SimEngine::PortDirection dir) {
            const auto ports =
                SlotsV2::collectOrderedPorts(sceneState, reg, entity, dir);
            std::vector<::Bess::SimEngine::PortState> states;
            states.reserve(ports.size());
            for (const entt::entity pEnt : ports) {
                if (const auto *cache =
                        reg.try_get<ECS::Comps::PortStateCache>(pEnt)) {
                    states.push_back(cache->state);
                } else {
                    states.emplace_back();
                }
            }
            return states;
        }

        struct NodeRenderCache {
            uint64_t extRegistryVersion = 0;
            const ::Bess::SimEngine::Drivers::CompDef *cachedDef = nullptr;
            std::shared_ptr<const ComponentExtension> cachedExt;
            std::string cachedHeaderText;
            uint64_t layoutSignature = 0;
            glm::vec2 syncedScale{0.f};
            bool boundsValid = false;
        };

        struct NodePortColumns {
            size_t inRows = 0;
            size_t outRows = 0;
            float maxInLabelW = 0.f;
            float maxOutLabelW = 0.f;
        };

        uint64_t computeNodeLayoutSignature(
            const ISceneState &sceneState,
            const entt::registry &reg,
            entt::entity entity,
            const ECS::Comps::SimEngineHandle &handle,
            const ECS::Comps::Label &label,
            uint64_t extVersion) {
            uint64_t sig = extVersion;
            SceneRenderUtils::hashCombine(
                sig, reinterpret_cast<uintptr_t>(handle.def.get()));
            SceneRenderUtils::hashCombine(
                sig, SceneRenderUtils::hashStringView(label.text));
            if (const auto *children = reg.try_get<ECS::Comps::Children>(entity)) {
                SceneRenderUtils::hashCombine(sig, children->children.size());
                for (const UUID &childId : children->children) {
                    const entt::entity cEnt = sceneState.findEntity(childId);
                    if (cEnt == entt::null || !reg.valid(cEnt)) {
                        continue;
                    }
                    const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                    if (!port) {
                        continue;
                    }
                    uint64_t pHash =
                        (static_cast<uint64_t>(port->dir) << 8) |
                        (port->isResizeTrigger ? 1u : 0u);
                    if (!port->isResizeTrigger) {
                        if (const auto *pLbl =
                                reg.try_get<ECS::Comps::Label>(cEnt);
                            pLbl && !pLbl->text.empty()) {
                            SceneRenderUtils::hashCombine(
                                pHash,
                                SceneRenderUtils::hashStringView(pLbl->text));
                        }
                    }
                    SceneRenderUtils::hashCombine(sig, pHash);
                }
            }
            return sig;
        }

        NodePortColumns
        measureNodePortColumns(const ISceneState &sceneState,
                               const entt::registry &reg,
                               entt::entity entity,
                               Core::Renderer::IRenderer2D &renderer,
                               SceneRenderUtils::TextMetricCache &textCache) {
            NodePortColumns cols;
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const auto *children = reg.try_get<ECS::Comps::Children>(entity);
            if (!children) {
                return cols;
            }
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = sceneState.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (!port) {
                    continue;
                }
                const auto measurePortLabel = [&]() -> float {
                    if (port->isResizeTrigger) {
                        return 0.f;
                    }
                    if (const auto *pLbl = reg.try_get<ECS::Comps::Label>(cEnt);
                        pLbl && !pLbl->text.empty()) {
                        return textCache
                            .measureText(
                                renderer, pLbl->text, styles.slotLabelSize)
                            .x;
                    }
                    return 0.f;
                };
                if (port->dir == ::Bess::SimEngine::PortDirection::input) {
                    ++cols.inRows;
                    cols.maxInLabelW =
                        std::max(cols.maxInLabelW, measurePortLabel());
                } else if (port->dir ==
                           ::Bess::SimEngine::PortDirection::output) {
                    ++cols.outRows;
                    cols.maxOutLabelW =
                        std::max(cols.maxOutLabelW, measurePortLabel());
                }
            }
            return cols;
        }

        // Keeps SimEngine node frames and PortProbe pills sized to fit their
        // text and ports before SceneUISystem lays out controls and before
        // draw. Skips unchanged nodes using cached layout signatures.
        void syncEntityBounds(
            ISceneState &sceneState,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
            SceneRenderUtils::TextMetricCache &textCache) {
            if (!renderer) {
                return;
            }

            auto &reg = sceneState.getRegistry();
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            auto &extRegistry = ComponentExtensionRegistry::instance();
            const uint64_t extVersion = extRegistry.version();

            auto simView = reg.view<ECS::Comps::SimEngineHandle,
                                    ECS::Comps::Label,
                                    ECS::Comps::Transform>();
            for (const entt::entity entity : simView) {
                const auto &handle =
                    simView.get<ECS::Comps::SimEngineHandle>(entity);
                const auto &label = simView.get<ECS::Comps::Label>(entity);
                auto &tf = simView.get<ECS::Comps::Transform>(entity);
                auto &renderCache = reg.get_or_emplace<NodeRenderCache>(entity);

                const uint64_t sig = computeNodeLayoutSignature(
                    sceneState, reg, entity, handle, label, extVersion);
                if (renderCache.boundsValid &&
                    renderCache.layoutSignature == sig &&
                    renderCache.syncedScale == tf.scale &&
                    renderCache.extRegistryVersion == extVersion &&
                    renderCache.cachedDef == handle.def.get()) {
                    continue;
                }

                if (renderCache.extRegistryVersion != extVersion ||
                    renderCache.cachedDef != handle.def.get()) {
                    renderCache.cachedExt =
                        handle.def
                            ? extRegistry.findForCompDef(handle.def->getName())
                            : nullptr;
                    renderCache.extRegistryVersion = extVersion;
                    renderCache.cachedDef = handle.def.get();
                }

                const auto &ext = renderCache.cachedExt;
                renderCache.cachedHeaderText =
                    (ext && !ext->icon.empty())
                        ? std::format("{} {}", ext->icon, label.text)
                        : label.text;
                const float headerTextW =
                    textCache
                        .measureText(*renderer,
                                     renderCache.cachedHeaderText,
                                     styles.headerFontSize)
                        .x;
                const NodePortColumns cols = measureNodePortColumns(
                    sceneState, reg, entity, *renderer, textCache);

                const bool showOutputIndicator =
                    handle.def &&
                    handle.def->getBehaviorType() ==
                        ::Bess::SimEngine::ComponentBehaviorType::output &&
                    !(ext && ext->suppressDefaultOutputIndicators);
                const float extraBodyW = ext ? ext->minBodySize.x : 0.f;
                const float extraBodyH = ext ? ext->minBodySize.y : 0.f;
                const float minWidth = SlotsV2::computeNodeMinWidth(
                    headerTextW,
                    cols.maxInLabelW,
                    cols.maxOutLabelW,
                    cols.inRows > 0,
                    cols.outRows > 0,
                    showOutputIndicator,
                    extraBodyW);
                const float minHeight = std::max(
                    SlotsV2::computeNodeHeightForRows(std::max<size_t>(
                        1, std::max(cols.inRows, cols.outRows))),
                    styles.headerHeight + (styles.paddingY * 2.f) + extraBodyH);

                if (tf.scale.x < minWidth - 0.5f ||
                    tf.scale.y < minHeight - 0.5f) {
                    tf.scale.x = std::max(tf.scale.x, minWidth);
                    SlotsV2::relayoutNodePorts(sceneState,
                                               reg,
                                               entity,
                                               nullptr,
                                               std::max(tf.scale.y, minHeight));
                }

                renderCache.layoutSignature = sig;
                renderCache.syncedScale = tf.scale;
                renderCache.boundsValid = true;
            }

            constexpr float kProbeNameFontSize = 9.f;
            constexpr float kProbeBadgeFontSize = 8.5f;
            constexpr float kProbePillHeight = 26.f;

            auto probeView =
                reg.view<ECS::Comps::PortProbe, ECS::Comps::Transform>();
            for (const entt::entity entity : probeView) {
                const auto &probe =
                    probeView.get<ECS::Comps::PortProbe>(entity);
                const auto *label = reg.try_get<ECS::Comps::Label>(entity);
                const std::string name =
                    (label && !label->text.empty()) ? label->text : "Probe";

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
                    isAttached
                        ? reg.try_get<ECS::Comps::PortStateCache>(portEnt)
                        : nullptr;
                const std::string badgeText =
                    isAttached
                        ? (stateCache ? formatPortState(stateCache->state,
                                                        PortStateFormat::badge)
                                      : "0")
                        : "--";

                const glm::vec2 nameSize = textCache.measureText(
                    *renderer, name, kProbeNameFontSize);
                const glm::vec2 badgeSize = textCache.measureText(
                    *renderer, badgeText, kProbeBadgeFontSize);
                const float badgeWidth = std::max(20.f, badgeSize.x + 10.f);
                const float pillWidth =
                    std::max(84.f, 26.f + nameSize.x + 8.f + badgeWidth + 6.f);

                auto &tf = probeView.get<ECS::Comps::Transform>(entity);
                tf.scale = {pillWidth, kProbePillHeight};
            }

            // Size TextNode bounds to fit rendered text + padding.
            const auto &compStyles = ::Bess::Canvas::Styles::componentStyles;
            auto textView =
                reg.view<ECS::Comps::TextNode, ECS::Comps::Transform>();
            for (const entt::entity entity : textView) {
                const auto &txt = textView.get<ECS::Comps::TextNode>(entity);
                const std::string &str =
                    txt.text.empty() ? std::string("Text") : txt.text;
                const glm::vec2 sz =
                    textCache.measureText(*renderer, str, txt.fontSize);
                auto &tf = textView.get<ECS::Comps::Transform>(entity);
                tf.scale = {
                    std::max(28.f, sz.x + (compStyles.paddingX * 2.f)),
                    std::max(18.f, sz.y + (compStyles.paddingY * 2.f)),
                };
            }

            // Wrap non-empty GroupNode frames tightly around their members.
            constexpr float kGroupHeaderExtra = 22.f;
            auto groupView =
                reg.view<ECS::Comps::GroupNode, ECS::Comps::Transform>();
            for (const entt::entity entity : groupView) {
                const auto &group =
                    groupView.get<ECS::Comps::GroupNode>(entity);
                if (group.memberIds.empty()) {
                    continue;
                }
                glm::vec2 minP{std::numeric_limits<float>::max()};
                glm::vec2 maxP{std::numeric_limits<float>::lowest()};
                bool anyBounds = false;
                for (const UUID &mId : group.memberIds) {
                    const entt::entity mEnt = sceneState.findEntity(mId);
                    if (mEnt == entt::null || !reg.valid(mEnt)) {
                        continue;
                    }
                    if (const auto *mTf =
                            reg.try_get<ECS::Comps::Transform>(mEnt)) {
                        const glm::vec2 half = mTf->scale * 0.5f;
                        minP.x = std::min(minP.x, mTf->position.x - half.x);
                        minP.y = std::min(minP.y, mTf->position.y - half.y);
                        maxP.x = std::max(maxP.x, mTf->position.x + half.x);
                        maxP.y = std::max(maxP.y, mTf->position.y + half.y);
                        anyBounds = true;
                    }
                }
                if (anyBounds) {
                    minP.x -= group.padding;
                    minP.y -= (group.padding + kGroupHeaderExtra);
                    maxP.x += group.padding;
                    maxP.y += group.padding;
                    auto &tf = groupView.get<ECS::Comps::Transform>(entity);
                    const glm::vec2 center = (minP + maxP) * 0.5f;
                    tf.position = {center.x, center.y, tf.position.z};
                    tf.scale = glm::max(maxP - minP, glm::vec2(80.f, 60.f));
                }
            }
        }

        uint64_t computePixelHash(uint32_t w,
                                  uint32_t h,
                                  const std::vector<uint8_t> &bytes) {
            uint64_t hVal = 1469598103934665603ULL;
            auto mix = [&](uint64_t v) {
                hVal ^= v;
                hVal *= 1099511628211ULL;
            };
            mix(w);
            mix(h);
            mix(bytes.size());
            // Sample up to 64 evenly spaced bytes plus ends so hashing large
            // textures stays negligible per frame while catching pixel edits.
            const size_t n = bytes.size();
            if (n > 0) {
                const size_t step = std::max<size_t>(1, n / 64);
                for (size_t i = 0; i < n; i += step) {
                    mix(bytes[i]);
                }
                mix(bytes[n - 1]);
            }
            return hVal;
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
                (label && !label->text.empty()) ? label->text : "Group";
            const PickingId pickingId{static_cast<uint32_t>(entity), 0u};
            const glm::vec2 size =
                glm::max(transform.scale, glm::vec2(80.f, 60.f));
            const float z = baseZ;

            Core::Renderer::QuadProps frame;
            frame.position = {transform.position.x, transform.position.y};
            frame.size = size;
            frame.zIndex = z;
            frame.color = Core::Renderer::Color(group.color);
            frame.borderColor = isSelected
                                    ? ViewportTheme::colors.selectedComp
                                    : Core::Renderer::Color(group.borderColor);
            frame.thickness = glm::vec4(isSelected ? 1.8f : 1.2f);
            frame.radius = glm::vec4(8.f);
            frame.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            frame.id = pickingId;
            view.renderer->drawQuad(frame);

            constexpr float kHeaderH = 22.f;
            Core::Renderer::QuadProps headerBar;
            headerBar.position = {
                transform.position.x,
                transform.position.y - (size.y * 0.5f) + (kHeaderH * 0.5f),
            };
            headerBar.size = {size.x - 2.f, kHeaderH};
            headerBar.zIndex = z + (sliceStride * 0.2f);
            headerBar.color =
                Core::Renderer::Color(group.borderColor).withAlpha(0.24f);
            headerBar.radius = glm::vec4(7.f, 7.f, 0.f, 0.f);
            headerBar.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            headerBar.id = pickingId;
            view.renderer->drawQuad(headerBar);

            constexpr float kFontSize = 10.f;
            const float textOffY = view.renderer->textCenterOffsetY(
                title, {.fontSize = kFontSize});
            view.renderer->drawFont(
                title,
                {
                    .position =
                        {
                            transform.position.x - (size.x * 0.5f) + 10.f,
                            headerBar.position.y + textOffY,
                        },
                    .fontSize = kFontSize,
                    .color = ViewportTheme::colors.text,
                    .zIndex = z + (sliceStride * 0.4f),
                    .id = pickingId,
                });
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
            const float z = baseZ;

            Core::Renderer::QuadProps bg;
            bg.position = {transform.position.x, transform.position.y};
            bg.size = size;
            bg.zIndex = z;
            bg.color = isSelected
                           ? ViewportTheme::colors.componentBG.withAlpha(0.85f)
                           : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
            bg.borderColor = isSelected
                                 ? ViewportTheme::colors.selectedComp
                                 : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
            bg.thickness = glm::vec4(isSelected ? 1.2f : 0.f);
            bg.radius = glm::vec4(4.f);
            bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            bg.id = pickingId;
            view.renderer->drawQuad(bg);

            const glm::vec2 textSz =
                view.renderer->measureText(str, {.fontSize = txt.fontSize});
            const float textOffY = view.renderer->textCenterOffsetY(
                str, {.fontSize = txt.fontSize});
            const Core::Renderer::Color textColor =
                txt.useThemeColor ? ViewportTheme::colors.text
                                  : Core::Renderer::Color(txt.color);

            view.renderer->drawFont(
                str,
                {
                    .position =
                        {
                            transform.position.x - (textSz.x * 0.5f),
                            transform.position.y + textOffY,
                        },
                    .fontSize = txt.fontSize,
                    .color = textColor,
                    .zIndex = z + kEntityHeaderTextOffsetZ,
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
            const float z = baseZ;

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
                const uint64_t h =
                    computePixelHash(img.width, img.height, px->rgba8);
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
                props.zIndex = z;
                props.color = Core::Renderer::Color(1.f, 1.f, 1.f, 1.f);
                props.texture = texHandle;
                props.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                props.id = bodyId;
                view.renderer->drawQuad(props);
            } else {
                Core::Renderer::QuadProps bg;
                bg.position = {transform.position.x, transform.position.y};
                bg.size = size;
                bg.zIndex = z;
                bg.color = ViewportTheme::colors.componentBG;
                bg.borderColor = isSelected
                                     ? ViewportTheme::colors.selectedComp
                                     : ViewportTheme::colors.componentBorder;
                bg.thickness = glm::vec4(1.2f);
                bg.radius = glm::vec4(4.f);
                bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                bg.id = bodyId;
                view.renderer->drawQuad(bg);

                const glm::vec2 half = size * 0.5f;
                const glm::vec2 inset =
                    glm::vec2(std::min(half.x, half.y) * 0.25f);
                const Core::Renderer::Color crossCol =
                    ViewportTheme::colors.componentBorder;
                view.renderer->drawLine({
                    .p0 = {transform.position.x - half.x + inset.x,
                           transform.position.y - half.y + inset.y},
                    .p1 = {transform.position.x + half.x - inset.x,
                           transform.position.y + half.y - inset.y},
                    .thickness = 1.5f,
                    .zIndex = z + (sliceStride * 0.2f),
                    .color = crossCol,
                    .id = bodyId,
                });
                view.renderer->drawLine({
                    .p0 = {transform.position.x + half.x - inset.x,
                           transform.position.y - half.y + inset.y},
                    .p1 = {transform.position.x - half.x + inset.x,
                           transform.position.y + half.y - inset.y},
                    .thickness = 1.5f,
                    .zIndex = z + (sliceStride * 0.2f),
                    .color = crossCol,
                    .id = bodyId,
                });
            }

            if (isSelected) {
                Core::Renderer::QuadProps outline;
                outline.position = {transform.position.x, transform.position.y};
                outline.size = size;
                outline.zIndex = z + (sliceStride * 0.4f);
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
                    handle.zIndex = z + (sliceStride * 0.6f);
                    handle.color = ViewportTheme::colors.componentBG;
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

        void drawOutputIndicators(entt::registry &reg,
                                  const ISceneState &sceneState,
                                  entt::entity entity,
                                  const glm::vec3 &nodePos,
                                  const glm::vec2 &nodeScale,
                                  View2D &view) {
            const auto *children = reg.try_get<ECS::Comps::Children>(entity);
            if (!children || children->children.empty()) {
                return;
            }

            const PickingId nodePickId{.runtimeId =
                                           static_cast<uint32_t>(entity)};
            const float baseZ = nodePos.z;
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const float indX =
                nodePos.x + (nodeScale.x * 0.5f) - styles.paddingX - 7.5f;

            for (const UUID &childId : children->children) {
                const entt::entity childEnt = sceneState.findEntity(childId);
                if (childEnt == entt::null || !reg.valid(childEnt)) {
                    continue;
                }

                const auto *port = reg.try_get<ECS::Comps::Port>(childEnt);
                const auto *childTf =
                    reg.try_get<ECS::Comps::Transform>(childEnt);
                if (!port || !childTf || port->isResizeTrigger ||
                    port->idx < 0 ||
                    port->dir != ::Bess::SimEngine::PortDirection::input ||
                    port->kind != ::Bess::SimEngine::SignalKind::digital) {
                    continue;
                }

                const auto *stateCache =
                    reg.try_get<ECS::Comps::PortStateCache>(childEnt);
                const glm::vec2 indPos{indX, nodePos.y + childTf->position.y};

                const Renderer::Color ledColor = resolvePortColor(stateCache);
                const bool isHigh =
                    stateCache && stateCache->state.getLogicState() ==
                                      ::Bess::SimEngine::LogicState::high;
                if (isHigh) {
                    Core::Renderer::CircleProps glowProps;
                    glowProps.position = indPos;
                    glowProps.radius = 10.f;
                    glowProps.thickness = 0.f;
                    glowProps.zIndex = baseZ + kIndicatorGlowOffsetZ;
                    glowProps.color = ledColor.withAlpha(0.24f);
                    glowProps.renderPass =
                        Core::Renderer::QuadRenderPass::Transparent;
                    glowProps.id = PickingId::invalid();
                    glowProps.writePicking = false;
                    view.renderer->drawCircle(glowProps);
                }

                Core::Renderer::CircleProps ledProps;
                ledProps.position = indPos;
                ledProps.radius = 6.5f;
                ledProps.thickness = 0.f;
                ledProps.zIndex = baseZ + kIndicatorLedOffsetZ;
                ledProps.color = ledColor;
                ledProps.renderPass =
                    Core::Renderer::QuadRenderPass::Transparent;
                ledProps.id = PickingId::invalid();
                ledProps.writePicking = false;
                view.renderer->drawCircle(ledProps);

                Core::Renderer::CircleProps ringProps;
                ringProps.position = indPos;
                ringProps.radius = 7.2f;
                ringProps.thickness = 1.f;
                ringProps.zIndex = baseZ + kIndicatorRingOffsetZ;
                ringProps.color = ViewportTheme::colors.componentBorder;
                ringProps.renderPass =
                    Core::Renderer::QuadRenderPass::Transparent;
                ringProps.id = PickingId::invalid();
                ringProps.writePicking = false;
                view.renderer->drawCircle(ringProps);

                const std::string badgeText =
                    stateCache ? formatPortState(stateCache->state,
                                                 PortStateFormat::badge)
                               : "0";
                constexpr float kLedFontSize = 8.f;
                const glm::vec2 txtSize = view.renderer->measureText(
                    badgeText, {.fontSize = kLedFontSize});
                const float txtOffY = view.renderer->textCenterOffsetY(
                    badgeText, {.fontSize = kLedFontSize});
                view.renderer->drawFont(
                    badgeText,
                    {
                        .position = {indPos.x - (txtSize.x * 0.5f),
                                     indPos.y + txtOffY},
                        .fontSize = kLedFontSize,
                        .color = isHigh ? ViewportTheme::colors.background
                                        : ViewportTheme::colors.text,
                        .zIndex = baseZ + kIndicatorTextOffsetZ,
                        .id = nodePickId,
                    });
            }
        }

        Renderer::Color
        mixColor(const Renderer::Color &a, const Renderer::Color &b, float t) {
            return Renderer::Color(a.r + ((b.r - a.r) * t),
                                   a.g + ((b.g - a.g) * t),
                                   a.b + ((b.b - a.b) * t),
                                   a.a + ((b.a - a.a) * t));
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
                (label && !label->text.empty()) ? label->text : "Probe";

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
            const bool isDigital = isAttached && stateCache &&
                                   stateCache->state.signalKind ==
                                       ::Bess::SimEngine::SignalKind::digital;
            const bool isHigh =
                isDigital && stateCache->state.getLogicState() ==
                                 ::Bess::SimEngine::LogicState::high;
            const bool isLow =
                isDigital && stateCache->state.getLogicState() ==
                                 ::Bess::SimEngine::LogicState::low;
            const bool isHighZ =
                isDigital && stateCache->state.getLogicState() ==
                                 ::Bess::SimEngine::LogicState::high_z;
            const bool isUnknown =
                isDigital && stateCache->state.getLogicState() ==
                                 ::Bess::SimEngine::LogicState::unknown;

            const std::string badgeText =
                isAttached
                    ? (stateCache ? formatPortState(stateCache->state,
                                                    PortStateFormat::badge)
                                  : "0")
                    : "--";
            const Renderer::Color accentColor =
                isAttached ? resolvePortColor(stateCache)
                           : ViewportTheme::colors.componentBorder;

            constexpr float kNameFontSize = 9.f;
            constexpr float kBadgeFontSize = 8.5f;
            const glm::vec2 badgeSize = view.renderer->measureText(
                badgeText, {.fontSize = kBadgeFontSize});

            const float badgeWidth = std::max(20.f, badgeSize.x + 10.f);
            const float pillHeight =
                transform.scale.y > 0.f ? transform.scale.y : 26.f;
            const float pillWidth =
                transform.scale.x > 0.f
                    ? transform.scale.x
                    : std::max(84.f,
                               26.f +
                                   view.renderer
                                       ->measureText(
                                           name, {.fontSize = kNameFontSize})
                                       .x +
                                   8.f + badgeWidth + 6.f);

            const glm::vec3 pos{
                transform.position.x, transform.position.y, baseZ};
            const PickingId bodyPickId{
                .runtimeId = static_cast<uint32_t>(entity),
                .info = 0,
            };
            const PickingId anchorPickId{
                .runtimeId = static_cast<uint32_t>(entity),
                .info = ECS::PickingTags::kProbeAnchorInfo,
            };

            const auto *hoveredComp =
                reg.try_get<ECS::Comps::EntityHovered>(entity);
            const bool anchorHovered =
                hoveredComp &&
                hoveredComp->pickingInfo == ECS::PickingTags::kProbeAnchorInfo;

            Renderer::Color cardBorderColor =
                ViewportTheme::colors.componentBorder;
            float cardBorderThickness = 1.1f;
            if (isSelected) {
                cardBorderColor = ViewportTheme::colors.selectedComp;
                cardBorderThickness = 1.6f;
            } else if (isHigh) {
                cardBorderColor =
                    ViewportTheme::colors.stateHigh.withAlpha(0.80f);
                cardBorderThickness = 1.2f;
            }

            Core::Renderer::QuadProps cardProps;
            cardProps.position = {pos.x, pos.y};
            cardProps.size = {pillWidth, pillHeight};
            cardProps.zIndex = pos.z;
            cardProps.color = ViewportTheme::colors.componentBG;
            cardProps.borderColor = cardBorderColor;
            cardProps.thickness = glm::vec4(cardBorderThickness);
            cardProps.radius = glm::vec4(6.f);
            cardProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            cardProps.id = bodyPickId;
            view.renderer->drawQuad(cardProps);

            const float leftEdge = pos.x - (pillWidth * 0.5f);
            const float rightEdge = pos.x + (pillWidth * 0.5f);

            // Subtle divider separating the attach socket from the label.
            Core::Renderer::QuadProps sepProps;
            sepProps.position = {leftEdge + 20.f, pos.y};
            sepProps.size = {1.f, 13.f};
            sepProps.zIndex = pos.z + kEntityHeaderTextOffsetZ;
            sepProps.color =
                ViewportTheme::colors.componentBorder.withAlpha(0.45f);
            sepProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            sepProps.id = PickingId::invalid();
            sepProps.writePicking = false;
            view.renderer->drawQuad(sepProps);

            const float nameOffY = view.renderer->textCenterOffsetY(
                name, {.fontSize = kNameFontSize});
            view.renderer->drawFont(
                name,
                {
                    .position = {leftEdge + 26.f, pos.y + nameOffY},
                    .fontSize = kNameFontSize,
                    .color = ViewportTheme::colors.text,
                    .zIndex = pos.z + kEntityHeaderTextOffsetZ,
                    .id = bodyPickId,
                });

            Renderer::Color badgeFill = ViewportTheme::colors.background;
            Renderer::Color badgeBorder = ViewportTheme::colors.componentBorder;
            Renderer::Color badgeTextColor = ViewportTheme::colors.text;
            if (!isAttached) {
                badgeBorder =
                    ViewportTheme::colors.componentBorder.withAlpha(0.60f);
                badgeTextColor = ViewportTheme::colors.text.withAlpha(0.55f);
            } else if (isHigh) {
                badgeFill = ViewportTheme::colors.stateHigh;
                badgeBorder = ViewportTheme::colors.stateHigh;
                badgeTextColor = ViewportTheme::colors.background;
            } else if (isHighZ || isUnknown) {
                badgeFill = accentColor.withAlpha(0.24f);
                badgeBorder = accentColor;
                badgeTextColor = ViewportTheme::colors.text;
            }

            const glm::vec2 badgeCenter{rightEdge - 6.f - (badgeWidth * 0.5f),
                                        pos.y};
            Core::Renderer::QuadProps badgeProps;
            badgeProps.position = badgeCenter;
            badgeProps.size = {badgeWidth, 16.f};
            badgeProps.zIndex = pos.z + kEntityHeaderTextOffsetZ;
            badgeProps.color = badgeFill;
            badgeProps.borderColor = badgeBorder;
            badgeProps.thickness = glm::vec4(1.f);
            badgeProps.radius = glm::vec4(4.f);
            badgeProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            badgeProps.id = PickingId::invalid();
            badgeProps.writePicking = false;
            view.renderer->drawQuad(badgeProps);

            const float badgeOffY = view.renderer->textCenterOffsetY(
                badgeText, {.fontSize = kBadgeFontSize});
            view.renderer->drawFont(
                badgeText,
                {
                    .position = {badgeCenter.x - (badgeSize.x * 0.5f),
                                 badgeCenter.y + badgeOffY},
                    .fontSize = kBadgeFontSize,
                    .color = badgeTextColor,
                    .zIndex = pos.z + kProbeBadgeTextOffsetZ,
                    .id = bodyPickId,
                });

            // Inset left attach socket styled like a regular port so users can
            // drag directly from the probe to any port.
            const glm::vec2 anchorPos{leftEdge + 11.f, pos.y};
            const float anchorZ = pos.z + kPortOffsetZ;
            const float anchorRadius = anchorHovered ? 4.8f : 4.0f;

            Renderer::Color socketColor = ViewportTheme::colors.componentBorder;
            if (isAttached) {
                if (isHigh) {
                    socketColor = ViewportTheme::colors.stateHigh;
                } else if (isHighZ || isUnknown) {
                    socketColor = accentColor;
                } else if (isLow) {
                    socketColor =
                        mixColor(ViewportTheme::colors.componentBorder,
                                 ViewportTheme::colors.stateHigh,
                                 0.45f);
                } else {
                    socketColor = accentColor;
                }
            }

            Core::Renderer::CircleProps hitProps;
            hitProps.position = anchorPos;
            hitProps.radius = anchorRadius + 2.0f;
            hitProps.thickness = 0.f;
            hitProps.color = socketColor.withAlpha(0.f);
            hitProps.zIndex = anchorZ;
            hitProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            hitProps.id = anchorPickId;
            view.renderer->drawCircle(hitProps);

            Core::Renderer::CircleProps ringProps;
            ringProps.position = anchorPos;
            ringProps.radius = anchorRadius;
            ringProps.thickness = 1.3f;
            ringProps.color = anchorHovered ? ViewportTheme::colors.selectedComp
                                            : socketColor;
            ringProps.zIndex = anchorZ;
            ringProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            ringProps.id = anchorPickId;
            view.renderer->drawCircle(ringProps);

            if (isAttached) {
                Core::Renderer::CircleProps dotProps;
                dotProps.position = anchorPos;
                dotProps.radius = 1.9f;
                dotProps.thickness = 0.f;
                dotProps.color = socketColor;
                dotProps.zIndex = pos.z + kPortInnerOffsetZ;
                dotProps.renderPass =
                    Core::Renderer::QuadRenderPass::Transparent;
                dotProps.id = anchorPickId;
                view.renderer->drawCircle(dotProps);

                Renderer::Color leaderColor = ViewportTheme::colors.wire;
                if (isHigh) {
                    leaderColor =
                        ViewportTheme::colors.stateHigh.withAlpha(0.85f);
                } else if (isLow) {
                    leaderColor =
                        mixColor(ViewportTheme::colors.componentBorder,
                                 ViewportTheme::colors.stateHigh,
                                 0.35f)
                            .withAlpha(0.80f);
                } else if (isHighZ || isUnknown) {
                    leaderColor = accentColor.withAlpha(0.85f);
                }

                const glm::vec3 targetPos3 =
                    ConnectionsV2::getEntityWorldPos(sceneState, reg, portEnt);
                const glm::vec2 p1{targetPos3.x, targetPos3.y};
                const glm::vec2 c1 =
                    glm::mix(anchorPos, glm::vec2(p1.x, anchorPos.y), 0.35f);
                const glm::vec2 c2 =
                    glm::mix(glm::vec2(p1.x, anchorPos.y), p1, 0.65f);
                const std::vector<glm::vec2> leaderPts{anchorPos, c1, c2, p1};
                ConnectionsV2::drawWirePath(view.renderer,
                                            leaderPts,
                                            ECS::Comps::WireRouteMode::bezier,
                                            leaderColor,
                                            1.5f,
                                            kProbeLeaderZ,
                                            PickingId::invalid());
            }
        }
    } // namespace

    ComponentsScene::ComponentsScene()
        : m_textCache(std::make_unique<SceneRenderUtils::TextMetricCache>()) {
    }

    ComponentsScene::~ComponentsScene() = default;

    void ComponentsScene::init() {
        if (!m_sceneState) {
            m_sceneState = std::make_shared<ISceneState>();
            m_sceneState->init();
        }
        m_simSyncSystem.reset();
        m_hasDrawOrderCache = false;
        if (m_textCache) {
            m_textCache->clear();
        }
        m_uiSystem.init(m_sceneState);
    }

    void ComponentsScene::destroy() {
        m_uiSystem.destroy();
        m_simSyncSystem.reset();
        m_drawOrder.clear();
        m_prevSelected.clear();
        m_entityBaseZ.clear();
        m_orderedRoots.clear();
        m_nextDrawOrder = 1;
        m_groupSliceStride = 0.05f;
        m_imageSliceStride = 0.05f;
        m_topEntityZ = 0.f;
        m_hasDrawOrderCache = false;
        if (m_textCache) {
            m_textCache->clear();
        }
    }

    void ComponentsScene::clear() {
        if (m_sceneState) {
            m_sceneState->clear();
        }
        m_simSyncSystem.reset();
        m_drawOrder.clear();
        m_prevSelected.clear();
        m_entityBaseZ.clear();
        m_orderedRoots.clear();
        m_nextDrawOrder = 1;
        m_groupSliceStride = 0.05f;
        m_imageSliceStride = 0.05f;
        m_topEntityZ = 0.f;
        m_hasDrawOrderCache = false;
        if (m_textCache) {
            m_textCache->clear();
        }
        m_uiSystem.init(m_sceneState);
    }

    void ComponentsScene::update(TimeMs ts) {
        m_uiSystem.update(ts);
    }

    void ComponentsScene::updateDrawOrder(bool allowSelectionBoost) {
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
            bool isSelected = false;
        };

        std::vector<OrderEntry> groups;
        std::vector<OrderEntry> images;
        std::vector<OrderEntry> foreground;
        foreground.reserve(rootCount);

        for (const entt::entity entity : rootView) {
            const auto &tf = rootView.get<ECS::Comps::Transform>(entity);
            const UUID &id = rootView.get<ECS::Comps::Id>(entity).id;
            OrderEntry entry{
                .entity = entity,
                .id = id,
                .pos = {tf.position.x, tf.position.y},
                .scale = tf.scale,
                .storedZ = tf.position.z,
                .area = std::max(0.f, tf.scale.x) * std::max(0.f, tf.scale.y),
                .order = m_drawOrder[id],
                .isSelected = allowSelectionBoost &&
                              reg.all_of<ECS::Comps::Selected>(entity),
            };
            if (reg.all_of<ECS::Comps::GroupNode>(entity)) {
                groups.push_back(entry);
            } else if (reg.all_of<ECS::Comps::ImageNode>(entity)) {
                images.push_back(entry);
            } else {
                foreground.push_back(entry);
            }
        }

        std::ranges::sort(groups, [](const OrderEntry &a, const OrderEntry &b) {
            return std::tuple(a.isSelected ? 1 : 0,
                              -a.area,
                              a.order,
                              static_cast<uint64_t>(a.id)) <
                   std::tuple(b.isSelected ? 1 : 0,
                              -b.area,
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
            constexpr float kOverlapPad = 14.f;
            std::vector<SceneRenderUtils::OverlapBox> boxes;
            std::vector<uint8_t> selectedFlags;
            boxes.reserve(foreground.size());
            selectedFlags.reserve(foreground.size());
            for (const auto &entry : foreground) {
                const glm::vec2 half =
                    glm::max(glm::abs(entry.scale) * 0.5f,
                             glm::vec2(24.f, 14.f)) +
                    glm::vec2(kOverlapPad);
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

    float ComponentsScene::getEntityDrawZ(entt::entity entity) const {
        if (const auto it = m_entityBaseZ.find(entity);
            it != m_entityBaseZ.end()) {
            return it->second;
        }
        return 0.f;
    }

    void ComponentsScene::draw(View2D &view) {
        loadShaders(view.renderer);

        if (m_textCache) {
            m_textCache->beginFrame(view.camera);
        }

        if (m_sceneState && view.simEngine) {
            m_simSyncSystem.sync(m_sceneState->getRegistry(),
                                 *view.simEngine,
                                 m_sceneState.get());
            MonitorOps::syncMonitors(*m_sceneState, *view.simEngine);
        }

        if (m_sceneState && view.renderer) {
            syncEntityBounds(*m_sceneState, view.renderer, *m_textCache);
            updateDrawOrder(view.viewportCtx != nullptr);
            m_uiSystem.syncEntities(*m_sceneState,
                                    m_uuid,
                                    m_simSyncSystem.getLastSyncedRevision(),
                                    view.renderer,
                                    &m_entityBaseZ);
        } else if (m_sceneState) {
            updateDrawOrder(view.viewportCtx != nullptr);
        }

        view.beginFrame(ViewportTheme::colors.background);

        drawReg(m_sceneState->getRegistry(), view);
        if (m_sceneState) {
            m_uiSystem.drawMounted(*m_sceneState, view);
        }
        drawConnections(m_sceneState->getRegistry(), view);
        drawJoints(m_sceneState->getRegistry(), view);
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

#ifdef false
        if (view.viewportCtx) {
            view.renderer->drawFont(
                std::format("{}",
                            view.viewportCtx->inputCtx.pickingId.runtimeId),
                {
                    .position = glm::vec3(-100.f, -100.f, 2.f),
                    .color = ViewportTheme::colors.text,
                    .zIndex = overlayZ,
                });

            if (view.viewportCtx->isFocused) {
                view.renderer->drawFont(
                    std::format("{}", m_uuid),
                    {
                        .position = glm::vec3(-100.f, -150.f, 2.f),
                        .color = ViewportTheme::colors.text,
                        .zIndex = overlayZ,
                    });
            }
        }
#endif

        if (view.viewportCtx && view.viewportCtx->selBoxCtx.draw) {
            const auto &selBoxCtx = view.viewportCtx->selBoxCtx;
            const auto start = view.camera->toWorldPos(selBoxCtx.start);
            const auto end = view.camera->toWorldPos(selBoxCtx.end);

            const glm::vec2 size = end - start;
            const auto pos = start + (size / 2.f);

            Core::Renderer::QuadProps quadProps;
            quadProps.position = pos;
            quadProps.size = glm::abs(size);
            quadProps.color = ViewportTheme::colors.selectionBoxFill;
            quadProps.zIndex = overlayZ;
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
        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        for (const auto &[entity, baseZ] : m_orderedRoots) {
            if (!reg.valid(entity) ||
                !reg.all_of<ECS::Comps::Transform>(entity)) {
                continue;
            }
            const auto &transform = reg.get<ECS::Comps::Transform>(entity);
            // Exempt probes because their leader line can enter the viewport
            // even if the pill itself sits off-screen.
            if (!reg.all_of<ECS::Comps::PortProbe>(entity) &&
                !frustum.intersectsCenterSize(
                    {transform.position.x, transform.position.y},
                    transform.scale)) {
                continue;
            }
            drawEntity(reg, entity, transform, view, glm::vec3(0.f), baseZ);
        }
    }

    void ComponentsScene::drawConnections(entt::registry &reg, View2D &view) {
        if (!m_sceneState) {
            return;
        }

        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        auto connView = reg.view<ECS::Comps::Id, ECS::Comps::Connection>();
        for (const auto entity : connView) {
            if (!ConnectionsV2::ensureConnectionRoute(
                    *m_sceneState, reg, entity)) {
                continue;
            }

            const auto &conn = connView.get<ECS::Comps::Connection>(entity);
            auto &cache = reg.get<ECS::Comps::ConnectionRouteCache>(entity);
            if (!frustum.intersectsAabb(cache.boundsMin, cache.boundsMax)) {
                continue;
            }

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

            const bool isSelected = view.viewportCtx != nullptr &&
                                    reg.all_of<ECS::Comps::Selected>(entity);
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

            const float thickness = isSelected ? 3.2f : 2.4f;
            const float zIndex =
                (isSelected || isHovered) ? kWireHighlightZ : kWireZ;
            ConnectionsV2::drawCachedWirePath(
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
    }

    void ComponentsScene::drawJoints(entt::registry &reg, View2D &view) {
        if (!m_sceneState || !view.renderer) {
            return;
        }

        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        constexpr float kJointDiamondRotRad = 0.7853981633974483f; // 45 deg
        auto jointView =
            reg.view<ECS::Comps::Id, ECS::Comps::ConnectionJoint>();
        for (const auto entity : jointView) {
            const auto &joint =
                jointView.get<ECS::Comps::ConnectionJoint>(entity);
            const glm::vec3 worldPos3 =
                ConnectionsV2::getJointWorldPos(*m_sceneState, reg, entity);
            if (!frustum.containsPoint({worldPos3.x, worldPos3.y}, 16.f)) {
                continue;
            }

            const bool isSelected = view.viewportCtx != nullptr &&
                                    reg.all_of<ECS::Comps::Selected>(entity);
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
            const float jointZ =
                (isHovered || isSelected) ? kJointHighlightZ : kJointZ;

            if (isHovered || isSelected) {
                Core::Renderer::QuadProps haloProps;
                haloProps.position = {worldPos3.x, worldPos3.y};
                haloProps.size = {side + 5.f, side + 5.f};
                haloProps.rotation = kJointDiamondRotRad;
                haloProps.zIndex = jointZ - 0.02f;
                haloProps.color =
                    (isSelected ? ViewportTheme::colors.selectedComp
                                : fillColor)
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
            diamondProps.renderPass =
                Core::Renderer::QuadRenderPass::Transparent;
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
            routeIn.hasStartBounds = glm::length(connCtx.startParentSize) > 0.f;
            routeIn.hasEndBounds = connCtx.hasHoverTarget &&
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
            routeIn.hasStartBounds = connCtx.hasHoverTarget &&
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

        // Keep ghost preview below connected wires, joints, and components so
        // GPU picking always hits the target port, joint, or wire segment.
        ConnectionsV2::drawWirePath(view.renderer,
                                    previewPoints,
                                    routeIn.mode,
                                    color,
                                    2.5f,
                                    kGhostWireZ,
                                    PickingId::invalid());

        if (connCtx.isHoveringWireForJoint) {
            constexpr float kJointDiamondRotRad = 0.7853981633974483f;
            Core::Renderer::QuadProps previewJoint;
            previewJoint.position = connCtx.endWorldPos;
            previewJoint.size = {8.5f, 8.5f};
            previewJoint.rotation = kJointDiamondRotRad;
            previewJoint.zIndex = kJointPreviewZ;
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
                                     const glm::vec3 &parentPos,
                                     float baseZ) {
        const bool isSelected = view.viewportCtx != nullptr &&
                                reg.all_of<ECS::Comps::Selected>(entity);

        if (const auto *handle =
                reg.try_get<ECS::Comps::SimEngineHandle>(entity)) {
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const auto &label = reg.get<ECS::Comps::Label>(entity);

            const auto pickingId = PickingId{.runtimeId = (uint32_t)entity};
            const glm::vec3 pos{
                transform.position.x + parentPos.x,
                transform.position.y + parentPos.y,
                baseZ,
            };

            glm::vec2 drawScale = transform.scale;
            if (const auto *fx =
                    reg.try_get<ECS::Comps::VisualEffect>(entity)) {
                drawScale += fx->scaleOffset;
            }

            const auto *renderCache = reg.try_get<NodeRenderCache>(entity);
            const std::shared_ptr<const ComponentExtension> ext =
                renderCache
                    ? renderCache->cachedExt
                    : (handle->def
                           ? ComponentExtensionRegistry::instance()
                                 .findForCompDef(handle->def->getName())
                           : nullptr);

            const Renderer::Color headerColor =
                reg.any_of<ECS::Comps::Module, ECS::Comps::ModuleBoundary>(
                    entity)
                    ? ViewportTheme::colors.moduleColor
                    : (handle->def ? ViewportTheme::getCompHeaderColor(
                                         handle->def->getGroupName())
                                   : Core::Renderer::Colors::gold);
            paintNodeBg(
                pickingId, pos, drawScale, view, isSelected, headerColor);

            const std::string fallbackHeader =
                (renderCache && !renderCache->cachedHeaderText.empty())
                    ? std::string{}
                    : ((ext && !ext->icon.empty())
                           ? std::format("{} {}", ext->icon, label.text)
                           : label.text);
            const std::string_view headerText =
                (renderCache && !renderCache->cachedHeaderText.empty())
                    ? std::string_view(renderCache->cachedHeaderText)
                    : std::string_view(fallbackHeader);
            const float headerCenterY =
                m_textCache ? m_textCache->textCenterOffsetY(
                                  *view.renderer,
                                  headerText,
                                  styles.headerFontSize)
                            : view.renderer->textCenterOffsetY(
                                  headerText,
                                  {.fontSize = styles.headerFontSize});
            const auto labelPos =
                pos + glm::vec3(-drawScale / 2.f, kEntityHeaderTextOffsetZ) +
                glm::vec3(
                    styles.paddingX,
                    styles.paddingY + (styles.headerFontSize / 2.f) +
                        headerCenterY,
                    0.f);
            view.renderer->drawFont(headerText,
                                    {
                                        .position = labelPos,
                                        .fontSize = styles.headerFontSize,
                                        .color = ViewportTheme::colors.text,
                                        .zIndex = labelPos.z,
                                        .id = pickingId,
                                    });

            const bool drawBuiltinIndicators =
                handle->def && m_sceneState &&
                handle->def->getBehaviorType() ==
                    ::Bess::SimEngine::ComponentBehaviorType::output &&
                !(ext && ext->suppressDefaultOutputIndicators);
            if (drawBuiltinIndicators) {
                drawOutputIndicators(
                    reg, *m_sceneState, entity, pos, transform.scale, view);
            }

            if (ext && ext->drawBody && m_sceneState) {
                const NodePortColumns cols = measureNodePortColumns(
                    *m_sceneState, reg, entity, *view.renderer, *m_textCache);

                const float leftInset =
                    styles.paddingX +
                    (cols.inRows > 0
                         ? ((styles.slotRadius * 2.f) + 4.f +
                            (cols.maxInLabelW > 0.f ? cols.maxInLabelW + 4.f
                                                    : 0.f))
                         : 0.f);
                const float rightInset =
                    styles.paddingX +
                    (cols.outRows > 0
                         ? ((styles.slotRadius * 2.f) + 4.f +
                            (cols.maxOutLabelW > 0.f ? cols.maxOutLabelW + 4.f
                                                     : 0.f))
                         : 0.f) +
                    (drawBuiltinIndicators ? 18.f : 0.f);

                const float bodyLeft = pos.x - (drawScale.x * 0.5f) + leftInset;
                const float bodyRight =
                    pos.x + (drawScale.x * 0.5f) - rightInset;
                const float bodyTop = pos.y - (drawScale.y * 0.5f) +
                                      styles.headerHeight + styles.paddingY;
                const float bodyBottom =
                    pos.y + (drawScale.y * 0.5f) - styles.paddingY;

                const auto *idComp = reg.try_get<ECS::Comps::Id>(entity);
                NodeDrawCtx drawCtx{
                    .entityId = idComp ? idComp->id : UUID::null,
                    .simId = handle->simId,
                    .sceneId = getSceneId(),
                    .compDef = handle->def,
                    .renderer = view.renderer,
                    .position = pos,
                    .scale = drawScale,
                    .bodyCenter = {(bodyLeft + bodyRight) * 0.5f,
                                   (bodyTop + bodyBottom) * 0.5f},
                    .bodySize = {std::max(0.f, bodyRight - bodyLeft),
                                 std::max(0.f, bodyBottom - bodyTop)},
                    .contentZ = baseZ + kEntityCustomBodyOffsetZ,
                    .pickingId = pickingId,
                    .isSelected = isSelected,
                    .isHovered = reg.all_of<ECS::Comps::EntityHovered>(entity),
                    .inputStates = collectOrderedPortStates(
                        *m_sceneState,
                        reg,
                        entity,
                        ::Bess::SimEngine::PortDirection::input),
                    .outputStates = collectOrderedPortStates(
                        *m_sceneState,
                        reg,
                        entity,
                        ::Bess::SimEngine::PortDirection::output),
                };
                ext->drawBody(drawCtx);
            }

        } else if (reg.all_of<ECS::Comps::PortProbe>(entity) && m_sceneState) {
            drawPortProbe(
                reg, *m_sceneState, entity, transform, isSelected, baseZ, view);

        } else if (reg.all_of<ECS::Comps::GroupNode>(entity)) {
            drawGroupNode(reg,
                          entity,
                          transform,
                          isSelected,
                          baseZ,
                          m_groupSliceStride,
                          view);

        } else if (reg.all_of<ECS::Comps::TextNode>(entity)) {
            drawTextNode(reg, entity, transform, isSelected, baseZ, view);

        } else if (reg.all_of<ECS::Comps::ImageNode>(entity)) {
            drawImageNode(reg,
                          entity,
                          transform,
                          isSelected,
                          baseZ,
                          m_imageSliceStride,
                          view);

        } else if (reg.all_of<ECS::Comps::MonitorNode>(entity) &&
                   m_sceneState) {
            MonitorOps::drawMonitor(*m_sceneState,
                                    reg,
                                    entity,
                                    transform,
                                    isSelected,
                                    baseZ,
                                    view,
                                    true);

        } else if (auto *port = reg.try_get<ECS::Comps::Port>(entity)) {
            const auto pickingId = PickingId{.runtimeId = (uint32_t)entity};
            const glm::vec3 pos{
                transform.position.x + parentPos.x,
                transform.position.y + parentPos.y,
                parentPos.z,
            };
            if (port->isResizeTrigger) {
                const bool isHovered =
                    reg.all_of<ECS::Comps::EntityHovered>(entity);
                paintResizeSlot(pickingId, pos, isHovered, view);
            } else {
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
        }

        const auto &children = reg.try_get<ECS::Comps::Children>(entity);

        if (children && !children->children.empty() && m_sceneState) {
            const auto &entityTf = reg.get<ECS::Comps::Transform>(entity);
            const glm::vec3 childParentPos{
                parentPos.x + entityTf.position.x,
                parentPos.y + entityTf.position.y,
                baseZ,
            };
            for (const auto &child : children->children) {
                const entt::entity ent = m_sceneState->findEntity(child);
                if (ent == entt::null)
                    continue;

                drawEntity(reg,
                           ent,
                           reg.get<ECS::Comps::Transform>(ent),
                           view,
                           childParentPos,
                           baseZ);
            }
        }
    }

    void ComponentsScene::paintNodeBg(PickingId pickingId,
                                      const glm::vec3 &pos,
                                      const glm::vec2 &size,
                                      View2D &view,
                                      bool isSelected,
                                      const Renderer::Color &headerColor) {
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
                    headerColor,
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
        const float slotZ = pos.z + kPortOffsetZ;

        // Invisible interior picking hit disc so clicking/hovering the hollow
        // center of a slot writes the slot's PickingId without altering
        // visuals.
        Core::Renderer::CircleProps hitProps;
        hitProps.position = pos;
        hitProps.radius = slotRadius;
        hitProps.thickness = 0.f;
        hitProps.color = color.withAlpha(0.f);
        hitProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        hitProps.id = pickingId;
        hitProps.zIndex = slotZ;
        view.renderer->drawCircle(hitProps);

        Core::Renderer::CircleProps circleProps;
        circleProps.position = pos;
        circleProps.radius = slotRadius;
        circleProps.thickness = slotBorderSize / 2.f;
        circleProps.color = color;
        circleProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        circleProps.id = pickingId;
        circleProps.zIndex = slotZ;
        view.renderer->drawCircle(circleProps);

        if (isConnected) {
            circleProps.radius = slotRadius - (slotBorderSize * 3.f);
            circleProps.thickness = 0.f;
            circleProps.zIndex = slotZ;
            view.renderer->drawCircle(circleProps);
        }

        if (!slotName.empty()) {
            const float fontSize =
                ::Bess::Canvas::Styles::simCompStyles.slotLabelSize;
            const glm::vec2 textSize =
                m_textCache
                    ? m_textCache->measureText(*view.renderer, slotName, fontSize)
                    : view.renderer->measureText(slotName,
                                                 {.fontSize = fontSize});

            const float textOffsetY =
                m_textCache
                    ? m_textCache->textCenterOffsetY(
                          *view.renderer, slotName, fontSize)
                    : view.renderer->textCenterOffsetY(slotName,
                                                       {.fontSize = fontSize});

            const float textOffsetX =
                isLeftSlot ? slotRadius + 4.f : -slotRadius - 4.f - textSize.x;

            view.renderer->drawFont(
                slotName,
                {
                    .position = {pos.x + textOffsetX, pos.y + textOffsetY},
                    .fontSize = fontSize,
                    .color = ViewportTheme::colors.text,
                    .zIndex = pos.z + kPortLabelOffsetZ,
                    .id = pickingId,
                });
        }
    }

    void ComponentsScene::paintResizeSlot(PickingId pickingId,
                                          const glm::vec3 &pos,
                                          bool isHovered,
                                          View2D &view) {
        const float slotRadius =
            ::Bess::Canvas::Styles::simCompStyles.slotRadius;
        const float slotZ = pos.z + kPortOffsetZ;

        // Invisible hit disc so hovering and dragging onto the plus trigger
        // stays forgiving at all zoom levels.
        Core::Renderer::CircleProps hitProps;
        hitProps.position = pos;
        hitProps.radius = slotRadius + 1.f;
        hitProps.thickness = 0.f;
        hitProps.color = ViewportTheme::colors.componentBorder.withAlpha(0.f);
        hitProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        hitProps.id = pickingId;
        hitProps.zIndex = slotZ;
        view.renderer->drawCircle(hitProps);

        Core::Renderer::CircleProps fillProps;
        fillProps.position = pos;
        fillProps.radius = slotRadius - 0.5f;
        fillProps.thickness = 0.f;
        fillProps.color =
            isHovered ? ViewportTheme::colors.stateHigh.withAlpha(0.18f)
                      : ViewportTheme::colors.componentBG.withAlpha(0.65f);
        fillProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        fillProps.id = PickingId::invalid();
        fillProps.writePicking = false;
        fillProps.zIndex = slotZ;
        view.renderer->drawCircle(fillProps);

        Core::Renderer::CircleProps ringProps;
        ringProps.position = pos;
        ringProps.radius = slotRadius;
        ringProps.thickness = isHovered ? 1.1f : 0.85f;
        ringProps.color =
            isHovered ? ViewportTheme::colors.selectedComp
                      : ViewportTheme::colors.componentBorder.withAlpha(0.75f);
        ringProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        ringProps.id = pickingId;
        ringProps.zIndex = pos.z + kPortInnerOffsetZ;
        view.renderer->drawCircle(ringProps);

        const Renderer::Color plusColor =
            isHovered ? ViewportTheme::colors.text
                      : ViewportTheme::colors.text.withAlpha(0.65f);

        Core::Renderer::QuadProps hBar;
        hBar.position = {pos.x, pos.y};
        hBar.size = {4.6f, 1.1f};
        hBar.zIndex = pos.z + kPortLabelOffsetZ;
        hBar.color = plusColor;
        hBar.radius = glm::vec4(0.5f);
        hBar.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        hBar.id = PickingId::invalid();
        hBar.writePicking = false;
        view.renderer->drawQuad(hBar);

        Core::Renderer::QuadProps vBar = hBar;
        vBar.size = {1.1f, 4.6f};
        view.renderer->drawQuad(vBar);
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
