#pragma once

#include "common/bess_api.h"

#include "bess_core/renderer/msdf_font.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/renderer/renderer_types.h"
#include "bess_wgpu/text/msdf_text_pipeline.h"
#include "bess_wgpu/wgpu_shader.h"
#include "common/types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <webgpu/webgpu_cpp.h>

namespace Bess::Wgpu::Text {
    constexpr uint32_t kBitmapTextFlagApplyCameraTransform = 1u << 0u;

    struct BESS_API TextPixelSpace {
        float pixelsPerWorldX = 1.f;
        float pixelsPerWorldY = 1.f;
        bool camera = false;
        bool axisAligned = true;
        float viewportW = 1.f;
        float viewportH = 1.f;
        float m00 = 1.f;
        float m01 = 0.f;
        float m10 = 0.f;
        float m11 = 1.f;
        float m30 = 0.f;
        float m31 = 0.f;

        [[nodiscard]] float projectedPixelSize(float fontSize) const noexcept {
            return fontSize * std::max(pixelsPerWorldX, pixelsPerWorldY);
        }

        [[nodiscard]] glm::vec2 worldToPixel(glm::vec2 world) const noexcept {
            if (!camera) {
                return world;
            }
            const float clipX = (m00 * world.x) + (m10 * world.y) + m30;
            const float clipY = (m01 * world.x) + (m11 * world.y) + m31;
            return {(clipX * 0.5f + 0.5f) * viewportW,
                    (-clipY * 0.5f + 0.5f) * viewportH};
        }

        [[nodiscard]] glm::vec2 pixelToWorld(glm::vec2 pixel) const noexcept {
            if (!camera) {
                return pixel;
            }
            const float clipX =
                ((pixel.x / std::max(viewportW, 1.f)) * 2.f) - 1.f;
            const float clipY =
                -(((pixel.y / std::max(viewportH, 1.f)) * 2.f) - 1.f);
            const float dx = clipX - m30;
            const float dy = clipY - m31;
            const float det = (m00 * m11) - (m10 * m01);
            if (std::abs(det) < 1.0e-12f) {
                return pixel;
            }
            const float invDet = 1.f / det;
            return {invDet * ((m11 * dx) - (m10 * dy)),
                    invDet * ((-m01 * dx) + (m00 * dy))};
        }
    };

    struct BESS_API BitmapGlyph {
        uint32_t codepoint = 0;
        uint32_t pixelSize = 0;
        float advance = 0.f;
        float offsetX = 0.f;
        float offsetY = 0.f;
        float width = 0.f;
        float height = 0.f;
        glm::vec4 uvRect{0.f};
        bool drawable = false;
    };

    struct BESS_API BitmapTextLineMetrics {
        float lineHeight = 0.f;
        float ascender = 0.f;
        float descender = 0.f;
    };

    class BESS_API BitmapFontAtlas {
      public:
        bool init(const wgpu::Device &device,
                  const wgpu::Queue &queue,
                  const std::string &fontPath,
                  uint32_t atlasSize = 4096,
                  uint32_t minPixelSize = 1,
                  uint32_t maxPixelSize = 64);
        void destroy();
        void beginFrame(uint64_t frame);

        [[nodiscard]] bool valid() const noexcept;
        [[nodiscard]] uint32_t
        quantizePixelSize(float projectedPixelSize) const;
        [[nodiscard]] BitmapTextLineMetrics metricsForSize(uint32_t pixelSize);
        [[nodiscard]] const BitmapGlyph *ensureGlyph(uint32_t codepoint,
                                                     uint32_t pixelSize);
        [[nodiscard]] const wgpu::TextureView &getTextureView() const;
        [[nodiscard]] uint32_t atlasSize() const noexcept;
        [[nodiscard]] uint32_t maxPixelSize() const noexcept;
        [[nodiscard]] uint32_t minPixelSize() const noexcept;

      private:
        bool createTexture(uint32_t atlasSize);
        bool selectPixelSize(uint32_t pixelSize);
        [[nodiscard]] BitmapTextLineMetrics readCurrentMetrics() const;
        [[nodiscard]] const BitmapGlyph *cacheEmptyGlyph(uint64_t key,
                                                         uint32_t codepoint,
                                                         uint32_t pixelSize,
                                                         float advance);
        [[nodiscard]] bool reserveRegion(uint32_t width,
                                         uint32_t height,
                                         uint32_t &x,
                                         uint32_t &y);
        [[nodiscard]] bool uploadGlyph(uint32_t x,
                                       uint32_t y,
                                       uint32_t width,
                                       uint32_t height,
                                       const uint8_t *pixels);
        void clearPacking();
        void repackKeptGlyphs();

