#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "aero/drawing/Geometry.hpp"
#include "aero/foundation/ColorEncoding.hpp"

namespace aero {

enum class BackendKind : std::uint8_t {
    Software = 0,
    OpenGL = 1,
    WebGL2 = 2,
    WebGPU = 3,
    D3D11 = 4,
    D3D12 = 5,
    Vulkan = 6,
    Metal = 7,
    CustomEngine = 8,
};

enum class TextureFormat : std::uint8_t {
    Unknown = 0,
    RGBA8_UNORM = 1,
    RGBA8_SRGB = 2,
    BGRA8_UNORM = 3,
    BGRA8_SRGB = 4,
    R8_UNORM = 5,
    RGBA16F = 6,
    RGB10A2_UNORM = 7,
    // Hardware block-compressed formats (pass-through via ITextureProvider)
    BC1_UNORM = 8,
    BC1_SRGB = 9,
    BC2_UNORM = 10,
    BC2_SRGB = 11,
    BC3_UNORM = 12,
    BC3_SRGB = 13,
    BC4_UNORM = 14,
    BC5_UNORM = 15,
    BC6H_UF16 = 16,
    BC7_UNORM = 17,
    BC7_SRGB = 18,
    ASTC_4x4_UNORM = 19,
    ASTC_4x4_SRGB = 20,
    ASTC_6x6_UNORM = 21,
    ASTC_6x6_SRGB = 22,
    ASTC_8x8_UNORM = 23,
    ASTC_8x8_SRGB = 24,
};

[[nodiscard]] constexpr bool IsCompressedTextureFormat(TextureFormat fmt) noexcept {
    return static_cast<std::uint8_t>(fmt) >= static_cast<std::uint8_t>(TextureFormat::BC1_UNORM);
}

[[nodiscard]] constexpr bool IsSrgbTextureFormat(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_SRGB:
        case TextureFormat::BGRA8_SRGB:
        case TextureFormat::BC1_SRGB:
        case TextureFormat::BC2_SRGB:
        case TextureFormat::BC3_SRGB:
        case TextureFormat::BC7_SRGB:
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x8_SRGB:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] std::uint32_t TextureFormatBytesPerPixelOrBlock(TextureFormat fmt) noexcept;
[[nodiscard]] std::uint32_t TextureFormatBlockExtent(TextureFormat fmt) noexcept;
[[nodiscard]] std::size_t ComputeTextureSliceBytes(
    TextureFormat fmt,
    std::uint32_t width,
    std::uint32_t height) noexcept;

struct DeviceCaps {
    bool ndcYUp = true;
    bool ndcZZeroToOne = true;
    bool textureOriginTopLeft = true;
    bool supportsDynamicRendering = false;
    bool supportsBindless = false;
    bool supportsHdrScRgb = false;
    bool supportsHdrPq10 = false;
    bool supportsPersistentMap = false;
    bool supportsBc1To3 = false;
    bool supportsBc4To5 = false;
    bool supportsBc6To7 = false;
    bool supportsAstc = false;
    bool supportsCustomShaders = false;
    bool supportsGpuVectorStencil = false;
    bool requiresGrayscaleSdfText = false;
    std::uint32_t maxFramesInFlight = 3u;
    std::uint32_t maxTextureSize = 4096u;

    [[nodiscard]] bool SupportsTextureFormat(TextureFormat fmt) const noexcept;
};

struct NativeCommandContext {
    BackendKind backend = BackendKind::Software;
    void* commandList = nullptr;
    void* extraContext = nullptr;
    std::uint32_t frameInFlight = 0u;
};

struct NativeTextureHandle {
    BackendKind backend = BackendKind::Software;
    std::uintptr_t primary = 0u;
    std::uint64_t descriptor = 0u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint16_t mipLevels = 1u;
    bool isSrgb = false;
    bool isPremultiplied = true;
    bool flipY = false;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return primary != 0u || descriptor != 0u;
    }
};

struct TextureHandle {
    std::uint64_t id = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return id != 0u; }
    [[nodiscard]] static constexpr TextureHandle Invalid() noexcept { return {}; }
    constexpr bool operator==(TextureHandle other) const noexcept { return id == other.id; }
    constexpr bool operator!=(TextureHandle other) const noexcept { return id != other.id; }
};

