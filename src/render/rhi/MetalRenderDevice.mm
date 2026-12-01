#if defined(__APPLE__)

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <dispatch/dispatch.h>

#include "aero/render/rhi/MetalRenderDevice.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/PagedRenderTree.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace aero {

namespace rhi::detail {

namespace {

inline constexpr std::uint32_t kFrameSlotCount = 3u;
inline constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex);
inline constexpr std::size_t kClipWStrideBytes = sizeof(float);

[[nodiscard]] constexpr std::uint64_t MakeHandleId(std::uint32_t indexPlusOne, std::uint32_t generation) noexcept {
    return (static_cast<std::uint64_t>(generation) << 32u) | static_cast<std::uint64_t>(indexPlusOne);
}

[[nodiscard]] constexpr std::uint32_t ExtractSlotIndex0(std::uint64_t handleId) noexcept {
    const std::uint32_t raw = static_cast<std::uint32_t>(handleId & 0xFFFFFFFFu);
    return (raw > 0u) ? (raw - 1u) : 0xFFFFFFFFu;
}

[[nodiscard]] constexpr std::uint32_t ExtractGeneration(std::uint64_t handleId) noexcept {
    return static_cast<std::uint32_t>(handleId >> 32u);
}

struct alignas(16) AeroGlobalsMtl {
    float viewportSize[2]{1.0f, 1.0f};
    float quadHalfExtent[2]{0.0f, 0.0f};
    std::uint32_t outputEncoding = 0u;
    float paperWhiteNits = 80.0f;
    float maxLuminanceNits = 1000.0f;
    std::uint32_t globalFlags = 4u; // bit 2: textureOriginTopLeft=1, bit 0: 0 (ndcYUp=true)
};
static_assert(sizeof(AeroGlobalsMtl) == 32u, "AeroGlobalsMtl must be 32 bytes.");

// Matches MSL EffectParamsUniforms where metal::float3 u_EffectPad1 aligns to 160 -> 176 bytes.
struct alignas(16) MetalEffectParamsCb {
    float texelSize[2]{0.0f, 0.0f};
    std::int32_t effectMode = 0;
    float effectPad0 = 0.0f;
    float effectParams[2]{0.0f, 1.0f};
    float shadowOffsetUv[2]{0.0f, 0.0f};
    float effectUvMin[2]{0.0f, 0.0f};
    float effectUvMax[2]{1.0f, 1.0f};
    float maskMatRow0[4]{1.0f, 0.0f, 0.0f, 0.0f};
    float maskMatRow1[4]{0.0f, 1.0f, 0.0f, 0.0f};
    float maskSizeGrad[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float maskGradPts[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float maskStopOffsets[4]{0.0f, 1.0f, 1.0f, 1.0f};
    float maskStopAlphas[4]{1.0f, 1.0f, 1.0f, 1.0f};
    std::int32_t maskStopCount = 0;
    std::uint32_t mslPad[3]{0u, 0u, 0u};
    float effectPad1[3]{0.0f, 0.0f, 0.0f};
    float tailPad = 0.0f;
};
static_assert(sizeof(MetalEffectParamsCb) == 176u, "MetalEffectParamsCb must be 176 bytes.");

enum class InternalBlendMode : std::uint8_t {
    Normal = 0,
    Additive = 1,
    Multiply = 2,
    Screen = 3,
    Opaque = 4,
};

[[nodiscard]] InternalBlendMode ToInternalBlendMode(BlendingMode mode) noexcept {
    switch (mode) {
        case BlendingMode::Multiply: return InternalBlendMode::Multiply;
        case BlendingMode::Screen:   return InternalBlendMode::Screen;
        case BlendingMode::Additive: return InternalBlendMode::Additive;
        case BlendingMode::Normal:
        default:                     return InternalBlendMode::Normal;
    }
}

[[nodiscard]] std::uint8_t FloatToUnorm8(float v) noexcept {
    if (!std::isfinite(v)) return 0u;
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

[[nodiscard]] MTLPixelFormat ToMtlPixelFormat(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:    return MTLPixelFormatRGBA8Unorm;
        case TextureFormat::RGBA8_SRGB:     return MTLPixelFormatRGBA8Unorm_sRGB;
        case TextureFormat::BGRA8_UNORM:    return MTLPixelFormatBGRA8Unorm;
        case TextureFormat::BGRA8_SRGB:     return MTLPixelFormatBGRA8Unorm_sRGB;
        case TextureFormat::R8_UNORM:       return MTLPixelFormatR8Unorm;
        case TextureFormat::RGBA16F:        return MTLPixelFormatRGBA16Float;
        case TextureFormat::RGB10A2_UNORM:  return MTLPixelFormatRGB10A2Unorm;
#if TARGET_OS_OSX
        case TextureFormat::BC1_UNORM:      return MTLPixelFormatBC1_RGBA;
        case TextureFormat::BC1_SRGB:       return MTLPixelFormatBC1_RGBA_sRGB;
        case TextureFormat::BC2_UNORM:      return MTLPixelFormatBC2_RGBA;
        case TextureFormat::BC2_SRGB:       return MTLPixelFormatBC2_RGBA_sRGB;
        case TextureFormat::BC3_UNORM:      return MTLPixelFormatBC3_RGBA;
        case TextureFormat::BC3_SRGB:       return MTLPixelFormatBC3_RGBA_sRGB;
        case TextureFormat::BC4_UNORM:      return MTLPixelFormatBC4_RUnorm;
        case TextureFormat::BC5_UNORM:      return MTLPixelFormatBC5_RGUnorm;
        case TextureFormat::BC6H_UF16:      return MTLPixelFormatBC6H_RGBUfloat;
        case TextureFormat::BC7_UNORM:      return MTLPixelFormatBC7_RGBAUnorm;
        case TextureFormat::BC7_SRGB:       return MTLPixelFormatBC7_RGBAUnorm_sRGB;
#endif
        case TextureFormat::ASTC_4x4_UNORM: return MTLPixelFormatASTC_4x4_LDR;
        case TextureFormat::ASTC_4x4_SRGB:  return MTLPixelFormatASTC_4x4_sRGB;
        case TextureFormat::ASTC_6x6_UNORM: return MTLPixelFormatASTC_6x6_LDR;
        case TextureFormat::ASTC_6x6_SRGB:  return MTLPixelFormatASTC_6x6_sRGB;
        case TextureFormat::ASTC_8x8_UNORM: return MTLPixelFormatASTC_8x8_LDR;
        case TextureFormat::ASTC_8x8_SRGB:  return MTLPixelFormatASTC_8x8_sRGB;
        default:                            return MTLPixelFormatInvalid;
    }
}

[[nodiscard]] TextureFormat FromMtlPixelFormat(MTLPixelFormat fmt) noexcept {
    switch (fmt) {
        case MTLPixelFormatRGBA8Unorm:      return TextureFormat::RGBA8_UNORM;
        case MTLPixelFormatRGBA8Unorm_sRGB: return TextureFormat::RGBA8_SRGB;
        case MTLPixelFormatBGRA8Unorm:      return TextureFormat::BGRA8_UNORM;
        case MTLPixelFormatBGRA8Unorm_sRGB: return TextureFormat::BGRA8_SRGB;
        case MTLPixelFormatR8Unorm:         return TextureFormat::R8_UNORM;
        case MTLPixelFormatRGBA16Float:     return TextureFormat::RGBA16F;
        case MTLPixelFormatRGB10A2Unorm:    return TextureFormat::RGB10A2_UNORM;
        default:                            return TextureFormat::Unknown;
    }
}

[[nodiscard]] MTLPixelFormat ToMtlViewFormat(TextureFormat fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return wantSrgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return wantSrgb ? MTLPixelFormatBGRA8Unorm_sRGB : MTLPixelFormatBGRA8Unorm;
#if TARGET_OS_OSX
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return wantSrgb ? MTLPixelFormatBC1_RGBA_sRGB : MTLPixelFormatBC1_RGBA;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return wantSrgb ? MTLPixelFormatBC2_RGBA_sRGB : MTLPixelFormatBC2_RGBA;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return wantSrgb ? MTLPixelFormatBC3_RGBA_sRGB : MTLPixelFormatBC3_RGBA;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return wantSrgb ? MTLPixelFormatBC7_RGBAUnorm_sRGB : MTLPixelFormatBC7_RGBAUnorm;
#endif
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
            return wantSrgb ? MTLPixelFormatASTC_4x4_sRGB : MTLPixelFormatASTC_4x4_LDR;
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
            return wantSrgb ? MTLPixelFormatASTC_6x6_sRGB : MTLPixelFormatASTC_6x6_LDR;
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return wantSrgb ? MTLPixelFormatASTC_8x8_sRGB : MTLPixelFormatASTC_8x8_LDR;
        default:
            return ToMtlPixelFormat(fmt);
    }
}

struct PsoKey {
    std::uint8_t pipeline = 0u;
    std::uint64_t customShaderId = 0u;
    MTLPixelFormat colorFormat = MTLPixelFormatBGRA8Unorm;
    std::uint8_t blendMode = 0u;
    bool hasPerspective3D = false;
    std::uint32_t sampleCount = 1u;
    bool hasStencilAttachment = false;
    bool disableColorWrite = false;

    bool operator==(const PsoKey& o) const noexcept {
        return pipeline == o.pipeline &&
               customShaderId == o.customShaderId &&
               colorFormat == o.colorFormat &&
               blendMode == o.blendMode &&
               hasPerspective3D == o.hasPerspective3D &&
               sampleCount == o.sampleCount &&
               hasStencilAttachment == o.hasStencilAttachment &&
               disableColorWrite == o.disableColorWrite;
    }
};

struct PsoKeyHash {
    std::size_t operator()(const PsoKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.pipeline);
        h = h * 1315423911u ^ std::hash<std::uint64_t>{}(k.customShaderId);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.colorFormat);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.blendMode);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.hasPerspective3D ? 1u : 0u);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.sampleCount);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.hasStencilAttachment ? 1u : 0u);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.disableColorWrite ? 2u : 0u);
        return h;
    }
};

struct SamplerKey {
    std::uint8_t minFilter = 1u;
    std::uint8_t magFilter = 1u;
    std::uint8_t addressU = 0u;
    std::uint8_t addressV = 0u;

    bool operator==(const SamplerKey& o) const noexcept {
        return minFilter == o.minFilter &&
               magFilter == o.magFilter &&
               addressU == o.addressU &&
               addressV == o.addressV;
    }
};

struct SamplerKeyHash {
    std::size_t operator()(const SamplerKey& k) const noexcept {
        return static_cast<std::size_t>(k.minFilter) |
               (static_cast<std::size_t>(k.magFilter) << 8u) |
               (static_cast<std::size_t>(k.addressU) << 16u) |
               (static_cast<std::size_t>(k.addressV) << 24u);
    }
};

} // namespace