        wgpu::Device m_device;
        wgpu::Queue m_queue;
        wgpu::Texture m_texture;
        wgpu::TextureView m_textureView;
        void *m_library = nullptr;
        void *m_face = nullptr;
        uint32_t m_atlasSize = 0;
        uint32_t m_minPixelSize = 8;
        uint32_t m_maxPixelSize = 24;
        uint32_t m_currentPixelSize = 0;
        uint32_t m_cursorX = 1;
        uint32_t m_cursorY = 1;
        uint32_t m_rowHeight = 0;
        uint64_t m_frame = 1;
        HashMap<uint64_t, BitmapGlyph> m_glyphs;
        HashMap<uint32_t, BitmapTextLineMetrics> m_metrics;
        HashMap<uint32_t, uint64_t> m_sizeLastUsed;
    };

    struct BESS_API BitmapTextInstance {
        float position[3] = {0.f, 0.f, 0.f};
        float padding0 = 0.f;
        float size[2] = {0.f, 0.f};
        float rotation = 0.f;
        float padding1 = 0.f;
        float color[4] = {1.f, 1.f, 1.f, 1.f};
        float uvRect[4] = {0.f, 0.f, 1.f, 1.f};
        uint32_t id[2] = {Bess::PickingId::invalidRuntimeId, 0};
        uint32_t flags[2] = {0, 0};
    };

    static_assert(sizeof(BitmapTextInstance) == 80,
                  "BitmapTextInstance must match WGSL layout");

    struct BESS_API BitmapTextDrawRun {
        uint32_t firstGlyph = 0;
        uint32_t glyphCount = 0;
        float zIndex = 0.f;
        uint64_t submitOrder = 0;
        Core::Renderer::RendererScissorState scissor{};
    };

    class BESS_API BitmapTextBatch {
      public:
        void clear() {
            m_instances.clear();
            m_submitOrders.clear();
            m_scissors.clear();
            m_drawRuns.clear();
        }

        void push(const BitmapTextInstance &instance,
                  uint64_t submitOrder = 0,
                  Core::Renderer::RendererScissorState scissor = {}) {
            m_instances.push_back(instance);
            m_submitOrders.push_back(submitOrder);
            m_scissors.push_back(scissor);
        }

        void prepareForRendering() {
            if (m_instances.size() > 1) {
                m_sortIndices.resize(m_instances.size());
                for (uint32_t i = 0; i < m_instances.size(); ++i) {
                    m_sortIndices[i] = i;
                }

                std::stable_sort(
                    m_sortIndices.begin(),
                    m_sortIndices.end(),
                    [this](uint32_t a, uint32_t b) {
                        if (m_instances[a].position[2] !=
                            m_instances[b].position[2]) {
                            return m_instances[a].position[2] <
                                   m_instances[b].position[2];
                        }
                        if (m_submitOrders[a] != m_submitOrders[b]) {
                            return m_submitOrders[a] < m_submitOrders[b];
                        }
                        return a < b;
                    });

                m_sortInstances.resize(m_instances.size());
                m_sortSubmitOrders.resize(m_instances.size());
                m_sortScissors.resize(m_instances.size());
                for (uint32_t i = 0; i < m_sortIndices.size(); ++i) {
                    const uint32_t oldIdx = m_sortIndices[i];
                    m_sortInstances[i] = m_instances[oldIdx];
                    m_sortSubmitOrders[i] = m_submitOrders[oldIdx];
                    m_sortScissors[i] = m_scissors[oldIdx];
                }
                m_instances = m_sortInstances;
                m_submitOrders = m_sortSubmitOrders;
                m_scissors = m_sortScissors;
            }

            m_drawRuns.clear();
            if (m_instances.empty()) {
                return;
            }

            m_drawRuns.reserve(m_instances.size());
            for (uint32_t i = 0; i < m_instances.size(); ++i) {
                const float zIndex = m_instances[i].position[2];
                const uint64_t submitOrder = m_submitOrders[i];
                const auto scissor = m_scissors[i];
                if (m_drawRuns.empty() || m_drawRuns.back().zIndex != zIndex ||
                    m_drawRuns.back().scissor != scissor) {
                    m_drawRuns.push_back({
                        .firstGlyph = i,
                        .glyphCount = 1,
                        .zIndex = zIndex,
                        .submitOrder = submitOrder,
                        .scissor = scissor,
                    });
                } else {
                    m_drawRuns.back().glyphCount++;
                }
            }
        }

