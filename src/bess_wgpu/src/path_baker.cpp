#include "bess_wgpu/path_baker.h"

#include "bess_core/renderer/renderer_types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

namespace Bess::Wgpu {

    using Core::Renderer::Color;
    using Core::Renderer::PathCommand;
    using Core::Renderer::PathCommandKind;
    using Core::Renderer::PathCommandStroke;
    using Core::Renderer::PathFillRule;
    using Core::Renderer::PathLineCap;
    using Core::Renderer::PathLineJoin;
    using Core::Renderer::PathProps;
    using Core::Renderer::QuadRenderPass;
    using Core::Renderer::Renderer2DExtent;
    using Core::Renderer::RenderTransformMode;

    namespace {

        using Piplines::PathCoverVertex;
        using Piplines::PathInstance;
        using Piplines::PathStencilVertex;

        constexpr uint32_t kPathCurveTypeLine = 0;
        constexpr uint32_t kPathCurveTypeQuadratic = 1;
        constexpr uint32_t kPathFlagApplyCameraTransform = 1u << 0u;

        struct StyledStrokeSegment {
            glm::vec2 from{0.f};
            glm::vec2 to{0.f};
            float fromHalfWidth = 0.5f;
            float toHalfWidth = 0.5f;
            PickingId id = PickingId::invalid();
            bool roundJoinAfter = true;
        };

        struct StrokeContourPoint {
            glm::vec2 pos{0.f};
            bool roundable = true;
        };

        struct FilletArc {
            bool enabled = false;
            glm::vec2 in{0.f};
            glm::vec2 out{0.f};
            glm::vec2 center{0.f};
            float radius = 0.f;
            float startAngle = 0.f;
            float deltaAngle = 0.f;
        };

        bool hasPathFill(const PathProps &props);
        bool pathHasDrawableStroke(std::span<const PathCommand> commands,
                                   const PathProps &props);

        uint32_t pathTransformFlags(const PathProps &props) {
            return props.transformMode == RenderTransformMode::Camera
                       ? kPathFlagApplyCameraTransform
                       : 0u;
        }

        PathInstance makePathInstance(const PathProps &props) {
            PathInstance instance{};
            instance.position[0] = props.position.x;
            instance.position[1] = props.position.y;
            instance.position[2] = props.zIndex;
            instance.scale[0] = props.scale.x;
            instance.scale[1] = props.scale.y;
            instance.rotation = props.rotation;
            instance.flags = pathTransformFlags(props);
            return instance;
        }

        bool samePathInstance(const PathInstance &a,
                              const PathInstance &b) noexcept {
            return a.position[0] == b.position[0] &&
                   a.position[1] == b.position[1] &&
                   a.position[2] == b.position[2] &&
                   a.scale[0] == b.scale[0] && a.scale[1] == b.scale[1] &&
                   a.rotation == b.rotation && a.flags == b.flags;
        }

        float pathObjectScale(const PathProps &props) {
            return std::max(std::abs(props.scale.x), std::abs(props.scale.y));
        }

        bool hasPathLinearTransform(const PathProps &props) {
            return std::abs(props.scale.x - 1.f) > 0.0001f ||
                   std::abs(props.scale.y - 1.f) > 0.0001f ||
                   std::abs(props.rotation) > 0.0001f;
        }

        PathBakeMetrics scalePathBakeMetrics(const PathBakeMetrics &metrics,
                                             const PathProps &props) {
            PathBakeMetrics scaled = metrics;
            const float objectScale = pathObjectScale(props);
            if (objectScale > 0.0001f) {
                scaled.screenScale *= objectScale;
                scaled.pixelWorldSize /= objectScale;
            }
            return scaled;
        }

        glm::vec2 transformPathPointLinear(const glm::vec2 &point,
                                           const PathProps &props) {
            const glm::vec2 scaled = point * props.scale;
            if (std::abs(props.rotation) <= 0.0001f) {
                return scaled;
            }

            const float sinAngle = std::sin(props.rotation);
            const float cosAngle = std::cos(props.rotation);
            return {scaled.x * cosAngle - scaled.y * sinAngle,
                    scaled.x * sinAngle + scaled.y * cosAngle};
        }

        PathCommand transformPathCommandLinear(PathCommand command,
                                               const PathProps &props) {
            switch (command.kind) {
            case PathCommandKind::Move:
            case PathCommandKind::Line:
                command.p = transformPathPointLinear(command.p, props);
                break;
            case PathCommandKind::Quad:
                command.p = transformPathPointLinear(command.p, props);
                command.control =
                    transformPathPointLinear(command.control, props);
                break;
            case PathCommandKind::Cubic:
                command.p = transformPathPointLinear(command.p, props);
                command.control =
                    transformPathPointLinear(command.control, props);
                command.control2 =
                    transformPathPointLinear(command.control2, props);
                break;
            case PathCommandKind::Close:
                break;
            }
            return command;
        }

        std::vector<PathCommand>
        transformPathCommandsLinear(std::span<const PathCommand> commands,
                                    const PathProps &props) {
            std::vector<PathCommand> transformed;
            transformed.reserve(commands.size());
            for (const PathCommand &command : commands) {
                transformed.push_back(
                    transformPathCommandLinear(command, props));
            }
            return transformed;
        }

        PathProps makeLinearBakedStrokeProps(const PathProps &props) {
            PathProps strokeProps = props;
            strokeProps.jointRadius =
                std::max(props.jointRadius * pathObjectScale(props), 0.f);
            strokeProps.position = {0.f, 0.f};
            strokeProps.scale = {1.f, 1.f};
            strokeProps.rotation = 0.f;
            strokeProps.zIndex = 0.f;
            return strokeProps;
        }

        PathProps makeLinearBakedStrokeSubmitProps(const PathProps &props) {
            PathProps strokeProps = props;
            strokeProps.scale = {1.f, 1.f};
            strokeProps.rotation = 0.f;
            return strokeProps;
        }

        void applyPathTransformFlags(BakedPath &path, uint32_t flags) {
            for (auto &vertex : path.stencilVertices) {
                vertex.flags = flags;
            }
            for (auto &vertex : path.coverVertices) {
                vertex.flags = flags;
            }
        }
        float strokeSizeForCommand(const PathCommand &command,
                                   const PathProps &props);
        PickingId pickingIdForCommand(const PathCommand &command,
                                      const PathProps &props);
        bool isFillTransparent(const PathProps &props);
        bool isStrokeTransparent(const PathProps &props);

        float halfWidthForCommand(const PathCommand &command,
                                  const PathProps &props,
                                  const PathBakeMetrics &metrics);
        void
        appendSolidStyledPolyline(std::vector<StyledStrokeSegment> &contour,
                                  const std::vector<glm::vec2> &points,
                                  float halfWidth,
                                  const PickingId &id);
        void appendDashedStyledPolyline(std::vector<PathCoverVertex> &vertices,
                                        const std::vector<glm::vec2> &points,
                                        float halfWidth,
                                        const PickingId &id,
                                        const PathCommandStroke &stroke,
                                        const PathProps &props,
                                        const StrokeMeshParams &mesh);

        bool hasPathFill(const PathProps &props) {
            return props.renderFill && props.fillColor.a > 0.f;
        }

        bool pathHasDrawableStroke(std::span<const PathCommand> commands,
                                   const PathProps &props) {
            if (props.strokeColor.a <= 0.f) {
                return false;
            }
            if (props.strokeSize > 0.f) {
                return true;
            }
            return std::any_of(commands.begin(),
                               commands.end(),
                               [](const PathCommand &command) {
                                   return command.stroke.width > 0.f;
                               });
        }

        float strokeSizeForCommand(const PathCommand &command,
                                   const PathProps &props) {
            return command.stroke.width > 0.f ? command.stroke.width
                                              : props.strokeSize;
        }

        PickingId pickingIdForCommand(const PathCommand &command,
                                      const PathProps &props) {
            return command.stroke.hasIdOverride() ? command.stroke.id
                                                  : props.id;
        }

        bool commandNeedsStyledStrokeBaker(const PathCommand &command) {
            return command.kind != Core::Renderer::PathCommandKind::Move &&
                   command.stroke.isStyled();
        }

        bool pathNeedsStyledStrokeBaker(std::span<const PathCommand> commands,
                                        const PathProps &props) {
            if (props.strokeSize <= 0.f) {
                return true;
            }
            return std::any_of(commands.begin(),
                               commands.end(),
                               commandNeedsStyledStrokeBaker);
        }

        bool isFillTransparent(const PathProps &props) {
            using Core::Renderer::QuadRenderPass;
            if (props.renderPass == QuadRenderPass::Opaque) {
                return false;
            }
            if (props.renderPass == QuadRenderPass::Transparent) {
                return true;
            }
            return props.fillColor.a < 0.999f;
        }

        bool isStrokeTransparent(const PathProps &props) {
            using Core::Renderer::QuadRenderPass;
            if (props.renderPass == QuadRenderPass::Opaque) {
                return false;
            }
            if (props.renderPass == QuadRenderPass::Transparent) {
                return true;
            }
            return props.strokeColor.a < 0.999f;
        }

        float signedArea2(const glm::vec2 &a,
                          const glm::vec2 &b,
                          const glm::vec2 &c) {
            const glm::vec2 ab = b - a;
            const glm::vec2 ac = c - a;
            return (ab.x * ac.y) - (ab.y * ac.x);
        }

        bool nearlyDegenerateTriangle(const glm::vec2 &a,
                                      const glm::vec2 &b,
                                      const glm::vec2 &c) {
            return std::abs(signedArea2(a, b, c)) < 0.0001f;
        }

        void setStencilVertex(PathStencilVertex &vertex,
                              const glm::vec2 &pos,
                              float z,
                              const glm::vec2 &curveCoord,
                              uint32_t curveType) {
            vertex.position[0] = pos.x;
            vertex.position[1] = pos.y;
            vertex.position[2] = z;
            vertex.curveCoord[0] = curveCoord.x;
            vertex.curveCoord[1] = curveCoord.y;
            vertex.curveType = curveType;
        }

        void appendStencilTriangle(std::vector<PathStencilVertex> &vertices,
                                   const glm::vec2 &p0,
                                   const glm::vec2 &p1,
                                   const glm::vec2 &p2,
                                   float z,
                                   const glm::vec2 &c0,
                                   const glm::vec2 &c1,
                                   const glm::vec2 &c2,
                                   uint32_t curveType) {
            if (nearlyDegenerateTriangle(p0, p1, p2)) {
                return;
            }
            const size_t base = vertices.size();
            vertices.resize(base + 3);
            setStencilVertex(vertices[base + 0], p0, z, c0, curveType);
            setStencilVertex(vertices[base + 1], p1, z, c1, curveType);
            setStencilVertex(vertices[base + 2], p2, z, c2, curveType);
        }

