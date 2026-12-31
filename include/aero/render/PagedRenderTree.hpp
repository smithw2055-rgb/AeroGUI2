#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aero/asset/GradientBrush.hpp"
#include "aero/asset/MtsdfPathBaker.hpp"
#include "aero/drawing/Geometry.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero {

class UIResourceStore;

enum class AeroPrimType : std::uint16_t {
    SolidQuad = 0,
    SdfRoundedRect = 1,
    SdfTextGlyph = 2,
    TexturedQuad = 3,
    MsdfVectorPath = 4,      // 4-channel MTSDF Vector Path (4-vertex Quad, 0 CPU triangulation)
    SdfRadialArc = 5,        // Analytical SDF Ring/Arc/Progressbar (startAngle, sweepAngle, innerRadius)
    DynamicMesh = 6,         // Deformable 2D triangle strip/indexed quad mesh inside 4KB CommandPage
    SdfEllipse = 7,          // Analytical SDF Ellipse / Circle fill & hollow stroke (P1-3)
    GradientRoundedRect = 8, // Multi-stop Linear/Radial Gradient RoundedRect & Ellipse (P1-3)
};

// High-bit SDF sub-mode stored in bits [3..4] of AeroVertex::primType when (primType & 0x7u) == SdfRoundedRect:
//   Mode 0: Compact uniform fast path (uniform CornerRadius + legacy single-quad borderThickness)
//   Mode 1: Hollow SDF border ring with uniform CornerRadius (uniform or 4-side BorderThickness)
//   Mode 2: Asymmetric 4-corner CornerRadius(topLeft, topRight, bottomRight, bottomLeft) pure fill
//   Mode 3: Asymmetric 4-corner CornerRadius(topLeft, topRight, bottomRight, bottomLeft) hollow SDF border ring
enum AeroSdfPrimMode : std::uint16_t {
    AeroSdfPrimMode_UniformFast = 0u,
    AeroSdfPrimMode_UniformHollowBorder = 1u,
    AeroSdfPrimMode_AsymmetricFill = 2u,
    AeroSdfPrimMode_AsymmetricHollowBorder = 3u,
};

enum AeroVertexFlags : std::uint16_t {
    AeroVertexFlag_None = 0u,
    AeroVertexFlag_GrayscaleSdfText = 1u << 0u,
    AeroVertexFlag_HasBorder = 1u << 1u,
    AeroVertexFlag_PremultipliedAlpha = 1u << 2u,
    // Slot zero is also the shared image atlas; mark textured indexed meshes explicitly.
    AeroVertexFlag_SamplesSharedImageAtlas = 1u << 3u,
};

// 24-byte compact GPU vertex aligned with 32-bit float pipeline (0 fp64 conversion)
struct AeroVertex {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    std::uint32_t rgba = 0xFFFFFFFFu;
    std::uint16_t primType = static_cast<std::uint16_t>(AeroPrimType::SolidQuad);
    std::uint16_t flags = 0u;
};

static_assert(sizeof(AeroVertex) == 24, "AeroVertex must be exactly 24 bytes.");
static_assert(alignof(AeroVertex) == 4, "AeroVertex must be 4-byte aligned.");

inline constexpr std::size_t kCommandPageSizeBytes = 4096;
inline constexpr std::size_t kCommandPageHeaderBytes = 64;
inline constexpr std::size_t kVerticesPerCommandPage =
    (kCommandPageSizeBytes - kCommandPageHeaderBytes) / sizeof(AeroVertex); // 168 vertices (42 quads)

enum CommandPageFlags : std::uint32_t {
    CommandPageFlag_None = 0u,
    CommandPageFlag_ScissorClipActive = 1u << 0u,
    CommandPageFlag_HasPerspective3D = 1u << 1u,
    CommandPageFlag_CustomShader = 1u << 2u,
    CommandPageFlag_UsesImageTexture = 1u << 3u,
    CommandPageFlag_TriangleList = 1u << 4u,
    CommandPageFlag_HasStencilOp = 1u << 5u,
    CommandPageFlag_StencilModeShift = 8u,
    CommandPageFlag_StencilModeMask = 0x0Fu << 8u,
    CommandPageFlag_StencilClipMaskShift = 16u,
    CommandPageFlag_StencilClipMaskMask = 0xFFu << 16u,
};

struct CommandPageHeader {
    std::uint32_t pageIndex = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t nodeCount = 0;
    std::uint32_t dirtyRevision = 1;
    std::uint32_t firstNodeId = 0;
    std::uint32_t maxQuads = static_cast<std::uint32_t>(kVerticesPerCommandPage / 4);
    std::uint64_t dirtyQuadMask = 0;
    float clipX = 0.0f;
    float clipY = 0.0f;
    float clipW = 16384.0f;
    float clipH = 16384.0f;
    std::uint32_t flags = 0;
    std::uint32_t textureId = 0u; // 0 = default font/UI Skyline atlas, >0 = standalone texture handle
    std::uint32_t blendMode = 0u;
    std::uint32_t customBrushId = 0u; // 0 = UberUi, >0 = 1-based index into customBrushStates_