class MetalRhiDeviceImpl {
public:
    MetalRhiDeviceImpl() = default;
    ~MetalRhiDeviceImpl() { Shutdown(); }

    bool Initialize(const MetalRenderDeviceConfig& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        config_ = config;
        saveAndRestoreState_ = config.saveAndRestoreState;
        diagnostics_.clear();

        if (config.externalDevice != nullptr) {
            device_ = (__bridge id<MTLDevice>)config.externalDevice;
            ownsDevice_ = false;
        } else {
            device_ = MTLCreateSystemDefaultDevice();
            ownsDevice_ = (device_ != nil);
        }
        if (!device_) {
            diagnostics_ = "MetalRenderDevice failed to acquire MTLDevice.";
            return false;
        }

        if (config.externalCommandQueue != nullptr) {
            commandQueue_ = (__bridge id<MTLCommandQueue>)config.externalCommandQueue;
            ownsQueue_ = false;
        } else {
            commandQueue_ = [device_ newCommandQueue];
            ownsQueue_ = (commandQueue_ != nil);
        }
        if (!commandQueue_) {
            diagnostics_ = "MetalRenderDevice failed to acquire MTLCommandQueue.";
            ShutdownLocked();
            return false;
        }

        frameSemaphore_ = dispatch_semaphore_create(kFrameSlotCount);

        const std::size_t initVertBytes = std::max<std::size_t>(64u * 1024u, config.initialQuadCapacity * 4u * kVertexStrideBytes);
        const std::size_t initClipWBytes = std::max<std::size_t>(16u * 1024u, config.initialQuadCapacity * 4u * kClipWStrideBytes);
        for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            RingSlotState& rs = slots_[i];
            rs.vertexBuffer = [device_ newBufferWithLength:initVertBytes options:MTLResourceStorageModeShared];
            rs.vertexCapacity = initVertBytes;
            rs.vertexMappedPtr = rs.vertexBuffer ? [rs.vertexBuffer contents] : nullptr;

            rs.clipWBuffer = [device_ newBufferWithLength:initClipWBytes options:MTLResourceStorageModeShared];
            rs.clipWCapacity = initClipWBytes;
            rs.clipWMappedPtr = rs.clipWBuffer ? [rs.clipWBuffer contents] : nullptr;
            if (!rs.vertexBuffer || !rs.clipWBuffer) {
                diagnostics_ = "MetalRenderDevice failed to allocate MTLStorageModeShared ring buffers.";
                ShutdownLocked();
                return false;
            }
        }

        const float one = 1.0f;
        defaultClipWBuffer_ = [device_ newBufferWithBytes:&one length:sizeof(float) options:MTLResourceStorageModeShared];
        if (!defaultClipWBuffer_) {
            ShutdownLocked();
            return false;
        }

        const std::size_t initQuads = std::max<std::size_t>(1024u, config.initialQuadCapacity);
        if (!EnsureQuadIndexCapacityLocked(initQuads)) {
            ShutdownLocked();
            return false;
        }

        defaultSampler_ = GetOrCreateSamplerLocked(SamplerDesc{});
        if (!defaultSampler_) {
            ShutdownLocked();
            return false;
        }

        if (!CompileBuiltinLibrariesLocked()) {
            ShutdownLocked();
            return false;
        }

        const std::uint32_t whitePx = 0xFFFFFFFFu;
        TextureDesc whiteDesc{};
        whiteDesc.width = 1u;
        whiteDesc.height = 1u;
        whiteDesc.mipLevels = 1u;
        whiteDesc.format = TextureFormat::RGBA8_UNORM;
        whiteDesc.debugName = "AeroMetalFallbackWhite";
        if (!CreateTextureInternalLocked(whiteDesc, &whitePx, fallbackWhiteTex_)) {
            ShutdownLocked();
            return false;
        }

        caps_ = DeviceCaps{};
        caps_.ndcYUp = true;
        caps_.ndcZZeroToOne = true;
        caps_.textureOriginTopLeft = true;
        caps_.supportsDynamicRendering = false;
        caps_.supportsBindless = false;
        caps_.supportsHdrScRgb = true;
        caps_.supportsHdrPq10 = true;
        caps_.supportsPersistentMap = true;
#if TARGET_OS_OSX
        caps_.supportsBc1To3 = true;
        caps_.supportsBc4To5 = true;
        caps_.supportsBc6To7 = true;
        if (@available(macOS 11.0, *)) {
            caps_.supportsAstc = [device_ supportsFamily:MTLGPUFamilyApple1];
        } else {
            caps_.supportsAstc = false;
        }
#else
        if (@available(iOS 16.4, *)) {
            caps_.supportsBc1To3 = [device_ supportsBCTextureCompression];
            caps_.supportsBc4To5 = caps_.supportsBc1To3;
            caps_.supportsBc6To7 = caps_.supportsBc1To3;
        }
        caps_.supportsAstc = true;
#endif
        caps_.supportsCustomShaders = true;
        caps_.supportsGpuVectorStencil = true;
        caps_.requiresGrayscaleSdfText = false;
        caps_.maxFramesInFlight = kFrameSlotCount;
        caps_.maxTextureSize = std::clamp(config.maxTextureSize, 1024u, 16384u);

        initialized_ = true;
        diagnostics_ = "MetalRenderDevice initialized.";
        return true;
    }

    void Shutdown() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();
    }

    [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept { return caps_; }

    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;

        if (frameSemaphore_) {
            dispatch_semaphore_wait(frameSemaphore_, DISPATCH_TIME_FOREVER);
        }

        currentFrameNumber_ = (frameNumber > currentFrameNumber_) ? frameNumber : (currentFrameNumber_ + 1u);
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        RingSlotState& slot = slots_[activeSlot_];
        slot.vertexCursor = 0u;
        slot.clipWCursorFloats = 0u;
        slot.dynIndexCursor = 0u;
        slot.retiredBuffers.clear();
        pendingPresentDrawable_ = nil;

        if (!activeCommandBuffer_) {
            activeCommandBuffer_ = [commandQueue_ commandBuffer];
        }
        beginFrameGeneration_.fetch_add(1u, std::memory_order_acq_rel);
    }

    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept {
        return beginFrameGeneration_.load(std::memory_order_acquire);
    }

    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outByteOffset = 0u;
        if (!initialized_ || byteCount == 0u) return nullptr;
        RingSlotState& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.vertexCursor + 15u) & ~std::size_t{15u};
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        if (alignedOff + alignedBytes > slot.vertexCapacity) {
            const std::size_t newCap = std::max(alignedOff + alignedBytes, slot.vertexCapacity * 2u);
            id<MTLBuffer> newBuf = [device_ newBufferWithLength:newCap options:MTLResourceStorageModeShared];
            if (!newBuf) return nullptr;
            if (slot.vertexMappedPtr && slot.vertexCursor > 0u) {
                std::memcpy([newBuf contents], slot.vertexMappedPtr, slot.vertexCursor);
            }
            if (slot.vertexBuffer) slot.retiredBuffers.push_back(slot.vertexBuffer);
            slot.vertexBuffer = newBuf;
            slot.vertexCapacity = newCap;
            slot.vertexMappedPtr = [newBuf contents];
        }
        slot.vertexCursor = alignedOff + alignedBytes;
        outByteOffset = alignedOff;
        return static_cast<std::uint8_t*>(slot.vertexMappedPtr) + alignedOff;
    }

    void UnmapVertices() {}

    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outFloatOffset = 0u;
        if (!initialized_ || floatCount == 0u) return nullptr;
        RingSlotState& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.clipWCursorFloats + 3u) & ~std::size_t{3u};
        const std::size_t alignedCount = (floatCount + 3u) & ~std::size_t{3u};
        const std::size_t neededBytes = (alignedOff + alignedCount) * kClipWStrideBytes;
        if (neededBytes > slot.clipWCapacity) {
            const std::size_t newCap = std::max(neededBytes, slot.clipWCapacity * 2u);
            id<MTLBuffer> newBuf = [device_ newBufferWithLength:newCap options:MTLResourceStorageModeShared];
            if (!newBuf) return nullptr;
            if (slot.clipWMappedPtr && slot.clipWCursorFloats > 0u) {
                std::memcpy([newBuf contents], slot.clipWMappedPtr, slot.clipWCursorFloats * kClipWStrideBytes);
            }
            if (slot.clipWBuffer) slot.retiredBuffers.push_back(slot.clipWBuffer);
            slot.clipWBuffer = newBuf;
            slot.clipWCapacity = newCap;
            slot.clipWMappedPtr = [newBuf contents];
        }
        slot.clipWCursorFloats = alignedOff + alignedCount;
        outFloatOffset = alignedOff;
        return static_cast<float*>(slot.clipWMappedPtr) + alignedOff;
    }

    void UnmapClipW() {}

    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outIndexOffset = 0u;
        if (!initialized_ || indexCount == 0u) return nullptr;
        RingSlotState& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.dynIndexCursor + 3u) & ~std::size_t{3u};
        const std::size_t alignedCount = (indexCount + 3u) & ~std::size_t{3u};
        const std::size_t neededBytes = (alignedOff + alignedCount) * sizeof(std::uint16_t);
        if (neededBytes > slot.dynIndexCapacity) {
            const std::size_t newCap = std::max(neededBytes, std::max<std::size_t>(16u * 1024u, slot.dynIndexCapacity * 2u));
            id<MTLBuffer> newBuf = [device_ newBufferWithLength:newCap options:MTLResourceStorageModeShared];
            if (!newBuf) return nullptr;
            if (slot.dynIndexMappedPtr && slot.dynIndexCursor > 0u) {
                std::memcpy([newBuf contents], slot.dynIndexMappedPtr, slot.dynIndexCursor * sizeof(std::uint16_t));
            }
            if (slot.dynIndexBuffer) slot.retiredBuffers.push_back(slot.dynIndexBuffer);
            slot.dynIndexBuffer = newBuf;
            slot.dynIndexCapacity = newCap;
            slot.dynIndexMappedPtr = [newBuf contents];
        }
        slot.dynIndexCursor = alignedOff + alignedCount;
        outIndexOffset = alignedOff;
        return static_cast<std::uint16_t*>(slot.dynIndexMappedPtr) + alignedOff;
    }

    void UnmapDynamicIndices() {}

    void EndFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        if (activeEncoder_) {
            [activeEncoder_ endEncoding];
            activeEncoder_ = nil;
        }
        activeRtStack_.clear();
        if (activeCommandBuffer_) {
            if (pendingPresentDrawable_) {
                [activeCommandBuffer_ presentDrawable:pendingPresentDrawable_];
                pendingPresentDrawable_ = nil;
            }
            dispatch_semaphore_t sem = frameSemaphore_;
            [activeCommandBuffer_ addCompletedHandler:^(id<MTLCommandBuffer>) {
                if (sem) dispatch_semaphore_signal(sem);
            }];
            [activeCommandBuffer_ commit];
            activeCommandBuffer_ = nil;
        } else if (frameSemaphore_) {
            pendingPresentDrawable_ = nil;
            dispatch_semaphore_signal(frameSemaphore_);
        }
    }

    TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData) {
        std::lock_guard<std::mutex> lock(mutex_);
        TextureHandle out{};
        (void)CreateTextureInternalLocked(desc, initialData, out);
        return out;
    }

    void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !data || region.width == 0u || region.height == 0u) return;
        TextureSlot* slot = FindTextureMutableLocked(tex);
        if (!slot || !slot->texture || slot->isExternal || slot->isRenderTarget) return;
        if (region.x >= slot->desc.width || region.y >= slot->desc.height) return;
        const std::uint32_t copyW = std::min(region.width, slot->desc.width - region.x);
        const std::uint32_t copyH = std::min(region.height, slot->desc.height - region.y);
        if (copyW == 0u || copyH == 0u) return;

        const TextureFormat fmt = slot->desc.format;
        const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(fmt);
        const std::uint32_t blockExt = TextureFormatBlockExtent(fmt);
        if (unitBytes == 0u || blockExt == 0u) return;
        if (IsCompressedTextureFormat(fmt) && ((region.x % blockExt) != 0u || (region.y % blockExt) != 0u)) return;

        const std::uint32_t bx = 1u + (copyW - 1u) / blockExt;
        const std::uint32_t effectivePitch = (rowPitch > 0u) ? rowPitch : (bx * unitBytes);
        MTLRegion mtlReg = MTLRegionMake2D(region.x, region.y, copyW, copyH);
        [slot->texture replaceRegion:mtlReg mipmapLevel:0 withBytes:data bytesPerRow:effectivePitch];
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !externalTex.IsValid()) return TextureHandle::Invalid();
        if (externalTex.backend != BackendKind::Metal &&
            externalTex.backend != BackendKind::CustomEngine) {
            return TextureHandle::Invalid();
        }
        id<MTLTexture> tex = (__bridge id<MTLTexture>)reinterpret_cast<void*>(externalTex.primary);
        if (!tex) return TextureHandle::Invalid();

        const std::uint32_t idx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[idx0];
        slot.alive = true;
        slot.isExternal = true;
        slot.isRenderTarget = false;
        slot.texture = tex;
        slot.viewUnorm = tex;
        slot.viewSrgb = externalTex.isSrgb ? tex : nil;
        slot.pixelFormat = [tex pixelFormat];
        slot.desc = TextureDesc{};
        slot.desc.width = (externalTex.width > 0u) ? externalTex.width : static_cast<std::uint32_t>([tex width]);
        slot.desc.height = (externalTex.height > 0u) ? externalTex.height : static_cast<std::uint32_t>([tex height]);
        slot.desc.mipLevels = std::max<std::uint16_t>(1u, static_cast<std::uint16_t>([tex mipmapLevelCount]));
        slot.desc.format = (externalTex.format != TextureFormat::Unknown) ? externalTex.format : FromMtlPixelFormat(slot.pixelFormat);
        slot.desc.isSrgb = externalTex.isSrgb || IsSrgbTextureFormat(slot.desc.format);
        return TextureHandle{MakeHandleId(idx0 + 1u, slot.generation)};
    }

    void DestroyTexture(TextureHandle tex) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        DestroyTextureLocked(tex);
    }

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return RenderTargetHandle::Invalid();
        }

        if (desc.isExternalBackbuffer) {
            id<MTLTexture> extTex = (__bridge id<MTLTexture>)desc.nativeTargetView;
            if (!extTex) return RenderTargetHandle::Invalid();
            const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
            RenderTargetSlot& rt = renderTargets_[rtIdx0];
            rt.alive = true;
            rt.isExternalBackbuffer = true;
            rt.desc = desc;
            rt.pixelFormat = [extTex pixelFormat];
            rt.sampleCount = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>([extTex sampleCount]));
            rt.extTexture = extTex;
            rt.colorTexture = TextureHandle::Invalid();
            return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
        }

        const MTLPixelFormat mtlFmt = ToMtlPixelFormat(desc.format);
        if (mtlFmt == MTLPixelFormatInvalid || IsCompressedTextureFormat(desc.format)) {
            return RenderTargetHandle::Invalid();
        }
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtlFmt width:desc.width height:desc.height mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
#if TARGET_OS_OSX
        td.storageMode = MTLStorageModeManaged;