        void appendLineAnchorTriangle(std::vector<PathStencilVertex> &vertices,
                                      const glm::vec2 &anchor,
                                      const glm::vec2 &from,
                                      const glm::vec2 &to,
                                      float z) {
            appendStencilTriangle(vertices,
                                  anchor,
                                  from,
                                  to,
                                  z,
                                  glm::vec2(0.f),
                                  glm::vec2(0.f),
                                  glm::vec2(0.f),
                                  kPathCurveTypeLine);
        }

        void appendQuadraticHull(std::vector<PathStencilVertex> &vertices,
                                 const glm::vec2 &from,
                                 const glm::vec2 &control,
                                 const glm::vec2 &to,
                                 float z) {
            appendStencilTriangle(vertices,
                                  from,
                                  control,
                                  to,
                                  z,
                                  glm::vec2(0.f, 0.f),
                                  glm::vec2(0.5f, 0.f),
                                  glm::vec2(1.f, 1.f),
                                  kPathCurveTypeQuadratic);
        }

        void
        growBounds(glm::vec2 &minPt, glm::vec2 &maxPt, const glm::vec2 &p) {
            minPt = glm::min(minPt, p);
            maxPt = glm::max(maxPt, p);
        }

        void setCoverVertex(PathCoverVertex &vertex,
                            const glm::vec2 &pos,
                            float z,
                            const Core::Renderer::Color &color,
                            const PickingId &id,
                            uint32_t flags) {
            vertex.position[0] = pos.x;
            vertex.position[1] = pos.y;
            vertex.position[2] = z;
            vertex.color[0] = color.r;
            vertex.color[1] = color.g;
            vertex.color[2] = color.b;
            vertex.color[3] = color.a;
            vertex.id[0] = id.runtimeId;
            vertex.id[1] = id.info;
            vertex.flags = flags;
        }

