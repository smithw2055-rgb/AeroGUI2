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

std::uint32_t ComputeActiveGradientRowCount(
    const GradientBrushRegistry& registry,
    std::uint32_t atlasSize,
    std::uint32_t minAllowedRow) noexcept {
    if (atlasSize == 0u || minAllowedRow >= atlasSize) {
        return 0u;
    }
    std::uint32_t minWrittenRow = atlasSize - 1u;
    const std::size_t brushCount = registry.BrushCount();
    for (std::size_t idx = 0u; idx < brushCount; ++idx) {
        if (atlasSize < 4u + static_cast<std::uint32_t>(idx * 2u)) {
            break;
        }
        const std::uint32_t rampRow = atlasSize - 2u - static_cast<std::uint32_t>(idx * 2u);
        if (rampRow == 0u || rampRow - 1u < minAllowedRow) {
            break;
        }
        minWrittenRow = rampRow - 1u;
    }
    return atlasSize - minWrittenRow;
}

void BakeGradientBandForPacket(
    const GradientBrushRegistry& registry,
    std::uint32_t atlasSize,
    std::uint32_t minAllowedRow,
    std::uint32_t prevGradRows,
    std::uint32_t& outFirstRow,
    std::uint32_t& outBandRows,
    std::uint32_t& outActiveRows,
    std::vector<std::uint8_t>& outBandRgba8) {
    outFirstRow = 0u;
    outBandRows = 0u;
    outActiveRows = 0u;
    if (atlasSize == 0u || minAllowedRow >= atlasSize) {
        return;
    }
    const std::uint32_t activeRows = ComputeActiveGradientRowCount(registry, atlasSize, minAllowedRow);
    const std::uint32_t maxAllowedRows = atlasSize - minAllowedRow;
    const std::uint32_t bandRows = std::min(maxAllowedRows, std::max(activeRows, std::max<std::uint32_t>(1u, prevGradRows)));
    const std::uint32_t firstRow = atlasSize - bandRows;
    outFirstRow = firstRow;
    outBandRows = bandRows;
    outActiveRows = activeRows;

    outBandRgba8.assign(static_cast<std::size_t>(bandRows) * atlasSize * 4u, 0u);
    std::uint8_t* const buf = outBandRgba8.data();

    const std::uint32_t localBottomRow = bandRows - 1u;
    const std::size_t lastTexel =
        (static_cast<std::size_t>(localBottomRow) * atlasSize + (atlasSize - 1u)) * 4u;
    buf[lastTexel + 0u] = 255u;
    buf[lastTexel + 1u] = 255u;
    buf[lastTexel + 2u] = 255u;
    buf[lastTexel + 3u] = 255u;

    auto writeFloatTexel = [&](std::uint32_t tx, std::uint32_t localRow, float val) noexcept {
        if (tx >= atlasSize || localRow >= bandRows) {
            return;
        }
        std::uint32_t bits = 0u;
        std::memcpy(&bits, &val, sizeof(float));
        const std::size_t off = (static_cast<std::size_t>(localRow) * atlasSize + tx) * 4u;
        buf[off + 0u] = static_cast<std::uint8_t>(bits & 0xFFu);
        buf[off + 1u] = static_cast<std::uint8_t>((bits >> 8u) & 0xFFu);
        buf[off + 2u] = static_cast<std::uint8_t>((bits >> 16u) & 0xFFu);
        buf[off + 3u] = static_cast<std::uint8_t>((bits >> 24u) & 0xFFu);
    };

    const std::size_t brushCount = registry.BrushCount();
    GradientEvalPod brushDesc{};
    for (std::size_t idx = 0u; idx < brushCount; ++idx) {
        if (atlasSize < 4u + static_cast<std::uint32_t>(idx * 2u)) {
            break;
        }
        const std::uint32_t rampRow = atlasSize - 2u - static_cast<std::uint32_t>(idx * 2u);
        if (rampRow == 0u || rampRow - 1u < minAllowedRow || rampRow - 1u < firstRow) {
            break;
        }
        const std::uint32_t localRampRow = rampRow - firstRow;
        const std::uint32_t localMetaRow = localRampRow - 1u;
        const auto brushId = static_cast<std::uint32_t>(idx + 1u);
        if (!registry.TryGetEvalPod(brushId, brushDesc)) {
            continue;
        }
        const std::uint32_t rampWidth = std::min<std::uint32_t>(atlasSize, GradientEvalPod::kLutWidth);
        if (rampWidth == GradientEvalPod::kLutWidth) {
            std::memcpy(
                buf + static_cast<std::size_t>(localRampRow) * atlasSize * 4u,
                brushDesc.bakedRampRgba8.data(),
                GradientEvalPod::kLutWidth * 4u);
        } else if (rampWidth > 1u) {
            for (std::uint32_t x = 0u; x < rampWidth; ++x) {
                const float t = static_cast<float>(x) / static_cast<float>(rampWidth - 1u);
                const Color c = SampleGradientPodAtT(brushDesc, t);
                const std::uint32_t packed = PackColorRgba8(c, 1.0f);
                const std::size_t off = (static_cast<std::size_t>(localRampRow) * atlasSize + x) * 4u;
                buf[off + 0u] = static_cast<std::uint8_t>(packed & 0xFFu);
                buf[off + 1u] = static_cast<std::uint8_t>((packed >> 8u) & 0xFFu);
                buf[off + 2u] = static_cast<std::uint8_t>((packed >> 16u) & 0xFFu);
                buf[off + 3u] = static_cast<std::uint8_t>((packed >> 24u) & 0xFFu);
            }
        }
        const std::size_t m0Off = static_cast<std::size_t>(localMetaRow) * atlasSize * 4u;
        buf[m0Off + 0u] = static_cast<std::uint8_t>(brushDesc.kind);
        buf[m0Off + 1u] = static_cast<std::uint8_t>(brushDesc.mappingMode);
        buf[m0Off + 2u] = static_cast<std::uint8_t>(brushDesc.spreadMethod);
        buf[m0Off + 3u] = static_cast<std::uint8_t>(
            std::clamp(brushDesc.opacity, 0.0f, 1.0f) * 255.0f + 0.5f);
        if (brushDesc.kind == GradientBrushKind::Linear) {
            writeFloatTexel(1u, localMetaRow, brushDesc.startPoint.x);
            writeFloatTexel(2u, localMetaRow, brushDesc.startPoint.y);
            writeFloatTexel(3u, localMetaRow, brushDesc.endPoint.x);
            writeFloatTexel(4u, localMetaRow, brushDesc.endPoint.y);
        } else {
            writeFloatTexel(1u, localMetaRow, brushDesc.center.x);
            writeFloatTexel(2u, localMetaRow, brushDesc.center.y);
            writeFloatTexel(3u, localMetaRow, brushDesc.gradientOrigin.x);
            writeFloatTexel(4u, localMetaRow, brushDesc.gradientOrigin.y);
        }
        writeFloatTexel(5u, localMetaRow, brushDesc.radiusX);
        writeFloatTexel(6u, localMetaRow, brushDesc.radiusY);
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
    bool hasImageTexture = false;
    std::uint32_t customBrushId = 0u;
    BlendingMode blendMode = BlendingMode::Normal;
    bool scissorActive = false;
    RectU32 scissorRectPx{};
    bool isTriangleList = false;
    StencilBatchMode stencilMode = StencilBatchMode::None;
    std::uint8_t stencilClipMask = 0u;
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
        rec.isTriangleList = g.isTriangleList;
        rec.stencilMode = g.stencilMode;
        rec.stencilClipMask = g.stencilClipMask;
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
    bool usesImageTex,
    std::uint32_t customBrushId,
    BlendingMode blendMode,
    bool scissorActive,
    const RectU32& scissorRectPx,
    bool isTriangleList,
    StencilBatchMode stencilMode,
    std::uint8_t stencilClipMask,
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

    const bool hasStencilOrTri = (stencilMode != StencilBatchMode::None) || isTriangleList;
    if (hasStencilOrTri) {
        const bool canMergeAdjacent =
            (stencilMode == StencilBatchMode::FillNonZero) ||
            (stencilMode == StencilBatchMode::FillEvenOdd) ||
            (stencilMode == StencilBatchMode::TestClipOnly);
        if (canMergeAdjacent && !ioGroups.empty()) {
            PageCoalesceGroup& cand = ioGroups.back();
            const bool texCompatible =
                (customBrushId == 0u && cand.customBrushId == 0u)
                    ? (!usesImageTex || !cand.hasImageTexture || cand.textureId == textureId)
                    : (cand.textureId == textureId);
            if (cand.isTriangleList == isTriangleList &&
                cand.stencilMode == stencilMode &&
                cand.stencilClipMask == stencilClipMask &&
                texCompatible &&
                cand.customBrushId == customBrushId &&
                cand.blendMode == blendMode &&
                cand.scissorActive == scissorActive &&
                (!scissorActive || cand.scissorRectPx == scissorRectPx)) {
                if (usesImageTex && !cand.hasImageTexture) {
                    cand.textureId = textureId;
                    cand.hasImageTexture = true;
                }
                cand.pageIndices.push_back(pageIdx);
                if (hasBounds && cand.hasValidBounds) {
                    cand.unionBounds = UnionRect(cand.unionBounds, pageBounds);
                } else {
                    cand.hasValidBounds = false;
                }
                return;
            }
        }
        PageCoalesceGroup newGroup{};
        newGroup.textureId = textureId;
        newGroup.hasImageTexture = usesImageTex || (customBrushId > 0u);
        newGroup.customBrushId = customBrushId;
        newGroup.blendMode = blendMode;
        newGroup.scissorActive = scissorActive;
        newGroup.scissorRectPx = scissorRectPx;
        newGroup.isTriangleList = isTriangleList;
        newGroup.stencilMode = stencilMode;
        newGroup.stencilClipMask = stencilClipMask;
        newGroup.pageIndices.push_back(pageIdx);
        newGroup.unionBounds = pageBounds;
        newGroup.hasValidBounds = hasBounds;
        ioGroups.push_back(std::move(newGroup));
        return;
    }

    // Walk backward across strictly disjoint groups within the same barrier segment.
    // Note: textureId == 0 is ImageAtlas::kSharedUiAtlasTextureId (NOT "no texture"!).
    // Only pages WITHOUT CommandPageFlag_UsesImageTexture ignore t1 and can act as a wildcard.
    for (std::size_t idx = ioGroups.size(); idx > 0u; --idx) {
        PageCoalesceGroup& cand = ioGroups[idx - 1u];
        if (cand.stencilMode != StencilBatchMode::None || cand.isTriangleList) {
            break;
        }
        const bool texCompatible =
            (customBrushId == 0u && cand.customBrushId == 0u)
                ? (!usesImageTex || !cand.hasImageTexture || cand.textureId == textureId)
                : (cand.textureId == textureId);
        const bool sameState =
            texCompatible &&
            cand.customBrushId == customBrushId &&
            cand.blendMode == blendMode &&
            cand.scissorActive == scissorActive &&
            (!scissorActive || cand.scissorRectPx == scissorRectPx);
        if (sameState) {
            if (usesImageTex && !cand.hasImageTexture) {
                cand.textureId = textureId;
                cand.hasImageTexture = true;
            }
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
    newGroup.hasImageTexture = usesImageTex || (customBrushId > 0u);
    newGroup.customBrushId = customBrushId;
    newGroup.blendMode = blendMode;
    newGroup.scissorActive = scissorActive;
    newGroup.scissorRectPx = scissorRectPx;
    newGroup.isTriangleList = false;
    newGroup.stencilMode = StencilBatchMode::None;
    newGroup.stencilClipMask = 0u;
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
    BuildInto(*packet, tree, desc, ioTracker);
    return packet;
}

void RenderFramePacketBuilder::BuildInto(
    RenderFramePacket& outPacket,
    const PagedRenderTree& tree,
    const RenderFramePacketBuildDesc& desc,
    AtlasSyncTracker* ioTracker) {
    outPacket.ClearKeepCapacity();
    RenderFramePacket* const packet = &outPacket;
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
    std::vector<std::uint32_t> referencedImageSlots;
    referencedImageSlots.reserve(16u);
    auto addReferencedSlot = [&](std::uint32_t slotId) {
        for (const std::uint32_t existing : referencedImageSlots) {
            if (existing == slotId) return;
        }
        referencedImageSlots.push_back(slotId);
    };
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

    // Propagate child paddedBoundsPx up to enclosing parent passes so nested blur/aberration halos are never clipped.
    for (std::size_t i = packet->offscreenPasses.size(); i > 0u; --i) {
        const OffscreenPassNode& childPass = packet->offscreenPasses[i - 1u];
        if (childPass.parentPassIndex >= 0 &&
            static_cast<std::size_t>(childPass.parentPassIndex) < packet->offscreenPasses.size()) {
            OffscreenPassNode& parentPass = packet->offscreenPasses[static_cast<std::size_t>(childPass.parentPassIndex)];
            const RectU32& cpb = (childPass.paddedBoundsPx.width > 0u && childPass.paddedBoundsPx.height > 0u)
                ? childPass.paddedBoundsPx
                : childPass.boundsPx;
            if (cpb.width > 0u && cpb.height > 0u) {
                auto unionU32 = [&](const RectU32& a, const RectU32& b) noexcept -> RectU32 {
                    if (a.width == 0u || a.height == 0u) return b;
                    const std::uint32_t x0 = std::min(a.x, b.x);
                    const std::uint32_t y0 = std::min(a.y, b.y);
                    const std::uint32_t x1 = std::min(clipMaxW, std::max(a.x + a.width, b.x + b.width));
                    const std::uint32_t y1 = std::min(clipMaxH, std::max(a.y + a.height, b.y + b.height));
                    return (x1 > x0 && y1 > y0) ? RectU32{x0, y0, x1 - x0, y1 - y0} : RectU32{};
                };
                parentPass.boundsPx = unionU32(parentPass.boundsPx, cpb);
                const int logicalPadPx = (static_cast<std::size_t>(childPass.parentPassIndex) < spans.size())
                    ? 0
                    : 0;
                (void)logicalPadPx;
                std::uint32_t extraPad = 0u;
                for (const BlurLayerSpan& sp : spans) {
                    if (sp.firstNodeId == parentPass.firstNodeId &&
                        sp.endNodeId == parentPass.endNodeId &&
                        sp.effectMode == parentPass.effectKind) {
                        extraPad = static_cast<std::uint32_t>(
                            std::ceil(static_cast<float>(render::detail::ComputeSpanPaddingPx(sp)) * effDpiScale));
                        break;
                    }
                }
                const std::uint32_t px0 = (parentPass.boundsPx.x > extraPad) ? (parentPass.boundsPx.x - extraPad) : 0u;
                const std::uint32_t py0 = (parentPass.boundsPx.y > extraPad) ? (parentPass.boundsPx.y - extraPad) : 0u;
                const std::uint32_t px1 = std::min(clipMaxW, parentPass.boundsPx.x + parentPass.boundsPx.width + extraPad);
                const std::uint32_t py1 = std::min(clipMaxH, parentPass.boundsPx.y + parentPass.boundsPx.height + extraPad);
                if (px1 > px0 && py1 > py0) {
                    parentPass.paddedBoundsPx = unionU32(parentPass.paddedBoundsPx, RectU32{px0, py0, px1 - px0, py1 - py0});
                }
            }
        }
    }

    std::size_t currentMainSegment = static_cast<std::size_t>(-1);
    std::vector<PageCoalesceGroup> mainSegmentGroups;
    const std::size_t numPasses = packet->offscreenPasses.size();
    std::vector<std::vector<PageCoalesceGroup>> offscreenPassGroups(numPasses);
    std::vector<std::vector<std::uint32_t>> childPassLists(numPasses);
    std::vector<std::size_t> nextChildCursors(numPasses, 0u);
    for (std::size_t ci = 0u; ci < numPasses; ++ci) {
        const std::int32_t pIdx = packet->offscreenPasses[ci].parentPassIndex;
        if (pIdx >= 0 && static_cast<std::size_t>(pIdx) < numPasses) {
            childPassLists[static_cast<std::size_t>(pIdx)].push_back(static_cast<std::uint32_t>(ci));
        }
    }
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

    auto flushOffscreenGroupsToPacket = [&](std::size_t passIdx) {
        auto& groups = offscreenPassGroups[passIdx];
        if (groups.empty()) {
            return;
        }
        const std::size_t prevBatchCount = packet->offscreenBatches.size();
        EmitBatchGroups(tree, groups, *packet, packet->offscreenBatches);
        groups.clear();
        OffscreenPassNode& passNode = packet->offscreenPasses[passIdx];
        for (std::size_t bi = prevBatchCount; bi < packet->offscreenBatches.size(); ++bi) {
            if (passNode.offscreenBatchCount == 0u) {
                passNode.firstOffscreenBatchIndex = static_cast<std::uint32_t>(bi);
            }
            passNode.offscreenBatchCount += 1u;
            passNode.passItems.push_back(MainPassDrawItem{
                MainPassOpKind::DrawBatch,
                static_cast<std::uint32_t>(bi)});
        }
    };

    auto emitChildPassesUpTo = [&](std::size_t parentIdx, std::uint32_t nodeIdThreshold) {
        auto& children = childPassLists[parentIdx];
        std::size_t& cur = nextChildCursors[parentIdx];
        while (cur < children.size()) {
            const std::uint32_t childIdx = children[cur];
            const OffscreenPassNode& childNode = packet->offscreenPasses[childIdx];
            if (childNode.firstNodeId > nodeIdThreshold) {
                break;
            }
            flushOffscreenGroupsToPacket(parentIdx);
            const MainPassOpKind opKind = (childNode.effectKind == UIEffectKind::BackdropBlur)
                ? MainPassOpKind::CompositeBackdropBlur
                : MainPassOpKind::CompositeOffscreenPass;
            packet->offscreenPasses[parentIdx].passItems.push_back(MainPassDrawItem{opKind, childIdx});
            ++cur;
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

    const auto& dynamicDraws = tree.DynamicMeshDraws();
    std::size_t nextDynMeshCursor = 0u;
    auto emitDynamicMeshesUpTo = [&](std::size_t pageIdxLimit) {
        while (nextDynMeshCursor < dynamicDraws.size() &&
               dynamicDraws[nextDynMeshCursor].insertAfterPageIndex <= pageIdxLimit) {
            const DynamicMeshIndexedDraw& dm = dynamicDraws[nextDynMeshCursor++];
            if (dm.vertices.empty() || dm.indices.size() < 3u) {
                continue;
            }
            const std::uint32_t firstVert = static_cast<std::uint32_t>(packet->vertices.size());
            const std::uint32_t firstIdx = static_cast<std::uint32_t>(packet->dynamicMeshIndices.size());
            if (std::fabs(effDpiScale - 1.0f) > 1e-4f) {
                packet->vertices.reserve(packet->vertices.size() + dm.vertices.size());
                for (AeroVertex v : dm.vertices) {
                    v.x *= effDpiScale;
                    v.y *= effDpiScale;
                    packet->vertices.push_back(v);
                }
            } else {
                packet->vertices.insert(packet->vertices.end(), dm.vertices.begin(), dm.vertices.end());
            }
            packet->dynamicMeshIndices.insert(packet->dynamicMeshIndices.end(), dm.indices.begin(), dm.indices.end());

            if (dm.imageSlotId != 0u) {
                addReferencedSlot(dm.imageSlotId);
            }
            RenderBatchRecord rec{};
            rec.pipeline = RenderPipelineKind::UberUi;
            rec.firstVertex = firstVert;
            rec.vertexCount = static_cast<std::uint32_t>(dm.vertices.size());
            rec.isIndexedDynamicMesh = true;
            rec.firstIndex = firstIdx;
            rec.indexCount = static_cast<std::uint32_t>(dm.indices.size());
            rec.imageSlotId = dm.imageSlotId;
            rec.blendMode = dm.blendMode;
            rec.stencilClipMask = dm.stencilClipMask;
            if (dm.stencilClipMask != 0u) {
                rec.stencilMode = StencilBatchMode::TestClipOnly;
                packet->hasAnyStencilOps = true;
            }
            rec.scissorActive = dm.scissorActive;
            if (dm.scissorActive) {
                rec.scissorRectPx = QuantizeScissorRectToU32(
                    scaleRectDpi(dm.scissorRect),
                    clipMaxW,
                    clipMaxH);
                if (rec.scissorRectPx.width == 0u || rec.scissorRectPx.height == 0u) {
                    continue;
                }
            }

            const std::int32_t dmOffscreenPassIdx = findOwningOffscreenPass(dm.insertBeforeNodeId);
            if (dmOffscreenPassIdx >= 0 && static_cast<std::size_t>(dmOffscreenPassIdx) < numPasses) {
                const std::size_t pIdx = static_cast<std::size_t>(dmOffscreenPassIdx);
                flushOffscreenGroupsToPacket(pIdx);
                OffscreenPassNode& passNode = packet->offscreenPasses[pIdx];
                const std::uint32_t batchIdx = static_cast<std::uint32_t>(packet->offscreenBatches.size());
                packet->offscreenBatches.push_back(rec);
                if (passNode.offscreenBatchCount == 0u) {
                    passNode.firstOffscreenBatchIndex = batchIdx;
                }
                passNode.offscreenBatchCount += 1u;
                passNode.passItems.push_back(MainPassDrawItem{MainPassOpKind::DrawBatch, batchIdx});
            } else {
                emitTopLevelPassesUpTo(dm.insertBeforeNodeId, true);
                flushMainGroupsToPacket();
                const std::uint32_t batchIdx = static_cast<std::uint32_t>(packet->mainBatches.size());
                packet->mainBatches.push_back(rec);
                packet->mainPassItems.push_back(MainPassDrawItem{MainPassOpKind::DrawBatch, batchIdx});
            }
        }
    };

    for (std::size_t p = 0u; p < pageCount; ++p) {
        emitDynamicMeshesUpTo(p);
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
        const bool usesImageTex = (hdr.flags & CommandPageFlag_UsesImageTexture) != 0u;
        if (usesImageTex) {
            addReferencedSlot(hdr.textureId);
        }
        if (hdr.customBrushId > 0u) {
            if (const CustomBrushBatchState* cb = tree.GetCustomBrushState(hdr.customBrushId)) {
                addReferencedSlot(cb->textureId0);
                if (cb->textureId1 > 0u) {
                    addReferencedSlot(cb->textureId1);
                }
            }
        }

        const bool isTriangleList = hdr.IsTriangleList();
        const StencilBatchMode stencilMode = hdr.StencilMode();
        const std::uint8_t stencilClipMask = hdr.StencilClipMask();
        if (stencilMode != StencilBatchMode::None) {
            packet->hasAnyStencilOps = true;
        }

        const std::int32_t offscreenPassIdx = findOwningOffscreenPass(hdr.firstNodeId);
        if (offscreenPassIdx >= 0) {
            // Ensure ancestor passes record their child pass composites in exact Painter's order.
            std::vector<std::size_t> ancestorChain;
            for (std::int32_t anc = offscreenPassIdx; anc >= 0 && static_cast<std::size_t>(anc) < numPasses;
                 anc = packet->offscreenPasses[static_cast<std::size_t>(anc)].parentPassIndex) {
                ancestorChain.push_back(static_cast<std::size_t>(anc));
            }
            for (auto it = ancestorChain.rbegin(); it != ancestorChain.rend(); ++it) {
                emitChildPassesUpTo(*it, hdr.firstNodeId);
            }
            AppendPageToCoalesceGroups(
                tree,
                static_cast<std::uint32_t>(p),
                hdr.textureId,
                usesImageTex,
                hdr.customBrushId,
                blendMode,
                scissorActive,
                scissorPx,
                isTriangleList,
                stencilMode,
                stencilClipMask,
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
            usesImageTex,
            hdr.customBrushId,
            blendMode,
            scissorActive,
            scissorPx,
            isTriangleList,
            stencilMode,
            stencilClipMask,
            effDpiScale,
            mainSegmentGroups);
    }

    emitDynamicMeshesUpTo(pageCount);
    flushMainGroupsToPacket();
    emitTopLevelPassesUpTo(0xFFFFFFFFu, true);

    for (std::size_t passIdx = 0u; passIdx < numPasses; ++passIdx) {
        emitChildPassesUpTo(passIdx, 0xFFFFFFFFu);
        flushOffscreenGroupsToPacket(passIdx);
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

    if (unifiedUninit) {
        AtlasDeltaUpload up{};
        up.target = AtlasUploadTarget::UnifiedUiAtlas;
        up.slotId = 0u;
        up.region = RectU32{0u, 0u, kUnifiedUiAtlasSize, kUnifiedUiAtlasSize};
        up.fullWidth = kUnifiedUiAtlasSize;
        up.fullHeight = kUnifiedUiAtlasSize;
        up.format = TextureFormat::RGBA8_UNORM;
        up.isFullReplace = true;
        up.sourceRevision = fontRev ^ (mtsdfRev * 1315423911ULL) ^ (gradRev * 2654435761ULL);
        auto fullBuf = std::make_shared<std::vector<std::uint8_t>>(
            static_cast<std::size_t>(kUnifiedUiAtlasSize) * kUnifiedUiAtlasSize * 4u,
            0u);

        std::vector<std::uint8_t> fontRegion;
        std::uint32_t fontW = 0u;
        std::uint32_t fontRows = 0u;
        std::uint64_t copiedFontRev = fontRev;
        fontAtlas.CopyGlyphRegionRgba8(512u, fontRegion, fontW, fontRows, &copiedFontRev);
        up.sourceRevision = copiedFontRev ^ (mtsdfRev * 1315423911ULL) ^ (gradRev * 2654435761ULL);
        if (fontW == kUnifiedUiAtlasSize && fontRows > 0u) {
            const std::size_t copyBytes =
                static_cast<std::size_t>(kUnifiedUiAtlasSize) * std::min<std::uint32_t>(512u, fontRows) * 4u;
            std::memcpy(fullBuf->data(), fontRegion.data(), copyBytes);
        }

        if (mtsdfRows > 0u) {
            const auto& mtsdfBuf = tree.MtsdfAtlasRgba8();
            const std::size_t mtsdfBytes = static_cast<std::size_t>(mtsdfRows) * kUnifiedUiAtlasSize * 4u;
            if (mtsdfBuf.size() >= mtsdfBytes) {
                std::memcpy(
                    fullBuf->data() + static_cast<std::size_t>(512u) * kUnifiedUiAtlasSize * 4u,
                    mtsdfBuf.data(),
                    mtsdfBytes);
            }
        }

        const std::uint32_t minAllowedRow = 512u + mtsdfRows;
        BakeGradientRowsForPacket(gradReg, kUnifiedUiAtlasSize, minAllowedRow, fullBuf->data());
        up.sharedFullPixels = std::move(fullBuf);
        packet->atlasUploads.push_back(std::move(up));

        if (ioTracker != nullptr) {
            ioTracker->fontRevision = copiedFontRev;
            ioTracker->mtsdfOwnerId = mtsdfOwnerId;
            ioTracker->mtsdfRevision = mtsdfRev;
            ioTracker->mtsdfRows = mtsdfRows;
            ioTracker->gradientRevision = gradRev;
            ioTracker->gradientRows = ComputeActiveGradientRowCount(gradReg, kUnifiedUiAtlasSize, minAllowedRow);
            ioTracker->unifiedInitialized = true;
        }
    } else {
        if (fontDirty) {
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
                up.sourceRevision = trackerFontRev;
                up.sharedFullPixels = std::make_shared<std::vector<std::uint8_t>>(std::move(dirtyBand));
                packet->atlasUploads.push_back(std::move(up));
            }
            ioTracker->fontRevision = trackerFontRev;
        }

        const std::uint32_t minAllowedRow = 512u + mtsdfRows;
        bool gradOverlappedByMtsdf = false;
        if (mtsdfDirty) {
            const bool sameOwner = (mtsdfOwnerId == ioTracker->mtsdfOwnerId);
            const std::uint32_t prevRows = ioTracker->mtsdfRows;
            const std::uint32_t uploadRows = std::min<std::uint32_t>(
                448u,
                sameOwner ? std::max(mtsdfRows, prevRows) : std::max(mtsdfRows, prevRows));
            if (uploadRows > 0u) {
                auto mtsdfBand = std::make_shared<std::vector<std::uint8_t>>(
                    static_cast<std::size_t>(uploadRows) * kUnifiedUiAtlasSize * 4u,
                    0u);
                if (mtsdfRows > 0u) {
                    const auto& mtsdfBuf = tree.MtsdfAtlasRgba8();
                    const std::size_t mtsdfBytes = static_cast<std::size_t>(mtsdfRows) * kUnifiedUiAtlasSize * 4u;
                    if (mtsdfBuf.size() >= mtsdfBytes) {
                        std::memcpy(mtsdfBand->data(), mtsdfBuf.data(), mtsdfBytes);
                    }
                }
                AtlasDeltaUpload up{};
                up.target = AtlasUploadTarget::UnifiedUiAtlas;
                up.slotId = 0u;
                up.region = RectU32{0u, 512u, kUnifiedUiAtlasSize, uploadRows};
                up.fullWidth = kUnifiedUiAtlasSize;
                up.fullHeight = kUnifiedUiAtlasSize;
                up.format = TextureFormat::RGBA8_UNORM;
                up.isFullReplace = false;
                up.sourceRevision = mtsdfRev;
                up.sharedFullPixels = std::move(mtsdfBand);
                packet->atlasUploads.push_back(std::move(up));
                if (512u + uploadRows > kUnifiedUiAtlasSize - ioTracker->gradientRows) {
                    gradOverlappedByMtsdf = true;
                }
            }
            ioTracker->mtsdfOwnerId = mtsdfOwnerId;
            ioTracker->mtsdfRevision = mtsdfRev;
            ioTracker->mtsdfRows = mtsdfRows;
        }

        if (gradDirty || gradOverlappedByMtsdf) {
            std::uint32_t firstGradRow = 0u;
            std::uint32_t gradBandRows = 0u;
            std::uint32_t activeGradRows = 0u;
            std::vector<std::uint8_t> gradBand;
            BakeGradientBandForPacket(
                gradReg,
                kUnifiedUiAtlasSize,
                minAllowedRow,
                ioTracker->gradientRows,
                firstGradRow,
                gradBandRows,
                activeGradRows,
                gradBand);
            if (gradBandRows > 0u && !gradBand.empty()) {
                AtlasDeltaUpload up{};
                up.target = AtlasUploadTarget::UnifiedUiAtlas;
                up.slotId = 0u;
                up.region = RectU32{0u, firstGradRow, kUnifiedUiAtlasSize, gradBandRows};
                up.fullWidth = kUnifiedUiAtlasSize;
                up.fullHeight = kUnifiedUiAtlasSize;
                up.format = TextureFormat::RGBA8_UNORM;
                up.isFullReplace = false;
                up.sourceRevision = gradRev;
                up.sharedFullPixels = std::make_shared<std::vector<std::uint8_t>>(std::move(gradBand));
                packet->atlasUploads.push_back(std::move(up));
            }
            ioTracker->gradientRevision = gradRev;
            ioTracker->gradientRows = activeGradRows;
        }
    }

    // 4. Extract Unit 1 ImageAtlas slot deltas + released slots
    const ImageAtlas& imageAtlas = ResolveImageAtlasForPacket(tree);
    if (imageAtlas.HasTextureSlot(ImageAtlas::kSharedUiAtlasTextureId)) {
        addReferencedSlot(ImageAtlas::kSharedUiAtlasTextureId);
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
                up.sharedFullPixels = std::make_shared<std::vector<std::uint8_t>>(std::move(subRect));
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
}

} // namespace aero
