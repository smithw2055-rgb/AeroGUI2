#include "MotionArtboardPlacement.hpp"
#include "aero/motion/MotionTextLayout.hpp"
#include "aero/motion/MotionVectorHitTest.hpp"
#include "aero/motion/MotionVisualExtension.hpp"
#include "aero/motion/UnifiedMotionRuntime.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "aero/asset/GradientBrush.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/VectorEmitter.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"

namespace aero::motion {
namespace {

constexpr float kPi = 3.14159265358979323846f;

[[nodiscard]] Color UnpackRgba32(std::uint32_t rgba, float opacityMultiplier = 1.0f) noexcept {
    const float r = static_cast<float>(rgba & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f;
    const float a = (static_cast<float>((rgba >> 24u) & 0xFFu) / 255.0f) * opacityMultiplier;
    return Color{r, g, b, std::clamp(a, 0.0f, 1.0f)};
}

[[nodiscard]] Rect IntersectRects(const Rect& a, const Rect& b) noexcept {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.width, b.x + b.width);
    const float y1 = std::min(a.y + a.height, b.y + b.height);
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

[[nodiscard]] Rect TransformRectViewportBounds(
    const Rect& localRect,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D) noexcept {
    if (has3D) {
        return world3D.TransformRectBounds(localRect);
    }
    if (!world2D.IsIdentity()) {
        return world2D.TransformRectBounds(localRect);
    }
    return localRect;
}

inline void AttachNodeGradientBrush(
    PagedRenderTree& tree,
    std::uint32_t nid,
    std::int32_t gradId) noexcept {
    VisualRenderAdapter::AttachNodeGradientBrush(tree, nid, gradId);
}

inline void ApplyNodeTransform(
    PagedRenderTree& tree,
    std::uint32_t beginNid,
    std::uint32_t endNid,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) noexcept {
    VisualRenderAdapter::ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
}

[[nodiscard]] Color UnpackArgb32(std::uint32_t argb, float opacityMultiplier = 1.0f) noexcept {
    const float a = (static_cast<float>((argb >> 24u) & 0xFFu) / 255.0f) * std::clamp(opacityMultiplier, 0.0f, 1.0f);
    const float r = static_cast<float>((argb >> 16u) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((argb >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(argb & 0xFFu) / 255.0f;
    return Color{r, g, b, a};
}

[[nodiscard]] std::uint32_t PackColorToRgba32(const Color& c) noexcept {
    const auto u8 = [](float v) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    };
    return u8(c.r) | (u8(c.g) << 8u) | (u8(c.b) << 16u) | (u8(c.a) << 24u);
}

inline void MotionHashMix64(std::uint64_t& h, std::uint64_t v) noexcept {
    h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6u) + (h >> 2u);
}

struct MotionSubpath {
    std::vector<Point> pts;
    bool closed = true;
};

struct MotionVertDesc {
    Point pos{};
    Point inPt{};
    Point outPt{};
    float straightRadius = 0.0f;
    bool isCubic = false;
};

// Flatten in local coordinates, but measure flatness against the view's pixel
// scale. Projection checks keep a collinear cusp from becoming a straight line.
void FlattenMotionCubic(
    Point p0, Point p1, Point p2, Point p3, int depth, std::vector<Point>& out, float toleranceSq) {
    const float dx = p3.x - p0.x;
    const float dy = p3.y - p0.y;
    const float ux = p1.x - p0.x;
    const float uy = p1.y - p0.y;
    const float vx = p2.x - p0.x;
    const float vy = p2.y - p0.y;
    const float chordSq = dx * dx + dy * dy;
    bool flat = false;
    if (chordSq > 1e-12f) {
        const float d1 = dx * uy - dy * ux;
        const float d2 = dx * vy - dy * vx;
        const float s1 = ux * dx + uy * dy;
        const float s2 = vx * dx + vy * dy;
        flat = s1 >= 0.0f && s2 >= s1 && s2 <= chordSq &&
            std::max(d1 * d1, d2 * d2) <= toleranceSq * chordSq;
    } else {
        flat = std::max(ux * ux + uy * uy, vx * vx + vy * vy) <= toleranceSq;
    }
    if (depth >= 9 || flat) {
        out.push_back(p3);
        return;
    }
    const Point p01{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
    const Point p12{(p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f};
    const Point p23{(p2.x + p3.x) * 0.5f, (p2.y + p3.y) * 0.5f};
    const Point p012{(p01.x + p12.x) * 0.5f, (p01.y + p12.y) * 0.5f};
    const Point p123{(p12.x + p23.x) * 0.5f, (p12.y + p23.y) * 0.5f};
    const Point p0123{(p012.x + p123.x) * 0.5f, (p012.y + p123.y) * 0.5f};
    FlattenMotionCubic(p0, p01, p012, p0123, depth + 1, out, toleranceSq);
    FlattenMotionCubic(p0123, p123, p23, p3, depth + 1, out, toleranceSq);
}

float MotionCurveToleranceSq(const Matrix2D& m) noexcept {
    const float pixelsPerUnit = std::max(
        std::hypot(m.m00, m.m10), std::hypot(m.m01, m.m11));
    const float tol = 0.30f / std::clamp(pixelsPerUnit, 0.01f, 1000.0f);
    return tol * tol;
}

MotionSubpath BuildMotionRoundedRectSubpath(
    float ox, float oy, float w, float h,
    float rTL, float rTR, float rBR, float rBL, float toleranceSq) {
    MotionSubpath sp{};
    sp.closed = true;
    const float x0 = -ox * w;
    const float y0 = -oy * h;
    const float x1 = x0 + w;
    const float y1 = y0 + h;
    const float maxR = 0.5f * std::min(std::fabs(w), std::fabs(h));
    rTL = std::clamp(rTL, 0.0f, maxR);
    rTR = std::clamp(rTR, 0.0f, maxR);
    rBR = std::clamp(rBR, 0.0f, maxR);
    rBL = std::clamp(rBL, 0.0f, maxR);
    constexpr float kK = 0.55228475f;
    sp.pts.push_back(Point{x0 + rTL, y0});
    sp.pts.push_back(Point{x1 - rTR, y0});
    if (rTR > 0.05f) FlattenMotionCubic({x1 - rTR, y0}, {x1 - rTR * (1.0f - kK), y0}, {x1, y0 + rTR * (1.0f - kK)}, {x1, y0 + rTR}, 0, sp.pts, toleranceSq);
    sp.pts.push_back(Point{x1, y1 - rBR});
    if (rBR > 0.05f) FlattenMotionCubic({x1, y1 - rBR}, {x1, y1 - rBR * (1.0f - kK)}, {x1 - rBR * (1.0f - kK), y1}, {x1 - rBR, y1}, 0, sp.pts, toleranceSq);
    sp.pts.push_back(Point{x0 + rBL, y1});
    if (rBL > 0.05f) FlattenMotionCubic({x0 + rBL, y1}, {x0 + rBL * (1.0f - kK), y1}, {x0, y1 - rBL * (1.0f - kK)}, {x0, y1 - rBL}, 0, sp.pts, toleranceSq);
    sp.pts.push_back(Point{x0, y0 + rTL});
    if (rTL > 0.05f) FlattenMotionCubic({x0, y0 + rTL}, {x0, y0 + rTL * (1.0f - kK)}, {x0 + rTL * (1.0f - kK), y0}, {x0 + rTL, y0}, 0, sp.pts, toleranceSq);
    return sp;
}

MotionSubpath BuildMotionEllipseSubpath(float ox, float oy, float w, float h, float toleranceSq) {
    MotionSubpath sp{};
    sp.closed = true;
    const float cx = (0.5f - ox) * w;
    const float cy = (0.5f - oy) * h;
    const float rx = 0.5f * w;
    const float ry = 0.5f * h;
    constexpr float kK = 0.55228475f;
    sp.pts.push_back(Point{cx + rx, cy});
    FlattenMotionCubic({cx + rx, cy}, {cx + rx, cy + ry * kK}, {cx + rx * kK, cy + ry}, {cx, cy + ry}, 0, sp.pts, toleranceSq);
    FlattenMotionCubic({cx, cy + ry}, {cx - rx * kK, cy + ry}, {cx - rx, cy + ry * kK}, {cx - rx, cy}, 0, sp.pts, toleranceSq);
    FlattenMotionCubic({cx - rx, cy}, {cx - rx, cy - ry * kK}, {cx - rx * kK, cy - ry}, {cx, cy - ry}, 0, sp.pts, toleranceSq);
    FlattenMotionCubic({cx, cy - ry}, {cx + rx * kK, cy - ry}, {cx + rx, cy - ry * kK}, {cx + rx, cy}, 0, sp.pts, toleranceSq);
    return sp;
}

#include "MotionPathTrim.inl"
#include "MotionMaskStrength.inl"
#include "MotionIsolatedMask.inl"
#include "MotionThinCoverage.inl"
#include "MotionStrokeTessellation.inl"

[[nodiscard]] bool ComputeMotionStrokeBounds(
    const std::vector<Point>& triangles,
    float& minX, float& minY, float& maxX, float& maxY) noexcept {
    if (triangles.empty()) return false;
    minX = maxX = triangles.front().x;
    minY = maxY = triangles.front().y;
    for (const Point& p : triangles) {
        minX = std::min(minX, p.x);
        minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x);
        maxY = std::max(maxY, p.y);
    }
    return maxX > minX && maxY > minY;
}

[[nodiscard]] bool ComputeMotionSubpathsBounds(
    const std::vector<MotionSubpath>& subpaths,
    float& outMinX, float& outMinY, float& outMaxX, float& outMaxY) noexcept {
    bool any = false;
    float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
    for (const MotionSubpath& sp : subpaths) {
        for (const Point& pt : sp.pts) {
            minX = std::min(minX, pt.x);
            minY = std::min(minY, pt.y);
            maxX = std::max(maxX, pt.x);
            maxY = std::max(maxY, pt.y);
            any = true;
        }
    }
    if (!any || (maxX - minX) <= 1e-4f || (maxY - minY) <= 1e-4f) {
        return false;
    }
    outMinX = minX;
    outMinY = minY;
    outMaxX = maxX;
    outMaxY = maxY;
    return true;
}

void AppendMotionSubpathsTriangleFan(
    const std::vector<MotionSubpath>& subpaths,
    std::vector<Point>& outVerts) {
    outVerts.clear();
    std::size_t totalTris = 0u;
    for (const MotionSubpath& sp : subpaths) {
        if (sp.pts.size() >= 3u) totalTris += (sp.pts.size() - 2u);
    }
    if (totalTris == 0u) return;
    outVerts.reserve(totalTris * 3u);
    for (const MotionSubpath& sp : subpaths) {
        const std::size_t n = sp.pts.size();
        if (n < 3u) continue;
        const Point p0 = sp.pts[0];
        for (std::size_t k = 1u; k + 1u < n; ++k) {
            outVerts.push_back(p0);
            outVerts.push_back(sp.pts[k]);
            outVerts.push_back(sp.pts[k + 1u]);
        }
    }
}

void TriangulateSimplePolygonEarcut(
    const std::vector<Point>& rawPts,
    std::vector<Point>& outCleanPts,
    std::uint16_t baseVertex,
    std::vector<std::uint16_t>& outIdx) {
    outCleanPts.clear();
    outCleanPts.reserve(rawPts.size());
    for (const Point& p : rawPts) {
        if (outCleanPts.size() >= 2048u) break;
        if (outCleanPts.empty() ||
            std::hypot(p.x - outCleanPts.back().x, p.y - outCleanPts.back().y) > 1e-2f) {
            outCleanPts.push_back(p);
        }
    }
    while (outCleanPts.size() > 2u &&
           std::hypot(outCleanPts.front().x - outCleanPts.back().x,
                      outCleanPts.front().y - outCleanPts.back().y) <= 1e-2f) {
        outCleanPts.pop_back();
    }
    const std::size_t n = outCleanPts.size();
    if (n < 3u) return;
    if (n == 3u) {
        outIdx.push_back(baseVertex);
        outIdx.push_back(static_cast<std::uint16_t>(baseVertex + 1u));
        outIdx.push_back(static_cast<std::uint16_t>(baseVertex + 2u));
        return;
    }

    // Signed area to determine winding
    double area2 = 0.0;
    for (std::size_t i = 0u; i < n; ++i) {
        const Point& a = outCleanPts[i];
        const Point& b = outCleanPts[(i + 1u) % n];
        area2 += static_cast<double>(a.x) * static_cast<double>(b.y) -
                 static_cast<double>(b.x) * static_cast<double>(a.y);
    }
    if (std::fabs(area2) <= 1e-6) return;
    const float orient = (area2 >= 0.0) ? 1.0f : -1.0f;

    std::vector<std::uint16_t> ring(n);
    for (std::size_t i = 0u; i < n; ++i) {
        ring[i] = static_cast<std::uint16_t>(i);
    }

    auto cross2 = [](const Point& a, const Point& b, const Point& c) noexcept -> float {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };
    auto pointInTri = [&](const Point& p, const Point& a, const Point& b, const Point& c) noexcept -> bool {
        if ((std::fabs(p.x - a.x) <= 1e-3f && std::fabs(p.y - a.y) <= 1e-3f) ||
            (std::fabs(p.x - b.x) <= 1e-3f && std::fabs(p.y - b.y) <= 1e-3f) ||
            (std::fabs(p.x - c.x) <= 1e-3f && std::fabs(p.y - c.y) <= 1e-3f)) {
            return false;
        }
        const float c1 = cross2(a, b, p) * orient;
        const float c2 = cross2(b, c, p) * orient;
        const float c3 = cross2(c, a, p) * orient;
        return (c1 >= -1e-4f) && (c2 >= -1e-4f) && (c3 >= -1e-4f);
    };

    std::size_t guard = n * 4u;
    while (ring.size() > 3u && guard-- > 0u) {
        const std::size_t m = ring.size();
        bool clipped = false;
        for (std::size_t i = 0u; i < m; ++i) {
            const std::uint16_t iPrev = ring[(i + m - 1u) % m];
            const std::uint16_t iCurr = ring[i];
            const std::uint16_t iNext = ring[(i + 1u) % m];
            const Point& a = outCleanPts[iPrev];
            const Point& b = outCleanPts[iCurr];
            const Point& c = outCleanPts[iNext];
            const float cr = cross2(a, b, c) * orient;
            if (cr <= 1e-5f) {
                // Drop strictly collinear vertex so earcut doesn't stall
                if (std::fabs(cr) <= 1e-5f) {
                    ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
                    clipped = true;
                    break;
                }
                continue;
            }

            bool containsOther = false;
            for (std::size_t j = 0u; j < m; ++j) {
                const std::uint16_t idx = ring[j];
                if (idx == iPrev || idx == iCurr || idx == iNext) continue;
                if (pointInTri(outCleanPts[idx], a, b, c)) {
                    containsOther = true;
                    break;
                }
            }
            if (containsOther) continue;

            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + iPrev));
            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + iCurr));
            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + iNext));
            ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
            break;
        }
        if (!clipped) {
            break;
        }
    }
    if (ring.size() == 3u) {
        outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[0]));
        outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[1]));
        outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[2]));
    } else if (ring.size() > 3u) {
        for (std::size_t k = 1u; k + 1u < ring.size(); ++k) {
            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[0]));
            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[k]));
            outIdx.push_back(static_cast<std::uint16_t>(baseVertex + ring[k + 1u]));
        }
    }
}