    [[nodiscard]] constexpr std::uint32_t TextureId() const noexcept { return textureId; }
    constexpr void SetTextureId(std::uint32_t texId) noexcept { textureId = texId; }
    [[nodiscard]] constexpr std::uint32_t BlendMode() const noexcept { return blendMode; }
    constexpr void SetBlendMode(std::uint32_t bm) noexcept { blendMode = bm; }
    [[nodiscard]] constexpr std::uint32_t CustomBrushId() const noexcept { return customBrushId; }
    constexpr void SetCustomBrushId(std::uint32_t id) noexcept { customBrushId = id; }
    [[nodiscard]] constexpr bool IsTriangleList() const noexcept {
        return (flags & CommandPageFlag_TriangleList) != 0u;
    }
    [[nodiscard]] constexpr StencilBatchMode StencilMode() const noexcept {
        return static_cast<StencilBatchMode>((flags & CommandPageFlag_StencilModeMask) >> CommandPageFlag_StencilModeShift);
    }
    [[nodiscard]] constexpr std::uint8_t StencilClipMask() const noexcept {
        return static_cast<std::uint8_t>((flags & CommandPageFlag_StencilClipMaskMask) >> CommandPageFlag_StencilClipMaskShift);
    }
};

struct CustomBrushBatchState {
    std::uint64_t shaderKey = 0u;
    CustomShaderHandle externalShader{};
    std::uint32_t textureId0 = 0u;
    std::uint32_t textureId1 = 0u;
    std::array<std::uint8_t, 128> userParams{};
    std::uint8_t userParamBytes = 0u;
};

static_assert(sizeof(CommandPageHeader) == 64, "CommandPageHeader must be exactly 64 bytes.");

// Exactly 4KB (4096 bytes) paged GPU command/vertex block
struct alignas(64) CommandPage {
    CommandPageHeader header{};
    std::array<AeroVertex, kVerticesPerCommandPage> vertices{};
};

static_assert(sizeof(CommandPage) == kCommandPageSizeBytes, "CommandPage must be exactly 4096 bytes (4KB).");

struct GlyphUvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    float advanceX = 8.0f;
    bool valid = false;
};

struct RenderNodeDescriptor {
    std::uint32_t nodeId = 0;
    std::uint32_t pageIndex = 0;
    std::uint16_t vertexOffsetInPage = 0;
    std::uint16_t vertexCount = 4;
    AeroPrimType primType = AeroPrimType::SolidQuad;
    std::uint16_t encodedSdfParams = 0;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float opacity = 1.0f;
    float cornerRadius = 0.0f;
    float borderThickness = 0.0f;
    // UV rectangle for TexturedQuad / MsdfVectorPath (unused by SolidQuad/SdfRoundedRect)
    float uv0X = 0.0f;
    float uv0Y = 0.0f;
    float uv1X = 1.0f;
    float uv1Y = 1.0f;
    // 2D affine matrix (m00, m01, m10, m11, tx, ty) & cached ancestor state
    float m00 = 1.0f;
    float m01 = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float tx = 0.0f;
    float ty = 0.0f;
    float baseTx = 0.0f;
    float baseTy = 0.0f;
    float inheritedOpacity = 1.0f;
    std::uint32_t baseRgba = 0xFFFFFFFFu;
    std::uint16_t encodedPrimExtra = 0; // High bits [3..15] OR'd into AeroVertex::primType for 4-corner/border SDF or gradientId
    bool isHollowBorder = false;        // True when node renders an independent hollow BorderBrush/Stroke ring
    bool isEllipseShape = false;        // True when GradientRoundedRect clips to analytical SDF Ellipse
    std::uint32_t textureId = 0u;
    std::uint32_t customBrushId = 0u;
    std::uint32_t gradientBrushId = 0u; // Non-zero GradientBrushRegistry ID for AeroPrimType::GradientRoundedRect
    std::uint64_t mtsdfPathHash = 0;
    const void* sourceElement = nullptr;
    CornerRadius cornerRadii{};
    Thickness borderThicknesses{};
    // P1-5: 3D perspective planar homography & soft SDF shadow/blur parameters
    bool hasPerspective3D = false;
    BlendingMode blendMode = BlendingMode::Normal;
    float softFeatherPx = 0.0f;
    float sdfPadPx = 0.0f;
    std::uint32_t worldMatrix3DIndex = 0xFFFFFFFFu;
};

struct DynamicMeshIndexedDraw {
    std::size_t insertAfterPageIndex = 0u;
    std::uint32_t insertBeforeNodeId = 0u;
    std::uint32_t imageSlotId = 0u;
    BlendingMode blendMode = BlendingMode::Normal;
    std::uint8_t stencilClipMask = 0u;
    bool scissorActive = false;
    Rect scissorRect{};
    std::vector<AeroVertex> vertices;
    std::vector<std::uint16_t> indices;
};

struct BlurLayerSpan {
    std::uint32_t firstNodeId = 0u;
    std::uint32_t endNodeId = 0u;
    float radiusPx = 0.0f;
    float worldScale = 1.0f;
    Rect clipRect{0.0f, 0.0f, 16384.0f, 16384.0f};
    bool clipActive = false;
    UIEffectKind effectMode = UIEffectKind::Blur;
    std::uint64_t maskMtsdfHash = 0u;
    Rect maskDestRect{};
    float maskOpacity = 1.0f;
    float amountX = 0.0f;
    float angleDeg = 0.0f;
    float saturation = 1.0f;
    Color effectColor{1.0f, 1.0f, 1.0f, 1.0f};
    float effectOpacity = 1.0f;
    BlendingMode blendMode = BlendingMode::Normal;
    bool hasOpacityMask = false;
    std::uint32_t opacityMaskGradId = 0u;
    std::uint32_t opacityMaskSolidRgba = 0xFFFFFFFFu;
    float opacityMaskOpacity = 1.0f;
    Rect opacityMaskLocalRect{};
    Matrix2D opacityMaskInvWorld2D{};
    std::array<float, 4> opacityMaskStopOffsets{
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN()};
};

