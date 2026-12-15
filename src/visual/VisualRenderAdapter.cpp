#include "MotionArtboardPlacement.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"
#include "aero/motion/MotionTextLayout.hpp"
#include "aero/visual/MotionVectorHitTest.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

#include "aero/asset/GradientBrush.hpp"
#include "aero/asset/MtsdfPathBaker.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/VectorEmitter.hpp"
#include "aero/render/ZeroCopyGpuStream.hpp"
#include "aero/visual/UnifiedMotionRuntime.hpp"

namespace aero {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kDegToRad = kPi / 180.0f;

[[nodiscard]] Color UnpackRgba32(std::uint32_t rgba, float opacityMultiplier = 1.0f) noexcept {
    const float r = static_cast<float>(rgba & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f;
    const float a = (static_cast<float>((rgba >> 24u) & 0xFFu) / 255.0f) * opacityMultiplier;
    return Color{r, g, b, std::clamp(a, 0.0f, 1.0f)};
}

[[nodiscard]] bool HasAlpha(std::uint32_t rgba) noexcept {
    return (rgba >> 24u) > 0u;
}

[[nodiscard]] bool HasPositiveThickness(const Thickness& t) noexcept {
    return (t.left > 0.0f) || (t.top > 0.0f) || (t.right > 0.0f) || (t.bottom > 0.0f);
}

[[nodiscard]] Rect IntersectRects(const Rect& a, const Rect& b) noexcept {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.width, b.x + b.width);
    const float y1 = std::min(a.y + a.height, b.y + b.height);
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

[[nodiscard]] Rect ComputeStretchedBox(
    const Rect& targetBox,
    float contentW,
    float contentH,
    Stretch stretch) noexcept {
    if (targetBox.width <= 0.0f || targetBox.height <= 0.0f ||
        contentW <= 1e-5f || contentH <= 1e-5f) {
        return targetBox;
    }
    float sx = 1.0f;
    float sy = 1.0f;
    switch (stretch) {
        case Stretch::None:
            sx = 1.0f;
            sy = 1.0f;
            break;
        case Stretch::Fill:
            sx = targetBox.width / contentW;
            sy = targetBox.height / contentH;
            break;
        case Stretch::Uniform: {
            const float u = std::min(targetBox.width / contentW, targetBox.height / contentH);
            sx = u;
            sy = u;
            break;
        }
        case Stretch::UniformToFill: {
            const float u = std::max(targetBox.width / contentW, targetBox.height / contentH);
            sx = u;
            sy = u;
            break;
        }
    }
    const float w = contentW * sx;
    const float h = contentH * sy;
    return Rect{
        targetBox.x + (targetBox.width - w) * 0.5f,
        targetBox.y + (targetBox.height - h) * 0.5f,
        w,
        h};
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

[[nodiscard]] std::size_t ParseCsvFloatsFixed(
    std::string_view raw,
    float* out,
    std::size_t maxCount) noexcept {
    std::size_t count = 0u;
    const char* p = raw.data();
    const char* end = raw.data() + raw.size();
    while (p < end && count < maxCount) {
        while (p < end && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',' || *p == ';')) {
            ++p;
        }
        if (p >= end) {
            break;
        }
        char* next = nullptr;
        const float val = std::strtof(p, &next);
        if (next == p) {
            ++p;
            continue;
        }
        out[count++] = val;
        p = next;
    }
    return count;
}

[[nodiscard]] std::vector<Point> TrimPolylineRange(
    const std::vector<Point>& pts,
    float trimStart01,
    float trimEnd01) {
    std::vector<Point> out;
    if (pts.size() < 2u) {
        return out;
    }
    const float s0 = std::clamp(trimStart01, 0.0f, 1.0f);
    const float s1 = std::clamp(trimEnd01, 0.0f, 1.0f);
    if (s1 <= s0) {
        return out;
    }
    if (s0 <= 1e-5f && s1 >= 1.0f - 1e-5f) {
        return pts;
    }

    std::vector<float> cumLen(pts.size(), 0.0f);
    float totalLen = 0.0f;
    for (std::size_t i = 1u; i < pts.size(); ++i) {
        totalLen += std::hypot(pts[i].x - pts[i - 1u].x, pts[i].y - pts[i - 1u].y);
        cumLen[i] = totalLen;
    }
    if (totalLen <= 1e-5f) {
        return out;
    }
    const float targetStart = s0 * totalLen;
    const float targetEnd = s1 * totalLen;

    bool started = false;
    for (std::size_t i = 1u; i < pts.size(); ++i) {
        const float d0 = cumLen[i - 1u];
        const float d1 = cumLen[i];
        const float segLen = d1 - d0;
        if (segLen <= 1e-6f || d1 < targetStart || d0 > targetEnd) {
            continue;
        }
        const float t0 = std::clamp((targetStart - d0) / segLen, 0.0f, 1.0f);
        const float t1 = std::clamp((targetEnd - d0) / segLen, 0.0f, 1.0f);
        if (t1 <= t0) {
            continue;
        }
        const Point a{
            pts[i - 1u].x + (pts[i].x - pts[i - 1u].x) * t0,
            pts[i - 1u].y + (pts[i].y - pts[i - 1u].y) * t0};
        const Point b{
            pts[i - 1u].x + (pts[i].x - pts[i - 1u].x) * t1,
            pts[i - 1u].y + (pts[i].y - pts[i - 1u].y) * t1};
        if (!started) {
            out.push_back(a);
            started = true;
        }
        out.push_back(b);
    }
    return out;
}

class ScopedBlendMode final {
public:
    ScopedBlendMode(BlendingMode& slot, BlendingMode next) noexcept
        : slot_(slot), prev_(slot) {
        slot_ = next;
    }

    ~ScopedBlendMode() noexcept {
        slot_ = prev_;
    }

    ScopedBlendMode(const ScopedBlendMode&) = delete;
    ScopedBlendMode& operator=(const ScopedBlendMode&) = delete;

private:
    BlendingMode& slot_;
    BlendingMode prev_;
};

[[nodiscard]] const TextLayoutResult* ResolveCachedTextLayout(
    const VisualNode& node,
    const Rect& textRect,
    PagedRenderTree& tree,
    TextLayoutResult& outUncached) {
    const VisualTextData& txt = node.Text();
    UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
    const float maxW = (txt.wrap == TextWrapping::NoWrap && txt.trim == TextTrimming::None)
        ? 1000000.0f
        : std::max(1.0f, textRect.width);
    const float maxH = (txt.trim == TextTrimming::None)
        ? 1000000.0f
        : std::max(1.0f, textRect.height);
    return VisualWorld::ResolveOrComputeNodeTextLayout(node, maxW, maxH, store, &outUncached);
}

[[nodiscard]] bool CanSkipLeafTextClip(
    const VisualNode& node,
    const Rect& rect,
    const Matrix2D& world2D,
    bool has3D,
    PagedRenderTree& tree) {
    if (node.kind != VisualKind::Text || !node.children.empty() ||
        node.layout.layoutMode == LayoutMode::ScrollViewport) {
        return false;
    }
    if (has3D ||
        std::fabs(world2D.m01) > 1e-4f ||
        std::fabs(world2D.m10) > 1e-4f ||
        world2D.m00 < 0.0f ||
        world2D.m11 < 0.0f) {
        return false;
    }
    if (rect.width <= 0.0f || rect.height <= 0.0f) {
        return false;
    }
    if (node.box.isBoxShadow ||
        node.Effect().kind != UIEffectKind::None ||
        node.OpacityMask().enabled) {
        return false;
    }
    const VisualTextData& txt = node.Text();
    if (txt.showCaret || txt.selLenCp > 0 || txt.decorations != 0) {
        return false;
    }
    if (txt.text.empty() && txt.richSpans.empty()) {
        return true;
    }
    if (txt.align == TextAlignment::Justify) {
        return false;
    }

    const Thickness effPad = node.EffectivePadding();
    const float padL = std::max(0.0f, effPad.left);
    const float padT = std::max(0.0f, effPad.top);
    const float padR = std::max(0.0f, effPad.right);
    const float padB = std::max(0.0f, effPad.bottom);
    const Rect textRect{
        rect.x + padL,
        rect.y + padT,
        std::max(0.0f, rect.width - padL - padR),
        std::max(0.0f, rect.height - padT - padB)};
    if (textRect.width <= 0.0f || textRect.height <= 0.0f) {
        return false;
    }

    TextLayoutResult uncached{};
    const TextLayoutResult* measured = ResolveCachedTextLayout(node, textRect, tree, uncached);
    if (!measured) {
        return false;
    }
    if (measured->totalWidth > textRect.width + 0.01f ||
        measured->totalHeight > textRect.height + 0.01f) {
        return false;
    }

    TextAlignment effAlign = txt.align;
    if (measured->baseRtl) {
        if (effAlign == TextAlignment::Left) effAlign = TextAlignment::Right;
        else if (effAlign == TextAlignment::Right) effAlign = TextAlignment::Left;
    }

    const float rectR = rect.x + rect.width;
    const float rectB = rect.y + rect.height;
    for (const PositionedGlyph& pg : measured->glyphs) {
        if (pg.underline || pg.strikethrough) {
            return false;
        }
        if (pg.isWhitespace) {
            continue;
        }
        float alignDx = 0.0f;
        if (pg.lineIndex < measured->lines.size()) {
            const float lw = measured->lines[pg.lineIndex].width;
            if (effAlign == TextAlignment::Center) {
                alignDx = std::max(0.0f, (textRect.width - lw) * 0.5f);
            } else if (effAlign == TextAlignment::Right) {
                alignDx = std::max(0.0f, textRect.width - lw);
            }
        }
        const float italicTopShear = pg.syntheticItalic ? (0.18f * std::max(0.0f, pg.y1 - pg.y0)) : 0.0f;
        const float boldHalf = pg.syntheticBold ? 0.175f : 0.0f;
        const float gx0 = textRect.x + alignDx + pg.x0 - boldHalf;
        const float gx1 = textRect.x + alignDx + pg.x1 + boldHalf + italicTopShear;
        const float gy0 = textRect.y + pg.y0;
        const float gy1 = textRect.y + pg.y1;
        if (gx0 < rect.x || gx1 > rectR || gy0 < rect.y || gy1 > rectB) {
            return false;
        }
    }
    return true;
}

} // namespace

void VisualRenderAdapter::ApplyNodeTransform(
        PagedRenderTree& tree,
        std::uint32_t beginNid,
        std::uint32_t endNid,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) noexcept {
        if (!has3D && world2D.IsIdentity() && blend == BlendingMode::Normal) {
            return;
        }
        for (std::uint32_t nid = beginNid; nid < endNid; ++nid) {
            if (nid >= tree.nodes_.size()) {
                break;
            }
            RenderNodeDescriptor& desc = tree.nodes_[nid];
            // Local 3D plane clipping (e.g. ScrollViewer inside a 3D-rotated panel)
            // Clips quads in the tilted 3D plane BEFORE projection and AA padding, so
            // partially clipped items align flush along the tilted 3D clip edge instead
            // of getting sliced by an axis-aligned 2D screen scissor.
            if (has3D && tree.activeLocal3DClipEnabled_ && desc.width > 0.0f && desc.height > 0.0f) {
                const Matrix2D& clipRef = tree.activeLocal3DClipRefWorld2D_;
                const Rect& clipRect = tree.activeLocal3DClipRect_;
                const float det = clipRef.m00 * clipRef.m11 - clipRef.m01 * clipRef.m10;
                if (std::fabs(det) > 1e-6f) {
                    const float invDet = 1.0f / det;
                    const float i00 =  clipRef.m11 * invDet;
                    const float i01 = -clipRef.m01 * invDet;
                    const float i10 = -clipRef.m10 * invDet;
                    const float i11 =  clipRef.m00 * invDet;
                    const float itx = -(i00 * clipRef.tx + i01 * clipRef.ty);
                    const float ity = -(i10 * clipRef.tx + i11 * clipRef.ty);
                    const float r00 = i00 * world2D.m00 + i01 * world2D.m10;
                    const float r01 = i00 * world2D.m01 + i01 * world2D.m11;
                    const float r10 = i10 * world2D.m00 + i11 * world2D.m10;
                    const float r11 = i10 * world2D.m01 + i11 * world2D.m11;
                    const float rtx = i00 * world2D.tx + i01 * world2D.ty + itx;
                    const float rty = i10 * world2D.tx + i11 * world2D.ty + ity;
                    const bool relAxisAligned =
                        std::fabs(r01) < 1e-4f && std::fabs(r10) < 1e-4f &&
                        r00 > 1e-5f && r11 > 1e-5f;
                    if (relAxisAligned) {
                        const float cMinX = (clipRect.x - rtx) / r00;
                        const float cMaxX = (clipRect.x + clipRect.width - rtx) / r00;
                        const float cMinY = (clipRect.y - rty) / r11;
                        const float cMaxY = (clipRect.y + clipRect.height - rty) / r11;
                        const float oldX0 = desc.x;
                        const float oldY0 = desc.y;
                        const float oldW = desc.width;
                        const float oldH = desc.height;
                        const float newX0 = std::max(oldX0, cMinX);
                        const float newY0 = std::max(oldY0, cMinY);
                        const float newX1 = std::min(oldX0 + oldW, cMaxX);
                        const float newY1 = std::min(oldY0 + oldH, cMaxY);
                        if (newX1 <= newX0 + 1e-4f || newY1 <= newY0 + 1e-4f) {
                            desc.width = 0.0f;
                            desc.height = 0.0f;
                            desc.opacity = 0.0f;
                            desc.hasPerspective3D = has3D;
                            tree.SetNodeWorldMatrix3D(desc, world3D);
                            desc.blendMode = blend;
                            tree.WriteQuadVertices(desc);
                            continue;
                        }
                        const bool clipL = newX0 > oldX0 + 1e-4f;
                        const bool clipT = newY0 > oldY0 + 1e-4f;
                        const bool clipR = newX1 < oldX0 + oldW - 1e-4f;
                        const bool clipB = newY1 < oldY0 + oldH - 1e-4f;
                        if (clipL || clipT || clipR || clipB) {
                            const float tx0 = (newX0 - oldX0) / oldW;
                            const float tx1 = (newX1 - oldX0) / oldW;
                            const float ty0 = (newY0 - oldY0) / oldH;
                            const float ty1 = (newY1 - oldY0) / oldH;
                            if (desc.primType == AeroPrimType::TexturedQuad ||
                                desc.primType == AeroPrimType::SdfTextGlyph ||
                                desc.primType == AeroPrimType::MsdfVectorPath) {
                                const float u0 = desc.uv0X;
                                const float u1 = desc.uv1X;
                                const float v0 = desc.uv0Y;
                                const float v1 = desc.uv1Y;
                                desc.uv0X = u0 + (u1 - u0) * tx0;
                                desc.uv1X = u0 + (u1 - u0) * tx1;
                                desc.uv0Y = v0 + (v1 - v0) * ty0;
                                desc.uv1Y = v0 + (v1 - v0) * ty1;
                            } else if (desc.primType == AeroPrimType::SdfRoundedRect) {
                                CornerRadius cr = desc.cornerRadii;
                                Thickness bt = desc.borderThicknesses;
                                if (clipL) { cr.topLeft = 0.0f; cr.bottomLeft = 0.0f; bt.left = 0.0f; }
                                if (clipR) { cr.topRight = 0.0f; cr.bottomRight = 0.0f; bt.right = 0.0f; }
                                if (clipT) { cr.topLeft = 0.0f; cr.topRight = 0.0f; bt.top = 0.0f; }
                                if (clipB) { cr.bottomLeft = 0.0f; cr.bottomRight = 0.0f; bt.bottom = 0.0f; }
                                desc.cornerRadius = cr.topLeft;
                                desc.cornerRadii = cr;
                                desc.borderThickness = bt.left;
                                desc.borderThicknesses = bt;
                                PackSdfRoundedRectVertexParams(
                                    cr, bt, desc.isHollowBorder, desc.encodedPrimExtra, desc.encodedSdfParams);
                            } else if (desc.primType == AeroPrimType::GradientRoundedRect) {
                                desc.cornerRadius = 0.0f;
                                desc.cornerRadii = CornerRadius{0.0f, 0.0f, 0.0f, 0.0f};
                                desc.encodedSdfParams = static_cast<std::uint16_t>(desc.encodedSdfParams & 0x8000u);
                            }
                            desc.x = newX0;
                            desc.y = newY0;
                            desc.width = newX1 - newX0;
                            desc.height = newY1 - newY0;
                        }
                    } else {
                        // Rotated child inside 3D clip: cull if all 4 corners lie outside clipRect.
                        const float xs[4] = {desc.x, desc.x + desc.width, desc.x + desc.width, desc.x};
                        const float ys[4] = {desc.y, desc.y, desc.y + desc.height, desc.y + desc.height};
                        float minCx = std::numeric_limits<float>::max();
                        float minCy = std::numeric_limits<float>::max();
                        float maxCx = -std::numeric_limits<float>::max();
                        float maxCy = -std::numeric_limits<float>::max();
                        for (int k = 0; k < 4; ++k) {
                            const float cx = r00 * xs[k] + r01 * ys[k] + rtx;
                            const float cy = r10 * xs[k] + r11 * ys[k] + rty;
                            minCx = std::min(minCx, cx);
                            minCy = std::min(minCy, cy);
                            maxCx = std::max(maxCx, cx);
                            maxCy = std::max(maxCy, cy);
                        }
                        if (maxCx <= clipRect.x || minCx >= clipRect.x + clipRect.width ||
                            maxCy <= clipRect.y || minCy >= clipRect.y + clipRect.height) {
                            desc.width = 0.0f;
                            desc.height = 0.0f;
                            desc.opacity = 0.0f;
                            desc.hasPerspective3D = has3D;
                            tree.SetNodeWorldMatrix3D(desc, world3D);
                            desc.blendMode = blend;
                            tree.WriteQuadVertices(desc);
                            continue;
                        }
                    }
                }
            }

            const bool isRotatedOr3D =
                has3D ||
                std::fabs(world2D.m01) > 1e-4f ||
                std::fabs(world2D.m10) > 1e-4f;
            if (isRotatedOr3D &&
                desc.sdfPadPx <= 0.0f &&
                desc.width > 0.0f &&
                desc.height > 0.0f) {
                constexpr float aaPad = 1.0f;
                if (desc.primType == AeroPrimType::SolidQuad) {
                    desc.x -= aaPad;
                    desc.y -= aaPad;
                    desc.width += 2.0f * aaPad;
                    desc.height += 2.0f * aaPad;
                    desc.primType = AeroPrimType::SdfRoundedRect;
                    desc.softFeatherPx = 0.0f;
                    desc.sdfPadPx = aaPad;
                    desc.encodedSdfParams = 0u;
                    desc.encodedPrimExtra = static_cast<std::uint16_t>(2u << 5u);
                } else if (desc.primType == AeroPrimType::SdfRoundedRect) {
                    const std::uint16_t sdfMode = static_cast<std::uint16_t>((desc.encodedPrimExtra >> 3u) & 0x3u);
                    if (sdfMode == 0u && ((desc.encodedPrimExtra >> 5u) & 0x07FFu) == 0u) {
                        desc.x -= aaPad;
                        desc.y -= aaPad;
                        desc.width += 2.0f * aaPad;
                        desc.height += 2.0f * aaPad;
                        desc.softFeatherPx = 0.0f;
                        desc.sdfPadPx = aaPad;
                        desc.encodedPrimExtra = static_cast<std::uint16_t>(desc.encodedPrimExtra | (2u << 5u));
                    } else if (sdfMode == 1u && (desc.encodedPrimExtra & 0xC000u) == 0u) {
                        desc.x -= aaPad;
                        desc.y -= aaPad;
                        desc.width += 2.0f * aaPad;
                        desc.height += 2.0f * aaPad;
                        desc.sdfPadPx = aaPad;
                        desc.encodedPrimExtra = static_cast<std::uint16_t>(desc.encodedPrimExtra | 0x4000u);
                    } else if (sdfMode == 2u && (desc.encodedPrimExtra & 0x8000u) == 0u) {
                        desc.x -= aaPad;
                        desc.y -= aaPad;
                        desc.width += 2.0f * aaPad;
                        desc.height += 2.0f * aaPad;
                        desc.sdfPadPx = aaPad;
                        desc.encodedPrimExtra = static_cast<std::uint16_t>(desc.encodedPrimExtra | 0x8000u);
                    }
                } else if ((desc.primType == AeroPrimType::GradientRoundedRect ||
                            desc.primType == AeroPrimType::SdfEllipse) &&
                           (desc.encodedSdfParams & 0x4000u) == 0u) {
                    desc.x -= aaPad;
                    desc.y -= aaPad;
                    desc.width += 2.0f * aaPad;
                    desc.height += 2.0f * aaPad;
                    desc.sdfPadPx = aaPad;
                    desc.encodedSdfParams = static_cast<std::uint16_t>(desc.encodedSdfParams | 0x4000u);
                }
            }
            desc.m00 = world2D.m00;
            desc.m01 = world2D.m01;
            desc.m10 = world2D.m10;
            desc.m11 = world2D.m11;
            desc.baseTx = world2D.tx;
            desc.baseTy = world2D.ty;
            desc.tx = world2D.tx + desc.x * (world2D.m00 - 1.0f) + desc.y * world2D.m01;
            desc.ty = world2D.ty + desc.x * world2D.m10 + desc.y * (world2D.m11 - 1.0f);
            desc.hasPerspective3D = has3D;
            if (has3D) {
                tree.SetNodeWorldMatrix3D(desc, world3D);
            } else {
                desc.worldMatrix3DIndex = 0xFFFFFFFFu;
            }
            desc.blendMode = blend;
            tree.WriteQuadVertices(desc);
        }
    }

std::size_t VisualRenderAdapter::EmitLineSegment(
        PagedRenderTree& tree,
        Point a,
        Point b,
        float thickness,
        const Color& color,
        const void* owner,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        if (color.a <= 0.0f || thickness <= 0.0f) {
            return 0u;
        }
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::hypot(dx, dy);
        if (len <= 1e-4f) {
            return 0u;
        }
        const float angleDeg = std::atan2(dy, dx) * kRadToDeg;
        const Matrix2D segRot = Matrix2D::Rotation(angleDeg).AroundPivot(a.x, a.y);
        const Matrix2D comb2D = Matrix2D::Multiply(world2D, segRot);
        const Matrix4x4 comb3D = has3D
            ? Matrix4x4::Multiply(world3D, Matrix4x4::FromMatrix2D(segRot))
            : Matrix4x4{};

        const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
        (void)tree.AllocateRoundedRectNode(
            a.x,
            a.y - thickness * 0.5f,
            len,
            thickness,
            color,
            CornerRadius{thickness * 0.5f},
            owner);
        const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
        ApplyNodeTransform(tree, beginNid, endNid, comb2D, comb3D, has3D, blend);
        return endNid - beginNid;
    }

std::size_t VisualRenderAdapter::EmitStyledDashCapsule(
    PagedRenderTree& tree,
    Point a,
    Point b,
    float thickness,
    std::uint8_t startCap,
    std::uint8_t endCap,
    const Color& color,
    std::int32_t strokeGradId,
    const void* owner,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) {
    const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
    if (thickness <= 0.0f || color.a <= 0.001f) {
        return 0u;
    }
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = std::hypot(dx, dy);
    const float r = thickness * 0.5f;
    const float extS = (startCap == 1u || startCap == 2u) ? r : 0.0f;
    const float extE = (endCap == 1u || endCap == 2u) ? r : 0.0f;
    if (extS <= 0.0f && extE <= 0.0f && len <= 1e-4f) {
        return 0u;
    }
    const float totalLen = std::max(0.5f, len + extS + extE);
    const float rS = (startCap == 2u) ? r : 0.0f;
    const float rE = (endCap == 2u) ? r : 0.0f;
    const float angleDeg = (len > 1e-4f) ? (std::atan2(dy, dx) * kRadToDeg) : 0.0f;
    const Matrix2D segRot = Matrix2D::Rotation(angleDeg).AroundPivot(a.x, a.y);
    const Matrix2D comb2D = Matrix2D::Multiply(world2D, segRot);
    const Matrix4x4 comb3D = has3D
        ? Matrix4x4::Multiply(world3D, Matrix4x4::FromMatrix2D(segRot))
        : Matrix4x4{};

    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
    const std::uint32_t nid = tree.AllocateRoundedRectNode(
        a.x - extS,
        a.y - r,
        totalLen,
        thickness,
        color,
        CornerRadius{rS, rE, rE, rS},
        owner);
    AttachNodeGradientBrush(tree, nid, strokeGradId);
    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
    ApplyNodeTransform(tree, beginNid, endNid, comb2D, comb3D, has3D, blend);
    return endNid - beginNid;
}

std::size_t VisualRenderAdapter::EmitDashedPolylinePoints(
    PagedRenderTree& tree,
    const std::vector<Point>& pts,
    const std::vector<float>& rawDashes,
    std::uint8_t dashCap,
    float strokeWidth,
    const Color& strokeColor,
    std::int32_t strokeGradId,
    const void* owner,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) {
    if (pts.size() < 2u || rawDashes.empty() || strokeWidth <= 0.0f) {
        return 0u;
    }
    const float unit = std::max(0.5f, strokeWidth);
    std::vector<float> pattern;
    pattern.reserve(rawDashes.size() * 2u);
    for (float d : rawDashes) {
        pattern.push_back(std::max(0.0f, d) * unit);
    }
    if ((pattern.size() % 2u) == 1u) {
        const std::size_t n = pattern.size();
        for (std::size_t i = 0u; i < n; ++i) {
            pattern.push_back(pattern[i]);
        }
    }
    float period = 0.0f;
    for (float p : pattern) period += p;
    if (period <= 1e-4f) {
        return 0u;
    }

    std::vector<float> cumLen(pts.size(), 0.0f);
    for (std::size_t i = 1u; i < pts.size(); ++i) {
        cumLen[i] = cumLen[i - 1u] + std::hypot(pts[i].x - pts[i - 1u].x, pts[i].y - pts[i - 1u].y);
    }
    const float totalLen = cumLen.back();
    if (totalLen <= 1e-4f) {
        return 0u;
    }

    auto sampleAtArc = [&](float s) -> Point {
        const float cs = std::clamp(s, 0.0f, totalLen);
        auto it = std::lower_bound(cumLen.begin(), cumLen.end(), cs);
        if (it == cumLen.begin()) return pts.front();
        if (it == cumLen.end()) return pts.back();
        const std::size_t idx = static_cast<std::size_t>(it - cumLen.begin());
        const float s0 = cumLen[idx - 1u];
        const float seg = cumLen[idx] - s0;
        const float f = (seg > 1e-6f) ? ((cs - s0) / seg) : 0.0f;
        return Point{
            pts[idx - 1u].x + (pts[idx].x - pts[idx - 1u].x) * f,
            pts[idx - 1u].y + (pts[idx].y - pts[idx - 1u].y) * f};
    };

    std::size_t emitted = 0u;
    float cursor = 0.0f;
    std::size_t patIdx = 0u;
    int guard = 0;
    while (cursor < totalLen - 1e-4f && guard++ < 4096) {
        const bool isDash = (patIdx % 2u) == 0u;
        const float step = pattern[patIdx % pattern.size()];
        const float nextCursor = std::min(totalLen, cursor + step);
        if (isDash) {
            if (nextCursor > cursor + 1e-4f) {
                std::vector<Point> segPts;
                segPts.push_back(sampleAtArc(cursor));
                auto it = std::upper_bound(cumLen.begin(), cumLen.end(), cursor + 1e-4f);
                while (it != cumLen.end() && *it < nextCursor - 1e-4f) {
                    const std::size_t k = static_cast<std::size_t>(it - cumLen.begin());
                    if (k > 0u && k + 1u < pts.size()) {
                        segPts.push_back(pts[k]);
                    }
                    ++it;
                }
                segPts.push_back(sampleAtArc(nextCursor));
                for (std::size_t j = 1u; j < segPts.size(); ++j) {
                    const std::uint8_t sCap = (j == 1u) ? dashCap : 2u;
                    const std::uint8_t eCap = (j + 1u == segPts.size()) ? dashCap : 2u;
                    emitted += EmitStyledDashCapsule(
                        tree, segPts[j - 1u], segPts[j], strokeWidth, sCap, eCap,
                        strokeColor, strokeGradId, owner, world2D, world3D, has3D, blend);
                }
            } else if (dashCap == 1u || dashCap == 2u) {
                const Point p0 = sampleAtArc(cursor);
                emitted += EmitStyledDashCapsule(
                    tree, p0, p0, strokeWidth, dashCap, dashCap, strokeColor, strokeGradId,
                    owner, world2D, world3D, has3D, blend);
            }
        }
        cursor += step;
        ++patIdx;
    }
    return emitted;
}

void VisualRenderAdapter::AttachNodeGradientBrush(
    PagedRenderTree& tree,
    std::uint32_t nid,
    std::int32_t gradId) noexcept {
    if (gradId <= 0 || nid >= tree.nodes_.size()) {
        return;
    }
    RenderNodeDescriptor& desc = tree.nodes_[nid];
    desc.gradientBrushId = static_cast<std::uint32_t>(gradId);
    desc.encodedPrimExtra = static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(gradId) & 0x0FFFu) << 4u);
    tree.WriteQuadVertices(desc);
}

