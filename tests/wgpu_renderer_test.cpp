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

namespace {
    bool pointStrictlyInTriangle(const glm::vec2 &p,
                                 const glm::vec2 &a,
                                 const glm::vec2 &b,
                                 const glm::vec2 &c) {
        const glm::vec2 v0 = c - a;
        const glm::vec2 v1 = b - a;
        const glm::vec2 v2 = p - a;
        const float dot00 = glm::dot(v0, v0);
        const float dot01 = glm::dot(v0, v1);
        const float dot02 = glm::dot(v0, v2);
        const float dot11 = glm::dot(v1, v1);
        const float dot12 = glm::dot(v1, v2);
        const float denom = (dot00 * dot11) - (dot01 * dot01);
        if (std::abs(denom) < 1e-8f) {
            return false;
        }
        const float invDenom = 1.f / denom;
        const float u = ((dot11 * dot02) - (dot01 * dot12)) * invDenom;
        const float v = ((dot00 * dot12) - (dot01 * dot02)) * invDenom;
        constexpr float kEdgeEps = 1e-3f;
        return u > kEdgeEps && v > kEdgeEps && (u + v) < (1.f - kEdgeEps);
    }

    size_t countStrictlyCoveringTriangles(
        const std::vector<Bess::Wgpu::Piplines::PathCoverVertex> &vertices,
        const glm::vec2 &pt) {
        size_t hits = 0;
        for (size_t i = 0; i + 2 < vertices.size(); i += 3) {
            const glm::vec2 a{vertices[i + 0].position[0],
                              vertices[i + 0].position[1]};
            const glm::vec2 b{vertices[i + 1].position[0],
                              vertices[i + 1].position[1]};
            const glm::vec2 c{vertices[i + 2].position[0],
                              vertices[i + 2].position[1]};
            if (pointStrictlyInTriangle(pt, a, b, c)) {
                ++hits;
            }
        }
        return hits;
    }

    glm::vec2 evalCubicCurve(const glm::vec2 &p0,
                             const glm::vec2 &c1,
                             const glm::vec2 &c2,
                             const glm::vec2 &p1,
                             float t) {
        const float inv = 1.f - t;
        return (inv * inv * inv * p0) + (3.f * inv * inv * t * c1) +
               (3.f * inv * t * t * c2) + (t * t * t * p1);
    }

    glm::vec2 evalCubicTangent(const glm::vec2 &p0,
                               const glm::vec2 &c1,
                               const glm::vec2 &c2,
                               const glm::vec2 &p1,
                               float t) {
        const float inv = 1.f - t;
        const glm::vec2 d = (3.f * inv * inv * (c1 - p0)) +
                            (6.f * inv * t * (c2 - c1)) +
                            (3.f * t * t * (p1 - c2));
        const float len = glm::length(d);
        return len > 1e-5f ? (d / len) : glm::vec2{1.f, 0.f};
    }

    void expectNoBezierStrokeOverlap(
        const std::vector<Bess::Wgpu::Piplines::PathCoverVertex> &verts,
        const glm::vec2 &p0,
        const glm::vec2 &c1,
        const glm::vec2 &c2,
        const glm::vec2 &p1,
        float halfWidth) {
        ASSERT_FALSE(verts.empty());
        ASSERT_EQ(verts.size() % 3u, 0u);

        size_t coveredSamples = 0;
        for (int i = 1; i < 160; ++i) {
            const float t = static_cast<float>(i) / 160.f;
            const glm::vec2 pt = evalCubicCurve(p0, c1, c2, p1, t);
            const glm::vec2 dir = evalCubicTangent(p0, c1, c2, p1, t);
            const glm::vec2 n{-dir.y, dir.x};
            for (int lane = -3; lane <= 3; ++lane) {
                const float offset =
                    (static_cast<float>(lane) / 3.f) * (halfWidth * 0.85f);
                const glm::vec2 sample = pt + (n * offset);
                const size_t cov = countStrictlyCoveringTriangles(verts, sample);
                EXPECT_LE(cov, 1u)
                    << "Overlap detected at t=" << t << " lane=" << lane
                    << " pos=(" << sample.x << ", " << sample.y << ")";
                if (cov == 1u) {
                    ++coveredSamples;
                }
            }
        }
        EXPECT_GT(coveredSamples, 400u);
    }
} // namespace

