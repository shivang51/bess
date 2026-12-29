#include "bess_wgpu/path_baker.h"
#include "bess_wgpu/wgpu_renderer_2d.h"

#include <gtest/gtest.h>

TEST(WgpuRendererTest, OptimalAndSuboptimalSurfaceTexturesArePresentable) {
    using Bess::Wgpu::Detail::isPresentableSurfaceTextureStatus;
    using Status = wgpu::SurfaceGetCurrentTextureStatus;

    EXPECT_TRUE(isPresentableSurfaceTextureStatus(Status::SuccessOptimal));
    EXPECT_TRUE(isPresentableSurfaceTextureStatus(Status::SuccessSuboptimal));
    EXPECT_FALSE(isPresentableSurfaceTextureStatus(Status::Timeout));
    EXPECT_FALSE(isPresentableSurfaceTextureStatus(Status::Outdated));
    EXPECT_FALSE(isPresentableSurfaceTextureStatus(Status::Lost));
    EXPECT_FALSE(isPresentableSurfaceTextureStatus(Status::Error));
}

TEST(WgpuRendererTest, PathStrokeBatchCoalescesConsecutiveSameZStrokes) {
    using Bess::Core::Renderer::PathProps;
    using Bess::Wgpu::PathStrokeBatch;
    using Bess::Wgpu::Piplines::PathCoverVertex;

    PathStrokeBatch batch;
    std::vector<PathCoverVertex> tri(3);
    PathProps wireProps;
    wireProps.zIndex = -1.0f;
    wireProps.writePicking = true;

    // Three consecutive wires at the same Z collapse into a single draw range.
    batch.push(tri, wireProps, 10);
    batch.push(tri, wireProps, 11);
    batch.push(tri, wireProps, 12);
    EXPECT_EQ(batch.drawCount(), 1u);
    EXPECT_EQ(batch.instanceCount(), 1u);
    EXPECT_EQ(batch.vertexCount(), 9u);

    // A non-consecutive submitOrder preserves interleaving with other batches.
    batch.push(tri, wireProps, 15);
    EXPECT_EQ(batch.drawCount(), 2u);
    EXPECT_EQ(batch.instanceCount(), 2u);

    // A different zIndex also starts a new draw range.
    PathProps highlightProps = wireProps;
    highlightProps.zIndex = -0.85f;
    batch.push(tri, highlightProps, 16);
    EXPECT_EQ(batch.drawCount(), 3u);
    EXPECT_EQ(batch.vertexCount(), 15u);
}