std::size_t VisualRenderAdapter::EmitSvgPathPrimitive(
        PagedRenderTree& tree,
        const Rect& destBox,
        std::string_view pathData,
        std::uint32_t fillRgba,
        std::int32_t fillGradId,
        std::uint32_t strokeRgba,
        std::int32_t strokeGradId,
        float strokeWidth,
        Stretch stretch,
        float trimStart,
        float trimEnd,
        float effOpacity,
        const void* owner,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend,
        float fillOpacity,
        float strokeOpacity,
        const VisualVectorData* cachedVec) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        if (pathData.empty() ||
            (stretch != Stretch::None && (destBox.width <= 0.0f || destBox.height <= 0.0f))) {
            return 0u;
        }
        std::size_t count = 0u;
        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
        const float effFillOp = std::clamp(effOpacity * fillOpacity, 0.0f, 1.0f);
        const float effStrokeOp = std::clamp(effOpacity * strokeOpacity, 0.0f, 1.0f);
        const bool hasFill = (HasAlpha(fillRgba) || fillGradId > 0) && effFillOp > 0.001f;
        const bool hasStroke = (HasAlpha(strokeRgba) || strokeGradId > 0) && strokeWidth > 0.0f && effStrokeOp > 0.001f;
        if (!hasFill && !hasStroke) {
            return 0u;
        }
        const float effTrimLo = std::clamp(std::min(trimStart, trimEnd), 0.0f, 1.0f);
        const float effTrimHi = std::clamp(std::max(trimStart, trimEnd), 0.0f, 1.0f);
        const bool trimCollapsed = (effTrimHi - effTrimLo <= 0.0005f);
        if (trimCollapsed && !hasFill) {
            return 0u;
        }
        const bool trimmed = trimCollapsed || (effTrimLo > 0.001f) || (effTrimHi < 0.999f);

        const std::vector<std::vector<Point>> parsedSubpaths =
            (hasStroke && trimmed && !trimCollapsed) ? ParseSvgPathToSubpaths(pathData) : std::vector<std::vector<Point>>{};
        Rect rawBounds{};
        std::uint64_t hash = 0u;
        if (cachedVec != nullptr && cachedVec->shapeKind == VectorShapeKind::SvgPath &&
            cachedVec->pathOrParams == pathData) {
            if (!cachedVec->svgBoundsCached) {
                cachedVec->cachedPathHash = ComputeSvgPathHash(pathData);
                cachedVec->cachedSvgBounds = MeasureSvgPathBounds(pathData);
                cachedVec->svgBoundsCached = true;
            }
            rawBounds = cachedVec->cachedSvgBounds;
            hash = cachedVec->cachedPathHash;
        } else {
            rawBounds = MeasureSvgPathBounds(pathData);
            hash = ComputeSvgPathHash(pathData);
        }
        Rect strokeAdjustedDest = destBox;
        if (stretch != Stretch::None && hasStroke && strokeWidth > 0.0f) {
            const float halfStroke = 0.5f * strokeWidth;
            if (strokeAdjustedDest.width > strokeWidth) {
                strokeAdjustedDest.x += halfStroke;
                strokeAdjustedDest.width -= strokeWidth;
            }
            if (strokeAdjustedDest.height > strokeWidth) {
                strokeAdjustedDest.y += halfStroke;
                strokeAdjustedDest.height -= strokeWidth;
            }
        }
        Rect fitted = strokeAdjustedDest;
        if (rawBounds.width > 0.0f && rawBounds.height > 0.0f) {
            if (stretch == Stretch::None) {
                fitted = Rect{
                    destBox.x + rawBounds.x,
                    destBox.y + rawBounds.y,
                    rawBounds.width,
                    rawBounds.height};
            } else {
                fitted = ComputeStretchedBox(strokeAdjustedDest, rawBounds.width, rawBounds.height, stretch);
            }
        } else if (stretch == Stretch::None) {
            fitted = Rect{
                destBox.x,
                destBox.y,
                (rawBounds.width > 0.0f) ? rawBounds.width : destBox.width,
                (rawBounds.height > 0.0f) ? rawBounds.height : destBox.height};
        }

        const float dpi = std::max(0.25f, tree.RootDpiScale());
        const float sx = std::max(0.25f, std::hypot(world2D.m00, world2D.m01) * dpi);
        const float sy = std::max(0.25f, std::hypot(world2D.m10, world2D.m11) * dpi);
        const std::uint32_t innerW = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::lround(fitted.width * sx)), 1u, 2048u);
        const std::uint32_t innerH = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::lround(fitted.height * sy)), 1u, 2048u);

        auto resolvePathGrad = [&](std::int32_t rawGradId, float originX, float originY, float spanW, float spanH) -> std::int32_t {
            if (rawGradId <= 0 || spanW <= 1e-4f || spanH <= 1e-4f) {
                return rawGradId;
            }
            GradientBrushDesc gDesc{};
            const auto bid = static_cast<std::uint32_t>(rawGradId);
            const bool found =
                (store != nullptr && store->GradientBrushes().TryGetBrush(bid, gDesc)) ||
                GradientBrushRegistry::Instance().TryGetBrush(bid, gDesc);
            if (!found || gDesc.mappingMode != BrushMappingMode::Absolute) {
                return rawGradId;
            }
            gDesc.mappingMode = BrushMappingMode::RelativeToBoundingBox;
            if (gDesc.kind == GradientBrushKind::Linear) {
                gDesc.startPoint.x = (gDesc.startPoint.x - originX) / spanW;
                gDesc.startPoint.y = (gDesc.startPoint.y - originY) / spanH;
                gDesc.endPoint.x = (gDesc.endPoint.x - originX) / spanW;
                gDesc.endPoint.y = (gDesc.endPoint.y - originY) / spanH;
            } else if (gDesc.kind == GradientBrushKind::Radial) {
                gDesc.center.x = (gDesc.center.x - originX) / spanW;
                gDesc.center.y = (gDesc.center.y - originY) / spanH;
                gDesc.gradientOrigin.x = (gDesc.gradientOrigin.x - originX) / spanW;
                gDesc.gradientOrigin.y = (gDesc.gradientOrigin.y - originY) / spanH;
                gDesc.radiusX /= spanW;
                gDesc.radiusY /= spanH;
            } else if (gDesc.kind == GradientBrushKind::Conic) {
                gDesc.center.x = (gDesc.center.x - originX) / spanW;
                gDesc.center.y = (gDesc.center.y - originY) / spanH;
            }
            const std::uint32_t mappedId = (store != nullptr)
                ? store->GradientBrushes().RegisterBrush(std::move(gDesc))
                : GradientBrushRegistry::Instance().RegisterBrush(std::move(gDesc));
            return (mappedId > 0u) ? static_cast<std::int32_t>(mappedId) : rawGradId;
        };

        const float gradOriginX = (stretch == Stretch::None && rawBounds.width > 0.0f && rawBounds.height > 0.0f)
            ? rawBounds.x
            : (fitted.x - destBox.x);
        const float gradOriginY = (stretch == Stretch::None && rawBounds.width > 0.0f && rawBounds.height > 0.0f)
            ? rawBounds.y
            : (fitted.y - destBox.y);
        const std::int32_t effFillGradId = resolvePathGrad(fillGradId, gradOriginX, gradOriginY, fitted.width, fitted.height);

        if (hasFill) {
            const Color fillColor = (effFillGradId > 0)
                ? Color{1.0f, 1.0f, 1.0f, effFillOp}
                : UnpackRgba32(fillRgba, effFillOp);

            RasterizedPathMaskEntry maskEntry{};
            if (store->GetOrRasterizePathMask(hash, pathData, rawBounds, innerW, innerH, 1u, maskEntry) &&
                maskEntry.texWidth > 0u) {
                const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                const std::uint32_t nid = tree.AllocateTexturedNode(
                    fitted.x,
                    fitted.y,
                    fitted.width,
                    fitted.height,
                    maskEntry.u0,
                    maskEntry.v0,
                    maskEntry.u1,
                    maskEntry.v1,
                    fillColor,
                    1.0f,
                    owner,
                    maskEntry.textureId);
                AttachNodeGradientBrush(tree, nid, effFillGradId);
                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                count += (endNid - beginNid);
            } else {
                const AxbMtsdfPathEntry* entry = store->FindMtsdfPath(hash);
                if (!entry) {
                    float pxRange = 4.0f;
                    const std::uint16_t cellSize = SelectAdaptiveMtsdfCellSize(
                        pathData, std::max(fitted.width, fitted.height), &pxRange);
                    const AxbMtsdfPathEntry baked = BakeSvgPathToMtsdfEntry(pathData, cellSize, pxRange);
                    if (!baked.mtsdfRgbaPixels.empty() && baked.cellWidth > 0u && baked.cellHeight > 0u) {
                        store->RegisterMtsdfPath(baked);
                        entry = store->FindMtsdfPath(baked.pathHash);
                    }
                }
                if (entry && !entry->mtsdfRgbaPixels.empty() && entry->cellWidth > 0u && entry->cellHeight > 0u) {
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    const std::uint32_t nid = tree.AllocateMtsdfPathNode(
                        fitted.x,
                        fitted.y,
                        fitted.width,
                        fitted.height,
                        *entry,
                        fillColor,
                        0.0f,
                        1.0f,
                        owner);
                    AttachNodeGradientBrush(tree, nid, effFillGradId);
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                }
            }
        }

        const VisualNode* ownerNode = static_cast<const VisualNode*>(owner);
        const bool hasDash = (ownerNode != nullptr) && (ownerNode->kind == VisualKind::Vector) &&
                             !ownerNode->Vector().dashArray.empty();
        if (hasStroke && !trimCollapsed) {
            const Color strokeColor = (strokeGradId > 0)
                ? Color{1.0f, 1.0f, 1.0f, effStrokeOp}
                : UnpackRgba32(strokeRgba, effStrokeOp);
            if (!trimmed && !hasDash) {
                const bool isOwnerVec = (ownerNode != nullptr) && (ownerNode->kind == VisualKind::Vector);
                const std::uint8_t sLineCap = isOwnerVec ? ownerNode->Vector().startLineCap : 2u;
                const std::uint8_t eLineCap = isOwnerVec ? ownerNode->Vector().endLineCap : 2u;
                const float rawStrokeScale = 0.5f * (sx + sy);
                float strokeSs = (std::max(fitted.width * sx, fitted.height * sy) <= 96.0f) ? 4.0f : 1.0f;
                const float rawStrokePx = strokeWidth * rawStrokeScale;
                if (strokeSs > 1.0f && rawStrokePx * strokeSs > 240.0f) {
                    strokeSs = std::max(1.0f, 240.0f / std::max(1e-3f, rawStrokePx));
                }
                const float effSx = sx * strokeSs;
                const float effSy = sy * strokeSs;
                const std::uint32_t strokeInnerW = std::clamp<std::uint32_t>(
                    static_cast<std::uint32_t>(std::lround(fitted.width * effSx)), 1u, 2048u);
                const std::uint32_t strokeInnerH = std::clamp<std::uint32_t>(
                    static_cast<std::uint32_t>(std::lround(fitted.height * effSy)), 1u, 2048u);
                const float strokeWidthPx = strokeWidth * 0.5f * (effSx + effSy);
                const std::uint32_t padPx = std::clamp<std::uint32_t>(
                    static_cast<std::uint32_t>(std::ceil(strokeWidthPx + 2.0f * strokeSs)), 2u, 256u);
                RasterizedPathMaskEntry strokeMask{};
                if (store->GetOrRasterizePathStrokeMask(
                        hash, pathData, rawBounds, strokeInnerW, strokeInnerH, strokeWidthPx, padPx, strokeMask, sLineCap, eLineCap) &&
                    strokeMask.texWidth > 0u) {
                    const float worldPadX = static_cast<float>(padPx) / effSx;
                    const float worldPadY = static_cast<float>(padPx) / effSy;
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    const std::uint32_t nid = tree.AllocateTexturedNode(
                        fitted.x - worldPadX,
                        fitted.y - worldPadY,
                        fitted.width + 2.0f * worldPadX,
                        fitted.height + 2.0f * worldPadY,
                        strokeMask.u0,
                        strokeMask.v0,
                        strokeMask.u1,
                        strokeMask.v1,
                        strokeColor,
                        1.0f,
                        owner,
                        strokeMask.textureId);
                    const std::int32_t effStrokeGradId = resolvePathGrad(
                        strokeGradId,
                        gradOriginX - worldPadX,
                        gradOriginY - worldPadY,
                        fitted.width + 2.0f * worldPadX,
                        fitted.height + 2.0f * worldPadY);
                    AttachNodeGradientBrush(tree, nid, effStrokeGradId);
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                    return count;
                }
            }

            const std::vector<std::vector<Point>> fallbackSubpaths =
                (!trimmed) ? ParseSvgPathToSubpaths(pathData) : std::vector<std::vector<Point>>{};
            const auto& subpaths = trimmed ? parsedSubpaths : fallbackSubpaths;
            if (!subpaths.empty() && rawBounds.width > 1e-5f && rawBounds.height > 1e-5f) {
                const float scaleX = fitted.width / rawBounds.width;
                const float scaleY = fitted.height / rawBounds.height;
                const bool isVec = (ownerNode != nullptr) && (ownerNode->kind == VisualKind::Vector);
                const std::uint8_t pathStartCap = isVec ? ownerNode->Vector().startLineCap : 2u;
                const std::uint8_t pathEndCap = isVec ? ownerNode->Vector().endLineCap : 2u;
                for (const auto& sub : subpaths) {
                    if (sub.size() < 2u) {
                        continue;
                    }
                    std::vector<Point> mapped;
                    mapped.reserve(sub.size());
                    for (const Point& pt : sub) {
                        mapped.push_back(Point{
                            fitted.x + (pt.x - rawBounds.x) * scaleX,
                            fitted.y + (pt.y - rawBounds.y) * scaleY});
                    }
                    std::vector<Point> finalPts = trimmed
                        ? TrimPolylineRange(mapped, effTrimLo, effTrimHi)
                        : mapped;
                    if (hasDash) {
                        count += EmitDashedPolylinePoints(
                            tree, finalPts, ownerNode->Vector().dashArray, ownerNode->Vector().dashCap,
                            strokeWidth, strokeColor, strokeGradId, owner, world2D, world3D, has3D, blend);
                    } else if (finalPts.size() >= 2u) {
                        const float minEndSeg = 0.2f * strokeWidth;
                        auto nearlyCollinear = [](Point p0, Point p1, Point p2) noexcept -> bool {
                            const float ax = p1.x - p0.x, ay = p1.y - p0.y;
                            const float bx = p2.x - p1.x, by = p2.y - p1.y;
                            const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
                            if (la <= 1e-5f || lb <= 1e-5f) return true;
                            return ((ax * bx + ay * by) / (la * lb)) > 0.98f;
                        };
                        while (pathStartCap == 0u && finalPts.size() >= 3u &&
                               std::hypot(finalPts[1u].x - finalPts[0u].x, finalPts[1u].y - finalPts[0u].y) < minEndSeg &&
                               nearlyCollinear(finalPts[0u], finalPts[1u], finalPts[2u])) {
                            finalPts.erase(finalPts.begin() + 1);
                        }
                        while (pathEndCap == 0u && finalPts.size() >= 3u &&
                               std::hypot(finalPts.back().x - finalPts[finalPts.size() - 2u].x,
                                          finalPts.back().y - finalPts[finalPts.size() - 2u].y) < minEndSeg &&
                               nearlyCollinear(finalPts[finalPts.size() - 3u], finalPts[finalPts.size() - 2u], finalPts.back())) {
                            finalPts.erase(finalPts.end() - 2);
                        }
                        std::vector<float> segCum(finalPts.size(), 0.0f);
                        for (std::size_t i = 1u; i < finalPts.size(); ++i) {
                            segCum[i] = segCum[i - 1u] +
                                std::hypot(finalPts[i].x - finalPts[i - 1u].x, finalPts[i].y - finalPts[i - 1u].y);
                        }
                        const float polyLen = segCum.back();
                        const float halfStrokeW = 0.5f * strokeWidth;
                        auto unitDir = [](Point a, Point b) noexcept -> Point {
                            const float dx = b.x - a.x;
                            const float dy = b.y - a.y;
                            const float l = std::hypot(dx, dy);
                            return (l > 1e-5f) ? Point{dx / l, dy / l} : Point{0.0f, 0.0f};
                        };
                        const Point startTan = unitDir(finalPts[0u], finalPts[1u]);
                        const Point endTan = unitDir(finalPts[finalPts.size() - 2u], finalPts.back());
                        for (std::size_t i = 1u; i < finalPts.size(); ++i) {
                            const Point segTan = unitDir(finalPts[i - 1u], finalPts[i]);
                            std::uint8_t sCap = 2u;
                            if (i == 1u) {
                                sCap = pathStartCap;
                            } else if (pathStartCap == 0u && segCum[i - 1u] < halfStrokeW &&
                                       (startTan.x * segTan.x + startTan.y * segTan.y) > 0.9f) {
                                sCap = 0u;
                            }
                            std::uint8_t eCap = 2u;
                            if (i + 1u == finalPts.size()) {
                                eCap = pathEndCap;
                            } else if (pathEndCap == 0u && (polyLen - segCum[i]) < halfStrokeW &&
                                       (endTan.x * segTan.x + endTan.y * segTan.y) > 0.9f) {
                                eCap = 0u;
                            }
                            count += EmitStyledDashCapsule(
                                tree, finalPts[i - 1u], finalPts[i], strokeWidth,
                                sCap, eCap, strokeColor, strokeGradId,
                                owner, world2D, world3D, has3D, blend);
                        }
                    }
                }
            }
        }
        return count;
    }