TEST(WgpuRendererTest, TranslucentCubicBezierStrokeHasNoTriangleOverlap) {
    using Bess::Core::Renderer::PathCommand;
    using Bess::Core::Renderer::PathCommandKind;
    using Bess::Core::Renderer::PathLineCap;
    using Bess::Core::Renderer::PathLineJoin;
    using Bess::Core::Renderer::PathProps;
    using Bess::Wgpu::PathBakeMetrics;

    PathProps props;
    props.strokeColor = Bess::Core::Renderer::Color(0.2f, 0.9f, 0.4f, 0.25f);
    props.strokeSize = 6.0f;
    props.renderFill = false;
    props.closePath = false;
    props.lineCap = PathLineCap::Round;
    props.lineJoin = PathLineJoin::Round;

    const PathBakeMetrics metrics{.screenScale = 1.0f, .pixelWorldSize = 1.0f};

    // Gentle forward S-curve (standard Bezier wire).
    {
        const glm::vec2 p0{0.f, 0.f};
        const glm::vec2 c1{110.f, 0.f};
        const glm::vec2 c2{110.f, 140.f};
        const glm::vec2 p1{220.f, 140.f};
        const std::vector<PathCommand> cmds{
            {.kind = PathCommandKind::Move, .p = p0},
            {.kind = PathCommandKind::Cubic,
             .p = p1,
             .control = c1,
             .control2 = c2},
        };
        const auto verts =
            Bess::Wgpu::bakePathSubmission(cmds, props, metrics).strokeVertices;
        expectNoBezierStrokeOverlap(verts, p0, c1, c2, p1, 3.0f);
    }

    // Steep forward S-curve (high vertical span, non-self-overlapping).
    {
        const glm::vec2 p0{0.f, 0.f};
        const glm::vec2 c1{120.f, 0.f};
        const glm::vec2 c2{60.f, 240.f};
        const glm::vec2 p1{180.f, 240.f};
        const std::vector<PathCommand> cmds{
            {.kind = PathCommandKind::Move, .p = p0},
            {.kind = PathCommandKind::Cubic,
             .p = p1,
             .control = c1,
             .control2 = c2},
        };
        const auto verts =
            Bess::Wgpu::bakePathSubmission(cmds, props, metrics).strokeVertices;
        expectNoBezierStrokeOverlap(verts, p0, c1, c2, p1, 3.0f);
    }
}