#else
        td.storageMode = MTLStorageModeShared;
#endif
        td.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        id<MTLTexture> tex = [device_ newTextureWithDescriptor:td];
        if (!tex) return RenderTargetHandle::Invalid();

        const std::uint32_t texIdx0 = AllocateTextureSlotLocked();
        TextureSlot& tSlot = textures_[texIdx0];
        tSlot.alive = true;
        tSlot.isExternal = false;
        tSlot.isRenderTarget = true;
        tSlot.texture = tex;
        tSlot.viewUnorm = tex;
        tSlot.viewSrgb = nil;
        tSlot.pixelFormat = mtlFmt;
        tSlot.desc = TextureDesc{};
        tSlot.desc.width = desc.width;
        tSlot.desc.height = desc.height;
        tSlot.desc.mipLevels = 1u;
        tSlot.desc.format = desc.format;
        tSlot.desc.isDynamic = true;
        tSlot.desc.isSrgb = IsSrgbTextureFormat(desc.format);
        const TextureHandle texHandle{MakeHandleId(texIdx0 + 1u, tSlot.generation)};

        id<MTLTexture> stencilTex = nil;
        if (desc.needStencil) {
            MTLTextureDescriptor* sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatStencil8
                                                                                          width:desc.width
                                                                                         height:desc.height
                                                                                      mipmapped:NO];
            sd.usage = MTLTextureUsageRenderTarget;
            sd.storageMode = MTLStorageModePrivate;
            sd.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
            stencilTex = [device_ newTextureWithDescriptor:sd];
        }

        const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
        RenderTargetSlot& rt = renderTargets_[rtIdx0];
        rt.alive = true;
        rt.isExternalBackbuffer = false;
        rt.desc = desc;
        rt.pixelFormat = mtlFmt;
        rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        rt.extTexture = nil;
        rt.stencilTexture = stencilTex;
        rt.colorTexture = texHandle;
        return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
    }

    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* s = FindRenderTargetLocked(rt);
        return s ? s->colorTexture : TextureHandle::Invalid();
    }

    void DestroyRenderTarget(RenderTargetHandle rt) noexcept {
        TextureHandle texToDestroy = TextureHandle::Invalid();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::uint32_t idx0 = ExtractSlotIndex0(rt.id);
            if (idx0 >= renderTargets_.size()) return;
            RenderTargetSlot& slot = renderTargets_[idx0];
            if (!slot.alive || slot.generation != ExtractGeneration(rt.id)) return;
            slot.extTexture = nil;
            slot.stencilTexture = nil;
            texToDestroy = slot.colorTexture;
            slot.colorTexture = TextureHandle::Invalid();
            slot.alive = false;
            slot.isExternalBackbuffer = false;
            slot.generation += 1u;
        }
        if (texToDestroy.IsValid()) {
            DestroyTexture(texToDestroy);
        }
    }

    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return CustomShaderHandle::Invalid();
        std::string err;
        if (!ValidateCustomShaderPackage(pkg, &err)) {
            diagnostics_ = err;
            return CustomShaderHandle::Invalid();
        }
        if (pkg.backend != BackendKind::Metal &&
            !(pkg.backend == BackendKind::CustomEngine && pkg.nativePipelineOrShader != nullptr)) {
            diagnostics_ = "MetalRenderDevice only accepts BackendKind::Metal MSL shaders.";
            return CustomShaderHandle::Invalid();
        }

        std::uint32_t slotIdx0 = static_cast<std::uint32_t>(customShaders_.size());
        for (std::uint32_t i = 0u; i < customShaders_.size(); ++i) {
            if (!customShaders_[i].alive) {
                slotIdx0 = i;
                break;
            }
        }
        if (slotIdx0 == customShaders_.size()) {
            customShaders_.emplace_back();
        }
        CustomShaderSlot& slot = customShaders_[slotIdx0];
        slot.alive = true;
        slot.shaderKey = pkg.shaderKey;
        slot.nativePso = nil;
        slot.vsFunc = nil;
        slot.psFunc = nil;
        slot.userParamBytes = std::min<std::uint32_t>(pkg.userParamBytes, kMaxCustomShaderUserParamBytes);
        slot.customTextureSlots = std::min<std::uint32_t>(pkg.customTextureSlots, kMaxCustomShaderTextureSlots);

        if (pkg.nativePipelineOrShader != nullptr && pkg.pixelBytecode == nullptr) {
            slot.nativePso = (__bridge id<MTLRenderPipelineState>)pkg.nativePipelineOrShader;
            return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
        }

        CustomShaderPackage resolved = pkg;
        std::string entryStorage;
        if (pkg.vertexBytecode == nullptr && pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize >= 4u) {
            std::uint32_t magic = 0u;
            std::memcpy(&magic, pkg.pixelBytecode, sizeof(magic));
            if (magic == kAshaderMagic) {
                if (!ParseAshaderPackage(pkg.pixelBytecode, pkg.pixelBytecodeSize, BackendKind::Metal, resolved, &entryStorage, &err)) {
                    slot.alive = false;
                    diagnostics_ = err;
                    return CustomShaderHandle::Invalid();
                }
                slot.userParamBytes = std::min<std::uint32_t>(resolved.userParamBytes, kMaxCustomShaderUserParamBytes);
                slot.customTextureSlots = std::min<std::uint32_t>(resolved.customTextureSlots, kMaxCustomShaderTextureSlots);
            }
        }

        if (!resolved.pixelBytecode || resolved.pixelBytecodeSize == 0u) {
            slot.alive = false;
            return CustomShaderHandle::Invalid();
        }
        const std::string psSrc(static_cast<const char*>(resolved.pixelBytecode), resolved.pixelBytecodeSize);
        NSError* nsErr = nil;
        id<MTLLibrary> psLib = [device_ newLibraryWithSource:[NSString stringWithUTF8String:psSrc.c_str()] options:nil error:&nsErr];
        const char* epName = !entryStorage.empty() ? entryStorage.c_str() : ((resolved.entryPoint && resolved.entryPoint[0] != '\0') ? resolved.entryPoint : "CustomBrushMain");
        if (psLib) {
            slot.psFunc = [psLib newFunctionWithName:[NSString stringWithUTF8String:epName]];
        }
        if (resolved.vertexBytecode && resolved.vertexBytecodeSize > 0u) {
            const std::string vsSrc(static_cast<const char*>(resolved.vertexBytecode), resolved.vertexBytecodeSize);
            id<MTLLibrary> vsLib = [device_ newLibraryWithSource:[NSString stringWithUTF8String:vsSrc.c_str()] options:nil error:&nsErr];
            if (vsLib) slot.vsFunc = [vsLib newFunctionWithName:@"VSMain"];
        } else {
            slot.vsFunc = builtinVsFuncs_[2];
        }
        if (!slot.vsFunc || !slot.psFunc) {
            slot.vsFunc = nil;
            slot.psFunc = nil;
            slot.alive = false;
            return CustomShaderHandle::Invalid();
        }
        return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void UnregisterCustomShader(CustomShaderHandle handle) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::uint32_t idx0 = ExtractSlotIndex0(handle.id);
        if (idx0 >= customShaders_.size()) return;
        CustomShaderSlot& slot = customShaders_[idx0];
        if (!slot.alive || slot.generation != ExtractGeneration(handle.id)) return;
        for (auto it = psoCache_.begin(); it != psoCache_.end();) {
            if (it->first.customShaderId == handle.id) it = psoCache_.erase(it);
            else ++it;
        }
        slot.nativePso = nil;
        slot.vsFunc = nil;
        slot.psFunc = nil;
        slot.alive = false;
        slot.generation += 1u;
    }

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        if (ctx.backend == BackendKind::Metal && ctx.commandList != nullptr && ctx.extraContext == nullptr) {
            // Host provided an active MTLRenderCommandEncoder directly; cannot create nested encoders
            return;
        }
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!rtSlot) return;
        id<MTLTexture> targetTex = ResolveRenderTargetTextureLocked(*rtSlot);
        if (!targetTex) return;

        id<MTLCommandBuffer> cb = ResolveCommandBufferLocked(ctx);
        if (!cb) return;
        if (activeEncoder_) {
            [activeEncoder_ endEncoding];
            activeEncoder_ = nil;
        }

        MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.colorAttachments[0].texture = targetTex;
        rpd.colorAttachments[0].loadAction = clear.clearColor ? MTLLoadActionClear : MTLLoadActionLoad;
        rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
        rpd.colorAttachments[0].clearColor = MTLClearColorMake(clear.color.r, clear.color.g, clear.color.b, clear.color.a);
        if (rtSlot->stencilTexture) {
            rpd.stencilAttachment.texture = rtSlot->stencilTexture;
            rpd.stencilAttachment.loadAction = clear.clearStencil ? MTLLoadActionClear : MTLLoadActionLoad;
            rpd.stencilAttachment.storeAction = MTLStoreActionStore;
            rpd.stencilAttachment.clearStencil = 0u;
        }

        activeEncoder_ = [cb renderCommandEncoderWithDescriptor:rpd];
        activeRtStack_.push_back(rt);
    }

    void EndOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        if (ctx.backend == BackendKind::Metal && ctx.commandList != nullptr && ctx.extraContext == nullptr) {
            return;
        }
        if (activeEncoder_) {
            [activeEncoder_ endEncoding];
            activeEncoder_ = nil;
        }
        for (auto it = activeRtStack_.rbegin(); it != activeRtStack_.rend(); ++it) {
            if (*it == rt) {
                activeRtStack_.erase(std::next(it).base());
                break;
            }
        }
        if (!activeRtStack_.empty()) {
            id<MTLCommandBuffer> cb = ResolveCommandBufferLocked(ctx);
            const RenderTargetSlot* top = FindRenderTargetLocked(activeRtStack_.back());
            id<MTLTexture> targetTex = top ? ResolveRenderTargetTextureLocked(*top) : nil;
            if (cb && targetTex) {
                MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = targetTex;
                rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                if (top->stencilTexture) {
                    rpd.stencilAttachment.texture = top->stencilTexture;
                    rpd.stencilAttachment.loadAction = MTLLoadActionLoad;
                    rpd.stencilAttachment.storeAction = MTLStoreActionStore;
                }
                activeEncoder_ = [cb renderCommandEncoderWithDescriptor:rpd];
            }
        }
    }

    void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || srcRect.width == 0u || srcRect.height == 0u) return;
        const TextureSlot* srcSlot = FindTextureLocked(srcSceneOrRt);
        const RenderTargetSlot* dstSlot = FindRenderTargetLocked(dstRt);
        if (!srcSlot || !srcSlot->texture || !dstSlot) return;
        id<MTLTexture> dstTex = ResolveRenderTargetTextureLocked(*dstSlot);
        if (!dstTex || dstTex == srcSlot->texture) return;

        const std::uint32_t sx0 = std::min(srcRect.x, srcSlot->desc.width);
        const std::uint32_t sy0 = std::min(srcRect.y, srcSlot->desc.height);
        const std::uint32_t sx1 = std::min(srcRect.x + srcRect.width, srcSlot->desc.width);
        const std::uint32_t sy1 = std::min(srcRect.y + srcRect.height, srcSlot->desc.height);
        const std::uint32_t copyW = std::min(sx1 > sx0 ? (sx1 - sx0) : 0u, dstSlot->desc.width);
        const std::uint32_t copyH = std::min(sy1 > sy0 ? (sy1 - sy0) : 0u, dstSlot->desc.height);
        if (copyW == 0u || copyH == 0u) return;

        id<MTLCommandBuffer> cb = ResolveCommandBufferLocked(ctx);
        if (!cb) return;
        const bool wasEncoderOpen = (activeEncoder_ != nil);
        if (activeEncoder_) {
            [activeEncoder_ endEncoding];
            activeEncoder_ = nil;
        }

        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        if (blit) {
            [blit copyFromTexture:srcSlot->texture
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(sx0, sy0, 0)
                       sourceSize:MTLSizeMake(copyW, copyH, 1)
                        toTexture:dstTex
                 destinationSlice:0
                 destinationLevel:0
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
        }

        if (wasEncoderOpen && !activeRtStack_.empty()) {
            const RenderTargetSlot* top = FindRenderTargetLocked(activeRtStack_.back());
            id<MTLTexture> targetTex = top ? ResolveRenderTargetTextureLocked(*top) : nil;
            if (targetTex) {
                MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = targetTex;
                rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                if (top->stencilTexture) {
                    rpd.stencilAttachment.texture = top->stencilTexture;
                    rpd.stencilAttachment.loadAction = MTLLoadActionLoad;
                    rpd.stencilAttachment.storeAction = MTLStoreActionStore;
                }
                activeEncoder_ = [cb renderCommandEncoderWithDescriptor:rpd];
            }
        }
    }

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) return;

        id<MTLRenderCommandEncoder> enc = activeEncoder_;
        if (!enc && ctx.backend == BackendKind::Metal && ctx.commandList != nullptr) {
            enc = (__bridge id<MTLRenderCommandEncoder>)ctx.commandList;
        }
        if (!enc) return;

        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = std::max<std::size_t>(
                (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u,
                (static_cast<std::size_t>(cmd.vertexCount) + 3u) / 4u);
            if (!EnsureQuadIndexCapacityLocked(requiredQuads)) return;
        }

        MTLPixelFormat colorFmt = static_cast<MTLPixelFormat>(config_.defaultBackbufferMtlPixelFormat);
        std::uint32_t sampleCount = 1u;
        bool hasStencilAttachment = false;
        if (!activeRtStack_.empty()) {
            if (const RenderTargetSlot* rt = FindRenderTargetLocked(activeRtStack_.back())) {
                colorFmt = rt->pixelFormat;
                sampleCount = rt->sampleCount;
                hasStencilAttachment = (rt->stencilTexture != nil);
            }
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrScRgb) {
            colorFmt = MTLPixelFormatRGBA16Float;
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrPq10) {
            colorFmt = MTLPixelFormatRGB10A2Unorm;
        }

        const bool disableColorWrite =
            cmd.stencilMode == StencilBatchMode::FillNonZero ||
            cmd.stencilMode == StencilBatchMode::FillEvenOdd ||
            cmd.stencilMode == StencilBatchMode::PromoteWindingToClip ||
            cmd.stencilMode == StencilBatchMode::ClearClipBit;

        PsoKey pk{};
        pk.pipeline = static_cast<std::uint8_t>(cmd.pipeline);
        pk.customShaderId = (cmd.pipeline == RenderPipelineKind::CustomBrush) ? cmd.customShader.id : 0u;
        pk.colorFormat = colorFmt;
        pk.blendMode = static_cast<std::uint8_t>(ToInternalBlendMode(cmd.blendMode));
        pk.hasPerspective3D = cmd.hasPerspective3D;
        pk.sampleCount = sampleCount;
        pk.hasStencilAttachment = hasStencilAttachment || (cmd.stencilMode != StencilBatchMode::None);
        pk.disableColorWrite = disableColorWrite;
        id<MTLRenderPipelineState> pso = GetOrCreatePsoLocked(pk);
        if (!pso) return;

        RingSlotState& slot = slots_[activeSlot_];
        if (!slot.vertexBuffer || cmd.vertexByteOffset + cmd.vertexCount * kVertexStrideBytes > slot.vertexCapacity) {
            return;
        }

        const std::uint32_t vpW = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportWidth)));
        const std::uint32_t vpH = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportHeight)));
        const float dpiScale = std::clamp(
            (std::isfinite(cmd.dpiScale) && cmd.dpiScale > 0.0f) ? cmd.dpiScale : 1.0f,
            0.25f,
            8.0f);
        const float logicalVpW = std::max(1.0f, cmd.viewportWidth / dpiScale);
        const float logicalVpH = std::max(1.0f, cmd.viewportHeight / dpiScale);

        AeroGlobalsMtl globals{};
        globals.viewportSize[0] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess) ? static_cast<float>(vpW) : logicalVpW;
        globals.viewportSize[1] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess) ? static_cast<float>(vpH) : logicalVpH;
        globals.outputEncoding = static_cast<std::uint32_t>(cmd.outputEncoding);
        globals.paperWhiteNits = cmd.paperWhiteNits;
        globals.maxLuminanceNits = 1000.0f;
        globals.globalFlags = 4u;

        [enc setRenderPipelineState:pso];
        [enc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(vpW), static_cast<double>(vpH), 0.0, 1.0}];
        if (cmd.scissorActive) {
            const std::uint32_t sx = std::min(cmd.scissorRect.x, vpW);
            const std::uint32_t sy = std::min(cmd.scissorRect.y, vpH);
            const std::uint32_t sw = std::min(cmd.scissorRect.width, vpW - sx);
            const std::uint32_t sh = std::min(cmd.scissorRect.height, vpH - sy);
            [enc setScissorRect:MTLScissorRect{sx, sy, sw, sh}];
        } else {
            [enc setScissorRect:MTLScissorRect{0u, 0u, vpW, vpH}];
        }

        // Metal vertex streams MUST bind at buffer(2) and buffer(3) because _cb0/_cb1 occupy buffer(0)/buffer(1)
        [enc setVertexBuffer:slot.vertexBuffer offset:cmd.vertexByteOffset atIndex:2];
        if (cmd.hasPerspective3D) {
            [enc setVertexBuffer:slot.clipWBuffer offset:(cmd.clipWFloatOffset * kClipWStrideBytes) atIndex:3];
        } else {
            [enc setVertexBuffer:defaultClipWBuffer_ offset:0 atIndex:3];
        }

        [enc setVertexBytes:&globals length:sizeof(globals) atIndex:0];
        [enc setFragmentBytes:&globals length:sizeof(globals) atIndex:0];

        const TextureSlot* t0Slot = nullptr;
        const TextureSlot* t1Slot = nullptr;
        bool t1PreferSrgb = false;
        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            t0Slot = ResolveTextureOrFallbackLocked(cmd.uiAtlasTex);
            t1Slot = ResolveTextureOrFallbackLocked(cmd.imageTex);
            t1PreferSrgb = RequiresSrgbImageView(cmd.outputEncoding);
        } else if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            const EffectUniformParams& srcEp = cmd.effectParams;
            MetalEffectParamsCb ep{};
            ep.texelSize[0] = srcEp.texelSizeX;
            ep.texelSize[1] = srcEp.texelSizeY;
            ep.effectMode = static_cast<std::int32_t>(srcEp.passMode);
            ep.effectParams[0] = srcEp.paramX;
            ep.effectParams[1] = srcEp.paramY;
            ep.shadowOffsetUv[0] = srcEp.shadowOffsetU;
            ep.shadowOffsetUv[1] = srcEp.shadowOffsetV;
            ep.effectUvMin[0] = srcEp.uvMinX;
            ep.effectUvMin[1] = srcEp.uvMinY;
            ep.effectUvMax[0] = srcEp.uvMaxX;
            ep.effectUvMax[1] = srcEp.uvMaxY;
            for (std::size_t i = 0u; i < 4u; ++i) {
                ep.maskMatRow0[i] = srcEp.maskMatRow0[i];
                ep.maskMatRow1[i] = srcEp.maskMatRow1[i];
                ep.maskSizeGrad[i] = srcEp.maskSizeGrad[i];
                ep.maskGradPts[i] = srcEp.maskGradPts[i];
                ep.maskStopOffsets[i] = srcEp.maskStopOffsets[i];
                ep.maskStopAlphas[i] = srcEp.maskStopAlphas[i];
            }
            ep.maskStopCount = srcEp.maskStopCount;
            [enc setFragmentBytes:&ep length:sizeof(ep) atIndex:1];
            t0Slot = ResolveTextureOrFallbackLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackLocked(cmd.auxTex);
        } else {
            std::array<std::uint8_t, kMaxCustomShaderUserParamBytes> userBuf{};
            const std::size_t copyBytes = std::min<std::size_t>(cmd.customUserParamBytes, kMaxCustomShaderUserParamBytes);
            if (copyBytes > 0u) {
                std::memcpy(userBuf.data(), cmd.customUserParams.data(), copyBytes);
            }
            [enc setFragmentBytes:userBuf.data() length:userBuf.size() atIndex:1];
            t0Slot = ResolveTextureOrFallbackLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackLocked(cmd.auxTex);
        }
        if (!t0Slot || !t1Slot) return;

        id<MTLTexture> t0 = t0Slot->viewUnorm ? t0Slot->viewUnorm : t0Slot->texture;
        id<MTLTexture> t1 = (t1PreferSrgb && t1Slot->viewSrgb) ? t1Slot->viewSrgb : (t1Slot->viewUnorm ? t1Slot->viewUnorm : t1Slot->texture);
        id<MTLSamplerState> s0 = GetOrCreateSamplerLocked(t0Slot->desc.sampler);
        id<MTLSamplerState> s1 = GetOrCreateSamplerLocked(t1Slot->desc.sampler);
        [enc setFragmentTexture:t0 atIndex:0];
        [enc setFragmentTexture:t1 atIndex:1];
        [enc setFragmentSamplerState:(s0 ? s0 : defaultSampler_) atIndex:0];
        [enc setFragmentSamplerState:(s1 ? s1 : defaultSampler_) atIndex:1];

        if (pk.hasStencilAttachment) {
            id<MTLDepthStencilState> dss = GetOrCreateDepthStencilStateLocked(cmd.stencilMode, cmd.stencilClipMask & 0xE0u);
            if (dss) {
                [enc setDepthStencilState:dss];
            }
            if (cmd.stencilMode != StencilBatchMode::None) {
                const std::uint32_t refVal = (cmd.stencilMode == StencilBatchMode::CoverAndZeroWinding ||
                                              cmd.stencilMode == StencilBatchMode::ClearClipBit)
                    ? 0u
                    : static_cast<std::uint32_t>(cmd.stencilClipMask & 0xE0u);
                [enc setStencilReferenceValue:refVal];
            }
        }

        if (cmd.isTriangleList) {
            [enc drawPrimitives:MTLPrimitiveTypeTriangle
                    vertexStart:0
                    vertexCount:cmd.vertexCount];
        } else if (cmd.isIndexedDynamicMesh) {
            if (slot.dynIndexBuffer &&
                (cmd.dynamicIndexOffset + cmd.indexCount) * sizeof(std::uint16_t) <= slot.dynIndexCapacity) {
                [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                indexCount:cmd.indexCount
                                 indexType:MTLIndexTypeUInt16
                               indexBuffer:slot.dynIndexBuffer
                         indexBufferOffset:(cmd.dynamicIndexOffset * sizeof(std::uint16_t))];
            }
        } else {
            [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:cmd.indexCount
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:quadIndexBuffer_
                     indexBufferOffset:0];
        }
        drawBatchCount_ += 1u;
    }

    void SetSaveAndRestoreState(bool enabled) noexcept { saveAndRestoreState_ = enabled; }
    [[nodiscard]] bool SaveAndRestoreState() const noexcept { return saveAndRestoreState_; }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return false;
        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot) return false;
        id<MTLTexture> tex = ResolveRenderTargetTextureLocked(*rtSlot);
        if (!tex) return false;

        const std::uint32_t rw = (width > 0u) ? std::min(width, rtSlot->desc.width) : rtSlot->desc.width;
        const std::uint32_t rh = (height > 0u) ? std::min(height, rtSlot->desc.height) : rtSlot->desc.height;
        if (rw == 0u || rh == 0u) return false;

        id<MTLCommandBuffer> syncCb = [commandQueue_ commandBuffer];
        if (syncCb) {
            id<MTLBlitCommandEncoder> blit = [syncCb blitCommandEncoder];
            if (blit) {
#if TARGET_OS_OSX
                if ([tex storageMode] == MTLStorageModeManaged) {
                    [blit synchronizeResource:tex];
                }
#endif
                [blit endEncoding];
            }
            [syncCb commit];
            [syncCb waitUntilCompleted];
        }

        const MTLPixelFormat fmt = [tex pixelFormat];
        std::size_t bpp = 4u;
        if (fmt == MTLPixelFormatRGBA16Float) bpp = 8u;
        else if (fmt == MTLPixelFormatR8Unorm) bpp = 1u;

        const std::size_t bytesPerRow = static_cast<std::size_t>(rw) * bpp;
        std::vector<std::uint8_t> raw(bytesPerRow * rh);
        [tex getBytes:raw.data() bytesPerRow:bytesPerRow fromRegion:MTLRegionMake2D(0, 0, rw, rh) mipmapLevel:0];

        outRgba8.resize(static_cast<std::size_t>(rw) * rh * 4u);
        for (std::uint32_t y = 0u; y < rh; ++y) {
            const std::uint8_t* srcRow = raw.data() + static_cast<std::size_t>(y) * bytesPerRow;
            std::uint8_t* dstRow = outRgba8.data() + static_cast<std::size_t>(y) * rw * 4u;
            if (fmt == MTLPixelFormatBGRA8Unorm || fmt == MTLPixelFormatBGRA8Unorm_sRGB) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = srcRow[x * 4u + 2u];
                    dstRow[x * 4u + 1u] = srcRow[x * 4u + 1u];
                    dstRow[x * 4u + 2u] = srcRow[x * 4u + 0u];
                    dstRow[x * 4u + 3u] = srcRow[x * 4u + 3u];
                }
            } else if (fmt == MTLPixelFormatRGBA16Float) {
                const auto* hrow = reinterpret_cast<const std::uint16_t*>(srcRow);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 0u]));
                    dstRow[x * 4u + 1u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 1u]));
                    dstRow[x * 4u + 2u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 2u]));
                    dstRow[x * 4u + 3u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 3u]));
                }
            } else if (fmt == MTLPixelFormatRGB10A2Unorm) {
                const auto* urow = reinterpret_cast<const std::uint32_t*>(srcRow);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint32_t p = urow[x];
                    dstRow[x * 4u + 0u] = static_cast<std::uint8_t>(((p >> 0u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 1u] = static_cast<std::uint8_t>(((p >> 10u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 2u] = static_cast<std::uint8_t>(((p >> 20u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 3u] = static_cast<std::uint8_t>(((p >> 30u) & 0x3u) * 255u / 3u);
                }
            } else if (fmt == MTLPixelFormatR8Unorm) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint8_t v = srcRow[x];
                    dstRow[x * 4u + 0u] = v;
                    dstRow[x * 4u + 1u] = v;
                    dstRow[x * 4u + 2u] = v;
                    dstRow[x * 4u + 3u] = 255u;
                }
            } else {
                std::memcpy(dstRow, srcRow, static_cast<std::size_t>(rw) * 4u);
            }
        }
        return true;
    }

    void WaitForGpuIdle() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (commandQueue_) {
            id<MTLCommandBuffer> cb = [commandQueue_ commandBuffer];
            if (cb) {
                [cb commit];
                [cb waitUntilCompleted];
            }
        }
    }

    bool ConfigureLayer(
        void* caMetalLayer,
        std::uint32_t width,
        std::uint32_t height,
        OutputColorEncoding encoding) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !caMetalLayer) return false;
        CAMetalLayer* layer = (__bridge CAMetalLayer*)caMetalLayer;
        layer.device = device_;
        switch (encoding) {
            case OutputColorEncoding::HdrScRgb:
                layer.pixelFormat = MTLPixelFormatRGBA16Float;
                break;
            case OutputColorEncoding::HdrPq10:
                layer.pixelFormat = MTLPixelFormatRGB10A2Unorm;
                break;
            default:
                layer.pixelFormat = static_cast<MTLPixelFormat>(config_.defaultBackbufferMtlPixelFormat);
                break;
        }
        layer.drawableSize = CGSizeMake(
            static_cast<CGFloat>(std::max<std::uint32_t>(1u, width)),
            static_cast<CGFloat>(std::max<std::uint32_t>(1u, height)));
        layer.framebufferOnly = NO;
        return true;
    }

    bool AcquireLayerDrawable(void* caMetalLayer, void** outTexture) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (outTexture) *outTexture = nullptr;
        if (!initialized_ || !caMetalLayer || !outTexture) return false;
        CAMetalLayer* layer = (__bridge CAMetalLayer*)caMetalLayer;
        id<CAMetalDrawable> drawable = [layer nextDrawable];
        if (!drawable) return false;
        pendingPresentDrawable_ = drawable;
        *outTexture = (__bridge void*)drawable.texture;
        return (*outTexture != nullptr);
    }

    [[nodiscard]] void* NativeDevice() const noexcept { return (__bridge void*)device_; }
    [[nodiscard]] void* NativeCommandQueue() const noexcept { return (__bridge void*)commandQueue_; }
    [[nodiscard]] void* ActiveCommandBuffer() const noexcept { return (__bridge void*)activeCommandBuffer_; }
    [[nodiscard]] void* ActiveRenderEncoder() const noexcept { return (__bridge void*)activeEncoder_; }
    [[nodiscard]] void* RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
        return (__bridge void*)slots_[slotIndex % kFrameSlotCount].vertexBuffer;
    }
    [[nodiscard]] void* RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
        return (__bridge void*)slots_[slotIndex % kFrameSlotCount].clipWBuffer;
    }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }
    [[nodiscard]] std::size_t PipelineCacheSize() const noexcept { return psoCache_.size(); }

