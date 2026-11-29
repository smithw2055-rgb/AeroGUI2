#include "aero/render/RenderFramePacket.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

#include "aero/asset/GradientBrush.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "RenderInternal.hpp"

namespace aero {

namespace {

constexpr std::uint32_t kUnifiedUiAtlasSize = 1024u;

[[nodiscard]] const FontAtlas& ResolveFontAtlasForPacket(const PagedRenderTree& tree) noexcept {
    if (const UIResourceStore* store = tree.ResourceStore()) {
        if (const FontAtlas* fonts = store->TryFonts()) {
            return *fonts;
        }
    }
    return FontAtlas::Instance();
}

[[nodiscard]] const ImageAtlas& ResolveImageAtlasForPacket(const PagedRenderTree& tree) noexcept {
    if (const UIResourceStore* store = tree.ResourceStore()) {
        if (const ImageAtlas* images = store->TryImages()) {
            return *images;
        }
    }
    return ImageAtlas::Instance();
}

[[nodiscard]] const GradientBrushRegistry& ResolveGradientRegistryForPacket(const PagedRenderTree& tree) noexcept {
    if (const UIResourceStore* store = tree.ResourceStore()) {
        return store->GradientBrushes();
    }
    return GradientBrushRegistry::Instance();
}

void BakeGradientRowsForPacket(
    const GradientBrushRegistry& registry,
    std::uint32_t atlasSize,
    std::uint32_t minAllowedRow,
    std::uint8_t* bufferRgba8) {
    if (!bufferRgba8 || atlasSize == 0u) {
        return;
    }

    const std::uint32_t bottomRow = atlasSize - 1u;
    const std::size_t lastTexel =
        (static_cast<std::size_t>(bottomRow) * atlasSize + (atlasSize - 1u)) * 4u;
    bufferRgba8[lastTexel + 0u] = 255u;
    bufferRgba8[lastTexel + 1u] = 255u;
    bufferRgba8[lastTexel + 2u] = 255u;
    bufferRgba8[lastTexel + 3u] = 255u;

    auto writeFloatTexel = [&](std::uint32_t tx, std::uint32_t atlasRow, float val) noexcept {
        if (tx >= atlasSize || atlasRow >= atlasSize) {
            return;
        }
        std::uint32_t bits = 0u;
        std::memcpy(&bits, &val, sizeof(float));
        const std::size_t off = (static_cast<std::size_t>(atlasRow) * atlasSize + tx) * 4u;
        bufferRgba8[off + 0u] = static_cast<std::uint8_t>(bits & 0xFFu);
        bufferRgba8[off + 1u] = static_cast<std::uint8_t>((bits >> 8u) & 0xFFu);
        bufferRgba8[off + 2u] = static_cast<std::uint8_t>((bits >> 16u) & 0xFFu);
        bufferRgba8[off + 3u] = static_cast<std::uint8_t>((bits >> 24u) & 0xFFu);
    };

    const std::size_t brushCount = registry.BrushCount();
    GradientEvalPod brushDesc{};
    for (std::size_t idx = 0u; idx < brushCount; ++idx) {
        if (atlasSize < 4u + static_cast<std::uint32_t>(idx * 2u)) {
            break;
        }
        const std::uint32_t rampRow = atlasSize - 2u - static_cast<std::uint32_t>(idx * 2u);
        if (rampRow == 0u || rampRow - 1u < minAllowedRow) {
            break;
        }
        const std::uint32_t metaRow = rampRow - 1u;
        const auto brushId = static_cast<std::uint32_t>(idx + 1u);
        if (!registry.TryGetEvalPod(brushId, brushDesc)) {
            continue;
        }

        const std::uint32_t rampWidth = std::min<std::uint32_t>(atlasSize, GradientEvalPod::kLutWidth);
        if (rampWidth == GradientEvalPod::kLutWidth) {
            std::memcpy(
                bufferRgba8 + static_cast<std::size_t>(rampRow) * atlasSize * 4u,
                brushDesc.bakedRampRgba8.data(),
                GradientEvalPod::kLutWidth * 4u);
        } else if (rampWidth > 1u) {
            for (std::uint32_t x = 0u; x < rampWidth; ++x) {
                const float t = static_cast<float>(x) / static_cast<float>(rampWidth - 1u);
                const Color c = SampleGradientPodAtT(brushDesc, t);
                const std::uint32_t packed = PackColorRgba8(c, 1.0f);
                const std::size_t off = (static_cast<std::size_t>(rampRow) * atlasSize + x) * 4u;
                bufferRgba8[off + 0u] = static_cast<std::uint8_t>(packed & 0xFFu);
                bufferRgba8[off + 1u] = static_cast<std::uint8_t>((packed >> 8u) & 0xFFu);
                bufferRgba8[off + 2u] = static_cast<std::uint8_t>((packed >> 16u) & 0xFFu);
                bufferRgba8[off + 3u] = static_cast<std::uint8_t>((packed >> 24u) & 0xFFu);
            }
        }

        const std::size_t m0Off = static_cast<std::size_t>(metaRow) * atlasSize * 4u;
        bufferRgba8[m0Off + 0u] = static_cast<std::uint8_t>(brushDesc.kind);
        bufferRgba8[m0Off + 1u] = static_cast<std::uint8_t>(brushDesc.mappingMode);
        bufferRgba8[m0Off + 2u] = static_cast<std::uint8_t>(brushDesc.spreadMethod);
        bufferRgba8[m0Off + 3u] = static_cast<std::uint8_t>(
            std::clamp(brushDesc.opacity, 0.0f, 1.0f) * 255.0f + 0.5f);

        if (brushDesc.kind == GradientBrushKind::Linear) {
            writeFloatTexel(1u, metaRow, brushDesc.startPoint.x);
            writeFloatTexel(2u, metaRow, brushDesc.startPoint.y);
            writeFloatTexel(3u, metaRow, brushDesc.endPoint.x);
            writeFloatTexel(4u, metaRow, brushDesc.endPoint.y);
        } else {
            writeFloatTexel(1u, metaRow, brushDesc.center.x);
            writeFloatTexel(2u, metaRow, brushDesc.center.y);
            writeFloatTexel(3u, metaRow, brushDesc.gradientOrigin.x);
            writeFloatTexel(4u, metaRow, brushDesc.gradientOrigin.y);
        }
        writeFloatTexel(5u, metaRow, brushDesc.radiusX);
        writeFloatTexel(6u, metaRow, brushDesc.radiusY);
    }
}

[[nodiscard]] RectU32 QuantizeRectToU32(
    const Rect& r,
    std::uint32_t maxW,
    std::uint32_t maxH) noexcept {
    const int hiW = static_cast<int>(std::min<std::uint32_t>(maxW, 0x3FFFFFFFu));
    const int hiH = static_cast<int>(std::min<std::uint32_t>(maxH, 0x3FFFFFFFu));
    const int x0 = render::detail::SafeFloorToInt(r.x, 0, hiW);
    const int y0 = render::detail::SafeFloorToInt(r.y, 0, hiH);
    const int x1 = render::detail::SafeCeilToInt(r.x + std::max(0.0f, r.width), 0, hiW);
    const int y1 = render::detail::SafeCeilToInt(r.y + std::max(0.0f, r.height), 0, hiH);
    if (x1 <= x0 || y1 <= y0) {
        return RectU32{static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y0), 0u, 0u};
    }
    return RectU32{
        static_cast<std::uint32_t>(x0),
        static_cast<std::uint32_t>(y0),
        static_cast<std::uint32_t>(x1 - x0),
        static_cast<std::uint32_t>(y1 - y0)};
}

[[nodiscard]] RectU32 QuantizeScissorRectToU32(
    const Rect& r,
    std::uint32_t maxW,
    std::uint32_t maxH) noexcept {
    const int hiW = static_cast<int>(std::min<std::uint32_t>(maxW, 0x3FFFFFFFu));
    const int hiH = static_cast<int>(std::min<std::uint32_t>(maxH, 0x3FFFFFFFu));
    const int x0 = render::detail::SafeCeilToInt(r.x - 0.5f, 0, hiW);
    const int y0 = render::detail::SafeCeilToInt(r.y - 0.5f, 0, hiH);
    const int x1 = render::detail::SafeCeilToInt(r.x + std::max(0.0f, r.width) - 0.5f, x0, hiW);
    const int y1 = render::detail::SafeCeilToInt(r.y + std::max(0.0f, r.height) - 0.5f, y0, hiH);
    if (x1 <= x0 || y1 <= y0) {
        return RectU32{static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y0), 0u, 0u};
    }
    return RectU32{
        static_cast<std::uint32_t>(x0),
        static_cast<std::uint32_t>(y0),
        static_cast<std::uint32_t>(x1 - x0),
        static_cast<std::uint32_t>(y1 - y0)};
}