std::size_t VisualRenderAdapter::EmitBoxVisual(
        PagedRenderTree& tree,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend,
        const VisualWorld* optWorld,
        const DrawingCommandBuffer* optDrawBuffer) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        if (node.layout.suppressNativeBoxVisual) {
            return 0u;
        }
        std::size_t count = 0u;
        const bool hasBorderThickness = HasPositiveThickness(node.box.borderThickness);
        Color borderColor = UnpackRgba32(node.box.borderRgba, effOpacity);
        const GradientBrushDesc* borderGb = nullptr;
        if (hasBorderThickness && node.box.borderGradId > 0) {
            UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
            borderGb = store->GradientBrushes().Find(
                static_cast<std::uint32_t>(node.box.borderGradId));
            if (!borderGb) {
                borderGb = GradientBrushRegistry::Instance().Find(
                    static_cast<std::uint32_t>(node.box.borderGradId));
            }
            if (borderGb && !borderGb->stops.empty()) {
                Color sampled = SampleGradientRampAtT(*borderGb, 0.5f);
                if (sampled.a <= 0.001f) {
                    for (const GradientStop& st : borderGb->stops) {
                        if (st.color.a > sampled.a) {
                            sampled = st.color;
                        }
                    }
                }
                sampled.a *= borderGb->opacity * effOpacity;
                if (sampled.a > 0.0f) {
                    borderColor = sampled;
                }
            }
        }
        const bool hasGradientBorder = hasBorderThickness && borderGb != nullptr && !borderGb->stops.empty() &&
                                       (borderGb->opacity * effOpacity > 0.0f);
        const bool hasVisibleBorder = hasBorderThickness && (hasGradientBorder || borderColor.a > 0.0f);

        Rect bgRect = rect;
        CornerRadius bgRadii = node.box.cornerRadius;
        if (hasBorderThickness) {
            const float insetScale = hasVisibleBorder ? 0.5f : 1.0f;
            const float inL = std::max(0.0f, node.box.borderThickness.left) * insetScale;
            const float inT = std::max(0.0f, node.box.borderThickness.top) * insetScale;
            const float inR = std::max(0.0f, node.box.borderThickness.right) * insetScale;
            const float inB = std::max(0.0f, node.box.borderThickness.bottom) * insetScale;
            bgRect.x += inL;
            bgRect.y += inT;
            bgRect.width = std::max(0.0f, rect.width - (inL + inR));
            bgRect.height = std::max(0.0f, rect.height - (inT + inB));
            bgRadii.topLeft = std::max(0.0f, bgRadii.topLeft - std::max(inL, inT));
            bgRadii.topRight = std::max(0.0f, bgRadii.topRight - std::max(inR, inT));
            bgRadii.bottomRight = std::max(0.0f, bgRadii.bottomRight - std::max(inR, inB));
            bgRadii.bottomLeft = std::max(0.0f, bgRadii.bottomLeft - std::max(inL, inB));
        }

        const bool hasBgGrad = node.box.bgGradId > 0;
        const float bgEffOpacity = std::clamp(effOpacity * node.box.bgOpacity, 0.0f, 1.0f);
        if (bgEffOpacity > 0.0f && (hasBgGrad || HasAlpha(node.box.bgRgba)) &&
            bgRect.width > 0.0f && bgRect.height > 0.0f) {
            const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
            Matrix2D bgWorld2D = world2D;
            if (hasBgGrad) {
                if (node.layout.effectiveRtl) {
                    const float cx2 = 2.0f * bgRect.x + bgRect.width;
                    bgWorld2D.tx += world2D.m00 * cx2;
                    bgWorld2D.ty += world2D.m10 * cx2;
                    bgWorld2D.m00 = -world2D.m00;
                    bgWorld2D.m10 = -world2D.m10;
                    std::swap(bgRadii.topLeft, bgRadii.topRight);
                    std::swap(bgRadii.bottomLeft, bgRadii.bottomRight);
                }
                const Color tint{1.0f, 1.0f, 1.0f, bgEffOpacity};
                (void)tree.AllocateGradientRoundedRectNode(
                    bgRect.x,
                    bgRect.y,
                    bgRect.width,
                    bgRect.height,
                    static_cast<std::uint32_t>(node.box.bgGradId),
                    bgRadii,
                    false,
                    tint,
                    1.0f,
                    &node);
            } else {
                (void)tree.AllocateRoundedRectNode(
                    bgRect.x,
                    bgRect.y,
                    bgRect.width,
                    bgRect.height,
                    UnpackRgba32(node.box.bgRgba, bgEffOpacity),
                    bgRadii,
                    &node);
            }
            const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
            ApplyNodeTransform(tree, beginNid, endNid, hasBgGrad ? bgWorld2D : world2D, world3D, has3D, blend);
            count += (endNid - beginNid);
        }

        const VisualImageData& boxImg = node.Image();
        if (node.kind == VisualKind::Box &&
            boxImg.HasSource() &&
            HasAlpha(boxImg.tintRgba) &&
            bgRect.width > 0.0f && bgRect.height > 0.0f) {
            count += EmitImageVisual(tree, node, bgRect, effOpacity, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
        }

        if (hasVisibleBorder && rect.width > 0.0f && rect.height > 0.0f) {
            const float btL = std::max(0.0f, node.box.borderThickness.left);
            const float btT = std::max(0.0f, node.box.borderThickness.top);
            const float btR = std::max(0.0f, node.box.borderThickness.right);
            const float btB = std::max(0.0f, node.box.borderThickness.bottom);
            const bool hasInnerHole = (rect.width > btL + btR + 1e-3f) && (rect.height > btT + btB + 1e-3f);
            const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
            if (hasGradientBorder && !hasInnerHole) {
                Matrix2D borderWorld2D = world2D;
                CornerRadius borderRadii = node.box.cornerRadius;
                if (node.layout.effectiveRtl) {
                    const float cx2 = 2.0f * rect.x + rect.width;
                    borderWorld2D.tx += world2D.m00 * cx2;
                    borderWorld2D.ty += world2D.m10 * cx2;
                    borderWorld2D.m00 = -world2D.m00;
                    borderWorld2D.m10 = -world2D.m10;
                    std::swap(borderRadii.topLeft, borderRadii.topRight);
                    std::swap(borderRadii.bottomLeft, borderRadii.bottomRight);
                }
                const Color tint{1.0f, 1.0f, 1.0f, std::clamp(effOpacity, 0.0f, 1.0f)};
                (void)tree.AllocateGradientRoundedRectNode(
                    rect.x,
                    rect.y,
                    rect.width,
                    rect.height,
                    static_cast<std::uint32_t>(node.box.borderGradId),
                    borderRadii,
                    false,
                    tint,
                    1.0f,
                    &node);
                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                ApplyNodeTransform(tree, beginNid, endNid, borderWorld2D, world3D, has3D, blend);
                count += (endNid - beginNid);
            } else {
                (void)tree.AllocateBorderRingNode(
                    rect.x,
                    rect.y,
                    rect.width,
                    rect.height,
                    borderColor,
                    node.box.cornerRadius,
                    node.box.borderThickness,
                    &node);
                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                count += (endNid - beginNid);
            }
        }
        return count;
    }

std::size_t VisualRenderAdapter::EmitTextVisual(
        PagedRenderTree& tree,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend,
        bool forceSolidShadowColor) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        const VisualTextData& txt = node.Text();
        const Thickness effPad = node.EffectivePadding();
        const float padL = std::max(0.0f, effPad.left);
        const float padT = std::max(0.0f, effPad.top);
        const float padR = std::max(0.0f, effPad.right);
        const float padB = std::max(0.0f, effPad.bottom);
        const Rect textRect{
            rect.x + padL,
            rect.y + padT,
            std::max(0.0f, rect.width - padL - padR),
            std::max(0.0f, rect.height - padT - padB)};

        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
        TextLayoutResult uncachedLayout{};
        const TextLayoutResult* measuredPtr = ResolveCachedTextLayout(node, textRect, tree, uncachedLayout);
        const TextLayoutResult& measured = *measuredPtr;

        std::size_t count = 0u;
        struct ScopedTreeHintBounds {
            PagedRenderTree& tree;
            bool prevHas;
            Rect prevBounds;
            ScopedTreeHintBounds(PagedRenderTree& t) noexcept
                : tree(t), prevHas(t.hasHintNextBounds_), prevBounds(t.hintNextBounds_) {}
            ~ScopedTreeHintBounds() noexcept {
                tree.hasHintNextBounds_ = prevHas;
                tree.hintNextBounds_ = prevBounds;
            }
        } hintGuard(tree);
        if (!has3D && tree.activeBlurSpanDepth_ == 0u && !forceSolidShadowColor) {
            bool usedTightGlyphBounds = false;
            if (!txt.showCaret &&
                txt.selLenCp <= 0 &&
                txt.decorations == 0 &&
                txt.align != TextAlignment::Justify &&
                !measured.glyphs.empty()) {
                float minGx = std::numeric_limits<float>::infinity();
                float minGy = std::numeric_limits<float>::infinity();
                float maxGx = -std::numeric_limits<float>::infinity();
                float maxGy = -std::numeric_limits<float>::infinity();
                bool anyDecorated = false;
                for (const PositionedGlyph& pg : measured.glyphs) {
                    if (pg.underline || pg.strikethrough) {
                        anyDecorated = true;
                        break;
                    }
                    if (pg.isWhitespace) {
                        continue;
                    }
                    const float alignDx = (pg.lineIndex < measured.lines.size())
                        ? ComputeAlignedLineOffsetX(
                              txt.align,
                              node.layout.effectiveRtl,
                              textRect.width,
                              measured.lines[pg.lineIndex].width,
                              measured.lines[pg.lineIndex].endedByNewline)
                        : 0.0f;
                    const float italicShear = pg.syntheticItalic ? (0.18f * std::max(0.0f, pg.y1 - pg.y0)) : 0.0f;
                    const float boldHalf = pg.syntheticBold ? 0.175f : 0.0f;
                    minGx = std::min(minGx, textRect.x + alignDx + pg.x0 - boldHalf);
                    maxGx = std::max(maxGx, textRect.x + alignDx + pg.x1 + boldHalf + italicShear);
                    minGy = std::min(minGy, textRect.y + pg.y0);
                    maxGy = std::max(maxGy, textRect.y + pg.y1);
                }
                if (!anyDecorated && minGx <= maxGx && minGy <= maxGy) {
                    tree.hintNextBounds_ = TransformRectViewportBounds(
                        Rect{
                            minGx - 0.5f,
                            minGy - 0.5f,
                            std::max(0.1f, (maxGx - minGx) + 1.0f),
                            std::max(0.1f, (maxGy - minGy) + 1.0f)},
                        world2D,
                        world3D,
                        false);
                    tree.hasHintNextBounds_ = true;
                    usedTightGlyphBounds = true;
                } else if (!anyDecorated) {
                    tree.hasHintNextBounds_ = false;
                    usedTightGlyphBounds = true;
                }
            }
            if (!usedTightGlyphBounds) {
                const float fontPad = std::max(4.0f, txt.fontSize * 0.5f);
                const float covW = std::max(textRect.width, measured.totalWidth);
                const float covH = std::max(textRect.height, measured.totalHeight);
                const float lx0 = std::min(rect.x - 2.0f, textRect.x - fontPad);
                const float ly0 = std::min(rect.y - 2.0f, textRect.y - fontPad);
                const float lx1 = std::max(rect.x + rect.width + 2.0f, textRect.x + covW + fontPad);
                const float ly1 = std::max(rect.y + rect.height + 2.0f, textRect.y + covH + fontPad);
                tree.hintNextBounds_ = TransformRectViewportBounds(
                    Rect{lx0, ly0, std::max(0.1f, lx1 - lx0), std::max(0.1f, ly1 - ly0)},
                    world2D,
                    world3D,
                    false);
                tree.hasHintNextBounds_ = true;
            }
        } else {
            tree.hasHintNextBounds_ = false;
        }
        auto lineAlignDx = [&](const TextLineMetrics& line) noexcept -> float {
            return ComputeAlignedLineOffsetX(
                txt.align,
                node.layout.effectiveRtl,
                textRect.width,
                line.width,
                line.endedByNewline);
        };

        // Optional text selection highlight behind glyphs
        if (txt.selLenCp > 0 && HasAlpha(txt.selRgba) && !measured.lines.empty()) {
            const std::uint32_t selBegin = static_cast<std::uint32_t>(std::max<std::int32_t>(0, txt.selStartCp));
            const std::uint32_t selEnd = selBegin + static_cast<std::uint32_t>(txt.selLenCp);
            const Color selCol = UnpackRgba32(txt.selRgba, effOpacity);

            for (const TextLineMetrics& line : measured.lines) {
                const float alignDx = lineAlignDx(line);
                const std::size_t gEnd = std::min(line.firstGlyphIndex + line.glyphCount, measured.glyphs.size());
                float xMin = std::numeric_limits<float>::infinity();
                float xMax = -std::numeric_limits<float>::infinity();
                for (std::size_t gi = line.firstGlyphIndex; gi < gEnd; ++gi) {
                    const PositionedGlyph& g = measured.glyphs[gi];
                    if (g.sourceCodePointIndex >= selBegin && g.sourceCodePointIndex < selEnd) {
                        xMin = std::min(xMin, g.penX);
                        xMax = std::max(xMax, g.penX + g.advanceX);
                    }
                }
                if (std::isfinite(xMin) && xMax > xMin) {
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    (void)tree.AllocateRoundedRectNode(
                        textRect.x + alignDx + xMin,
                        textRect.y + line.topY,
                        xMax - xMin,
                        std::max(1.0f, line.lineHeight),
                        selCol,
                        CornerRadius{},
                        &node);
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                }
            }
        }

        // Main SDF text run
        if (!txt.text.empty() || !txt.richSpans.empty()) {
            PagedRenderTraversalState state{};
            state.clipRect = tree.activeClipRect_;
            state.clipActive = tree.activeClipEnabled_;
            state.inheritedOpacity = effOpacity;
            state.m00 = world2D.m00;
            state.m01 = world2D.m01;
            state.m10 = world2D.m10;
            state.m11 = world2D.m11;
            state.tx = world2D.tx;
            state.ty = world2D.ty;
            state.hasPerspective3D = has3D;
            state.blendMode = blend;
            state.world3D = world3D;

            const GradientBrushDesc* fgGrad = nullptr;
            if (!forceSolidShadowColor && txt.fgGradId > 0) {
                fgGrad = store->GradientBrushes().Find(static_cast<std::uint32_t>(txt.fgGradId));
                if (!fgGrad) {
                    fgGrad = GradientBrushRegistry::Instance().Find(static_cast<std::uint32_t>(txt.fgGradId));
                }
            }

            const float textOpacity = effOpacity * std::clamp(txt.fgOpacity, 0.0f, 1.0f);
            const Color fg = UnpackRgba32(txt.fgRgba, textOpacity);
            count += tree.EmitPreparedTextLayoutNodes(
                textRect.x,
                textRect.y,
                txt.fontSize,
                measured,
                fg,
                textOpacity,
                state,
                &node,
                txt.align,
                textRect.width,
                nullptr,
                fgGrad,
                textRect.height,
                forceSolidShadowColor);

            bool hasDecorations = (txt.decorations != 0);
            if (!hasDecorations) {
                for (const PositionedGlyph& pg : measured.glyphs) {
                    if (pg.underline || pg.strikethrough) {
                        hasDecorations = true;
                        break;
                    }
                }
            }
            if (hasDecorations && !measured.lines.empty()) {
                TextLayoutResult justifiedDeco{};
                const TextLayoutResult* decoLayoutPtr = &measured;
                const bool useJustify = (txt.align == TextAlignment::Justify && textRect.width > 0.0f);
                if (useJustify) {
                    justifiedDeco = measured;
                    ApplyTextAlignmentToLayout(justifiedDeco, txt.align, textRect.width);
                    decoLayoutPtr = &justifiedDeco;
                }
                const TextLayoutResult& decoLayout = *decoLayoutPtr;
                const float strokeH = std::max(1.0f, txt.fontSize * 0.07f);
                const bool nodeU = (txt.decorations & 1) != 0;
                const bool nodeS = (txt.decorations & 2) != 0;
                for (const TextLineMetrics& lm : decoLayout.lines) {
                    const float decoDx = useJustify ? 0.0f : lineAlignDx(lm);
                    const std::size_t gEnd = std::min(lm.firstGlyphIndex + lm.glyphCount, decoLayout.glyphs.size());
                    auto emitDecoRun = [&](bool isStrike) {
                        std::size_t k = lm.firstGlyphIndex;
                        while (k < gEnd) {
                            const PositionedGlyph& g0 = decoLayout.glyphs[k];
                            const bool active = isStrike ? (nodeS || g0.strikethrough) : (nodeU || g0.underline);
                            if (!active) {
                                ++k;
                                continue;
                            }
                            const std::uint32_t runRgba = (!forceSolidShadowColor && g0.hasCustomRgba) ? g0.customRgba : txt.fgRgba;
                            const bool runHasCustom = !forceSolidShadowColor && g0.hasCustomRgba;
                            float xStart = g0.penX;
                            float xEnd = g0.penX + g0.advanceX;
                            std::size_t m = k + 1u;
                            while (m < gEnd) {
                                const PositionedGlyph& gm = decoLayout.glyphs[m];
                                const bool mAct = isStrike ? (nodeS || gm.strikethrough) : (nodeU || gm.underline);
                                const bool mCustom = !forceSolidShadowColor && gm.hasCustomRgba;
                                const std::uint32_t mRgba = mCustom ? gm.customRgba : txt.fgRgba;
                                if (!mAct || mCustom != runHasCustom || mRgba != runRgba) {
                                    break;
                                }
                                xEnd = gm.penX + gm.advanceX;
                                ++m;
                            }
                            if (xEnd > xStart + 0.5f) {
                                const float barY = textRect.y + (isStrike
                                    ? (lm.baselineY - std::max(2.0f, lm.ascent * 0.32f))
                                    : (lm.baselineY + std::max(1.0f, lm.descent * 0.35f)));
                                const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                (void)tree.AllocateRoundedRectNode(
                                    textRect.x + decoDx + xStart,
                                    barY,
                                    xEnd - xStart,
                                    strokeH,
                                    UnpackRgba32(runRgba, textOpacity),
                                    CornerRadius{},
                                    &node);
                                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                                count += (endNid - beginNid);
                            }
                            k = m;
                        }
                    };
                    emitDecoRun(false);
                    emitDecoRun(true);
                }
            }
        }

        // Optional caret cursor overlay
        if (txt.showCaret && txt.caretCp >= 0 && HasAlpha(txt.caretRgba)) {
            const auto targetCp = static_cast<std::uint32_t>(txt.caretCp);
            float caretX = textRect.x;
            float caretY = textRect.y;
            float caretH = std::max(1.0f, (measured.lineHeight > 0.0f) ? measured.lineHeight : txt.fontSize * 1.25f);
            if (!measured.lines.empty()) {
                caretX = textRect.x + lineAlignDx(measured.lines.front());
                caretY = textRect.y + measured.lines.front().topY;
                caretH = std::max(1.0f, measured.lines.front().lineHeight);
                bool placed = false;
                for (std::size_t li = 0u; li < measured.lines.size(); ++li) {
                    const TextLineMetrics& line = measured.lines[li];
                    const float alignDx = lineAlignDx(line);
                    const std::size_t gEnd = std::min(line.firstGlyphIndex + line.glyphCount, measured.glyphs.size());
                    if (line.glyphCount == 0u) {
                        const bool isLastLine = (li + 1u == measured.lines.size());
                        const std::uint32_t nextFirstCp = !isLastLine
                            ? measured.lines[li + 1u].firstCodePointIndex
                            : 0xFFFFFFFFu;
                        if (targetCp >= line.firstCodePointIndex && targetCp < nextFirstCp) {
                            caretX = textRect.x + alignDx;
                            caretY = textRect.y + line.topY;
                            caretH = std::max(1.0f, line.lineHeight);
                            placed = true;
                            break;
                        }
                        continue;
                    }
                    for (std::size_t gi = line.firstGlyphIndex; gi < gEnd; ++gi) {
                        const PositionedGlyph& g = measured.glyphs[gi];
                        if (g.sourceCodePointIndex >= targetCp) {
                            caretX = textRect.x + alignDx + g.penX;
                            caretY = textRect.y + line.topY;
                            caretH = std::max(1.0f, line.lineHeight);
                            placed = true;
                            break;
                        }
                    }
                    if (placed) break;
                    if (line.endedByNewline && gEnd > line.firstGlyphIndex) {
                        const PositionedGlyph& endG = measured.glyphs[gEnd - 1u];
                        if (targetCp == endG.sourceCodePointIndex + 1u) {
                            caretX = textRect.x + alignDx + endG.penX + endG.advanceX;
                            caretY = textRect.y + line.topY;
                            caretH = std::max(1.0f, line.lineHeight);
                            placed = true;
                            break;
                        }
                    }
                }
                if (!placed && !measured.glyphs.empty()) {
                    const PositionedGlyph& lastG = measured.glyphs.back();
                    const std::size_t li = std::min<std::size_t>(lastG.lineIndex, measured.lines.size() - 1u);
                    caretX = textRect.x + lineAlignDx(measured.lines[li]) + lastG.penX + lastG.advanceX;
                    caretY = textRect.y + measured.lines[li].topY;
                    caretH = std::max(1.0f, measured.lines[li].lineHeight);
                }
            }
            const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
            (void)tree.AllocateRoundedRectNode(
                caretX,
                caretY,
                1.5f,
                caretH,
                UnpackRgba32(txt.caretRgba, effOpacity),
                CornerRadius{},
                &node);
            const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
            ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
            count += (endNid - beginNid);
        }
        return count;
    }