private:
    struct RingSlotState {
        id<MTLBuffer> vertexBuffer = nil;
        std::size_t vertexCapacity = 0u;
        std::size_t vertexCursor = 0u;
        void* vertexMappedPtr = nullptr;

        id<MTLBuffer> clipWBuffer = nil;
        std::size_t clipWCapacity = 0u;
        std::size_t clipWCursorFloats = 0u;
        void* clipWMappedPtr = nullptr;

        id<MTLBuffer> dynIndexBuffer = nil;
        std::size_t dynIndexCapacity = 0u;
        std::size_t dynIndexCursor = 0u;
        void* dynIndexMappedPtr = nullptr;

        std::vector<id<MTLBuffer>> retiredBuffers;
    };

    struct TextureSlot {
        bool alive = false;
        bool isExternal = false;
        bool isRenderTarget = false;
        std::uint32_t generation = 1u;
        TextureDesc desc{};
        MTLPixelFormat pixelFormat = MTLPixelFormatInvalid;
        id<MTLTexture> texture = nil;
        id<MTLTexture> viewUnorm = nil;
        id<MTLTexture> viewSrgb = nil;
    };

    struct RenderTargetSlot {
        bool alive = false;
        bool isExternalBackbuffer = false;
        std::uint32_t generation = 1u;
        RenderTargetDesc desc{};
        MTLPixelFormat pixelFormat = MTLPixelFormatInvalid;
        std::uint32_t sampleCount = 1u;
        id<MTLTexture> extTexture = nil;
        id<MTLTexture> stencilTexture = nil;
        TextureHandle colorTexture{};
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        std::uint64_t shaderKey = 0u;
        id<MTLRenderPipelineState> nativePso = nil;
        id<MTLFunction> vsFunc = nil;
        id<MTLFunction> psFunc = nil;
        std::uint32_t userParamBytes = 0u;
        std::uint32_t customTextureSlots = 0u;
    };

    bool CompileBuiltinLibrariesLocked() {
        const BuiltinShaderId ids[3]{BuiltinShaderId::UberUi, BuiltinShaderId::EffectPostProcess, BuiltinShaderId::PlasmaBrush};
        const char* psNames[3]{"PSMain", "PSMain", "CustomBrushMain"};
        NSError* err = nil;
        for (std::size_t i = 0u; i < 3u; ++i) {
            const ShaderBlobView vs = GetBuiltinShaderBlob(ids[i], ShaderTargetFormat::Msl, ShaderStage::Vertex);
            const ShaderBlobView ps = GetBuiltinShaderBlob(ids[i], ShaderTargetFormat::Msl, ShaderStage::Pixel);
            if (!vs.IsValid() || !ps.IsValid()) return false;
            const std::string vsStr(static_cast<const char*>(vs.data), vs.size);
            const std::string psStr(static_cast<const char*>(ps.data), ps.size);
            id<MTLLibrary> vsLib = [device_ newLibraryWithSource:[NSString stringWithUTF8String:vsStr.c_str()] options:nil error:&err];
            id<MTLLibrary> psLib = [device_ newLibraryWithSource:[NSString stringWithUTF8String:psStr.c_str()] options:nil error:&err];
            if (!vsLib || !psLib) return false;
            builtinVsFuncs_[i] = [vsLib newFunctionWithName:@"VSMain"];
            builtinPsFuncs_[i] = [psLib newFunctionWithName:[NSString stringWithUTF8String:psNames[i]]];
            if (!builtinVsFuncs_[i] || !builtinPsFuncs_[i]) return false;
        }
        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t requiredQuads) {
        if (quadIndexBuffer_ && requiredQuads <= quadCapacity_) return true;
        const std::size_t targetQuads = std::max<std::size_t>(requiredQuads, std::max<std::size_t>(1024u, quadCapacity_ * 2u));
        std::vector<std::uint32_t> indices(targetQuads * 6u);
        for (std::size_t q = 0u; q < targetQuads; ++q) {
            const std::uint32_t base = static_cast<std::uint32_t>(q * 4u);
            indices[q * 6u + 0u] = base + 0u;
            indices[q * 6u + 1u] = base + 1u;
            indices[q * 6u + 2u] = base + 2u;
            indices[q * 6u + 3u] = base + 0u;
            indices[q * 6u + 4u] = base + 2u;
            indices[q * 6u + 5u] = base + 3u;
        }
        id<MTLBuffer> newIb = [device_ newBufferWithBytes:indices.data()
                                                  length:indices.size() * sizeof(std::uint32_t)
                                                 options:MTLResourceStorageModeShared];
        if (!newIb) return false;
        quadIndexBuffer_ = newIb;
        quadCapacity_ = targetQuads;
        return true;
    }

    [[nodiscard]] id<MTLSamplerState> GetOrCreateSamplerLocked(const SamplerDesc& desc) {
        SamplerKey key{
            static_cast<std::uint8_t>(desc.minFilter),
            static_cast<std::uint8_t>(desc.magFilter),
            static_cast<std::uint8_t>(desc.addressU),
            static_cast<std::uint8_t>(desc.addressV),
        };
        if (auto it = samplerCache_.find(key); it != samplerCache_.end()) return it->second;
        auto toAddr = [](TextureAddressMode m) noexcept {
            switch (m) {
                case TextureAddressMode::Repeat: return MTLSamplerAddressModeRepeat;
                case TextureAddressMode::Mirror: return MTLSamplerAddressModeMirrorRepeat;
                case TextureAddressMode::ClampToEdge:
                default: return MTLSamplerAddressModeClampToEdge;
            }
        };
        MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = (desc.minFilter == TextureFilter::Nearest) ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
        sd.magFilter = (desc.magFilter == TextureFilter::Nearest) ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
        sd.mipFilter = (desc.minFilter == TextureFilter::Nearest) ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear;
        sd.sAddressMode = toAddr(desc.addressU);
        sd.tAddressMode = toAddr(desc.addressV);
        sd.rAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> smp = [device_ newSamplerStateWithDescriptor:sd];
        if (smp) samplerCache_[key] = smp;
        return smp;
    }

    [[nodiscard]] id<MTLRenderPipelineState> GetOrCreatePsoLocked(const PsoKey& key) {
        if (auto it = psoCache_.find(key); it != psoCache_.end()) return it->second;

        id<MTLFunction> vsFunc = nil;
        id<MTLFunction> psFunc = nil;
        if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::UberUi)) {
            vsFunc = builtinVsFuncs_[0];
            psFunc = builtinPsFuncs_[0];
        } else if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess)) {
            vsFunc = builtinVsFuncs_[1];
            psFunc = builtinPsFuncs_[1];
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(CustomShaderHandle{key.customShaderId});
            if (!cs) {
                vsFunc = builtinVsFuncs_[2];
                psFunc = builtinPsFuncs_[2];
            } else if (cs->nativePso) {
                return cs->nativePso;
            } else {
                vsFunc = cs->vsFunc;
                psFunc = cs->psFunc;
            }
        }
        if (!vsFunc || !psFunc) return nil;

        MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
        // BufferIndex 2: AeroVertex (24B)
        vd.attributes[0].format = MTLVertexFormatFloat2;
        vd.attributes[0].offset = 0;
        vd.attributes[0].bufferIndex = 2;
        vd.attributes[1].format = MTLVertexFormatFloat2;
        vd.attributes[1].offset = 8;
        vd.attributes[1].bufferIndex = 2;
        vd.attributes[2].format = MTLVertexFormatUInt;
        vd.attributes[2].offset = 16;
        vd.attributes[2].bufferIndex = 2;
        vd.attributes[3].format = MTLVertexFormatUInt;
        vd.attributes[3].offset = 20;
        vd.attributes[3].bufferIndex = 2;
        vd.layouts[2].stride = kVertexStrideBytes;
        vd.layouts[2].stepFunction = MTLVertexStepFunctionPerVertex;

        // BufferIndex 3: clipW (4B)
        vd.attributes[4].format = MTLVertexFormatFloat;
        vd.attributes[4].offset = 0;
        vd.attributes[4].bufferIndex = 3;
        vd.layouts[3].stride = kClipWStrideBytes;
        if (key.hasPerspective3D) {
            vd.layouts[3].stepFunction = MTLVertexStepFunctionPerVertex;
            vd.layouts[3].stepRate = 1;
        } else {
            vd.layouts[3].stepFunction = MTLVertexStepFunctionConstant;
            vd.layouts[3].stepRate = 0;
        }

        MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
        rpd.vertexFunction = vsFunc;
        rpd.fragmentFunction = psFunc;
        rpd.vertexDescriptor = vd;
        rpd.rasterSampleCount = std::max<std::uint32_t>(1u, key.sampleCount);
        if (key.hasStencilAttachment) {
            rpd.stencilAttachmentPixelFormat = MTLPixelFormatStencil8;
        }

        MTLRenderPipelineColorAttachmentDescriptor* ca = rpd.colorAttachments[0];
        ca.pixelFormat = key.colorFormat;
        ca.writeMask = key.disableColorWrite ? MTLColorWriteMaskNone : MTLColorWriteMaskAll;
        if (key.blendMode == static_cast<std::uint8_t>(InternalBlendMode::Opaque)) {
            ca.blendingEnabled = NO;
        } else {
            ca.blendingEnabled = YES;
            ca.rgbBlendOperation = MTLBlendOperationAdd;
            ca.alphaBlendOperation = MTLBlendOperationAdd;
            switch (static_cast<InternalBlendMode>(key.blendMode)) {
                case InternalBlendMode::Additive:
                    ca.sourceRGBBlendFactor = MTLBlendFactorOne;
                    ca.destinationRGBBlendFactor = MTLBlendFactorOne;
                    ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
                    ca.destinationAlphaBlendFactor = MTLBlendFactorOne;
                    break;
                case InternalBlendMode::Multiply:
                    ca.sourceRGBBlendFactor = MTLBlendFactorDestinationColor;
                    ca.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                    ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
                    ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                    break;
                case InternalBlendMode::Screen:
                    ca.sourceRGBBlendFactor = MTLBlendFactorOne;
                    ca.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceColor;
                    ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
                    ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                    break;
                case InternalBlendMode::Normal:
                default:
                    ca.sourceRGBBlendFactor = MTLBlendFactorOne;
                    ca.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                    ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
                    ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                    break;
            }
        }

        NSError* err = nil;
        id<MTLRenderPipelineState> pso = [device_ newRenderPipelineStateWithDescriptor:rpd error:&err];
        if (pso) psoCache_[key] = pso;
        return pso;
    }

    [[nodiscard]] id<MTLDepthStencilState> GetOrCreateDepthStencilStateLocked(
        StencilBatchMode mode,
        std::uint8_t clipMaskRaw) {
        const std::uint8_t clipMask = static_cast<std::uint8_t>(clipMaskRaw & 0xE0u);
        const std::uint16_t dsKey = static_cast<std::uint16_t>((static_cast<std::uint16_t>(mode) << 8u) | clipMask);
        if (auto it = depthStencilCache_.find(dsKey); it != depthStencilCache_.end()) {
            return it->second;
        }
        MTLDepthStencilDescriptor* dsd = [[MTLDepthStencilDescriptor alloc] init];
        dsd.depthCompareFunction = MTLCompareFunctionAlways;
        dsd.depthWriteEnabled = NO;
        if (mode != StencilBatchMode::None) {
            constexpr std::uint32_t kWindMask = 0x1Fu;
            MTLStencilDescriptor* front = [[MTLStencilDescriptor alloc] init];
            MTLStencilDescriptor* back = [[MTLStencilDescriptor alloc] init];
            front.stencilFailureOperation = MTLStencilOperationKeep;
            front.depthFailureOperation = MTLStencilOperationKeep;
            front.depthStencilPassOperation = MTLStencilOperationKeep;
            front.stencilCompareFunction = MTLCompareFunctionAlways;
            back.stencilFailureOperation = MTLStencilOperationKeep;
            back.depthFailureOperation = MTLStencilOperationKeep;
            back.depthStencilPassOperation = MTLStencilOperationKeep;
            back.stencilCompareFunction = MTLCompareFunctionAlways;
            switch (mode) {
                case StencilBatchMode::FillNonZero:
                    front.readMask = clipMask;
                    front.writeMask = kWindMask;
                    front.stencilCompareFunction = (clipMask != 0u) ? MTLCompareFunctionEqual : MTLCompareFunctionAlways;
                    front.depthStencilPassOperation = MTLStencilOperationIncrementWrap;
                    back.readMask = clipMask;
                    back.writeMask = kWindMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    back.depthStencilPassOperation = MTLStencilOperationDecrementWrap;
                    break;
                case StencilBatchMode::FillEvenOdd:
                    front.readMask = clipMask;
                    front.writeMask = 0x01u;
                    front.stencilCompareFunction = (clipMask != 0u) ? MTLCompareFunctionEqual : MTLCompareFunctionAlways;
                    front.depthStencilPassOperation = MTLStencilOperationInvert;
                    back.readMask = front.readMask;
                    back.writeMask = front.writeMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    back.depthStencilPassOperation = front.depthStencilPassOperation;
                    break;
                case StencilBatchMode::CoverAndZeroWinding:
                    front.readMask = kWindMask;
                    front.writeMask = kWindMask;
                    front.stencilCompareFunction = MTLCompareFunctionNotEqual;
                    front.depthStencilPassOperation = MTLStencilOperationZero;
                    back.readMask = front.readMask;
                    back.writeMask = front.writeMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    back.depthStencilPassOperation = front.depthStencilPassOperation;
                    break;
                case StencilBatchMode::PromoteWindingToClip:
                    front.readMask = kWindMask;
                    front.writeMask = clipMask | kWindMask;
                    front.stencilCompareFunction = MTLCompareFunctionNotEqual;
                    front.depthStencilPassOperation = MTLStencilOperationReplace;
                    back.readMask = front.readMask;
                    back.writeMask = front.writeMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    back.depthStencilPassOperation = front.depthStencilPassOperation;
                    break;
                case StencilBatchMode::ClearClipBit:
                    front.readMask = 0x00u;
                    front.writeMask = clipMask;
                    front.stencilCompareFunction = MTLCompareFunctionAlways;
                    front.stencilFailureOperation = MTLStencilOperationZero;
                    front.depthFailureOperation = MTLStencilOperationZero;
                    front.depthStencilPassOperation = MTLStencilOperationZero;
                    back.readMask = front.readMask;
                    back.writeMask = front.writeMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    back.stencilFailureOperation = front.stencilFailureOperation;
                    back.depthFailureOperation = front.depthFailureOperation;
                    back.depthStencilPassOperation = front.depthStencilPassOperation;
                    break;
                case StencilBatchMode::TestClipOnly:
                    front.readMask = clipMask;
                    front.writeMask = 0x00u;
                    front.stencilCompareFunction = (clipMask != 0u) ? MTLCompareFunctionEqual : MTLCompareFunctionAlways;
                    back.readMask = front.readMask;
                    back.writeMask = front.writeMask;
                    back.stencilCompareFunction = front.stencilCompareFunction;
                    break;
                case StencilBatchMode::None:
                default:
                    break;
            }
            dsd.frontFaceStencil = front;
            dsd.backFaceStencil = back;
        }
        id<MTLDepthStencilState> state = [device_ newDepthStencilStateWithDescriptor:dsd];
        if (state) depthStencilCache_[dsKey] = state;
        return state;
    }

    bool CreateTextureInternalLocked(
        const TextureDesc& desc,
        const void* initialData,
        TextureHandle& outHandle) {
        outHandle = TextureHandle::Invalid();
        if (desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return false;
        }
        TextureFormat effFmt = desc.format;
        if (desc.isSrgb && effFmt == TextureFormat::RGBA8_UNORM) effFmt = TextureFormat::RGBA8_SRGB;
        else if (desc.isSrgb && effFmt == TextureFormat::BGRA8_UNORM) effFmt = TextureFormat::BGRA8_SRGB;

        const MTLPixelFormat unormFmt = ToMtlViewFormat(effFmt, false);
        const MTLPixelFormat srgbFmt = ToMtlViewFormat(effFmt, true);
        if (unormFmt == MTLPixelFormatInvalid) return false;

        const std::uint32_t mipLevels = std::max<std::uint32_t>(1u, desc.mipLevels);
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:unormFmt
                                                                                      width:desc.width
                                                                                     height:desc.height
                                                                                  mipmapped:(mipLevels > 1u)];
        td.mipmapLevelCount = mipLevels;
        td.usage = MTLTextureUsageShaderRead | ((srgbFmt != unormFmt) ? MTLTextureUsagePixelFormatView : 0);