[[nodiscard]] Rect UnionRect(const Rect& a, const Rect& b) noexcept {
    const float minX = std::min(a.x, b.x);
    const float minY = std::min(a.y, b.y);
    const float maxX = std::max(a.x + std::max(0.0f, a.width), b.x + std::max(0.0f, b.width));
    const float maxY = std::max(a.y + std::max(0.0f, a.height), b.y + std::max(0.0f, b.height));
    return Rect{minX, minY, std::max(0.0f, maxX - minX), std::max(0.0f, maxY - minY)};
}

[[nodiscard]] bool RectsStrictlyDisjoint(const Rect& a, const Rect& b) noexcept {
    const float aRight = a.x + std::max(0.0f, a.width);
    const float aBottom = a.y + std::max(0.0f, a.height);
    const float bRight = b.x + std::max(0.0f, b.width);
    const float bBottom = b.y + std::max(0.0f, b.height);
    return aRight <= b.x || bRight <= a.x || aBottom <= b.y || bBottom <= a.y;
}

[[nodiscard]] Rect IntersectBoundsWithScissor(const Rect& b, const RectU32& s) noexcept {
    const float sRight = static_cast<float>(s.x + s.width);
    const float sBottom = static_cast<float>(s.y + s.height);
    const float x0 = std::max(b.x, static_cast<float>(s.x));
    const float y0 = std::max(b.y, static_cast<float>(s.y));
    const float x1 = std::min(b.x + std::max(0.0f, b.width), sRight);
    const float y1 = std::min(b.y + std::max(0.0f, b.height), sBottom);
    return Rect{x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

struct PageCoalesceGroup {
    std::uint32_t textureId = 0u;
    std::uint32_t customBrushId = 0u;
    BlendingMode blendMode = BlendingMode::Normal;
    bool scissorActive = false;
    RectU32 scissorRectPx{};
    std::vector<std::uint32_t> pageIndices;
    Rect unionBounds{};
    bool hasValidBounds = false;
};

void EmitBatchGroups(
    const PagedRenderTree& tree,
    const std::vector<PageCoalesceGroup>& groups,
    RenderFramePacket& outPacket,
    std::vector<RenderBatchRecord>& outBatches) {
    const auto& pages = tree.Pages();
    for (const PageCoalesceGroup& g : groups) {
        const std::uint32_t batchFirstVert = static_cast<std::uint32_t>(outPacket.vertices.size());
        const std::uint32_t batchFirstClipW = outPacket.hasAnyPerspective3D
            ? static_cast<std::uint32_t>(outPacket.clipW.size())
            : RenderBatchRecord::kNoClipW;
        std::uint32_t batchVertCount = 0u;
        bool batchHasPersp = false;

        for (const std::uint32_t pageIdx : g.pageIndices) {
            const CommandPage& page = pages[pageIdx];
            const std::uint32_t activeVerts = std::min<std::uint32_t>(
                page.header.vertexCount,
                static_cast<std::uint32_t>(kVerticesPerCommandPage));
            if (activeVerts == 0u) {
                continue;
            }
            const std::size_t oldSize = outPacket.vertices.size();
            outPacket.vertices.resize(oldSize + activeVerts);
            std::memcpy(
                outPacket.vertices.data() + oldSize,
                page.vertices.data(),
                static_cast<std::size_t>(activeVerts) * sizeof(AeroVertex));

            if (outPacket.hasAnyPerspective3D) {
                const float* srcClipW = tree.PageVertexClipW(pageIdx);
                const std::size_t oldCwSize = outPacket.clipW.size();
                outPacket.clipW.resize(oldCwSize + activeVerts);
                if (srcClipW != nullptr) {
                    std::memcpy(
                        outPacket.clipW.data() + oldCwSize,
                        srcClipW,
                        static_cast<std::size_t>(activeVerts) * sizeof(float));
                } else {
                    std::fill_n(outPacket.clipW.data() + oldCwSize, activeVerts, 1.0f);
                }
                if ((page.header.flags & CommandPageFlag_HasPerspective3D) != 0u) {
                    batchHasPersp = true;
                }
            }
            batchVertCount += activeVerts;
        }

        if (batchVertCount == 0u) {
            continue;
        }

        RenderBatchRecord rec{};
        rec.pipeline = RenderPipelineKind::UberUi;
        rec.firstVertex = batchFirstVert;
        rec.vertexCount = batchVertCount;
        rec.firstClipW = batchHasPersp ? batchFirstClipW : RenderBatchRecord::kNoClipW;
        rec.hasPerspective3D = batchHasPersp;
        rec.imageSlotId = g.textureId;
        rec.blendMode = g.blendMode;
        rec.scissorActive = g.scissorActive;
        rec.scissorRectPx = g.scissorRectPx;
        if (g.customBrushId > 0u) {
            if (const CustomBrushBatchState* cb = tree.GetCustomBrushState(g.customBrushId)) {
                rec.pipeline = RenderPipelineKind::CustomBrush;
                rec.imageSlotId = cb->textureId0;
                rec.auxImageSlotId = cb->textureId1;
                rec.customShader = cb->externalShader;
                rec.customShaderKey = cb->shaderKey;
                rec.customUserParams = cb->userParams;
                rec.customUserParamBytes = cb->userParamBytes;
            }
        }
        outBatches.push_back(rec);
    }
}

void AppendPageToCoalesceGroups(
    const PagedRenderTree& tree,
    std::uint32_t pageIdx,
    std::uint32_t textureId,
    std::uint32_t customBrushId,
    BlendingMode blendMode,
    bool scissorActive,
    const RectU32& scissorRectPx,
    float effDpiScale,
    std::vector<PageCoalesceGroup>& ioGroups) {
    Rect pageBounds{};
    bool hasBounds = tree.ComputePageScreenBoundsConst(pageIdx, pageBounds);
    if (hasBounds && effDpiScale != 1.0f) {
        pageBounds = Rect{
            pageBounds.x * effDpiScale,
            pageBounds.y * effDpiScale,
            pageBounds.width * effDpiScale,
            pageBounds.height * effDpiScale};
    }
    if (hasBounds && scissorActive) {
        pageBounds = IntersectBoundsWithScissor(pageBounds, scissorRectPx);
        if (pageBounds.width <= 0.0f || pageBounds.height <= 0.0f) {
            return;
        }
    }

    // Walk backward across strictly disjoint groups within the same barrier segment.
    for (std::size_t idx = ioGroups.size(); idx > 0u; --idx) {
        PageCoalesceGroup& cand = ioGroups[idx - 1u];
        const bool sameState =
            cand.textureId == textureId &&
            cand.customBrushId == customBrushId &&
            cand.blendMode == blendMode &&
            cand.scissorActive == scissorActive &&
            (!scissorActive || cand.scissorRectPx == scissorRectPx);
        if (sameState) {
            cand.pageIndices.push_back(pageIdx);
            if (hasBounds && cand.hasValidBounds) {
                cand.unionBounds = UnionRect(cand.unionBounds, pageBounds);
            } else {
                cand.hasValidBounds = false;
            }
            return;
        }
        if (!hasBounds || !cand.hasValidBounds || !RectsStrictlyDisjoint(pageBounds, cand.unionBounds)) {
            break;
        }
    }

    PageCoalesceGroup newGroup{};
    newGroup.textureId = textureId;
    newGroup.customBrushId = customBrushId;
    newGroup.blendMode = blendMode;
    newGroup.scissorActive = scissorActive;
    newGroup.scissorRectPx = scissorRectPx;
    newGroup.pageIndices.push_back(pageIdx);
    newGroup.unionBounds = pageBounds;
    newGroup.hasValidBounds = hasBounds;
    ioGroups.push_back(std::move(newGroup));
}

} // namespace

std::shared_ptr<const RenderFramePacket> RenderFramePacketBuilder::Build(
    const PagedRenderTree& tree,
    const RenderFramePacketBuildDesc& desc,
    AtlasSyncTracker* ioTracker) {
    auto packet = std::make_shared<RenderFramePacket>();
    packet->frameSequence = desc.frameSequence;
    packet->sourceTreeId = tree.TreeId();
    packet->viewportWidth = desc.viewportWidth;
    packet->viewportHeight = desc.viewportHeight;
    packet->dpiScale = desc.dpiScale;
    packet->outputEncoding = desc.outputEncoding;
    packet->paperWhiteNits = desc.paperWhiteNits;
    packet->clearColor = desc.clearColor;
    packet->hasAnyPerspective3D = tree.HasAnyPerspective3D();

    const float effDpiScale = std::clamp(
        (std::isfinite(desc.dpiScale) && desc.dpiScale > 0.0f) ? desc.dpiScale : 1.0f,
        0.25f,
        8.0f);
    auto scaleRectDpi = [effDpiScale](const Rect& r) noexcept -> Rect {
        if (effDpiScale == 1.0f) {
            return r;
        }
        return Rect{
            r.x * effDpiScale,
            r.y * effDpiScale,
            r.width * effDpiScale,
            r.height * effDpiScale};
    };

    const std::uint32_t clipMaxW = desc.viewportWidth > 0u ? desc.viewportWidth : 16384u;
    const std::uint32_t clipMaxH = desc.viewportHeight > 0u ? desc.viewportHeight : 16384u;

    // 1. Extract OffscreenPassNodes from BlurLayerSpans
    const auto& spans = tree.BlurLayerSpans();
    struct ActiveSpanInfo {
        std::uint32_t passIndex = 0u;
        std::uint32_t firstNodeId = 0u;
        std::uint32_t endNodeId = 0u;
        bool isSubtreeOffscreen = false;
    };
    std::vector<ActiveSpanInfo> activeSpans;
    std::vector<std::uint32_t> barrierBoundaries;
    for (const BlurLayerSpan& span : spans) {
        if (!render::detail::SpanNeedsEffectPass(span)) {
            continue;
        }
        const std::uint32_t passIdx = static_cast<std::uint32_t>(packet->offscreenPasses.size());
        OffscreenPassNode node{};
        node.passIndex = passIdx;
        node.firstNodeId = span.firstNodeId;
        node.endNodeId = span.endNodeId;
        node.effectKind = span.effectMode;
        node.clipActive = span.clipActive;
        node.clipRectPx = QuantizeRectToU32(scaleRectDpi(span.clipRect), clipMaxW, clipMaxH);
        node.maskDestRect = scaleRectDpi(span.maskDestRect);
        node.maskMtsdfHash = span.maskMtsdfHash;
        node.maskOpacity = span.maskOpacity;

        // Compute tight bounding box: BackdropBlur uses maskDestRect; subtree effects use nodes in [firstNodeId, endNodeId)
        Rect rawBounds{};
        bool hasAnyNodeBounds = false;
        if (span.effectMode == UIEffectKind::BackdropBlur) {
            rawBounds = span.maskDestRect;
            hasAnyNodeBounds = (rawBounds.width > 0.0f && rawBounds.height > 0.0f);
        } else {
            const std::uint32_t nodeCount = static_cast<std::uint32_t>(tree.NodeCount());
            const std::uint32_t endId = std::min(span.endNodeId, nodeCount);
            for (std::uint32_t nid = span.firstNodeId; nid < endId; ++nid) {
                const RenderNodeDescriptor* nd = tree.GetNode(nid);
                if (!nd || nd->pageIndex >= tree.PageCount()) {
                    continue;
                }
                const CommandPage& pg = tree.GetPage(nd->pageIndex);
                const std::size_t vStart = nd->vertexOffsetInPage;
                const std::size_t vEnd = std::min<std::size_t>(vStart + nd->vertexCount, kVerticesPerCommandPage);
                for (std::size_t vi = vStart; vi < vEnd; ++vi) {
                    const AeroVertex& v = pg.vertices[vi];
                    if (!std::isfinite(v.x) || !std::isfinite(v.y)) {
                        continue;
                    }
                    if (!hasAnyNodeBounds) {
                        rawBounds = Rect{v.x, v.y, 0.0f, 0.0f};
                        hasAnyNodeBounds = true;
                    } else {
                        const float minX = std::min(rawBounds.x, v.x);
                        const float minY = std::min(rawBounds.y, v.y);
                        const float maxX = std::max(rawBounds.x + rawBounds.width, v.x);
                        const float maxY = std::max(rawBounds.y + rawBounds.height, v.y);
                        rawBounds = Rect{minX, minY, maxX - minX, maxY - minY};
                    }
                }
            }
        }
        if (!hasAnyNodeBounds && span.clipActive) {
            rawBounds = span.clipRect;
        }
        const Rect physBounds = scaleRectDpi(rawBounds);
        node.boundsPx = QuantizeRectToU32(physBounds, clipMaxW, clipMaxH);
        const int logicalPadPx = render::detail::ComputeSpanPaddingPx(span);
        const float padPx = static_cast<float>(logicalPadPx) * effDpiScale;
        const Rect paddedRect{
            physBounds.x - padPx,
            physBounds.y - padPx,
            physBounds.width + padPx * 2.0f,
            physBounds.height + padPx * 2.0f};
        node.paddedBoundsPx = QuantizeRectToU32(paddedRect, clipMaxW, clipMaxH);
        node.radiusPx = span.radiusPx;
        node.worldScale = span.worldScale;
        node.amountX = span.amountX;
        node.angleDeg = span.angleDeg;
        node.saturation = span.saturation;
        node.effectColor = span.effectColor;
        node.effectOpacity = span.effectOpacity;
        node.blendMode = span.blendMode;
        node.hasOpacityMask = span.hasOpacityMask;
        node.opacityMaskGradId = span.opacityMaskGradId;
        node.opacityMaskSolidRgba = span.opacityMaskSolidRgba;
        node.opacityMaskOpacity = span.opacityMaskOpacity;
        node.opacityMaskLocalRect = span.opacityMaskLocalRect;
        node.opacityMaskInvWorld2D = span.opacityMaskInvWorld2D;
        node.opacityMaskStopOffsets = span.opacityMaskStopOffsets;
        packet->offscreenPasses.push_back(node);

        const bool isSubtreeOffscreen = (span.effectMode != UIEffectKind::BackdropBlur);
        activeSpans.push_back(ActiveSpanInfo{passIdx, span.firstNodeId, span.endNodeId, isSubtreeOffscreen});
        barrierBoundaries.push_back(span.firstNodeId);
        barrierBoundaries.push_back(span.endNodeId);
    }
    for (std::size_t i = 0u; i < activeSpans.size(); ++i) {
        std::int32_t parentIdx = -1;
        // Spans are recorded in pre-order, so only an earlier-opened span (j < i) can enclose span i.
        for (std::size_t j = 0u; j < i; ++j) {
            if (!activeSpans[j].isSubtreeOffscreen) {
                continue;
            }
            const bool isEmptySpan = (activeSpans[i].firstNodeId == activeSpans[i].endNodeId);
            const bool inside = isEmptySpan
                ? (activeSpans[j].firstNodeId <= activeSpans[i].firstNodeId &&
                   activeSpans[i].firstNodeId < activeSpans[j].endNodeId)
                : (activeSpans[j].firstNodeId <= activeSpans[i].firstNodeId &&
                   activeSpans[i].endNodeId <= activeSpans[j].endNodeId);
            if (inside) {
                parentIdx = static_cast<std::int32_t>(activeSpans[j].passIndex);
            }
        }
        packet->offscreenPasses[i].parentPassIndex = parentIdx;
    }
    std::sort(barrierBoundaries.begin(), barrierBoundaries.end());
    barrierBoundaries.erase(
        std::unique(barrierBoundaries.begin(), barrierBoundaries.end()),
        barrierBoundaries.end());

    // 2. Coalesce non-adjacent compatible CommandPages within barrier segments
    const auto& pages = tree.Pages();
    const std::size_t pageCount = pages.size();
    std::size_t totalActiveVertEstimate = 0u;
    std::unordered_set<std::uint32_t> referencedImageSlots;
    for (std::size_t p = 0u; p < pageCount; ++p) {
        const std::uint32_t av = std::min<std::uint32_t>(
            pages[p].header.vertexCount,
            static_cast<std::uint32_t>(kVerticesPerCommandPage));
        totalActiveVertEstimate += av;
    }
    packet->vertices.reserve(totalActiveVertEstimate);
    if (packet->hasAnyPerspective3D) {
        packet->clipW.reserve(totalActiveVertEstimate);
    }

    auto computeBarrierSegment = [&](std::uint32_t firstNodeId) noexcept -> std::size_t {
        return static_cast<std::size_t>(
            std::upper_bound(barrierBoundaries.begin(), barrierBoundaries.end(), firstNodeId) -
            barrierBoundaries.begin());
    };

    auto findOwningOffscreenPass = [&](std::uint32_t firstNodeId) noexcept -> std::int32_t {
        std::int32_t matched = -1;
        for (const ActiveSpanInfo& sp : activeSpans) {
            if (sp.isSubtreeOffscreen &&
                firstNodeId >= sp.firstNodeId &&
                firstNodeId < sp.endNodeId) {
                matched = static_cast<std::int32_t>(sp.passIndex);
            }
        }
        return matched;
    };

    std::size_t currentMainSegment = static_cast<std::size_t>(-1);
    std::vector<PageCoalesceGroup> mainSegmentGroups;
    std::vector<std::vector<PageCoalesceGroup>> offscreenPassGroups(packet->offscreenPasses.size());
    std::size_t nextPassInsertCursor = 0u;

    auto flushMainGroupsToPacket = [&]() {
        if (mainSegmentGroups.empty()) {
            return;
        }
        const std::size_t prevBatchCount = packet->mainBatches.size();
        EmitBatchGroups(tree, mainSegmentGroups, *packet, packet->mainBatches);
        mainSegmentGroups.clear();
        for (std::size_t bi = prevBatchCount; bi < packet->mainBatches.size(); ++bi) {
            packet->mainPassItems.push_back(MainPassDrawItem{
                MainPassOpKind::DrawBatch,
                static_cast<std::uint32_t>(bi)});
        }
    };

    auto emitTopLevelPassesUpTo = [&](std::uint32_t nodeIdThreshold, bool inclusive) {
        while (nextPassInsertCursor < packet->offscreenPasses.size()) {
            OffscreenPassNode& passNode = packet->offscreenPasses[nextPassInsertCursor];
            if (passNode.parentPassIndex >= 0) {
                ++nextPassInsertCursor;
                continue;
            }
            const bool due = inclusive
                ? (passNode.firstNodeId <= nodeIdThreshold)
                : (passNode.firstNodeId < nodeIdThreshold);
            if (!due) {
                break;
            }
            flushMainGroupsToPacket();
            passNode.mainBatchInsertionIndex = static_cast<std::uint32_t>(packet->mainBatches.size());
            const MainPassOpKind opKind = (passNode.effectKind == UIEffectKind::BackdropBlur)
                ? MainPassOpKind::CompositeBackdropBlur
                : MainPassOpKind::CompositeOffscreenPass;
            packet->mainPassItems.push_back(MainPassDrawItem{opKind, passNode.passIndex});
            ++nextPassInsertCursor;
        }
    };

    for (std::size_t p = 0u; p < pageCount; ++p) {
        const CommandPageHeader& hdr = pages[p].header;
        const std::uint32_t activeVerts = std::min<std::uint32_t>(
            hdr.vertexCount,
            static_cast<std::uint32_t>(kVerticesPerCommandPage));
        if (activeVerts == 0u) {
            continue;
        }

        emitTopLevelPassesUpTo(hdr.firstNodeId, true);

        const bool scissorActive = (hdr.flags & CommandPageFlag_ScissorClipActive) != 0u;
        RectU32 scissorPx{};
        if (scissorActive) {
            scissorPx = QuantizeScissorRectToU32(
                scaleRectDpi(Rect{hdr.clipX, hdr.clipY, hdr.clipW, hdr.clipH}),
                clipMaxW,
                clipMaxH);
            if (scissorPx.width == 0u || scissorPx.height == 0u) {
                continue;
            }
        }

        const BlendingMode blendMode = (hdr.blendMode <= 3u)
            ? static_cast<BlendingMode>(hdr.blendMode)
            : BlendingMode::Normal;
        referencedImageSlots.insert(hdr.textureId);
        if (hdr.customBrushId > 0u) {
            if (const CustomBrushBatchState* cb = tree.GetCustomBrushState(hdr.customBrushId)) {
                referencedImageSlots.insert(cb->textureId0);
                if (cb->textureId1 > 0u) {
                    referencedImageSlots.insert(cb->textureId1);
                }
            }
        }

        const std::int32_t offscreenPassIdx = findOwningOffscreenPass(hdr.firstNodeId);
        if (offscreenPassIdx >= 0) {
            AppendPageToCoalesceGroups(
                tree,
                static_cast<std::uint32_t>(p),
                hdr.textureId,
                hdr.customBrushId,
                blendMode,
                scissorActive,
                scissorPx,
                effDpiScale,
                offscreenPassGroups[static_cast<std::size_t>(offscreenPassIdx)]);
            continue;
        }

        const std::size_t seg = computeBarrierSegment(hdr.firstNodeId);
        if (seg != currentMainSegment) {
            flushMainGroupsToPacket();
            currentMainSegment = seg;
        }

        AppendPageToCoalesceGroups(
            tree,
            static_cast<std::uint32_t>(p),
            hdr.textureId,
            hdr.customBrushId,
            blendMode,
            scissorActive,
            scissorPx,
            effDpiScale,
            mainSegmentGroups);
    }

    flushMainGroupsToPacket();
    emitTopLevelPassesUpTo(0xFFFFFFFFu, true);

    for (std::size_t passIdx = 0u; passIdx < offscreenPassGroups.size(); ++passIdx) {
        const std::uint32_t firstBatch = static_cast<std::uint32_t>(packet->offscreenBatches.size());
        EmitBatchGroups(tree, offscreenPassGroups[passIdx], *packet, packet->offscreenBatches);
        const std::uint32_t endBatch = static_cast<std::uint32_t>(packet->offscreenBatches.size());
        packet->offscreenPasses[passIdx].firstOffscreenBatchIndex = firstBatch;
        packet->offscreenPasses[passIdx].offscreenBatchCount = endBatch - firstBatch;
    }

    // 3. Extract Unit 0 UnifiedUiAtlas delta (Font [0..511] + MTSDF [512..959] + Gradient [min..1023])
    const FontAtlas& fontAtlas = ResolveFontAtlasForPacket(tree);
    const GradientBrushRegistry& gradReg = ResolveGradientRegistryForPacket(tree);
    const std::uint64_t fontRev = fontAtlas.Revision();
    const std::uint32_t mtsdfOwnerId = tree.MtsdfAtlasOwnerId();
    const std::uint64_t mtsdfRev = tree.MtsdfAtlasRevision();
    const std::uint32_t mtsdfRows = std::min<std::uint32_t>(448u, tree.MtsdfAtlasPopulatedRows());
    const std::uint64_t gradRev = gradReg.Revision();

    const bool unifiedUninit = (ioTracker == nullptr) || !ioTracker->unifiedInitialized;
    const bool fontDirty = unifiedUninit || (fontRev != ioTracker->fontRevision);
    const bool mtsdfDirty = unifiedUninit ||
        (mtsdfOwnerId != ioTracker->mtsdfOwnerId) ||
        (mtsdfRev != ioTracker->mtsdfRevision) ||
        (mtsdfRows != ioTracker->mtsdfRows);
    const bool gradDirty = unifiedUninit || (gradRev != ioTracker->gradientRevision);

    if (fontDirty && !mtsdfDirty && !gradDirty && ioTracker != nullptr) {
        std::vector<std::uint8_t> dirtyBand;
        std::uint32_t fontW = 0u;
        std::uint32_t dirtyY = 0u;
        std::uint32_t dirtyRows = 0u;
        bool isFullBand = false;
        std::uint64_t trackerFontRev = ioTracker->fontRevision;
        fontAtlas.CopyGlyphDirtyBandRgba8(512u, trackerFontRev, dirtyBand, fontW, dirtyY, dirtyRows, isFullBand);
        if (fontW == kUnifiedUiAtlasSize && dirtyRows > 0u && !dirtyBand.empty()) {
            AtlasDeltaUpload up{};
            up.target = AtlasUploadTarget::UnifiedUiAtlas;
            up.slotId = 0u;
            up.region = RectU32{0u, dirtyY, kUnifiedUiAtlasSize, dirtyRows};
            up.fullWidth = kUnifiedUiAtlasSize;
            up.fullHeight = kUnifiedUiAtlasSize;
            up.format = TextureFormat::RGBA8_UNORM;
            up.isFullReplace = false;
            up.sourceRevision = fontRev;
            up.inlinePixels = std::move(dirtyBand);
            packet->atlasUploads.push_back(std::move(up));
        }
        ioTracker->fontRevision = fontRev;
    } else if (fontDirty || mtsdfDirty || gradDirty) {
        AtlasDeltaUpload up{};
        up.target = AtlasUploadTarget::UnifiedUiAtlas;
        up.slotId = 0u;
        up.region = RectU32{0u, 0u, kUnifiedUiAtlasSize, kUnifiedUiAtlasSize};
        up.fullWidth = kUnifiedUiAtlasSize;
        up.fullHeight = kUnifiedUiAtlasSize;
        up.format = TextureFormat::RGBA8_UNORM;
        up.isFullReplace = true;
        up.sourceRevision = fontRev ^ (mtsdfRev * 1315423911ULL) ^ (gradRev * 2654435761ULL);
        up.inlinePixels.assign(
            static_cast<std::size_t>(kUnifiedUiAtlasSize) * kUnifiedUiAtlasSize * 4u,
            0u);

        std::vector<std::uint8_t> fontRegion;
        std::uint32_t fontW = 0u;
        std::uint32_t fontRows = 0u;
        fontAtlas.CopyGlyphRegionRgba8(512u, fontRegion, fontW, fontRows);
        if (fontW == kUnifiedUiAtlasSize && fontRows > 0u) {
            const std::size_t copyBytes =
                static_cast<std::size_t>(kUnifiedUiAtlasSize) * std::min<std::uint32_t>(512u, fontRows) * 4u;
            std::memcpy(up.inlinePixels.data(), fontRegion.data(), copyBytes);
        }

        if (mtsdfRows > 0u) {
            const auto& mtsdfBuf = tree.MtsdfAtlasRgba8();
            const std::size_t mtsdfBytes = static_cast<std::size_t>(mtsdfRows) * kUnifiedUiAtlasSize * 4u;
            if (mtsdfBuf.size() >= mtsdfBytes) {
                std::memcpy(
                    up.inlinePixels.data() + static_cast<std::size_t>(512u) * kUnifiedUiAtlasSize * 4u,
                    mtsdfBuf.data(),
                    mtsdfBytes);
            }
        }

        const std::uint32_t minAllowedRow = 512u + mtsdfRows;
        BakeGradientRowsForPacket(gradReg, kUnifiedUiAtlasSize, minAllowedRow, up.inlinePixels.data());
        packet->atlasUploads.push_back(std::move(up));

        if (ioTracker != nullptr) {
            ioTracker->fontRevision = fontRev;
            ioTracker->mtsdfOwnerId = mtsdfOwnerId;
            ioTracker->mtsdfRevision = mtsdfRev;
            ioTracker->mtsdfRows = mtsdfRows;
            ioTracker->gradientRevision = gradRev;
            ioTracker->unifiedInitialized = true;
        }
    }

    // 4. Extract Unit 1 ImageAtlas slot deltas + released slots
    const ImageAtlas& imageAtlas = ResolveImageAtlasForPacket(tree);
    if (imageAtlas.HasTextureSlot(ImageAtlas::kSharedUiAtlasTextureId)) {
        referencedImageSlots.insert(ImageAtlas::kSharedUiAtlasTextureId);
    }

    for (const std::uint32_t slotId : referencedImageSlots) {
        if (!imageAtlas.HasTextureSlot(slotId)) {
            continue;
        }
        NativeTextureHandle extHandle{};
        if (imageAtlas.TryGetExternalTextureHandle(slotId, extHandle)) {
            const std::uint32_t slotRev = static_cast<std::uint32_t>(imageAtlas.GetTextureSlotRevision(slotId));
            std::uint32_t knownRev = 0u;
            if (ioTracker != nullptr) {
                const auto it = ioTracker->imageSlotRevisions.find(slotId);
                if (it != ioTracker->imageSlotRevisions.end()) {
                    knownRev = it->second;
                }
            }
            if (ioTracker == nullptr || knownRev != slotRev) {
                AtlasDeltaUpload up{};
                up.target = AtlasUploadTarget::ImageSlot;
                up.slotId = slotId;
                up.region = RectU32{0u, 0u, extHandle.width, extHandle.height};
                up.fullWidth = extHandle.width;
                up.fullHeight = extHandle.height;
                up.format = extHandle.format;
                up.isFullReplace = true;
                up.isExternal = true;
                up.externalHandle = extHandle;
                up.sourceRevision = slotRev;
                std::uint32_t extRevZero = 0u;
                std::uint32_t extW = 0u, extH = 0u, extDx = 0u, extDy = 0u, extDw = 0u, extDh = 0u;
                std::shared_ptr<const std::vector<std::uint8_t>> extFullSnap;
                std::vector<std::uint8_t> extSub;
                bool extUpdated = false;
                if (imageAtlas.AcquireTextureSlotUploadIfModified(
                        slotId, extRevZero, extW, extH, extDx, extDy, extDw, extDh,
                        extFullSnap, extSub, extUpdated) &&
                    extUpdated) {
                    up.sharedFullPixels = std::move(extFullSnap);
                    up.inlinePixels = std::move(extSub);
                }
                packet->atlasUploads.push_back(std::move(up));
                if (ioTracker != nullptr) {
                    ioTracker->imageSlotRevisions[slotId] = slotRev;
                }
            }
            continue;
        }

        std::uint32_t knownRev = 0u;
        if (ioTracker != nullptr) {
            const auto it = ioTracker->imageSlotRevisions.find(slotId);
            if (it != ioTracker->imageSlotRevisions.end()) {
                knownRev = it->second;
            }
        }
        std::uint32_t slotW = 0u;
        std::uint32_t slotH = 0u;
        std::uint32_t dirtyX = 0u;
        std::uint32_t dirtyY = 0u;
        std::uint32_t dirtyW = 0u;
        std::uint32_t dirtyH = 0u;
        std::shared_ptr<const std::vector<std::uint8_t>> fullSnap;
        std::vector<std::uint8_t> subRect;
        bool wasUpdated = false;
        bool isAlpha8 = false;
        if (imageAtlas.AcquireTextureSlotUploadIfModified(
                slotId,
                knownRev,
                slotW,
                slotH,
                dirtyX,
                dirtyY,
                dirtyW,
                dirtyH,
                fullSnap,
                subRect,
                wasUpdated,
                &isAlpha8) &&
            wasUpdated) {
            AtlasDeltaUpload up{};
            up.target = AtlasUploadTarget::ImageSlot;
            up.slotId = slotId;
            up.fullWidth = slotW;
            up.fullHeight = slotH;
            up.format = isAlpha8
                ? TextureFormat::R8_UNORM
                : (RequiresSrgbImageView(desc.outputEncoding)
                       ? TextureFormat::RGBA8_SRGB
                       : TextureFormat::RGBA8_UNORM);
            up.sourceRevision = knownRev;
            if (fullSnap != nullptr && !fullSnap->empty()) {
                up.isFullReplace = true;
                up.region = RectU32{0u, 0u, slotW, slotH};
                up.sharedFullPixels = std::move(fullSnap);
            } else {
                up.isFullReplace = (dirtyX == 0u && dirtyY == 0u && dirtyW == slotW && dirtyH == slotH);
                up.region = RectU32{dirtyX, dirtyY, dirtyW, dirtyH};
                up.inlinePixels = std::move(subRect);
            }
            packet->atlasUploads.push_back(std::move(up));
            if (ioTracker != nullptr) {
                ioTracker->imageSlotRevisions[slotId] = knownRev;
            }
        }
    }

    if (ioTracker != nullptr) {
        for (auto it = ioTracker->imageSlotRevisions.begin(); it != ioTracker->imageSlotRevisions.end();) {
            if (it->first != ImageAtlas::kSharedUiAtlasTextureId && !imageAtlas.HasTextureSlot(it->first)) {
                packet->releasedImageSlots.push_back(it->first);
                it = ioTracker->imageSlotRevisions.erase(it);
            } else {
                ++it;
            }
        }
    }

    return packet;
}

} // namespace aero