struct MotionMutableGradientSlot {
    std::uint32_t brushId = 0u;
    std::uint64_t lastSpecHash = 0u;
};

struct MotionMutableGradientCache {
    std::mutex mutex;
    std::unordered_map<std::uint64_t, MotionMutableGradientSlot> slots;
};

MotionMutableGradientCache& GetMotionGradientCache() {
    static MotionMutableGradientCache cache;
    return cache;
}

[[nodiscard]] std::uint64_t HashMotionGradientDesc(const GradientBrushDesc& d) noexcept {
    std::uint64_t h = 0x4D4F5447524144ULL;
    auto mixF = [&](float f) noexcept {
        std::uint32_t bits = 0u;
        const float q = std::round(f * 256.0f) * (1.0f / 256.0f);
        std::memcpy(&bits, &q, 4u);
        MotionHashMix64(h, bits);
    };
    MotionHashMix64(h, static_cast<std::uint64_t>(d.kind));
    mixF(d.startPoint.x); mixF(d.startPoint.y);
    mixF(d.endPoint.x); mixF(d.endPoint.y);
    mixF(d.center.x); mixF(d.center.y);
    mixF(d.radiusX); mixF(d.radiusY);
    for (const GradientStop& st : d.stops) {
        mixF(st.offset);
        MotionHashMix64(h, PackColorToRgba32(st.color));
    }
    return h;
}

[[nodiscard]] std::uint32_t ResolveMotionPaintGradientBrush(
    UIResourceStore* store,
    const motion::MotionPaintDef& paint,
    const motion::ConstSpan<motion::MotionPaintStopDef>& stops,
    Point gradStart,
    Point gradEnd,
    const Rect& coverQuad,
    std::uint64_t slotKey) {
    if (!store || stops.empty() || coverQuad.width <= 1e-4f || coverQuad.height <= 1e-4f) {
        return 0u;
    }
    if (paint.style != motion::MotionPaintStyle::LinearGradient &&
        paint.style != motion::MotionPaintStyle::RadialGradient) {
        return 0u;
    }
    GradientBrushDesc desc{};
    desc.mappingMode = BrushMappingMode::RelativeToBoundingBox;
    desc.spreadMethod = GradientSpreadMethod::Pad;
    desc.opacity = 1.0f;
    const float invW = 1.0f / coverQuad.width;
    const float invH = 1.0f / coverQuad.height;
    const float p0x = (gradStart.x - coverQuad.x) * invW;
    const float p0y = (gradStart.y - coverQuad.y) * invH;
    const float p1x = (gradEnd.x - coverQuad.x) * invW;
    const float p1y = (gradEnd.y - coverQuad.y) * invH;
    if (paint.style == motion::MotionPaintStyle::LinearGradient) {
        desc.kind = GradientBrushKind::Linear;
        desc.startPoint = Point{p0x, p0y};
        desc.endPoint = Point{p1x, p1y};
    } else {
        const float rad = std::max(1e-3f, std::hypot(gradEnd.x - gradStart.x, gradEnd.y - gradStart.y));
        desc.kind = GradientBrushKind::Radial;
        desc.center = Point{p0x, p0y};
        desc.gradientOrigin = Point{p0x, p0y};
        desc.radiusX = rad * invW;
        desc.radiusY = rad * invH;
    }
    desc.stops.reserve(stops.size());
    for (const motion::MotionPaintStopDef& st : stops) {
        desc.stops.push_back(GradientStop{std::clamp(st.position, 0.0f, 1.0f), UnpackArgb32(st.argb, 1.0f)});
    }

    auto& reg = store->GradientBrushes();
    const std::uint64_t specHash = HashMotionGradientDesc(desc);
    const std::uint64_t fullKey = slotKey ^ (reinterpret_cast<std::uintptr_t>(store) * 11400714819323198485ULL);
    auto& cache = GetMotionGradientCache();
    std::uint32_t existingId = 0u;
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (const auto it = cache.slots.find(fullKey); it != cache.slots.end()) {
            existingId = it->second.brushId;
            if (existingId > 0u && it->second.lastSpecHash == specHash && reg.Find(existingId) != nullptr) {
                return existingId;
            }
        }
    }
    if (existingId == 0u && reg.BrushCount() >= 200u) {
        return 0u;
    }
    const std::uint32_t finalId = reg.RegisterOrUpdateMutableGradient(existingId, std::move(desc));
    if (finalId > 0u) {
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (cache.slots.size() >= 1024u) {
            cache.slots.clear();
        }
        cache.slots[fullKey] = MotionMutableGradientSlot{finalId, specHash};
    }
    return finalId;
}

} // namespace

static std::size_t EmitMotionArtboard(
    PagedRenderTree& tree, const MotionDocumentView* doc, std::uint32_t abIdx,
    ConstSpan<MotionEvaluatedNodePose> instancePoses,
    const std::vector<MotionMat2D>* worldMats, float elapsedTimeSec,
    std::uint64_t docIdentity, const VisualNode& node, const Matrix2D& artboardWorld2D,
    const Matrix4x4& world3D, bool has3D, BlendingMode blend, Color tintMod, Rect worldClip,
    bool vectorOnly, std::uint32_t localNode,
    const UnifiedMotionRuntime* runtime = nullptr, MotionInstanceHandle instance = {});

std::size_t EmitMotionSceneVisual(
    PagedRenderTree& tree,
    const MotionVisualExtension& ext,
    const VisualWorld& world,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) {
    (void)world;
    const UnifiedMotionRuntime* rt = ext.RuntimeIfCreated();
    if (!rt || !ext.IsOwnedSceneNode(node) ||
        node.extensionInstanceIndex == 0xFFFFFFFFu || node.extensionInstanceGen == 0u) {
        return 0u;
    }
    const MotionInstanceHandle handle{node.extensionInstanceIndex, node.extensionInstanceGen};
    const MotionDocumentView* doc = rt->GetDocumentView(handle);
    const std::uint32_t abIdx = rt->GetArtboardIndex(handle);
    if (!doc || abIdx >= doc->artboards.size()) {
        return 0u;
    }
    const MotionArtboardDef& ab = doc->artboards[abIdx];
    if (ab.width <= 0.0f || ab.height <= 0.0f) {
        return 0u;
    }

    const VisualMotionBinding* bind = ext.GetMotionBinding(node.id);
    const Stretch stretch = bind ? bind->stretch : Stretch::Uniform;
    const StretchDirection stretchDir = bind ? bind->stretchDir : StretchDirection::Both;
    const std::uint32_t tintRgba = bind ? bind->tintRgba : 0xFFFFFFFFu;
    const Color tintMod = UnpackRgba32(tintRgba, effOpacity);
    if (tintMod.a <= 0.001f) {
        return 0u;
    }

    const auto place = detail::PlaceMotionArtboard(rect, ab.width, ab.height, stretch, stretchDir);
    if (!place.valid) return 0u;
    const Matrix2D artboardWorld2D = Matrix2D::Multiply(world2D, place.artboardToNode);

    const std::uint64_t docIdentity = reinterpret_cast<std::uintptr_t>(doc->artboards.data()) ^
        (static_cast<std::uint64_t>(handle.index) << 32u) ^ handle.generation;
    thread_local std::vector<MotionMat2D> worldMats;
    rt->ComputeArtboardNodeWorldMatrices(handle, worldMats);
    return EmitMotionArtboard(tree, doc, abIdx, rt->GetEvaluatedNodes(handle), &worldMats, rt->GetElapsedTimeSec(handle),
        docIdentity, node, artboardWorld2D, world3D, has3D, blend, tintMod,
        TransformRectViewportBounds(place.clipRect, world2D, world3D, has3D), false, kMotionInvalidIndex, rt, handle);
}

std::size_t BuildMotionVectorLayer(
    const MotionDocumentView& doc, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,
    const std::vector<MotionMat2D>& worldMats, float elapsedTimeSec,
    std::uint32_t width, std::uint32_t height, std::uint32_t localNode, PagedRenderTree& tree, UIResourceStore* resources) {
    tree.Clear();
    tree.SetResourceStore(resources);
    if (resources) resources->BeginPathMaskFrame();
    tree.SetUseGpuVectorStencil(true); // Also interpreted by the shared software rasterizer.
    if (width == 0 || height == 0 || artboard >= doc.artboards.size()) return 0u;
    const auto& ab = doc.artboards[artboard];
    if (ab.width <= 0.0f || ab.height <= 0.0f) return 0u;
    // Keep a stable owner for batched primitives; this layer is consumed before the next call.
    thread_local const VisualNode owner{};
    const Matrix2D toPixels{static_cast<float>(width) / ab.width, 0.0f, 0.0f,
                            static_cast<float>(height) / ab.height, 0.0f, 0.0f};
    return EmitMotionArtboard(tree, &doc, artboard, poses, worldMats.empty() ? nullptr : &worldMats, elapsedTimeSec,
        reinterpret_cast<std::uintptr_t>(doc.artboards.data()), owner, toPixels,
        Matrix4x4::Identity(), false, BlendingMode::Normal, Color{1,1,1,1},
        Rect{0,0,static_cast<float>(width),static_cast<float>(height)}, true, localNode);
}