        [[nodiscard]] bool empty() const noexcept {
            return m_instances.empty();
        }
        [[nodiscard]] uint32_t count() const noexcept {
            return static_cast<uint32_t>(m_instances.size());
        }
        [[nodiscard]] uint64_t byteSize() const noexcept {
            return static_cast<uint64_t>(m_instances.size()) *
                   sizeof(BitmapTextInstance);
        }
        [[nodiscard]] const BitmapTextInstance *data() const noexcept {
            return m_instances.data();
        }
        [[nodiscard]] const BitmapTextDrawRun *drawRunsData() const noexcept {
            return m_drawRuns.data();
        }
        [[nodiscard]] uint32_t drawRunsCount() const noexcept {
            return static_cast<uint32_t>(m_drawRuns.size());
        }

      private:
        std::vector<BitmapTextInstance> m_instances;
        std::vector<uint64_t> m_submitOrders;
        std::vector<Core::Renderer::RendererScissorState> m_scissors;
        std::vector<uint32_t> m_sortIndices;
        std::vector<BitmapTextInstance> m_sortInstances;
        std::vector<uint64_t> m_sortSubmitOrders;
        std::vector<Core::Renderer::RendererScissorState> m_sortScissors;
        std::vector<BitmapTextDrawRun> m_drawRuns;
    };

    class BESS_API BitmapTextPipeline {
      public:
        BitmapTextPipeline() = default;
        BitmapTextPipeline(const BitmapTextPipeline &) = delete;
        BitmapTextPipeline &operator=(const BitmapTextPipeline &) = delete;

        void init(const wgpu::Device &device,
                  wgpu::TextureFormat targetFormat,
                  const wgpu::Buffer &frameBuffer,
                  uint64_t frameBufferSize,
                  wgpu::TextureFormat pickingFormat,
                  const wgpu::TextureView &atlasView);

        void destroy();

        [[nodiscard]] bool ensureInstanceBufferSize(std::size_t glyphCount);

        void uploadInstances(const wgpu::Queue &queue,
                             const BitmapTextInstance *instances,
                             uint64_t byteSize) const;

        [[nodiscard]] const wgpu::RenderPipeline &getPipeline() const;
        [[nodiscard]] const wgpu::BindGroup &getBindGroup() const;

        void drawInstances(wgpu::RenderPassEncoder &renderPass,
                           uint32_t firstGlyph,
                           uint32_t glyphCount) const;
        void draw(wgpu::RenderPassEncoder &renderPass,
                  uint32_t firstGlyph,
                  uint32_t glyphCount) const;

      private:
        void createShader();
        void createBindGroupLayout();
        void createPipelineLayout();
        void createSampler();
        void createBindGroup();
        void createPipelineState();

        wgpu::Device m_device;
        wgpu::TextureFormat m_targetFormat = wgpu::TextureFormat::BGRA8Unorm;
        wgpu::TextureFormat m_pickingFormat = wgpu::TextureFormat::Undefined;
        wgpu::Buffer m_frameBuffer;
        uint64_t m_frameBufferSize = 0;
        wgpu::Buffer m_instanceBuffer;
        uint64_t m_instanceBufferSize = 0;
        wgpu::TextureView m_atlasView;
        wgpu::Sampler m_sampler;
        wgpu::BindGroupLayout m_bindGroupLayout;
        wgpu::PipelineLayout m_pipelineLayout;
        wgpu::BindGroup m_bindGroup;
        wgpu::RenderPipeline m_pipeline;
        std::unique_ptr<WgpuShader> m_shader;
    };

    bool appendBitmapText(
        std::string_view text,
        const Core::Renderer::FontProps &props,
        const TextPixelSpace &pixelSpace,
        BitmapFontAtlas &atlas,
        BitmapTextBatch &batch,
        uint64_t submitOrder = 0,
        Core::Renderer::RendererScissorState scissor = {},
        const Core::Renderer::MsdfFontAtlas<WgpuTexture> *msdfAtlas = nullptr,
        MsdfTextBatch *msdfBatch = nullptr);

    bool ensureBitmapTextGlyphs(std::string_view text,
                                float projectedPixelSize,
                                BitmapFontAtlas &atlas);

    glm::vec2 measureBitmapText(
        std::string_view text,
        const Core::Renderer::FontProps &props,
        const TextPixelSpace &pixelSpace,
        BitmapFontAtlas &atlas,
        const Core::Renderer::MsdfFontAtlas<WgpuTexture> *msdfAtlas = nullptr);

    float bitmapCenterOffsetY(std::string_view text,
                              const Core::Renderer::FontProps &props,
                              const TextPixelSpace &pixelSpace,
                              BitmapFontAtlas &atlas);

} // namespace Bess::Wgpu::Text