struct RichGlyphStyle {
    Color color{1.0f, 1.0f, 1.0f, 1.0f};
    bool hasCustomColor = false;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
};

// Pack RGBA [0..1] floats into ABGR/RGBA 32-bit uint
[[nodiscard]] std::uint32_t PackColorRgba8(const Color& color, float opacityMultiplier = 1.0f) noexcept;

void ApplyTextAlignmentToLayout(
    TextLayoutResult& layout,
    TextAlignment align,
    float alignBoxWidth) noexcept;

// Pack cornerRadius and borderThickness (in 0.5px steps, 0..127.5px) into 16-bit flags (uniform fast path)
[[nodiscard]] std::uint16_t PackSdfRoundedRectParams(float cornerRadius, float borderThickness) noexcept;
void UnpackSdfRoundedRectParams(
    std::uint16_t packed,
    float& outCornerRadius,
    float& outBorderThickness) noexcept;

[[nodiscard]] constexpr bool IsUniformCornerRadius(const CornerRadius& cr) noexcept {
    return cr.topLeft == cr.topRight &&
           cr.topRight == cr.bottomRight &&
           cr.bottomRight == cr.bottomLeft;
}

[[nodiscard]] constexpr bool IsUniformThickness(const Thickness& bt) noexcept {
    return bt.left == bt.top &&
           bt.top == bt.right &&
           bt.right == bt.bottom;
}

// Pack 4-component CornerRadius + 4-side BorderThickness + hollow border mode into AeroVertex::primType[3..15] & flags[0..15]
void PackSdfRoundedRectVertexParams(
    const CornerRadius& cornerRadii,
    const Thickness& borderThickness,
    bool hollowBorder,
    std::uint16_t& outPrimExtra,
    std::uint16_t& outFlags) noexcept;

void UnpackSdfRoundedRectVertexParams(
    std::uint16_t vertexPrimType,
    std::uint16_t vertexFlags,
    CornerRadius& outCornerRadii,
    Thickness& outBorderThickness,
    bool& outHollowBorder) noexcept;

// P1-3: Analytical SDF Ellipse / Circle vertex packing & CPU coverage reference
[[nodiscard]] std::uint16_t PackSdfEllipseParams(
    float strokeThickness,
    bool hollowStroke) noexcept;
void UnpackSdfEllipseParams(
    std::uint16_t packedFlags,
    float& outStrokeThickness,
    bool& outHollowStroke) noexcept;
[[nodiscard]] float EvaluateSdfEllipseCoverage(
    float sampleLocalX,
    float sampleLocalY,
    float halfWidth,
    float halfHeight,
    float strokeThickness = 0.0f,
    bool hollowStroke = false,
    float aaFeatherWidth = 1.0f) noexcept;

// P1-3: GradientRoundedRect vertex packing (12-bit brushId in primType[4..15] + cornerRadius & ellipse bit in flags)
void PackGradientRoundedRectVertexParams(
    std::uint32_t gradientBrushId,
    float cornerRadius,
    bool isEllipseShape,
    std::uint16_t& outPrimExtra,
    std::uint16_t& outFlags) noexcept;
void UnpackGradientRoundedRectVertexParams(
    std::uint16_t vertexPrimWord,
    std::uint16_t vertexFlags,
    std::uint32_t& outGradientBrushId,
    float& outCornerRadius,
    bool& outIsEllipseShape) noexcept;

// Decode effective AeroPrimType from 16-bit AeroVertex::primType preserving P0-1 3-bit SdfRoundedRect extra modes
[[nodiscard]] constexpr AeroPrimType DecodeVertexPrimType(std::uint16_t rawVertexPrim) noexcept {
    const std::uint16_t low3 = static_cast<std::uint16_t>(rawVertexPrim & 0x0007u);
    if (low3 == 0u && (rawVertexPrim & 0x0008u) != 0u) {
        return AeroPrimType::GradientRoundedRect;
    }
    return static_cast<AeroPrimType>(low3);
}

// Pack MTSDF normalized UV range (in 1/4096 UV units), optional stroke width (bits 8..14), and strokeOnly bit (bit 15)
[[nodiscard]] std::uint16_t PackMtsdfParams(
    float pxRange,
    std::uint16_t atlasSize,
    float strokeThickness = 0.0f,
    bool strokeOnly = false) noexcept;
void UnpackMtsdfParams(
    std::uint16_t packed,
    float& outUvRange,
    float& outStrokeThickness) noexcept;
[[nodiscard]] constexpr bool IsMtsdfStrokeOnly(std::uint16_t packed) noexcept {
    return (packed & 0x8000u) != 0u;
}

// CPU reference evaluation matching the GPU UberShader SDF analytical rounded-rect anti-aliasing (uniform fast path)
[[nodiscard]] float EvaluateSdfRoundedRectCoverage(
    float sampleLocalX,
    float sampleLocalY,
    float halfWidth,
    float halfHeight,
    float cornerRadius,
    float aaFeatherWidth = 1.0f) noexcept;