bool VisualRenderAdapter::RasterizeVisualBrushToEntry(
    UIResourceStore* store,
    const VisualWorld* optWorld,
    const DrawingCommandBuffer* optDrawBuffer,
    VisualNodeId sourceNodeId,
    ImageAtlasEntry& outEntry) {
    if (!store || !optWorld || !sourceNodeId.IsValid()) {
        return false;
    }
    struct VbDepthGuard {
        int& depth;
        explicit VbDepthGuard(int& d) noexcept : depth(d) { ++depth; }
        ~VbDepthGuard() noexcept { --depth; }
    };
    thread_local int sVisualBrushDepth = 0;
    if (sVisualBrushDepth >= 2) {
        return false;
    }
    VbDepthGuard depthGuard(sVisualBrushDepth);

    const VisualNode* srcNode = optWorld->GetNode(sourceNodeId);
    if (!srcNode || srcNode->layout.layoutRect.width <= 0.5f || srcNode->layout.layoutRect.height <= 0.5f) {
        return false;
    }

    const Rect& srcRect = srcNode->layout.layoutRect;
    const float maxDim = std::max(srcRect.width, srcRect.height);
    const float ss = std::clamp(512.0f / std::max(1.0f, maxDim), 1.0f, 2.5f);
    const std::uint32_t texW = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::lround(srcRect.width * ss)), 2u, 512u);
    const std::uint32_t texH = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::lround(srcRect.height * ss)), 2u, 512u);

    PagedRenderTree vbTree;
    vbTree.SetResourceStore(store);
    vbTree.SetRootDpiScale(1.0f);
    EmitNodeRecursive(nullptr, *optWorld, optDrawBuffer, sourceNodeId, 1.0f, vbTree);
    if (vbTree.NodeCount() == 0u) {
        return false;
    }

    Matrix2D invSrc{};
    if (!srcNode->layout.worldTransform.TryInvert(invSrc)) {
        invSrc = Matrix2D::Identity();
    }
    const float sxTex = static_cast<float>(texW) / srcRect.width;
    const float syTex = static_cast<float>(texH) / srcRect.height;
    const Matrix2D toTex = Matrix2D::Multiply(
        Matrix2D{sxTex, 0.0f, 0.0f, syTex, 0.0f, 0.0f},
        Matrix2D::Multiply(Matrix2D::Translation(-srcRect.x, -srcRect.y), invSrc));
    Matrix2D invToTex{};
    if (!toTex.TryInvert(invToTex)) {
        invToTex = Matrix2D::Identity();
    }
    const Matrix4x4 toTex3D = Matrix4x4::FromMatrix2D(toTex);
    const float toTexScale = std::max(
        0.25f,
        0.5f * (std::hypot(toTex.m00, toTex.m01) + std::hypot(toTex.m10, toTex.m11)));

    for (auto& nd : vbTree.nodes_) {
        const Matrix2D origM{nd.m00, nd.m01, nd.m10, nd.m11, nd.baseTx, nd.baseTy};
        const Matrix2D remapped = Matrix2D::Multiply(toTex, origM);
        nd.m00 = remapped.m00;
        nd.m01 = remapped.m01;
        nd.m10 = remapped.m10;
        nd.m11 = remapped.m11;
        nd.baseTx = remapped.tx;
        nd.baseTy = remapped.ty;
        nd.tx = remapped.tx + nd.x * (remapped.m00 - 1.0f) + nd.y * remapped.m01;
        nd.ty = remapped.ty + nd.x * remapped.m10 + nd.y * (remapped.m11 - 1.0f);
        if (nd.hasPerspective3D) {
            vbTree.SetNodeWorldMatrix3D(
                nd,
                Matrix4x4::Multiply(toTex3D, vbTree.GetNodeWorldMatrix3D(nd)));
        }
        const bool isSingleQuadPrimitive =
            (nd.vertexCount == 4u) &&
            (nd.primType != AeroPrimType::SdfTextGlyph) &&
            (nd.primType != AeroPrimType::DynamicMesh);
        if (isSingleQuadPrimitive) {
            vbTree.WriteQuadVertices(nd);
        } else if (nd.pageIndex < vbTree.PageCount()) {
            // Preserve multi-quad / glyph-run / dynamic-mesh vertices instead of overwriting the first quad.
            CommandPage& pg = const_cast<CommandPage&>(vbTree.GetPage(nd.pageIndex));
            const std::size_t vStart = nd.vertexOffsetInPage;
            const std::size_t vEnd = std::min<std::size_t>(
                vStart + nd.vertexCount,
                kVerticesPerCommandPage);
            for (std::size_t vi = vStart; vi < vEnd; ++vi) {
                const Point tp = toTex.TransformPoint(Point{pg.vertices[vi].x, pg.vertices[vi].y});
                pg.vertices[vi].x = tp.x;
                pg.vertices[vi].y = tp.y;
            }
        }
    }

    for (std::size_t pi = 0u; pi < vbTree.PageCount(); ++pi) {
        CommandPage& pg = const_cast<CommandPage&>(vbTree.GetPage(pi));
        if ((pg.header.flags & CommandPageFlag_ScissorClipActive) != 0u) {
            const Rect cr = toTex.TransformRectBounds(
                Rect{pg.header.clipX, pg.header.clipY, pg.header.clipW, pg.header.clipH});
            pg.header.clipX = cr.x;
            pg.header.clipY = cr.y;
            pg.header.clipW = cr.width;
            pg.header.clipH = cr.height;
        }
    }

    for (BlurLayerSpan& span : vbTree.blurLayerSpans_) {
        if (span.clipActive) {
            span.clipRect = toTex.TransformRectBounds(span.clipRect);
        }
        if (span.maskDestRect.width > 0.0f && span.maskDestRect.height > 0.0f) {
            span.maskDestRect = toTex.TransformRectBounds(span.maskDestRect);
        }
        span.worldScale *= toTexScale;
        span.opacityMaskInvWorld2D = Matrix2D::Multiply(span.opacityMaskInvWorld2D, invToTex);
    }

    std::uint64_t vbCacheKey = 14695981039346656037ULL;
    auto mixU64 = [&](std::uint64_t v) noexcept {
        vbCacheKey ^= v;
        vbCacheKey *= 1099511628211ULL;
    };
    mixU64(optWorld->WorldInstanceId());
    mixU64((static_cast<std::uint64_t>(sourceNodeId.generation) << 32u) |
           static_cast<std::uint64_t>(sourceNodeId.index));
    mixU64((static_cast<std::uint64_t>(texW) << 32u) | static_cast<std::uint64_t>(texH));

    std::uint64_t vbContentHash = 14695981039346656037ULL;
    auto mixBytes = [&](const void* ptr, std::size_t len) noexcept {
        const auto* bytes = static_cast<const std::uint8_t*>(ptr);
        for (std::size_t i = 0u; i < len; ++i) {
            vbContentHash ^= static_cast<std::uint64_t>(bytes[i]);
            vbContentHash *= 1099511628211ULL;
        }
    };
    auto mixVal = [&](std::uint64_t v) noexcept {
        vbContentHash ^= v;
        vbContentHash *= 1099511628211ULL;
    };
    mixVal((static_cast<std::uint64_t>(texW) << 32u) | static_cast<std::uint64_t>(texH));
    mixVal(static_cast<std::uint64_t>(vbTree.PageCount()));
    for (std::size_t pi = 0u; pi < vbTree.PageCount(); ++pi) {
        const CommandPage& pg = vbTree.GetPage(pi);
        const std::uint32_t vCnt = std::min<std::uint32_t>(
            pg.header.vertexCount,
            static_cast<std::uint32_t>(kVerticesPerCommandPage));
        mixVal((static_cast<std::uint64_t>(pg.header.flags) << 32u) | pg.header.textureId);
        mixVal((static_cast<std::uint64_t>(pg.header.blendMode) << 32u) | pg.header.customBrushId);
        if ((pg.header.flags & CommandPageFlag_ScissorClipActive) != 0u) {
            mixBytes(&pg.header.clipX, sizeof(float) * 4u);
        }
        if ((pg.header.flags & CommandPageFlag_UsesImageTexture) != 0u) {
            mixVal(store->Images().GetTextureSlotRevision(pg.header.textureId));
        }
        if (vCnt > 0u) {
            mixBytes(pg.vertices.data(), static_cast<std::size_t>(vCnt) * sizeof(AeroVertex));
            if (vbTree.HasAnyPerspective3D()) {
                if (const float* cw = vbTree.PageVertexClipW(pi)) {
                    mixBytes(cw, static_cast<std::size_t>(vCnt) * sizeof(float));
                }
            }
        }
    }
    for (const RenderNodeDescriptor& nd : vbTree.nodes_) {
        if (nd.gradientBrushId > 0u) {
            GradientEvalPod gpod{};
            if (store->GradientBrushes().TryGetEvalPod(nd.gradientBrushId, gpod)) {
                mixVal(nd.gradientBrushId);
                mixBytes(&gpod, sizeof(GradientEvalPod));
            }
        }
    }
    if (!vbTree.blurLayerSpans_.empty()) {
        mixBytes(vbTree.blurLayerSpans_.data(), vbTree.blurLayerSpans_.size() * sizeof(BlurLayerSpan));
    }
    if (store->Images().TryLookupVisualBrushSlot(vbCacheKey, vbContentHash, outEntry)) {
        return true;
    }

    std::vector<std::uint8_t> vbPixels;
    ZeroCopyGpuStream::RasterizeTreeToRgba8(
        vbTree, texW, texH, vbPixels, Color{0.0f, 0.0f, 0.0f, 0.0f});
    const std::size_t nPx = static_cast<std::size_t>(texW) * texH;
    if (vbPixels.size() < nPx * 4u) {
        return false;
    }
    for (std::size_t p = 0u; p < nPx; ++p) {
        std::uint8_t* px = vbPixels.data() + p * 4u;
        const std::uint8_t a = px[3];
        if (a > 0u && a < 255u) {
            const float invA = 255.0f / static_cast<float>(a);
            px[0] = static_cast<std::uint8_t>(std::clamp(static_cast<float>(px[0]) * invA + 0.5f, 0.0f, 255.0f));
            px[1] = static_cast<std::uint8_t>(std::clamp(static_cast<float>(px[1]) * invA + 0.5f, 0.0f, 255.0f));
            px[2] = static_cast<std::uint8_t>(std::clamp(static_cast<float>(px[2]) * invA + 0.5f, 0.0f, 255.0f));
        }
    }

    return store->Images().RegisterOrUpdateVisualBrushSlot(
        vbCacheKey, texW, texH, std::move(vbPixels), outEntry, vbContentHash, true);
}

std::size_t VisualRenderAdapter::EmitImageVisual(
    PagedRenderTree& tree,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend,
    const VisualWorld* optWorld,
    const DrawingCommandBuffer* optDrawBuffer) {
    const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
    const VisualImageData& img = node.Image();
    if (!img.HasSource() || !HasAlpha(img.tintRgba) ||
        rect.width <= 0.0f || rect.height <= 0.0f) {
        return 0u;
    }
    UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
    ImageAtlasEntry vbTempEntry{};
    const ImageAtlasEntry* entry = nullptr;
    if (img.visualBrushSource.IsValid() && optWorld != nullptr) {
        if (RasterizeVisualBrushToEntry(store, optWorld, optDrawBuffer, img.visualBrushSource, vbTempEntry)) {
            entry = &vbTempEntry;
        }
    }
    if (!entry && img.plasma.active && tree.UseGpuCustomShaders()) {
        const float vw = std::clamp(img.plasma.vw, 32.0f, 512.0f);
        const float vh = std::clamp(img.plasma.vh, 16.0f, 512.0f);
        Rect cellRect = rect;
        if (img.hasExplicitViewport) {
            cellRect = img.viewportAbsolute
                ? Rect{rect.x + img.viewportX, rect.y + img.viewportY,
                       std::max(1e-4f, img.viewportW), std::max(1e-4f, img.viewportH)}
                : Rect{rect.x + img.viewportX * rect.width, rect.y + img.viewportY * rect.height,
                       std::max(1e-4f, img.viewportW * rect.width), std::max(1e-4f, img.viewportH * rect.height)};
        }
        const ImageStretchPlacement place = ComputeImageStretchPlacement(
            cellRect, vw, vh, img.stretch, img.stretchDir, 0.0f, 0.0f, 1.0f, 1.0f);
        if (!place.valid || place.destRect.width <= 1e-6f || place.destRect.height <= 1e-6f) {
            return 0u;
        }
        struct PlasmaUserParamsCB {
            float sx, sy, timeSec, seed;
            float baseR, baseG, baseB, baseA;
            float vw, vh, tileWrap, hasMask;
            float uvOffX, uvOffY, uvScaleX, uvScaleY;
        };
        static_assert(sizeof(PlasmaUserParamsCB) == 64u, "PlasmaUserParamsCB must be 64 bytes.");
        const std::uint32_t rgba = (img.plasma.colorRgba == 0u) ? 0xFFFFBC01u : img.plasma.colorRgba;
        constexpr float kInv255 = 1.0f / 255.0f;
        PlasmaUserParamsCB cb{};
        cb.sx = std::max(4.0f, img.plasma.sx);
        cb.sy = std::max(4.0f, img.plasma.sy);
        cb.timeSec = img.plasma.timeSec;
        cb.seed = img.plasma.seed;
        cb.baseR = static_cast<float>(rgba & 0xFFu) * kInv255;
        cb.baseG = static_cast<float>((rgba >> 8u) & 0xFFu) * kInv255;
        cb.baseB = static_cast<float>((rgba >> 16u) & 0xFFu) * kInv255;
        cb.baseA = static_cast<float>((rgba >> 24u) & 0xFFu) * kInv255;
        cb.vw = vw;
        cb.vh = vh;
        cb.tileWrap = img.tileWrap ? 1.0f : 0.0f;
        cb.hasMask = 0.0f;
        cb.uvOffX = (rect.x - place.destRect.x) / place.destRect.width;
        cb.uvOffY = (rect.y - place.destRect.y) / place.destRect.height;
        cb.uvScaleX = rect.width / place.destRect.width;
        cb.uvScaleY = rect.height / place.destRect.height;
        const Color tintedColor = UnpackRgba32(img.tintRgba, effOpacity);
        const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
        (void)tree.AllocateCustomBrushNode(
            rect.x, rect.y, rect.width, rect.height,
            0.0f, 0.0f, 1.0f, 1.0f,
            tintedColor, 1.0f, &node,
            kBuiltinPlasmaShaderKey, &cb, static_cast<std::uint8_t>(sizeof(cb)), 0u, 0u);
        const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
        ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
        return endNid - beginNid;
    }
    if (!entry && img.plasma.active) {
        PlasmaRenderParams p{};
        p.sx = img.plasma.sx;
        p.sy = img.plasma.sy;
        p.timeSec = img.plasma.timeSec;
        p.seed = img.plasma.seed;
        p.vw = img.plasma.vw;
        p.vh = img.plasma.vh;
        p.colorRgba = img.plasma.colorRgba;
        entry = store->Images().LoadOrGetPlasma(p);
    }
    if (!entry && !img.uri.empty()) {
        entry = store->Images().LoadOrGet(img.uri);
    }
    if (!entry || entry->width == 0u || entry->height == 0u) {
        return 0u;
    }
    const float imgW = static_cast<float>(entry->width);
    const float imgH = static_cast<float>(entry->height);
    const float vx = std::clamp(img.viewboxX, 0.0f, 0.9999f);
    const float vy = std::clamp(img.viewboxY, 0.0f, 0.9999f);
    const float vw = std::clamp(img.viewboxW, 1e-4f, 1.0f - vx);
    const float vh = std::clamp(img.viewboxH, 1e-4f, 1.0f - vy);
    const float vbW = imgW * vw;
    const float vbH = imgH * vh;
    if (vbW <= 0.0f || vbH <= 0.0f) {
        return 0u;
    }

    Rect cellRect = rect;
    if (img.hasExplicitViewport) {
        if (img.viewportAbsolute) {
            cellRect = Rect{
                rect.x + img.viewportX,
                rect.y + img.viewportY,
                std::max(1e-4f, img.viewportW),
                std::max(1e-4f, img.viewportH)};
        } else {
            cellRect = Rect{
                rect.x + img.viewportX * rect.width,
                rect.y + img.viewportY * rect.height,
                std::max(1e-4f, img.viewportW * rect.width),
                std::max(1e-4f, img.viewportH * rect.height)};
        }
    }

    float sx = 1.0f;
    float sy = 1.0f;
    switch (img.stretch) {
        case Stretch::None:
            sx = 1.0f;
            sy = 1.0f;
            break;
        case Stretch::Fill:
            sx = cellRect.width / vbW;
            sy = cellRect.height / vbH;
            break;
        case Stretch::Uniform: {
            const float s = std::min(cellRect.width / vbW, cellRect.height / vbH);
            sx = s;
            sy = s;
            break;
        }
        case Stretch::UniformToFill: {
            const float s = std::max(cellRect.width / vbW, cellRect.height / vbH);
            sx = s;
            sy = s;
            break;
        }
    }
    if (img.stretch != Stretch::None) {
        if (img.stretchDir == StretchDirection::UpOnly) {
            sx = std::max(1.0f, sx);
            sy = std::max(1.0f, sy);
        } else if (img.stretchDir == StretchDirection::DownOnly) {
            sx = std::min(1.0f, sx);
            sy = std::min(1.0f, sy);
        }
    }

    // Map the Viewbox rectangle into cellRect, then clip/tile into rect
    const float placedVbW = vbW * sx;
    const float placedVbH = vbH * sy;
    const float alignFx = (img.alignX == 0u) ? 0.0f : ((img.alignX == 2u) ? 1.0f : 0.5f);
    const float alignFy = (img.alignY == 0u) ? 0.0f : ((img.alignY == 2u) ? 1.0f : 0.5f);
    const float placedVbX = cellRect.x + (cellRect.width - placedVbW) * alignFx;
    const float placedVbY = cellRect.y + (cellRect.height - placedVbH) * alignFy;
    const float imgX0 = placedVbX - (vx * imgW) * sx;
    const float imgY0 = placedVbY - (vy * imgH) * sy;
    const float fullImgW = std::max(1e-4f, imgW * sx);
    const float fullImgH = std::max(1e-4f, imgH * sy);

    const bool hasCustomViewbox = (vx > 1e-4f || vy > 1e-4f || vw < 0.9999f || vh < 0.9999f) &&
                                  img.visualBrushSource.IsValid();
    const float clipBaseX0 = hasCustomViewbox ? std::max(rect.x, placedVbX) : rect.x;
    const float clipBaseY0 = hasCustomViewbox ? std::max(rect.y, placedVbY) : rect.y;
    const float clipBaseX1 = hasCustomViewbox ? std::min(rect.x + rect.width, placedVbX + placedVbW) : (rect.x + rect.width);
    const float clipBaseY1 = hasCustomViewbox ? std::min(rect.y + rect.height, placedVbY + placedVbH) : (rect.y + rect.height);

    const float ix0 = std::max(clipBaseX0, imgX0);
    const float iy0 = std::max(clipBaseY0, imgY0);
    const float ix1 = std::min(clipBaseX1, imgX0 + fullImgW);
    const float iy1 = std::min(clipBaseY1, imgY0 + fullImgH);
    if (ix1 <= ix0 || iy1 <= iy0) {
        return 0u;
    }

    const float srcU0 = std::clamp((ix0 - imgX0) / fullImgW, 0.0f, 1.0f);
    const float srcU1 = std::clamp((ix1 - imgX0) / fullImgW, 0.0f, 1.0f);
    const float srcV0 = std::clamp((iy0 - imgY0) / fullImgH, 0.0f, 1.0f);
    const float srcV1 = std::clamp((iy1 - imgY0) / fullImgH, 0.0f, 1.0f);
    const float spanU = entry->u1 - entry->u0;
    const float spanV = entry->v1 - entry->v0;
    const bool flipRtlImg = node.layout.effectiveRtl && (node.kind == VisualKind::Box);
    const Color tintedColor = UnpackRgba32(img.tintRgba, effOpacity);

    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
    const float effTileW = img.hasExplicitViewport ? cellRect.width : placedVbW;
    const float effTileH = img.hasExplicitViewport ? cellRect.height : placedVbH;
    const float origX = img.hasExplicitViewport ? cellRect.x : placedVbX;
    const float origY = img.hasExplicitViewport ? cellRect.y : placedVbY;
    const bool needsTileRepeat = img.tileWrap && effTileW >= 1.0f && effTileH >= 1.0f &&
        (effTileW < rect.width - 0.5f || effTileH < rect.height - 0.5f ||
         origX > rect.x + 0.5f || origY > rect.y + 0.5f ||
         origX + effTileW < rect.x + rect.width - 0.5f ||
         origY + effTileH < rect.y + rect.height - 0.5f);
    if (needsTileRepeat) {
        const float tileW = effTileW;
        const float tileH = effTileH;
        const int cStart = static_cast<int>(std::floor((rect.x - origX) / tileW));
        const int cEnd = static_cast<int>(std::ceil((rect.x + rect.width - origX) / tileW));
        const int rStart = static_cast<int>(std::floor((rect.y - origY) / tileH));
        const int rEnd = static_cast<int>(std::ceil((rect.y + rect.height - origY) / tileH));
        const int cols = std::max(0, cEnd - cStart);
        const int rows = std::max(0, rEnd - rStart);
        if (cols > 0 && rows > 0 && cols * rows <= 256) {
            const float subOffX = placedVbX - origX;
            const float subOffY = placedVbY - origY;
            const float safeVbW = std::max(1e-4f, placedVbW);
            const float safeVbH = std::max(1e-4f, placedVbH);
            for (int r = rStart; r < rEnd; ++r) {
                const float cellY0 = origY + static_cast<float>(r) * tileH;
                const float subY0 = cellY0 + subOffY;
                const float drawY0 = std::max(rect.y, std::max(cellY0, subY0));
                const float drawY1 = std::min(
                    rect.y + rect.height,
                    std::min(cellY0 + tileH, subY0 + placedVbH));
                if (drawY1 <= drawY0) continue;
                const float tv0 = vy + ((drawY0 - subY0) / safeVbH) * vh;
                const float tv1 = vy + ((drawY1 - subY0) / safeVbH) * vh;
                for (int c = cStart; c < cEnd; ++c) {
                    const float cellX0 = origX + static_cast<float>(c) * tileW;
                    const float subX0 = cellX0 + subOffX;
                    const float drawX0 = std::max(rect.x, std::max(cellX0, subX0));
                    const float drawX1 = std::min(
                        rect.x + rect.width,
                        std::min(cellX0 + tileW, subX0 + placedVbW));
                    if (drawX1 <= drawX0) continue;
                    const float tu0 = vx + ((drawX0 - subX0) / safeVbW) * vw;
                    const float tu1 = vx + ((drawX1 - subX0) / safeVbW) * vw;
                    const float fu0 = entry->u0 + (flipRtlImg ? tu1 : tu0) * spanU;
                    const float fu1 = entry->u0 + (flipRtlImg ? tu0 : tu1) * spanU;
                    (void)tree.AllocateTexturedNode(
                        drawX0,
                        drawY0,
                        drawX1 - drawX0,
                        drawY1 - drawY0,
                        fu0,
                        entry->v0 + tv0 * spanV,
                        fu1,
                        entry->v0 + tv1 * spanV,
                        tintedColor,
                        1.0f,
                        &node,
                        entry->textureId);
                }
            }
            const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
            ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
            return endNid - beginNid;
        }
    }

    const float finalU0 = entry->u0 + (flipRtlImg ? srcU1 : srcU0) * spanU;
    const float finalU1 = entry->u0 + (flipRtlImg ? srcU0 : srcU1) * spanU;
    (void)tree.AllocateTexturedNode(
        ix0,
        iy0,
        ix1 - ix0,
        iy1 - iy0,
        finalU0,
        entry->v0 + srcV0 * spanV,
        finalU1,
        entry->v0 + srcV1 * spanV,
        tintedColor,
        1.0f,
        &node,
        entry->textureId);
    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
    return endNid - beginNid;
}

