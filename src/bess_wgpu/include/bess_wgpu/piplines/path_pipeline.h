#pragma once

#include "common/bess_api.h"

#include "bess_wgpu/piplines/pipeline.h"
#include "bess_wgpu/wgpu_shader.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <webgpu/webgpu_cpp.h>

namespace Bess::Wgpu::Piplines {

    struct BESS_API PathStencilVertex {
        float position[3] = {0.f, 0.f, 0.f};
        float curveCoord[2] = {0.f, 0.f};
        uint32_t curveType = 0;
        uint32_t flags = 1u;
    };

    struct BESS_API PathCoverVertex {
        float position[3] = {0.f, 0.f, 0.f};
        float color[4] = {1.f, 1.f, 1.f, 1.f};
        uint32_t id[2] = {0, 0};
        uint32_t flags = 1u;
    };

    struct BESS_API PathInstance {
        float position[3] = {0.f, 0.f, 0.f};
        float scale[2] = {1.f, 1.f};
        float rotation = 0.f;
        uint32_t flags = 1u;
    };

    class BESS_API PathPipeline final : public Pipeline {
      public:
        PathPipeline() = default;
        PathPipeline(const PathPipeline &) = delete;
        PathPipeline &operator=(const PathPipeline &) = delete;

        void init(const wgpu::Device &device,
                  wgpu::TextureFormat targetFormat,
                  const wgpu::Buffer &frameBuffer,
                  uint64_t frameBufferSize,
                  wgpu::TextureFormat pickingFormat =
                      wgpu::TextureFormat::Undefined) override;
        void destroy() override;

        [[nodiscard]] bool
        ensureStencilVertexBufferSize(std::size_t vertexCount);
        [[nodiscard]] bool ensureCoverVertexBufferSize(std::size_t vertexCount);
        [[nodiscard]] bool
        ensureStrokeVertexBufferSize(std::size_t vertexCount);
        [[nodiscard]] bool ensureInstanceBufferSize(std::size_t instanceCount);

        void uploadStencilVertices(const wgpu::Queue &queue,
                                   const PathStencilVertex *vertices,
                                   uint64_t byteSize,
                                   uint64_t bufferOffset = 0) const;
        void uploadCoverVertices(const wgpu::Queue &queue,
                                 const PathCoverVertex *vertices,
                                 uint64_t byteSize,
                                 uint64_t bufferOffset = 0) const;
        void uploadStrokeVertices(const wgpu::Queue &queue,
                                  const PathCoverVertex *vertices,
                                  uint64_t byteSize,
                                  uint64_t bufferOffset = 0) const;
        void uploadInstances(const wgpu::Queue &queue,
                             const PathInstance *instances,
                             uint64_t byteSize,
                             uint64_t bufferOffset = 0) const;

        [[nodiscard]] const wgpu::BindGroup &getBindGroup() const;
        [[nodiscard]] const wgpu::RenderPipeline &
        getStencilPipeline(bool evenOddFill) const;
        [[nodiscard]] const wgpu::RenderPipeline &
        getCoverPipeline(bool transparent, bool writePicking = true) const;
        [[nodiscard]] const wgpu::RenderPipeline &
        getStrokePipeline(bool transparent, bool writePicking = true) const;
        [[nodiscard]] const wgpu::RenderPipeline &
        getStrokeStencilClearPipeline() const;
        [[nodiscard]] const wgpu::Buffer &getStencilVertexBuffer() const;
        [[nodiscard]] const wgpu::Buffer &getCoverVertexBuffer() const;
        [[nodiscard]] const wgpu::Buffer &getStrokeVertexBuffer() const;
        [[nodiscard]] const wgpu::Buffer &getInstanceBuffer() const;

        void drawPath(wgpu::RenderPassEncoder &renderPass,
                      uint32_t firstStencilVertex,
                      uint32_t stencilVertexCount,
                      uint32_t firstCoverVertex,
                      uint32_t coverVertexCount,
                      uint32_t firstInstance,
                      bool transparent,
                      bool evenOddFill) const;
        void drawStroke(wgpu::RenderPassEncoder &renderPass,
                        uint32_t firstVertex,
                        uint32_t vertexCount,
                        uint32_t firstInstance,
                        bool transparent) const;

      private:
        void createShader();
        void createBindGroupLayout();
        void createBindGroup();
        void createPipelineState();

        wgpu::Device m_device;
        wgpu::TextureFormat m_targetFormat = wgpu::TextureFormat::BGRA8Unorm;
        wgpu::TextureFormat m_pickingFormat = wgpu::TextureFormat::Undefined;
        std::unique_ptr<Bess::Wgpu::WgpuShader> m_shader;
        wgpu::RenderPipeline m_stencilPipeline;
        wgpu::RenderPipeline m_evenOddStencilPipeline;
        wgpu::RenderPipeline m_opaqueCoverPipeline;
        wgpu::RenderPipeline m_transparentCoverPipeline;
        wgpu::RenderPipeline m_opaqueStrokePipeline;
        wgpu::RenderPipeline m_transparentStrokePipeline;
        wgpu::RenderPipeline m_opaqueCoverNoPickingPipeline;
        wgpu::RenderPipeline m_transparentCoverNoPickingPipeline;
        wgpu::RenderPipeline m_opaqueStrokeNoPickingPipeline;
        wgpu::RenderPipeline m_transparentStrokeNoPickingPipeline;
        wgpu::RenderPipeline m_transparentStrokeStencilClearPipeline;
        wgpu::BindGroupLayout m_bindGroupLayout;
        wgpu::BindGroup m_bindGroup;
        wgpu::Buffer m_frameBuffer;
        uint64_t m_frameBufferSize = 0;
        wgpu::Buffer m_stencilVertexBuffer;
        uint64_t m_stencilVertexBufferSize = 0;
        wgpu::Buffer m_coverVertexBuffer;
        uint64_t m_coverVertexBufferSize = 0;
        wgpu::Buffer m_strokeVertexBuffer;
        uint64_t m_strokeVertexBufferSize = 0;
        wgpu::Buffer m_instanceBuffer;
        uint64_t m_instanceBufferSize = 0;
    };

} // namespace Bess::Wgpu::Piplines