// CPU reference evaluation matching GPU sdRoundedBox4(p, b, vec4(tr, br, tl, bl)) for asymmetric 4-corner CornerRadius
[[nodiscard]] float EvaluateSdfRoundedRectCoverage(
    float sampleLocalX,
    float sampleLocalY,
    float halfWidth,
    float halfHeight,
    const CornerRadius& cornerRadii,
    float aaFeatherWidth = 1.0f) noexcept;

// CPU reference evaluation for hollow SDF border rings with asymmetric 4-corner CornerRadius and 4-side BorderThickness
[[nodiscard]] float EvaluateSdfRoundedBorderCoverage(
    float sampleLocalX,
    float sampleLocalY,
    float halfWidth,
    float halfHeight,
    const CornerRadius& cornerRadii,
    const Thickness& borderThickness,
    float aaFeatherWidth = 1.0f) noexcept;

// CPU reference evaluation matching the GPU UberShader 4-channel MTSDF median(R,G,B) + fwidth AA
[[nodiscard]] float EvaluateMtsdfCoverage(
    const AxbMtsdfPathEntry& entry,
    float normX01,
    float normY01,
    float renderedWidthPx,
    float renderedHeightPx,
    bool singleChannelTrueSdfOnly = false) noexcept;

// Pack startAngleDeg [0..360) (6 bits), sweepAngleDeg [0..360] (6 bits), innerRadiusRatio01 [0..0.9375] (4 bits)
[[nodiscard]] std::uint16_t PackSdfRadialArcParams(
    float startAngleDeg,
    float sweepAngleDeg,
    float innerRadiusRatio01) noexcept;
void UnpackSdfRadialArcParams(
    std::uint16_t packed,
    float& outStartAngleDeg,
    float& outSweepAngleDeg,
    float& outInnerRadiusRatio01) noexcept;

// CPU reference evaluation matching the GPU UberShader SDF analytical radial ring/arc anti-aliasing
[[nodiscard]] float EvaluateSdfRadialArcCoverage(
    float sampleLocalX,
    float sampleLocalY,
    float halfWidth,
    float halfHeight,
    float startAngleDeg,
    float sweepAngleDeg,
    float innerRadiusRatio01,
    float aaFeatherWidth = 1.0f) noexcept;

struct PagedRenderTraversalState {
    Rect clipRect{0.0f, 0.0f, 16384.0f, 16384.0f};
    bool clipActive = false;
    float inheritedOpacity = 1.0f;
    float m00 = 1.0f;
    float m01 = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float tx = 0.0f;
    float ty = 0.0f;
    bool hasPerspective3D = false;
    BlendingMode blendMode = BlendingMode::Normal;
    bool hasInheritedDropShadow = false;
    bool shadowOnlyPass = false;
    float shadowWorldDx = 0.0f;
    float shadowWorldDy = 0.0f;
    float shadowWorldBlurR = 0.0f;
    Color shadowColor{0.0f, 0.0f, 0.0f, 0.0f};
    Matrix4x4 world3D{};
};

class PagedRenderTree {
public:
    using RenderTraversalState = PagedRenderTraversalState;

    PagedRenderTree();

    void Clear() noexcept;
    void ReserveCapacity(std::size_t expectedNodes);

    [[nodiscard]] std::uint32_t TreeId() const noexcept { return treeId_; }

    void SetRootDpiScale(float scale) noexcept;
    [[nodiscard]] float RootDpiScale() const noexcept { return rootDpiScale_; }

    void SetResourceStore(UIResourceStore* store) noexcept {
        if (resourceStore_ != store) {
            resourceStore_ = store;
            preCachedGlyphsReady_.store(false, std::memory_order_release);
        }
    }
    [[nodiscard]] UIResourceStore* ResourceStore() const noexcept { return resourceStore_; }
    [[nodiscard]] const AxbMtsdfPathEntry* FindMtsdfEntry(std::uint64_t pathHash) const noexcept;

    // Allocate a standalone fast-path render node (e.g. ECS HUD health bar or damage counter)
    std::uint32_t AllocateRenderNode(
        float x,
        float y,
        float width,
        float height,
        const Color& color,
        float cornerRadius = 0.0f,
        float borderThickness = 0.0f,
        const void* owner = nullptr);

    // Allocate a filled rounded-rect node supporting asymmetric 4-component CornerRadius(tl, tr, br, bl)
    std::uint32_t AllocateRoundedRectNode(
        float x,
        float y,
        float width,
        float height,
        const Color& color,
        const CornerRadius& cornerRadii,
        const void* owner = nullptr);

    // Allocate an analytical hollow SDF border ring node supporting independent BorderBrush, 4-corner radii & 4-side thickness
    std::uint32_t AllocateBorderRingNode(
        float x,
        float y,
        float width,
        float height,
        const Color& borderColor,
        const CornerRadius& cornerRadii,
        const Thickness& borderThickness,
        const void* owner = nullptr);

    // P1-3: Allocate an analytical SDF Ellipse / Circle node (fill or hollow stroke ring)
    std::uint32_t AllocateEllipseNode(
        float x,
        float y,
        float width,
        float height,
        const Color& color,
        float strokeThickness = 0.0f,
        bool hollowStroke = false,
        float opacity = 1.0f,
        const void* owner = nullptr);