std::size_t VisualRenderAdapter::EmitVectorVisual(
        PagedRenderTree& tree,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend,
        const VisualWorld* optWorld,
        const DrawingCommandBuffer* optDrawBuffer) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        std::size_t count = 0u;
        const VisualVectorData& vec = node.Vector();
        const VisualImageData& fillImg = node.Image();
        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
        auto resolveFillEntry = [&](ImageAtlasEntry& outEntry) -> bool {
            if (fillImg.visualBrushSource.IsValid() && optWorld != nullptr) {
                return RasterizeVisualBrushToEntry(
                    store, optWorld, optDrawBuffer, fillImg.visualBrushSource, outEntry);
            }
            if (fillImg.plasma.active) {
                PlasmaRenderParams p{};
                p.sx = fillImg.plasma.sx;
                p.sy = fillImg.plasma.sy;
                p.timeSec = fillImg.plasma.timeSec;
                p.seed = fillImg.plasma.seed;
                p.vw = fillImg.plasma.vw;
                p.vh = fillImg.plasma.vh;
                p.colorRgba = fillImg.plasma.colorRgba;
                if (const ImageAtlasEntry* loaded = store->Images().LoadOrGetPlasma(p)) {
                    outEntry = *loaded;
                    return (outEntry.width > 0u && outEntry.height > 0u);
                }
            } else if (!fillImg.uri.empty()) {
                if (const ImageAtlasEntry* loaded = store->Images().LoadOrGet(fillImg.uri)) {
                    outEntry = *loaded;
                    return (outEntry.width > 0u && outEntry.height > 0u);
                }
            }
            return false;
        };
        auto computeFillCellRect = [&]() -> Rect {
            if (!fillImg.hasExplicitViewport) {
                return rect;
            }
            return fillImg.viewportAbsolute
                ? Rect{rect.x + fillImg.viewportX, rect.y + fillImg.viewportY,
                       std::max(1e-4f, fillImg.viewportW), std::max(1e-4f, fillImg.viewportH)}
                : Rect{rect.x + fillImg.viewportX * rect.width, rect.y + fillImg.viewportY * rect.height,
                       std::max(1e-4f, fillImg.viewportW * rect.width), std::max(1e-4f, fillImg.viewportH * rect.height)};
        };

        switch (vec.shapeKind) {
            case VectorShapeKind::SvgPath: {
                const float effFillOp = std::clamp(effOpacity * vec.fillOpacity, 0.0f, 1.0f);
                const bool hasImageFill = fillImg.HasSource() &&
                                          effFillOp > 0.001f &&
                                          rect.width > 0.0f && rect.height > 0.0f;
                if (hasImageFill) {
                    if (fillImg.plasma.active && tree.UseGpuCustomShaders() && !vec.pathOrParams.empty()) {
                        if (!vec.svgBoundsCached) {
                            vec.cachedPathHash = ComputeSvgPathHash(vec.pathOrParams);
                            vec.cachedSvgBounds = MeasureSvgPathBounds(vec.pathOrParams);
                            vec.svgBoundsCached = true;
                        }
                        const Rect rawBounds = vec.cachedSvgBounds;
                        Rect fitted = rect;
                        if (rawBounds.width > 0.0f && rawBounds.height > 0.0f) {
                            fitted = (vec.stretch == Stretch::None)
                                ? Rect{rect.x + rawBounds.x, rect.y + rawBounds.y, rawBounds.width, rawBounds.height}
                                : ComputeStretchedBox(rect, rawBounds.width, rawBounds.height, vec.stretch);
                        }
                        const Rect imgCellRect = computeFillCellRect();
                        const float dpi = std::max(0.25f, tree.RootDpiScale());
                        const float sx = std::max(0.25f, std::hypot(world2D.m00, world2D.m01) * dpi);
                        const float sy = std::max(0.25f, std::hypot(world2D.m10, world2D.m11) * dpi);
                        const std::uint32_t innerW = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(fitted.width * sx)), 1u, 2048u);
                        const std::uint32_t innerH = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(fitted.height * sy)), 1u, 2048u);
                        RasterizedPathMaskEntry maskEntry{};
                        if (store->GetOrRasterizePathMask(
                                vec.cachedPathHash, vec.pathOrParams, rawBounds,
                                innerW, innerH, 1u, maskEntry) &&
                            maskEntry.textureId > 0u) {
                            const float vw = std::clamp(fillImg.plasma.vw, 32.0f, 512.0f);
                            const float vh = std::clamp(fillImg.plasma.vh, 16.0f, 512.0f);
                            const ImageStretchPlacement place = ComputeImageStretchPlacement(
                                imgCellRect, vw, vh, fillImg.stretch, StretchDirection::Both,
                                0.0f, 0.0f, 1.0f, 1.0f);
                            if (place.valid && place.destRect.width > 1e-6f && place.destRect.height > 1e-6f) {
                                struct PlasmaUserParamsCB {
                                    float sx, sy, timeSec, seed;
                                    float baseR, baseG, baseB, baseA;
                                    float vw, vh, tileWrap, hasMask;
                                    float uvOffX, uvOffY, uvScaleX, uvScaleY;
                                };
                                const std::uint32_t rgba = (fillImg.plasma.colorRgba == 0u) ? 0xFFFFBC01u : fillImg.plasma.colorRgba;
                                constexpr float kInv255 = 1.0f / 255.0f;
                                PlasmaUserParamsCB cb{};
                                cb.sx = std::max(4.0f, fillImg.plasma.sx);
                                cb.sy = std::max(4.0f, fillImg.plasma.sy);
                                cb.timeSec = fillImg.plasma.timeSec;
                                cb.seed = fillImg.plasma.seed;
                                cb.baseR = static_cast<float>(rgba & 0xFFu) * kInv255;
                                cb.baseG = static_cast<float>((rgba >> 8u) & 0xFFu) * kInv255;
                                cb.baseB = static_cast<float>((rgba >> 16u) & 0xFFu) * kInv255;
                                cb.baseA = static_cast<float>((rgba >> 24u) & 0xFFu) * kInv255;
                                cb.vw = vw;
                                cb.vh = vh;
                                cb.tileWrap = fillImg.tileWrap ? 1.0f : 0.0f;
                                cb.hasMask = 1.0f;
                                cb.uvOffX = (fitted.x - place.destRect.x) / place.destRect.width;
                                cb.uvOffY = (fitted.y - place.destRect.y) / place.destRect.height;
                                cb.uvScaleX = fitted.width / place.destRect.width;
                                cb.uvScaleY = fitted.height / place.destRect.height;
                                const Color tintCol = (fillImg.tintRgba != 0u)
                                    ? UnpackRgba32(fillImg.tintRgba, effFillOp)
                                    : Color{1.0f, 1.0f, 1.0f, effFillOp};
                                const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                (void)tree.AllocateCustomBrushNode(
                                    fitted.x, fitted.y, fitted.width, fitted.height,
                                    maskEntry.u0, maskEntry.v0, maskEntry.u1, maskEntry.v1,
                                    tintCol, 1.0f, &node,
                                    kBuiltinPlasmaShaderKey, &cb, static_cast<std::uint8_t>(sizeof(cb)),
                                    maskEntry.textureId, 0u);
                                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                                count += (endNid - beginNid);
                            }
                        } else {
                            count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                        }
                    } else {
                    ImageAtlasEntry fillEntry{};
                    if (!vec.pathOrParams.empty() && resolveFillEntry(fillEntry)) {
                        if (!vec.svgBoundsCached) {
                            vec.cachedPathHash = ComputeSvgPathHash(vec.pathOrParams);
                            vec.cachedSvgBounds = MeasureSvgPathBounds(vec.pathOrParams);
                            vec.svgBoundsCached = true;
                        }
                        const Rect rawBounds = vec.cachedSvgBounds;
                        Rect fitted = rect;
                        if (rawBounds.width > 0.0f && rawBounds.height > 0.0f) {
                            fitted = (vec.stretch == Stretch::None)
                                ? Rect{rect.x + rawBounds.x, rect.y + rawBounds.y, rawBounds.width, rawBounds.height}
                                : ComputeStretchedBox(rect, rawBounds.width, rawBounds.height, vec.stretch);
                        }
                        const Rect imgCellRect = computeFillCellRect();
                        const float dpi = std::max(0.25f, tree.RootDpiScale());
                        const float sx = std::max(0.25f, std::hypot(world2D.m00, world2D.m01) * dpi);
                        const float sy = std::max(0.25f, std::hypot(world2D.m10, world2D.m11) * dpi);
                        const std::uint32_t innerW = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(fitted.width * sx)), 1u, 2048u);
                        const std::uint32_t innerH = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(fitted.height * sy)), 1u, 2048u);
                        RasterizedPathMaskEntry maskedEntry{};
                        if (CompositeMaskedPathTexture(
                                *store, store->Images(),
                                vec.cachedPathHash, vec.pathOrParams, rawBounds,
                                imgCellRect, fitted, innerW, innerH, 1u,
                                fillEntry, fillImg.stretch, fillImg.tintRgba, fillImg.tileWrap, maskedEntry) &&
                            maskedEntry.textureId > 0u) {
                            const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                            (void)tree.AllocateTexturedNode(
                                fitted.x, fitted.y, fitted.width, fitted.height,
                                maskedEntry.u0, maskedEntry.v0, maskedEntry.u1, maskedEntry.v1,
                                Color{1.0f, 1.0f, 1.0f, effFillOp}, 1.0f, &node, maskedEntry.textureId);
                            const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                            ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                            count += (endNid - beginNid);
                        } else {
                            count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                        }
                    } else {
                        count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                    }
                    }
                }
                count += EmitSvgPathPrimitive(
                    tree,
                    rect,
                    vec.pathOrParams,
                    hasImageFill ? 0u : vec.fillRgba,
                    hasImageFill ? -1 : vec.fillGradId,
                    vec.strokeRgba,
                    vec.strokeGradId,
                    vec.strokeWidth,
                    vec.stretch,
                    vec.trimStart,
                    vec.trimEnd,
                    effOpacity,
                    &node,
                    world2D,
                    world3D,
                    has3D,
                    blend,
                    vec.fillOpacity,
                    vec.strokeOpacity,
                    &vec);
                break;
            }

            case VectorShapeKind::Ellipse: {
                const float effFillOp = std::clamp(effOpacity * vec.fillOpacity, 0.0f, 1.0f);
                const float effStrokeOp = std::clamp(effOpacity * vec.strokeOpacity, 0.0f, 1.0f);
                const bool hasImageFill = fillImg.HasSource() &&
                                          effFillOp > 0.001f &&
                                          rect.width > 0.0f && rect.height > 0.0f;
                const bool hasFill = (HasAlpha(vec.fillRgba) || vec.fillGradId > 0) && effFillOp > 0.001f;
                if (hasImageFill) {
                    static constexpr std::string_view kUnitCirclePath =
                        "M 0.5,0 A 0.5,0.5 0 1 1 0.5,1 A 0.5,0.5 0 1 1 0.5,0 Z";
                    static const std::uint64_t kUnitCircleHash = ComputeSvgPathHash(kUnitCirclePath);
                    static constexpr Rect kUnitCircleBounds{0.0f, 0.0f, 1.0f, 1.0f};
                    if (fillImg.plasma.active && tree.UseGpuCustomShaders()) {
                        const Rect imgCellRect = computeFillCellRect();
                        const float dpi = std::max(0.25f, tree.RootDpiScale());
                        const float sx = std::max(0.25f, std::hypot(world2D.m00, world2D.m01) * dpi);
                        const float sy = std::max(0.25f, std::hypot(world2D.m10, world2D.m11) * dpi);
                        const std::uint32_t innerW = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(rect.width * sx)), 1u, 2048u);
                        const std::uint32_t innerH = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(rect.height * sy)), 1u, 2048u);
                        RasterizedPathMaskEntry maskEntry{};
                        if (store->GetOrRasterizePathMask(
                                kUnitCircleHash, kUnitCirclePath, kUnitCircleBounds,
                                innerW, innerH, 1u, maskEntry) &&
                            maskEntry.textureId > 0u) {
                            const float vw = std::clamp(fillImg.plasma.vw, 32.0f, 512.0f);
                            const float vh = std::clamp(fillImg.plasma.vh, 16.0f, 512.0f);
                            const ImageStretchPlacement place = ComputeImageStretchPlacement(
                                imgCellRect, vw, vh, fillImg.stretch, StretchDirection::Both,
                                0.0f, 0.0f, 1.0f, 1.0f);
                            if (place.valid && place.destRect.width > 1e-6f && place.destRect.height > 1e-6f) {
                                struct PlasmaUserParamsCB {
                                    float sx, sy, timeSec, seed;
                                    float baseR, baseG, baseB, baseA;
                                    float vw, vh, tileWrap, hasMask;
                                    float uvOffX, uvOffY, uvScaleX, uvScaleY;
                                };
                                const std::uint32_t rgba = (fillImg.plasma.colorRgba == 0u) ? 0xFFFFBC01u : fillImg.plasma.colorRgba;
                                constexpr float kInv255 = 1.0f / 255.0f;
                                PlasmaUserParamsCB cb{};
                                cb.sx = std::max(4.0f, fillImg.plasma.sx);
                                cb.sy = std::max(4.0f, fillImg.plasma.sy);
                                cb.timeSec = fillImg.plasma.timeSec;
                                cb.seed = fillImg.plasma.seed;
                                cb.baseR = static_cast<float>(rgba & 0xFFu) * kInv255;
                                cb.baseG = static_cast<float>((rgba >> 8u) & 0xFFu) * kInv255;
                                cb.baseB = static_cast<float>((rgba >> 16u) & 0xFFu) * kInv255;
                                cb.baseA = static_cast<float>((rgba >> 24u) & 0xFFu) * kInv255;
                                cb.vw = vw;
                                cb.vh = vh;
                                cb.tileWrap = fillImg.tileWrap ? 1.0f : 0.0f;
                                cb.hasMask = 1.0f;
                                cb.uvOffX = (rect.x - place.destRect.x) / place.destRect.width;
                                cb.uvOffY = (rect.y - place.destRect.y) / place.destRect.height;
                                cb.uvScaleX = rect.width / place.destRect.width;
                                cb.uvScaleY = rect.height / place.destRect.height;
                                const Color tintCol = (fillImg.tintRgba != 0u)
                                    ? UnpackRgba32(fillImg.tintRgba, effFillOp)
                                    : Color{1.0f, 1.0f, 1.0f, effFillOp};
                                const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                (void)tree.AllocateCustomBrushNode(
                                    rect.x, rect.y, rect.width, rect.height,
                                    maskEntry.u0, maskEntry.v0, maskEntry.u1, maskEntry.v1,
                                    tintCol, 1.0f, &node,
                                    kBuiltinPlasmaShaderKey, &cb, static_cast<std::uint8_t>(sizeof(cb)),
                                    maskEntry.textureId, 0u);
                                const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                                ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                                count += (endNid - beginNid);
                            }
                        } else {
                            count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                        }
                    } else {
                    ImageAtlasEntry fillEntry{};
                    if (resolveFillEntry(fillEntry)) {
                        const Rect imgCellRect = computeFillCellRect();
                        const float dpi = std::max(0.25f, tree.RootDpiScale());
                        const float sx = std::max(0.25f, std::hypot(world2D.m00, world2D.m01) * dpi);
                        const float sy = std::max(0.25f, std::hypot(world2D.m10, world2D.m11) * dpi);
                        const std::uint32_t innerW = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(rect.width * sx)), 1u, 2048u);
                        const std::uint32_t innerH = std::clamp<std::uint32_t>(
                            static_cast<std::uint32_t>(std::lround(rect.height * sy)), 1u, 2048u);
                        RasterizedPathMaskEntry maskedEntry{};
                        if (CompositeMaskedPathTexture(
                                *store, store->Images(),
                                kUnitCircleHash, kUnitCirclePath, kUnitCircleBounds,
                                imgCellRect, rect, innerW, innerH, 1u,
                                fillEntry, fillImg.stretch, fillImg.tintRgba, fillImg.tileWrap, maskedEntry) &&
                            maskedEntry.textureId > 0u) {
                            const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                            (void)tree.AllocateTexturedNode(
                                rect.x, rect.y, rect.width, rect.height,
                                maskedEntry.u0, maskedEntry.v0, maskedEntry.u1, maskedEntry.v1,
                                Color{1.0f, 1.0f, 1.0f, effFillOp}, 1.0f, &node, maskedEntry.textureId);
                            const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                            ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                            count += (endNid - beginNid);
                        } else {
                            count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                        }
                    } else {
                        count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                    }
                    }
                } else if (hasFill) {
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    if (vec.fillGradId > 0) {
                        const Color tint{1.0f, 1.0f, 1.0f, effFillOp};
                        (void)tree.AllocateGradientRoundedRectNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            static_cast<std::uint32_t>(vec.fillGradId),
                            CornerRadius{},
                            true,
                            tint,
                            1.0f,
                            &node);
                    } else {
                        (void)tree.AllocateEllipseNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            UnpackRgba32(vec.fillRgba, effFillOp),
                            0.0f,
                            false,
                            1.0f,
                            &node);
                    }
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                }
                if ((HasAlpha(vec.strokeRgba) || vec.strokeGradId > 0) &&
                    vec.strokeWidth > 0.0f &&
                    effStrokeOp > 0.001f) {
                    const Color strokeCol = (vec.strokeGradId > 0)
                        ? Color{1.0f, 1.0f, 1.0f, effStrokeOp}
                        : UnpackRgba32(vec.strokeRgba, effStrokeOp);
                    const bool trimmed = (vec.trimStart > 0.001f) || (vec.trimEnd < 0.999f);
                    if (trimmed && (vec.trimEnd <= vec.trimStart + 0.0005f || rect.width <= 1.0f || rect.height <= 1.0f)) {
                        // Fully trimmed or degenerate trimmed arc: emit nothing.
                    } else if ((trimmed || !vec.dashArray.empty()) && rect.width > 1.0f && rect.height > 1.0f) {
                        constexpr int kEllipseSegs = 96;
                        const float cx = rect.x + rect.width * 0.5f;
                        const float cy = rect.y + rect.height * 0.5f;
                        const float rx = std::max(0.5f, (rect.width - vec.strokeWidth) * 0.5f);
                        const float ry = std::max(0.5f, (rect.height - vec.strokeWidth) * 0.5f);
                        std::vector<Point> ringPts;
                        ringPts.reserve(static_cast<std::size_t>(kEllipseSegs + 1));
                        for (int s = 0; s <= kEllipseSegs; ++s) {
                            const float ang = (static_cast<float>(s) / static_cast<float>(kEllipseSegs)) * 6.28318530718f;
                            ringPts.push_back(Point{cx + std::cos(ang) * rx, cy + std::sin(ang) * ry});
                        }
                        const std::vector<Point> finalPts = trimmed
                            ? TrimPolylineRange(ringPts, vec.trimStart, vec.trimEnd)
                            : ringPts;
                        if (!vec.dashArray.empty()) {
                            count += EmitDashedPolylinePoints(
                                tree, finalPts, vec.dashArray, vec.dashCap,
                                vec.strokeWidth, strokeCol, vec.strokeGradId, &node, world2D, world3D, has3D, blend);
                        } else {
                            for (std::size_t i = 1u; i < finalPts.size(); ++i) {
                                const std::uint8_t sCap = (i == 1u) ? vec.startLineCap : 2u;
                                const std::uint8_t eCap = (i + 1u == finalPts.size()) ? vec.endLineCap : 2u;
                                count += EmitStyledDashCapsule(
                                    tree, finalPts[i - 1u], finalPts[i], vec.strokeWidth,
                                    sCap, eCap, strokeCol, vec.strokeGradId,
                                    &node, world2D, world3D, has3D, blend);
                            }
                        }
                    } else {
                        const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                        const std::uint32_t nid = tree.AllocateEllipseNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            strokeCol,
                            vec.strokeWidth,
                            true,
                            1.0f,
                            &node);
                        AttachNodeGradientBrush(tree, nid, vec.strokeGradId);
                        const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                        count += (endNid - beginNid);
                    }
                }
                break;
            }

            case VectorShapeKind::Rectangle: {
                const float effFillOp = std::clamp(effOpacity * vec.fillOpacity, 0.0f, 1.0f);
                const float effStrokeOp = std::clamp(effOpacity * vec.strokeOpacity, 0.0f, 1.0f);
                float rx = 0.0f;
                float ry = 0.0f;
                if (!vec.pathOrParams.empty()) {
                    const char* p = vec.pathOrParams.c_str();
                    char* endP = nullptr;
                    rx = std::max(0.0f, std::strtof(p, &endP));
                    if (endP && *endP == ',') {
                        ry = std::max(0.0f, std::strtof(endP + 1, nullptr));
                    }
                }
                const CornerRadius cr{std::max(rx, ry)};
                const bool hasImageFill = fillImg.HasSource() &&
                                          effFillOp > 0.001f &&
                                          rect.width > 0.0f && rect.height > 0.0f;
                const bool hasFill = (HasAlpha(vec.fillRgba) || vec.fillGradId > 0) && effFillOp > 0.001f;
                if (hasImageFill) {
                    count += EmitImageVisual(tree, node, rect, effFillOp, world2D, world3D, has3D, blend, optWorld, optDrawBuffer);
                } else if (hasFill && rect.width > 0.0f && rect.height > 0.0f) {
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    if (vec.fillGradId > 0) {
                        const Color tint{1.0f, 1.0f, 1.0f, effFillOp};
                        (void)tree.AllocateGradientRoundedRectNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            static_cast<std::uint32_t>(vec.fillGradId),
                            cr,
                            false,
                            tint,
                            1.0f,
                            &node);
                    } else {
                        (void)tree.AllocateRoundedRectNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            UnpackRgba32(vec.fillRgba, effFillOp),
                            cr,
                            &node);
                    }
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                }
                const bool hasStroke = (HasAlpha(vec.strokeRgba) || vec.strokeGradId > 0) &&
                    vec.strokeWidth > 0.0f && effStrokeOp > 0.001f;
                if (hasStroke && rect.width > 0.0f && rect.height > 0.0f) {
                    Color strokeCol = UnpackRgba32(vec.strokeRgba, effStrokeOp);
                    if (vec.strokeGradId > 0) {
                        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
                        const GradientBrushDesc* gb = store->GradientBrushes().Find(
                            static_cast<std::uint32_t>(vec.strokeGradId));
                        if (!gb) {
                            gb = GradientBrushRegistry::Instance().Find(
                                static_cast<std::uint32_t>(vec.strokeGradId));
                        }
                        if (gb && !gb->stops.empty()) {
                            Color sampled = SampleGradientRampAtT(*gb, 0.5f);
                            sampled.a *= gb->opacity * effStrokeOp;
                            if (sampled.a > 0.0f) {
                                strokeCol = sampled;
                            }
                        }
                    }
                    if (!vec.dashArray.empty() && rect.width > 1.0f && rect.height > 1.0f) {
                        const float halfS = std::min(vec.strokeWidth * 0.5f, 0.5f * std::min(rect.width, rect.height));
                        const float x0 = rect.x + halfS;
                        const float y0 = rect.y + halfS;
                        const float x1 = rect.x + rect.width - halfS;
                        const float y1 = rect.y + rect.height - halfS;
                        const float iw = std::max(0.0f, x1 - x0);
                        const float ih = std::max(0.0f, y1 - y0);
                        const float irx = std::min(std::max(0.0f, rx - halfS), iw * 0.5f);
                        const float iry = std::min(std::max(0.0f, ry - halfS), ih * 0.5f);
                        std::vector<Point> rectPts;
                        if (irx > 0.5f && iry > 0.5f) {
                            constexpr int kCornerSteps = 8;
                            constexpr float kHalfPi = kPi * 0.5f;
                            auto appendArc = [&](float cx, float cy, float a0) {
                                for (int s = 0; s <= kCornerSteps; ++s) {
                                    const float ang = a0 + (static_cast<float>(s) / static_cast<float>(kCornerSteps)) * kHalfPi;
                                    rectPts.push_back(Point{cx + std::cos(ang) * irx, cy + std::sin(ang) * iry});
                                }
                            };
                            rectPts.reserve(static_cast<std::size_t>((kCornerSteps + 1) * 4 + 1));
                            appendArc(x1 - irx, y0 + iry, -kHalfPi);
                            appendArc(x1 - irx, y1 - iry, 0.0f);
                            appendArc(x0 + irx, y1 - iry, kHalfPi);
                            appendArc(x0 + irx, y0 + iry, kPi);
                            rectPts.push_back(rectPts.front());
                        } else {
                            rectPts = {Point{x0, y0}, Point{x1, y0}, Point{x1, y1}, Point{x0, y1}, Point{x0, y0}};
                        }
                        const Color dashCol = (vec.strokeGradId > 0)
                            ? Color{1.0f, 1.0f, 1.0f, effStrokeOp}
                            : strokeCol;
                        count += EmitDashedPolylinePoints(
                            tree, rectPts, vec.dashArray, vec.dashCap,
                            vec.strokeWidth, dashCol, vec.strokeGradId, &node,
                            world2D, world3D, has3D, blend);
                    } else {
                        const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                        (void)tree.AllocateBorderRingNode(
                            rect.x,
                            rect.y,
                            rect.width,
                            rect.height,
                            strokeCol,
                            cr,
                            Thickness{vec.strokeWidth},
                            &node);
                        const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                        count += (endNid - beginNid);
                    }
                }
                break;
            }

            case VectorShapeKind::Line: {
                const float effStrokeOp = std::clamp(effOpacity * vec.strokeOpacity, 0.0f, 1.0f);
                if ((!HasAlpha(vec.strokeRgba) && vec.strokeGradId <= 0) ||
                    vec.strokeWidth <= 0.0f || effStrokeOp <= 0.001f) {
                    break;
                }
                float nums[4]{};
                const std::size_t numCount = ParseCsvFloatsFixed(vec.pathOrParams, nums, 4u);
                Point p0{rect.x, rect.y};
                Point p1{rect.x + rect.width, rect.y + rect.height};
                if (numCount >= 4u) {
                    p0 = Point{rect.x + nums[0], rect.y + nums[1]};
                    p1 = Point{rect.x + nums[2], rect.y + nums[3]};
                }
                const float s0 = std::clamp(vec.trimStart, 0.0f, 1.0f);
                const float s1 = std::clamp(vec.trimEnd, 0.0f, 1.0f);
                if (s1 > s0) {
                    const Point tp0{p0.x + (p1.x - p0.x) * s0, p0.y + (p1.y - p0.y) * s0};
                    const Point tp1{p0.x + (p1.x - p0.x) * s1, p0.y + (p1.y - p0.y) * s1};
                    const Color strokeCol = (vec.strokeGradId > 0)
                        ? Color{1.0f, 1.0f, 1.0f, effStrokeOp}
                        : UnpackRgba32(vec.strokeRgba, effStrokeOp);
                    if (!vec.dashArray.empty()) {
                        const std::vector<Point> linePts{tp0, tp1};
                        count += EmitDashedPolylinePoints(
                            tree, linePts, vec.dashArray, vec.dashCap,
                            vec.strokeWidth, strokeCol, vec.strokeGradId, &node,
                            world2D, world3D, has3D, blend);
                    } else {
                        count += EmitStyledDashCapsule(
                            tree,
                            tp0,
                            tp1,
                            vec.strokeWidth,
                            vec.startLineCap,
                            vec.endLineCap,
                            strokeCol,
                            vec.strokeGradId,
                            &node,
                            world2D,
                            world3D,
                            has3D,
                            blend);
                    }
                }
                break;
            }

            case VectorShapeKind::RadialArc: {
                const std::uint32_t rgba = HasAlpha(vec.strokeRgba) ? vec.strokeRgba : vec.fillRgba;
                if (!HasAlpha(rgba)) {
                    break;
                }
                float nums[3]{};
                const std::size_t numCount = ParseCsvFloatsFixed(vec.pathOrParams, nums, 3u);
                const float startDeg = (numCount >= 1u) ? nums[0] : 0.0f;
                const float sweepDeg = (numCount >= 2u) ? nums[1] : 360.0f;
                const float innerRatio = (numCount >= 3u)
                    ? std::clamp(nums[2], 0.0f, 0.99f)
                    : 0.7f;
                const float s0 = std::clamp(vec.trimStart, 0.0f, 1.0f);
                const float s1 = std::clamp(vec.trimEnd, 0.0f, 1.0f);
                if (s1 > s0) {
                    const float effStart = startDeg + sweepDeg * s0;
                    const float effSweep = sweepDeg * (s1 - s0);
                    const auto beginNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    (void)tree.AllocateRadialArcNode(
                        rect.x,
                        rect.y,
                        rect.width,
                        rect.height,
                        effStart,
                        effSweep,
                        innerRatio,
                        UnpackRgba32(rgba, effOpacity),
                        1.0f,
                        &node);
                    const auto endNid = static_cast<std::uint32_t>(tree.nodes_.size());
                    ApplyNodeTransform(tree, beginNid, endNid, world2D, world3D, has3D, blend);
                    count += (endNid - beginNid);
                }
                break;
            }
        }
        return count;
    }