#if TARGET_OS_OSX
        td.storageMode = MTLStorageModeManaged;
#else
        td.storageMode = MTLStorageModeShared;
#endif

        id<MTLTexture> tex = [device_ newTextureWithDescriptor:td];
        if (!tex) return false;

        if (initialData != nullptr) {
            const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(effFmt);
            const std::uint32_t blockExt = TextureFormatBlockExtent(effFmt);
            if (unitBytes == 0u || blockExt == 0u) return false;
            const auto* srcPtr = static_cast<const std::uint8_t*>(initialData);
            std::uint32_t mw = desc.width;
            std::uint32_t mh = desc.height;
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                const std::uint32_t mbx = 1u + (mw - 1u) / blockExt;
                const std::uint32_t mby = 1u + (mh - 1u) / blockExt;
                const std::uint32_t rowBytes = mbx * unitBytes;
                [tex replaceRegion:MTLRegionMake2D(0, 0, mw, mh) mipmapLevel:m withBytes:srcPtr bytesPerRow:rowBytes];
                srcPtr += static_cast<std::size_t>(rowBytes) * mby;
                mw = std::max<std::uint32_t>(1u, mw / 2u);
                mh = std::max<std::uint32_t>(1u, mh / 2u);
            }
        }

        id<MTLTexture> viewUnorm = tex;
        if (effFmt == TextureFormat::R8_UNORM) {
            if (@available(macOS 10.15, iOS 13.0, *)) {
                viewUnorm = [tex newTextureViewWithPixelFormat:unormFmt
                                                   textureType:MTLTextureType2D
                                                        levels:NSMakeRange(0, mipLevels)
                                                        slices:NSMakeRange(0, 1)
                                                       swizzle:MTLTextureSwizzleChannelsMake(
                                                           MTLTextureSwizzleOne,
                                                           MTLTextureSwizzleOne,
                                                           MTLTextureSwizzleOne,
                                                           MTLTextureSwizzleRed)];
            }
        }
        id<MTLTexture> viewSrgb = nil;
        if (srgbFmt != unormFmt) {
            viewSrgb = [tex newTextureViewWithPixelFormat:srgbFmt];
        }

        const std::uint32_t idx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[idx0];
        slot.alive = true;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.texture = tex;
        slot.viewUnorm = viewUnorm ? viewUnorm : tex;
        slot.viewSrgb = viewSrgb;
        slot.pixelFormat = unormFmt;
        slot.desc = desc;
        slot.desc.mipLevels = mipLevels;
        slot.desc.format = effFmt;
        slot.desc.isSrgb = (effFmt != TextureFormat::R8_UNORM) && IsSrgbTextureFormat(effFmt);
        outHandle = TextureHandle{MakeHandleId(idx0 + 1u, slot.generation)};
        return true;
    }

    void DestroyTextureLocked(TextureHandle tex) noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(tex.id);
        if (idx0 >= textures_.size()) return;
        TextureSlot& slot = textures_[idx0];
        if (!slot.alive || slot.generation != ExtractGeneration(tex.id)) return;
        slot.texture = nil;
        slot.viewUnorm = nil;
        slot.viewSrgb = nil;
        slot.alive = false;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.generation += 1u;
    }

    [[nodiscard]] id<MTLCommandBuffer> ResolveCommandBufferLocked(const NativeCommandContext& ctx) {
        if (ctx.backend == BackendKind::Metal && ctx.extraContext != nullptr) {
            return (__bridge id<MTLCommandBuffer>)ctx.extraContext;
        }
        if (!activeCommandBuffer_ && commandQueue_) {
            activeCommandBuffer_ = [commandQueue_ commandBuffer];
        }
        return activeCommandBuffer_;
    }

    [[nodiscard]] id<MTLTexture> ResolveRenderTargetTextureLocked(const RenderTargetSlot& rt) const noexcept {
        if (rt.colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(rt.colorTexture);
            return t ? t->texture : nil;
        }
        return rt.extTexture;
    }

    void ShutdownLocked() noexcept {
        if (activeEncoder_) {
            [activeEncoder_ endEncoding];
            activeEncoder_ = nil;
        }
        pendingPresentDrawable_ = nil;
        activeCommandBuffer_ = nil;
        activeRtStack_.clear();
        renderTargets_.clear();
        textures_.clear();
        fallbackWhiteTex_ = TextureHandle::Invalid();
        customShaders_.clear();
        psoCache_.clear();
        depthStencilCache_.clear();
        samplerCache_.clear();
        defaultSampler_ = nil;
        builtinVsFuncs_ = {};
        builtinPsFuncs_ = {};
        quadIndexBuffer_ = nil;
        quadCapacity_ = 0u;
        defaultClipWBuffer_ = nil;
        for (RingSlotState& rs : slots_) {
            rs = RingSlotState{};
        }
        frameSemaphore_ = nil;
        if (ownsQueue_) commandQueue_ = nil;
        if (ownsDevice_) device_ = nil;
        commandQueue_ = nil;
        device_ = nil;
        ownsQueue_ = false;
        ownsDevice_ = false;
        initialized_ = false;
    }

    [[nodiscard]] std::uint32_t AllocateTextureSlotLocked() {
        for (std::uint32_t i = 0u; i < textures_.size(); ++i) {
            if (!textures_[i].alive) return i;
        }
        textures_.emplace_back();
        return static_cast<std::uint32_t>(textures_.size() - 1u);
    }

    [[nodiscard]] std::uint32_t AllocateRenderTargetSlotLocked() {
        for (std::uint32_t i = 0u; i < renderTargets_.size(); ++i) {
            if (!renderTargets_[i].alive) return i;
        }
        renderTargets_.emplace_back();
        return static_cast<std::uint32_t>(renderTargets_.size() - 1u);
    }

    [[nodiscard]] const TextureSlot* FindTextureLocked(TextureHandle h) const noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(h.id);
        if (idx0 >= textures_.size()) return nullptr;
        const TextureSlot& s = textures_[idx0];
        return (s.alive && s.generation == ExtractGeneration(h.id)) ? &s : nullptr;
    }

    [[nodiscard]] TextureSlot* FindTextureMutableLocked(TextureHandle h) noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(h.id);
        if (idx0 >= textures_.size()) return nullptr;
        TextureSlot& s = textures_[idx0];
        return (s.alive && s.generation == ExtractGeneration(h.id)) ? &s : nullptr;
    }

    [[nodiscard]] const TextureSlot* ResolveTextureOrFallbackLocked(TextureHandle h) const noexcept {
        if (const TextureSlot* s = FindTextureLocked(h)) return s;
        return FindTextureLocked(fallbackWhiteTex_);
    }

    [[nodiscard]] const RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) const noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(h.id);
        if (idx0 >= renderTargets_.size()) return nullptr;
        const RenderTargetSlot& s = renderTargets_[idx0];
        return (s.alive && s.generation == ExtractGeneration(h.id)) ? &s : nullptr;
    }

    [[nodiscard]] RenderTargetSlot* FindRenderTargetMutableLocked(RenderTargetHandle h) noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(h.id);
        if (idx0 >= renderTargets_.size()) return nullptr;
        RenderTargetSlot& s = renderTargets_[idx0];
        return (s.alive && s.generation == ExtractGeneration(h.id)) ? &s : nullptr;
    }

    [[nodiscard]] const CustomShaderSlot* FindCustomShaderLocked(CustomShaderHandle h) const noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(h.id);
        if (idx0 >= customShaders_.size()) return nullptr;
        const CustomShaderSlot& s = customShaders_[idx0];
        return (s.alive && s.generation == ExtractGeneration(h.id)) ? &s : nullptr;
    }

    MetalRenderDeviceConfig config_{};
    DeviceCaps caps_{};
    bool initialized_ = false;
    bool ownsDevice_ = false;
    bool ownsQueue_ = false;
    bool saveAndRestoreState_ = true;
    std::string diagnostics_;

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> commandQueue_ = nil;
    id<MTLCommandBuffer> activeCommandBuffer_ = nil;
    id<MTLRenderCommandEncoder> activeEncoder_ = nil;
    id<CAMetalDrawable> pendingPresentDrawable_ = nil;
    dispatch_semaphore_t frameSemaphore_ = nil;

    id<MTLBuffer> quadIndexBuffer_ = nil;
    std::size_t quadCapacity_ = 0u;
    id<MTLBuffer> defaultClipWBuffer_ = nil;
    id<MTLSamplerState> defaultSampler_ = nil;

    std::array<id<MTLFunction>, 3> builtinVsFuncs_{};
    std::array<id<MTLFunction>, 3> builtinPsFuncs_{};
    std::unordered_map<PsoKey, id<MTLRenderPipelineState>, PsoKeyHash> psoCache_;
    std::unordered_map<std::uint16_t, id<MTLDepthStencilState>> depthStencilCache_;
    std::unordered_map<SamplerKey, id<MTLSamplerState>, SamplerKeyHash> samplerCache_;

    std::array<RingSlotState, kFrameSlotCount> slots_{};
    std::uint32_t activeSlot_ = 0u;
    std::uint64_t currentFrameNumber_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::size_t drawBatchCount_ = 0u;

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    TextureHandle fallbackWhiteTex_{};
    std::vector<RenderTargetHandle> activeRtStack_;
    mutable std::mutex mutex_;
};

} // namespace rhi::detail