    // P1-3: Allocate a multi-stop Linear/Radial Gradient RoundedRect (or Ellipse) node
    std::uint32_t AllocateGradientRoundedRectNode(
        float x,
        float y,
        float width,
        float height,
        std::uint32_t gradientBrushId,
        const CornerRadius& cornerRadii = CornerRadius{},
        bool isEllipseShape = false,
        const Color& tintModulator = Color{1.0f, 1.0f, 1.0f, 1.0f},
        float opacity = 1.0f,
        const void* owner = nullptr);

    // Allocate a multi-digit HUD numeric node backed by pre-cached glyph UVs (0 font shaping)
    std::uint32_t AllocateHudDigitsNode(
        float x,
        float y,
        float glyphWidth,
        float glyphHeight,
        std::uint32_t maxDigits,
        const Color& color);

    // Allocate a general UTF-8 SdfTextGlyph run node (supports TTF/SDF FontAtlas, wrapping & CJK shards, up to 42 glyphs/page)
    std::uint32_t AllocateTextRunNode(
        float x,
        float y,
        float fontSize,
        std::string_view utf8Text,
        const Color& color,
        float opacity = 1.0f,
        std::uint32_t reservedGlyphCapacity = 0,
        const void* owner = nullptr,
        std::string_view fontFamily = {},
        float maxWidth = 1000000.0f,
        TextWrapping wrapMode = TextWrapping::NoWrap);

    // Allocate a 4-vertex 4-channel MTSDF vector path quad (0 CPU triangulation)
    std::uint32_t AllocateMtsdfPathNode(
        float x,
        float y,
        float width,
        float height,
        const AxbMtsdfPathEntry& mtsdfEntry,
        const Color& fillColor,
        float strokeThickness = 0.0f,
        float opacity = 1.0f,
        const void* owner = nullptr);

    // Tessellate an SVG path into trimmed polyline stroke nodes via MtsdfPathBaker::ParseSvgPathToSubpaths
    std::uint16_t AllocateSvgPathStrokeNodes(
        std::string_view pathStr,
        const Rect& box,
        Stretch stretch,
        float strokeWidth,
        const Color& strokeColor,
        std::uint32_t strokeGradId = 0u,
        float opacity = 1.0f,
        const void* owner = nullptr,
        float trimStart01 = 0.0f,
        float trimEnd01 = 1.0f);

    // Allocate a 4-vertex textured image quad (default textureId = 0 shared UI atlas)
    std::uint32_t AllocateTexturedNode(
        float x,
        float y,
        float width,
        float height,
        float u0,
        float v0,
        float u1,
        float v1,
        const Color& tintColor,
        float opacity = 1.0f,
        const void* owner = nullptr);

    // Allocate a 4-vertex textured image quad bound to an explicit textureId slot
    std::uint32_t AllocateTexturedNode(
        float x,
        float y,
        float width,
        float height,
        float u0,
        float v0,
        float u1,
        float v1,
        const Color& tintColor,
        float opacity,
        const void* owner,
        std::uint32_t textureId);

    // Allocate a 4-vertex CustomShader quad (b1 UserParams <= 128B + up to 2 textures t0/t1)
    std::uint32_t AllocateCustomBrushNode(
        float x,
        float y,
        float width,
        float height,
        float u0,
        float v0,
        float u1,
        float v1,
        const Color& tintColor,
        float opacity,
        const void* owner,
        std::uint64_t shaderKey,
        const void* userParamsData,
        std::uint8_t userParamBytes,
        std::uint32_t textureId0,
        std::uint32_t textureId1 = 0u,
        CustomShaderHandle externalShader = {});

    [[nodiscard]] const CustomBrushBatchState* GetCustomBrushState(std::uint32_t customBrushId) const noexcept {
        if (customBrushId == 0u || customBrushId > customBrushStates_.size()) {
            return nullptr;
        }
        return &customBrushStates_[customBrushId - 1u];
    }

    void SetUseGpuCustomShaders(bool enabled) noexcept { useGpuCustomShaders_ = enabled; }
    [[nodiscard]] bool UseGpuCustomShaders() const noexcept { return useGpuCustomShaders_; }
    void SetUseGpuVectorStencil(bool enabled) noexcept { useGpuVectorStencil_ = enabled; }
    [[nodiscard]] bool UseGpuVectorStencil() const noexcept { return useGpuVectorStencil_; }

    void SetActiveStencilState(StencilBatchMode mode, std::uint8_t clipMask = 0u) noexcept {
        if (activeStencilMode_ != mode || activeStencilClipMask_ != clipMask) {
            activeStencilMode_ = mode;
            activeStencilClipMask_ = clipMask;
            coalesceBarrierPage_ = pages_.size();
        }
    }
    [[nodiscard]] StencilBatchMode ActiveStencilMode() const noexcept { return activeStencilMode_; }
    [[nodiscard]] std::uint8_t ActiveStencilClipMask() const noexcept { return activeStencilClipMask_; }

    // Allocate GPU triangle-list vertices (pre-transformed by world2D/world3D) for stencil path fills
    std::uint32_t AllocateStencilTriangleListNodes(
        const Point* xyVerts,
        std::size_t vertCount,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool hasPerspective3D,
        const void* owner = nullptr);