namespace {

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

std::size_t VisualRenderAdapter::EmitMotionSceneVisual(
    PagedRenderTree& tree,
    const VisualWorld& world,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) {
    const motion::UnifiedMotionRuntime* rt = world.MotionRuntimeIfCreated();
    if (!rt || node.motionInstanceIndex == 0xFFFFFFFFu || node.motionInstanceGen == 0u) {
        return 0u;
    }
    const motion::MotionInstanceHandle handle{node.motionInstanceIndex, node.motionInstanceGen};
    const motion::MotionDocumentView* doc = rt->GetDocumentView(handle);
    const std::uint32_t abIdx = rt->GetArtboardIndex(handle);
    if (!doc || abIdx >= doc->artboards.size()) {
        return 0u;
    }
    const motion::MotionArtboardDef& ab = doc->artboards[abIdx];
    if (ab.width <= 0.0f || ab.height <= 0.0f) {
        return 0u;
    }

    const VisualMotionBinding* bind = world.GetMotionBinding(node.id);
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
    thread_local std::vector<motion::MotionMat2D> worldMats;
    rt->ComputeArtboardNodeWorldMatrices(handle, worldMats);
    return EmitMotionArtboard(tree, doc, abIdx, rt->GetEvaluatedNodes(handle), &worldMats, rt->GetElapsedTimeSec(handle),
        docIdentity, node, artboardWorld2D, world3D, has3D, blend, tintMod,
        TransformRectViewportBounds(place.clipRect, world2D, world3D, has3D), false, motion::kMotionInvalidIndex, rt, handle);
}

std::size_t VisualRenderAdapter::BuildMotionVectorLayer(
    const motion::MotionDocumentView& doc, std::uint32_t artboard,
    motion::ConstSpan<motion::MotionEvaluatedNodePose> poses,
    const std::vector<motion::MotionMat2D>& worldMats, float elapsedTimeSec,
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

std::size_t VisualRenderAdapter::EmitMotionArtboard(
    PagedRenderTree& tree, const motion::MotionDocumentView* doc, std::uint32_t abIdx,
    motion::ConstSpan<motion::MotionEvaluatedNodePose> instancePoses,
    const std::vector<motion::MotionMat2D>* worldMats, float elapsedTimeSec,
    std::uint64_t docIdentity, const VisualNode& node, const Matrix2D& artboardWorld2D,
    const Matrix4x4& world3D, bool has3D, BlendingMode blend, Color tintMod, Rect worldClip,
    bool vectorOnly, std::uint32_t localNode,
    const motion::UnifiedMotionRuntime* runtime, motion::MotionInstanceHandle instance) {
    const bool prevClipEnabled = tree.activeClipEnabled_;
    const Rect prevClipRect = tree.activeClipRect_;
    tree.activeClipRect_ = prevClipEnabled ? IntersectRects(prevClipRect, worldClip) : worldClip;
    tree.activeClipEnabled_ = true;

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
            const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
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
            const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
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
        auto emitStencilQuad = [&](StencilBatchMode mode, std::uint8_t clipMask, const Rect& q, const Color& col, std::uint32_t gradId = 0u) {
            tree.SetActiveStencilState(mode, clipMask);
            const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
            if (gradId > 0u) {
                (void)tree.AllocateGradientRoundedRectNode(
                    q.x, q.y, q.width, q.height, gradId, CornerRadius{}, false, col, 1.0f, &node);
            } else {
                (void)tree.AllocateRenderNode(q.x, q.y, q.width, q.height, col, 0.0f, 0.0f, &node);
            }
            const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
            if (eN > bN) {
                ApplyNodeTransform(tree, bN, eN, curArtboardWorld2D, world3D, has3D, blend);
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
                const auto first=static_cast<std::uint32_t>(tree.nodes_.size());
                (void)tree.AllocateTexturedNode(x0,y0,x1-x0,y1-y0,image.u0,image.v0,image.u1,image.v1,tintMod,1.f,&node,image.textureId);
                const auto last=static_cast<std::uint32_t>(tree.nodes_.size());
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
                    state.clipRect=tree.activeClipRect_;
                    state.clipActive=tree.activeClipEnabled_;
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

                    const bool isStroke = paint.isStroke != 0u;
                    bool useEvenOdd = (paint.evenOdd != 0u);
                    // Paint-only AA: preserve hit tests, clipping, blend order and group state.
                    // Leave the world renderer and painted/gradient masks on their existing path.
                    const bool aa = !vectorOnly && !has3D && useGpuStencil && store && !spatialMask.gradient;
                    const bool thinAa = aa && paint.style == motion::MotionPaintStyle::Solid;
                    const auto emitCoverage = [&](const Rect& q, const RasterizedPathMaskEntry& image,
                                                  const Color& color, std::uint32_t gradient) {
                        if (curGpuClipMask) tree.SetActiveStencilState(StencilBatchMode::TestClipOnly,curGpuClipMask);
                        const auto first=static_cast<std::uint32_t>(tree.nodes_.size());
                        const auto id=tree.AllocateTexturedNode(q.x,q.y,q.width,q.height,
                            image.u0,image.v0,image.u1,image.v1,color,1.f,&node,image.textureId);
                        AttachNodeGradientBrush(tree,id,static_cast<std::int32_t>(gradient));
                        const auto last=static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree,first,last,curArtboardWorld2D,world3D,has3D,blend);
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
                                    tree, sMeshVerts.data(), sMeshVerts.size(), sMeshIdx.data(), sMeshIdx.size(), 0u, blend);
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
                        emitStencilQuad(StencilBatchMode::CoverAndZeroWinding, 0u, coverQuad, coverColor, gradId);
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
                                tree, sMeshVerts.data(), sMeshVerts.size(), sMeshIdx.data(), sMeshIdx.size(), 0u, blend);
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
                    VectorEmitter::EmitIndexedDynamicMesh(
                        tree, sMeshVerts.data(), sMeshVerts.size(), mIdx.data(), mIdx.size(), imgTexId, blend);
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
    tree.activeClipEnabled_ = prevClipEnabled;
    tree.activeClipRect_ = prevClipRect;
    return emitted;
}

std::size_t VisualRenderAdapter::EmitCanvasDrawVisual(
        PagedRenderTree& tree,
        const DrawingCommandBuffer* drawBuffer,
        VisualNodeId id,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) {
        const ScopedBlendMode blendGuard(tree.activeBlendMode_, blend);
        if (!drawBuffer) {
            return 0u;
        }
        const DrawingCommandList* list = drawBuffer->FindCommands(id);
        if (!list || list->commands.empty()) {
            return 0u;
        }

        struct SavedClip {
            bool active = false;
            Rect rect{};
        };
        std::vector<SavedClip> clipStack;
        std::vector<Matrix2D> matrixStack;
        std::vector<float> opacityStack;

        Matrix2D localCanvas2D = Matrix2D::Identity();
        float curOpacity = effOpacity;
        const Matrix2D toRectSpace = Matrix2D::Translation(rect.x, rect.y);
        const Matrix2D fromRectSpace = Matrix2D::Translation(-rect.x, -rect.y);

        auto currentWorld2D = [&]() noexcept -> Matrix2D {
            if (localCanvas2D.IsIdentity()) {
                return world2D;
            }
            const Matrix2D rectM = Matrix2D::Multiply(
                Matrix2D::Multiply(toRectSpace, localCanvas2D),
                fromRectSpace);
            return Matrix2D::Multiply(world2D, rectM);
        };
        auto currentWorld3D = [&]() noexcept -> Matrix4x4 {
            if (!has3D || localCanvas2D.IsIdentity()) {
                return world3D;
            }
            const Matrix2D rectM = Matrix2D::Multiply(
                Matrix2D::Multiply(toRectSpace, localCanvas2D),
                fromRectSpace);
            return Matrix4x4::Multiply(world3D, Matrix4x4::FromMatrix2D(rectM));
        };

        std::size_t count = 0u;
        for (const DrawCommand& cmd : list->commands) {
            const Matrix2D cmdW2D = currentWorld2D();
            const Matrix4x4 cmdW3D = currentWorld3D();

            switch (cmd.kind) {
                case DrawCommandKind::Clear: {
                    if (HasAlpha(cmd.colorRgba)) {
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        (void)tree.AllocateRoundedRectNode(
                            rect.x, rect.y, rect.width, rect.height,
                            UnpackRgba32(cmd.colorRgba, curOpacity), CornerRadius{}, &node);
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::FillRect: {
                    if (cmd.gradientId > 0 || HasAlpha(cmd.colorRgba)) {
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        if (cmd.gradientId > 0) {
                            const Color tint{1.0f, 1.0f, 1.0f, curOpacity};
                            (void)tree.AllocateGradientRoundedRectNode(
                                rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                                static_cast<std::uint32_t>(cmd.gradientId), CornerRadius{}, false, tint, 1.0f, &node);
                        } else {
                            (void)tree.AllocateRoundedRectNode(
                                rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                                UnpackRgba32(cmd.colorRgba, curOpacity), CornerRadius{}, &node);
                        }
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::DrawRect: {
                    if (HasAlpha(cmd.colorRgba) && cmd.strokeWidth > 0.0f) {
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        (void)tree.AllocateBorderRingNode(
                            rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                            UnpackRgba32(cmd.colorRgba, curOpacity), CornerRadius{}, Thickness{cmd.strokeWidth}, &node);
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::FillRoundedRect: {
                    const float radius = std::max(0.0f, (cmd.p1 > 0.0f) ? (0.5f * (cmd.p0 + cmd.p1)) : cmd.p0);
                    if (cmd.gradientId > 0 || HasAlpha(cmd.colorRgba)) {
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        if (cmd.gradientId > 0) {
                            const Color tint{1.0f, 1.0f, 1.0f, curOpacity};
                            (void)tree.AllocateGradientRoundedRectNode(
                                rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                                static_cast<std::uint32_t>(cmd.gradientId), CornerRadius{radius}, false, tint, 1.0f, &node);
                        } else {
                            (void)tree.AllocateRoundedRectNode(
                                rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                                UnpackRgba32(cmd.colorRgba, curOpacity), CornerRadius{radius}, &node);
                        }
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::DrawRoundedRect: {
                    const float radius = std::max(0.0f, (cmd.p1 > 0.0f) ? (0.5f * (cmd.p0 + cmd.p1)) : cmd.p0);
                    if (HasAlpha(cmd.colorRgba) && cmd.strokeWidth > 0.0f) {
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        (void)tree.AllocateBorderRingNode(
                            rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height,
                            UnpackRgba32(cmd.colorRgba, curOpacity), CornerRadius{radius}, Thickness{cmd.strokeWidth}, &node);
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::FillEllipse: {
                    if (cmd.gradientId > 0 || HasAlpha(cmd.colorRgba)) {
                        const float bx = rect.x + cmd.rect.x - cmd.rect.width;
                        const float by = rect.y + cmd.rect.y - cmd.rect.height;
                        const float bw = cmd.rect.width * 2.0f;
                        const float bh = cmd.rect.height * 2.0f;
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        if (cmd.gradientId > 0) {
                            const Color tint{1.0f, 1.0f, 1.0f, curOpacity};
                            (void)tree.AllocateGradientRoundedRectNode(
                                bx, by, bw, bh, static_cast<std::uint32_t>(cmd.gradientId),
                                CornerRadius{}, true, tint, 1.0f, &node);
                        } else {
                            (void)tree.AllocateEllipseNode(
                                bx, by, bw, bh, UnpackRgba32(cmd.colorRgba, curOpacity),
                                0.0f, false, 1.0f, &node);
                        }
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::DrawEllipse: {
                    if (HasAlpha(cmd.colorRgba) && cmd.strokeWidth > 0.0f) {
                        const float bx = rect.x + cmd.rect.x - cmd.rect.width;
                        const float by = rect.y + cmd.rect.y - cmd.rect.height;
                        const float bw = cmd.rect.width * 2.0f;
                        const float bh = cmd.rect.height * 2.0f;
                        const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                        (void)tree.AllocateEllipseNode(
                            bx, by, bw, bh, UnpackRgba32(cmd.colorRgba, curOpacity),
                            cmd.strokeWidth, true, 1.0f, &node);
                        const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                        ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                        count += (eN - bN);
                    }
                    break;
                }
                case DrawCommandKind::DrawLine: {
                    if (HasAlpha(cmd.colorRgba) && cmd.strokeWidth > 0.0f) {
                        count += EmitLineSegment(
                            tree,
                            Point{rect.x + cmd.p0, rect.y + cmd.p1},
                            Point{rect.x + cmd.p2, rect.y + cmd.p3},
                            cmd.strokeWidth,
                            UnpackRgba32(cmd.colorRgba, curOpacity),
                            &node,
                            cmdW2D,
                            cmdW3D,
                            has3D,
                            blend);
                    }
                    break;
                }
                case DrawCommandKind::DrawPolyline: {
                    if (HasAlpha(cmd.colorRgba) && cmd.strokeWidth > 0.0f && cmd.points.size() >= 2u) {
                        const Color col = UnpackRgba32(cmd.colorRgba, curOpacity);
                        for (std::size_t pi = 1u; pi < cmd.points.size(); ++pi) {
                            count += EmitLineSegment(
                                tree,
                                Point{rect.x + cmd.points[pi - 1u].x, rect.y + cmd.points[pi - 1u].y},
                                Point{rect.x + cmd.points[pi].x, rect.y + cmd.points[pi].y},
                                cmd.strokeWidth,
                                col,
                                &node,
                                cmdW2D,
                                cmdW3D,
                                has3D,
                                blend);
                        }
                    }
                    break;
                }
                case DrawCommandKind::DrawPath: {
                    const Rect dest{
                        rect.x + cmd.rect.x,
                        rect.y + cmd.rect.y,
                        (cmd.rect.width > 0.0f) ? cmd.rect.width : rect.width,
                        (cmd.rect.height > 0.0f) ? cmd.rect.height : rect.height};
                    count += EmitSvgPathPrimitive(
                        tree,
                        dest,
                        cmd.text,
                        cmd.colorRgba,
                        cmd.gradientId,
                        cmd.secondaryRgba,
                        -1,
                        cmd.strokeWidth,
                        Stretch::Uniform,
                        0.0f,
                        1.0f,
                        curOpacity,
                        &node,
                        cmdW2D,
                        cmdW3D,
                        has3D,
                        blend);
                    break;
                }
                case DrawCommandKind::DrawImage: {
                    if (!cmd.text.empty() && HasAlpha(cmd.colorRgba)) {
                        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
                        const ImageAtlasEntry* entry = store->Images().LoadOrGet(cmd.text);
                        if (entry && entry->width > 0u && entry->height > 0u) {
                            const Rect dest{rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height};
                            const ImageStretchPlacement place = ComputeImageStretchPlacement(
                                dest,
                                static_cast<float>(entry->width),
                                static_cast<float>(entry->height),
                                Stretch::Fill,
                                StretchDirection::Both,
                                entry->u0,
                                entry->v0,
                                entry->u1,
                                entry->v1);
                            if (place.valid && place.destRect.width > 0.0f && place.destRect.height > 0.0f) {
                                const auto bN = static_cast<std::uint32_t>(tree.nodes_.size());
                                (void)tree.AllocateTexturedNode(
                                    place.destRect.x, place.destRect.y,
                                    place.destRect.width, place.destRect.height,
                                    place.u0, place.v0, place.u1, place.v1,
                                    UnpackRgba32(cmd.colorRgba, curOpacity),
                                    1.0f,
                                    &node,
                                    entry->textureId);
                                const auto eN = static_cast<std::uint32_t>(tree.nodes_.size());
                                ApplyNodeTransform(tree, bN, eN, cmdW2D, cmdW3D, has3D, blend);
                                count += (eN - bN);
                            }
                        }
                    }
                    break;
                }
                case DrawCommandKind::DrawText: {
                    if (HasAlpha(cmd.colorRgba) && !cmd.text.empty()) {
                        const std::size_t sep = cmd.text.find('\0');
                        const std::string_view fontFam = (sep != std::string::npos)
                            ? std::string_view(cmd.text).substr(0u, sep)
                            : std::string_view{};
                        const std::string_view txt = (sep != std::string::npos)
                            ? std::string_view(cmd.text).substr(sep + 1u)
                            : std::string_view(cmd.text);
                        if (!txt.empty()) {
                            TextAlignment tAlign = TextAlignment::Left;
                            const auto hAlign = static_cast<HorizontalAlignment>(cmd.intArg0);
                            if (hAlign == HorizontalAlignment::Center) tAlign = TextAlignment::Center;
                            else if (hAlign == HorizontalAlignment::Right) tAlign = TextAlignment::Right;

                            PagedRenderTraversalState state{};
                            state.clipRect = tree.activeClipRect_;
                            state.clipActive = tree.activeClipEnabled_;
                            state.inheritedOpacity = curOpacity;
                            state.m00 = cmdW2D.m00;
                            state.m01 = cmdW2D.m01;
                            state.m10 = cmdW2D.m10;
                            state.m11 = cmdW2D.m11;
                            state.tx = cmdW2D.tx;
                            state.ty = cmdW2D.ty;
                            state.hasPerspective3D = has3D;
                            state.blendMode = blend;
                            state.world3D = cmdW3D;
                            const float boxW = (cmd.rect.width > 0.0f) ? cmd.rect.width : 1000000.0f;
                            count += tree.EmitTextRunNodes(
                                rect.x + cmd.rect.x,
                                rect.y + cmd.rect.y,
                                (cmd.p0 > 0.0f) ? cmd.p0 : 14.0f,
                                txt,
                                UnpackRgba32(cmd.colorRgba, curOpacity),
                                curOpacity,
                                state,
                                &node,
                                fontFam,
                                boxW,
                                TextWrapping::NoWrap,
                                tAlign,
                                cmd.rect.width,
                                nullptr);
                        }
                    }
                    break;
                }
                case DrawCommandKind::DrawTextRuns: {
                    if (!cmd.text.empty() && curOpacity > 0.0f) {
                        UIResourceStore* store = tree.ResourceStore() ? tree.ResourceStore() : &UIResourceStore::Default();
                        const std::size_t sep = cmd.text.find('\0');
                        const std::string_view fontFam = (sep != std::string::npos)
                            ? std::string_view(cmd.text).substr(0u, sep)
                            : std::string_view{};
                        const std::string_view txt = (sep != std::string::npos)
                            ? std::string_view(cmd.text).substr(sep + 1u)
                            : std::string_view(cmd.text);
                        if (!txt.empty()) {
                            PagedRenderTraversalState state{};
                            state.clipRect = tree.activeClipRect_;
                            state.clipActive = tree.activeClipEnabled_;
                            state.inheritedOpacity = curOpacity;
                            state.m00 = cmdW2D.m00;
                            state.m01 = cmdW2D.m01;
                            state.m10 = cmdW2D.m10;
                            state.m11 = cmdW2D.m11;
                            state.tx = cmdW2D.tx;
                            state.ty = cmdW2D.ty;
                            state.hasPerspective3D = has3D;
                            state.blendMode = blend;
                            state.world3D = cmdW3D;
                            const float boxW = (cmd.rect.width > 0.0f) ? cmd.rect.width : 1000000.0f;
                            const float fontSize = (cmd.p0 > 0.0f) ? cmd.p0 : 14.0f;

                            if (cmd.textSpans.empty()) {
                                count += tree.EmitTextRunNodes(
                                    rect.x + cmd.rect.x,
                                    rect.y + cmd.rect.y,
                                    fontSize,
                                    txt,
                                    UnpackRgba32(cmd.colorRgba, curOpacity),
                                    curOpacity,
                                    state,
                                    &node,
                                    fontFam,
                                    boxW,
                                    TextWrapping::NoWrap,
                                    TextAlignment::Left,
                                    cmd.rect.width,
                                    nullptr);
                            } else {
                                std::vector<RichTextRunInput> runs;
                                runs.reserve(cmd.textSpans.size() + 2u);
                                std::size_t cursor = 0u;
                                const std::size_t n = txt.size();
                                for (const StyledTextSpan& sp : cmd.textSpans) {
                                    const std::size_t s = std::min<std::size_t>(sp.byteOffset, n);
                                    const std::size_t e = std::min<std::size_t>(s + sp.byteLength, n);
                                    if (s > cursor) {
                                        RichTextRunInput gap{};
                                        gap.text = txt.substr(cursor, s - cursor);
                                        gap.fontFamily = fontFam;
                                        gap.fontSize = fontSize;
                                        gap.fgRgba = cmd.colorRgba;
                                        gap.hasFg = true;
                                        runs.push_back(gap);
                                    }
                                    if (e > s) {
                                        RichTextRunInput run{};
                                        run.text = txt.substr(s, e - s);
                                        run.fontFamily = fontFam;
                                        run.fontSize = fontSize;
                                        run.fgRgba = sp.colorRgba;
                                        run.hasFg = true;
                                        runs.push_back(run);
                                        cursor = e;
                                    }
                                }
                                if (cursor < n) {
                                    RichTextRunInput tail{};
                                    tail.text = txt.substr(cursor, n - cursor);
                                    tail.fontFamily = fontFam;
                                    tail.fontSize = fontSize;
                                    tail.fgRgba = cmd.colorRgba;
                                    tail.hasFg = true;
                                    runs.push_back(tail);
                                }
                                if (!runs.empty()) {
                                    TextLayoutResult layout = store->Fonts().MeasureRichLayout(
                                        runs,
                                        fontFam,
                                        fontSize,
                                        400,
                                        false,
                                        boxW,
                                        TextWrapping::NoWrap);
                                    count += tree.EmitPreparedTextLayoutNodes(
                                        rect.x + cmd.rect.x,
                                        rect.y + cmd.rect.y,
                                        fontSize,
                                        std::move(layout),
                                        UnpackRgba32(cmd.colorRgba, curOpacity),
                                        curOpacity,
                                        state,
                                        &node,
                                        TextAlignment::Left,
                                        cmd.rect.width,
                                        nullptr,
                                        nullptr,
                                        0.0f,
                                        /*ignoreCustomGlyphColors=*/false,
                                        /*reserveDynamicSlack=*/false);
                                }
                            }
                        }
                    }
                    break;
                }
                case DrawCommandKind::PushClip: {
                    clipStack.push_back(SavedClip{tree.activeClipEnabled_, tree.activeClipRect_});
                    const Rect localClip{rect.x + cmd.rect.x, rect.y + cmd.rect.y, cmd.rect.width, cmd.rect.height};
                    const Rect worldClip = TransformRectViewportBounds(localClip, cmdW2D, cmdW3D, has3D);
                    tree.activeClipRect_ = tree.activeClipEnabled_
                        ? IntersectRects(tree.activeClipRect_, worldClip)
                        : worldClip;
                    tree.activeClipEnabled_ = true;
                    break;
                }
                case DrawCommandKind::PopClip: {
                    if (!clipStack.empty()) {
                        const SavedClip prev = clipStack.back();
                        clipStack.pop_back();
                        tree.activeClipEnabled_ = prev.active;
                        tree.activeClipRect_ = prev.rect;
                    }
                    break;
                }
                case DrawCommandKind::PushTransform: {
                    matrixStack.push_back(localCanvas2D);
                    Matrix2D stepM = Matrix2D::Identity();
                    if (std::fabs(cmd.p2 - 1.0f) > 1e-6f || std::fabs(cmd.p3 - 1.0f) > 1e-6f) {
                        stepM = Matrix2D::Multiply(Matrix2D::Scaling(cmd.p2, cmd.p3), stepM);
                    }
                    if (std::fabs(cmd.strokeWidth) > 1e-6f) {
                        stepM = Matrix2D::Multiply(Matrix2D::Rotation(cmd.strokeWidth), stepM);
                    }
                    stepM.tx += cmd.p0;
                    stepM.ty += cmd.p1;
                    localCanvas2D = Matrix2D::Multiply(localCanvas2D, stepM);
                    break;
                }
                case DrawCommandKind::PopTransform: {
                    if (!matrixStack.empty()) {
                        localCanvas2D = matrixStack.back();
                        matrixStack.pop_back();
                    }
                    break;
                }
                case DrawCommandKind::PushOpacity: {
                    opacityStack.push_back(curOpacity);
                    curOpacity = std::clamp(curOpacity * cmd.p0, 0.0f, 1.0f);
                    break;
                }
                case DrawCommandKind::PopOpacity: {
                    if (!opacityStack.empty()) {
                        curOpacity = opacityStack.back();
                        opacityStack.pop_back();
                    }
                    break;
                }
            }
        }

        if (!clipStack.empty()) {
            tree.activeClipEnabled_ = clipStack.front().active;
            tree.activeClipRect_ = clipStack.front().rect;
        }
        return count;
    }

[[nodiscard]] bool NodeNeedsOpacityMaskSpan(
    const VisualNode& node,
    const UIResourceStore* store) noexcept {
    const VisualOpacityMask& om = node.OpacityMask();
    if (!om.enabled || node.layout.layoutRect.width <= 0.0f || node.layout.layoutRect.height <= 0.0f) {
        return false;
    }
    const float maskOp = std::clamp(om.opacity, 0.0f, 1.0f);
    if (om.gradId <= 0) {
        const float solidA = static_cast<float>((om.solidRgba >> 24u) & 0xFFu) / 255.0f;
        return (solidA * maskOp) < 0.999f;
    }
    GradientBrushDesc desc{};
    const auto brushId = static_cast<std::uint32_t>(om.gradId);
    const bool found = (store != nullptr && store->GradientBrushes().TryGetBrush(brushId, desc)) ||
                       GradientBrushRegistry::Instance().TryGetBrush(brushId, desc);
    if (!found || desc.stops.empty()) {
        return maskOp < 0.999f;
    }
    for (std::size_t i = 0u; i < desc.stops.size() && i < om.stopOffsets.size(); ++i) {
        if (std::isfinite(om.stopOffsets[i])) {
            desc.stops[i].offset = std::clamp(om.stopOffsets[i], 0.0f, 1.0f);
        }
    }
    std::stable_sort(
        desc.stops.begin(),
        desc.stops.end(),
        [](const GradientStop& a, const GradientStop& b) noexcept {
            return a.offset < b.offset;
        });
    const float brushOp = std::clamp(desc.opacity, 0.0f, 1.0f) * maskOp;
    if (brushOp < 0.999f) {
        return true;
    }
    bool allOpaque = true;
    for (const auto& s : desc.stops) {
        if (s.color.a < 0.999f) {
            allOpaque = false;
            break;
        }
    }
    if (allOpaque) {
        return false;
    }
    // At rest, a Pad mask whose first stop is opaque white at offset 1.0 covers t in [0, 1] at 100% alpha.
    if (desc.spreadMethod == GradientSpreadMethod::Pad &&
        desc.stops.front().offset >= 0.999f &&
        desc.stops.front().color.a >= 0.999f) {
        return false;
    }
    return true;
}

std::size_t VisualRenderAdapter::EmitNodeRecursive(
        VisualWorld* mutableWorld,
        const VisualWorld& world,
        const DrawingCommandBuffer* drawBuffer,
        VisualNodeId id,
        float parentOpacity,
        PagedRenderTree& outTree,
        const VisualEffectStyle* inheritedDropShadow) {
        const VisualNode* node = world.GetNode(id);
        if (!node || node->layout.visibility != Visibility::Visible) {
            return 0u;
        }

        const auto nodeRenderStart = static_cast<std::uint32_t>(outTree.nodes_.size());
        std::size_t count = 0u;
        const float effOpacity = std::clamp(parentOpacity * node->layout.opacity, 0.0f, 1.0f);
        if (effOpacity <= 0.001f) {
            if (mutableWorld != nullptr) {
                if (VisualNode* mutNode = mutableWorld->GetNode(id)) {
                    mutNode->layout.renderNodeId = 0u;
                    mutNode->layout.renderNodeCount = 0u;
                }
            }
            return 0u;
        }
        const Rect& rect = node->layout.layoutRect;
        const Matrix2D& world2D = node->layout.worldTransform;
        const Matrix4x4& world3D = node->WorldMatrix3D();
        const bool has3D = node->layout.hasPerspective3D;
        const VisualImageData& imgData = node->Image();
        const VisualEffectStyle& effStyle = node->Effect();
        const VisualOpacityMask& maskStyle = node->OpacityMask();
        const BlendingMode ownBlend = node->transform2D.blendMode;
        const BlendingMode inheritedBlend = outTree.activeBlendMode_;
        const BlendingMode blend = (ownBlend != BlendingMode::Normal) ? ownBlend : inheritedBlend;

        const bool isVisible = (node->layout.visibility == Visibility::Visible);
        const bool hasOwnBoxVisual =
            !node->layout.suppressNativeBoxVisual &&
            ((node->box.bgOpacity > 0.001f && (HasAlpha(node->box.bgRgba) || node->box.bgGradId > 0)) ||
             (imgData.HasSource() && HasAlpha(imgData.tintRgba)) ||
             (HasPositiveThickness(node->box.borderThickness) &&
              (HasAlpha(node->box.borderRgba) || node->box.borderGradId > 0)));
        const bool drawsSelf =
            (node->kind == VisualKind::Vector ||
             node->kind == VisualKind::Text ||
             node->kind == VisualKind::Image ||
             node->kind == VisualKind::CanvasDraw ||
             node->kind == VisualKind::MotionScene ||
             hasOwnBoxVisual ||
             node->box.isBoxShadow);

        const VisualEffectStyle* ownDropShadow =
            (effStyle.kind == UIEffectKind::DropShadow) ? &effStyle : nullptr;
        const VisualEffectStyle* activeDropShadow =
            drawsSelf
                ? (ownDropShadow ? ownDropShadow : (effStyle.kind == UIEffectKind::None ? inheritedDropShadow : nullptr))
                : nullptr;
        const VisualEffectStyle* childInheritedShadow =
            !drawsSelf
                ? (ownDropShadow ? ownDropShadow : (effStyle.kind == UIEffectKind::None ? inheritedDropShadow : nullptr))
                : nullptr;

        const float worldScale = std::max(
            0.25f,
            0.5f * (std::hypot(world2D.m00, world2D.m01) + std::hypot(world2D.m10, world2D.m11)));
        const UIResourceStore* effStore = outTree.ResourceStore() ? outTree.ResourceStore() : world.ResourceStore();
        const bool hasOpacityMask = isVisible && NodeNeedsOpacityMaskSpan(*node, effStore);
        const bool useTranslucentDropShadowSpan =
            isVisible &&
            ownDropShadow != nullptr &&
            !hasOpacityMask &&
            effOpacity < 0.999f &&
            HasAlpha(ownDropShadow->colorRgba) &&
            ownDropShadow->opacity > 0.0f &&
            (drawsSelf || !node->children.empty());
        if (useTranslucentDropShadowSpan) {
            childInheritedShadow = nullptr;
        }

        // Emit DropShadow behind this element (outside element clip) before node content.
        if (isVisible &&
            !useTranslucentDropShadowSpan &&
            activeDropShadow != nullptr &&
            rect.width > 0.0f &&
            rect.height > 0.0f &&
            HasAlpha(activeDropShadow->colorRgba) &&
            activeDropShadow->opacity > 0.0f) {
            const float rad = activeDropShadow->dirDeg * kDegToRad;
            const float scaleOff = has3D ? 1.0f : worldScale;
            const float dx = std::cos(rad) * activeDropShadow->depth * scaleOff;
            const float dy = -std::sin(rad) * activeDropShadow->depth * scaleOff;
            const float blurR = std::max(0.0f, activeDropShadow->radius);
            count += EmitDropShadowLeafSilhouette(
                outTree,
                *node,
                rect,
                effOpacity,
                world2D,
                world3D,
                has3D,
                blend,
                *activeDropShadow,
                dx,
                dy,
                blurR,
                true);
        }

        // Open post-process BlurLayerSpan BEFORE child emission to guarantee pre-order span ordering.
        const bool hasPostProcessEffect =
            isVisible &&
            ((effStyle.kind != UIEffectKind::None && effStyle.kind != UIEffectKind::DropShadow) ||
             useTranslucentDropShadowSpan);
        const BlendingMode selfBlend = (hasPostProcessEffect || hasOpacityMask) ? BlendingMode::Normal : blend;
        const ScopedBlendMode blendGuard(outTree.activeBlendMode_, selfBlend);
        std::size_t blurSpanIndex = std::numeric_limits<std::size_t>::max();
        const std::uint32_t spanStartNid = static_cast<std::uint32_t>(outTree.nodes_.size());
        if (hasPostProcessEffect || hasOpacityMask) {
            BlurLayerSpan span{};
            span.firstNodeId = spanStartNid;
            span.endNodeId = spanStartNid;
            span.effectMode = hasPostProcessEffect ? effStyle.kind : UIEffectKind::OpacityMask;
            span.worldScale = worldScale;
            if (useTranslucentDropShadowSpan) {
                span.radiusPx = std::max(0.0f, effStyle.radius) * 0.58f;
                span.angleDeg = effStyle.dirDeg;
                span.amountX = has3D ? (effStyle.depth / std::max(0.25f, worldScale)) : effStyle.depth;
                span.effectColor = UnpackRgba32(effStyle.colorRgba, std::clamp(effStyle.opacity, 0.0f, 1.0f));
                span.effectOpacity = effOpacity;
            } else if (hasPostProcessEffect) {
                span.radiusPx = std::max(0.0f, effStyle.radius);
                span.angleDeg = effStyle.dirDeg;
                span.amountX = (effStyle.depth != 0.0f) ? effStyle.depth : effStyle.radius;
                span.saturation = (effStyle.kind == UIEffectKind::Saturation)
                    ? ((effStyle.depth != 0.0f || effStyle.radius == 0.0f)
                           ? effStyle.depth
                           : effStyle.radius)
                    : ((effStyle.depth != 0.0f) ? effStyle.depth : 1.0f);
                span.effectColor = UnpackRgba32(effStyle.colorRgba, 1.0f);
                span.effectOpacity = std::clamp(effStyle.opacity, 0.0f, 1.0f);
            }
            if (hasOpacityMask) {
                span.hasOpacityMask = true;
                span.opacityMaskGradId = (maskStyle.gradId > 0)
                    ? static_cast<std::uint32_t>(maskStyle.gradId)
                    : 0u;
                span.opacityMaskSolidRgba = maskStyle.solidRgba;
                span.opacityMaskOpacity = std::clamp(maskStyle.opacity, 0.0f, 1.0f);
                span.opacityMaskLocalRect = rect;
                span.opacityMaskStopOffsets = maskStyle.stopOffsets;
                Matrix2D invW{};
                if (!world2D.TryInvert(invW)) {
                    invW = Matrix2D::Identity();
                }
                span.opacityMaskInvWorld2D = invW;
            }
            const Rect worldBounds = TransformRectViewportBounds(rect, world2D, world3D, has3D);
            if (hasPostProcessEffect && effStyle.kind == UIEffectKind::BackdropBlur) {
                span.clipRect = outTree.activeClipEnabled_
                    ? IntersectRects(outTree.activeClipRect_, worldBounds)
                    : worldBounds;
                span.clipActive = true;
            } else {
                span.clipRect = outTree.activeClipRect_;
                span.clipActive = outTree.activeClipEnabled_;
            }
            span.blendMode = (span.effectMode == UIEffectKind::BackdropBlur)
                ? BlendingMode::Normal
                : blend;
            if (span.effectMode == UIEffectKind::BackdropBlur) {
                span.maskDestRect = worldBounds;
                span.maskOpacity = std::clamp(effOpacity * effStyle.opacity, 0.0f, 1.0f);
                if (node->kind == VisualKind::Vector) {
                    const VisualVectorData& vec = node->Vector();
                    if (vec.shapeKind == VectorShapeKind::SvgPath && !vec.pathOrParams.empty()) {
                        if (!vec.svgBoundsCached) {
                            vec.cachedPathHash = ComputeSvgPathHash(vec.pathOrParams);
                            vec.cachedSvgBounds = MeasureSvgPathBounds(vec.pathOrParams);
                            vec.svgBoundsCached = true;
                        }
                        const Rect rawB = vec.cachedSvgBounds;
                        if (rawB.width > 0.0f && rawB.height > 0.0f) {
                            const Rect fitted = (vec.stretch == Stretch::None)
                                ? Rect{rect.x + rawB.x, rect.y + rawB.y, rawB.width, rawB.height}
                                : ComputeStretchedBox(rect, rawB.width, rawB.height, vec.stretch);
                            span.maskDestRect = TransformRectViewportBounds(fitted, world2D, world3D, has3D);
                            span.clipRect = outTree.activeClipEnabled_
                                ? IntersectRects(outTree.activeClipRect_, span.maskDestRect)
                                : span.maskDestRect;
                        }
                        const std::uint64_t pathHash = vec.cachedPathHash;
                        UIResourceStore* mutStore = outTree.ResourceStore() ? outTree.ResourceStore() : &UIResourceStore::Default();
                        const AxbMtsdfPathEntry* storeEntry = mutStore->FindMtsdfPath(pathHash);
                        if (!storeEntry) {
                            const AxbMtsdfPathEntry* existing = outTree.FindMtsdfEntry(pathHash);
                            if (!existing && effStore) {
                                existing = effStore->FindMtsdfPath(pathHash);
                            }
                            if (existing && !existing->mtsdfRgbaPixels.empty() &&
                                existing->cellWidth > 0u && existing->cellHeight > 0u) {
                                mutStore->RegisterMtsdfPath(*existing);
                            } else {
                                float pxRange = 4.0f;
                                const float maxSpan = std::max(span.maskDestRect.width, span.maskDestRect.height);
                                const std::uint16_t cellSize = SelectAdaptiveMtsdfCellSize(
                                    vec.pathOrParams,
                                    maxSpan > 1.0f ? maxSpan : 32.0f,
                                    &pxRange);
                                const AxbMtsdfPathEntry baked = BakeSvgPathToMtsdfEntry(vec.pathOrParams, cellSize, pxRange);
                                if (!baked.mtsdfRgbaPixels.empty() && baked.cellWidth > 0u && baked.cellHeight > 0u) {
                                    mutStore->RegisterMtsdfPath(baked);
                                }
                            }
                        }
                        span.maskMtsdfHash = pathHash;
                    }
                }
            }
            blurSpanIndex = outTree.blurLayerSpans_.size();
            outTree.blurLayerSpans_.push_back(span);
            outTree.activeBlurSpanDepth_ += 1u;
            outTree.coalesceBarrierPage_ = outTree.pages_.size();
        }

        // Push node scissor clip (ClipToBounds or ScrollViewport)
        const bool prevClipEnabled = outTree.activeClipEnabled_;
        const Rect prevClipRect = outTree.activeClipRect_;
        const bool prevLocal3DClipEnabled = outTree.activeLocal3DClipEnabled_;
        const Rect prevLocal3DClipRect = outTree.activeLocal3DClipRect_;
        const Matrix2D prevLocal3DClipRefWorld2D = outTree.activeLocal3DClipRefWorld2D_;
        const bool clipsSelf = node->layout.clipToBounds || node->layout.needsLayoutClip ||
                               (node->layout.layoutMode == LayoutMode::ScrollViewport);
        bool skipClipped = false;
        if (clipsSelf) {
            if (has3D) {
                Rect localClip = rect;
                if (prevLocal3DClipEnabled) {
                    const float det = world2D.m00 * world2D.m11 - world2D.m01 * world2D.m10;
                    if (std::fabs(det) > 1e-6f) {
                        const float invDet = 1.0f / det;
                        const float i00 =  world2D.m11 * invDet;
                        const float i01 = -world2D.m01 * invDet;
                        const float i10 = -world2D.m10 * invDet;
                        const float i11 =  world2D.m00 * invDet;
                        const float itx = -(i00 * world2D.tx + i01 * world2D.ty);
                        const float ity = -(i10 * world2D.tx + i11 * world2D.ty);
                        const Matrix2D& pRef = prevLocal3DClipRefWorld2D;
                        const float r00 = i00 * pRef.m00 + i01 * pRef.m10;
                        const float r01 = i00 * pRef.m01 + i01 * pRef.m11;
                        const float r10 = i10 * pRef.m00 + i11 * pRef.m10;
                        const float r11 = i10 * pRef.m01 + i11 * pRef.m11;
                        const float rtx = i00 * pRef.tx + i01 * pRef.ty + itx;
                        const float rty = i10 * pRef.tx + i11 * pRef.ty + ity;
                        if (std::fabs(r01) < 1e-4f && std::fabs(r10) < 1e-4f &&
                            r00 > 1e-5f && r11 > 1e-5f) {
                            const Rect mappedParent{
                                r00 * prevLocal3DClipRect.x + rtx,
                                r11 * prevLocal3DClipRect.y + rty,
                                r00 * prevLocal3DClipRect.width,
                                r11 * prevLocal3DClipRect.height};
                            localClip = IntersectRects(localClip, mappedParent);
                        }
                    }
                }
                if (localClip.width <= 0.0f || localClip.height <= 0.0f) {
                    skipClipped = true;
                } else {
                    outTree.activeLocal3DClipEnabled_ = true;
                    outTree.activeLocal3DClipRect_ = localClip;
                    outTree.activeLocal3DClipRefWorld2D_ = world2D;
                }
            } else {
                const Rect nodeWorldBounds = TransformRectViewportBounds(rect, world2D, world3D, false);
                const Rect newClip = prevClipEnabled
                    ? IntersectRects(prevClipRect, nodeWorldBounds)
                    : nodeWorldBounds;
                if (newClip.width <= 0.0f || newClip.height <= 0.0f) {
                    skipClipped = true;
                } else if (!CanSkipLeafTextClip(*node, rect, world2D, false, outTree)) {
                    outTree.activeClipEnabled_ = true;
                    outTree.activeClipRect_ = newClip;
                }
            }
        }

        if (!skipClipped) {
            const float innerEffOpacity = useTranslucentDropShadowSpan ? 1.0f : effOpacity;
            const bool hasNonZeroRect = (rect.width > 0.0f && rect.height > 0.0f);
            const bool allowZeroRectVector =
                (node->kind == VisualKind::Vector) &&
                (node->Vector().stretch == Stretch::None ||
                 node->Vector().shapeKind == VectorShapeKind::Line);
            if (isVisible && (hasNonZeroRect || allowZeroRectVector)) {
                const bool prevHasHint = outTree.hasHintNextBounds_;
                const Rect prevHint = outTree.hintNextBounds_;
                const bool canHintBounds =
                    !has3D &&
                    outTree.activeBlurSpanDepth_ == 0u &&
                    childInheritedShadow == nullptr &&
                    node->Effect().kind == UIEffectKind::None &&
                    !node->OpacityMask().enabled &&
                    hasNonZeroRect &&
                    node->kind != VisualKind::Text &&
                    node->kind != VisualKind::CanvasDraw &&
                    !(node->kind == VisualKind::Box && node->box.isBoxShadow) &&
                    !(node->kind == VisualKind::Vector && node->Vector().stretch == Stretch::None);
                if (canHintBounds) {
                    const float strokeExtra = (node->kind == VisualKind::Vector)
                        ? std::max(2.0f, node->Vector().strokeWidth + 4.0f)
                        : 1.0f;
                    const Rect paddedLocal{
                        rect.x - strokeExtra,
                        rect.y - strokeExtra,
                        rect.width + 2.0f * strokeExtra,
                        rect.height + 2.0f * strokeExtra};
                    outTree.hintNextBounds_ = TransformRectViewportBounds(paddedLocal, world2D, world3D, false);
                    outTree.hasHintNextBounds_ = true;
                } else {
                    outTree.hasHintNextBounds_ = false;
                }

                if (hasNonZeroRect) {
                    count += EmitBoxVisual(outTree, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend, &world, drawBuffer);
                }

                switch (node->kind) {
                    case VisualKind::Text:
                        if (hasNonZeroRect) {
                            count += EmitTextVisual(outTree, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend);
                        }
                        break;
                    case VisualKind::Image:
                        if (hasNonZeroRect) {
                            count += EmitImageVisual(outTree, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend, &world, drawBuffer);
                        }
                        break;
                    case VisualKind::Vector:
                        count += EmitVectorVisual(outTree, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend, &world, drawBuffer);
                        break;
                    case VisualKind::CanvasDraw:
                        if (hasNonZeroRect) {
                            count += EmitCanvasDrawVisual(
                                outTree, drawBuffer, id, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend);
                        }
                        break;
                    case VisualKind::MotionScene:
                        if (hasNonZeroRect) {
                            count += EmitMotionSceneVisual(
                                outTree, world, *node, rect, innerEffOpacity, world2D, world3D, has3D, selfBlend);
                        }
                        break;
                    case VisualKind::MotionStage:
                    case VisualKind::Box:
                    default:
                        break;
                }

                outTree.hasHintNextBounds_ = prevHasHint;
                outTree.hintNextBounds_ = prevHint;
            }

            if (!node->children.empty()) {
                bool needZSort = false;
                std::int32_t firstZ = 0;
                bool sawFirst = false;
                for (VisualNodeId cid : node->children) {
                    if (const VisualNode* ch = world.GetNode(cid)) {
                        if (!sawFirst) {
                            firstZ = ch->layout.zIndex;
                            sawFirst = true;
                        } else if (ch->layout.zIndex != firstZ) {
                            needZSort = true;
                            break;
                        }
                    }
                }
                const bool hasShadowPass =
                    isVisible &&
                    childInheritedShadow != nullptr &&
                    HasAlpha(childInheritedShadow->colorRgba) &&
                    childInheritedShadow->opacity > 0.0f;

                if (!needZSort && !hasShadowPass) {
                    // Zero-allocation fast path for >98% of UI containers with uniform zIndex
                    for (VisualNodeId cid : node->children) {
                        if (world.GetNode(cid) != nullptr) {
                            count += EmitNodeRecursive(
                                mutableWorld,
                                world,
                                drawBuffer,
                                cid,
                                innerEffOpacity,
                                outTree,
                                childInheritedShadow);
                        }
                    }
                } else {
                struct ZChild {
                    VisualNodeId id{};
                    std::int32_t z = 0;
                    std::size_t order = 0u;
                };
                std::vector<ZChild> sorted;
                sorted.reserve(node->children.size());
                for (std::size_t ci = 0u; ci < node->children.size(); ++ci) {
                    if (const VisualNode* ch = world.GetNode(node->children[ci])) {
                        sorted.push_back(ZChild{node->children[ci], ch->layout.zIndex, ci});
                    }
                }
                if (needZSort) {
                    std::sort(sorted.begin(), sorted.end(), [](const ZChild& a, const ZChild& b) {
                        if (a.z != b.z) {
                            return a.z < b.z;
                        }
                        return a.order < b.order;
                    });
                }

                const VisualEffectStyle* passInheritedShadow = childInheritedShadow;
                if (hasShadowPass) {
                    const float rad = childInheritedShadow->dirDeg * kDegToRad;
                    const float scaleOff = has3D ? 1.0f : worldScale;
                    const float dx = std::cos(rad) * childInheritedShadow->depth * scaleOff;
                    const float dy = -std::sin(rad) * childInheritedShadow->depth * scaleOff;
                    const float blurR = std::max(0.0f, childInheritedShadow->radius);
                    std::size_t shadowSpanIndex = std::numeric_limits<std::size_t>::max();
                    const auto bN = static_cast<std::uint32_t>(outTree.nodes_.size());
                    const bool useBlurSpan = (blurR > 0.5f);
                    if (useBlurSpan) {
                        BlurLayerSpan shadowSpan{};
                        shadowSpan.firstNodeId = bN;
                        shadowSpan.endNodeId = bN;
                        shadowSpan.effectMode = UIEffectKind::Blur;
                        shadowSpan.radiusPx = blurR * 0.58f;
                        shadowSpan.worldScale = worldScale;
                        shadowSpan.effectOpacity = std::clamp(childInheritedShadow->opacity, 0.0f, 1.0f);
                        shadowSpan.blendMode = blend;
                        shadowSpan.clipRect = outTree.activeClipRect_;
                        shadowSpan.clipActive = outTree.activeClipEnabled_;
                        shadowSpanIndex = outTree.blurLayerSpans_.size();
                        outTree.blurLayerSpans_.push_back(shadowSpan);
                        outTree.activeBlurSpanDepth_ += 1u;
                        outTree.coalesceBarrierPage_ = outTree.pages_.size();
                    }
                    VisualEffectStyle silhouetteShadow = *childInheritedShadow;
                    if (useBlurSpan) {
                        // Draw overlapping subtree silhouettes at full opacity once in the blur RT,
                        // then modulate by dropShadow.opacity on the final blur composite to avoid double-stacking.
                        silhouetteShadow.opacity = 1.0f;
                    }
                    for (const ZChild& item : sorted) {
                        count += EmitDropShadowSubtreeRecursive(
                            world,
                            item.id,
                            effOpacity,
                            outTree,
                            silhouetteShadow,
                            dx,
                            dy,
                            blurR);
                    }
                    const auto eN = static_cast<std::uint32_t>(outTree.nodes_.size());
                    if (shadowSpanIndex < outTree.blurLayerSpans_.size()) {
                        outTree.blurLayerSpans_[shadowSpanIndex].endNodeId = eN;
                        if (eN <= bN) {
                            outTree.blurLayerSpans_.erase(
                                outTree.blurLayerSpans_.begin() + static_cast<std::ptrdiff_t>(shadowSpanIndex));
                        }
                        if (outTree.activeBlurSpanDepth_ > 0u) {
                            outTree.activeBlurSpanDepth_ -= 1u;
                        }
                        outTree.coalesceBarrierPage_ = outTree.pages_.size();
                    }
                    passInheritedShadow = nullptr;
                }

                for (const ZChild& item : sorted) {
                    count += EmitNodeRecursive(
                        mutableWorld,
                        world,
                        drawBuffer,
                        item.id,
                        innerEffOpacity,
                        outTree,
                        passInheritedShadow);
                }
                }
            }
        }

        outTree.activeClipEnabled_ = prevClipEnabled;
        outTree.activeClipRect_ = prevClipRect;
        outTree.activeLocal3DClipEnabled_ = prevLocal3DClipEnabled;
        outTree.activeLocal3DClipRect_ = prevLocal3DClipRect;
        outTree.activeLocal3DClipRefWorld2D_ = prevLocal3DClipRefWorld2D;

        if (blurSpanIndex < outTree.blurLayerSpans_.size()) {
            const auto spanEndNid = static_cast<std::uint32_t>(outTree.nodes_.size());
            BlurLayerSpan& span = outTree.blurLayerSpans_[blurSpanIndex];
            span.endNodeId = spanEndNid;
            if (span.endNodeId <= span.firstNodeId && span.effectMode != UIEffectKind::BackdropBlur) {
                outTree.blurLayerSpans_.erase(
                    outTree.blurLayerSpans_.begin() + static_cast<std::ptrdiff_t>(blurSpanIndex));
            }
            if (outTree.activeBlurSpanDepth_ > 0u) {
                outTree.activeBlurSpanDepth_ -= 1u;
            }
            outTree.coalesceBarrierPage_ = outTree.pages_.size();
        }

        if (mutableWorld) {
            if (VisualNode* mutNode = mutableWorld->GetNode(id)) {
                mutNode->layout.renderNodeId = nodeRenderStart;
                mutNode->layout.renderNodeCount = static_cast<std::uint32_t>(
                    std::max<std::size_t>(outTree.nodes_.size() - nodeRenderStart, count));
            }
        }
        return count;
}

std::size_t VisualRenderAdapter::EmitDropShadowLeafSilhouette(
    PagedRenderTree& outTree,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend,
    const VisualEffectStyle& dropShadow,
    float dx,
    float dy,
    float blurR,
    bool wrapWithBlurSpan) {
    const ScopedBlendMode blendGuard(outTree.activeBlendMode_, blend);
    if (rect.width <= 0.0f || rect.height <= 0.0f ||
        !HasAlpha(dropShadow.colorRgba) || dropShadow.opacity <= 0.0f) {
        return 0u;
    }
    const float effShadowOpacity = effOpacity * dropShadow.opacity;
    const Color shadowCol = UnpackRgba32(dropShadow.colorRgba, effShadowOpacity);
    if (shadowCol.a <= 0.0f) {
        return 0u;
    }
    const VisualImageData& imgData = node.Image();
    const bool hasOwnBoxVisual =
        !node.layout.suppressNativeBoxVisual &&
        ((node.box.bgOpacity > 0.001f && (HasAlpha(node.box.bgRgba) || node.box.bgGradId > 0)) ||
         (imgData.HasNonVisualBrushSource() && HasAlpha(imgData.tintRgba)) ||
         (HasPositiveThickness(node.box.borderThickness) &&
          (HasAlpha(node.box.borderRgba) || node.box.borderGradId > 0)));

    Matrix2D shadowWorld2D = world2D;
    shadowWorld2D.tx += dx;
    shadowWorld2D.ty += dy;
    const Rect shiftedRect = has3D
        ? Rect{rect.x + dx, rect.y + dy, rect.width, rect.height}
        : rect;
    const Matrix2D& shifted2D = has3D ? world2D : shadowWorld2D;

    if (node.kind == VisualKind::Vector || (node.kind == VisualKind::Text && !hasOwnBoxVisual)) {
        std::size_t shadowSpanIndex = std::numeric_limits<std::size_t>::max();
        const auto bN = static_cast<std::uint32_t>(outTree.nodes_.size());
        const float leafScale = std::max(0.25f, 0.5f * (std::hypot(world2D.m00, world2D.m01) + std::hypot(world2D.m10, world2D.m11)));
        if (wrapWithBlurSpan && blurR > 0.5f) {
            BlurLayerSpan shadowSpan{};
            shadowSpan.firstNodeId = bN;
            shadowSpan.endNodeId = bN;
            shadowSpan.effectMode = UIEffectKind::Blur;
            shadowSpan.radiusPx = blurR;
            shadowSpan.worldScale = leafScale;
            shadowSpan.effectOpacity = 1.0f;
            shadowSpan.blendMode = blend;
            shadowSpan.clipRect = outTree.activeClipRect_;
            shadowSpan.clipActive = outTree.activeClipEnabled_;
            shadowSpanIndex = outTree.blurLayerSpans_.size();
            outTree.blurLayerSpans_.push_back(shadowSpan);
            outTree.activeBlurSpanDepth_ += 1u;
            outTree.coalesceBarrierPage_ = outTree.pages_.size();
        }
        std::size_t emitted = 0u;
        if (node.kind == VisualKind::Vector) {
            const VisualVectorData& srcVec = node.Vector();
            VisualNode shadowVecNode{};
            shadowVecNode.id = node.id;
            shadowVecNode.kind = node.kind;
            auto& sv = shadowVecNode.EnsureVectorData();
            sv = srcVec;
            const bool hasSrcImg =
                imgData.HasNonVisualBrushSource() && HasAlpha(imgData.tintRgba) && srcVec.fillOpacity > 0.001f;
            if (hasSrcImg) {
                auto& si = shadowVecNode.EnsureImageData();
                si = imgData;
                si.tintRgba = dropShadow.colorRgba;
            }
            const bool hasSrcFill =
                (HasAlpha(srcVec.fillRgba) || srcVec.fillGradId > 0) &&
                srcVec.fillOpacity > 0.001f;
            const bool hasSrcStroke =
                (HasAlpha(srcVec.strokeRgba) || srcVec.strokeGradId > 0) &&
                srcVec.strokeWidth > 0.0f &&
                srcVec.strokeOpacity > 0.001f;
            if (hasSrcFill) {
                sv.fillRgba = dropShadow.colorRgba;
                sv.fillGradId = -1;
                sv.strokeRgba = 0u;
                sv.strokeGradId = -1;
            } else if (hasSrcStroke) {
                sv.strokeRgba = dropShadow.colorRgba;
                sv.strokeGradId = -1;
            }
            emitted = EmitVectorVisual(
                outTree, shadowVecNode, shiftedRect, effShadowOpacity, shifted2D, world3D, has3D, blend);
        } else {
            VisualNode shadowTextNode{};
            shadowTextNode.id = node.id;
            shadowTextNode.kind = node.kind;
            shadowTextNode.layout.padding = node.EffectivePadding();
            auto& st = shadowTextNode.EnsureTextData();
            st = node.Text();
            st.fgRgba = dropShadow.colorRgba;
            st.fgGradId = -1;
            st.selLenCp = 0;
            st.showCaret = false;
            emitted = EmitTextVisual(
                outTree, shadowTextNode, shiftedRect, effShadowOpacity, shifted2D, world3D, has3D, blend, true);
        }
        const auto eN = static_cast<std::uint32_t>(outTree.nodes_.size());
        for (std::uint32_t k = bN; k < eN; ++k) {
            outTree.nodes_[k].sourceElement = &node;
        }
        if (shadowSpanIndex < outTree.blurLayerSpans_.size()) {
            outTree.blurLayerSpans_[shadowSpanIndex].endNodeId = eN;
            if (eN <= bN) {
                outTree.blurLayerSpans_.erase(
                    outTree.blurLayerSpans_.begin() + static_cast<std::ptrdiff_t>(shadowSpanIndex));
            }
            if (outTree.activeBlurSpanDepth_ > 0u) {
                outTree.activeBlurSpanDepth_ -= 1u;
            }
            outTree.coalesceBarrierPage_ = outTree.pages_.size();
        }
        return emitted;
    }

    if (!hasOwnBoxVisual && !node.box.isBoxShadow &&
        node.kind != VisualKind::Image && node.kind != VisualKind::CanvasDraw &&
        node.kind != VisualKind::MotionScene) {
        return 0u;
    }
    const bool hollowBorderOnly =
        !node.box.isBoxShadow &&
        !imgData.HasNonVisualBrushSource() &&
        !HasAlpha(node.box.bgRgba) &&
        node.box.bgGradId <= 0 &&
        HasPositiveThickness(node.box.borderThickness);
    std::size_t boxShadowSpanIdx = std::numeric_limits<std::size_t>::max();
    const auto bN = static_cast<std::uint32_t>(outTree.nodes_.size());
    if (hollowBorderOnly) {
        (void)outTree.AllocateBorderRingNode(
            rect.x + (has3D ? dx : 0.0f),
            rect.y + (has3D ? dy : 0.0f),
            rect.width,
            rect.height,
            shadowCol,
            node.box.cornerRadius,
            node.box.borderThickness,
            &node);
    } else if (node.box.isBoxShadow && wrapWithBlurSpan && blurR > 0.5f) {
        BlurLayerSpan shadowSpan{};
        shadowSpan.firstNodeId = bN;
        shadowSpan.endNodeId = bN;
        shadowSpan.effectMode = UIEffectKind::Blur;
        shadowSpan.radiusPx = blurR;
        shadowSpan.effectOpacity = 1.0f;
        shadowSpan.blendMode = blend;
        shadowSpan.clipRect = outTree.activeClipRect_;
        shadowSpan.clipActive = outTree.activeClipEnabled_;
        boxShadowSpanIdx = outTree.blurLayerSpans_.size();
        outTree.blurLayerSpans_.push_back(shadowSpan);
        outTree.activeBlurSpanDepth_ += 1u;
        outTree.coalesceBarrierPage_ = outTree.pages_.size();

        (void)outTree.AllocateRoundedRectNode(
            rect.x + (has3D ? dx : 0.0f),
            rect.y + (has3D ? dy : 0.0f),
            rect.width,
            rect.height,
            shadowCol,
            node.box.cornerRadius,
            &node);
    } else {
        const bool useSoftSdf = wrapWithBlurSpan && blurR > 0.5f;
        const float boxBlur = useSoftSdf ? std::clamp(blurR, 1.5f, 1023.0f) : 0.0f;
        const Rect shadowRect{
            rect.x - boxBlur,
            rect.y - boxBlur,
            rect.width + 2.0f * boxBlur,
            rect.height + 2.0f * boxBlur};
        const std::uint32_t shadowNid = outTree.AllocateRoundedRectNode(
            shadowRect.x + (has3D ? dx : 0.0f),
            shadowRect.y + (has3D ? dy : 0.0f),
            shadowRect.width,
            shadowRect.height,
            shadowCol,
            node.box.cornerRadius,
            &node);
        if (useSoftSdf && shadowNid < outTree.nodes_.size()) {
            RenderNodeDescriptor& sDesc = outTree.nodes_[shadowNid];
            const float uniformR = std::max({
                node.box.cornerRadius.topLeft,
                node.box.cornerRadius.topRight,
                node.box.cornerRadius.bottomRight,
                node.box.cornerRadius.bottomLeft});
            const std::uint16_t hi11 = static_cast<std::uint16_t>(
                std::clamp<long>(std::lround(boxBlur * 2.0f), 3L, 2047L));
            sDesc.primType = AeroPrimType::SdfRoundedRect;
            sDesc.softFeatherPx = boxBlur;
            sDesc.sdfPadPx = boxBlur;
            sDesc.cornerRadius = uniformR;
            sDesc.encodedSdfParams = PackSdfRoundedRectParams(uniformR, 0.0f);
            sDesc.encodedPrimExtra = static_cast<std::uint16_t>(hi11 << 5u);
            outTree.WriteQuadVertices(sDesc);
        }
    }
    const auto eN = static_cast<std::uint32_t>(outTree.nodes_.size());
    ApplyNodeTransform(outTree, bN, eN, shifted2D, world3D, has3D, blend);
    if (boxShadowSpanIdx < outTree.blurLayerSpans_.size()) {
        outTree.blurLayerSpans_[boxShadowSpanIdx].endNodeId = eN;
        if (eN <= bN) {
            outTree.blurLayerSpans_.erase(
                outTree.blurLayerSpans_.begin() + static_cast<std::ptrdiff_t>(boxShadowSpanIdx));
        }
        if (outTree.activeBlurSpanDepth_ > 0u) {
            outTree.activeBlurSpanDepth_ -= 1u;
        }
        outTree.coalesceBarrierPage_ = outTree.pages_.size();
    }
    return (eN - bN);
}

std::size_t VisualRenderAdapter::EmitDropShadowSubtreeRecursive(
    const VisualWorld& world,
    VisualNodeId id,
    float parentOpacity,
    PagedRenderTree& outTree,
    const VisualEffectStyle& dropShadow,
    float dx,
    float dy,
    float blurR) {
    const VisualNode* node = world.GetNode(id);
    if (!node || node->layout.visibility != Visibility::Visible) {
        return 0u;
    }
    const float effOpacity = std::clamp(parentOpacity * node->layout.opacity, 0.0f, 1.0f);
    if (effOpacity <= 0.001f) {
        return 0u;
    }
    const Rect& rect = node->layout.layoutRect;
    const Matrix2D& world2D = node->layout.worldTransform;
    const Matrix4x4& world3D = node->WorldMatrix3D();
    const bool has3D = node->layout.hasPerspective3D;
    const BlendingMode blend = node->transform2D.blendMode;
    const ScopedBlendMode blendGuard(outTree.activeBlendMode_, blend);

    const bool prevClipEnabled = outTree.activeClipEnabled_;
    const Rect prevClipRect = outTree.activeClipRect_;
    const bool clipsSelf = node->layout.clipToBounds || node->layout.needsLayoutClip ||
                           (node->layout.layoutMode == LayoutMode::ScrollViewport);
    bool skipClipped = false;
    if (clipsSelf) {
        const Rect nodeWorldBounds = TransformRectViewportBounds(rect, world2D, world3D, has3D);
        const Rect shiftedClipBounds{
            nodeWorldBounds.x + dx,
            nodeWorldBounds.y + dy,
            nodeWorldBounds.width,
            nodeWorldBounds.height};
        const Rect newClip = prevClipEnabled
            ? IntersectRects(prevClipRect, shiftedClipBounds)
            : shiftedClipBounds;
        if (newClip.width <= 0.0f || newClip.height <= 0.0f) {
            skipClipped = true;
        } else if (!CanSkipLeafTextClip(*node, rect, world2D, has3D, outTree)) {
            outTree.activeClipEnabled_ = true;
            outTree.activeClipRect_ = newClip;
        }
    }

    std::size_t count = 0u;
    if (!skipClipped) {
        count += EmitDropShadowLeafSilhouette(
            outTree,
            *node,
            rect,
            effOpacity,
            world2D,
            world3D,
            has3D,
            blend,
            dropShadow,
            dx,
            dy,
            blurR,
            false);

        if (!node->children.empty()) {
            bool uniformZ = (node->children.size() <= 1u);
            if (!uniformZ) {
                std::int32_t firstZ = 0;
                bool hasFirstZ = false;
                uniformZ = true;
                for (VisualNodeId cid : node->children) {
                    if (const VisualNode* ch = world.GetNode(cid)) {
                        if (!hasFirstZ) {
                            firstZ = ch->layout.zIndex;
                            hasFirstZ = true;
                        } else if (ch->layout.zIndex != firstZ) {
                            uniformZ = false;
                            break;
                        }
                    }
                }
            }
            if (uniformZ) {
                for (VisualNodeId cid : node->children) {
                    count += EmitDropShadowSubtreeRecursive(
                        world,
                        cid,
                        effOpacity,
                        outTree,
                        dropShadow,
                        dx,
                        dy,
                        blurR);
                }
            } else {
                struct ZChild {
                    VisualNodeId id{};
                    std::int32_t z = 0;
                    std::size_t order = 0u;
                };
                std::vector<ZChild> sorted;
                sorted.reserve(node->children.size());
                for (std::size_t ci = 0u; ci < node->children.size(); ++ci) {
                    if (const VisualNode* ch = world.GetNode(node->children[ci])) {
                        sorted.push_back(ZChild{node->children[ci], ch->layout.zIndex, ci});
                    }
                }
                std::sort(sorted.begin(), sorted.end(), [](const ZChild& a, const ZChild& b) {
                    if (a.z != b.z) {
                        return a.z < b.z;
                    }
                    return a.order < b.order;
                });
                for (const ZChild& item : sorted) {
                    count += EmitDropShadowSubtreeRecursive(
                        world,
                        item.id,
                        effOpacity,
                        outTree,
                        dropShadow,
                        dx,
                        dy,
                        blurR);
                }
            }
        }
    }
    outTree.activeClipEnabled_ = prevClipEnabled;
    outTree.activeClipRect_ = prevClipRect;
    return count;
}

std::size_t VisualRenderAdapter::BuildPagedRenderTree(
    const VisualWorld& world,
    const DrawingCommandBuffer* drawBuffer,
    PagedRenderTree& outTree,
    UIResourceStore* resourceStore) const {
    outTree.Clear();
    UIResourceStore* const resolvedStore = resourceStore ? resourceStore : const_cast<UIResourceStore*>(world.ResourceStore());
    outTree.SetResourceStore(resolvedStore);
    if (resolvedStore != nullptr) {
        resolvedStore->BeginPathMaskFrame();
    }
    if (!world.Root().IsValid()) {
        return 0u;
    }
    outTree.ReserveCapacity(world.LiveNodeCount() * 2u);
    return EmitNodeRecursive(nullptr, world, drawBuffer, world.Root(), 1.0f, outTree);
}

std::size_t VisualRenderAdapter::SyncPagedRenderTree(
    VisualWorld& world,
    const DrawingCommandBuffer* drawBuffer,
    PagedRenderTree& outTree,
    UIResourceStore* resourceStore) const {
    UIResourceStore* store = resourceStore ? resourceStore : world.ResourceStore();
    outTree.SetResourceStore(store);

    const std::uint64_t drawVer =
        (drawBuffer && !drawBuffer->Empty()) ? drawBuffer->GlobalVersion() : 0u;
    const bool drawBufferUnchanged = (drawVer == outTree.SyncedDrawBufferVersion());

    // Fast Path 1: nothing dirty and render tree already matches this world & structure version
    if (!world.HasAnyDirty() &&
        !world.IsStructureDirty() &&
        drawBufferUnchanged &&
        outTree.MatchesSyncedWorldState(world.WorldInstanceId(), world.StructureVersion())) {
        return outTree.NodeCount();
    }

    // Fast Path 2: visual-only leaf box (solid / gradient / bordered) updates in place
    const auto& dirtyList = world.DirtyNodes();
    if (!world.IsStructureDirty() &&
        drawBufferUnchanged &&
        !dirtyList.empty() &&
        outTree.MatchesSyncedWorldState(world.WorldInstanceId(), world.StructureVersion())) {
        bool allPatched = true;
        for (VisualNodeId id : dirtyList) {
            const VisualNode* node = world.GetNode(id);
            if (!node || !node->alive || !node->children.empty() ||
                node->kind != VisualKind::Box ||
                node->layout.visibility != Visibility::Visible ||
                node->layout.suppressNativeBoxVisual ||
                (node->layout.renderNodeCount != 1u && node->layout.renderNodeCount != 2u) ||
                node->layout.hasPerspective3D ||
                node->box.isBoxShadow ||
                node->box.borderGradId > 0 ||
                node->Image().HasSource() ||
                node->Effect().kind != UIEffectKind::None ||
                node->OpacityMask().enabled ||
                node->layout.layoutRect.width <= 0.0f ||
                node->layout.layoutRect.height <= 0.0f ||
                (drawBuffer != nullptr && drawBuffer->HasCommands(id))) {
                allPatched = false;
                break;
            }
            float effOpacity = std::clamp(node->layout.opacity, 0.0f, 1.0f);
            BlendingMode effBlend = node->transform2D.blendMode;
            VisualNodeId curParent = node->parent;
            int depth = 0;
            while (curParent.IsValid() && depth < 128) {
                const VisualNode* p = world.GetNode(curParent);
                if (!p ||
                    p->layout.visibility != Visibility::Visible ||
                    p->layout.hasPerspective3D ||
                    p->Effect().kind != UIEffectKind::None ||
                    p->OpacityMask().enabled) {
                    allPatched = false;
                    break;
                }
                effOpacity *= std::clamp(p->layout.opacity, 0.0f, 1.0f);
                if (effBlend == BlendingMode::Normal && p->transform2D.blendMode != BlendingMode::Normal) {
                    effBlend = p->transform2D.blendMode;
                }
                curParent = p->parent;
                ++depth;
            }
            if (!allPatched || curParent.IsValid()) {
                allPatched = false;
                break;
            }
            const bool hasBorder = HasPositiveThickness(node->box.borderThickness);
            const Color borderColor = UnpackRgba32(node->box.borderRgba, effOpacity);
            const bool hasVisBorder = hasBorder && (borderColor.a > 0.0f);
            Rect bgRect = node->layout.layoutRect;
            CornerRadius bgRadii = node->box.cornerRadius;
            if (hasBorder) {
                const float insetScale = hasVisBorder ? 0.5f : 1.0f;
                const float inL = std::max(0.0f, node->box.borderThickness.left) * insetScale;
                const float inT = std::max(0.0f, node->box.borderThickness.top) * insetScale;
                const float inR = std::max(0.0f, node->box.borderThickness.right) * insetScale;
                const float inB = std::max(0.0f, node->box.borderThickness.bottom) * insetScale;
                bgRect.x += inL;
                bgRect.y += inT;
                bgRect.width = std::max(0.0f, bgRect.width - (inL + inR));
                bgRect.height = std::max(0.0f, bgRect.height - (inT + inB));
                bgRadii.topLeft = std::max(0.0f, bgRadii.topLeft - std::max(inL, inT));
                bgRadii.topRight = std::max(0.0f, bgRadii.topRight - std::max(inR, inT));
                bgRadii.bottomRight = std::max(0.0f, bgRadii.bottomRight - std::max(inR, inB));
                bgRadii.bottomLeft = std::max(0.0f, bgRadii.bottomLeft - std::max(inL, inB));
            }
            const float effFillOp = std::clamp(effOpacity * node->box.bgOpacity, 0.0f, 1.0f);
            const bool hasBgGrad = node->box.bgGradId > 0;
            const bool hasVisFill = (hasBgGrad || HasAlpha(node->box.bgRgba)) &&
                                    effFillOp > 0.001f &&
                                    bgRect.width > 0.0f &&
                                    bgRect.height > 0.0f;
            const std::uint32_t expectedCount = (hasVisFill ? 1u : 0u) + (hasVisBorder ? 1u : 0u);
            if (expectedCount == 0u || expectedCount != node->layout.renderNodeCount) {
                allPatched = false;
                break;
            }
            std::uint32_t cursorNid = node->layout.renderNodeId;
            if (hasVisFill) {
                if (hasBgGrad) {
                    if (node->layout.effectiveRtl) {
                        allPatched = false;
                        break;
                    }
                    if (!outTree.UpdateGradientBoxNodeInPlace(
                            cursorNid,
                            bgRect,
                            static_cast<std::uint32_t>(node->box.bgGradId),
                            Color{1.0f, 1.0f, 1.0f, effFillOp},
                            bgRadii,
                            node->layout.worldTransform,
                            effBlend)) {
                        allPatched = false;
                        break;
                    }
                } else {
                    if (!outTree.UpdateSolidBoxNodeInPlace(
                            cursorNid,
                            bgRect,
                            UnpackRgba32(node->box.bgRgba, effFillOp),
                            bgRadii,
                            node->layout.worldTransform,
                            effBlend)) {
                        allPatched = false;
                        break;
                    }
                }
                ++cursorNid;
            }
            if (hasVisBorder) {
                if (!outTree.UpdateBorderRingNodeInPlace(
                        cursorNid,
                        node->layout.layoutRect,
                        borderColor,
                        node->box.cornerRadius,
                        node->box.borderThickness,
                        node->layout.worldTransform,
                        effBlend)) {
                    allPatched = false;
                    break;
                }
            }
        }
        if (allPatched) {
            world.ClearDirtyFlags();
            return outTree.NodeCount();
        }
    }

    if (store != nullptr) {
        store->BeginPathMaskFrame();
    }
    outTree.Clear();
    outTree.SetResourceStore(store);
    if (!world.Root().IsValid()) {
        outTree.SetSyncedWorldState(world.WorldInstanceId(), world.StructureVersion(), drawVer);
        world.ClearDirtyFlags();
        return 0u;
    }
    outTree.ReserveCapacity(world.LiveNodeCount() * 2u);
    const std::size_t count =
        EmitNodeRecursive(&world, world, drawBuffer, world.Root(), 1.0f, outTree);
    outTree.SetSyncedWorldState(world.WorldInstanceId(), world.StructureVersion(), drawVer);
    world.ClearDirtyFlags();
    return count;
}

} // namespace aero
