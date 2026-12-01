#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

#include "aero/drawing/Geometry.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero {

enum class AtlasUploadTarget : std::uint8_t {
    UnifiedUiAtlas = 0,
    ImageSlot = 1,
};

struct AtlasDeltaUpload {
    AtlasUploadTarget target = AtlasUploadTarget::UnifiedUiAtlas;
    std::uint32_t slotId = 0u;
    RectU32 region{};
    std::uint32_t fullWidth = 0u;
    std::uint32_t fullHeight = 0u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    bool isFullReplace = false;
    bool isExternal = false;
    NativeTextureHandle externalHandle{};
    std::uint64_t sourceRevision = 0u;
    std::shared_ptr<const std::vector<std::uint8_t>> sharedFullPixels;
    std::vector<std::uint8_t> inlinePixels;
};

struct AtlasSyncTracker {
    std::uint64_t fontRevision = 0u;
    std::uint32_t mtsdfOwnerId = 0u;
    std::uint64_t mtsdfRevision = 0u;
    std::uint32_t mtsdfRows = 0u;
    std::uint64_t gradientRevision = 0u;
    std::uint32_t gradientRows = 0u;
    bool unifiedInitialized = false;
    std::unordered_map<std::uint32_t, std::uint32_t> imageSlotRevisions;

    void Reset() noexcept {
        fontRevision = 0u;
        mtsdfOwnerId = 0u;
        mtsdfRevision = 0u;
        mtsdfRows = 0u;
        gradientRevision = 0u;
        gradientRows = 0u;
        unifiedInitialized = false;
        imageSlotRevisions.clear();
    }
};

enum class MainPassOpKind : std::uint8_t {
    DrawBatch = 0,
    CompositeOffscreenPass = 1,
    CompositeBackdropBlur = 2,
};

struct MainPassDrawItem {
    MainPassOpKind kind = MainPassOpKind::DrawBatch;
    std::uint32_t index = 0u;
};

struct OffscreenPassNode {
    std::uint32_t passIndex = 0u;
    std::uint32_t firstNodeId = 0u;
    std::uint32_t endNodeId = 0u;
    UIEffectKind effectKind = UIEffectKind::Blur;
    RectU32 boundsPx{};
    RectU32 paddedBoundsPx{};
    bool clipActive = false;
    RectU32 clipRectPx{};
    float radiusPx = 0.0f;
    float worldScale = 1.0f;
    float amountX = 0.0f;
    float angleDeg = 0.0f;
    float saturation = 1.0f;
    Color effectColor{1.0f, 1.0f, 1.0f, 1.0f};
    float effectOpacity = 1.0f;
    BlendingMode blendMode = BlendingMode::Normal;
    Rect maskDestRect{};
    std::uint64_t maskMtsdfHash = 0u;
    float maskOpacity = 1.0f;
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
    std::int32_t parentPassIndex = -1;
    std::uint32_t firstOffscreenBatchIndex = 0u;
    std::uint32_t offscreenBatchCount = 0u;
    std::uint32_t mainBatchInsertionIndex = 0u;
    std::vector<MainPassDrawItem> passItems;
};

struct RenderBatchRecord {
    static constexpr std::uint32_t kNoClipW = 0xFFFFFFFFu;

    RenderPipelineKind pipeline = RenderPipelineKind::UberUi;
    std::uint32_t firstVertex = 0u;
    std::uint32_t vertexCount = 0u;
    std::uint32_t firstClipW = kNoClipW;
    bool hasPerspective3D = false;
    bool isTriangleList = false;
    bool isIndexedDynamicMesh = false;
    std::uint32_t firstIndex = 0u;
    std::uint32_t indexCount = 0u;
    StencilBatchMode stencilMode = StencilBatchMode::None;
    std::uint8_t stencilClipMask = 0u;
    std::uint32_t imageSlotId = 0u;
    std::uint32_t auxImageSlotId = 0u;
    BlendingMode blendMode = BlendingMode::Normal;
    bool scissorActive = false;
    RectU32 scissorRectPx{};
    CustomShaderHandle customShader{};
    std::uint64_t customShaderKey = 0u;
    std::array<std::uint8_t, 128> customUserParams{};
    std::uint8_t customUserParamBytes = 0u;
};

struct RenderFramePacketBuildDesc {
    std::uint64_t frameSequence = 0u;
    std::uint32_t viewportWidth = 0u;
    std::uint32_t viewportHeight = 0u;
    float dpiScale = 1.0f;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;
    Color clearColor{0.06f, 0.08f, 0.11f, 1.0f};
};

struct RenderFramePacket {
    std::uint64_t frameSequence = 0u;
    std::uint32_t sourceTreeId = 0u;
    std::uint32_t viewportWidth = 0u;
    std::uint32_t viewportHeight = 0u;
    float dpiScale = 1.0f;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;
    Color clearColor{0.06f, 0.08f, 0.11f, 1.0f};
    bool hasAnyPerspective3D = false;
    bool hasAnyStencilOps = false;

    std::vector<AeroVertex> vertices;
    std::vector<std::uint16_t> dynamicMeshIndices;
    std::vector<float> clipW;
    std::vector<AtlasDeltaUpload> atlasUploads;
    std::vector<std::uint32_t> releasedImageSlots;
    std::vector<OffscreenPassNode> offscreenPasses;
    std::vector<RenderBatchRecord> offscreenBatches;
    std::vector<RenderBatchRecord> mainBatches;
    std::vector<MainPassDrawItem> mainPassItems;

    [[nodiscard]] bool NeedsOffscreen() const noexcept {
        return !offscreenPasses.empty();
    }

    [[nodiscard]] std::size_t TotalActiveVertices() const noexcept {
        return vertices.size();
    }

    void ClearKeepCapacity() noexcept {
        frameSequence = 0u;
        sourceTreeId = 0u;
        viewportWidth = 0u;
        viewportHeight = 0u;
        dpiScale = 1.0f;
        outputEncoding = OutputColorEncoding::GammaSRGB;
        paperWhiteNits = 80.0f;
        clearColor = Color{0.06f, 0.08f, 0.11f, 1.0f};
        hasAnyPerspective3D = false;
        hasAnyStencilOps = false;
        vertices.clear();
        dynamicMeshIndices.clear();
        clipW.clear();
        atlasUploads.clear();
        releasedImageSlots.clear();
        offscreenPasses.clear();
        offscreenBatches.clear();
        mainBatches.clear();
        mainPassItems.clear();
    }
};

class RenderFramePacketBuilder final {
public:
    RenderFramePacketBuilder() = delete;

    static void BuildInto(
        RenderFramePacket& outPacket,
        const PagedRenderTree& tree,
        const RenderFramePacketBuildDesc& desc,
        AtlasSyncTracker* ioTracker = nullptr);

    [[nodiscard]] static std::shared_ptr<const RenderFramePacket> Build(
        const PagedRenderTree& tree,
        const RenderFramePacketBuildDesc& desc,
        AtlasSyncTracker* ioTracker = nullptr);
};

} // namespace aero