struct RenderTargetHandle {
    std::uint64_t id = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return id != 0u; }
    [[nodiscard]] static constexpr RenderTargetHandle Invalid() noexcept { return {}; }
    constexpr bool operator==(RenderTargetHandle other) const noexcept { return id == other.id; }
    constexpr bool operator!=(RenderTargetHandle other) const noexcept { return id != other.id; }
};

struct CustomShaderHandle {
    std::uint64_t id = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return id != 0u; }
    [[nodiscard]] static constexpr CustomShaderHandle Invalid() noexcept { return {}; }
    constexpr bool operator==(CustomShaderHandle other) const noexcept { return id == other.id; }
    constexpr bool operator!=(CustomShaderHandle other) const noexcept { return id != other.id; }
};

struct RectU32 {
    std::uint32_t x = 0u;
    std::uint32_t y = 0u;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;

    constexpr bool operator==(const RectU32& other) const noexcept {
        return x == other.x && y == other.y &&
               width == other.width && height == other.height;
    }
    constexpr bool operator!=(const RectU32& other) const noexcept {
        return !(*this == other);
    }
};

struct ClearDesc {
    Color color{0.0f, 0.0f, 0.0f, 0.0f};
    bool clearColor = true;
    bool clearStencil = false;
};

enum class TextureFilter : std::uint8_t {
    Nearest = 0,
    Linear = 1,
};

enum class TextureAddressMode : std::uint8_t {
    ClampToEdge = 0,
    Repeat = 1,
    Mirror = 2,
};

struct SamplerDesc {
    TextureFilter minFilter = TextureFilter::Linear;
    TextureFilter magFilter = TextureFilter::Linear;
    TextureAddressMode addressU = TextureAddressMode::ClampToEdge;
    TextureAddressMode addressV = TextureAddressMode::ClampToEdge;
};

struct TextureDesc {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t mipLevels = 1u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    SamplerDesc sampler{};
    bool isDynamic = false;
    bool isSrgb = false;
    const char* debugName = nullptr;
};

struct RenderTargetDesc {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    std::uint32_t sampleCount = 1u;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;
    bool isExternalBackbuffer = false;
    bool needStencil = false;
    void* nativeTargetView = nullptr;
    const char* debugName = nullptr;
};

struct CustomShaderPackage {
    std::uint64_t shaderKey = 0u;
    BackendKind backend = BackendKind::Software;
    const void* vertexBytecode = nullptr;
    std::size_t vertexBytecodeSize = 0u;
    const void* pixelBytecode = nullptr;
    std::size_t pixelBytecodeSize = 0u;
    void* nativePipelineOrShader = nullptr;
    const char* entryPoint = "CustomBrushMain";
    std::uint32_t userParamBytes = 0u;
    std::uint32_t customTextureSlots = 0u;
};

enum class RenderPipelineKind : std::uint8_t {
    UberUi = 0,
    EffectPostProcess = 1,
    CustomBrush = 2,
};

enum class StencilBatchMode : std::uint8_t {
    None = 0,
    FillNonZero = 1,          // Triangle list: colorMask=0, winding INCR_WRAP/DECR_WRAP in bits [0..4] (gated by clipMask if != 0)
    FillEvenOdd = 2,          // Triangle list: colorMask=0, winding INVERT in bit 0 (gated by clipMask if != 0)
    CoverAndZeroWinding = 3,  // Cover quad: colorMask=1, draw where (stencil & 0x1F) != 0, zero bits [0..4]
    PromoteWindingToClip = 4, // Cover quad: colorMask=0, where (stencil & 0x1F) != 0 set clipBit & zero bits [0..4]
    ClearClipBit = 5,         // Cover quad: colorMask=0, zero stencilClipMask bits unconditionally
    TestClipOnly = 6,         // Normal quad: colorMask=1, draw where (stencil & clipMask) == clipMask, keep stencil
};