    // Allocate a 4-vertex analytical SDF radial arc / ring / gauge quad (0 CPU tessellation)
    std::uint32_t AllocateRadialArcNode(
        float x,
        float y,
        float width,
        float height,
        float startAngleDeg,
        float sweepAngleDeg,
        float innerRadiusRatio01,
        const Color& color,
        float opacity = 1.0f,
        const void* owner = nullptr);

    bool UpdateRadialArcNode(
        std::uint32_t nodeId,
        float startAngleDeg,
        float sweepAngleDeg,
        float innerRadiusRatio01) noexcept;

    // Reserve a contiguous batch of N HUD bar nodes for O(1) SIMD/pointer-walk Track B updates
    std::uint32_t AllocateHudBarBatch(
        std::size_t count,
        float startX,
        float startY,
        float barWidth,
        float barHeight,
        float verticalSpacing,
        const Color& color,
        float cornerRadius = 4.0f);

    // Partial node updates: re-records ONLY the owning 4KB CommandPage and marks that page dirty
    bool UpdateNodeWidth(std::uint32_t nodeId, float newWidth) noexcept;
    bool UpdateNodeOpacity(std::uint32_t nodeId, float newOpacity) noexcept;
    bool UpdateSolidBoxNodeInPlace(
        std::uint32_t nodeId,
        const Rect& rect,
        const Color& fillColor,
        const CornerRadius& cornerRadii,
        const Matrix2D& world2D,
        BlendingMode blend) noexcept;
    bool UpdateGradientBoxNodeInPlace(
        std::uint32_t nodeId,
        const Rect& rect,
        std::uint32_t gradientBrushId,
        const Color& tintModulator,
        const CornerRadius& cornerRadii,
        const Matrix2D& world2D,
        BlendingMode blend) noexcept;
    bool UpdateBorderRingNodeInPlace(
        std::uint32_t nodeId,
        const Rect& rect,
        const Color& borderColor,
        const CornerRadius& cornerRadii,
        const Thickness& borderThickness,
        const Matrix2D& world2D,
        BlendingMode blend) noexcept;
    void SetSyncedWorldState(
        std::uint64_t worldId,
        std::uint64_t structureVersion,
        std::uint64_t drawBufferVersion = 0u) noexcept {
        syncedWorldId_ = worldId;
        syncedStructureVersion_ = structureVersion;
        syncedDrawBufferVersion_ = drawBufferVersion;
    }
    [[nodiscard]] bool MatchesSyncedWorldState(
        std::uint64_t worldId,
        std::uint64_t structureVersion) const noexcept {
        return worldId != 0u &&
               syncedWorldId_ == worldId &&
               syncedStructureVersion_ == structureVersion;
    }
    [[nodiscard]] std::uint64_t SyncedDrawBufferVersion() const noexcept {
        return syncedDrawBufferVersion_;
    }
    void SetSyncedFontEvictionGeneration(std::uint64_t gen) noexcept {
        syncedFontEvictionGen_ = gen;
    }
    [[nodiscard]] std::uint64_t SyncedFontEvictionGeneration() const noexcept {
        return syncedFontEvictionGen_;
    }
    bool UpdateNodeTransform2D(
        std::uint32_t nodeId,
        float m00,
        float m01,
        float m10,
        float m11,
        float tx,
        float ty) noexcept;
    bool UpdateHudDigitsText(std::uint32_t nodeId, std::string_view asciiDigits);
    bool UpdateTextRunNode(
        std::uint32_t nodeId,
        float x,
        float y,
        float fontSize,
        std::string_view utf8Text,
        const Color& color,
        float opacity,
        std::string_view fontFamily = {},
        float maxWidth = 1000000.0f,
        TextWrapping wrapMode = TextWrapping::NoWrap) noexcept;
    bool InvalidateNodePage(std::uint32_t nodeId) noexcept;
    bool RefreshTextNode(std::uint32_t nodeId) noexcept;
    std::size_t RefreshGlyphRange(std::uint32_t rangeStart, std::uint32_t rangeEnd) noexcept;

    // Track B (EcsColumnSimdTrack) direct zero-allocation batch update:
    // Reads contiguous float values (with byte stride & offset) and directly updates
    // PagedRenderTree node widths and 4KB page vertices, bypassing DP & LayoutEngine.
    std::size_t BatchUpdateWidthsFromRawColumn(
        std::uint32_t firstNodeId,
        std::size_t nodeCount,
        const void* rawColumnBase,
        std::size_t elementStrideBytes,
        std::size_t fieldByteOffset,
        float scaleFactor = 1.0f) noexcept;

    [[nodiscard]] std::size_t PageCount() const noexcept { return pages_.size(); }
    [[nodiscard]] const std::vector<CommandPage>& Pages() const noexcept { return pages_; }
    [[nodiscard]] const CommandPage& GetPage(std::size_t pageIndex) const noexcept {
        return pages_[pageIndex];
    }
    [[nodiscard]] bool ComputePageScreenBoundsConst(std::size_t pageIdx, Rect& outBounds) const noexcept;
    [[nodiscard]] const float* PageVertexClipW(std::size_t pageIndex) const noexcept;
    [[nodiscard]] bool HasAnyPerspective3D() const noexcept { return hasAnyPerspective3D_; }

