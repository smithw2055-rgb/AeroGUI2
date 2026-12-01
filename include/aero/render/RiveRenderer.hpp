#pragma once

#include <string_view>
#include <vector>
#include "aero/drawing/Geometry.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/UIResourceStore.hpp"

namespace aero {

struct RiveRenderRequest {
    std::string_view assetPath;
    std::uint32_t instanceId = 0u;
    float tLoopSec = 0.0f;
    float tStateSec = 0.0f;
    float reqW = 0.0f;
    float reqH = 0.0f;
    Stretch stretch = Stretch::Uniform;
    bool allowGpuVectorStencil = false;
    const std::pair<std::string, float>* inputs = nullptr;
    std::size_t inputCount = 0u;
};

enum class RiveVectorCommandKind : std::uint8_t {
    TexturedQuad = 0,
    SolidRect = 1,
    StencilFillNonZero = 2,
    StencilFillEvenOdd = 3,
    StencilCover = 4,
    StencilPromoteClip = 5,
    StencilClearClip = 6,
};

struct RiveVectorCommand {
    RiveVectorCommandKind kind = RiveVectorCommandKind::TexturedQuad;
    Rect localQuad{};
    Matrix2D localToArtboard = Matrix2D::Identity();
    bool isSolidRect = false;
    RasterizedPathMaskEntry mask{};
    Color color{1.0f, 1.0f, 1.0f, 1.0f};
    std::uint32_t gradientBrushId = 0u;
    std::uint8_t stencilClipMask = 0u;
    std::vector<Point> triangleVerts;
};

struct RiveEvaluatedScene {
    float natW = 0.0f;
    float natH = 0.0f;
    std::vector<RiveVectorCommand> commands;
};

[[nodiscard]] bool IsRiveAssetUri(std::string_view uri) noexcept;

[[nodiscard]] bool QueryRiveNaturalSize(
    std::string_view assetPath,
    const ImageAtlas& atlas,
    std::string_view localBaseDir,
    float& outWidth,
    float& outHeight);

// Exact point hit-test against the latest evaluated Rive scene (works for both cached masks
// and Phase 2 GPU stencil triangle-fan shapes without triggering CPU software rasterization).
// Returns true if a cached scene was found (with outHit = true iff point hits an opaque region).
[[nodiscard]] bool HitTestCachedRive(
    std::uint32_t instanceId,
    std::string_view assetPath,
    const UIResourceStore& store,
    const Rect& localBox,
    Stretch stretch,
    StretchDirection stretchDir,
    Point localPt,
    bool& outHit);

[[nodiscard]] bool EvaluateRiveToVectorCommands(
    const RiveRenderRequest& request,
    UIResourceStore& store,
    std::string_view localBaseDir,
    RiveEvaluatedScene& outScene);

[[nodiscard]] bool RenderRiveParamsToImageIfChanged(
    const RiveRenderRequest& request,
    const ImageAtlas& atlas,
    std::string_view localBaseDir,
    const std::uint64_t* prevPoseHash,
    std::uint64_t& outPoseHash,
    bool& outChanged,
    DecodedImage& outImage);

[[nodiscard]] bool RenderRiveUriToImage(
    std::string_view uri,
    const ImageAtlas& atlas,
    std::string_view localBaseDir,
    DecodedImage& outImage);

[[nodiscard]] bool RenderRiveUriToImageIfChanged(
    std::string_view uri,
    const ImageAtlas& atlas,
    std::string_view localBaseDir,
    const std::uint64_t* prevPoseHash,
    std::uint64_t& outPoseHash,
    bool& outChanged,
    DecodedImage& outImage);

} // namespace aero