static std::size_t EmitMotionArtboard(
    PagedRenderTree& tree, const MotionDocumentView* doc, std::uint32_t abIdx,
    ConstSpan<MotionEvaluatedNodePose> instancePoses,
    const std::vector<MotionMat2D>* worldMats, float elapsedTimeSec,
    std::uint64_t docIdentity, const VisualNode& node, const Matrix2D& artboardWorld2D,
    const Matrix4x4& world3D, bool has3D, BlendingMode blend, Color tintMod, Rect worldClip,
    bool vectorOnly, std::uint32_t localNode,
    const UnifiedMotionRuntime* runtime, MotionInstanceHandle instance) {
    const bool prevClipEnabled = tree.ActiveClipEnabled();
    const Rect prevClipRect = tree.ActiveClipRect();
    tree.SetActiveClipState(true, prevClipEnabled ? IntersectRects(prevClipRect, worldClip) : worldClip);

    const StencilBatchMode prevStencilMode = tree.ActiveStencilMode();
    const std::uint8_t prevStencilClipMask = tree.ActiveStencilClipMask();
    const bool useGpuStencil = tree.UseGpuVectorStencil();
    UIResourceStore* store = tree.ResourceStore();

    const motion::MotionTextOwnerIndex textOwners(doc->texts);
    constexpr int kMaxMotionDepth = 6;
    thread_local std::vector<motion::MotionEvaluatedNodePose> sNestedPoseStack[kMaxMotionDepth];
    thread_local std::vector<motion::MotionMat2D> sMotionWorldStack[kMaxMotionDepth];
    thread_local std::vector<Matrix2D> sNodeWorldStack[kMaxMotionDepth];
    thread_local std::vector<float> sNodeAlphaStack[kMaxMotionDepth];
    thread_local std::vector<std::uint8_t> sNodeVisStack[kMaxMotionDepth];
    thread_local std::vector<std::uint8_t> sNodeHasClipAncStack[kMaxMotionDepth];
    thread_local std::vector<std::uint8_t> sNodeComputedStack[kMaxMotionDepth];
    thread_local std::vector<MotionSubpath> sShapeSubpaths;
    thread_local std::vector<MotionSubpath> sTrimmedSubpaths;
    thread_local std::vector<MotionSubpath> sNextTrimmedSubpaths;
    thread_local std::vector<MotionSubpath> sClipSubpaths;
    thread_local std::vector<MotionVertDesc> sRawVerts;
    thread_local std::vector<MotionVertDesc> sSkinnedVerts;
    thread_local std::vector<MotionVertDesc> sEffVerts;
    thread_local std::vector<Point> sTris;
    thread_local std::vector<AeroVertex> sMeshVerts;
    thread_local std::vector<std::uint16_t> sMeshIdx;
    thread_local std::vector<Matrix2D> sSkinPalette;

    auto emitArtboard = [&](std::uint32_t curAbIdx,
                            const Matrix2D& curArtboardWorld2D,
                            float curAlpha,
                            int depth,
                            motion::ConstSpan<motion::MotionEvaluatedNodePose> curPoses,
                            const std::vector<motion::MotionMat2D>* precomputedWorldMats,
                            const motion::UnifiedMotionRuntime* currentRuntime, motion::MotionInstanceHandle currentInstance,
                            std::uint8_t inheritedClipMask, auto& selfEmit) -> std::size_t {
        if (depth >= kMaxMotionDepth || curAbIdx >= doc->artboards.size() || curAlpha <= 0.001f) {
            return 0u;
        }
        const motion::MotionArtboardDef& curAb = doc->artboards[curAbIdx];
        if (curAb.width <= 0.0f || curAb.height <= 0.0f) {
            return 0u;
        }
        const auto abNodes = doc->nodes.subspan(curAb.nodesRange.offset, curAb.nodesRange.count);
        const std::size_t nodeCount = abNodes.size();
        if (nodeCount == 0u) {
            return 0u;
        }
        const std::uint32_t abNodeOff = curAb.nodesRange.offset;
        const bool multiArtboard = (doc->artboards.size() > 1u);

        auto resolveLocalIdx = [&](std::uint32_t rawIdx) -> std::uint32_t {
            if (rawIdx == motion::kMotionInvalidIndex) {
                return motion::kMotionInvalidIndex;
            }
            if (rawIdx >= abNodeOff && (rawIdx - abNodeOff) < nodeCount) {
                return rawIdx - abNodeOff;
            }
            if (!multiArtboard && rawIdx < nodeCount) {
                return rawIdx;
            }
            if (rawIdx < nodeCount && abNodeOff == 0u) {
                return rawIdx;
            }
            return motion::kMotionInvalidIndex;
        };

        // 1. Obtain exact topologically-constrained artboard-space world matrices (including Artboard.originX/Y)
        auto& rawWorldMats = sMotionWorldStack[depth];
        const std::vector<motion::MotionMat2D>* activeWorldMatsPtr = precomputedWorldMats;
        if (!activeWorldMatsPtr) {
            motion::UnifiedMotionRuntime::ComputeArtboardNodeWorldMatrices(*doc, curAbIdx, curPoses, rawWorldMats);
            activeWorldMatsPtr = &rawWorldMats;
        }
        const auto& activeWorldMats = *activeWorldMatsPtr;

        auto& nodeWorld = sNodeWorldStack[depth];
        auto& nodeAlphaArr = sNodeAlphaStack[depth];
        auto& nodeVis = sNodeVisStack[depth];
        auto& nodeHasClipAnc = sNodeHasClipAncStack[depth];
        auto& nodeComputed = sNodeComputedStack[depth];
        nodeWorld.resize(nodeCount);
        nodeAlphaArr.resize(nodeCount);
        nodeVis.resize(nodeCount);
        nodeHasClipAnc.assign(nodeCount, 0u);
        nodeComputed.assign(nodeCount, 0u);

        for (std::size_t i = 0u; i < nodeCount; ++i) {
            if (i < activeWorldMats.size()) {
                const motion::MotionMat2D& wm = activeWorldMats[i];
                nodeWorld[i] = Matrix2D{wm.m00, wm.m01, wm.m10, wm.m11, wm.tx, wm.ty};
            } else {
                nodeWorld[i] = Matrix2D::Identity();
            }
        }

        auto computeNodeMeta = [&](std::size_t idx, auto& self) -> void {
            if (idx >= nodeCount || nodeComputed[idx] == 2u) return;
            if (nodeComputed[idx] == 1u) {
                nodeAlphaArr[idx] = 1.0f;
                nodeVis[idx] = 1u;
                nodeHasClipAnc[idx] = 0u;
                return;
            }
            nodeComputed[idx] = 1u;
            const motion::MotionNodeDef& nd = abNodes[idx];
            const bool hasPose = (idx < curPoses.size());
            const float op = std::clamp(hasPose ? curPoses[idx].opacity : nd.opacity, 0.0f, 1.0f);
            const bool hidden = hasPose ? curPoses[idx].hidden : (nd.hidden != 0u);
            const std::uint8_t ownClip = (nd.clipsRange.count > 0u || nd.hasClipInAncestors != 0u) ? 1u : 0u;
            const std::uint32_t parentLocal = resolveLocalIdx(nd.parentNodeIdx);
            if (parentLocal < nodeCount && parentLocal != idx) {
                self(parentLocal, self);
                nodeAlphaArr[idx] = nodeAlphaArr[parentLocal] * op;
                nodeVis[idx] = (nodeVis[parentLocal] != 0u && !hidden) ? 1u : 0u;
                nodeHasClipAnc[idx] = (nodeHasClipAnc[parentLocal] != 0u || ownClip != 0u) ? 1u : 0u;
            } else {
                nodeAlphaArr[idx] = op;
                nodeVis[idx] = hidden ? 0u : 1u;
                nodeHasClipAnc[idx] = ownClip;
            }
            nodeComputed[idx] = 2u;
        };
        for (std::size_t i = 0u; i < nodeCount; ++i) {
            computeNodeMeta(i, computeNodeMeta);
        }

        std::size_t emitted = 0u;

        // 2. Emit Artboard background paints (Solid, LinearGradient, RadialGradient)
        const auto bgPaints = doc->paints.subspan(curAb.bgPaintsRange.offset, curAb.bgPaintsRange.count);
        for (std::size_t bgIdx = 0u; bgIdx < bgPaints.size() && !(vectorOnly && depth == 0); ++bgIdx) {
            const motion::MotionPaintDef& bg = bgPaints[bgIdx];
            if (bg.enabled == 0u || bg.isStroke != 0u || bg.style == motion::MotionPaintStyle::None) continue;
            const float effOp = std::clamp(bg.opacity * curAlpha, 0.0f, 1.0f);
            if (effOp <= 0.001f) continue;

            const Rect bgRect{0.0f, 0.0f, curAb.width, curAb.height};
            const auto bN = static_cast<std::uint32_t>(tree.NodeCount());
            if (bg.style == motion::MotionPaintStyle::Solid) {
                Color col = UnpackArgb32(bg.solidArgb, effOp);
                col.r *= tintMod.r; col.g *= tintMod.g; col.b *= tintMod.b;
                col.a = std::clamp(col.a * tintMod.a, 0.0f, 1.0f);
                if (col.a <= 0.001f) continue;
                (void)tree.AllocateRenderNode(bgRect.x, bgRect.y, bgRect.width, bgRect.height, col, 0.0f, 0.0f, &node);
            } else {
                const auto stops = doc->paintStops.subspan(bg.stopsRange.offset, bg.stopsRange.count);
                std::uint64_t gKey = docIdentity ^ 0x424747524144ULL;
                MotionHashMix64(gKey, (static_cast<std::uint64_t>(curAbIdx) << 16u) | bgIdx);
                const std::uint32_t gradId = ResolveMotionPaintGradientBrush(
                    store, bg, stops, Point{bg.gradX0, bg.gradY0}, Point{bg.gradX1, bg.gradY1}, bgRect, gKey);
                if (gradId > 0u) {
                    const Color gTint{tintMod.r, tintMod.g, tintMod.b, std::clamp(tintMod.a * effOp, 0.0f, 1.0f)};
                    (void)tree.AllocateGradientRoundedRectNode(
                        bgRect.x, bgRect.y, bgRect.width, bgRect.height,
                        gradId, CornerRadius{}, false, gTint, 1.0f, &node);
                } else if (!stops.empty()) {
                    Color col = UnpackArgb32(stops[0].argb, effOp);
                    col.r *= tintMod.r; col.g *= tintMod.g; col.b *= tintMod.b;
                    col.a = std::clamp(col.a * tintMod.a, 0.0f, 1.0f);
                    if (col.a <= 0.001f) continue;
                    (void)tree.AllocateRenderNode(bgRect.x, bgRect.y, bgRect.width, bgRect.height, col, 0.0f, 0.0f, &node);
                }
            }
            const auto eN = static_cast<std::uint32_t>(tree.NodeCount());
            if (eN > bN) {
                ApplyNodeTransform(tree, bN, eN, curArtboardWorld2D, world3D, has3D, blend);
                emitted += (eN - bN);
            }
        }

        // 3. Skinning palette & recursive subpath collector (outputs in artboard space)
        auto buildSkinPalette = [&](const motion::Range32& skinRange, const Matrix2D& zeroBoneMat, bool includeArtboardXform) {
            sSkinPalette.clear();
            if (skinRange.count == 0u || doc->skinBones.empty()) {
                return;
            }
            const auto skinBones = doc->skinBones.subspan(skinRange.offset, skinRange.count);
            sSkinPalette.reserve(skinBones.size());
            for (std::size_t bi = 0u; bi < skinBones.size(); ++bi) {
                const motion::MotionSkinBoneDef& sb = skinBones[bi];
                Matrix2D skinMat{};
                if (bi == 0u && sb.boneNodeIdx == motion::kMotionInvalidIndex) {
                    // Rive bone index 0 = skin/path's own world transform (not identity!)
                    skinMat = zeroBoneMat;
                } else {
                    const std::uint32_t bLocal = resolveLocalIdx(sb.boneNodeIdx);
                    const Matrix2D boneW = (bLocal < nodeCount) ? nodeWorld[bLocal] : nodeWorld[0];
                    Matrix2D invBind{};
                    invBind.m00 = sb.invBindMulSkinBind.m00;
                    invBind.m01 = sb.invBindMulSkinBind.m01;
                    invBind.m10 = sb.invBindMulSkinBind.m10;
                    invBind.m11 = sb.invBindMulSkinBind.m11;
                    invBind.tx = sb.invBindMulSkinBind.tx;
                    invBind.ty = sb.invBindMulSkinBind.ty;
                    skinMat = Matrix2D::Multiply(boneW, invBind);
                }
                if (includeArtboardXform) {
                    skinMat = Matrix2D::Multiply(curArtboardWorld2D, skinMat);
                }
                sSkinPalette.push_back(skinMat);
            }
        };

        auto deformPackedPoint = [&](Point pt, std::uint32_t idxPacked, std::uint32_t wPacked, const Matrix2D& fallbackMat) -> Point {
            if (sSkinPalette.empty()) {
                return fallbackMat.TransformPoint(pt);
            }
            float sx = 0.0f, sy = 0.0f, wSum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const std::uint8_t w8 = static_cast<std::uint8_t>((wPacked >> (k * 8)) & 0xFFu);
                if (w8 == 0u) continue;
                const std::uint8_t bi = static_cast<std::uint8_t>((idxPacked >> (k * 8)) & 0xFFu);
                if (bi >= sSkinPalette.size()) continue;
                const float w = static_cast<float>(w8) * (1.0f / 255.0f);
                const Point tp = sSkinPalette[bi].TransformPoint(pt);
                sx += w * tp.x;
                sy += w * tp.y;
                wSum += w;
            }
            if (wSum > 1e-4f) {
                if (std::fabs(wSum - 1.0f) > 1e-3f) {
                    const float invW = 1.0f / wSum;
                    return Point{sx * invW, sy * invW};
                }
                return Point{sx, sy};
            }
            return fallbackMat.TransformPoint(pt);
        };

        auto appendPathInArtboardSpace = [&](std::uint32_t pathLocalIdx, std::uint32_t localPathIndex, const motion::MotionPathDef& p, const Matrix2D& pm, std::vector<MotionSubpath>& outPaths) {
            auto xformSubpath = [&](MotionSubpath& sp) {
                for (Point& pt : sp.pts) {
                    pt = pm.TransformPoint(pt);
                }
            };
            const float localToleranceSq = MotionCurveToleranceSq(Matrix2D::Multiply(curArtboardWorld2D, pm));
            const bool hasPathPose = (pathLocalIdx < curPoses.size());
            const float pw = (hasPathPose && curPoses[pathLocalIdx].hasWidthOverride) ? curPoses[pathLocalIdx].width : p.width;
            const float ph = (hasPathPose && curPoses[pathLocalIdx].hasHeightOverride) ? curPoses[pathLocalIdx].height : p.height;
            if (p.kind == motion::MotionPathKind::Rectangle) {
                if (std::fabs(pw) <= 1e-4f || std::fabs(ph) <= 1e-4f) return;
                MotionSubpath sp = BuildMotionRoundedRectSubpath(
                    p.originX, p.originY, pw, ph,
                    p.radiusTL, p.radiusTR, p.radiusBR, p.radiusBL, localToleranceSq);
                xformSubpath(sp);
                outPaths.push_back(std::move(sp));
                return;
            }
            if (p.kind == motion::MotionPathKind::Ellipse) {
                if (std::fabs(pw) <= 1e-4f || std::fabs(ph) <= 1e-4f) return;
                MotionSubpath sp = BuildMotionEllipseSubpath(p.originX, p.originY, pw, ph, localToleranceSq);
                xformSubpath(sp);
                outPaths.push_back(std::move(sp));
                return;
            }
            if (p.kind == motion::MotionPathKind::Polygon || p.kind == motion::MotionPathKind::Star) {
                if (std::fabs(pw) <= 1e-4f || std::fabs(ph) <= 1e-4f) return;
                const float x0 = -p.originX * pw;
                const float y0 = -p.originY * ph;
                MotionSubpath sp{};
                sp.closed = true;
                sp.pts = {Point{x0 + 0.5f * pw, y0}, Point{x0 + pw, y0 + ph}, Point{x0, y0 + ph}};
                xformSubpath(sp);
                outPaths.push_back(std::move(sp));
                return;
            }

            const auto verts = doc->pathVertices.subspan(p.verticesRange.offset, p.verticesRange.count);
            if (verts.size() < 2u) return;
            const bool closed = (p.closed != 0u);
            const bool hasSkin = (p.skinBonesRange.count > 1u && !doc->skinBones.empty());
            if (hasSkin) {
                buildSkinPalette(p.skinBonesRange, pm, false);
            } else {
                sSkinPalette.clear();
            }

            sRawVerts.clear();
            sSkinnedVerts.clear();
            bool canUseSkin = hasSkin;
            std::uint32_t vertexIndex = 0u;
            for (const auto& restVertex : verts) {
                auto v = restVertex;
                if (hasPathPose) {
                    for (const auto& delta : curPoses[pathLocalIdx].vertexDeltas) {
                        if (motion::VertexAnimationPath(delta.address) == localPathIndex &&
                            motion::VertexAnimationPoint(delta.address) == vertexIndex)
                            motion::ApplyVertexAnimationDelta(v, delta);
                    }
                }
                ++vertexIndex;
                MotionVertDesc vd{};
                vd.pos = Point{v.x, v.y};
                vd.inPt = vd.pos;
                vd.outPt = vd.pos;
                const bool isCubicVert = ((v.vertexFlags & 7u) != 0u);
                if (isCubicVert) {
                    vd.isCubic = true;
                    vd.inPt = Point{v.x + v.inX, v.y + v.inY};
                    vd.outPt = Point{v.x + v.outX, v.y + v.outY};
                } else {
                    // StraightVertex: Rive corner rounding radius is stored in v.inX (NOT a cubic handle!)
                    vd.isCubic = false;
                    vd.straightRadius = std::max(0.0f, v.inX);
                }
                sRawVerts.push_back(vd);

                if (canUseSkin) {
                    if ((v.vertexFlags & 8u) != 0u) {
                        MotionVertDesc sv = vd;
                        sv.pos = deformPackedPoint(vd.pos, v.boneIndicesPacked, v.boneWeightsPacked, pm);
                        if (vd.isCubic) {
                            const bool hasInW = (v.inBoneWeightsPacked != 0u);
                            const bool hasOutW = (v.outBoneWeightsPacked != 0u);
                            sv.inPt = deformPackedPoint(
                                vd.inPt,
                                hasInW ? v.inBoneIndicesPacked : v.boneIndicesPacked,
                                hasInW ? v.inBoneWeightsPacked : v.boneWeightsPacked,
                                pm);
                            sv.outPt = deformPackedPoint(
                                vd.outPt,
                                hasOutW ? v.outBoneIndicesPacked : v.boneIndicesPacked,
                                hasOutW ? v.outBoneWeightsPacked : v.boneWeightsPacked,
                                pm);
                        } else {
                            sv.inPt = sv.pos;
                            sv.outPt = sv.pos;
                        }
                        if (!std::isfinite(sv.pos.x) || !std::isfinite(sv.pos.y) ||
                            !std::isfinite(sv.inPt.x) || !std::isfinite(sv.inPt.y) ||
                            !std::isfinite(sv.outPt.x) || !std::isfinite(sv.outPt.y)) {
                            canUseSkin = false;
                        }
                        sSkinnedVerts.push_back(sv);
                    } else {
                        canUseSkin = false;
                    }
                }
            }

            const bool alreadyArtboard = canUseSkin && (sSkinnedVerts.size() == sRawVerts.size());
            const std::vector<MotionVertDesc>& activeVerts = alreadyArtboard ? sSkinnedVerts : sRawVerts;
            const std::size_t vn = activeVerts.size();
            sEffVerts.clear();
            sEffVerts.reserve(vn * 2u);
            for (std::size_t vi = 0u; vi < vn; ++vi) {
                const MotionVertDesc& v = activeVerts[vi];
                const bool isEndpoint = !closed && (vi == 0u || vi + 1u == vn);
                if (!v.isCubic && v.straightRadius > 0.1f && !isEndpoint && vn >= 3u) {
                    const Point prevP = activeVerts[(vi + vn - 1u) % vn].pos;
                    const Point nextP = activeVerts[(vi + 1u) % vn].pos;
                    const float dPrev = std::hypot(v.pos.x - prevP.x, v.pos.y - prevP.y);
                    const float dNext = std::hypot(nextP.x - v.pos.x, nextP.y - v.pos.y);
                    const float rr = std::min(v.straightRadius, 0.5f * std::min(dPrev, dNext));
                    if (rr > 0.1f && dPrev > 1e-3f && dNext > 1e-3f) {
                        const Point t1{v.pos.x + (prevP.x - v.pos.x) * (rr / dPrev),
                                       v.pos.y + (prevP.y - v.pos.y) * (rr / dPrev)};
                        const Point t2{v.pos.x + (nextP.x - v.pos.x) * (rr / dNext),
                                       v.pos.y + (nextP.y - v.pos.y) * (rr / dNext)};
                        constexpr float kK = 0.55228475f;
                        MotionVertDesc a{};
                        a.pos = t1; a.inPt = t1;
                        a.outPt = Point{t1.x + (v.pos.x - t1.x) * kK, t1.y + (v.pos.y - t1.y) * kK};
                        a.isCubic = true;
                        MotionVertDesc b{};
                        b.pos = t2; b.outPt = t2;
                        b.inPt = Point{t2.x + (v.pos.x - t2.x) * kK, t2.y + (v.pos.y - t2.y) * kK};
                        b.isCubic = true;
                        sEffVerts.push_back(a);
                        sEffVerts.push_back(b);
                        continue;
                    }
                }
                sEffVerts.push_back(v);
            }

            if (sEffVerts.size() < 2u) return;
            MotionSubpath sp{};
            sp.closed = closed;
            sp.pts.push_back(sEffVerts[0].pos);
            const float toleranceSq = alreadyArtboard ? MotionCurveToleranceSq(curArtboardWorld2D) : localToleranceSq;
            const std::size_t segs = closed ? sEffVerts.size() : (sEffVerts.size() - 1u);
            for (std::size_t si = 0u; si < segs; ++si) {
                const MotionVertDesc& a = sEffVerts[si];
                const MotionVertDesc& b = sEffVerts[(si + 1u) % sEffVerts.size()];
                if (!a.isCubic && !b.isCubic) {
                    sp.pts.push_back(b.pos);
                } else {
                    FlattenMotionCubic(a.pos, a.outPt, b.inPt, b.pos, 0, sp.pts, toleranceSq);
                }
            }
            if (!alreadyArtboard) {
                xformSubpath(sp);
            }
            outPaths.push_back(std::move(sp));
        };

        auto collectShapeSubpaths = [&](std::uint32_t rootLocalIdx,
                                        std::vector<MotionSubpath>& outPaths,
                                        bool includeChildShapes) {
            outPaths.clear();
            auto walk = [&](std::uint32_t cur, auto& self) -> void {
                if (cur >= nodeCount || nodeVis[cur] == 0u) return;
                const motion::MotionNodeDef& curNd = abNodes[cur];
                if (curNd.pathsRange.count > 0u) {
                    const auto curPaths = doc->paths.subspan(curNd.pathsRange.offset, curNd.pathsRange.count);
                    for (const motion::MotionPathDef& p : curPaths) {
                        appendPathInArtboardSpace(cur, static_cast<std::uint32_t>(&p - curPaths.begin()), p, nodeWorld[cur], outPaths);
                    }
                }
                const auto children = doc->u32Indices.subspan(curNd.childrenRange.offset, curNd.childrenRange.count);
                for (std::uint32_t rawChild : children) {
                    const std::uint32_t childLocal = resolveLocalIdx(rawChild);
                    if (childLocal >= nodeCount || childLocal == cur) continue;
                    const motion::MotionNodeKind ck = abNodes[childLocal].kind;
                    if (ck == motion::MotionNodeKind::NestedArtboard || ck == motion::MotionNodeKind::ImageMesh) continue;
                    if (!includeChildShapes && ck == motion::MotionNodeKind::Shape) continue;
                    self(childLocal, self);
                }
            };
            walk(rootLocalIdx, walk);
        };

        // 4. Fold masks per artboard level, reserving up to 3 nested clip bits.
        struct GpuClipReq {
            std::uint64_t clipKey = 0u;
            std::uint32_t srcLocalIdx = 0u;
            bool evenOdd = false;
        };
        // Fold all clips at this artboard level onto one reserved bit.
        // Preserve the inherited bits so sibling placements can reuse them.
        std::uint8_t activeLocalClipBit = 0u;
        Rect activeClipBounds{};
        std::vector<std::uint64_t> activeClipKeys;
        std::vector<GpuClipReq> desiredGpuClips;
        auto resolveMotionBlend = [&](std::uint8_t paintBlend, std::uint8_t nodeBlend) noexcept -> BlendingMode {
            const std::uint8_t code = (paintBlend != 0u) ? paintBlend : nodeBlend;
            switch (code) {
            case 1u: return BlendingMode::Multiply;
            case 2u: return BlendingMode::Screen;
            case 3u: return BlendingMode::Additive;
            default: return blend;
            }
        };
        auto emitStencilQuad = [&](StencilBatchMode mode, std::uint8_t clipMask, const Rect& q, const Color& col, std::uint32_t gradId = 0u, BlendingMode quadBlend = BlendingMode::Normal, bool useQuadBlend = false) {
            tree.SetActiveStencilState(mode, clipMask);
            const auto bN = static_cast<std::uint32_t>(tree.NodeCount());
            if (gradId > 0u) {
                (void)tree.AllocateGradientRoundedRectNode(
                    q.x, q.y, q.width, q.height, gradId, CornerRadius{}, false, col, 1.0f, &node);
            } else {
                (void)tree.AllocateRenderNode(q.x, q.y, q.width, q.height, col, 0.0f, 0.0f, &node);
            }
            const auto eN = static_cast<std::uint32_t>(tree.NodeCount());
            if (eN > bN) {
                ApplyNodeTransform(tree, bN, eN, curArtboardWorld2D, world3D, has3D, useQuadBlend ? quadBlend : blend);
                emitted += (eN - bN);
            }
        };

        auto clearAllGpuClips = [&]() {
            if (activeLocalClipBit!=0u)
                emitStencilQuad(StencilBatchMode::ClearClipBit,activeLocalClipBit,activeClipBounds,Color{1,1,1,1});
            activeLocalClipBit=0u;
            activeClipKeys.clear();
            tree.SetActiveStencilState(StencilBatchMode::None,0u);
        };

        auto syncGpuClips = [&](const std::vector<GpuClipReq>& desired, std::uint8_t& outMask) {
            outMask=inheritedClipMask;
            const bool sameSet=desired.size()==activeClipKeys.size() &&
                std::all_of(desired.begin(),desired.end(),[&](const GpuClipReq& clip){
                    return std::find(activeClipKeys.begin(),activeClipKeys.end(),clip.clipKey)!=activeClipKeys.end();
                });
            if (sameSet) {
                outMask|=activeLocalClipBit;
                return true;
            }
            clearAllGpuClips();
            if (desired.empty() || !useGpuStencil) return true;
            std::uint8_t bit=0u;
            for (const auto b : {0x20u,0x40u,0x80u}) if ((inheritedClipMask&b)==0u) {
                bit=static_cast<std::uint8_t>(b);
                break;
            }
            if (bit==0u) return false;
            for (const auto& clip:desired) {
                collectShapeSubpaths(clip.srcLocalIdx,sClipSubpaths,true);
                float minX=0,minY=0,maxX=0,maxY=0;
                if (sClipSubpaths.empty() || !ComputeMotionSubpathsBounds(sClipSubpaths,minX,minY,maxX,maxY)) {
                    clearAllGpuClips();
                    return false;
                }
                AppendMotionSubpathsTriangleFan(sClipSubpaths,sTris);
                if (sTris.size()<3u) {
                    clearAllGpuClips();
                    return false;
                }
                const Rect bounds{minX-2,minY-2,maxX-minX+4,maxY-minY+4};
                // First compute new winding only inside the preceding intersection;
                // then clear its previous high bit without clearing winding and promote.
                tree.SetActiveStencilState(clip.evenOdd?StencilBatchMode::FillEvenOdd:StencilBatchMode::FillNonZero,
                    static_cast<std::uint8_t>(inheritedClipMask|activeLocalClipBit));
                emitted+=tree.AllocateStencilTriangleListNodes(
                    sTris.data(),sTris.size(),curArtboardWorld2D,world3D,has3D,&node);
                if (activeLocalClipBit!=0u)
                    emitStencilQuad(StencilBatchMode::ClearClipBit,bit,activeClipBounds,Color{1,1,1,1});
                emitStencilQuad(StencilBatchMode::PromoteWindingToClip,bit,bounds,Color{1,1,1,1});
                activeLocalClipBit=bit;
                activeClipBounds=bounds;
                activeClipKeys.push_back(clip.clipKey);
            }
            tree.SetActiveStencilState(StencilBatchMode::None,0u);
            outMask|=activeLocalClipBit;
            return true;
        };
        // 5. Render drawables in exact back-to-front renderOrder
        const auto renderOrder = doc->u32Indices.subspan(curAb.renderOrderRange.offset, curAb.renderOrderRange.count);
        const std::size_t drawCount = renderOrder.empty() ? nodeCount : renderOrder.size();

        for (std::size_t di = 0u; di < drawCount; ++di) {
            const std::uint32_t localIdx = renderOrder.empty()
                ? static_cast<std::uint32_t>(di)
                : resolveLocalIdx(renderOrder[di]);
            if (localIdx >= nodeCount || nodeVis[localIdx] == 0u || nodeAlphaArr[localIdx] <= 0.001f ||
                (depth == 0 && localNode != motion::kMotionInvalidIndex && localIdx != localNode)) {
                continue;
            }
            const motion::MotionNodeDef& nd = abNodes[localIdx];
            const Matrix2D shapeWorld2D = Matrix2D::Multiply(curArtboardWorld2D, nodeWorld[localIdx]);
            float nodeAlpha = nodeAlphaArr[localIdx] * curAlpha;
            const bool hasPose = (localIdx < curPoses.size());

            // Collect and synchronize this drawable or placement's local ancestor clips.
            if (nd.kind != motion::MotionNodeKind::Shape && nd.kind != motion::MotionNodeKind::NestedArtboard &&
                nd.kind != motion::MotionNodeKind::ImageMesh) continue;
            desiredGpuClips.clear();
            // Multiple painted masks must be sampled independently and
            // multiplied after the destination paints have been composited.
            std::vector<std::pair<std::uint32_t,bool>> paintedRefs;
            bool isolatePainted=false;
            for (std::uint32_t anc=localIdx,guard=0u; nodeHasClipAnc[localIdx] && anc<nodeCount && guard<64u; ++guard) {
                for (const auto& cr:doc->clipRefs.subspan(abNodes[anc].clipsRange.offset,abNodes[anc].clipsRange.count)) {
                    if (!cr.enabled || cr.maskMode==motion::MotionMaskMode::Geometric) continue;
                    const auto src=resolveLocalIdx(cr.sourceNodeIdx);
                    if (src>=nodeCount) continue;
                    const auto key=std::make_pair(src,cr.maskMode==motion::MotionMaskMode::Luminance);
                    if (std::find(paintedRefs.begin(),paintedRefs.end(),key)==paintedRefs.end()) paintedRefs.push_back(key);
                    isolatePainted=isolatePainted || abNodes[src].kind==motion::MotionNodeKind::Group || abNodes[src].clipsRange.count!=0u;
                }
                const auto p=resolveLocalIdx(abNodes[anc].parentNodeIdx);
                if (p>=nodeCount || p==anc) break;
                anc=p;
            }
            isolatePainted=isolatePainted || paintedRefs.size()>1u;
            MotionMaskStrength spatialMask{};
            std::vector<std::pair<std::uint32_t,bool>> isolatedMasks;
            std::uint32_t spatialSource=motion::kMotionInvalidIndex;
            std::uint8_t curGpuClipMask = inheritedClipMask;
            if (nodeHasClipAnc[localIdx] != 0u) {
                for (std::uint32_t anc = localIdx, guard = 0u;
                     anc < nodeCount && guard < 64u;
                     ++guard) {
                    const auto clips = doc->clipRefs.subspan(abNodes[anc].clipsRange.offset, abNodes[anc].clipsRange.count);
                    for (const motion::MotionClipRefDef& cr : clips) {
                        if (cr.enabled == 0u) continue;
                        const std::uint32_t srcLocal = resolveLocalIdx(cr.sourceNodeIdx);
                        if (srcLocal >= nodeCount) continue;
                        if (cr.maskMode!=motion::MotionMaskMode::Geometric &&
                            isolatePainted) {
                            if (nd.kind!=motion::MotionNodeKind::Shape ||
                                (cr.maskMode!=motion::MotionMaskMode::Alpha && cr.maskMode!=motion::MotionMaskMode::Luminance))
                                nodeAlpha=0.0f;
                            const auto key=std::make_pair(srcLocal,cr.maskMode==motion::MotionMaskMode::Luminance);
                            if (std::find(isolatedMasks.begin(),isolatedMasks.end(),key)==isolatedMasks.end()) isolatedMasks.push_back(key);
                            continue;
                        }
                        const auto strength=ResolveMotionMaskStrength(*doc,cr,abNodes[srcLocal],
                            srcLocal<curPoses.size()?&curPoses[srcLocal]:nullptr,nodeAlphaArr[srcLocal]);
                        const bool clipEo=strength.evenOdd;
                        const std::uint64_t cKey=(static_cast<std::uint64_t>(srcLocal)<<17u)
                            | (static_cast<std::uint64_t>(cr.maskMode)<<1u) | (clipEo?1u:0u);
                        bool dup = false;
                        for (const GpuClipReq& ex : desiredGpuClips) {
                            if (ex.clipKey == cKey) { dup = true; break; }
                        }
                        if (!dup) {
                            desiredGpuClips.push_back(GpuClipReq{cKey, srcLocal, clipEo});
                            nodeAlpha*=strength.opacity;
                            if (strength.gradient) {
                                if (spatialMask.gradient || nd.kind!=motion::MotionNodeKind::Shape) nodeAlpha=0.0f;
                                spatialMask=strength;
                                spatialSource=srcLocal;
                            }
                        }
                    }
                    const std::uint32_t pAnc = resolveLocalIdx(abNodes[anc].parentNodeIdx);
                    if (pAnc >= nodeCount || pAnc == anc) break;
                    anc = pAnc;
                }
            }
            if (nodeAlpha<=0.001f || !syncGpuClips(desiredGpuClips,curGpuClipMask)) continue;

            if (!isolatedMasks.empty()) {
                if (!store || spatialMask.gradient || isolatedMasks.size()>4u) continue;
                const auto append=[&](std::uint32_t index,float alpha,std::vector<MotionIsoLayer>& layers) {
                    if (index>=nodeCount || abNodes[index].kind!=motion::MotionNodeKind::Shape) return false;
                    if (nodeVis[index]==0u || alpha<=.001f) return true;
                    std::vector<MotionSubpath> paths;
                    collectShapeSubpaths(index,paths,false);
                    const auto& n=abNodes[index];
                    for (const auto& paint:doc->paints.subspan(n.paintsRange.offset,n.paintsRange.count)) {
                        if (!paint.enabled || paint.style==motion::MotionPaintStyle::None) continue;
                        if (paint.isStroke || paint.blendMode || layers.size()>=16u ||
                            (paint.style!=motion::MotionPaintStyle::Solid && paint.style!=motion::MotionPaintStyle::LinearGradient &&
                             paint.style!=motion::MotionPaintStyle::RadialGradient)) return false;
                        const auto* pose=index<curPoses.size()?&curPoses[index]:nullptr;
                        const auto c=pose && pose->hasFillColorOverride?pose->fillColorOverride:paint.solidArgb;
                        const auto& m=nodeWorld[index];
                        layers.push_back({paths,&paint,m.TransformPoint({paint.gradX0,paint.gradY0}),
                            m.TransformPoint({paint.gradX1,paint.gradY1}),alpha*std::clamp(paint.opacity,0.f,1.f),c});
                    }
                    return true;
                };
                std::vector<MotionIsoLayer> target;
                if (!append(localIdx,1.0f,target) || target.empty()) continue;
                std::vector<MotionIsoScene> sources(isolatedMasks.size());
                std::vector<std::uint32_t> traversal;
                std::uint32_t sourceBudget=64u;
                bool valid=true;
                const auto sourceOpacity=[&](std::uint32_t i){return nodeVis[i]?nodeAlphaArr[i]:0.f;};
                for (std::size_t i=0;i<isolatedMasks.size()&&valid;++i)
                    valid=BuildMotionIsoScene(*doc,abNodes,isolatedMasks[i].first,1.f,resolveLocalIdx,
                        [&](std::uint32_t src,bool isMask,std::vector<MotionSubpath>& paths){collectShapeSubpaths(src,paths,isMask);},
                        nodeWorld,sourceOpacity,append,traversal,sourceBudget,sources[i]);
                if (!valid) continue;
                float x0=0,y0=0,x1=0,y1=0;
                if (!ComputeMotionSubpathsBounds(target[0].paths,x0,y0,x1,y1) || x1<=x0 || y1<=y0) continue;
                const auto alloc=[](float x,float scale){return static_cast<std::uint32_t>(std::clamp(std::ceil(x*scale),1.f,512.f));};
                const auto w=alloc(x1-x0,std::hypot(curArtboardWorld2D.m00,curArtboardWorld2D.m10));
                const auto h=alloc(y1-y0,std::hypot(curArtboardWorld2D.m01,curArtboardWorld2D.m11));
                // Bound synchronous point-in-contour work even for highly detailed
                // vector assets. This path uses one sample per pixel.
                constexpr std::uint64_t maxRasterWork=24u*1024u*1024u;
                const std::uint64_t edgeBudget=maxRasterWork/(static_cast<std::uint64_t>(w)*h);
                std::uint64_t edgeCount=0u;
                const auto addEdges=[&](std::size_t count) {
                    if (count>edgeBudget-edgeCount) return false;
                    edgeCount+=count;
                    return true;
                };
                for (const auto& layer:target) for (const auto& p:layer.paths) if (!addEdges(p.pts.size())) valid=false;
                for (const auto& source:sources) if (!VisitMotionIsoEdges(source,addEdges)) valid=false;
                if (!valid) continue;
                std::vector<std::uint8_t> pixels(4u*w*h,0u);
                const auto channel=[](float x){return static_cast<std::uint8_t>(std::lround(std::clamp(x,0.f,1.f)*255.f));};
                std::uint64_t hash=1469598103934665603ULL;
                for (std::uint32_t y=0;y<h;++y) for (std::uint32_t x=0;x<w;++x) {
                    const Point p{x0+(x+.5f)*(x1-x0)/w,y0+(y+.5f)*(y1-y0)/h};
                    const auto c=MotionIsoSample(*doc,target,p);
                    if (c.a<=.001f) continue;
                    float opacity=nodeAlpha;
                    for (std::size_t i=0;i<sources.size()&&opacity>.001f;++i)
                        opacity*=MotionIsoMask(SampleMotionIsoScene(*doc,sources[i],p),isolatedMasks[i].second);
                    if (opacity<=.001f) continue;
                    const auto idx=4u*(y*w+x);
                    pixels[idx]=channel(c.r/c.a);pixels[idx+1]=channel(c.g/c.a);pixels[idx+2]=channel(c.b/c.a);pixels[idx+3]=channel(c.a*opacity);
                    MotionHashMix64(hash,idx);
                    MotionHashMix64(hash,pixels[idx]|(pixels[idx+1]<<8u)|(pixels[idx+2]<<16u)|(std::uint32_t(pixels[idx+3])<<24u));
                }
                std::uint64_t key=docIdentity^0x4d41534b49534f4cULL;
                MotionHashMix64(key,curAbIdx); MotionHashMix64(key,localIdx); MotionHashMix64(key,w); MotionHashMix64(key,h);
                // Distinct evaluated placements may coexist in one packet.
                MotionHashMix64(key,hash);
                ImageAtlasEntry image{};
                if (!store->Images().TryLookupVisualBrushSlot(key,hash,image) &&
                    !store->Images().RegisterOrUpdateVisualBrushSlot(key,w,h,std::move(pixels),image,hash,true)) continue;
                if (curGpuClipMask) tree.SetActiveStencilState(StencilBatchMode::TestClipOnly,curGpuClipMask);
                const auto first=static_cast<std::uint32_t>(tree.NodeCount());
                (void)tree.AllocateTexturedNode(x0,y0,x1-x0,y1-y0,image.u0,image.v0,image.u1,image.v1,tintMod,1.f,&node,image.textureId);
                const auto last=static_cast<std::uint32_t>(tree.NodeCount());
                if (last>first) {ApplyNodeTransform(tree,first,last,curArtboardWorld2D,world3D,has3D,blend);emitted+=last-first;}
                tree.SetActiveStencilState(StencilBatchMode::None,0u);
                continue;
            }
            if (nd.kind == motion::MotionNodeKind::NestedArtboard &&
                nd.targetArtboardIdx < doc->artboards.size() &&
                nd.targetArtboardIdx != curAbIdx &&
                depth + 1 < kMaxMotionDepth) {
                const motion::MotionArtboardDef& subAb = doc->artboards[nd.targetArtboardIdx];
                const Matrix2D originOffset{
                    1.0f, 0.0f, 0.0f, 1.0f,
                    -subAb.originX * subAb.width,
                    -subAb.originY * subAb.height};
                const Matrix2D subWorld2D = Matrix2D::Multiply(shapeWorld2D, originOffset);

                if (currentRuntime) {
                    const auto live = currentRuntime->GetNestedArtboardInstance(currentInstance, localIdx);
                    if (live.runtime) {
                        auto& nestedMats = sMotionWorldStack[depth + 1];
                        live.runtime->ComputeArtboardNodeWorldMatrices(live.handle, nestedMats);
                        emitted += selfEmit(nd.targetArtboardIdx, subWorld2D, nodeAlpha, depth + 1,
                            live.runtime->GetEvaluatedNodes(live.handle), &nestedMats, live.runtime, live.handle, curGpuClipMask, selfEmit);
                        continue;
                    }
                }
                const float localElapsed = currentRuntime ? currentRuntime->GetElapsedTimeSec(currentInstance) : elapsedTimeSec;
                // Check for NestedArtboard animation driver child (1=SM, 2=SimpleClip, 3=RemapClip)
                std::uint8_t driverKind = 0u;
                std::uint32_t driverAnimId = 0u;
                float driverTimeOrNorm = localElapsed;
                float driverSpeed = 1.0f;
                bool driverPlaying = true;
                const auto nestedChildren = doc->u32Indices.subspan(nd.childrenRange.offset, nd.childrenRange.count);
                for (std::uint32_t rawChild : nestedChildren) {
                    const std::uint32_t chLocal = resolveLocalIdx(rawChild);
                    if (chLocal >= nodeCount) continue;
                    const motion::MotionNodeDef& chNd = abNodes[chLocal];
                    if (chNd.blendMode >= 1u && chNd.blendMode <= 4u) {
                        driverKind = chNd.blendMode;
                        driverAnimId = chNd.targetArtboardIdx;
                        if (driverKind == 3u) {
                            driverTimeOrNorm = (chLocal < curPoses.size() && curPoses[chLocal].hasCustomScalar0Override)
                                ? curPoses[chLocal].customScalar0
                                : chNd.x;
                        } else {
                            driverTimeOrNorm = localElapsed;
                            driverSpeed = (std::fabs(chNd.x) > 1e-4f) ? chNd.x : 1.0f;
                            driverPlaying = (chLocal < curPoses.size() && curPoses[chLocal].hasCustomScalar1Override)
                                ? (curPoses[chLocal].customScalar1 >= 0.5f)
                                : (chNd.opacity >= 0.5f);
                        }
                        break;
                    }
                }

                if (driverKind == 4u) {
                    if (subAb.defaultStateMachineIdx >= subAb.stateMachinesRange.offset &&
                        subAb.defaultStateMachineIdx - subAb.stateMachinesRange.offset < subAb.stateMachinesRange.count) {
                        driverKind = 1u;
                        driverAnimId = subAb.defaultStateMachineIdx - subAb.stateMachinesRange.offset;
                    } else if (subAb.defaultClipIdx >= subAb.clipsRange.offset &&
                        subAb.defaultClipIdx - subAb.clipsRange.offset < subAb.clipsRange.count) {
                        driverKind = 2u;
                        driverAnimId = subAb.defaultClipIdx - subAb.clipsRange.offset;
                    } else {
                        driverKind = 0u;
                    }
                }

                if (driverKind != 0u) {
                    auto& nestedPoses = sNestedPoseStack[depth + 1];
                    auto& nestedMats = sMotionWorldStack[depth + 1];
                    motion::UnifiedMotionRuntime::EvaluateNestedArtboardPose(
                        *doc, nd.targetArtboardIdx, driverKind, driverAnimId,
                        driverTimeOrNorm, driverSpeed, driverPlaying,
                        nestedPoses, nestedMats);
                    const motion::ConstSpan<motion::MotionEvaluatedNodePose> nestedPoseSpan = nestedPoses.empty()
                        ? motion::ConstSpan<motion::MotionEvaluatedNodePose>{}
                        : motion::ConstSpan<motion::MotionEvaluatedNodePose>{nestedPoses.data(), nestedPoses.size()};
                    emitted += selfEmit(nd.targetArtboardIdx, subWorld2D, nodeAlpha, depth + 1, nestedPoseSpan, &nestedMats, nullptr, {}, curGpuClipMask, selfEmit);
                } else {
                    emitted += selfEmit(nd.targetArtboardIdx, subWorld2D, nodeAlpha, depth + 1, {}, nullptr, nullptr, {}, curGpuClipMask, selfEmit);
                }
                continue;
            }

            if (nd.kind == motion::MotionNodeKind::Shape) {
                // Text is shaped natively; the owner provides placement, animation and clip ancestry.
                const auto textRows=textOwners.Find(curAb.nodesRange.offset+localIdx);
                if (!spatialMask.gradient && textRows.begin()!=textRows.end()) {
                    const auto& run=**textRows.begin();
                    auto& fonts=(store ? *store : UIResourceStore::Default()).Fonts();
                    auto shaped=motion::ShapeMotionText(fonts,*doc,textRows);
                    if (!shaped.layout.glyphs.empty()) {
                    const auto argb=hasPose && curPoses[localIdx].hasFillColorOverride ? curPoses[localIdx].fillColorOverride : run.argb;
                    const float textOpacity=std::clamp(nodeAlpha*tintMod.a,0.0f,1.0f);
                    Color color=UnpackArgb32(argb);
                    color.r*=tintMod.r; color.g*=tintMod.g; color.b*=tintMod.b;
                    const bool overrideColor=hasPose && curPoses[localIdx].hasFillColorOverride;
                    for (auto& glyph:shaped.layout.glyphs) {
                        if (!glyph.hasCustomRgba || overrideColor) continue;
                        auto fg=UnpackArgb32(motion::MotionTextPackedColor(glyph.customRgba));
                        fg.r*=tintMod.r; fg.g*=tintMod.g; fg.b*=tintMod.b;
                        glyph.customRgba=PackColorToRgba32(fg);
                    }
                    PagedRenderTraversalState state{};
                    state.clipRect=tree.ActiveClipRect();
                    state.clipActive=tree.ActiveClipEnabled();
                    state.inheritedOpacity=textOpacity;
                    state.m00=shapeWorld2D.m00; state.m01=shapeWorld2D.m01;
                    state.m10=shapeWorld2D.m10; state.m11=shapeWorld2D.m11;
                    state.tx=shapeWorld2D.tx; state.ty=shapeWorld2D.ty;
                    state.hasPerspective3D=has3D;
                    state.world3D=world3D;
                    state.blendMode=blend;
                    if (useGpuStencil && curGpuClipMask!=0u)
                        tree.SetActiveStencilState(StencilBatchMode::TestClipOnly,curGpuClipMask);
                    if (const auto* path=motion::FindMotionTextPath(*doc,curAb.nodesRange.offset+localIdx)) {
                        std::vector<motion::MotionMat2D> pathWorld;
                        pathWorld.reserve(nodeWorld.size());
                        for (const auto& m:nodeWorld) pathWorld.push_back({m.m00,m.m01,m.m10,m.m11,m.tx,m.ty});
                        std::vector<std::array<float,2>> guide;
                        if (motion::SampleMotionTextPath(*doc,curAbIdx,curPoses,{pathWorld.data(),pathWorld.size()},*path,guide)) {
                            for (const auto& p:motion::PlaceMotionPathGlyphs(shaped.layout,guide,*path,run.anchor)) {
                                TextLayoutResult one;
                                auto glyph=shaped.layout.glyphs[p.index];
                                glyph.x0-=p.pivot; glyph.x1-=p.pivot; glyph.penX-=p.pivot;
                                glyph.y0-=p.basis; glyph.y1-=p.basis; glyph.baselineY-=p.basis;
                                one.totalWidth=std::max(1.0f,glyph.x1-glyph.x0);
                                one.totalHeight=std::max(1.0f,glyph.y1-glyph.y0);
                                one.glyphs.push_back(glyph);
                                const auto transform=Matrix2D::Multiply(shapeWorld2D,Matrix2D{p.c,-p.s,p.s,p.c,p.x,p.y});
                                auto gs=state;
                                gs.m00=transform.m00; gs.m01=transform.m01;
                                gs.m10=transform.m10; gs.m11=transform.m11;
                                gs.tx=transform.tx; gs.ty=transform.ty;
                                emitted+=tree.EmitPreparedTextLayoutNodes(0.0f,0.0f,run.fontSize,std::move(one),color,textOpacity,
                                    gs,&node,TextAlignment::Left,0.0f,nullptr,nullptr,0.0f,overrideColor,false);
                            }
                        }
                    } else {
                        emitted+=tree.EmitPreparedTextLayoutNodes(shaped.x,shaped.y,run.fontSize,std::move(shaped.layout),color,textOpacity,
                            state,&node,TextAlignment::Left,0.0f,nullptr,nullptr,0.0f,overrideColor,false);
                    }
                    if (useGpuStencil && curGpuClipMask!=0u)
                        tree.SetActiveStencilState(StencilBatchMode::None,0u);
                    }
                }
                const auto paints = doc->paints.subspan(nd.paintsRange.offset, nd.paintsRange.count);
                if (paints.empty()) continue;

                collectShapeSubpaths(localIdx, sShapeSubpaths, false);
                if (sShapeSubpaths.empty()) continue;

                const Matrix2D& sm = nodeWorld[localIdx];
                const float shapeScale = 0.5f * (std::hypot(sm.m00, sm.m10) + std::hypot(sm.m01, sm.m11));

                for (std::size_t paintIdx = 0u; paintIdx < paints.size(); ++paintIdx) {
                    const motion::MotionPaintDef& paint = paints[paintIdx];
                    if (paint.enabled == 0u || paint.style == motion::MotionPaintStyle::None) continue;

                    const bool hasPaintObjPose = (paint.sourceObjectId < curPoses.size());
                    const float effOp = std::clamp(paint.opacity * nodeAlpha, 0.0f, 1.0f);
                    if (effOp <= 0.001f) continue;

                    const bool isGrad = (paint.style == motion::MotionPaintStyle::LinearGradient ||
                                         paint.style == motion::MotionPaintStyle::RadialGradient);
                    std::uint32_t baseArgb = paint.solidArgb;
                    if (paint.isStroke == 0u && hasPose && curPoses[localIdx].hasFillColorOverride) {
                        baseArgb = curPoses[localIdx].fillColorOverride;
                    } else if (paint.isStroke != 0u && hasPose && curPoses[localIdx].hasStrokeColorOverride) {
                        baseArgb = curPoses[localIdx].strokeColorOverride;
                    } else if (isGrad && paint.stopsRange.count > 0u && paint.stopsRange.offset < doc->paintStops.size()) {
                        baseArgb = doc->paintStops[paint.stopsRange.offset].argb;
                    }

                    Color finalColor = UnpackArgb32(baseArgb, effOp);
                    finalColor.r *= tintMod.r;
                    finalColor.g *= tintMod.g;
                    finalColor.b *= tintMod.b;
                    finalColor.a = std::clamp(finalColor.a * tintMod.a, 0.0f, 1.0f);
                    if (!isGrad && finalColor.a <= 0.001f) continue;

                    const BlendingMode paintBlend = resolveMotionBlend(paint.blendMode, nd.blendMode);
                    const bool isStroke = paint.isStroke != 0u;
                    bool useEvenOdd = (paint.evenOdd != 0u);
                    // Paint-only AA: preserve hit tests, clipping, blend order and group state.
                    // Leave the world renderer and painted/gradient masks on their existing path.
                    const bool aa = !vectorOnly && !has3D && useGpuStencil && store && !spatialMask.gradient;
                    const bool thinAa = aa && paint.style == motion::MotionPaintStyle::Solid;
                    const auto emitCoverage = [&](const Rect& q, const RasterizedPathMaskEntry& image,
                                                  const Color& color, std::uint32_t gradient) {
                        if (curGpuClipMask) tree.SetActiveStencilState(StencilBatchMode::TestClipOnly,curGpuClipMask);
                        const auto first=static_cast<std::uint32_t>(tree.NodeCount());
                        const auto id=tree.AllocateTexturedNode(q.x,q.y,q.width,q.height,
                            image.u0,image.v0,image.u1,image.v1,color,1.f,&node,image.textureId);
                        AttachNodeGradientBrush(tree,id,static_cast<std::int32_t>(gradient));
                        const auto last=static_cast<std::uint32_t>(tree.NodeCount());
                        ApplyNodeTransform(tree,first,last,curArtboardWorld2D,world3D,has3D,paintBlend);
                        emitted+=last-first;
                        tree.SetActiveStencilState(StencilBatchMode::None,0u);
                        return last>first;
                    };
                    const auto emitSolidCoverage = [&](const std::vector<Point>& triangles, const Rect& bounds) {
                        Rect q{};
                        RasterizedPathMaskEntry image{};
                        return BuildMotionStrokeCoverage(triangles,bounds,curArtboardWorld2D,*store,q,image) &&
                            emitCoverage(q,image,finalColor,0u);
                    };

                    // Subpixel graduations and glints often use filled rectangular paths.
                    if (thinAa && !isStroke && nd.childrenRange.count==0u && nd.pathsRange.count==1u) {
                        const auto& path=doc->paths[nd.pathsRange.offset];
                        const auto* pose=hasPose ? &curPoses[localIdx] : nullptr;
                        const float w=pose && pose->hasWidthOverride ? pose->width : path.width;
                        const float h=pose && pose->hasHeightOverride ? pose->height : path.height;
                        const auto m=Matrix2D::Multiply(curArtboardWorld2D,sm);
                        const float px=std::min(w*std::hypot(m.m00,m.m10),h*std::hypot(m.m01,m.m11));
                        if (path.kind==motion::MotionPathKind::Rectangle && px>0.f && px<=3.5f &&
                            path.radiusTL==0.f && path.radiusTR==0.f && path.radiusBR==0.f && path.radiusBL==0.f) {
                            const float left=-path.originX*w, top=-path.originY*h;
                            const Point a=sm.TransformPoint({left,top}), b=sm.TransformPoint({left+w,top});
                            const Point c=sm.TransformPoint({left+w,top+h}), d=sm.TransformPoint({left,top+h});
                            const float x0=std::min({a.x,b.x,c.x,d.x}), y0=std::min({a.y,b.y,c.y,d.y});
                            const float x1=std::max({a.x,b.x,c.x,d.x}), y1=std::max({a.y,b.y,c.y,d.y});
                            sTris={a,b,c,a,c,d};
                            if (emitSolidCoverage(sTris,{x0,y0,x1-x0,y1-y0})) continue;
                            sTris.clear();
                        }
                    }

                    if (isStroke) {
                        float strokeW = paint.strokeThickness;
                        if (hasPaintObjPose && curPoses[paint.sourceObjectId].hasStrokeWidthOverride) {
                            strokeW = curPoses[paint.sourceObjectId].strokeWidthOverride;
                        } else if (hasPose && curPoses[localIdx].hasStrokeWidthOverride) {
                            strokeW = curPoses[localIdx].strokeWidthOverride;
                        }
                        if (strokeW <= 1e-4f) continue;

                        const auto& strokeSrc = ResolveMotionStrokeTrim(sShapeSubpaths, *doc, paint, curPoses,
                            sTrimmedSubpaths, sNextTrimmedSubpaths);
                        if (strokeSrc.empty()) continue;
                        const float effStrokeW = (paint.transformAffectsStroke != 0u)
                            ? (strokeW * std::max(1e-4f, shapeScale))
                            : strokeW;

                        const float strokePixelScale = std::max(
                            std::hypot(curArtboardWorld2D.m00, curArtboardWorld2D.m10),
                            std::hypot(curArtboardWorld2D.m01, curArtboardWorld2D.m11));
                        BuildMotionStrokeTriangles(strokeSrc, 0.5f * effStrokeW,
                            paint.strokeCap, paint.strokeJoin, strokePixelScale, sTris);
                        if (sTris.empty()) continue;
                        useEvenOdd = false;

                        if (thinAa) {
                            float x0=0.f,y0=0.f,x1=0.f,y1=0.f;
                            if (ComputeMotionStrokeBounds(sTris,x0,y0,x1,y1) &&
                                emitSolidCoverage(sTris,{x0,y0,x1-x0,y1-y0})) continue;
                        }

                        if (!useGpuStencil) {
                            // Same connected geometry on stencil-less devices. The indexed
                            // fallback bakes world positions, preserving the established ABI.
                            const std::uint32_t color = PackColorToRgba32(finalColor);
                            constexpr std::size_t kMaxMeshVertices = 65535u; // multiple of 3
                            for (std::size_t first = 0; first < sTris.size(); first += kMaxMeshVertices) {
                                const std::size_t count = std::min(sTris.size() - first, kMaxMeshVertices);
                                sMeshVerts.clear();
                                sMeshIdx.clear();
                                sMeshVerts.reserve(count);
                                sMeshIdx.reserve(count);
                                for (std::size_t i = 0; i < count; ++i) {
                                    const Point p = curArtboardWorld2D.TransformPoint(sTris[first + i]);
                                    AeroVertex v{};
                                    v.x = p.x;
                                    v.y = p.y;
                                    v.rgba = color;
                                    v.primType = static_cast<std::uint16_t>(AeroPrimType::DynamicMesh);
                                    sMeshVerts.push_back(v);
                                    sMeshIdx.push_back(static_cast<std::uint16_t>(i));
                                }
                                VectorEmitter::EmitIndexedDynamicMesh(
                                    tree, sMeshVerts.data(), sMeshVerts.size(), sMeshIdx.data(), sMeshIdx.size(), 0u, paintBlend);
                                ++emitted;
                            }
                            continue;
                        }
                    }

                    float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
                    if (!(isStroke
                        ? ComputeMotionStrokeBounds(sTris, minX, minY, maxX, maxY)
                        : ComputeMotionSubpathsBounds(sShapeSubpaths, minX, minY, maxX, maxY))) continue;

                    if (aa && !isStroke && (paint.style == motion::MotionPaintStyle::Solid ||
                        (isGrad && depth==0))) {
                        Rect q{};
                        RasterizedPathMaskEntry image{};
                        if (BuildMotionFillCoverage(sShapeSubpaths,{minX,minY,maxX-minX,maxY-minY},
                                curArtboardWorld2D,useEvenOdd,*store,q,image)) {
                            auto color=finalColor;
                            std::uint32_t gradient=0u;
                            if (isGrad) {
                                const auto stops=doc->paintStops.subspan(paint.stopsRange.offset,paint.stopsRange.count);
                                std::uint64_t key=docIdentity^0x46494c4c41414752ULL;
                                MotionHashMix64(key,reinterpret_cast<std::uintptr_t>(&node));
                                MotionHashMix64(key,curAbIdx);
                                MotionHashMix64(key,localIdx);
                                MotionHashMix64(key,paintIdx);
                                gradient=ResolveMotionPaintGradientBrush(store,paint,stops,
                                    sm.TransformPoint({paint.gradX0,paint.gradY0}),
                                    sm.TransformPoint({paint.gradX1,paint.gradY1}),q,key);
                                color={tintMod.r,tintMod.g,tintMod.b,std::clamp(tintMod.a*effOp,0.f,1.f)};
                            }
                            if ((!isGrad || gradient) && emitCoverage(q,image,color,gradient)) continue;
                        }
                    }

                    if (useGpuStencil) {
                        if (!isStroke) AppendMotionSubpathsTriangleFan(sShapeSubpaths, sTris);
                        if (sTris.size() < 3u) continue;

                        const Rect coverQuad{minX - 2.0f, minY - 2.0f, (maxX - minX) + 4.0f, (maxY - minY) + 4.0f};
                        std::uint32_t gradId = 0u;
                        Color coverColor = finalColor;
                        if (spatialMask.gradient) {
                            if (isGrad || !store) continue;
                            const auto& mp=*spatialMask.gradient;
                            const auto stops=doc->paintStops.subspan(mp.stopsRange.offset,mp.stopsRange.count);
                            std::vector<motion::MotionPaintStopDef> alphaStops(stops.begin(),stops.end());
                            float peak=0.0f;
                            for (auto& stop:alphaStops) {
                                const auto alpha=MotionMaskGradientStopAlpha(spatialMask,stop.argb);
                                peak=std::max(peak,alpha);
                                stop.argb=(static_cast<std::uint32_t>(std::lround(alpha*255.0f))<<24u)|0x00ffffffu;
                            }
                            if (peak<=.001f) continue;
                            const auto& m=nodeWorld[spatialSource];
                            const Point start=m.TransformPoint({mp.gradX0,mp.gradY0});
                            const Point end=m.TransformPoint({mp.gradX1,mp.gradY1});
                            std::uint64_t gKey=docIdentity^0x4d41534b47524144ULL;
                            MotionHashMix64(gKey,reinterpret_cast<std::uintptr_t>(&node));
                            MotionHashMix64(gKey,static_cast<std::uint64_t>(depth));
                            MotionHashMix64(gKey,reinterpret_cast<std::uintptr_t>(currentRuntime));
                            MotionHashMix64(gKey,static_cast<std::uint64_t>(currentInstance.index));
                            MotionHashMix64(gKey,curAbIdx);
                            MotionHashMix64(gKey,localIdx);
                            MotionHashMix64(gKey,spatialSource);
                            MotionHashMix64(gKey,paintIdx);
                            gradId=ResolveMotionPaintGradientBrush(store,mp,{alphaStops.data(),alphaStops.size()},
                                start,end,coverQuad,gKey);
                            if (gradId==0u) continue;
                        } else if (isGrad) {
                            const auto stops = doc->paintStops.subspan(paint.stopsRange.offset, paint.stopsRange.count);
                            const Point gStart = sm.TransformPoint(Point{paint.gradX0, paint.gradY0});
                            const Point gEnd = sm.TransformPoint(Point{paint.gradX1, paint.gradY1});
                            std::uint64_t gKey = docIdentity ^ 0x53485047524144ULL;
                            MotionHashMix64(gKey, (static_cast<std::uint64_t>(curAbIdx) << 24u) |
                                                  (static_cast<std::uint64_t>(localIdx) << 6u) | paintIdx);
                            gradId = ResolveMotionPaintGradientBrush(store, paint, stops, gStart, gEnd, coverQuad, gKey);
                            if (gradId > 0u) {
                                coverColor = Color{tintMod.r, tintMod.g, tintMod.b, std::clamp(tintMod.a * effOp, 0.0f, 1.0f)};
                            }
                        }

                        tree.SetActiveStencilState(
                            useEvenOdd ? StencilBatchMode::FillEvenOdd : StencilBatchMode::FillNonZero,
                            curGpuClipMask);
                        emitted += tree.AllocateStencilTriangleListNodes(
                            sTris.data(), sTris.size(), curArtboardWorld2D, world3D, has3D, &node);
                        emitStencilQuad(StencilBatchMode::CoverAndZeroWinding, 0u, coverQuad, coverColor, gradId, paintBlend, true);
                        tree.SetActiveStencilState(StencilBatchMode::None, 0u);
                    } else {
                        const std::uint32_t packedColor = PackColorToRgba32(finalColor);
                        sMeshVerts.clear();
                        sMeshIdx.clear();
                        thread_local std::vector<Point> sCleanPoly;
                        for (const MotionSubpath& sp : sShapeSubpaths) {
                            if (sp.pts.size() < 3u) continue;
                            const auto base = static_cast<std::uint16_t>(sMeshVerts.size());
                            const std::size_t idxBefore = sMeshIdx.size();
                            TriangulateSimplePolygonEarcut(sp.pts, sCleanPoly, base, sMeshIdx);
                            if (sMeshIdx.size() == idxBefore || sCleanPoly.empty()) continue;
                            if (sMeshVerts.size() + sCleanPoly.size() > 65535u) {
                                sMeshIdx.resize(idxBefore);
                                break;
                            }
                            for (const Point& pt : sCleanPoly) {
                                const Point wp = curArtboardWorld2D.TransformPoint(pt);
                                AeroVertex v{};
                                v.x = wp.x; v.y = wp.y;
                                v.rgba = packedColor;
                                v.primType = static_cast<std::uint16_t>(AeroPrimType::DynamicMesh);
                                sMeshVerts.push_back(v);
                            }
                        }
                        if (!sMeshIdx.empty()) {
                            VectorEmitter::EmitIndexedDynamicMesh(
                                tree, sMeshVerts.data(), sMeshVerts.size(), sMeshIdx.data(), sMeshIdx.size(), 0u, paintBlend);
                            emitted += 1u;
                        }
                    }
                }
            } else if (!vectorOnly && nd.kind == motion::MotionNodeKind::ImageMesh && !doc->meshes.empty()) {
                const std::uint32_t packedColor = PackColorToRgba32(Color{tintMod.r, tintMod.g, tintMod.b, tintMod.a * nodeAlpha});
                for (const motion::MotionMeshDef& mdef : doc->meshes) {
                    if (mdef.ownerNodeIdx != (abNodeOff + localIdx) &&
                        (multiArtboard || mdef.ownerNodeIdx != localIdx)) {
                        continue;
                    }
                    const auto mVerts = doc->meshVertices.subspan(mdef.verticesRange.offset, mdef.verticesRange.count);
                    const auto mIdx = doc->meshIndices.subspan(mdef.indicesRange.offset, mdef.indicesRange.count);
                    if (mVerts.empty() || mIdx.size() < 3u) continue;
                    const std::string_view uri = doc->ResolveString(mdef.imageAssetUri);
                    const ImageAtlasEntry* entry = store && !uri.empty() ? store->Images().LoadOrGet(uri) : nullptr;
                    if (!uri.empty() && !entry) continue;
                    const std::uint32_t imgTexId = entry ? entry->textureId : 0u;
                    buildSkinPalette(mdef.skinBonesRange, nodeWorld[localIdx], true);
                    sMeshVerts.clear();
                    sMeshVerts.reserve(mVerts.size());
                    for (const motion::MotionMeshVertexDef& mv : mVerts) {
                        Point wp{};
                        if (!sSkinPalette.empty()) {
                            float sx = 0.0f, sy = 0.0f, wSum = 0.0f;
                            for (int k = 0; k < 4; ++k) {
                                const std::uint8_t w8 = mv.boneWeight[k];
                                if (w8 == 0u) continue;
                                const std::uint16_t bi = mv.boneIdx[k];
                                if (bi >= sSkinPalette.size()) continue;
                                const float w = static_cast<float>(w8) * (1.0f / 255.0f);
                                const Point tp = sSkinPalette[bi].TransformPoint(Point{mv.x, mv.y});
                                sx += w * tp.x;
                                sy += w * tp.y;
                                wSum += w;
                            }
                            if (wSum > 1e-5f) {
                                const float invW = 1.0f / wSum;
                                wp = Point{sx * invW, sy * invW};
                            } else {
                                wp = shapeWorld2D.TransformPoint(Point{mv.x, mv.y});
                            }
                        } else {
                            wp = shapeWorld2D.TransformPoint(Point{mv.x, mv.y});
                        }
                        AeroVertex v{};
                        v.x = wp.x;
                        v.y = wp.y;
                        // Source vertices carry image-local UVs, while a packed entry
                        // occupies only a subrect of its page (including slot zero).
                        const float u = std::isfinite(mv.u) ? std::clamp(mv.u, 0.0f, 1.0f) : 0.0f;
                        const float vCoord = std::isfinite(mv.v) ? std::clamp(mv.v, 0.0f, 1.0f) : 0.0f;
                        v.u = entry ? entry->u0 + u * (entry->u1 - entry->u0) : 0.0f;
                        v.v = entry ? entry->v0 + vCoord * (entry->v1 - entry->v0) : 0.0f;
                        v.rgba = packedColor;
                        v.primType = static_cast<std::uint16_t>(AeroPrimType::DynamicMesh);
                        v.flags = entry && imgTexId == 0u ? AeroVertexFlag_SamplesSharedImageAtlas : AeroVertexFlag_None;
                        sMeshVerts.push_back(v);
                    }
                    if (curGpuClipMask != 0u)
                        tree.SetActiveStencilState(StencilBatchMode::TestClipOnly, curGpuClipMask);
                    const BlendingMode meshBlend = resolveMotionBlend(0u, nd.blendMode);
                    VectorEmitter::EmitIndexedDynamicMesh(
                        tree, sMeshVerts.data(), sMeshVerts.size(), mIdx.data(), mIdx.size(), imgTexId, meshBlend);
                    if (curGpuClipMask != 0u)
                        tree.SetActiveStencilState(StencilBatchMode::None, 0u);
                    emitted += 1u;
                }
            }
        }

        clearAllGpuClips();
        return emitted;
    };

    const std::size_t emitted = emitArtboard(abIdx, artboardWorld2D, 1.0f, 0, instancePoses, worldMats, runtime, instance, 0u, emitArtboard);

    tree.SetActiveStencilState(prevStencilMode, prevStencilClipMask);
    tree.SetActiveClipState(prevClipEnabled, prevClipRect);
    return emitted;
}

} // namespace aero::motion