    [[nodiscard]] std::size_t NodeCount() const noexcept { return nodes_.size(); }
    [[nodiscard]] std::size_t EstimatedMemoryBytes() const noexcept;
    [[nodiscard]] const Matrix4x4& GetNodeWorldMatrix3D(const RenderNodeDescriptor& node) const noexcept;
    void SetNodeWorldMatrix3D(RenderNodeDescriptor& node, const Matrix4x4& world3D);
    [[nodiscard]] const RenderNodeDescriptor* GetNode(std::uint32_t nodeId) const noexcept {
        return (nodeId < nodes_.size()) ? &nodes_[nodeId] : nullptr;
    }
    void PushBlurLayerSpan(const BlurLayerSpan& span) {
        blurLayerSpans_.push_back(span);
        activeBlurSpanDepth_ += 1u;
        coalesceBarrierPage_ = pages_.size();
    }
    [[nodiscard]] const std::vector<BlurLayerSpan>& BlurLayerSpans() const noexcept {
        return blurLayerSpans_;
    }

    [[nodiscard]] bool ActiveClipEnabled() const noexcept { return activeClipEnabled_; }
    [[nodiscard]] const Rect& ActiveClipRect() const noexcept { return activeClipRect_; }
    void SetActiveClipState(bool enabled, const Rect& rect) noexcept {
        activeClipEnabled_ = enabled;
        activeClipRect_ = rect;
    }

    void AllocateIndexedDynamicMesh(
        const AeroVertex* verts,
        std::size_t vertCount,
        const std::uint16_t* indices,
        std::size_t indexCount,
        std::uint32_t imageSlotId,
        BlendingMode blendMode = BlendingMode::Normal) {
        if (!verts || vertCount == 0u || !indices || indexCount < 3u) {
            return;
        }
        DynamicMeshIndexedDraw draw{};
        draw.insertAfterPageIndex = pages_.size();
        draw.insertBeforeNodeId = static_cast<std::uint32_t>(nodes_.size());
        draw.imageSlotId = imageSlotId;
        draw.blendMode = blendMode;
        draw.stencilClipMask = activeStencilClipMask_;
        draw.scissorActive = activeClipEnabled_;
        draw.scissorRect = activeClipRect_;
        draw.vertices.assign(verts, verts + vertCount);
        draw.indices.assign(indices, indices + indexCount);
        dynamicMeshDraws_.push_back(std::move(draw));
        coalesceBarrierPage_ = pages_.size();
    }

    [[nodiscard]] const std::vector<DynamicMeshIndexedDraw>& DynamicMeshDraws() const noexcept {
        return dynamicMeshDraws_;
    }

    // Unified 1024x1024 UI atlas MTSDF lower-half region [y: 512..959] (1024 x 448 RGBA8)
    [[nodiscard]] std::uint32_t MtsdfAtlasOwnerId() const noexcept { return mtsdfOwnerId_; }
    [[nodiscard]] std::uint64_t MtsdfAtlasRevision() const noexcept { return mtsdfAtlasRevision_; }
    [[nodiscard]] std::uint32_t MtsdfAtlasPopulatedRows() const noexcept { return mtsdfPopulatedRows_; }
    [[nodiscard]] const std::vector<std::uint8_t>& MtsdfAtlasRgba8() const noexcept {
        return mtsdfAtlasRgba8_;
    }

    // Dirty 4KB page tracking
    [[nodiscard]] bool IsPageDirty(std::size_t pageIndex) const noexcept;
    [[nodiscard]] std::size_t DirtyPageCount() const noexcept;
    [[nodiscard]] const std::vector<std::uint32_t>& DirtyPageIndices() const noexcept {
        return dirtyPageList_;
    }
    void MarkAllPagesDirty() noexcept;
    void ClearDirtyPages() noexcept;

    [[nodiscard]] const GlyphUvRect& LookupPreCachedGlyph(char asciiChar) const {
        EnsurePreCachedDigitGlyphs();
        const auto idx = static_cast<std::uint8_t>(asciiChar) & 0x7Fu;
        return preCachedGlyphs_[idx];
    }
    [[nodiscard]] GlyphUvRect LookupCodePointGlyph(std::uint32_t codePoint) const noexcept;
    [[nodiscard]] GlyphUvRect LookupFontGlyph(
        std::string_view fontFamily,
        std::uint32_t codePoint,
        float fontSize = 14.0f) const noexcept;
    std::uint16_t EmitPreparedTextLayoutNodes(
        float x,
        float y,
        float fontSize,
        TextLayoutResult layout,
        const Color& color,
        float opacity,
        const RenderTraversalState& curState,
        const void* owner,
        TextAlignment textAlign = TextAlignment::Left,
        float alignBoxWidth = 0.0f,
        const std::vector<RichGlyphStyle>* optRichStyles = nullptr,
        const GradientBrushDesc* optFgGrad = nullptr,
        float gradBoxHeight = 0.0f,
        bool ignoreCustomGlyphColors = false,
        bool reserveDynamicSlack = false);

private:
    void InitPreCachedDigitGlyphs() const;
    void EnsurePreCachedDigitGlyphs() const;
    [[nodiscard]] TextLayoutResult MeasureTextWithStore(
        std::string_view utf8Text,
        std::string_view fontFamily,
        float fontSize,
        float maxWidth,
        TextWrapping wrapMode,
        float charSpacing = 0.0f) const;
    void RegisterMtsdfInTreeAtlas(const AxbMtsdfPathEntry& entry);
    bool TryGetPageScreenBounds(std::size_t pageIdx, Rect& outBounds) noexcept;
    std::uint32_t EnsurePageForAllocation(
        std::uint32_t neededVertices,
        const Rect& clipRect,
        bool clipActive,
        std::uint32_t textureId = 0u,
        std::uint32_t customBrushId = 0u,
        bool isTriangleList = false);
    float* EnsureWritablePageClipW(std::size_t pageIndex);
    void WriteQuadVertices(RenderNodeDescriptor& node) noexcept;
    void ZeroOutNodeVertices(RenderNodeDescriptor& node) noexcept;
    void MarkPageDirty(std::uint32_t pageIndex, std::uint16_t vertexOffsetInPage) noexcept;
    bool WriteLayoutGlyphSlice(
        std::uint32_t nodeId,
        float x,
        float y,
        float fontSize,
        const TextLayoutResult& layout,
        std::size_t& ioGlyphCursor,
        const Color& color,
        float opacity,
        const std::vector<RichGlyphStyle>* optRichStyles = nullptr,
        const GradientBrushDesc* optFgGrad = nullptr,
        float gradBoxWidth = 0.0f,
        float gradBoxHeight = 0.0f,
        bool ignoreCustomGlyphColors = false) noexcept;
    std::uint16_t EmitTextRunNodes(
        float x,
        float y,
        float fontSize,
        std::string_view utf8Text,
        const Color& color,
        float opacity,
        const RenderTraversalState& curState,
        const void* owner,
        std::string_view fontFamily = {},
        float maxWidth = 1000000.0f,
        TextWrapping wrapMode = TextWrapping::NoWrap,
        TextAlignment textAlign = TextAlignment::Left,
        float alignBoxWidth = 0.0f,
        const std::vector<RichGlyphStyle>* optRichStyles = nullptr,
        float charSpacing = 0.0f);
    friend class VisualRenderAdapter;