TEST(WgpuRendererTest,
     TranslucentHairpinBezierOrdersCoreBeforeFringeAndKeepsRangesSeparate) {
    using Bess::Core::Renderer::PathCommand;
    using Bess::Core::Renderer::PathCommandKind;
    using Bess::Core::Renderer::PathLineCap;
    using Bess::Core::Renderer::PathLineJoin;
    using Bess::Core::Renderer::PathProps;
    using Bess::Wgpu::PathBakeMetrics;
    using Bess::Wgpu::PathBatch;
    using Bess::Wgpu::PathStrokeBatch;

    PathProps props;
    props.strokeColor = Bess::Core::Renderer::Color(0.2f, 0.9f, 0.4f, 0.25f);
    props.strokeSize = 6.0f;
    props.renderFill = false;
    props.closePath = false;
    props.lineCap = PathLineCap::Round;
    props.lineJoin = PathLineJoin::Round;

    // Tight backward hairpin Bezier where opposite arms come within strokeWidth.
    const std::vector<PathCommand> hairpin{
        {.kind = PathCommandKind::Move, .p = {180.f, 0.f}},
        {.kind = PathCommandKind::Cubic,
         .p = {0.f, 70.f},
         .control = {270.f, 0.f},
         .control2 = {-90.f, 70.f}},
    };
    const PathBakeMetrics metrics{.screenScale = 1.0f, .pixelWorldSize = 1.0f};
    const auto verts =
        Bess::Wgpu::bakePathSubmission(hairpin, props, metrics).strokeVertices;
    ASSERT_FALSE(verts.empty());
    ASSERT_EQ(verts.size() % 3u, 0u);

    // Every solid core triangle must precede every AA fringe triangle so the
    // stencil guard (Equal 0 -> IncrementClamp) lets core win over fringes.
    bool seenFringe = false;
    size_t coreTris = 0;
    size_t fringeTris = 0;
    for (size_t i = 0; i + 2 < verts.size(); i += 3) {
        const float minA = std::min({verts[i + 0].color[3],
                                     verts[i + 1].color[3],
                                     verts[i + 2].color[3]});
        const bool isFringe = minA < (props.strokeColor.a - 1e-4f);
        if (isFringe) {
            seenFringe = true;
            ++fringeTris;
        } else {
            EXPECT_FALSE(seenFringe)
                << "Core triangle emitted after AA fringe triangle at index "
                << i;
            ++coreTris;
        }
    }
    EXPECT_GT(coreTris, 0u);
    EXPECT_GT(fringeTris, 0u);

    // Translucent strokes must stay in distinct draw ranges so each stroke
    // stencil-guards its own self-overlaps independently; opaque strokes still
    // coalesce into one range.
    PathBatch opaqueFill, transparentFill;
    PathStrokeBatch opaqueStroke, transparentStroke;
    Bess::Wgpu::submitPathCommands(hairpin,
                                   props,
                                   metrics,
                                   10,
                                   opaqueFill,
                                   transparentFill,
                                   opaqueStroke,
                                   transparentStroke);
    Bess::Wgpu::submitPathCommands(hairpin,
                                   props,
                                   metrics,
                                   11,
                                   opaqueFill,
                                   transparentFill,
                                   opaqueStroke,
                                   transparentStroke);
    EXPECT_EQ(transparentStroke.drawCount(), 2u);

    PathProps opaqueProps = props;
    opaqueProps.strokeColor.a = 1.0f;
    Bess::Wgpu::submitPathCommands(hairpin,
                                   opaqueProps,
                                   metrics,
                                   20,
                                   opaqueFill,
                                   transparentFill,
                                   opaqueStroke,
                                   transparentStroke);
    Bess::Wgpu::submitPathCommands(hairpin,
                                   opaqueProps,
                                   metrics,
                                   21,
                                   opaqueFill,
                                   transparentFill,
                                   opaqueStroke,
                                   transparentStroke);
    EXPECT_EQ(opaqueStroke.drawCount(), 1u);
}

TEST(WgpuRendererTest, TranslucentStyledCubicBezierStrokeHasNoTriangleOverlap) {
    using Bess::Core::Renderer::PathCommand;
    using Bess::Core::Renderer::PathCommandKind;
    using Bess::Core::Renderer::PathCommandStroke;
    using Bess::Core::Renderer::PathLineCap;
    using Bess::Core::Renderer::PathLineJoin;
    using Bess::Core::Renderer::PathProps;
    using Bess::Wgpu::PathBakeMetrics;

    PathProps props;
    props.strokeColor = Bess::Core::Renderer::Color(0.2f, 0.9f, 0.4f, 0.22f);
    props.strokeSize = 6.0f;
    props.renderFill = false;
    props.closePath = false;
    props.lineCap = PathLineCap::Round;
    props.lineJoin = PathLineJoin::Round;

    const glm::vec2 p0{0.f, 0.f};
    const glm::vec2 c1{100.f, 0.f};
    const glm::vec2 c2{100.f, 120.f};
    const glm::vec2 p1{200.f, 120.f};
    const std::vector<PathCommand> cmds{
        {.kind = PathCommandKind::Move, .p = p0},
        {.kind = PathCommandKind::Cubic,
         .p = p1,
         .control = c1,
         .control2 = c2,
         .stroke = PathCommandStroke::withWidthAndId(
             6.0f, Bess::PickingId{42u, 0u})},
    };
    const PathBakeMetrics metrics{.screenScale = 1.0f, .pixelWorldSize = 1.0f};
    const auto verts =
        Bess::Wgpu::bakePathSubmission(cmds, props, metrics).strokeVertices;
    expectNoBezierStrokeOverlap(verts, p0, c1, c2, p1, 3.0f);
}