        std::array<PathCoverVertex, 6>
        makeCoverVertices(const glm::vec2 &minPt,
                          const glm::vec2 &maxPt,
                          const PathProps &props) {
            std::array<PathCoverVertex, 6> vertices{};
            const glm::vec2 p0(minPt.x, minPt.y);
            const glm::vec2 p1(maxPt.x, minPt.y);
            const glm::vec2 p2(minPt.x, maxPt.y);
            const glm::vec2 p3(maxPt.x, maxPt.y);
            const uint32_t flags = pathTransformFlags(props);

            setCoverVertex(vertices[0],
                           p0,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            setCoverVertex(vertices[1],
                           p1,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            setCoverVertex(vertices[2],
                           p2,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            setCoverVertex(vertices[3],
                           p2,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            setCoverVertex(vertices[4],
                           p1,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            setCoverVertex(vertices[5],
                           p3,
                           props.zIndex,
                           props.fillColor,
                           props.id,
                           flags);
            return vertices;
        }

        glm::vec2 evalQuadratic(const glm::vec2 &p0,
                                const glm::vec2 &control,
                                const glm::vec2 &p1,
                                float t) {
            const float invT = 1.f - t;
            return (invT * invT * p0) + (2.f * invT * t * control) +
                   (t * t * p1);
        }

        glm::vec2 evalCubic(const glm::vec2 &p0,
                            const glm::vec2 &control1,
                            const glm::vec2 &control2,
                            const glm::vec2 &p1,
                            float t) {
            const float invT = 1.f - t;
            const float invT2 = invT * invT;
            const float t2 = t * t;
            return (invT2 * invT * p0) + (3.f * invT2 * t * control1) +
                   (3.f * invT * t2 * control2) + (t2 * t * p1);
        }

        float curveTolerance(const PathProps &props,
                             const PathBakeMetrics &metrics) {
            return std::max(props.curveTolerance * metrics.pixelWorldSize,
                            0.001f);
        }

        int quadraticSegmentCount(const glm::vec2 &p0,
                                  const glm::vec2 &control,
                                  const glm::vec2 &p1,
                                  const PathProps &props,
                                  const PathBakeMetrics &metrics) {
            const float controlNet =
                glm::distance(p0, control) + glm::distance(control, p1);
            const float curvature = glm::length(p0 - (2.f * control) + p1);
            const float tolerance = curveTolerance(props, metrics);
            const float lengthSegments = std::ceil(controlNet / 24.f);
            const float curveSegments =
                std::ceil(std::sqrt(curvature / tolerance));
            return std::clamp(
                static_cast<int>(std::max(lengthSegments, curveSegments)),
                1,
                128);
        }

        int cubicSegmentCount(const glm::vec2 &p0,
                              const glm::vec2 &control1,
                              const glm::vec2 &control2,
                              const glm::vec2 &p1,
                              const PathProps &props,
                              const PathBakeMetrics &metrics) {
            const float controlNet = glm::distance(p0, control1) +
                                     glm::distance(control1, control2) +
                                     glm::distance(control2, p1);
            const float curvature =
                std::max(glm::length(p0 - (2.f * control1) + control2),
                         glm::length(control1 - (2.f * control2) + p1));
            const float tolerance = curveTolerance(props, metrics);
            const float lengthSegments = std::ceil(controlNet / 18.f);
            const float curveSegments =
                std::ceil(std::sqrt((3.f * curvature) / tolerance));
            return std::clamp(
                static_cast<int>(std::max(lengthSegments, curveSegments)),
                1,
                192);
        }

        glm::vec2 safeNormalize(const glm::vec2 &v) {
            const float len = glm::length(v);
            if (len < 0.0001f) {
                return {1.f, 0.f};
            }
            return v / len;
        }

        glm::vec2 perpendicular(const glm::vec2 &v) {
            return {-v.y, v.x};
        }

        int roundArcSegmentCount(float arcRadians,
                                 float radius,
                                 const StrokeMeshParams &mesh,
                                 int minSegments,
                                 int maxSegments) {
            const float arc = std::abs(arcRadians);
            if (arc < 0.0001f) {
                return 0;
            }

            const float radiusPixels =
                std::max(radius * mesh.metrics.screenScale, 0.f);
            if (radiusPixels <= 0.001f) {
                return minSegments;
            }

            constexpr float kTolerancePixels = 0.35f;
            const float tolerance =
                std::min(kTolerancePixels, radiusPixels * 0.5f);
            const float cosValue =
                std::clamp(1.f - (tolerance / radiusPixels), -1.f, 1.f);
            const float maxStep = 2.f * std::acos(cosValue);
            const float segmentCount =
                maxStep > 0.0001f ? std::ceil(arc / maxStep)
                                  : std::ceil((arc * radiusPixels) / 4.f);
            return std::clamp(
                static_cast<int>(segmentCount), minSegments, maxSegments);
        }

        glm::vec2
        rotateVector(const glm::vec2 &v, float sinAngle, float cosAngle) {
            return {v.x * cosAngle - v.y * sinAngle,
                    v.x * sinAngle + v.y * cosAngle};
        }

        float effectiveJointRadius(const PathProps &props) {
            if (props.lineJoin != Core::Renderer::PathLineJoin::Round) {
                return 0.f;
            }

            return std::max(props.jointRadius, 0.f);
        }

        bool makeFilletArc(const glm::vec2 &prev,
                           const glm::vec2 &corner,
                           const glm::vec2 &next,
                           float requestedRadius,
                           FilletArc &arc) {
            constexpr float epsilon = 0.0001f;
            arc = {};

            const glm::vec2 prevDelta = prev - corner;
            const glm::vec2 nextDelta = next - corner;
            const float prevLength = glm::length(prevDelta);
            const float nextLength = glm::length(nextDelta);
            if (requestedRadius <= epsilon || prevLength <= epsilon ||
                nextLength <= epsilon) {
                return false;
            }

            const glm::vec2 toPrev = prevDelta / prevLength;
            const glm::vec2 toNext = nextDelta / nextLength;
            const glm::vec2 incomingDir = -toPrev;
            const glm::vec2 outgoingDir = toNext;
            const float turn = (incomingDir.x * outgoingDir.y) -
                               (incomingDir.y * outgoingDir.x);
            if (std::abs(turn) <= epsilon) {
                return false;
            }

            const float cosTheta =
                std::clamp(glm::dot(toPrev, toNext), -1.f, 1.f);
            const float theta = std::acos(cosTheta);
            const float halfTheta = theta * 0.5f;
            const float tanHalfTheta = std::tan(halfTheta);
            const float sinHalfTheta = std::sin(halfTheta);
            if (tanHalfTheta <= epsilon || sinHalfTheta <= epsilon) {
                return false;
            }

            const float maxTangentDistance =
                std::min(prevLength, nextLength) * 0.5f;
            const float tangentDistance =
                std::min(requestedRadius / tanHalfTheta, maxTangentDistance);
            if (tangentDistance <= epsilon) {
                return false;
            }

            const float radius = tangentDistance * tanHalfTheta;
            const glm::vec2 bisector = safeNormalize(toPrev + toNext);
            const float centerDistance = radius / sinHalfTheta;
            const glm::vec2 center = corner + (bisector * centerDistance);
            const glm::vec2 in = corner + (toPrev * tangentDistance);
            const glm::vec2 out = corner + (toNext * tangentDistance);

            float startAngle = std::atan2(in.y - center.y, in.x - center.x);
            float endAngle = std::atan2(out.y - center.y, out.x - center.x);
            if (turn > 0.f) {
                while (endAngle <= startAngle) {
                    endAngle += 2.f * std::numbers::pi_v<float>;
                }
            } else {
                while (endAngle >= startAngle) {
                    endAngle -= 2.f * std::numbers::pi_v<float>;
                }
            }

            arc.enabled = true;
            arc.in = in;
            arc.out = out;
            arc.center = center;
            arc.radius = radius;
            arc.startAngle = startAngle;
            arc.deltaAngle = endAngle - startAngle;
            return true;
        }

        void appendPointIfDistinct(std::vector<glm::vec2> &points,
                                   const glm::vec2 &point) {
            constexpr float epsilon = 0.0001f;
            if (points.empty() ||
                glm::distance(points.back(), point) > epsilon) {
                points.push_back(point);
            }
        }

        void appendArcPoints(std::vector<glm::vec2> &points,
                             const FilletArc &arc,
                             const StrokeMeshParams &mesh) {
            if (!arc.enabled) {
                return;
            }

            const int segments =
                roundArcSegmentCount(arc.deltaAngle, arc.radius, mesh, 1, 48);
            for (int i = 1; i <= segments; ++i) {
                const float t =
                    static_cast<float>(i) / static_cast<float>(segments);
                const float angle = arc.startAngle + (arc.deltaAngle * t);
                appendPointIfDistinct(
                    points,
                    arc.center + (glm::vec2(std::cos(angle), std::sin(angle)) *
                                  arc.radius));
            }
        }

        std::vector<glm::vec2>
        roundedContourPositions(const std::vector<StrokeContourPoint> &points,
                                bool closed,
                                const PathProps &props,
                                const StrokeMeshParams &mesh) {
            std::vector<glm::vec2> rounded;
            if (points.empty()) {
                return rounded;
            }

            const float radius = effectiveJointRadius(props);
            rounded.reserve(points.size());
            if (radius <= 0.f || points.size() < 3) {
                for (const auto &point : points) {
                    appendPointIfDistinct(rounded, point.pos);
                }
                return rounded;
            }

            const size_t count = points.size();
            if (!closed) {
                appendPointIfDistinct(rounded, points.front().pos);
            }

            const size_t begin = closed ? 0u : 1u;
            const size_t end = closed ? count : count - 1u;
            for (size_t i = begin; i < end; ++i) {
                const size_t prev = (i + count - 1u) % count;
                const size_t next = (i + 1u) % count;

                FilletArc arc;
                if (points[i].roundable && makeFilletArc(points[prev].pos,
                                                         points[i].pos,
                                                         points[next].pos,
                                                         radius,
                                                         arc)) {
                    appendPointIfDistinct(rounded, arc.in);
                    appendArcPoints(rounded, arc, mesh);
                    continue;
                }

                appendPointIfDistinct(rounded, points[i].pos);
            }

            if (!closed) {
                appendPointIfDistinct(rounded, points.back().pos);
            }

            return rounded;
        }

        void setStrokeVertex(PathCoverVertex &vertex,
                             const glm::vec2 &pos,
                             const PathProps &props,
                             float alphaScale = 1.f) {
            Core::Renderer::Color color = props.strokeColor;
            color.a *= std::clamp(alphaScale, 0.f, 1.f);
            setCoverVertex(vertex,
                           pos,
                           props.zIndex,
                           color,
                           props.id,
                           pathTransformFlags(props));
        }

        void appendStrokeTriangle(std::vector<PathCoverVertex> &vertices,
                                  const glm::vec2 &a,
                                  const glm::vec2 &b,
                                  const glm::vec2 &c,
                                  const PathProps &props,
                                  float alphaA = 1.f,
                                  float alphaB = 1.f,
                                  float alphaC = 1.f) {
            if (nearlyDegenerateTriangle(a, b, c)) {
                return;
            }
            const size_t base = vertices.size();
            vertices.resize(base + 3);
            setStrokeVertex(vertices[base + 0], a, props, alphaA);
            setStrokeVertex(vertices[base + 1], b, props, alphaB);
            setStrokeVertex(vertices[base + 2], c, props, alphaC);
        }

        void appendRoundCap(std::vector<PathCoverVertex> &vertices,
                            const glm::vec2 &center,
                            const glm::vec2 &capDirection,
                            const PathProps &props,
                            const StrokeMeshParams &mesh,
                            float halfWidth) {
            constexpr float pi = std::numbers::pi_v<float>;
            const glm::vec2 dir = safeNormalize(capDirection);
            const int segments =
                roundArcSegmentCount(pi, halfWidth, mesh, 4, 96);
            if (segments == 0) {
                return;
            }

            glm::vec2 normal = -perpendicular(dir);
            const glm::vec2 finalNormal = perpendicular(dir);
            const float step = pi / static_cast<float>(segments);
            const float stepSin = std::sin(step);
            const float stepCos = std::cos(step);

            glm::vec2 prevInner = center + normal * halfWidth;
            glm::vec2 prevOuter = center + normal * (halfWidth + mesh.fringe);
            for (int i = 1; i <= segments; ++i) {
                normal = i == segments ? finalNormal
                                       : rotateVector(normal, stepSin, stepCos);
                glm::vec2 nextInner = center + normal * halfWidth;
                glm::vec2 nextOuter =
                    center + normal * (halfWidth + mesh.fringe);
                appendStrokeTriangle(
                    vertices, center, prevInner, nextInner, props);
                appendStrokeTriangle(vertices,
                                     prevInner,
                                     prevOuter,
                                     nextInner,
                                     props,
                                     1.f,
                                     0.f,
                                     1.f);
                appendStrokeTriangle(vertices,
                                     nextInner,
                                     prevOuter,
                                     nextOuter,
                                     props,
                                     1.f,
                                     0.f,
                                     0.f);
                prevInner = nextInner;
                prevOuter = nextOuter;
            }
        }

        void appendRoundCap(std::vector<PathCoverVertex> &vertices,
                            const glm::vec2 &center,
                            const glm::vec2 &capDirection,
                            const PathProps &props,
                            const StrokeMeshParams &mesh) {
            appendRoundCap(
                vertices, center, capDirection, props, mesh, mesh.halfWidth);
        }

        void appendRoundJoin(std::vector<PathCoverVertex> &vertices,
                             const glm::vec2 &center,
                             const glm::vec2 &prevOuterNormal,
                             const glm::vec2 &nextOuterNormal,
                             const PathProps &props,
                             const StrokeMeshParams &mesh) {
            float delta =
                std::atan2((prevOuterNormal.x * nextOuterNormal.y) -
                               (prevOuterNormal.y * nextOuterNormal.x),
                           glm::dot(prevOuterNormal, nextOuterNormal));
            if (std::abs(delta) < 0.0001f) {
                return;
            }

            const int segments =
                roundArcSegmentCount(delta, mesh.halfWidth, mesh, 1, 96);
            if (segments == 0) {
                return;
            }
            const float step = delta / static_cast<float>(segments);
            const float stepSin = std::sin(step);
            const float stepCos = std::cos(step);
            glm::vec2 normal = prevOuterNormal;
            glm::vec2 prevInner = center + prevOuterNormal * mesh.halfWidth;
            glm::vec2 prevOuter =
                center + prevOuterNormal * (mesh.halfWidth + mesh.fringe);
            for (int i = 1; i <= segments; ++i) {
                normal = i == segments ? nextOuterNormal
                                       : rotateVector(normal, stepSin, stepCos);
                glm::vec2 nextInner = center + normal * mesh.halfWidth;
                glm::vec2 nextOuter =
                    center + normal * (mesh.halfWidth + mesh.fringe);
                appendStrokeTriangle(
                    vertices, center, prevInner, nextInner, props);
                appendStrokeTriangle(vertices,
                                     prevInner,
                                     prevOuter,
                                     nextInner,
                                     props,
                                     1.f,
                                     0.f,
                                     1.f);
                appendStrokeTriangle(vertices,
                                     nextInner,
                                     prevOuter,
                                     nextOuter,
                                     props,
                                     1.f,
                                     0.f,
                                     0.f);
                prevInner = nextInner;
                prevOuter = nextOuter;
            }
        }

        void appendRoundJoin(std::vector<PathCoverVertex> &vertices,
                             const glm::vec2 &center,
                             const glm::vec2 &prevOuterNormal,
                             const glm::vec2 &nextOuterNormal,
                             float prevHalfWidth,
                             float nextHalfWidth,
                             const PathProps &props,
                             const StrokeMeshParams &mesh) {
            float delta =
                std::atan2((prevOuterNormal.x * nextOuterNormal.y) -
                               (prevOuterNormal.y * nextOuterNormal.x),
                           glm::dot(prevOuterNormal, nextOuterNormal));
            if (std::abs(delta) < 0.0001f) {
                return;
            }

            const float maxHalfWidth = std::max(prevHalfWidth, nextHalfWidth);
            const int segments =
                roundArcSegmentCount(delta, maxHalfWidth, mesh, 1, 96);
            if (segments == 0) {
                return;
            }
            const float step = delta / static_cast<float>(segments);
            const float stepSin = std::sin(step);
            const float stepCos = std::cos(step);
            glm::vec2 normal = prevOuterNormal;
            glm::vec2 prevInner = center + prevOuterNormal * prevHalfWidth;
            glm::vec2 prevOuter =
                center + prevOuterNormal * (prevHalfWidth + mesh.fringe);
            for (int i = 1; i <= segments; ++i) {
                const float t =
                    static_cast<float>(i) / static_cast<float>(segments);
                const float halfWidth =
                    prevHalfWidth + ((nextHalfWidth - prevHalfWidth) * t);
                normal = i == segments ? nextOuterNormal
                                       : rotateVector(normal, stepSin, stepCos);
                glm::vec2 nextInner = center + normal * halfWidth;
                glm::vec2 nextOuter =
                    center + normal * (halfWidth + mesh.fringe);
                appendStrokeTriangle(
                    vertices, center, prevInner, nextInner, props);
                appendStrokeTriangle(vertices,
                                     prevInner,
                                     prevOuter,
                                     nextInner,
                                     props,
                                     1.f,
                                     0.f,
                                     1.f);
                appendStrokeTriangle(vertices,
                                     nextInner,
                                     prevOuter,
                                     nextOuter,
                                     props,
                                     1.f,
                                     0.f,
                                     0.f);
                prevInner = nextInner;
                prevOuter = nextOuter;
            }
        }

        void appendStrokeJoin(std::vector<PathCoverVertex> &vertices,
                              const glm::vec2 &center,
                              const glm::vec2 &prevDir,
                              const glm::vec2 &nextDir,
                              const PathProps &props,
                              const StrokeMeshParams &mesh) {
            const float turn =
                (prevDir.x * nextDir.y) - (prevDir.y * nextDir.x);
            if (std::abs(turn) < 0.0001f) {
                return;
            }

            const glm::vec2 prevNormal = perpendicular(prevDir);
            const glm::vec2 nextNormal = perpendicular(nextDir);
            const glm::vec2 prevLeft = center + prevNormal * mesh.halfWidth;
            const glm::vec2 prevRight = center - prevNormal * mesh.halfWidth;
            const glm::vec2 nextLeft = center + nextNormal * mesh.halfWidth;
            const glm::vec2 nextRight = center - nextNormal * mesh.halfWidth;

            appendStrokeTriangle(vertices, center, prevLeft, nextLeft, props);
            appendStrokeTriangle(vertices, center, nextRight, prevRight, props);

            const float side = turn > 0.f ? -1.f : 1.f;
            const glm::vec2 prevOuterNormal = prevNormal * side;
            const glm::vec2 nextOuterNormal = nextNormal * side;
            const glm::vec2 prevOuter =
                center + prevOuterNormal * mesh.halfWidth;
            const glm::vec2 nextOuter =
                center + nextOuterNormal * mesh.halfWidth;

            if (props.lineJoin == Core::Renderer::PathLineJoin::Round) {
                appendRoundJoin(vertices,
                                center,
                                prevOuterNormal,
                                nextOuterNormal,
                                props,
                                mesh);
                return;
            }

            if (props.lineJoin == Core::Renderer::PathLineJoin::Miter) {
                glm::vec2 miter = prevOuterNormal + nextOuterNormal;
                if (glm::length(miter) > 0.0001f) {
                    miter = safeNormalize(miter);
                    const float denom = glm::dot(miter, nextOuterNormal);
                    if (std::abs(denom) > 0.0001f) {
                        const float miterLength = mesh.halfWidth / denom;
                        const float limit =
                            mesh.halfWidth * std::max(props.miterLimit, 1.f);
                        if (std::abs(miterLength) <= limit) {
                            const glm::vec2 miterPoint =
                                center + miter * miterLength;
                            appendStrokeTriangle(vertices,
                                                 prevOuter,
                                                 miterPoint,
                                                 nextOuter,
                                                 props);
                            return;
                        }
                    }
                }
            }

            appendStrokeTriangle(vertices, center, prevOuter, nextOuter, props);
        }

        void appendStyledStrokeJoin(std::vector<PathCoverVertex> &vertices,
                                    const glm::vec2 &center,
                                    const glm::vec2 &prevDir,
                                    const glm::vec2 &nextDir,
                                    float prevHalfWidth,
                                    float nextHalfWidth,
                                    const PickingId &id,
                                    const PathProps &props,
                                    const StrokeMeshParams &mesh) {
            PathProps joinProps = props;
            joinProps.id = id;

            const float turn =
                (prevDir.x * nextDir.y) - (prevDir.y * nextDir.x);
            if (std::abs(turn) < 0.0001f) {
                return;
            }

            const glm::vec2 prevNormal = perpendicular(prevDir);
            const glm::vec2 nextNormal = perpendicular(nextDir);
            const glm::vec2 prevLeft = center + prevNormal * prevHalfWidth;
            const glm::vec2 prevRight = center - prevNormal * prevHalfWidth;
            const glm::vec2 nextLeft = center + nextNormal * nextHalfWidth;
            const glm::vec2 nextRight = center - nextNormal * nextHalfWidth;

            appendStrokeTriangle(
                vertices, center, prevLeft, nextLeft, joinProps);
            appendStrokeTriangle(
                vertices, center, nextRight, prevRight, joinProps);

            const float side = turn > 0.f ? -1.f : 1.f;
            const glm::vec2 prevOuterNormal = prevNormal * side;
            const glm::vec2 nextOuterNormal = nextNormal * side;
            const glm::vec2 prevOuter =
                center + prevOuterNormal * prevHalfWidth;
            const glm::vec2 nextOuter =
                center + nextOuterNormal * nextHalfWidth;

            if (props.lineJoin == Core::Renderer::PathLineJoin::Round) {
                appendRoundJoin(vertices,
                                center,
                                prevOuterNormal,
                                nextOuterNormal,
                                prevHalfWidth,
                                nextHalfWidth,
                                joinProps,
                                mesh);
                return;
            }

            if (props.lineJoin == Core::Renderer::PathLineJoin::Miter &&
                std::abs(prevHalfWidth - nextHalfWidth) < 0.0001f) {
                glm::vec2 miter = prevOuterNormal + nextOuterNormal;
                if (glm::length(miter) > 0.0001f) {
                    miter = safeNormalize(miter);
                    const float denom = glm::dot(miter, nextOuterNormal);
                    if (std::abs(denom) > 0.0001f) {
                        const float miterLength = nextHalfWidth / denom;
                        const float limit =
                            nextHalfWidth * std::max(props.miterLimit, 1.f);
                        if (std::abs(miterLength) <= limit) {
                            const glm::vec2 miterPoint =
                                center + miter * miterLength;
                            appendStrokeTriangle(vertices,
                                                 prevOuter,
                                                 miterPoint,
                                                 nextOuter,
                                                 joinProps);
                            return;
                        }
                    }
                }
            }

            appendStrokeTriangle(
                vertices, center, prevOuter, nextOuter, joinProps);
        }

        void appendStrokeSegment(std::vector<PathCoverVertex> &vertices,
                                 const glm::vec2 &from,
                                 const glm::vec2 &to,
                                 const PathProps &props,
                                 const StrokeMeshParams &mesh,
                                 bool extendStart,
                                 bool extendEnd) {
            const glm::vec2 delta = to - from;
            if (glm::length(delta) < 0.0001f) {
                return;
            }

            const glm::vec2 dir = safeNormalize(delta);
            const glm::vec2 segmentFrom =
                from - dir * (extendStart ? mesh.overlap : 0.f);
            const glm::vec2 segmentTo =
                to + dir * (extendEnd ? mesh.overlap : 0.f);
            const glm::vec2 normal = perpendicular(dir);
            const glm::vec2 innerNormal = normal * mesh.halfWidth;
            const glm::vec2 outerNormal =
                normal * (mesh.halfWidth + mesh.fringe);
            const glm::vec2 leftFrom = segmentFrom + innerNormal;
            const glm::vec2 rightFrom = segmentFrom - innerNormal;
            const glm::vec2 leftTo = segmentTo + innerNormal;
            const glm::vec2 rightTo = segmentTo - innerNormal;
            const glm::vec2 outerLeftFrom = segmentFrom + outerNormal;
            const glm::vec2 outerLeftTo = segmentTo + outerNormal;
            const glm::vec2 outerRightFrom = segmentFrom - outerNormal;
            const glm::vec2 outerRightTo = segmentTo - outerNormal;

            appendStrokeTriangle(vertices, leftFrom, rightFrom, leftTo, props);
            appendStrokeTriangle(vertices, leftTo, rightFrom, rightTo, props);
            appendStrokeTriangle(vertices,
                                 leftFrom,
                                 outerLeftFrom,
                                 leftTo,
                                 props,
                                 1.f,
                                 0.f,
                                 1.f);
            appendStrokeTriangle(vertices,
                                 leftTo,
                                 outerLeftFrom,
                                 outerLeftTo,
                                 props,
                                 1.f,
                                 0.f,
                                 0.f);
            appendStrokeTriangle(vertices,
                                 rightFrom,
                                 rightTo,
                                 outerRightFrom,
                                 props,
                                 1.f,
                                 1.f,
                                 0.f);
            appendStrokeTriangle(vertices,
                                 rightTo,
                                 outerRightTo,
                                 outerRightFrom,
                                 props,
                                 1.f,
                                 0.f,
                                 0.f);
        }

        void appendStyledStrokeSegment(std::vector<PathCoverVertex> &vertices,
                                       const StyledStrokeSegment &segment,
                                       const PathProps &props,
                                       const StrokeMeshParams &mesh,
                                       bool extendStart,
                                       bool extendEnd) {
            PathProps segmentProps = props;
            segmentProps.id = segment.id;

            const glm::vec2 delta = segment.to - segment.from;
            if (glm::length(delta) < 0.0001f || segment.fromHalfWidth <= 0.f ||
                segment.toHalfWidth <= 0.f) {
                return;
            }

            const glm::vec2 dir = safeNormalize(delta);
            const glm::vec2 segmentFrom =
                segment.from - dir * (extendStart ? mesh.overlap : 0.f);
            const glm::vec2 segmentTo =
                segment.to + dir * (extendEnd ? mesh.overlap : 0.f);
            const glm::vec2 normal = perpendicular(dir);
            const glm::vec2 fromInnerNormal = normal * segment.fromHalfWidth;
            const glm::vec2 toInnerNormal = normal * segment.toHalfWidth;
            const glm::vec2 fromOuterNormal =
                normal * (segment.fromHalfWidth + mesh.fringe);
            const glm::vec2 toOuterNormal =
                normal * (segment.toHalfWidth + mesh.fringe);

            const glm::vec2 leftFrom = segmentFrom + fromInnerNormal;
            const glm::vec2 rightFrom = segmentFrom - fromInnerNormal;
            const glm::vec2 leftTo = segmentTo + toInnerNormal;
            const glm::vec2 rightTo = segmentTo - toInnerNormal;
            const glm::vec2 outerLeftFrom = segmentFrom + fromOuterNormal;
            const glm::vec2 outerLeftTo = segmentTo + toOuterNormal;
            const glm::vec2 outerRightFrom = segmentFrom - fromOuterNormal;
            const glm::vec2 outerRightTo = segmentTo - toOuterNormal;

            appendStrokeTriangle(
                vertices, leftFrom, rightFrom, leftTo, segmentProps);
            appendStrokeTriangle(
                vertices, leftTo, rightFrom, rightTo, segmentProps);
            appendStrokeTriangle(vertices,
                                 leftFrom,
                                 outerLeftFrom,
                                 leftTo,
                                 segmentProps,
                                 1.f,
                                 0.f,
                                 1.f);
            appendStrokeTriangle(vertices,
                                 leftTo,
                                 outerLeftFrom,
                                 outerLeftTo,
                                 segmentProps,
                                 1.f,
                                 0.f,
                                 0.f);
            appendStrokeTriangle(vertices,
                                 rightFrom,
                                 rightTo,
                                 outerRightFrom,
                                 segmentProps,
                                 1.f,
                                 1.f,
                                 0.f);
            appendStrokeTriangle(vertices,
                                 rightTo,
                                 outerRightTo,
                                 outerRightFrom,
                                 segmentProps,
                                 1.f,
                                 0.f,
                                 0.f);
        }

        void reserveStrokeVertices(std::vector<PathCoverVertex> &vertices,
                                   size_t additionalVertices) {
            if (additionalVertices == 0) {
                return;
            }
            vertices.reserve(vertices.size() + additionalVertices);
        }

        size_t estimatedRoundCapVertices(const StrokeMeshParams &mesh,
                                         float halfWidth) {
            constexpr float pi = std::numbers::pi_v<float>;
            const int segments =
                roundArcSegmentCount(pi, halfWidth, mesh, 4, 96);
            return static_cast<size_t>(segments) * 9u;
        }

        size_t
        estimatedStrokeContourVertices(size_t segmentCount,
                                       size_t joinCount,
                                       bool closed,
                                       Core::Renderer::PathLineJoin lineJoin,
                                       Core::Renderer::PathLineCap lineCap,
                                       const StrokeMeshParams &mesh,
                                       float startHalfWidth,
                                       float endHalfWidth) {
            size_t estimate = segmentCount * 18u;
            if (lineJoin == Core::Renderer::PathLineJoin::Round) {
                estimate += joinCount * 42u;
            } else {
                estimate += joinCount * 9u;
            }

            if (!closed && lineCap == Core::Renderer::PathLineCap::Round) {
                estimate += estimatedRoundCapVertices(mesh, startHalfWidth);
                estimate += estimatedRoundCapVertices(mesh, endHalfWidth);
            }

            return estimate;
        }

        std::vector<StyledStrokeSegment>
        roundedStyledSegments(const std::vector<StyledStrokeSegment> &segments,
                              bool closed,
                              const PathProps &props,
                              const StrokeMeshParams &mesh);

        void appendStrokeContour(std::vector<PathCoverVertex> &vertices,
                                 std::vector<StrokeContourPoint> points,
                                 bool closed,
                                 const PathProps &props,
                                 const StrokeMeshParams &mesh) {
            constexpr float epsilon = 0.0001f;
            if (points.size() < 2) {
                return;
            }

            std::vector<StrokeContourPoint> compacted;
            compacted.reserve(points.size());
            for (const auto &point : points) {
                if (compacted.empty() ||
                    glm::distance(compacted.back().pos, point.pos) > epsilon) {
                    compacted.push_back(point);
                } else {
                    compacted.back().roundable =
                        compacted.back().roundable || point.roundable;
                }
            }
            points = std::move(compacted);
            if (points.size() < 2) {
                return;
            }

            const bool explicitlyClosed =
                glm::distance(points.front().pos, points.back().pos) < epsilon;
            if (closed && explicitlyClosed) {
                points.pop_back();
            }
            if (closed && points.size() < 3) {
                closed = false;
            }

            std::vector<glm::vec2> strokePoints =
                roundedContourPositions(points, closed, props, mesh);
            if (strokePoints.size() < 2) {
                return;
            }
            if (closed && strokePoints.size() < 3) {
                closed = false;
            }

            const size_t count = strokePoints.size();
            const size_t segmentCount = closed ? count : count - 1;
            const size_t joinCount = closed ? count : count > 2 ? count - 2 : 0;
            reserveStrokeVertices(
                vertices,
                estimatedStrokeContourVertices(segmentCount,
                                               joinCount,
                                               closed,
                                               props.lineJoin,
                                               props.lineCap,
                                               mesh,
                                               mesh.halfWidth,
                                               mesh.halfWidth));

            glm::vec2 startCapCenter = strokePoints.front();
            glm::vec2 endCapCenter = strokePoints.back();
            glm::vec2 startDir =
                safeNormalize(strokePoints[1] - strokePoints[0]);
            glm::vec2 endDir = safeNormalize(strokePoints[count - 1] -
                                             strokePoints[count - 2]);

            if (!closed &&
                props.lineCap == Core::Renderer::PathLineCap::Square) {
                strokePoints.front() -= startDir * mesh.halfWidth;
                strokePoints.back() += endDir * mesh.halfWidth;
            }

            auto pointAt = [&](ptrdiff_t index) -> const glm::vec2 & {
                const auto wrapped = static_cast<size_t>(
                    (index + static_cast<ptrdiff_t>(count)) %
                    static_cast<ptrdiff_t>(count));
                return strokePoints[wrapped];
            };

            for (size_t i = 0; i < segmentCount; ++i) {
                const size_t next = (i + 1) % count;
                const bool extendStart = closed || i > 0;
                const bool extendEnd = closed || i + 1 < segmentCount;
                appendStrokeSegment(vertices,
                                    strokePoints[i],
                                    strokePoints[next],
                                    props,
                                    mesh,
                                    extendStart,
                                    extendEnd);
            }

            for (size_t join = 0; join < joinCount; ++join) {
                const size_t i = closed ? join : join + 1;
                const glm::vec2 prev = pointAt(static_cast<ptrdiff_t>(i) - 1);
                const glm::vec2 curr = strokePoints[i];
                const glm::vec2 next = pointAt(static_cast<ptrdiff_t>(i) + 1);
                appendStrokeJoin(vertices,
                                 curr,
                                 safeNormalize(curr - prev),
                                 safeNormalize(next - curr),
                                 props,
                                 mesh);
            }

            if (!closed &&
                props.lineCap == Core::Renderer::PathLineCap::Round) {
                appendRoundCap(
                    vertices, startCapCenter, -startDir, props, mesh);
                appendRoundCap(vertices, endCapCenter, endDir, props, mesh);
            }
        }

        void appendStrokeContour(std::vector<PathCoverVertex> &vertices,
                                 std::vector<glm::vec2> points,
                                 bool closed,
                                 const PathProps &props,
                                 const StrokeMeshParams &mesh) {
            std::vector<StrokeContourPoint> contourPoints;
            contourPoints.reserve(points.size());
            for (const auto &point : points) {
                contourPoints.push_back({.pos = point, .roundable = true});
            }
            appendStrokeContour(
                vertices, std::move(contourPoints), closed, props, mesh);
        }

        void
        appendStyledStrokeContour(std::vector<PathCoverVertex> &vertices,
                                  std::vector<StyledStrokeSegment> segments,
                                  bool closed,
                                  const PathProps &props,
                                  const StrokeMeshParams &mesh) {
            constexpr float epsilon = 0.0001f;
            if (segments.empty()) {
                return;
            }

            std::vector<StyledStrokeSegment> compacted;
            compacted.reserve(segments.size());
            for (const auto &segment : segments) {
                if (glm::distance(segment.from, segment.to) <= epsilon ||
                    segment.fromHalfWidth <= 0.f ||
                    segment.toHalfWidth <= 0.f) {
                    continue;
                }
                compacted.push_back(segment);
            }
            segments = std::move(compacted);
            if (segments.empty()) {
                return;
            }

            if (closed && glm::distance(segments.back().to,
                                        segments.front().from) > epsilon) {
                segments.push_back(
                    {.from = segments.back().to,
                     .to = segments.front().from,
                     .fromHalfWidth = segments.back().toHalfWidth,
                     .toHalfWidth = segments.front().fromHalfWidth,
                     .id = segments.back().id,
                     .roundJoinAfter = true});
            }

            if (closed && segments.size() < 2) {
                closed = false;
            }

            if (effectiveJointRadius(props) > 0.f) {
                segments = roundedStyledSegments(segments, closed, props, mesh);
                if (segments.empty()) {
                    return;
                }
                if (closed && segments.size() < 2) {
                    closed = false;
                }
            }

            const glm::vec2 startCapCenter = segments.front().from;
            const glm::vec2 endCapCenter = segments.back().to;
            const glm::vec2 startDir =
                safeNormalize(segments.front().to - segments.front().from);
            const glm::vec2 endDir =
                safeNormalize(segments.back().to - segments.back().from);
            const float startHalfWidth = segments.front().fromHalfWidth;
            const float endHalfWidth = segments.back().toHalfWidth;
            const size_t segmentCount = segments.size();
            const size_t joinCount =
                closed ? segmentCount
                       : (segmentCount > 1 ? segmentCount - 1 : 0);
            reserveStrokeVertices(vertices,
                                  estimatedStrokeContourVertices(segmentCount,
                                                                 joinCount,
                                                                 closed,
                                                                 props.lineJoin,
                                                                 props.lineCap,
                                                                 mesh,
                                                                 startHalfWidth,
                                                                 endHalfWidth));

            if (!closed &&
                props.lineCap == Core::Renderer::PathLineCap::Square) {
                segments.front().from -= startDir * startHalfWidth;
                segments.back().to += endDir * endHalfWidth;
            }

            for (size_t i = 0; i < segmentCount; ++i) {
                const bool extendStart = closed || i > 0;
                const bool extendEnd = closed || i + 1 < segmentCount;
                appendStyledStrokeSegment(
                    vertices, segments[i], props, mesh, extendStart, extendEnd);
            }

            for (size_t join = 0; join < joinCount; ++join) {
                const size_t prevIndex = join;
                const size_t nextIndex = (join + 1) % segmentCount;
                const StyledStrokeSegment &prev = segments[prevIndex];
                const StyledStrokeSegment &next = segments[nextIndex];
                if (glm::distance(prev.to, next.from) > epsilon) {
                    continue;
                }

                appendStyledStrokeJoin(vertices,
                                       prev.to,
                                       safeNormalize(prev.to - prev.from),
                                       safeNormalize(next.to - next.from),
                                       prev.toHalfWidth,
                                       next.fromHalfWidth,
                                       next.id,
                                       props,
                                       mesh);
            }

            if (!closed &&
                props.lineCap == Core::Renderer::PathLineCap::Round) {
                PathProps startCapProps = props;
                startCapProps.id = segments.front().id;
                PathProps endCapProps = props;
                endCapProps.id = segments.back().id;
                appendRoundCap(vertices,
                               startCapCenter,
                               -startDir,
                               startCapProps,
                               mesh,
                               startHalfWidth);
                appendRoundCap(vertices,
                               endCapCenter,
                               endDir,
                               endCapProps,
                               mesh,
                               endHalfWidth);
            }
        }

        float halfWidthForCommand(const PathCommand &command,
                                  const PathProps &props,
                                  const PathBakeMetrics &metrics) {
            const float strokeSize = strokeSizeForCommand(command, props);
            if (strokeSize <= 0.f) {
                return 0.f;
            }

            const float requestedHalfWidth = strokeSize * 0.5f;
            const float pixelHalfWidth = metrics.pixelWorldSize * 0.5f;
            return std::max(requestedHalfWidth, pixelHalfWidth);
        }

        void
        appendSolidStyledPolyline(std::vector<StyledStrokeSegment> &contour,
                                  const std::vector<glm::vec2> &points,
                                  float halfWidth,
                                  const PickingId &id,
                                  bool roundInternalJoints = true) {
            if (points.size() < 2 || halfWidth <= 0.f) {
                return;
            }

            for (size_t i = 1; i < points.size(); ++i) {
                contour.push_back({.from = points[i - 1],
                                   .to = points[i],
                                   .fromHalfWidth = halfWidth,
                                   .toHalfWidth = halfWidth,
                                   .id = id,
                                   .roundJoinAfter = roundInternalJoints ||
                                                     i + 1u == points.size()});
            }
        }

        void
        appendStyledSegmentIfValid(std::vector<StyledStrokeSegment> &segments,
                                   const glm::vec2 &from,
                                   const glm::vec2 &to,
                                   float fromHalfWidth,
                                   float toHalfWidth,
                                   const PickingId &id,
                                   bool roundJoinAfter) {
            constexpr float epsilon = 0.0001f;
            if (glm::distance(from, to) <= epsilon || fromHalfWidth <= 0.f ||
                toHalfWidth <= 0.f) {
                return;
            }

            segments.push_back({.from = from,
                                .to = to,
                                .fromHalfWidth = fromHalfWidth,
                                .toHalfWidth = toHalfWidth,
                                .id = id,
                                .roundJoinAfter = roundJoinAfter});
        }

        void appendStyledArcSegments(std::vector<StyledStrokeSegment> &segments,
                                     const FilletArc &arc,
                                     float fromHalfWidth,
                                     float toHalfWidth,
                                     const PickingId &id,
                                     const StrokeMeshParams &mesh) {
            if (!arc.enabled) {
                return;
            }

            const int segmentCount =
                roundArcSegmentCount(arc.deltaAngle, arc.radius, mesh, 1, 48);
            glm::vec2 prev = arc.in;
            float prevHalfWidth = fromHalfWidth;
            for (int i = 1; i <= segmentCount; ++i) {
                const float t =
                    static_cast<float>(i) / static_cast<float>(segmentCount);
                const float angle = arc.startAngle + (arc.deltaAngle * t);
                const glm::vec2 next =
                    arc.center +
                    (glm::vec2(std::cos(angle), std::sin(angle)) * arc.radius);
                const float nextHalfWidth =
                    fromHalfWidth + ((toHalfWidth - fromHalfWidth) * t);
                appendStyledSegmentIfValid(segments,
                                           prev,
                                           next,
                                           prevHalfWidth,
                                           nextHalfWidth,
                                           id,
                                           false);
                prev = next;
                prevHalfWidth = nextHalfWidth;
            }
        }

        std::vector<StyledStrokeSegment>
        roundedStyledSegments(const std::vector<StyledStrokeSegment> &segments,
                              bool closed,
                              const PathProps &props,
                              const StrokeMeshParams &mesh) {
            const float radius = effectiveJointRadius(props);
            if (radius <= 0.f || segments.size() < 2) {
                return segments;
            }

            const size_t count = segments.size();
            const size_t jointCount = closed ? count : count - 1u;
            std::vector<FilletArc> arcs(count);
            for (size_t joint = 0; joint < jointCount; ++joint) {
                const size_t prevIndex = joint;
                const size_t nextIndex = (joint + 1u) % count;
                const StyledStrokeSegment &prev = segments[prevIndex];
                const StyledStrokeSegment &next = segments[nextIndex];
                if (!prev.roundJoinAfter ||
                    glm::distance(prev.to, next.from) > 0.0001f) {
                    continue;
                }

                makeFilletArc(prev.from, prev.to, next.to, radius, arcs[joint]);
            }

            std::vector<StyledStrokeSegment> rounded;
            rounded.reserve(segments.size() + (jointCount * 2u));
            for (size_t i = 0; i < count; ++i) {
                const bool hasBeforeArc =
                    closed ? arcs[(i + count - 1u) % count].enabled
                           : i > 0u && arcs[i - 1u].enabled;
                const bool hasAfterArc = i < jointCount && arcs[i].enabled;

                const StyledStrokeSegment &segment = segments[i];
                const glm::vec2 from = hasBeforeArc
                                           ? arcs[(i + count - 1u) % count].out
                                           : segment.from;
                const glm::vec2 to = hasAfterArc ? arcs[i].in : segment.to;

                appendStyledSegmentIfValid(rounded,
                                           from,
                                           to,
                                           segment.fromHalfWidth,
                                           segment.toHalfWidth,
                                           segment.id,
                                           !hasAfterArc &&
                                               segment.roundJoinAfter);

                if (!hasAfterArc) {
                    continue;
                }

                const StyledStrokeSegment &next = segments[(i + 1u) % count];
                appendStyledArcSegments(rounded,
                                        arcs[i],
                                        segment.toHalfWidth,
                                        next.fromHalfWidth,
                                        next.id,
                                        mesh);
            }

            return rounded;
        }

        void appendDashedStyledPolyline(
            std::vector<PathCoverVertex> &vertices,
            const std::vector<glm::vec2> &points,
            float halfWidth,
            const PickingId &id,
            const Core::Renderer::PathCommandStroke &stroke,
            const PathProps &props,
            const StrokeMeshParams &mesh,
            bool roundInternalJoints) {
            constexpr float epsilon = 0.0001f;
            if (points.size() < 2 || halfWidth <= 0.f) {
                return;
            }

            const float dashLength = std::max(stroke.dashLength, 0.f);
            const float gapLength = std::max(stroke.gapLength, 0.f);
            const float patternLength = dashLength + gapLength;
            if (dashLength <= epsilon || gapLength <= epsilon ||
                patternLength <= epsilon) {
                std::vector<StyledStrokeSegment> solidContour;
                appendSolidStyledPolyline(
                    solidContour, points, halfWidth, id, roundInternalJoints);
                appendStyledStrokeContour(
                    vertices, std::move(solidContour), false, props, mesh);
                return;
            }

            float phase = std::fmod(stroke.dashOffset, patternLength);
            if (phase < 0.f) {
                phase += patternLength;
            }
            bool drawing = phase < dashLength;
            float remaining =
                drawing ? dashLength - phase : patternLength - phase;
            if (remaining <= epsilon) {
                drawing = !drawing;
                remaining = drawing ? dashLength : gapLength;
            }

            std::vector<StyledStrokeSegment> dashContour;
            auto flushDash = [&]() {
                if (dashContour.empty()) {
                    return;
                }

                appendStyledStrokeContour(
                    vertices, std::move(dashContour), false, props, mesh);
                dashContour.clear();
            };

            for (size_t i = 1; i < points.size(); ++i) {
                const glm::vec2 from = points[i - 1];
                const glm::vec2 to = points[i];
                const glm::vec2 delta = to - from;
                const float length = glm::length(delta);
                if (length <= epsilon) {
                    continue;
                }

                const glm::vec2 dir = delta / length;
                float consumed = 0.f;
                glm::vec2 cursor = from;
                while (consumed < length - epsilon) {
                    const float step = std::min(remaining, length - consumed);
                    const glm::vec2 next = cursor + (dir * step);
                    if (drawing && step > epsilon) {
                        dashContour.push_back(
                            {.from = cursor,
                             .to = next,
                             .fromHalfWidth = halfWidth,
                             .toHalfWidth = halfWidth,
                             .id = id,
                             .roundJoinAfter = roundInternalJoints});
                    }

                    consumed += step;
                    cursor = next;
                    remaining -= step;
                    if (remaining <= epsilon) {
                        if (drawing) {
                            flushDash();
                        }
                        drawing = !drawing;
                        remaining = drawing ? dashLength : gapLength;
                    }
                }
            }

            flushDash();
        }

        std::vector<PathCoverVertex>
        bakeStyledPathStroke(std::span<const PathCommand> commands,
                             const PathProps &props,
                             const PathBakeMetrics &metrics) {
            std::vector<PathCoverVertex> vertices;
            if (commands.empty() || !pathHasDrawableStroke(commands, props)) {
                return vertices;
            }

            const StrokeMeshParams mesh = makeStrokeMeshParams(props, metrics);
            std::vector<StyledStrokeSegment> contour;
            std::vector<glm::vec2> polyline;
            glm::vec2 current(0.f);
            glm::vec2 contourStart(0.f);
            bool contourOpen = false;

            auto flushContour = [&](bool closed) {
                if (contour.empty()) {
                    return;
                }

                appendStyledStrokeContour(
                    vertices, std::move(contour), closed, props, mesh);
                contour.clear();
            };

            auto emitPolyline = [&](const PathCommand &command,
                                    const std::vector<glm::vec2> &points) {
                if (command.stroke.breakBefore) {
                    flushContour(false);
                }

                const float halfWidth =
                    halfWidthForCommand(command, props, metrics);
                if (halfWidth <= 0.f) {
                    flushContour(false);
                    return;
                }

                if (command.stroke.isDashed()) {
                    flushContour(false);
                    appendDashedStyledPolyline(
                        vertices,
                        points,
                        halfWidth,
                        pickingIdForCommand(command, props),
                        command.stroke,
                        props,
                        mesh,
                        command.kind == Core::Renderer::PathCommandKind::Line ||
                            command.kind ==
                                Core::Renderer::PathCommandKind::Close);
                    return;
                }

                appendSolidStyledPolyline(
                    contour,
                    points,
                    halfWidth,
                    pickingIdForCommand(command, props),
                    command.kind == Core::Renderer::PathCommandKind::Line ||
                        command.kind == Core::Renderer::PathCommandKind::Close);
                if (command.stroke.breakAfter) {
                    flushContour(false);
                }
            };

            auto startImplicitContour = [&]() {
                if (contourOpen) {
                    return;
                }

                contourStart = current;
                contourOpen = true;
            };

            for (const auto &cmd : commands) {
                switch (cmd.kind) {
                case Core::Renderer::PathCommandKind::Move:
                    flushContour(props.closePath);
                    current = cmd.p;
                    contourStart = cmd.p;
                    contourOpen = true;
                    break;
                case Core::Renderer::PathCommandKind::Line:
                    startImplicitContour();
                    polyline.clear();
                    polyline.push_back(current);
                    polyline.push_back(cmd.p);
                    emitPolyline(cmd, polyline);
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Quad:
                    startImplicitContour();
                    polyline.clear();
                    polyline.push_back(current);
                    if (nearlyDegenerateTriangle(current, cmd.control, cmd.p)) {
                        polyline.push_back(cmd.p);
                    } else {
                        const int segments = quadraticSegmentCount(
                            current, cmd.control, cmd.p, props, metrics);
                        for (int i = 1; i <= segments; ++i) {
                            const float t = static_cast<float>(i) /
                                            static_cast<float>(segments);
                            polyline.push_back(
                                evalQuadratic(current, cmd.control, cmd.p, t));
                        }
                    }
                    emitPolyline(cmd, polyline);
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Cubic:
                    startImplicitContour();
                    polyline.clear();
                    polyline.push_back(current);
                    {
                        const int segments = cubicSegmentCount(current,
                                                               cmd.control,
                                                               cmd.control2,
                                                               cmd.p,
                                                               props,
                                                               metrics);
                        for (int i = 1; i <= segments; ++i) {
                            const float t = static_cast<float>(i) /
                                            static_cast<float>(segments);
                            polyline.push_back(evalCubic(
                                current, cmd.control, cmd.control2, cmd.p, t));
                        }
                    }
                    emitPolyline(cmd, polyline);
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Close:
                    if (contourOpen) {
                        polyline.clear();
                        polyline.push_back(current);
                        polyline.push_back(contourStart);
                        emitPolyline(cmd, polyline);
                        current = contourStart;
                        flushContour(!cmd.stroke.breakBefore &&
                                     !cmd.stroke.breakAfter &&
                                     !cmd.stroke.isDashed());
                    }
                    contourOpen = false;
                    break;
                }
            }

            flushContour(props.closePath);
            return vertices;
        }

        std::vector<PathCoverVertex>
        bakePathStroke(std::span<const PathCommand> commands,
                       const PathProps &props,
                       const PathBakeMetrics &metrics) {
            std::vector<PathCoverVertex> vertices;
            if (commands.empty() || !pathHasDrawableStroke(commands, props)) {
                return vertices;
            }
            if (pathNeedsStyledStrokeBaker(commands, props)) {
                return bakeStyledPathStroke(commands, props, metrics);
            }

            const StrokeMeshParams mesh = makeStrokeMeshParams(props, metrics);
            std::vector<StrokeContourPoint> contour;
            glm::vec2 current(0.f);

            auto flushContour = [&](bool closed) {
                if (contour.empty()) {
                    return;
                }

                appendStrokeContour(
                    vertices, std::move(contour), closed, props, mesh);
                contour.clear();
            };

            for (const auto &cmd : commands) {
                switch (cmd.kind) {
                case Core::Renderer::PathCommandKind::Move:
                    flushContour(props.closePath);
                    contour.push_back({.pos = cmd.p, .roundable = true});
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Line:
                    if (contour.empty()) {
                        contour.push_back({.pos = current, .roundable = true});
                    }
                    contour.push_back({.pos = cmd.p, .roundable = true});
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Quad:
                    if (contour.empty()) {
                        contour.push_back({.pos = current, .roundable = true});
                    }
                    if (nearlyDegenerateTriangle(current, cmd.control, cmd.p)) {
                        contour.push_back({.pos = cmd.p, .roundable = true});
                    } else {
                        const int segments = quadraticSegmentCount(
                            current, cmd.control, cmd.p, props, metrics);
                        for (int i = 1; i <= segments; ++i) {
                            const float t = static_cast<float>(i) /
                                            static_cast<float>(segments);
                            contour.push_back({
                                .pos = evalQuadratic(
                                    current, cmd.control, cmd.p, t),
                                .roundable = i == segments,
                            });
                        }
                    }
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Cubic:
                    if (contour.empty()) {
                        contour.push_back({.pos = current, .roundable = true});
                    }
                    {
                        const int segments = cubicSegmentCount(current,
                                                               cmd.control,
                                                               cmd.control2,
                                                               cmd.p,
                                                               props,
                                                               metrics);
                        for (int i = 1; i <= segments; ++i) {
                            const float t = static_cast<float>(i) /
                                            static_cast<float>(segments);
                            contour.push_back({
                                .pos = evalCubic(current,
                                                 cmd.control,
                                                 cmd.control2,
                                                 cmd.p,
                                                 t),
                                .roundable = i == segments,
                            });
                        }
                    }
                    current = cmd.p;
                    break;
                case Core::Renderer::PathCommandKind::Close:
                    if (!contour.empty()) {
                        current = contour.front().pos;
                    }
                    flushContour(true);
                    break;
                }
            }

            flushContour(props.closePath);
            return vertices;
        }

    } // namespace
    std::vector<Piplines::PathCoverVertex>
    bakePathFillAntiAlias(std::span<const PathCommand> commands,
                          const PathProps &props,
                          const PathBakeMetrics &metrics,
                          float fringeScale) {
        std::vector<PathCoverVertex> vertices;
        if (commands.empty() || !hasPathFill(props) || fringeScale <= 0.f) {
            return vertices;
        }

        PathProps fringeProps = props;
        fringeProps.zIndex = 0.f;
        fringeProps.strokeColor = props.fillColor;
        fringeProps.lineJoin = Core::Renderer::PathLineJoin::Round;
        fringeProps.lineCap = Core::Renderer::PathLineCap::Round;
        fringeProps.jointRadius = 0.f;

        const StrokeMeshParams mesh{
            .metrics = metrics,
            .halfWidth = 0.f,
            .fringe = std::max(metrics.pixelWorldSize * fringeScale, 0.0001f),
            .overlap = 0.f};

        std::vector<glm::vec2> contour;
        glm::vec2 current(0.f);

        auto flushContour = [&](bool closed) {
            if (contour.empty()) {
                return;
            }

            appendStrokeContour(
                vertices, std::move(contour), closed, fringeProps, mesh);
            contour.clear();
        };

        for (const auto &cmd : commands) {
            switch (cmd.kind) {
            case Core::Renderer::PathCommandKind::Move:
                flushContour(props.closePath);
                contour.push_back(cmd.p);
                current = cmd.p;
                break;
            case Core::Renderer::PathCommandKind::Line:
                if (contour.empty()) {
                    contour.push_back(current);
                }
                contour.push_back(cmd.p);
                current = cmd.p;
                break;
            case Core::Renderer::PathCommandKind::Quad:
                if (contour.empty()) {
                    contour.push_back(current);
                }
                if (nearlyDegenerateTriangle(current, cmd.control, cmd.p)) {
                    contour.push_back(cmd.p);
                } else {
                    const int segments = quadraticSegmentCount(
                        current, cmd.control, cmd.p, props, metrics);
                    for (int i = 1; i <= segments; ++i) {
                        const float t = static_cast<float>(i) /
                                        static_cast<float>(segments);
                        contour.push_back(
                            evalQuadratic(current, cmd.control, cmd.p, t));
                    }
                }
                current = cmd.p;
                break;
            case Core::Renderer::PathCommandKind::Cubic:
                if (contour.empty()) {
                    contour.push_back(current);
                }
                {
                    const int segments = cubicSegmentCount(current,
                                                           cmd.control,
                                                           cmd.control2,
                                                           cmd.p,
                                                           props,
                                                           metrics);
                    for (int i = 1; i <= segments; ++i) {
                        const float t = static_cast<float>(i) /
                                        static_cast<float>(segments);
                        contour.push_back(evalCubic(
                            current, cmd.control, cmd.control2, cmd.p, t));
                    }
                }
                current = cmd.p;
                break;
            case Core::Renderer::PathCommandKind::Close:
                if (!contour.empty()) {
                    current = contour.front();
                }
                flushContour(true);
                break;
            }
        }

        flushContour(props.closePath);
        return vertices;
    }

    BakedPath bakePath(std::span<const PathCommand> commands,
                       const PathProps &props,
                       const PathBakeMetrics &metrics) {
        BakedPath baked{};
        if (commands.empty() || !hasPathFill(props)) {
            return baked;
        }

        glm::vec2 minPt(std::numeric_limits<float>::max());
        glm::vec2 maxPt(-std::numeric_limits<float>::max());
        bool hasBounds = false;
        auto recordPoint = [&](const glm::vec2 &p) {
            growBounds(minPt, maxPt, p);
            hasBounds = true;
        };

        bool contourOpen = false;
        glm::vec2 anchor(0.f);
        glm::vec2 current(0.f);

        auto closeContour = [&](bool explicitClose) {
            if (!contourOpen || (!explicitClose && !props.closePath)) {
                return;
            }
            appendLineAnchorTriangle(
                baked.stencilVertices, anchor, current, anchor, props.zIndex);
            current = anchor;
        };

        for (const auto &cmd : commands) {
            switch (cmd.kind) {
            case Core::Renderer::PathCommandKind::Move:
                closeContour(false);
                anchor = cmd.p;
                current = cmd.p;
                contourOpen = true;
                recordPoint(cmd.p);
                break;
            case Core::Renderer::PathCommandKind::Line:
                if (!contourOpen) {
                    anchor = current;
                    contourOpen = true;
                    recordPoint(anchor);
                }
                appendLineAnchorTriangle(baked.stencilVertices,
                                         anchor,
                                         current,
                                         cmd.p,
                                         props.zIndex);
                current = cmd.p;
                recordPoint(cmd.p);
                break;
            case Core::Renderer::PathCommandKind::Quad:
                if (!contourOpen) {
                    anchor = current;
                    contourOpen = true;
                    recordPoint(anchor);
                }
                if (nearlyDegenerateTriangle(current, cmd.control, cmd.p)) {
                    appendLineAnchorTriangle(baked.stencilVertices,
                                             anchor,
                                             current,
                                             cmd.p,
                                             props.zIndex);
                } else {
                    appendLineAnchorTriangle(baked.stencilVertices,
                                             anchor,
                                             current,
                                             cmd.p,
                                             props.zIndex);
                    appendQuadraticHull(baked.stencilVertices,
                                        current,
                                        cmd.control,
                                        cmd.p,
                                        props.zIndex);
                }
                current = cmd.p;
                recordPoint(cmd.control);
                recordPoint(cmd.p);
                break;
            case Core::Renderer::PathCommandKind::Cubic:
                if (!contourOpen) {
                    anchor = current;
                    contourOpen = true;
                    recordPoint(anchor);
                }
                {
                    const int segments = cubicSegmentCount(current,
                                                           cmd.control,
                                                           cmd.control2,
                                                           cmd.p,
                                                           props,
                                                           metrics);
                    glm::vec2 prev = current;
                    for (int i = 1; i <= segments; ++i) {
                        const float t = static_cast<float>(i) /
                                        static_cast<float>(segments);
                        glm::vec2 next = evalCubic(
                            current, cmd.control, cmd.control2, cmd.p, t);
                        appendLineAnchorTriangle(baked.stencilVertices,
                                                 anchor,
                                                 prev,
                                                 next,
                                                 props.zIndex);
                        prev = next;
                        recordPoint(next);
                    }
                }
                current = cmd.p;
                recordPoint(cmd.control);
                recordPoint(cmd.control2);
                recordPoint(cmd.p);
                break;
            case Core::Renderer::PathCommandKind::Close:
                closeContour(true);
                contourOpen = false;
                break;
            }
        }

        closeContour(false);

        if (!hasBounds || baked.stencilVertices.empty()) {
            return baked;
        }

        constexpr float coverPadding = 1.f;
        minPt -= glm::vec2(coverPadding);
        maxPt += glm::vec2(coverPadding);
        if (maxPt.x <= minPt.x || maxPt.y <= minPt.y) {
            return baked;
        }

        baked.coverVertices = makeCoverVertices(minPt, maxPt, props);
        applyPathTransformFlags(baked, pathTransformFlags(props));
        baked.evenOddFill =
            props.fillRule == Core::Renderer::PathFillRule::EvenOdd;
        baked.valid = true;
        return baked;
    }

    void PathBatch::clear() {
        m_stencilVertices.clear();
        m_coverVertices.clear();
        m_instances.clear();
        m_drawRanges.clear();
    }

    void PathBatch::push(const BakedPath &path,
                         const PathProps &props,
                         uint64_t submitOrder,
                         Core::Renderer::RendererScissorState scissor) {
        if (!path.valid || path.stencilVertices.empty()) {
            return;
        }

        PathDrawRange range{};
        range.firstStencilVertex =
            static_cast<uint32_t>(m_stencilVertices.size());
        range.stencilVertexCount =
            static_cast<uint32_t>(path.stencilVertices.size());
        range.firstCoverVertex = static_cast<uint32_t>(m_coverVertices.size());
        range.coverVertexCount =
            static_cast<uint32_t>(path.coverVertices.size());
        range.firstInstance = static_cast<uint32_t>(m_instances.size());
        range.evenOddFill = path.evenOddFill;
        range.zIndex = props.zIndex;
        range.submitOrder = submitOrder;
        range.scissor = scissor;
        range.writePicking = props.writePicking;

        m_stencilVertices.insert(m_stencilVertices.end(),
                                 path.stencilVertices.begin(),
                                 path.stencilVertices.end());
        m_coverVertices.insert(m_coverVertices.end(),
                               path.coverVertices.begin(),
                               path.coverVertices.end());
        m_instances.push_back(makePathInstance(props));
        m_drawRanges.push_back(range);
    }

    void PathBatch::push(BakedPath &&path,
                         const PathProps &props,
                         uint64_t submitOrder,
                         Core::Renderer::RendererScissorState scissor) {
        push(path, props, submitOrder, scissor);
    }

    void PathBatch::prepareForRendering(bool sortBackToFront) {
        if (!sortBackToFront || m_drawRanges.size() <= 1) {
            return;
        }

        std::stable_sort(m_drawRanges.begin(),
                         m_drawRanges.end(),
                         [](const PathDrawRange &a, const PathDrawRange &b) {
                             if (a.zIndex != b.zIndex) {
                                 return a.zIndex < b.zIndex;
                             }
                             return a.submitOrder < b.submitOrder;
                         });
    }

    bool PathBatch::empty() const noexcept {
        return m_drawRanges.empty();
    }

    uint32_t PathBatch::drawCount() const noexcept {
        return static_cast<uint32_t>(m_drawRanges.size());
    }

    uint32_t PathBatch::stencilVertexCount() const noexcept {
        return static_cast<uint32_t>(m_stencilVertices.size());
    }

    uint32_t PathBatch::coverVertexCount() const noexcept {
        return static_cast<uint32_t>(m_coverVertices.size());
    }

    uint32_t PathBatch::instanceCount() const noexcept {
        return static_cast<uint32_t>(m_instances.size());
    }

    uint64_t PathBatch::stencilByteSize() const noexcept {
        return static_cast<uint64_t>(m_stencilVertices.size()) *
               sizeof(Piplines::PathStencilVertex);
    }

    uint64_t PathBatch::coverByteSize() const noexcept {
        return static_cast<uint64_t>(m_coverVertices.size()) *
               sizeof(Piplines::PathCoverVertex);
    }

    uint64_t PathBatch::instanceByteSize() const noexcept {
        return static_cast<uint64_t>(m_instances.size()) *
               sizeof(Piplines::PathInstance);
    }

    const Piplines::PathStencilVertex *PathBatch::stencilData() const noexcept {
        return m_stencilVertices.data();
    }

    const Piplines::PathCoverVertex *PathBatch::coverData() const noexcept {
        return m_coverVertices.data();
    }

    const Piplines::PathInstance *PathBatch::instanceData() const noexcept {
        return m_instances.data();
    }

    const PathDrawRange *PathBatch::drawRanges() const noexcept {
        return m_drawRanges.data();
    }

    void PathStrokeBatch::clear() {
        m_vertices.clear();
        m_instances.clear();
        m_drawRanges.clear();
    }

    void PathStrokeBatch::push(
        const std::vector<Piplines::PathCoverVertex> &vertices,
        const PathProps &props,
        uint64_t submitOrder,
        Core::Renderer::RendererScissorState scissor) {
        if (vertices.empty()) {
            return;
        }

        const PathInstance instance = makePathInstance(props);
        if (!m_drawRanges.empty()) {
            PathStrokeDrawRange &last = m_drawRanges.back();
            const bool consecutive =
                (submitOrder == 0 && last.lastSubmitOrder == 0) ||
                (submitOrder == last.lastSubmitOrder + 1);
            if (consecutive && last.zIndex == props.zIndex &&
                last.scissor == scissor &&
                last.writePicking == props.writePicking &&
                last.firstVertex + last.vertexCount ==
                    static_cast<uint32_t>(m_vertices.size()) &&
                samePathInstance(m_instances[last.firstInstance], instance)) {
                m_vertices.insert(
                    m_vertices.end(), vertices.begin(), vertices.end());
                last.vertexCount += static_cast<uint32_t>(vertices.size());
                last.lastSubmitOrder = submitOrder;
                return;
            }
        }

        PathStrokeDrawRange range{};
        range.firstVertex = static_cast<uint32_t>(m_vertices.size());
        range.vertexCount = static_cast<uint32_t>(vertices.size());
        range.firstInstance = static_cast<uint32_t>(m_instances.size());
        range.zIndex = props.zIndex;
        range.submitOrder = submitOrder;
        range.lastSubmitOrder = submitOrder;
        range.scissor = scissor;
        range.writePicking = props.writePicking;
        m_vertices.insert(m_vertices.end(), vertices.begin(), vertices.end());
        m_instances.push_back(instance);
        m_drawRanges.push_back(range);
    }

    void
    PathStrokeBatch::push(std::vector<Piplines::PathCoverVertex> &&vertices,
                          const PathProps &props,
                          uint64_t submitOrder,
                          Core::Renderer::RendererScissorState scissor) {
        push(vertices, props, submitOrder, scissor);
    }

    void PathStrokeBatch::prepareForRendering(bool sortBackToFront) {
        if (!sortBackToFront || m_drawRanges.size() <= 1) {
            return;
        }

        std::stable_sort(
            m_drawRanges.begin(),
            m_drawRanges.end(),
            [](const PathStrokeDrawRange &a, const PathStrokeDrawRange &b) {
                if (a.zIndex != b.zIndex) {
                    return a.zIndex < b.zIndex;
                }
                return a.submitOrder < b.submitOrder;
            });
    }

    bool PathStrokeBatch::empty() const noexcept {
        return m_drawRanges.empty();
    }

    uint32_t PathStrokeBatch::drawCount() const noexcept {
        return static_cast<uint32_t>(m_drawRanges.size());
    }

    uint32_t PathStrokeBatch::vertexCount() const noexcept {
        return static_cast<uint32_t>(m_vertices.size());
    }

    uint32_t PathStrokeBatch::instanceCount() const noexcept {
        return static_cast<uint32_t>(m_instances.size());
    }

    uint64_t PathStrokeBatch::byteSize() const noexcept {
        return static_cast<uint64_t>(m_vertices.size()) *
               sizeof(Piplines::PathCoverVertex);
    }

    uint64_t PathStrokeBatch::instanceByteSize() const noexcept {
        return static_cast<uint64_t>(m_instances.size()) *
               sizeof(Piplines::PathInstance);
    }

    const Piplines::PathCoverVertex *PathStrokeBatch::data() const noexcept {
        return m_vertices.data();
    }

    const Piplines::PathInstance *
    PathStrokeBatch::instanceData() const noexcept {
        return m_instances.data();
    }

    const PathStrokeDrawRange *PathStrokeBatch::drawRanges() const noexcept {
        return m_drawRanges.data();
    }

    StrokeMeshParams makeStrokeMeshParams(const PathProps &props,
                                          const PathBakeMetrics &metrics) {
        const float requestedHalfWidth =
            std::max(props.strokeSize * 0.5f, 0.0001f);
        const float pixelHalfWidth = metrics.pixelWorldSize * 0.5f;
        return {.metrics = metrics,
                .halfWidth = std::max(requestedHalfWidth, pixelHalfWidth),
                .fringe = std::max(metrics.pixelWorldSize * 0.75f,
                                   requestedHalfWidth * 0.02f),
                .overlap = metrics.pixelWorldSize * 0.75f};
    }

    PathBakeMetrics makePathBakeMetrics(const float *cameraTransform,
                                        const Renderer2DExtent &extent) {
        if (cameraTransform == nullptr || extent.width == 0 ||
            extent.height == 0) {
            return {};
        }

        const float viewportWidth = static_cast<float>(extent.width);
        const float viewportHeight = static_cast<float>(extent.height);
        const glm::vec2 xAxis(cameraTransform[0] * viewportWidth * 0.5f,
                              cameraTransform[1] * viewportHeight * 0.5f);
        const glm::vec2 yAxis(cameraTransform[4] * viewportWidth * 0.5f,
                              cameraTransform[5] * viewportHeight * 0.5f);
        const float screenScale =
            std::max({glm::length(xAxis), glm::length(yAxis), 0.0001f});
        return {.screenScale = screenScale,
                .pixelWorldSize = 1.f / screenScale};
    }

    BakedPathSubmission
    bakePathSubmission(std::span<const PathCommand> commands,
                       const PathProps &props,
                       const PathBakeMetrics &metrics) {
        BakedPathSubmission submission{};
        if (commands.empty()) {
            return submission;
        }

        PathProps bakeProps = props;
        bakeProps.zIndex = 0.f;

        const PathBakeMetrics fillMetrics =
            scalePathBakeMetrics(metrics, props);

        if (hasPathFill(props)) {
            BakedPath baked = bakePath(commands, bakeProps, fillMetrics);
            if (baked.valid) {
                submission.fill = std::move(baked);
                submission.fillTransparent = isFillTransparent(props);
            }
        }

        if (pathHasDrawableStroke(commands, props)) {
            const bool forceTransparentStroke =
                hasPathFill(props) && isFillTransparent(props);
            submission.strokeTransparent =
                forceTransparentStroke || isStrokeTransparent(props);

            const PathProps strokeProps = makeLinearBakedStrokeProps(props);
            if (hasPathLinearTransform(props)) {
                const std::vector<PathCommand> transformedCommands =
                    transformPathCommandsLinear(commands, props);
                submission.strokeVertices =
                    bakePathStroke(transformedCommands, strokeProps, metrics);
            } else {
                submission.strokeVertices =
                    bakePathStroke(commands, strokeProps, metrics);
            }
        }

        return submission;
    }

    void
    submitBakedPathSubmission(const BakedPathSubmission &submission,
                              const PathProps &props,
                              uint64_t submitOrder,
                              PathBatch &opaquePathBatch,
                              PathBatch &transparentPathBatch,
                              PathStrokeBatch &opaquePathStrokeBatch,
                              PathStrokeBatch &transparentPathStrokeBatch,
                              Core::Renderer::RendererScissorState scissor) {
        if (submission.fill.valid) {
            PathBatch &fillBatch = submission.fillTransparent
                                       ? transparentPathBatch
                                       : opaquePathBatch;
            fillBatch.push(submission.fill, props, submitOrder, scissor);
        }

        if (!submission.strokeVertices.empty()) {
            PathStrokeBatch &strokeBatch = submission.strokeTransparent
                                               ? transparentPathStrokeBatch
                                               : opaquePathStrokeBatch;
            strokeBatch.push(submission.strokeVertices,
                             makeLinearBakedStrokeSubmitProps(props),
                             submitOrder,
                             scissor);
        }
    }

    void submitPathCommands(std::span<const PathCommand> commands,
                            const PathProps &props,
                            const PathBakeMetrics &metrics,
                            uint64_t submitOrder,
                            PathBatch &opaquePathBatch,
                            PathBatch &transparentPathBatch,
                            PathStrokeBatch &opaquePathStrokeBatch,
                            PathStrokeBatch &transparentPathStrokeBatch,
                            Core::Renderer::RendererScissorState scissor) {
        const BakedPathSubmission submission =
            bakePathSubmission(commands, props, metrics);
        submitBakedPathSubmission(submission,
                                  props,
                                  submitOrder,
                                  opaquePathBatch,
                                  transparentPathBatch,
                                  opaquePathStrokeBatch,
                                  transparentPathStrokeBatch,
                                  scissor);
    }

    void submitPathCommands(std::span<const PathCommand> commands,
                            const PathProps &props,
                            const PathBakeMetrics &metrics,
                            PathBatch &opaquePathBatch,
                            PathBatch &transparentPathBatch,
                            PathStrokeBatch &opaquePathStrokeBatch,
                            PathStrokeBatch &transparentPathStrokeBatch,
                            Core::Renderer::RendererScissorState scissor) {
        submitPathCommands(commands,
                           props,
                           metrics,
                           0,
                           opaquePathBatch,
                           transparentPathBatch,
                           opaquePathStrokeBatch,
                           transparentPathStrokeBatch,
                           scissor);
    }

} // namespace Bess::Wgpu
