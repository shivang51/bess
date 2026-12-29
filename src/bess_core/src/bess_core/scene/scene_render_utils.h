#pragma once

#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/camera.h"
#include "bess_core/scene/entt_components.h"
#include "common/types.h"
#include "entt/entt.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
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
} // namespace Bess::Core::Canvas::SceneRenderUtils
