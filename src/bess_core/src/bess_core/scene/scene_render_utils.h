#pragma once

#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/entt_components.h"
#include "bess_core/scene/group_ops.h"
#include "bess_core/scene/scene_base.h"
#include "common/types.h"
#include "entt/entt.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas::SceneRenderUtils {
    struct WorldFrustum2D {
        glm::vec2 min{0.f};
        glm::vec2 max{0.f};
        bool valid = false;

        static WorldFrustum2D
        fromCamera(const std::shared_ptr<::Bess::Camera> &cam,
                   float margin = 200.f) {
            if (!cam) {
                return {};
            }
            const glm::vec2 pos = cam->getPos();
            const glm::vec2 half =
                (glm::abs(cam->getSpan()) * 0.5f) + glm::vec2(margin);
            return {.min = pos - half, .max = pos + half, .valid = true};
        }

        [[nodiscard]] bool
        intersectsAabb(const glm::vec2 &aMin,
                       const glm::vec2 &aMax) const noexcept {
            if (!valid) {
                return true;
            }
            return aMax.x >= min.x && aMin.x <= max.x && aMax.y >= min.y &&
                   aMin.y <= max.y;
        }

        [[nodiscard]] bool
        intersectsCenterSize(const glm::vec2 &center,
                             const glm::vec2 &size) const noexcept {
            if (!valid) {
                return true;
            }
            const glm::vec2 half = glm::abs(size) * 0.5f;
            return intersectsAabb(center - half, center + half);
        }

        [[nodiscard]] bool containsPoint(const glm::vec2 &p,
                                         float pad = 0.f) const noexcept {
            if (!valid) {
                return true;
            }
            return p.x + pad >= min.x && p.x - pad <= max.x &&
                   p.y + pad >= min.y && p.y - pad <= max.y;
        }
    };

    inline void hashCombine(uint64_t &seed, uint64_t value) noexcept {
        seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    }

    inline uint64_t hashStringView(std::string_view sv) noexcept {
        uint64_t h = 14695981039346656037ULL;
        for (const unsigned char c : sv) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

    inline uint32_t floatBitsCanonical(float v) noexcept {
        return v == 0.f ? 0u : std::bit_cast<uint32_t>(v);
    }

    inline uint64_t computePixelHash(uint32_t w,
                                     uint32_t h,
                                     const std::vector<uint8_t> &bytes) noexcept {
        uint64_t hVal = 1469598103934665603ULL;
        auto mix = [&](uint64_t v) noexcept {
            hVal ^= v;
            hVal *= 1099511628211ULL;
        };
        mix(w);
        mix(h);
        mix(bytes.size());
        // Sample up to 64 evenly spaced bytes plus the tail so hashing large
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

    struct TextMetricKey {
        std::string text;
        uint32_t fontSizeBits = 0;

        bool operator==(const TextMetricKey &other) const noexcept {
            return fontSizeBits == other.fontSizeBits && text == other.text;
        }

        template <typename H>
        friend H AbslHashValue(H h, const TextMetricKey &k) {
            return H::combine(std::move(h), k.text, k.fontSizeBits);
        }
    };

    struct CachedTextMetrics {
        glm::vec2 size{0.f};
        float centerOffsetY = 0.f;
        bool hasSize = false;
        bool hasCenterY = false;
    };

    // Caches text width/height and vertical centering offsets per zoom bucket
    // so repeated node headers and port labels ("A", "B", "Y", etc.) don't
    // re-measure glyphs thousands of times per frame.
    class TextMetricCache {
      public:
        static constexpr size_t kMaxEntries = 4096;

        void beginFrame(const std::shared_ptr<::Bess::Camera> &cam) {
            const int32_t zoomBucket =
                cam ? static_cast<int32_t>(std::round(cam->getZoom() * 4.f))
                    : 0;
            if (zoomBucket != m_zoomBucket || m_entries.size() > kMaxEntries) {
                m_entries.clear();
                m_zoomBucket = zoomBucket;
            }
        }

        void clear() {
            m_entries.clear();
            m_zoomBucket = std::numeric_limits<int32_t>::min();
        }

        glm::vec2 measureText(Core::Renderer::IRenderer2D &renderer,
                              std::string_view text,
                              float fontSize) {
            if (text.empty() || fontSize <= 0.f) {
                return {0.f, 0.f};
            }
            TextMetricKey key{
                .text = std::string(text),
                .fontSizeBits = floatBitsCanonical(fontSize),
            };
            auto &entry = m_entries[std::move(key)];
            if (!entry.hasSize) {
                entry.size = renderer.measureText(text, {.fontSize = fontSize});
                entry.hasSize = true;
            }
            return entry.size;
        }

        float textCenterOffsetY(Core::Renderer::IRenderer2D &renderer,
                                std::string_view text,
                                float fontSize) {
            if (text.empty() || fontSize <= 0.f) {
                return 0.f;
            }
            TextMetricKey key{
                .text = std::string(text),
                .fontSizeBits = floatBitsCanonical(fontSize),
            };
            auto &entry = m_entries[std::move(key)];
            if (!entry.hasCenterY) {
                entry.centerOffsetY =
                    renderer.textCenterOffsetY(text, {.fontSize = fontSize});
                entry.hasCenterY = true;
            }
            return entry.centerOffsetY;
        }

      private:
        HashMap<TextMetricKey, CachedTextMetrics> m_entries;
        int32_t m_zoomBucket = std::numeric_limits<int32_t>::min();
    };

    struct OverlapBox {
        glm::vec2 min{0.f};
        glm::vec2 max{0.f};
    };

    // Assigns minimal back-to-front Z layers so non-overlapping foreground
    // entities share layer 0 (maximizing GPU instanced batching) while
    // overlapping entities strictly preserve their sorted back-to-front order.
    inline std::vector<uint32_t>
    assignOverlapLayers(const std::vector<OverlapBox> &boxes,
                        const std::vector<uint8_t> &isSelectedFlags,
                        bool allowSelectionBoost) {
        const size_t n = boxes.size();
        std::vector<uint32_t> layers(n, 0);
        if (n == 0) {
            return layers;
        }

        constexpr float kCellSize = 160.f;
        constexpr int64_t kMaxCellsPerEntity = 64;

        auto cellKey = [](int32_t cx, int32_t cy) noexcept -> uint64_t {
            return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
                   static_cast<uint64_t>(static_cast<uint32_t>(cy));
        };

        auto overlaps = [](const OverlapBox &a, const OverlapBox &b) noexcept {
            return a.max.x > b.min.x && a.min.x < b.max.x &&
                   a.max.y > b.min.y && a.min.y < b.max.y;
        };

        HashMap<uint64_t, std::vector<uint32_t>> grid;
        grid.reserve(n * 2);
        std::vector<uint32_t> largeIndices;
        uint32_t maxUnselectedLayer = 0;
        bool hasUnselected = false;

        for (size_t i = 0; i < n; ++i) {
            const OverlapBox &box = boxes[i];
            uint32_t layer = 0;
            if (allowSelectionBoost && isSelectedFlags[i] && hasUnselected) {
                layer = maxUnselectedLayer + 1;
            }

            const int32_t cx0 =
                static_cast<int32_t>(std::floor(box.min.x / kCellSize));
            const int32_t cy0 =
                static_cast<int32_t>(std::floor(box.min.y / kCellSize));
            const int32_t cx1 =
                static_cast<int32_t>(std::floor(box.max.x / kCellSize));
            const int32_t cy1 =
                static_cast<int32_t>(std::floor(box.max.y / kCellSize));

            const int64_t spanX = static_cast<int64_t>(cx1) - cx0 + 1;
            const int64_t spanY = static_cast<int64_t>(cy1) - cy0 + 1;
            const bool isLarge = spanX <= 0 || spanY <= 0 ||
                                 (spanX * spanY) > kMaxCellsPerEntity;

            for (const uint32_t prevIdx : largeIndices) {
                if (layers[prevIdx] >= layer &&
                    overlaps(box, boxes[prevIdx])) {
                    layer = layers[prevIdx] + 1;
                }
            }

            if (isLarge) {
                for (size_t prevIdx = 0; prevIdx < i; ++prevIdx) {
                    if (layers[prevIdx] >= layer &&
                        overlaps(box, boxes[prevIdx])) {
                        layer = layers[prevIdx] + 1;
                    }
                }
                largeIndices.push_back(static_cast<uint32_t>(i));
            } else {
                for (int32_t cy = cy0; cy <= cy1; ++cy) {
                    for (int32_t cx = cx0; cx <= cx1; ++cx) {
                        if (const auto it = grid.find(cellKey(cx, cy));
                            it != grid.end()) {
                            for (const uint32_t prevIdx : it->second) {
                                if (layers[prevIdx] >= layer &&
                                    overlaps(box, boxes[prevIdx])) {
                                    layer = layers[prevIdx] + 1;
                                }
                            }
                        }
                    }
                }
                for (int32_t cy = cy0; cy <= cy1; ++cy) {
                    for (int32_t cx = cx0; cx <= cx1; ++cx) {
                        grid[cellKey(cx, cy)].push_back(
                            static_cast<uint32_t>(i));
                    }
                }
            }

            layers[i] = layer;
            if (!isSelectedFlags[i]) {
                maxUnselectedLayer = hasUnselected
                                         ? std::max(maxUnselectedLayer, layer)
                                         : layer;
                hasUnselected = true;
            }
        }

        return layers;
    }

    inline uint64_t computeDrawOrderFingerprint(const entt::registry &reg,
                                                bool allowSelectionBoost,
                                                size_t &outRootCount) {
        auto rootView = reg.view<ECS::Comps::Transform, ECS::Comps::Id>(
            entt::exclude<ECS::Comps::Parent,
                          ECS::Comps::Connection,
                          ECS::Comps::ConnectionJoint>);

        uint64_t fp = allowSelectionBoost ? 0xA5A5A5A5ULL : 0x5A5A5A5AULL;
        size_t count = 0;
        for (const entt::entity entity : rootView) {
            ++count;
            const auto &tf = rootView.get<ECS::Comps::Transform>(entity);
            const UUID &id = rootView.get<ECS::Comps::Id>(entity).id;

            uint64_t entryHash = static_cast<uint64_t>(id);
            hashCombine(entryHash, static_cast<uint64_t>(entity));
            hashCombine(entryHash,
                        (static_cast<uint64_t>(floatBitsCanonical(tf.position.x))
                         << 32) |
                            floatBitsCanonical(tf.position.y));
            hashCombine(entryHash,
                        (static_cast<uint64_t>(floatBitsCanonical(tf.position.z))
                         << 32) |
                            floatBitsCanonical(tf.scale.x));
            hashCombine(entryHash, floatBitsCanonical(tf.scale.y));

            uint64_t flags = 0;
            if (allowSelectionBoost &&
                reg.all_of<ECS::Comps::Selected>(entity)) {
                flags |= 1u;
            }
            if (const auto *grp = reg.try_get<ECS::Comps::GroupNode>(entity)) {
                flags |= 2u;
                hashCombine(entryHash, grp->memberIds.size());
                for (const UUID &mId : grp->memberIds) {
                    hashCombine(entryHash, static_cast<uint64_t>(mId));
                }
            }
            if (reg.all_of<ECS::Comps::ImageNode>(entity)) {
                flags |= 4u;
            }
            hashCombine(entryHash, flags);

            // Order-independent mix so EnTT sparse-set iteration stability
            // never causes spurious misses while still detecting any mutation.
            fp ^= entryHash;
            fp += entryHash * 0x9e3779b97f4a7c15ULL;
        }
        hashCombine(fp, static_cast<uint64_t>(count));
        outRootCount = count;
        return fp;
    }

    inline Core::Renderer::TextureHandle
    resolveImageTextureHandle(entt::registry &reg,
                              entt::entity entity,
                              const ECS::Comps::ImageNode &img,
                              Core::Renderer::IRenderer2D &renderer) {
        const auto *px = reg.try_get<ECS::Comps::ImagePixels>(entity);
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

        if (!hasPixels) {
            reg.remove<ECS::Comps::ImageTextureCache>(entity);
            return 0;
        }

        auto &cache = reg.get_or_emplace<ECS::Comps::ImageTextureCache>(entity);
        const uint64_t h = computePixelHash(img.width, img.height, px->rgba8);
        if (!cache.texture || cache.uploadedWidth != img.width ||
            cache.uploadedHeight != img.height ||
            cache.uploadedByteCount != px->rgba8.size() ||
            cache.uploadedHash != h) {
            cache.texture = renderer.createTextureFromPixels(
                px->rgba8.data(), img.width, img.height);
            cache.uploadedWidth = img.width;
            cache.uploadedHeight = img.height;
            cache.uploadedByteCount = px->rgba8.size();
            cache.uploadedHash = h;
        }
        return cache.texture ? cache.texture->getHandle() : 0;
    }

    struct ImageNodeDrawStyle {
        Core::Renderer::Color placeholderFill;
        Core::Renderer::Color placeholderBorder;
        Core::Renderer::Color selectedColor;
        Core::Renderer::Color resizeHandleFill;
        float placeholderRadius = 4.f;
        bool drawPlaceholderCross = true;
    };

    inline void drawImageNodeShared(entt::registry &reg,
                                    entt::entity entity,
                                    const ECS::Comps::Transform &transform,
                                    bool isSelected,
                                    float baseZ,
                                    float sliceStride,
                                    View2D &view,
                                    const ImageNodeDrawStyle &style) {
        const auto &img = reg.get<ECS::Comps::ImageNode>(entity);
        const PickingId bodyId{static_cast<uint32_t>(entity), 0u};
        const glm::vec2 size = glm::max(transform.scale, glm::vec2(16.f, 16.f));

        const Core::Renderer::TextureHandle texHandle =
            resolveImageTextureHandle(reg, entity, img, *view.renderer);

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
            bg.color = style.placeholderFill;
            bg.borderColor =
                isSelected ? style.selectedColor : style.placeholderBorder;
            bg.thickness = glm::vec4(1.2f);
            bg.radius = glm::vec4(style.placeholderRadius);
            bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
            bg.id = bodyId;
            view.renderer->drawQuad(bg);

            if (style.drawPlaceholderCross) {
                const glm::vec2 half = size * 0.5f;
                const glm::vec2 inset =
                    glm::vec2(std::min(half.x, half.y) * 0.25f);
                view.renderer->drawLine({
                    .p0 = {transform.position.x - half.x + inset.x,
                           transform.position.y - half.y + inset.y},
                    .p1 = {transform.position.x + half.x - inset.x,
                           transform.position.y + half.y - inset.y},
                    .thickness = 1.5f,
                    .zIndex = baseZ + (sliceStride * 0.2f),
                    .color = style.placeholderBorder,
                    .id = bodyId,
                });
                view.renderer->drawLine({
                    .p0 = {transform.position.x + half.x - inset.x,
                           transform.position.y - half.y + inset.y},
                    .p1 = {transform.position.x - half.x + inset.x,
                           transform.position.y + half.y - inset.y},
                    .thickness = 1.5f,
                    .zIndex = baseZ + (sliceStride * 0.2f),
                    .color = style.placeholderBorder,
                    .id = bodyId,
                });
            }
        }

        if (isSelected) {
            Core::Renderer::QuadProps outline;
            outline.position = {transform.position.x, transform.position.y};
            outline.size = size;
            outline.zIndex = baseZ + (sliceStride * 0.4f);
            outline.color = Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
            outline.borderColor = style.selectedColor;
            outline.thickness = glm::vec4(1.5f);
            outline.renderPass = Core::Renderer::QuadRenderPass::Transparent;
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
                handle.color = style.resizeHandleFill;
                handle.borderColor = style.selectedColor;
                handle.thickness = glm::vec4(1.4f / zoom);
                handle.radius = glm::vec4(1.5f / zoom);
                handle.renderPass = Core::Renderer::QuadRenderPass::Transparent;
                handle.id = PickingId{static_cast<uint32_t>(entity), tag};
                view.renderer->drawQuad(handle);
            }
        }
    }

    struct TextNodeDrawStyle {
        Core::Renderer::Color selectedBg;
        Core::Renderer::Color selectedBorder;
        Core::Renderer::Color themeTextColor;
        float cornerRadius = 4.f;
        float textZOffset = 0.01f;
    };

    inline void drawTextNodeShared(entt::registry &reg,
                                   entt::entity entity,
                                   const ECS::Comps::Transform &transform,
                                   bool isSelected,
                                   float baseZ,
                                   View2D &view,
                                   const TextNodeDrawStyle &style) {
        const auto &txt = reg.get<ECS::Comps::TextNode>(entity);
        const std::string &str =
            txt.text.empty() ? std::string("Text") : txt.text;
        const PickingId pickingId{static_cast<uint32_t>(entity), 0u};
        const glm::vec2 size = glm::max(transform.scale, glm::vec2(28.f, 18.f));

        Core::Renderer::QuadProps bg;
        bg.position = {transform.position.x, transform.position.y};
        bg.size = size;
        bg.zIndex = baseZ;
        bg.color = isSelected ? style.selectedBg
                              : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
        bg.borderColor = isSelected ? style.selectedBorder
                                    : Core::Renderer::Color(0.f, 0.f, 0.f, 0.f);
        bg.thickness = glm::vec4(isSelected ? 1.2f : 0.f);
        bg.radius = glm::vec4(style.cornerRadius);
        bg.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        bg.id = pickingId;
        view.renderer->drawQuad(bg);

        const glm::vec2 textSz =
            view.renderer->measureText(str, {.fontSize = txt.fontSize});
        const float textOffY =
            view.renderer->textCenterOffsetY(str, {.fontSize = txt.fontSize});
        const Core::Renderer::Color textColor =
            txt.useThemeColor ? style.themeTextColor
                              : Core::Renderer::Color(txt.color);

        view.renderer->drawFont(
            str,
            {
                .position = {transform.position.x - (textSz.x * 0.5f),
                             transform.position.y + textOffY},
                .fontSize = txt.fontSize,
                .color = textColor,
                .zIndex = baseZ + style.textZOffset,
                .id = pickingId,
            });
    }

    inline void initGridShaderShared(
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
        const char *label,
        const char *fragmentSource,
        uint32_t &outShaderId) {
        if (outShaderId != 0 || !renderer) {
            return;
        }
        Core::Renderer::CustomQuadShaderDesc desc;
        desc.label = label;
        desc.fragmentSource = fragmentSource;
        outShaderId = renderer->createCustomQuadShader(desc);
    }

    struct DrawOrderConfig {
        float groupZStart = -20.f;
        float groupZSpan = 15.f;
        float imageZStart = -4.5f;
        float imageZSpan = 3.0f;
        float nodeZBase = 0.f;
        float entityZStride = 0.10f;
        float overlapPad = 14.f;
    };

    struct DrawOrderCacheState {
        HashMap<UUID, uint64_t> &drawOrder;
        OrderedSet<UUID> &prevSelected;
        uint64_t &nextDrawOrder;
        HashMap<entt::entity, float> &entityBaseZ;
        std::vector<std::pair<entt::entity, float>> &orderedRoots;
        float &groupSliceStride;
        float &imageSliceStride;
        float &topEntityZ;
        uint64_t &lastDrawOrderFp;
        size_t &lastDrawOrderCount;
        bool &hasDrawOrderCache;
    };

    inline void updateSceneDrawOrder(
        const std::shared_ptr<ISceneState> &sceneState,
        bool allowSelectionBoost,
        const DrawOrderConfig &cfg,
        DrawOrderCacheState cache) {
        if (!sceneState) {
            cache.entityBaseZ.clear();
            cache.orderedRoots.clear();
            cache.topEntityZ = 0.f;
            cache.hasDrawOrderCache = false;
            return;
        }

        auto &reg = sceneState->getRegistry();
        size_t rootCount = 0;
        const uint64_t fp =
            computeDrawOrderFingerprint(reg, allowSelectionBoost, rootCount);
        if (cache.hasDrawOrderCache && fp == cache.lastDrawOrderFp &&
            rootCount == cache.lastDrawOrderCount) {
            return;
        }

        cache.entityBaseZ.clear();
        cache.orderedRoots.clear();
        cache.topEntityZ = 0.f;
        cache.groupSliceStride = 0.05f;
        cache.imageSliceStride = 0.05f;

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
            if (!cache.drawOrder.contains(id)) {
                cache.drawOrder[id] = cache.nextDrawOrder++;
            }
            if (allowSelectionBoost &&
                reg.all_of<ECS::Comps::Selected>(entity)) {
                currentSelected.insert(id);
                if (!cache.prevSelected.contains(id)) {
                    newlySelected.push_back(id);
                }
            }
        }

        for (auto it = cache.drawOrder.begin(); it != cache.drawOrder.end();) {
            if (!liveIds.contains(it->first)) {
                cache.drawOrder.erase(it++);
            } else {
                ++it;
            }
        }

        if (allowSelectionBoost) {
            std::ranges::sort(newlySelected, [](const UUID &a, const UUID &b) {
                return static_cast<uint64_t>(a) < static_cast<uint64_t>(b);
            });
            for (const UUID &id : newlySelected) {
                cache.drawOrder[id] = cache.nextDrawOrder++;
            }
            cache.prevSelected = std::move(currentSelected);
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
                .order = cache.drawOrder[id],
                .groupDepth = isGroup
                                  ? Groups::computeGroupDepth(
                                        *sceneState, reg, id)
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

        cache.orderedRoots.reserve(groups.size() + images.size() +
                                   foreground.size());
        cache.entityBaseZ.reserve(groups.size() + images.size() +
                                  foreground.size());

        if (!groups.empty()) {
            cache.groupSliceStride = std::min(
                0.05f, cfg.groupZSpan / static_cast<float>(groups.size()));
            for (size_t i = 0; i < groups.size(); ++i) {
                const float z = cfg.groupZStart +
                                (static_cast<float>(i) * cache.groupSliceStride);
                cache.entityBaseZ[groups[i].entity] = z;
                cache.orderedRoots.emplace_back(groups[i].entity, z);
            }
        }

        if (!images.empty()) {
            cache.imageSliceStride = std::min(
                0.05f, cfg.imageZSpan / static_cast<float>(images.size()));
            for (size_t i = 0; i < images.size(); ++i) {
                const float z = cfg.imageZStart +
                                (static_cast<float>(i) * cache.imageSliceStride);
                cache.entityBaseZ[images[i].entity] = z;
                cache.orderedRoots.emplace_back(images[i].entity, z);
            }
        }

        if (!foreground.empty()) {
            std::vector<OverlapBox> boxes;
            std::vector<uint8_t> selectedFlags;
            boxes.reserve(foreground.size());
            selectedFlags.reserve(foreground.size());
            for (const auto &entry : foreground) {
                const glm::vec2 half =
                    glm::max(glm::abs(entry.scale) * 0.5f,
                             glm::vec2(24.f, 14.f)) +
                    glm::vec2(cfg.overlapPad);
                boxes.push_back(
                    {.min = entry.pos - half, .max = entry.pos + half});
                selectedFlags.push_back(entry.isSelected ? 1u : 0u);
            }

            const std::vector<uint32_t> layers = assignOverlapLayers(
                boxes, selectedFlags, allowSelectionBoost);
            for (size_t i = 0; i < foreground.size(); ++i) {
                const float z =
                    cfg.nodeZBase +
                    (static_cast<float>(layers[i]) * cfg.entityZStride);
                cache.entityBaseZ[foreground[i].entity] = z;
                cache.orderedRoots.emplace_back(foreground[i].entity, z);
                cache.topEntityZ =
                    std::max(cache.topEntityZ, z + cfg.entityZStride);
            }
        }

        cache.lastDrawOrderFp = fp;
        cache.lastDrawOrderCount = rootCount;
        cache.hasDrawOrderCache = true;
    }
} // namespace Bess::Core::Canvas::SceneRenderUtils