TEST(WgpuRendererTest,
     TranslucentPolylineAndClosedContourStrokesHaveNoTriangleOverlap) {
    using Bess::Core::Renderer::PathCommand;
    using Bess::Core::Renderer::PathCommandKind;
    using Bess::Core::Renderer::PathLineCap;
    using Bess::Core::Renderer::PathLineJoin;
    using Bess::Core::Renderer::PathProps;
    using Bess::Wgpu::PathBakeMetrics;

    const PathBakeMetrics metrics{.screenScale = 1.0f, .pixelWorldSize = 1.0f};
    const std::vector<PathCommand> zWire{
        {.kind = PathCommandKind::Move, .p = {0.f, 0.f}},
        {.kind = PathCommandKind::Line, .p = {80.f, 0.f}},
        {.kind = PathCommandKind::Line, .p = {80.f, 80.f}},
        {.kind = PathCommandKind::Line, .p = {160.f, 80.f}},
    };

    const PathLineJoin joins[] = {
        PathLineJoin::Round, PathLineJoin::Bevel, PathLineJoin::Miter};
    for (const PathLineJoin join : joins) {
        for (const float jointRadius : {0.f, 8.f}) {
            PathProps props;
            props.strokeColor =
                Bess::Core::Renderer::Color(1.f, 0.8f, 0.2f, 0.25f);
            props.strokeSize = 6.0f;
            props.renderFill = false;
            props.closePath = false;
            props.lineCap = PathLineCap::Round;
            props.lineJoin = join;
            props.jointRadius = jointRadius;

            const auto verts =
                Bess::Wgpu::bakePathSubmission(zWire, props, metrics)
                    .strokeVertices;
            ASSERT_FALSE(verts.empty());

            // Sample dense grid around the two 90-degree corners (80,0) and (80,80).
            for (const glm::vec2 corner :
                 {glm::vec2{80.f, 0.f}, glm::vec2{80.f, 80.f}}) {
                for (int dx = -12; dx <= 12; ++dx) {
                    for (int dy = -12; dy <= 12; ++dy) {
                        const glm::vec2 sample =
                            corner +
                            glm::vec2(static_cast<float>(dx) * 0.73f + 0.17f,
                                      static_cast<float>(dy) * 0.73f + 0.13f);
                        EXPECT_LE(countStrictlyCoveringTriangles(verts, sample),
                                  1u)
                            << "Corner overlap at join="
                            << static_cast<int>(join)
                            << " jointRadius=" << jointRadius << " sample=("
                            << sample.x << ", " << sample.y << ")";
                    }
                }
            }
        }
    }

    // Closed translucent square contour.
    const std::vector<PathCommand> square{
        {.kind = PathCommandKind::Move, .p = {0.f, 0.f}},
        {.kind = PathCommandKind::Line, .p = {60.f, 0.f}},
        {.kind = PathCommandKind::Line, .p = {60.f, 60.f}},
        {.kind = PathCommandKind::Line, .p = {0.f, 60.f}},
        {.kind = PathCommandKind::Close},
    };
    PathProps closedProps;
    closedProps.strokeColor =
        Bess::Core::Renderer::Color(0.3f, 0.6f, 1.f, 0.3f);
    closedProps.strokeSize = 6.0f;
    closedProps.renderFill = false;
    closedProps.closePath = true;
    closedProps.lineJoin = PathLineJoin::Round;
    const auto closedVerts =
        Bess::Wgpu::bakePathSubmission(square, closedProps, metrics)
            .strokeVertices;
    ASSERT_FALSE(closedVerts.empty());
    for (int dx = -8; dx <= 8; ++dx) {
        for (int dy = -8; dy <= 8; ++dy) {
            const glm::vec2 sample{
                static_cast<float>(dx) * 0.61f + 0.19f,
                static_cast<float>(dy) * 0.61f + 0.11f};
            EXPECT_LE(countStrictlyCoveringTriangles(closedVerts, sample), 1u)
                << "Closed seam overlap at (" << sample.x << ", " << sample.y
                << ")";
        }
    }
}