struct EffectUniformParams {
    UIEffectKind effectKind = UIEffectKind::None;
    std::uint8_t passMode = 0u;
    float texelSizeX = 0.0f;
    float texelSizeY = 0.0f;
    float paramX = 0.0f;
    float paramY = 1.0f;
    float uvMinX = 0.0f;
    float uvMinY = 0.0f;
    float uvMaxX = 1.0f;
    float uvMaxY = 1.0f;
    float shadowOffsetU = 0.0f;
    float shadowOffsetV = 0.0f;
    std::uint32_t packedColorRgba = 0xFFFFFFFFu;
    std::array<float, 4> maskMatRow0{1.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> maskMatRow1{0.0f, 1.0f, 0.0f, 0.0f};
    std::array<float, 4> maskSizeGrad{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> maskGradPts{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> maskStopOffsets{0.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> maskStopAlphas{1.0f, 1.0f, 1.0f, 1.0f};
    std::int32_t maskStopCount = 0;
};

struct RenderBatchCommand {
    RenderPipelineKind pipeline = RenderPipelineKind::UberUi;
    std::size_t vertexByteOffset = 0u;
    std::uint32_t vertexCount = 0u;
    std::uint32_t indexCount = 0u;
    std::size_t clipWFloatOffset = 0u;
    bool hasPerspective3D = false;
    bool isTriangleList = false;
    bool isIndexedDynamicMesh = false;
    std::size_t dynamicIndexOffset = 0u;
    StencilBatchMode stencilMode = StencilBatchMode::None;
    std::uint8_t stencilClipMask = 0u;

    TextureHandle uiAtlasTex{};
    TextureHandle imageTex{};
    TextureHandle auxTex{};
    CustomShaderHandle customShader{};

    BlendingMode blendMode = BlendingMode::Normal;
    bool scissorActive = false;
    RectU32 scissorRect{};

    float viewportWidth = 1.0f;
    float viewportHeight = 1.0f;
    float dpiScale = 1.0f;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;

    EffectUniformParams effectParams{};
    std::array<std::uint8_t, 128> customUserParams{};
    std::uint8_t customUserParamBytes = 0u;
};

class UIResourceStore;

class IRenderDevice {
public:
    virtual ~IRenderDevice() = default;

    [[nodiscard]] virtual BackendKind Kind() const noexcept = 0;
    [[nodiscard]] virtual const DeviceCaps& Caps() const noexcept = 0;

    // 1. Frame lifecycle & N-Frame transient upload ring mapping
    virtual void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) = 0;
    [[nodiscard]] virtual std::uint64_t BeginFrameGeneration() const noexcept { return 0u; }
    virtual void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) = 0;
    virtual void UnmapVertices() = 0;
    virtual float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) = 0;
    virtual void UnmapClipW() = 0;
    virtual std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        (void)indexCount;
        outIndexOffset = 0u;
        return nullptr;
    }
    virtual void UnmapDynamicIndices() {}
    virtual void EndFrame() = 0;

    // 2. Texture & Offscreen RenderTarget management
    virtual TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData = nullptr) = 0;
    virtual void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) = 0;
    virtual TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) = 0;
    virtual void DestroyTexture(TextureHandle tex) noexcept = 0;

    virtual RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) = 0;
    [[nodiscard]] virtual TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept = 0;
    virtual void DestroyRenderTarget(RenderTargetHandle rt) noexcept = 0;

    // 3. Custom pixel shader extension slot
    virtual CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) = 0;
    virtual void UnregisterCustomShader(CustomShaderHandle handle) noexcept = 0;

    // 4. Two-stage rendering (no mid-main-pass RenderTarget switches)
    virtual void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) = 0;
    virtual void EndOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt) = 0;
    virtual void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) = 0;

    virtual void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) = 0;

    // Optional state backup/restore for stateful APIs (GL / WebGL2 / D3D11)
    virtual void SetSaveAndRestoreState(bool enabled) noexcept { (void)enabled; }
    [[nodiscard]] virtual bool SaveAndRestoreState() const noexcept { return false; }
    virtual void SetResourceStore(const UIResourceStore* store) noexcept { (void)store; }
};

} // namespace aero