    std::uint32_t treeId_ = 1u;
    UIResourceStore* resourceStore_ = nullptr;
    Rect activeClipRect_{0.0f, 0.0f, 16384.0f, 16384.0f};
    bool activeClipEnabled_ = false;
    bool activeLocal3DClipEnabled_ = false;
    Rect activeLocal3DClipRect_{};
    Matrix2D activeLocal3DClipRefWorld2D_{};
    BlendingMode activeBlendMode_ = BlendingMode::Normal;
    StencilBatchMode activeStencilMode_ = StencilBatchMode::None;
    std::uint8_t activeStencilClipMask_ = 0u;
    std::vector<CommandPage> pages_;
    std::vector<Rect> pageScreenBounds_;
    std::vector<std::uint8_t> pageBoundsState_;
    std::size_t coalesceBarrierPage_ = 0u;
    std::uint32_t activeBlurSpanDepth_ = 0u;
    bool hasOutOfOrderCoalesce_ = false;
    Rect hintNextBounds_{};
    bool hasHintNextBounds_ = false;
    std::vector<std::uint32_t> pageClipWPoolIndices_;
    std::vector<std::array<float, kVerticesPerCommandPage>> pageClipWPool_;
    bool hasAnyPerspective3D_ = false;
    std::vector<RenderNodeDescriptor> nodes_;
    std::vector<Matrix4x4> worldMatrices3D_;
    std::vector<std::uint8_t> pageDirtyFlags_;
    std::vector<std::uint32_t> dirtyPageList_;
    struct StandaloneTextRunRecord {
        float x = 0.0f;
        float y = 0.0f;
        float fontSize = 14.0f;
        std::string utf8Text;
        std::string fontFamily;
        Color color{1.0f, 1.0f, 1.0f, 1.0f};
        float opacity = 1.0f;
        float maxWidth = 1000000.0f;
        TextWrapping wrapMode = TextWrapping::NoWrap;
    };

    std::vector<BlurLayerSpan> blurLayerSpans_;
    std::vector<DynamicMeshIndexedDraw> dynamicMeshDraws_;
    std::vector<CustomBrushBatchState> customBrushStates_;
    bool useGpuCustomShaders_ = true;
    bool useGpuVectorStencil_ = true;
    std::unordered_map<std::uint32_t, StandaloneTextRunRecord> standaloneTextRuns_;
    mutable std::atomic<bool> preCachedGlyphsReady_{false};
    mutable std::atomic<std::uint64_t> preCachedGlyphsEvictionGen_{0u};
    mutable std::mutex preCachedGlyphsMutex_;
    mutable std::array<GlyphUvRect, 128> preCachedGlyphs_{};
    float rootDpiScale_ = 1.0f;
    std::uint32_t mtsdfOwnerId_ = 0u;
    std::uint64_t syncedWorldId_ = 0u;
    std::uint64_t syncedStructureVersion_ = 0u;
    std::uint64_t syncedDrawBufferVersion_ = 0u;
    std::uint64_t syncedFontEvictionGen_ = 0u;
    std::uint64_t mtsdfAtlasRevision_ = 0u;
    std::uint32_t mtsdfPopulatedRows_ = 0u;
    std::uint32_t mtsdfShelfX_ = 0u;
    std::uint32_t mtsdfShelfY_ = 512u;
    std::uint32_t mtsdfShelfRowH_ = 0u;
    std::vector<std::uint8_t> mtsdfAtlasRgba8_;
    std::unordered_map<std::uint64_t, AxbMtsdfPathEntry> mtsdfEntries_;
};

} // namespace aero
