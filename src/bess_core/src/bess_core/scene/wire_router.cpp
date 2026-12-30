#include "bess_core/scene/connection_ops.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Bess::Core::Canvas::Connections {
    namespace {
        constexpr float kWireStubLength = 22.f;
        constexpr float kGateLoopMargin = 20.f;
        constexpr float kJointRadius = 8.f;
        constexpr float kStraightEps = 0.5f;
        constexpr float kSnapZeroEps = 4.f;
        constexpr float kMinSplitSegLen = 28.f;
        constexpr float kMinStraightSplitLen = 36.f;
        constexpr int kBezierProjectionSamples = 24;

        ECS::Comps::WireSegOrientation
        oppositeOrientation(ECS::Comps::WireSegOrientation ori) {
            return ori == ECS::Comps::WireSegOrientation::horizontal
                       ? ECS::Comps::WireSegOrientation::vertical
                       : ECS::Comps::WireSegOrientation::horizontal;
        }

        void pushUniquePoint(std::vector<glm::vec2> &pts, const glm::vec2 &p) {
            if (!pts.empty() && glm::length(pts.back() - p) < kStraightEps) {
                return;
            }
            pts.push_back(p);
        }

        // Remove redundant collinear intermediate points for auto-routed
        // polylines so rounded corners stay crisp.
        void simplifyCollinear(std::vector<glm::vec2> &pts) {
            if (pts.size() <= 2) {
                return;
            }
            std::vector<glm::vec2> clean;
            clean.reserve(pts.size());
            clean.push_back(pts.front());
            for (size_t i = 1; i + 1 < pts.size(); ++i) {
                const glm::vec2 a = clean.back();
                const glm::vec2 b = pts[i];
                const glm::vec2 c = pts[i + 1];
                const bool sameX = std::abs(a.x - b.x) < kStraightEps &&
                                   std::abs(b.x - c.x) < kStraightEps;
                const bool sameY = std::abs(a.y - b.y) < kStraightEps &&
                                   std::abs(b.y - c.y) < kStraightEps;
                if (!sameX && !sameY) {
                    clean.push_back(b);
                }
            }
            clean.push_back(pts.back());
            pts = std::move(clean);
        }

        glm::vec2 evalCubicBezier(const glm::vec2 &p0,
                                  const glm::vec2 &c1,
                                  const glm::vec2 &c2,
                                  const glm::vec2 &p1,
                                  float t) {
            const float u = 1.f - t;
            const float uu = u * u;
            const float tt = t * t;
            return (uu * u) * p0 + (3.f * uu * t) * c1 + (3.f * u * tt) * c2 +
                   (tt * t) * p1;
        }

        void evaluateCustomSegments(
            const glm::vec2 &startPos,
            const glm::vec2 &endPos,
            std::span<const ECS::Comps::WireSegment> segments,
            std::vector<glm::vec2> &outPoints) {
            outPoints.clear();
            outPoints.reserve(segments.size() + 2);
            glm::vec2 cur = startPos;
            outPoints.push_back(cur);

            for (size_t i = 0; i < segments.size(); ++i) {
                const auto &seg = segments[i];
                const bool isLastStored = (i + 1 == segments.size());
                if (isLastStored) {
                    // Auto-close the final stored segment orthogonally onto
                    // endPos's axis so the implicit tail terminates cleanly.
                    if (seg.orientation ==
                        ECS::Comps::WireSegOrientation::horizontal) {
                        cur.x = endPos.x;
                    } else {
                        cur.y = endPos.y;
                    }
                } else {
                    if (seg.orientation ==
                        ECS::Comps::WireSegOrientation::horizontal) {
                        cur.x += seg.delta;
                    } else {
                        cur.y += seg.delta;
                    }
                }
                outPoints.push_back(cur);
            }

            outPoints.push_back(endPos);
        }
    } // namespace

    glm::vec2 evalRoutePoint(const std::vector<glm::vec2> &points,
                             ECS::Comps::WireRouteMode mode,
                             uint32_t segIdx,
                             float t) {
        if (points.empty()) {
            return {0.f, 0.f};
        }
        if (points.size() == 1) {
            return points.front();
        }
        const float ct = std::clamp(t, 0.f, 1.f);
        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            return evalCubicBezier(
                points[0], points[1], points[2], points[3], ct);
        }

        const size_t maxSeg = points.size() - 2;
        const size_t idx = std::min<size_t>(segIdx, maxSeg);
        return glm::mix(points[idx], points[idx + 1], ct);
    }

    bool projectPointOntoRoute(const std::vector<glm::vec2> &points,
                               ECS::Comps::WireRouteMode mode,
                               const glm::vec2 &worldPos,
                               uint32_t &outSegIdx,
                               float &outT,
                               glm::vec2 &outClosestPt) {
        if (points.size() < 2) {
            return false;
        }

        float bestDistSq = std::numeric_limits<float>::max();
        uint32_t bestSeg = 0;
        float bestT = 0.5f;
        glm::vec2 bestPt = points.front();

        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            glm::vec2 prev = points[0];
            for (int i = 1; i <= kBezierProjectionSamples; ++i) {
                const float t1 = static_cast<float>(i) /
                                 static_cast<float>(kBezierProjectionSamples);
                const float t0 = static_cast<float>(i - 1) /
                                 static_cast<float>(kBezierProjectionSamples);
                const glm::vec2 cur = evalCubicBezier(
                    points[0], points[1], points[2], points[3], t1);
                const glm::vec2 ab = cur - prev;
                const float lenSq = glm::dot(ab, ab);
                const float localT =
                    lenSq > 1e-6f
                        ? std::clamp(
                              glm::dot(worldPos - prev, ab) / lenSq, 0.f, 1.f)
                        : 0.f;
                const glm::vec2 proj = prev + ab * localT;
                const glm::vec2 diff = worldPos - proj;
                const float distSq = glm::dot(diff, diff);
                if (distSq < bestDistSq) {
                    bestDistSq = distSq;
                    bestSeg = 0;
                    bestT = glm::mix(t0, t1, localT);
                }
                prev = cur;
            }
            bestPt = evalCubicBezier(
                points[0], points[1], points[2], points[3], bestT);
            outSegIdx = bestSeg;
            outT = bestT;
            outClosestPt = bestPt;
            return true;
        }

        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const glm::vec2 &a = points[i];
            const glm::vec2 &b = points[i + 1];
            const glm::vec2 ab = b - a;
            const float lenSq = glm::dot(ab, ab);
            const float localT =
                lenSq > 1e-6f
                    ? std::clamp(glm::dot(worldPos - a, ab) / lenSq, 0.f, 1.f)
                    : 0.f;
            const glm::vec2 proj = a + ab * localT;
            const glm::vec2 diff = worldPos - proj;
            const float distSq = glm::dot(diff, diff);
            if (distSq < bestDistSq) {
                bestDistSq = distSq;
                bestSeg = static_cast<uint32_t>(i);
                bestT = localT;
                bestPt = proj;
            }
        }

        outSegIdx = bestSeg;
        outT = bestT;
        outClosestPt = bestPt;
        return true;
    }

    void computeWireRoute(const WireRouteInput &input,
                          std::vector<glm::vec2> &outPoints) {
        outPoints.clear();
        const glm::vec2 start = input.startPos;
        const glm::vec2 end = input.endPos;

        if (input.mode == ECS::Comps::WireRouteMode::bezier) {
            const float dx = std::abs(end.x - start.x);
            const float handle = std::clamp(dx * 0.5f, 40.f, 180.f);
            outPoints.reserve(4);
            outPoints.push_back(start);
            outPoints.push_back({start.x + handle, start.y});
            outPoints.push_back({end.x - handle, end.y});
            outPoints.push_back(end);
            return;
        }

        if (input.hasCustomSegments && !input.segments.empty()) {
            evaluateCustomSegments(start, end, input.segments, outPoints);
            return;
        }

        // Default auto-routed orthogonal Manhattan wire:
        // Forward case: clean 3-segment Z-route through midpoint X.
        if (end.x >= start.x + (kWireStubLength * 2.f)) {
            outPoints.reserve(4);
            pushUniquePoint(outPoints, start);
            if (std::abs(start.y - end.y) >= kStraightEps) {
                const float midX = (start.x + end.x) * 0.5f;
                pushUniquePoint(outPoints, {midX, start.y});
                pushUniquePoint(outPoints, {midX, end.y});
            }
            pushUniquePoint(outPoints, end);
            simplifyCollinear(outPoints);
            return;
        }

        // Backward case: exit right, loop cleanly above or below gate bounds,
        // then enter left into the target input port.
        float exitX = start.x + kWireStubLength;
        float enterX = end.x - kWireStubLength;
        if (input.hasStartBounds) {
            exitX = std::max(exitX,
                             input.startParentPos.x +
                                 (input.startParentSize.x * 0.5f) +
                                 kGateLoopMargin);
        }
        if (input.hasEndBounds) {
            enterX = std::min(enterX,
                              input.endParentPos.x -
                                  (input.endParentSize.x * 0.5f) -
                                  kGateLoopMargin);
        }

        float topCorridorY = std::min(start.y, end.y) - kGateLoopMargin * 2.f;
        float bottomCorridorY =
            std::max(start.y, end.y) + kGateLoopMargin * 2.f;

        if (input.hasStartBounds) {
            topCorridorY = std::min(topCorridorY,
                                    input.startParentPos.y -
                                        (input.startParentSize.y * 0.5f) -
                                        kGateLoopMargin);
            bottomCorridorY = std::max(bottomCorridorY,
                                       input.startParentPos.y +
                                           (input.startParentSize.y * 0.5f) +
                                           kGateLoopMargin);
        }
        if (input.hasEndBounds) {
            topCorridorY = std::min(topCorridorY,
                                    input.endParentPos.y -
                                        (input.endParentSize.y * 0.5f) -
                                        kGateLoopMargin);
            bottomCorridorY = std::max(bottomCorridorY,
                                       input.endParentPos.y +
                                           (input.endParentSize.y * 0.5f) +
                                           kGateLoopMargin);
        }

        const float topCost =
            std::abs(start.y - topCorridorY) + std::abs(end.y - topCorridorY);
        const float bottomCost = std::abs(start.y - bottomCorridorY) +
                                 std::abs(end.y - bottomCorridorY);
        const float corridorY =
            topCost <= bottomCost ? topCorridorY : bottomCorridorY;

        outPoints.reserve(6);
        pushUniquePoint(outPoints, start);
        pushUniquePoint(outPoints, {exitX, start.y});
        pushUniquePoint(outPoints, {exitX, corridorY});
        pushUniquePoint(outPoints, {enterX, corridorY});
        pushUniquePoint(outPoints, {enterX, end.y});
        pushUniquePoint(outPoints, end);
        simplifyCollinear(outPoints);
    }

    bool computeConnectionPreviewRoute(const WireRouteInput &routeIn,
                                       bool hasHoverTarget,
                                       const glm::vec2 &startWorldPos,
                                       const glm::vec2 &endWorldPos,
                                       std::vector<glm::vec2> &outPoints) {
        outPoints.clear();
        if (glm::distance(startWorldPos, endWorldPos) < 2.f) {
            return false;
        }
        if (!hasHoverTarget) {
            outPoints.reserve(2);
            outPoints.push_back(startWorldPos);
            outPoints.push_back(endWorldPos);
            return true;
        }
        computeWireRoute(routeIn, outPoints);
        return outPoints.size() >= 2;
    }

    bool getWireSegmentOrientation(const std::vector<glm::vec2> &points,
                                   ECS::Comps::WireRouteMode mode,
                                   uint32_t segIdx,
                                   bool &outIsVertical) {
        if (mode != ECS::Comps::WireRouteMode::orthogonal ||
            points.size() < 2) {
            return false;
        }
        const size_t segCount = points.size() - 1;
        if (segIdx >= segCount) {
            return false;
        }

        const glm::vec2 &a = points[segIdx];
        const glm::vec2 &b = points[segIdx + 1];
        const float dx = std::abs(b.x - a.x);
        const float dy = std::abs(b.y - a.y);
        if (dx < 1e-4f && dy < 1e-4f) {
            if (segIdx > 0) {
                const glm::vec2 &prev = points[segIdx - 1];
                const bool prevVert =
                    std::abs(a.x - prev.x) < std::abs(a.y - prev.y);
                outIsVertical = !prevVert;
                return true;
            }
            if (segIdx + 2 < points.size()) {
                const glm::vec2 &next = points[segIdx + 2];
                const bool nextVert =
                    std::abs(next.x - b.x) < std::abs(next.y - b.y);
                outIsVertical = !nextVert;
                return true;
            }
            outIsVertical = false;
            return true;
        }
        outIsVertical = dy > dx;
        return true;
    }

    WireSegmentDragPrep
    prepareWireSegmentDrag(ECS::Comps::Connection &conn,
                           const std::vector<glm::vec2> &currentPoints,
                           uint32_t segIdx,
                           bool startIsJoint) {
        WireSegmentDragPrep prep{};
        if (conn.routeMode != ECS::Comps::WireRouteMode::orthogonal ||
            currentPoints.size() < 2) {
            return prep;
        }

        using Ori = ECS::Comps::WireSegOrientation;

        if (!conn.hasCustomSegments || conn.segments.empty()) {
            if (currentPoints.size() == 2) {
                const glm::vec2 d = currentPoints[1] - currentPoints[0];
                const bool isHoriz = std::abs(d.x) >= std::abs(d.y);
                const float len = isHoriz ? d.x : d.y;
                const Ori ori = isHoriz ? Ori::horizontal : Ori::vertical;
                const Ori opp = oppositeOrientation(ori);

                if (std::abs(len) >= kMinStraightSplitLen) {
                    const float sign = len >= 0.f ? 1.f : -1.f;
                    const float stub =
                        sign * std::clamp(std::abs(len) * 0.25f, 16.f, 28.f);
                    conn.segments = {
                        {ori, stub},
                        {opp, 0.f},
                        {ori, len - (2.f * stub)},
                        {opp, 0.f},
                    };
                    conn.hasCustomSegments = true;
                    prep.activeSegIdx = 2;
                    prep.isVerticalSeg = (ori == Ori::vertical);
                    prep.insertedAtFront = 2;
                    prep.valid = true;
                    return prep;
                }

                conn.segments = {
                    {opp, 0.f},
                    {ori, len},
                };
                conn.hasCustomSegments = true;
                prep.activeSegIdx = 1;
                prep.isVerticalSeg = (ori == Ori::vertical);
                prep.insertedAtFront = 1;
                prep.valid = true;
                return prep;
            }

            const size_t k = currentPoints.size() - 2;
            conn.segments.clear();
            conn.segments.reserve(k);
            for (size_t i = 0; i < k; ++i) {
                const glm::vec2 d = currentPoints[i + 1] - currentPoints[i];
                Ori ori;
                if (i == 0) {
                    ori = std::abs(d.x) >= std::abs(d.y) ? Ori::horizontal
                                                         : Ori::vertical;
                } else {
                    ori = oppositeOrientation(conn.segments.back().orientation);
                }
                const float delta = (ori == Ori::horizontal) ? d.x : d.y;
                conn.segments.push_back({ori, delta});
            }
            conn.hasCustomSegments = true;
        }

        const size_t k = conn.segments.size();
        if (segIdx > k) {
            return prep;
        }

        if (segIdx == 0) {
            const Ori ori0 = conn.segments[0].orientation;
            const Ori opp0 = oppositeOrientation(ori0);
            const glm::vec2 &p0 = currentPoints[0];
            const glm::vec2 &p1 = currentPoints[1];
            const float len0 =
                (ori0 == Ori::horizontal) ? (p1.x - p0.x) : (p1.y - p0.y);

            if (!startIsJoint && std::abs(len0) >= kMinSplitSegLen) {
                const float sign = len0 >= 0.f ? 1.f : -1.f;
                const float stub =
                    sign * std::clamp(std::abs(len0) * 0.3f, 18.f, 28.f);
                conn.segments.insert(conn.segments.begin(),
                                     {{ori0, stub}, {opp0, 0.f}});
                if (conn.segments.size() > 3) {
                    conn.segments[2].delta -= stub;
                }
                prep.activeSegIdx = 2;
                prep.isVerticalSeg = (ori0 == Ori::vertical);
                prep.insertedAtFront = 2;
                prep.valid = true;
                return prep;
            }

            conn.segments.insert(conn.segments.begin(), {opp0, 0.f});
            prep.activeSegIdx = 1;
            prep.isVerticalSeg = (ori0 == Ori::vertical);
            prep.insertedAtFront = 1;
            prep.valid = true;
            return prep;
        }

        if (segIdx == k) {
            const Ori oppTail = conn.segments[k - 1].orientation;
            const Ori oriTail = oppositeOrientation(oppTail);
            if (currentPoints.size() < k + 2) {
                return prep;
            }

            const glm::vec2 &prevPt = currentPoints[k - 1];
            const glm::vec2 &tailStart = currentPoints[k];
            const glm::vec2 &tailEnd = currentPoints[k + 1];

            conn.segments[k - 1].delta =
                (oppTail == Ori::horizontal) ? (tailStart.x - prevPt.x)
                                             : (tailStart.y - prevPt.y);

            const float tailLen =
                (oriTail == Ori::horizontal) ? (tailEnd.x - tailStart.x)
                                             : (tailEnd.y - tailStart.y);

            if (std::abs(tailLen) >= kMinSplitSegLen) {
                const float sign = tailLen >= 0.f ? 1.f : -1.f;
                const float stub =
                    sign * std::clamp(std::abs(tailLen) * 0.3f, 18.f, 28.f);
                conn.segments.push_back({oriTail, tailLen - stub});
                conn.segments.push_back({oppTail, 0.f});
            } else {
                conn.segments.push_back({oriTail, tailLen});
            }

            prep.activeSegIdx = static_cast<uint32_t>(k);
            prep.isVerticalSeg = (oriTail == Ori::vertical);
            prep.insertedAtFront = 0;
            prep.valid = true;
            return prep;
        }

        prep.activeSegIdx = segIdx;
        prep.isVerticalSeg =
            (conn.segments[segIdx].orientation == Ori::vertical);
        prep.insertedAtFront = 0;
        prep.valid = true;
        return prep;
    }

    void applyWireSegmentDragDelta(ECS::Comps::Connection &conn,
                                   uint32_t activeSegIdx,
                                   float axisDelta,
                                   float initialPrevDelta,
                                   float initialNextDelta,
                                   bool hasNextCompensate) {
        if (activeSegIdx == 0 || activeSegIdx > conn.segments.size()) {
            return;
        }

        float newPrev = initialPrevDelta + axisDelta;
        if (std::abs(newPrev) < kSnapZeroEps) {
            newPrev = 0.f;
        }
        const float appliedDelta = newPrev - initialPrevDelta;
        conn.segments[activeSegIdx - 1].delta = newPrev;

        if (hasNextCompensate &&
            static_cast<size_t>(activeSegIdx + 1) + 1 < conn.segments.size()) {
            conn.segments[activeSegIdx + 1].delta =
                initialNextDelta - appliedDelta;
        }
    }

    void drawWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                      const std::vector<glm::vec2> &points,
                      ECS::Comps::WireRouteMode mode,
                      const Renderer::Color &color,
                      float thickness,
                      float zIndex,
                      PickingId pickingId,
                      int32_t hoveredSegIdx,
                      bool drawGlow) {
        if (!r || points.size() < 2) {
            return;
        }

        if (drawGlow) {
            Renderer::PathProps glowProps;
            glowProps.strokeColor = color.withAlpha(0.22f);
            glowProps.strokeSize = thickness + 4.0f;
            glowProps.jointRadius =
                mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius
                                                              : 0.f;
            glowProps.renderFill = false;
            glowProps.closePath = false;
            glowProps.zIndex = zIndex - 0.01f;
            glowProps.id = PickingId::invalid();
            glowProps.writePicking = false;
            glowProps.lineCap = Renderer::PathLineCap::Round;
            glowProps.lineJoin = Renderer::PathLineJoin::Round;

            r->beginPath(glowProps);
            r->pathMoveTo(points.front());
            if (mode == ECS::Comps::WireRouteMode::bezier &&
                points.size() == 4) {
                r->pathCubicTo(points[1],
                               points[2],
                               points[3],
                               glowProps.strokeSize,
                               PickingId::invalid());
            } else {
                for (size_t i = 1; i < points.size(); ++i) {
                    r->pathLineTo(points[i],
                                  glowProps.strokeSize,
                                  PickingId::invalid());
                }
            }
            r->endPath();
        }

        Renderer::PathProps pathProps;
        pathProps.strokeColor = color;
        pathProps.strokeSize = thickness;
        pathProps.jointRadius =
            mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius : 0.f;
        pathProps.renderFill = false;
        pathProps.closePath = false;
        pathProps.zIndex = zIndex;
        pathProps.id = pickingId;
        pathProps.writePicking = pickingId.isValid();
        pathProps.lineCap = Renderer::PathLineCap::Round;
        pathProps.lineJoin = Renderer::PathLineJoin::Round;

        r->beginPath(pathProps);
        r->pathMoveTo(points.front());

        if (mode == ECS::Comps::WireRouteMode::bezier && points.size() == 4) {
            r->pathCubicTo(points[1], points[2], points[3], thickness, pickingId);
        } else {
            for (size_t i = 1; i < points.size(); ++i) {
                const uint32_t segIdx = static_cast<uint32_t>(i - 1);
                PickingId segPick = pickingId;
                if (pickingId.isValid()) {
                    segPick.info = segIdx;
                }
                const float segWidth =
                    hoveredSegIdx == static_cast<int32_t>(segIdx)
                        ? thickness + 1.3f
                        : thickness;
                r->pathLineTo(points[i], segWidth, segPick);
            }
        }

        r->endPath();
    }

    void drawCachedWirePath(const std::shared_ptr<Renderer::IRenderer2D> &r,
                            ECS::Comps::ConnectionRouteCache &cache,
                            ECS::Comps::WireRouteMode mode,
                            const Renderer::Color &color,
                            float thickness,
                            float zIndex,
                            PickingId pickingId,
                            int32_t hoveredSegIdx,
                            bool drawGlow) {
        if (!r || cache.points.size() < 2) {
            return;
        }

        if (drawGlow) {
            Renderer::PathProps glowProps;
            glowProps.strokeColor = color.withAlpha(0.22f);
            glowProps.strokeSize = thickness + 4.0f;
            glowProps.jointRadius =
                mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius
                                                              : 0.f;
            glowProps.renderFill = false;
            glowProps.closePath = false;
            glowProps.zIndex = zIndex - 0.01f;
            glowProps.id = PickingId::invalid();
            glowProps.writePicking = false;
            glowProps.lineCap = Renderer::PathLineCap::Round;
            glowProps.lineJoin = Renderer::PathLineJoin::Round;

            r->beginPath(glowProps);
            r->pathMoveTo(cache.points.front());
            if (mode == ECS::Comps::WireRouteMode::bezier &&
                cache.points.size() == 4) {
                r->pathCubicTo(cache.points[1],
                               cache.points[2],
                               cache.points[3],
                               glowProps.strokeSize,
                               PickingId::invalid());
            } else {
                for (size_t i = 1; i < cache.points.size(); ++i) {
                    r->pathLineTo(cache.points[i],
                                  glowProps.strokeSize,
                                  PickingId::invalid());
                }
            }
            r->endPath();
        }

        const bool pickChanged =
            cache.cachedPathPickId.runtimeId != pickingId.runtimeId ||
            cache.cachedPathPickId.info != pickingId.info;
        const bool needRebuild =
            !cache.cachedPath || cache.cachedPathVersion != cache.routeVersion ||
            pickChanged || cache.cachedPathHoveredSeg != hoveredSegIdx ||
            cache.cachedPathThickness != thickness;

        if (needRebuild) {
            if (!cache.cachedPath) {
                cache.cachedPath = std::make_shared<Renderer::Path2D>();
            }
            auto &path = *cache.cachedPath;
            path.clear();
            path.reserve(cache.points.size());
            path.moveTo(cache.points.front());

            if (mode == ECS::Comps::WireRouteMode::bezier &&
                cache.points.size() == 4) {
                path.cubicTo(cache.points[1],
                             cache.points[2],
                             cache.points[3],
                             thickness,
                             pickingId);
            } else {
                for (size_t i = 1; i < cache.points.size(); ++i) {
                    const uint32_t segIdx = static_cast<uint32_t>(i - 1);
                    PickingId segPick = pickingId;
                    if (pickingId.isValid()) {
                        segPick.info = segIdx;
                    }
                    const float segWidth =
                        hoveredSegIdx == static_cast<int32_t>(segIdx)
                            ? thickness + 1.3f
                            : thickness;
                    path.lineTo(cache.points[i], segWidth, segPick);
                }
            }

            cache.cachedPathVersion = cache.routeVersion;
            cache.cachedPathPickId = pickingId;
            cache.cachedPathHoveredSeg = hoveredSegIdx;
            cache.cachedPathThickness = thickness;
        }

        Renderer::PathProps pathProps;
        pathProps.strokeColor = color;
        pathProps.strokeSize = thickness;
        pathProps.jointRadius =
            mode == ECS::Comps::WireRouteMode::orthogonal ? kJointRadius : 0.f;
        pathProps.renderFill = false;
        pathProps.closePath = false;
        pathProps.zIndex = zIndex;
        pathProps.id = pickingId;
        pathProps.writePicking = pickingId.isValid();
        pathProps.lineCap = Renderer::PathLineCap::Round;
        pathProps.lineJoin = Renderer::PathLineJoin::Round;

        r->drawPath(*cache.cachedPath, pathProps);
    }
} // namespace Bess::Core::Canvas::Connections