MetalRenderDevice::MetalRenderDevice()
    : impl_(std::make_unique<rhi::detail::MetalRhiDeviceImpl>()) {}

MetalRenderDevice::~MetalRenderDevice() = default;

bool MetalRenderDevice::Initialize(const MetalRenderDeviceConfig& config) { return impl_->Initialize(config); }
void MetalRenderDevice::Shutdown() noexcept { impl_->Shutdown(); }
bool MetalRenderDevice::IsInitialized() const noexcept { return impl_->IsInitialized(); }
std::string_view MetalRenderDevice::LastDiagnostics() const noexcept { return impl_->LastDiagnostics(); }
const DeviceCaps& MetalRenderDevice::Caps() const noexcept { return impl_->Caps(); }
void MetalRenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}
std::uint64_t MetalRenderDevice::BeginFrameGeneration() const noexcept { return impl_->BeginFrameGeneration(); }
void* MetalRenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}
void MetalRenderDevice::UnmapVertices() { impl_->UnmapVertices(); }
float* MetalRenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}
void MetalRenderDevice::UnmapClipW() { impl_->UnmapClipW(); }
std::uint16_t* MetalRenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}
void MetalRenderDevice::UnmapDynamicIndices() { impl_->UnmapDynamicIndices(); }
void MetalRenderDevice::EndFrame() { impl_->EndFrame(); }
TextureHandle MetalRenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}
void MetalRenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}
TextureHandle MetalRenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}
void MetalRenderDevice::DestroyTexture(TextureHandle tex) noexcept { impl_->DestroyTexture(tex); }
RenderTargetHandle MetalRenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}
TextureHandle MetalRenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}
void MetalRenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept { impl_->DestroyRenderTarget(rt); }
CustomShaderHandle MetalRenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}
void MetalRenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}
void MetalRenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}
void MetalRenderDevice::EndOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}
void MetalRenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}
void MetalRenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}
void MetalRenderDevice::SetSaveAndRestoreState(bool enabled) noexcept { impl_->SetSaveAndRestoreState(enabled); }
bool MetalRenderDevice::SaveAndRestoreState() const noexcept { return impl_->SaveAndRestoreState(); }
bool MetalRenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}
void MetalRenderDevice::WaitForGpuIdle() { impl_->WaitForGpuIdle(); }
bool MetalRenderDevice::ConfigureLayer(
    void* caMetalLayer,
    std::uint32_t width,
    std::uint32_t height,
    OutputColorEncoding encoding) {
    return impl_->ConfigureLayer(caMetalLayer, width, height, encoding);
}
bool MetalRenderDevice::AcquireLayerDrawable(void* caMetalLayer, void** outTexture) {
    return impl_->AcquireLayerDrawable(caMetalLayer, outTexture);
}
void* MetalRenderDevice::NativeDevice() const noexcept { return impl_->NativeDevice(); }
void* MetalRenderDevice::NativeCommandQueue() const noexcept { return impl_->NativeCommandQueue(); }
void* MetalRenderDevice::ActiveCommandBuffer() const noexcept { return impl_->ActiveCommandBuffer(); }
void* MetalRenderDevice::ActiveRenderEncoder() const noexcept { return impl_->ActiveRenderEncoder(); }
void* MetalRenderDevice::RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingVertexBufferHandle(slotIndex);
}
void* MetalRenderDevice::RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingClipWBufferHandle(slotIndex);
}
std::uint32_t MetalRenderDevice::ActiveFrameSlot() const noexcept { return impl_->ActiveFrameSlot(); }
std::size_t MetalRenderDevice::DrawBatchCount() const noexcept { return impl_->DrawBatchCount(); }
std::size_t MetalRenderDevice::PipelineCacheSize() const noexcept { return impl_->PipelineCacheSize(); }

} // namespace aero

#endif
