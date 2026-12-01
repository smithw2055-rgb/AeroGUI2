#include "aero/render/rhi/WebGpuRenderDevice.hpp"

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

#if defined(__EMSCRIPTEN__)
#include <webgpu/webgpu.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace aero {

namespace rhi::detail {

namespace {

inline constexpr std::uint32_t kFrameSlotCount = 3u;
inline constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex);
inline constexpr std::size_t kClipWStrideBytes = sizeof(float);
inline constexpr std::size_t kUniformAlignBytes = 256u;
inline constexpr std::size_t kEffectUboBytes = 176u;
inline constexpr std::size_t kCustomUboBytes = 128u;
inline constexpr std::size_t kGlobalsUboBytes = 32u;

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

struct alignas(16) AeroGlobalsUbo {
    float viewportSize[2]{1.0f, 1.0f};
    float quadHalfExtent[2]{0.0f, 0.0f};
    std::uint32_t outputEncoding = 0u;
    float paperWhiteNits = 80.0f;
    float maxLuminanceNits = 1000.0f;
    std::uint32_t globalFlags = 4u; // bit 2: textureOriginTopLeft=1, bit 0: 0 (ndcYUp=true)
};
static_assert(sizeof(AeroGlobalsUbo) == 32u, "AeroGlobalsUbo must be 32 bytes.");

// Matches WGSL EffectParamsUniforms where vec3<f32> u_EffectPad1 has 16-byte alignment (offset 160 -> 176B total).
struct alignas(16) WebGpuEffectParamsUbo {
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
    std::uint32_t wgslPad[3]{0u, 0u, 0u};
    float effectPad1[3]{0.0f, 0.0f, 0.0f};
    float tailPad = 0.0f;
};
static_assert(sizeof(WebGpuEffectParamsUbo) == kEffectUboBytes, "WebGpuEffectParamsUbo must be 176 bytes.");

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

[[nodiscard]] std::uint32_t ToWgpuTextureFormat(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:    return AeroWGPUTextureFormat_RGBA8Unorm;
        case TextureFormat::RGBA8_SRGB:     return AeroWGPUTextureFormat_RGBA8UnormSrgb;
        case TextureFormat::BGRA8_UNORM:    return AeroWGPUTextureFormat_BGRA8Unorm;
        case TextureFormat::BGRA8_SRGB:     return AeroWGPUTextureFormat_BGRA8UnormSrgb;
        case TextureFormat::R8_UNORM:       return AeroWGPUTextureFormat_R8Unorm;
        case TextureFormat::RGBA16F:        return AeroWGPUTextureFormat_RGBA16Float;
        case TextureFormat::RGB10A2_UNORM:  return AeroWGPUTextureFormat_RGB10A2Unorm;
        case TextureFormat::BC1_UNORM:      return AeroWGPUTextureFormat_BC1RGBAUnorm;
        case TextureFormat::BC1_SRGB:       return AeroWGPUTextureFormat_BC1RGBAUnormSrgb;
        case TextureFormat::BC2_UNORM:      return AeroWGPUTextureFormat_BC2RGBAUnorm;
        case TextureFormat::BC2_SRGB:       return AeroWGPUTextureFormat_BC2RGBAUnormSrgb;
        case TextureFormat::BC3_UNORM:      return AeroWGPUTextureFormat_BC3RGBAUnorm;
        case TextureFormat::BC3_SRGB:       return AeroWGPUTextureFormat_BC3RGBAUnormSrgb;
        case TextureFormat::BC4_UNORM:      return AeroWGPUTextureFormat_BC4RUnorm;
        case TextureFormat::BC5_UNORM:      return AeroWGPUTextureFormat_BC5RGUnorm;
        case TextureFormat::BC6H_UF16:      return AeroWGPUTextureFormat_BC6HRGBUfloat;
        case TextureFormat::BC7_UNORM:      return AeroWGPUTextureFormat_BC7RGBAUnorm;
        case TextureFormat::BC7_SRGB:       return AeroWGPUTextureFormat_BC7RGBAUnormSrgb;
        case TextureFormat::ASTC_4x4_UNORM: return AeroWGPUTextureFormat_ASTC4x4Unorm;
        case TextureFormat::ASTC_4x4_SRGB:  return AeroWGPUTextureFormat_ASTC4x4UnormSrgb;
        case TextureFormat::ASTC_6x6_UNORM: return AeroWGPUTextureFormat_ASTC6x6Unorm;
        case TextureFormat::ASTC_6x6_SRGB:  return AeroWGPUTextureFormat_ASTC6x6UnormSrgb;
        case TextureFormat::ASTC_8x8_UNORM: return AeroWGPUTextureFormat_ASTC8x8Unorm;
        case TextureFormat::ASTC_8x8_SRGB:  return AeroWGPUTextureFormat_ASTC8x8UnormSrgb;
        case TextureFormat::Unknown:
        default:                            return AeroWGPUTextureFormat_Undefined;
    }
}

[[nodiscard]] TextureFormat FromWgpuTextureFormat(std::uint32_t fmt) noexcept {
    switch (fmt) {
        case AeroWGPUTextureFormat_RGBA8Unorm:         return TextureFormat::RGBA8_UNORM;
        case AeroWGPUTextureFormat_RGBA8UnormSrgb:     return TextureFormat::RGBA8_SRGB;
        case AeroWGPUTextureFormat_BGRA8Unorm:         return TextureFormat::BGRA8_UNORM;
        case AeroWGPUTextureFormat_BGRA8UnormSrgb:     return TextureFormat::BGRA8_SRGB;
        case AeroWGPUTextureFormat_R8Unorm:            return TextureFormat::R8_UNORM;
        case AeroWGPUTextureFormat_RGBA16Float:        return TextureFormat::RGBA16F;
        case AeroWGPUTextureFormat_RGB10A2Unorm:       return TextureFormat::RGB10A2_UNORM;
        case AeroWGPUTextureFormat_BC1RGBAUnorm:       return TextureFormat::BC1_UNORM;
        case AeroWGPUTextureFormat_BC1RGBAUnormSrgb:   return TextureFormat::BC1_SRGB;
        case AeroWGPUTextureFormat_BC2RGBAUnorm:       return TextureFormat::BC2_UNORM;
        case AeroWGPUTextureFormat_BC2RGBAUnormSrgb:   return TextureFormat::BC2_SRGB;
        case AeroWGPUTextureFormat_BC3RGBAUnorm:       return TextureFormat::BC3_UNORM;
        case AeroWGPUTextureFormat_BC3RGBAUnormSrgb:   return TextureFormat::BC3_SRGB;
        case AeroWGPUTextureFormat_BC4RUnorm:          return TextureFormat::BC4_UNORM;
        case AeroWGPUTextureFormat_BC5RGUnorm:         return TextureFormat::BC5_UNORM;
        case AeroWGPUTextureFormat_BC6HRGBUfloat:      return TextureFormat::BC6H_UF16;
        case AeroWGPUTextureFormat_BC7RGBAUnorm:       return TextureFormat::BC7_UNORM;
        case AeroWGPUTextureFormat_BC7RGBAUnormSrgb:   return TextureFormat::BC7_SRGB;
        case AeroWGPUTextureFormat_ASTC4x4Unorm:       return TextureFormat::ASTC_4x4_UNORM;
        case AeroWGPUTextureFormat_ASTC4x4UnormSrgb:   return TextureFormat::ASTC_4x4_SRGB;
        case AeroWGPUTextureFormat_ASTC6x6Unorm:       return TextureFormat::ASTC_6x6_UNORM;
        case AeroWGPUTextureFormat_ASTC6x6UnormSrgb:   return TextureFormat::ASTC_6x6_SRGB;
        case AeroWGPUTextureFormat_ASTC8x8Unorm:       return TextureFormat::ASTC_8x8_UNORM;
        case AeroWGPUTextureFormat_ASTC8x8UnormSrgb:   return TextureFormat::ASTC_8x8_SRGB;
        default:                                       return TextureFormat::Unknown;
    }
}

[[nodiscard]] bool SupportsMutableSrgbPair(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] std::uint32_t ToWgpuViewFormat(TextureFormat fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_RGBA8UnormSrgb : AeroWGPUTextureFormat_RGBA8Unorm;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_BGRA8UnormSrgb : AeroWGPUTextureFormat_BGRA8Unorm;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_BC1RGBAUnormSrgb : AeroWGPUTextureFormat_BC1RGBAUnorm;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_BC2RGBAUnormSrgb : AeroWGPUTextureFormat_BC2RGBAUnorm;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_BC3RGBAUnormSrgb : AeroWGPUTextureFormat_BC3RGBAUnorm;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_BC7RGBAUnormSrgb : AeroWGPUTextureFormat_BC7RGBAUnorm;
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_ASTC4x4UnormSrgb : AeroWGPUTextureFormat_ASTC4x4Unorm;
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_ASTC6x6UnormSrgb : AeroWGPUTextureFormat_ASTC6x6Unorm;
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return wantSrgb ? AeroWGPUTextureFormat_ASTC8x8UnormSrgb : AeroWGPUTextureFormat_ASTC8x8Unorm;
        default:
            return ToWgpuTextureFormat(fmt);
    }
}

[[nodiscard]] bool AreWgpuFormatsCopyCompatible(std::uint32_t a, std::uint32_t b) noexcept {
    if (a == b) return true;
    const auto norm = [](std::uint32_t f) noexcept {
        if (f == AeroWGPUTextureFormat_RGBA8UnormSrgb) return static_cast<std::uint32_t>(AeroWGPUTextureFormat_RGBA8Unorm);
        if (f == AeroWGPUTextureFormat_BGRA8UnormSrgb) return static_cast<std::uint32_t>(AeroWGPUTextureFormat_BGRA8Unorm);
        return f;
    };
    return norm(a) == norm(b);
}

[[nodiscard]] bool HasAshaderTargetBlob(
    const void* data,
    std::size_t size,
    ShaderTargetFormat fmt,
    ShaderStage stage) noexcept {
    if (!data || size < sizeof(AshaderFileHeader)) return false;
    AshaderFileHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kAshaderMagic || hdr.version != kAshaderFormatVersion ||
        hdr.entryPointBytes > 256u || hdr.blobCount == 0u || hdr.blobCount > 64u) {
        return false;
    }
    const std::size_t entryPadded = (static_cast<std::size_t>(hdr.entryPointBytes) + 3u) & ~std::size_t{3u};
    const std::size_t tableOffset = sizeof(AshaderFileHeader) + entryPadded;
    const std::size_t tableBytes = static_cast<std::size_t>(hdr.blobCount) * sizeof(AshaderBlobEntry);
    if (tableOffset > size || tableBytes > size - tableOffset) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::uint32_t i = 0u; i < hdr.blobCount; ++i) {
        AshaderBlobEntry e{};
        std::memcpy(&e, bytes + tableOffset + static_cast<std::size_t>(i) * sizeof(AshaderBlobEntry), sizeof(e));
        if (e.targetFormat == static_cast<std::uint8_t>(fmt) &&
            e.stage == static_cast<std::uint8_t>(stage)) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsValidWgslSource(const void* data, std::size_t size, bool isFragment) noexcept {
    if (!data || size == 0u) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t textLen = size;
    if (bytes[textLen - 1u] == 0u) {
        --textLen;
    }
    if (textLen == 0u) return false;
    for (std::size_t i = 0u; i < textLen; ++i) {
        if (bytes[i] == 0u) return false;
    }
    const std::string_view sv(reinterpret_cast<const char*>(bytes), textLen);
    if (sv.find("#version ") != std::string_view::npos) return false;
    if (sv.find("fn ") == std::string_view::npos) return false;
    if (isFragment) {
        if (sv.find("@fragment") == std::string_view::npos) return false;
    } else {
        if (sv.find("@vertex") == std::string_view::npos) return false;
    }
    return true;
}

struct PsoKey {
    std::uint8_t pipeline = 0u;
    std::uint64_t customShaderId = 0u;
    std::uint32_t colorFormat = AeroWGPUTextureFormat_BGRA8Unorm;
    std::uint8_t blendMode = 0u;
    bool hasPerspective3D = false;
    std::uint32_t sampleCount = 1u;
    std::uint8_t stencilMode = 0u;
    std::uint8_t stencilClipMask = 0u;
    bool hasStencilAttachment = false;

    bool operator==(const PsoKey& o) const noexcept {
        return pipeline == o.pipeline &&
               customShaderId == o.customShaderId &&
               colorFormat == o.colorFormat &&
               blendMode == o.blendMode &&
               hasPerspective3D == o.hasPerspective3D &&
               sampleCount == o.sampleCount &&
               stencilMode == o.stencilMode &&
               stencilClipMask == o.stencilClipMask &&
               hasStencilAttachment == o.hasStencilAttachment;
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
        h = h * 1315423911u ^ static_cast<std::size_t>(k.stencilMode);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.stencilClipMask);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.hasStencilAttachment ? 1u : 0u);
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

struct BindGroupCacheKey {
    bool isEffectOrCustom = false;
    AeroWGPUBuffer b0Buf = nullptr;
    AeroWGPUBuffer b1Buf = nullptr;
    AeroWGPUTextureView t0 = nullptr;
    AeroWGPUTextureView t1 = nullptr;
    AeroWGPUSampler s0 = nullptr;
    AeroWGPUSampler s1 = nullptr;

    bool operator==(const BindGroupCacheKey& o) const noexcept {
        return isEffectOrCustom == o.isEffectOrCustom &&
               b0Buf == o.b0Buf &&
               b1Buf == o.b1Buf &&
               t0 == o.t0 &&
               t1 == o.t1 &&
               s0 == o.s0 &&
               s1 == o.s1;
    }
};

struct BindGroupCacheKeyHash {
    std::size_t operator()(const BindGroupCacheKey& k) const noexcept {
        std::size_t h = k.isEffectOrCustom ? 1u : 0u;
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.b0Buf);
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.b1Buf);
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.t0);
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.t1);
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.s0);
        h = h * 1315423911u ^ reinterpret_cast<std::uintptr_t>(k.s1);
        return h;
    }
};

#if defined(__EMSCRIPTEN__)
void PopulateEmscriptenProcTable(WebGpuProcTable& t) noexcept {
    t.CreateInstance = [](const void* d) -> AeroWGPUInstance {
        return static_cast<AeroWGPUInstance>(wgpuCreateInstance(static_cast<const WGPUInstanceDescriptor*>(d)));
    };
    t.InstanceRelease = [](AeroWGPUInstance inst) {
        if (inst) wgpuInstanceRelease(static_cast<WGPUInstance>(inst));
    };
    t.DeviceGetQueue = [](AeroWGPUDevice dev) -> AeroWGPUQueue {
        return static_cast<AeroWGPUQueue>(wgpuDeviceGetQueue(static_cast<WGPUDevice>(dev)));
    };
    t.DeviceCreateBuffer = [](AeroWGPUDevice dev, const AeroWGPUBufferDescriptor* d) -> AeroWGPUBuffer {
        return static_cast<AeroWGPUBuffer>(wgpuDeviceCreateBuffer(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUBufferDescriptor*>(d)));
    };
    t.DeviceCreateTexture = [](AeroWGPUDevice dev, const AeroWGPUTextureDescriptor* d) -> AeroWGPUTexture {
        return static_cast<AeroWGPUTexture>(wgpuDeviceCreateTexture(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUTextureDescriptor*>(d)));
    };
    t.DeviceCreateSampler = [](AeroWGPUDevice dev, const AeroWGPUSamplerDescriptor* d) -> AeroWGPUSampler {
        return static_cast<AeroWGPUSampler>(wgpuDeviceCreateSampler(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUSamplerDescriptor*>(d)));
    };
    t.DeviceCreateShaderModule = [](AeroWGPUDevice dev, const AeroWGPUShaderModuleDescriptor* d) -> AeroWGPUShaderModule {
        return static_cast<AeroWGPUShaderModule>(wgpuDeviceCreateShaderModule(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUShaderModuleDescriptor*>(d)));
    };
    t.DeviceCreateBindGroupLayout = [](AeroWGPUDevice dev, const AeroWGPUBindGroupLayoutDescriptor* d) -> AeroWGPUBindGroupLayout {
        return static_cast<AeroWGPUBindGroupLayout>(wgpuDeviceCreateBindGroupLayout(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUBindGroupLayoutDescriptor*>(d)));
    };
    t.DeviceCreatePipelineLayout = [](AeroWGPUDevice dev, const AeroWGPUPipelineLayoutDescriptor* d) -> AeroWGPUPipelineLayout {
        return static_cast<AeroWGPUPipelineLayout>(wgpuDeviceCreatePipelineLayout(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUPipelineLayoutDescriptor*>(d)));
    };
    t.DeviceCreateBindGroup = [](AeroWGPUDevice dev, const AeroWGPUBindGroupDescriptor* d) -> AeroWGPUBindGroup {
        return static_cast<AeroWGPUBindGroup>(wgpuDeviceCreateBindGroup(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPUBindGroupDescriptor*>(d)));
    };
    t.DeviceCreateRenderPipeline = [](AeroWGPUDevice dev, const AeroWGPURenderPipelineDescriptor* d) -> AeroWGPURenderPipeline {
        return static_cast<AeroWGPURenderPipeline>(wgpuDeviceCreateRenderPipeline(static_cast<WGPUDevice>(dev), reinterpret_cast<const WGPURenderPipelineDescriptor*>(d)));
    };
    t.DeviceCreateCommandEncoder = [](AeroWGPUDevice dev, const void* d) -> AeroWGPUCommandEncoder {
        return static_cast<AeroWGPUCommandEncoder>(wgpuDeviceCreateCommandEncoder(static_cast<WGPUDevice>(dev), static_cast<const WGPUCommandEncoderDescriptor*>(d)));
    };
    t.DeviceRelease = [](AeroWGPUDevice dev) {
        if (dev) wgpuDeviceRelease(static_cast<WGPUDevice>(dev));
    };
    t.QueueWriteBuffer = [](AeroWGPUQueue q, AeroWGPUBuffer buf, std::uint64_t off, const void* data, std::size_t sz) {
        wgpuQueueWriteBuffer(static_cast<WGPUQueue>(q), static_cast<WGPUBuffer>(buf), off, data, sz);
    };
    t.QueueWriteTexture = [](AeroWGPUQueue q, const AeroWGPUImageCopyTexture* dst, const void* data, std::size_t dataSize, const AeroWGPUTextureDataLayout* layout, const AeroWGPUExtent3D* writeSize) {
        wgpuQueueWriteTexture(static_cast<WGPUQueue>(q), reinterpret_cast<const WGPUImageCopyTexture*>(dst), data, dataSize, reinterpret_cast<const WGPUTextureDataLayout*>(layout), reinterpret_cast<const WGPUExtent3D*>(writeSize));
    };
    t.QueueSubmit = [](AeroWGPUQueue q, std::size_t count, const AeroWGPUCommandBuffer* cmds) {
        wgpuQueueSubmit(static_cast<WGPUQueue>(q), count, reinterpret_cast<const WGPUCommandBuffer*>(cmds));
    };
    t.QueueRelease = [](AeroWGPUQueue q) {
        if (q) wgpuQueueRelease(static_cast<WGPUQueue>(q));
    };
    t.BufferDestroy = [](AeroWGPUBuffer b) { if (b) wgpuBufferDestroy(static_cast<WGPUBuffer>(b)); };
    t.BufferRelease = [](AeroWGPUBuffer b) { if (b) wgpuBufferRelease(static_cast<WGPUBuffer>(b)); };
    t.TextureCreateView = [](AeroWGPUTexture tex, const AeroWGPUTextureViewDescriptor* d) -> AeroWGPUTextureView {
        return static_cast<AeroWGPUTextureView>(wgpuTextureCreateView(static_cast<WGPUTexture>(tex), reinterpret_cast<const WGPUTextureViewDescriptor*>(d)));
    };
    t.TextureDestroy = [](AeroWGPUTexture tex) { if (tex) wgpuTextureDestroy(static_cast<WGPUTexture>(tex)); };
    t.TextureRelease = [](AeroWGPUTexture tex) { if (tex) wgpuTextureRelease(static_cast<WGPUTexture>(tex)); };
    t.TextureViewRelease = [](AeroWGPUTextureView v) { if (v) wgpuTextureViewRelease(static_cast<WGPUTextureView>(v)); };
    t.SamplerRelease = [](AeroWGPUSampler s) { if (s) wgpuSamplerRelease(static_cast<WGPUSampler>(s)); };
    t.ShaderModuleRelease = [](AeroWGPUShaderModule m) { if (m) wgpuShaderModuleRelease(static_cast<WGPUShaderModule>(m)); };
    t.BindGroupLayoutRelease = [](AeroWGPUBindGroupLayout l) { if (l) wgpuBindGroupLayoutRelease(static_cast<WGPUBindGroupLayout>(l)); };
    t.PipelineLayoutRelease = [](AeroWGPUPipelineLayout l) { if (l) wgpuPipelineLayoutRelease(static_cast<WGPUPipelineLayout>(l)); };
    t.BindGroupRelease = [](AeroWGPUBindGroup g) { if (g) wgpuBindGroupRelease(static_cast<WGPUBindGroup>(g)); };
    t.RenderPipelineRelease = [](AeroWGPURenderPipeline p) { if (p) wgpuRenderPipelineRelease(static_cast<WGPURenderPipeline>(p)); };
    t.CommandEncoderBeginRenderPass = [](AeroWGPUCommandEncoder enc, const AeroWGPURenderPassDescriptor* d) -> AeroWGPURenderPassEncoder {
        return static_cast<AeroWGPURenderPassEncoder>(wgpuCommandEncoderBeginRenderPass(static_cast<WGPUCommandEncoder>(enc), reinterpret_cast<const WGPURenderPassDescriptor*>(d)));
    };
    t.CommandEncoderCopyTextureToTexture = [](AeroWGPUCommandEncoder enc, const AeroWGPUImageCopyTexture* s, const AeroWGPUImageCopyTexture* dst, const AeroWGPUExtent3D* sz) {
        wgpuCommandEncoderCopyTextureToTexture(static_cast<WGPUCommandEncoder>(enc), reinterpret_cast<const WGPUImageCopyTexture*>(s), reinterpret_cast<const WGPUImageCopyTexture*>(dst), reinterpret_cast<const WGPUExtent3D*>(sz));
    };
    t.CommandEncoderFinish = [](AeroWGPUCommandEncoder enc, const void* d) -> AeroWGPUCommandBuffer {
        return static_cast<AeroWGPUCommandBuffer>(wgpuCommandEncoderFinish(static_cast<WGPUCommandEncoder>(enc), static_cast<const WGPUCommandBufferDescriptor*>(d)));
    };
    t.CommandEncoderRelease = [](AeroWGPUCommandEncoder enc) { if (enc) wgpuCommandEncoderRelease(static_cast<WGPUCommandEncoder>(enc)); };
    t.RenderPassEncoderSetPipeline = [](AeroWGPURenderPassEncoder p, AeroWGPURenderPipeline pipe) {
        wgpuRenderPassEncoderSetPipeline(static_cast<WGPURenderPassEncoder>(p), static_cast<WGPURenderPipeline>(pipe));
    };
    t.RenderPassEncoderSetBindGroup = [](AeroWGPURenderPassEncoder p, std::uint32_t idx, AeroWGPUBindGroup g, std::size_t dynCnt, const std::uint32_t* dynOffs) {
        wgpuRenderPassEncoderSetBindGroup(static_cast<WGPURenderPassEncoder>(p), idx, static_cast<WGPUBindGroup>(g), dynCnt, dynOffs);
    };
    t.RenderPassEncoderSetVertexBuffer = [](AeroWGPURenderPassEncoder p, std::uint32_t slot, AeroWGPUBuffer buf, std::uint64_t off, std::uint64_t sz) {
        wgpuRenderPassEncoderSetVertexBuffer(static_cast<WGPURenderPassEncoder>(p), slot, static_cast<WGPUBuffer>(buf), off, sz);
    };
    t.RenderPassEncoderSetIndexBuffer = [](AeroWGPURenderPassEncoder p, AeroWGPUBuffer buf, std::uint32_t fmt, std::uint64_t off, std::uint64_t sz) {
        wgpuRenderPassEncoderSetIndexBuffer(static_cast<WGPURenderPassEncoder>(p), static_cast<WGPUBuffer>(buf), static_cast<WGPUIndexFormat>(fmt), off, sz);
    };
    t.RenderPassEncoderSetViewport = [](AeroWGPURenderPassEncoder p, float x, float y, float w, float h, float minD, float maxD) {
        wgpuRenderPassEncoderSetViewport(static_cast<WGPURenderPassEncoder>(p), x, y, w, h, minD, maxD);
    };
    t.RenderPassEncoderSetScissorRect = [](AeroWGPURenderPassEncoder p, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
        wgpuRenderPassEncoderSetScissorRect(static_cast<WGPURenderPassEncoder>(p), x, y, w, h);
    };
    t.RenderPassEncoderDrawIndexed = [](AeroWGPURenderPassEncoder p, std::uint32_t idxCnt, std::uint32_t instCnt, std::uint32_t firstIdx, std::int32_t baseV, std::uint32_t firstInst) {
        wgpuRenderPassEncoderDrawIndexed(static_cast<WGPURenderPassEncoder>(p), idxCnt, instCnt, firstIdx, baseV, firstInst);
    };
    t.RenderPassEncoderDraw = [](AeroWGPURenderPassEncoder p, std::uint32_t vCnt, std::uint32_t instCnt, std::uint32_t firstV, std::uint32_t firstInst) {
        wgpuRenderPassEncoderDraw(static_cast<WGPURenderPassEncoder>(p), vCnt, instCnt, firstV, firstInst);
    };
    t.RenderPassEncoderSetStencilReference = [](AeroWGPURenderPassEncoder p, std::uint32_t refVal) {
        wgpuRenderPassEncoderSetStencilReference(static_cast<WGPURenderPassEncoder>(p), refVal);
    };
    t.RenderPassEncoderEnd = [](AeroWGPURenderPassEncoder p) { wgpuRenderPassEncoderEnd(static_cast<WGPURenderPassEncoder>(p)); };
    t.RenderPassEncoderRelease = [](AeroWGPURenderPassEncoder p) { if (p) wgpuRenderPassEncoderRelease(static_cast<WGPURenderPassEncoder>(p)); };
    t.CommandBufferRelease = [](AeroWGPUCommandBuffer cb) { if (cb) wgpuCommandBufferRelease(static_cast<WGPUCommandBuffer>(cb)); };
}
#endif

} // namespace

class WebGpuRhiDeviceImpl {
public:
    WebGpuRhiDeviceImpl() {
#if defined(__EMSCRIPTEN__)
        PopulateEmscriptenProcTable(procs_);
#endif
    }
    explicit WebGpuRhiDeviceImpl(const WebGpuProcTable& customProcs)
        : procs_(customProcs), hasCustomProcTable_(true) {}

    ~WebGpuRhiDeviceImpl() { Shutdown(); }

    void SetCustomProcTable(const WebGpuProcTable& customProcs) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        procs_ = customProcs;
        hasCustomProcTable_ = true;
    }

    [[nodiscard]] const WebGpuProcTable& ProcTable() const noexcept { return procs_; }

    bool Initialize(const WebGpuRenderDeviceConfig& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        config_ = config;
        dialect_ = config.dialect;
        saveAndRestoreState_ = config.saveAndRestoreState;
        diagnostics_.clear();

        if (!hasCustomProcTable_ && procs_.DeviceCreateBuffer == nullptr) {
            if (!TryLoadNativeWebGpuLocked()) {
                diagnostics_ = "WebGPU runtime library (webgpu_dawn / wgpu_native) not found.";
                return false;
            }
        }

        if (config.externalDevice != nullptr) {
            device_ = config.externalDevice;
            queue_ = config.externalQueue;
            if (!queue_ && procs_.DeviceGetQueue) {
                queue_ = procs_.DeviceGetQueue(device_);
            }
            ownsDevice_ = false;
        } else {
            if (procs_.CreateInstance) {
                instance_ = procs_.CreateInstance(nullptr);
            }
            if (procs_.AdapterRequestDevice) {
                struct ReqResult {
                    AeroWGPUDevice dev = nullptr;
                    bool done = false;
                } reqRes{};
                procs_.AdapterRequestDevice(
                    nullptr,
                    nullptr,
                    [](std::uint32_t status, AeroWGPUDevice dev, const char*, void* ud) {
                        auto* r = static_cast<ReqResult*>(ud);
                        if (r) {
                            r->dev = (status == 0u) ? dev : nullptr;
                            r->done = true;
                        }
                    },
                    &reqRes);
                if (reqRes.done && reqRes.dev != nullptr) {
                    device_ = reqRes.dev;
                    ownsDevice_ = true;
                }
            }
            if (device_ != nullptr && procs_.DeviceGetQueue) {
                queue_ = procs_.DeviceGetQueue(device_);
            }
        }

        if (!device_ || !queue_ || !procs_.DeviceCreateBuffer || !procs_.DeviceCreateTexture ||
            !procs_.DeviceCreateShaderModule || !procs_.DeviceCreateBindGroupLayout ||
            !procs_.DeviceCreatePipelineLayout || !procs_.DeviceCreateBindGroup ||
            !procs_.DeviceCreateRenderPipeline || !procs_.DeviceCreateCommandEncoder ||
            !procs_.QueueWriteBuffer || !procs_.QueueWriteTexture || !procs_.QueueSubmit) {
            diagnostics_ = "WebGPU device/queue or required WebGpuProcTable functions are unavailable.";
            ShutdownLocked();
            return false;
        }

        if (!CreateLayoutsAndStaticResourcesLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateUploadRingLocked()) {
            ShutdownLocked();
            return false;
        }

        const std::uint32_t whitePx = 0xFFFFFFFFu;
        TextureDesc whiteDesc{};
        whiteDesc.width = 1u;
        whiteDesc.height = 1u;
        whiteDesc.mipLevels = 1u;
        whiteDesc.format = TextureFormat::RGBA8_UNORM;
        whiteDesc.debugName = "AeroWebGpuFallbackWhite";
        if (!CreateTextureInternalLocked(whiteDesc, &whitePx, fallbackWhiteTex_)) {
            diagnostics_ = "Failed to create fallback white WebGPU texture.";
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
        caps_.supportsPersistentMap = false;
        caps_.supportsBc1To3 = config.supportsCompressedBc;
        caps_.supportsBc4To5 = config.supportsCompressedBc;
        caps_.supportsBc6To7 = config.supportsCompressedBc;
        caps_.supportsAstc = config.supportsCompressedAstc;
        caps_.supportsCustomShaders = true;
        caps_.supportsGpuVectorStencil = true;
        caps_.requiresGrayscaleSdfText = false;
        caps_.maxFramesInFlight = kFrameSlotCount;
        caps_.maxTextureSize = std::clamp(config.maxTextureSize, 1024u, 8192u);

        initialized_ = true;
        diagnostics_ = "WebGpuRenderDevice initialized.";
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

        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }
        activeRtStack_.clear();
        if (activeCommandEncoder_) {
            AeroWGPUCommandBuffer leftover = procs_.CommandEncoderFinish
                ? procs_.CommandEncoderFinish(activeCommandEncoder_, nullptr)
                : nullptr;
            if (leftover && procs_.CommandBufferRelease) procs_.CommandBufferRelease(leftover);
            if (procs_.CommandEncoderRelease) procs_.CommandEncoderRelease(activeCommandEncoder_);
            activeCommandEncoder_ = nullptr;
        }

        currentFrameNumber_ = (frameNumber > currentFrameNumber_) ? frameNumber : (currentFrameNumber_ + 1u);
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        FrameSlotData& slot = slots_[activeSlot_];

        for (AeroWGPUBindGroup bg : slot.retiredBindGroups) {
            if (bg && procs_.BindGroupRelease) procs_.BindGroupRelease(bg);
        }
        slot.retiredBindGroups.clear();
        for (AeroWGPUBuffer buf : slot.retiredBuffers) {
            if (buf) {
                if (procs_.BufferDestroy) procs_.BufferDestroy(buf);
                if (procs_.BufferRelease) procs_.BufferRelease(buf);
            }
        }
        slot.retiredBuffers.clear();

        slot.vertexBytesUsed = 0u;
        slot.pendingVertexStart = 0u;
        slot.vertexMapped = false;
        slot.clipWFloatsUsed = 0u;
        slot.pendingClipWStartFloats = 0u;
        slot.clipWMapped = false;
        slot.dynIndicesUsed = 0u;
        slot.pendingDynIndexStart = 0u;
        slot.dynIndexMapped = false;
        slot.uniformBytesUsed = 0u;
        slot.vertexStaging.clear();
        slot.clipWStaging.clear();
        slot.dynIndexStaging.clear();
        slot.uniformStaging.clear();

        if (!activeCommandEncoder_ && procs_.DeviceCreateCommandEncoder) {
            activeCommandEncoder_ = procs_.DeviceCreateCommandEncoder(device_, nullptr);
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

        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.vertexBytesUsed + 15u) & ~std::size_t{15u};
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        const std::size_t needed = alignedOff + alignedBytes;

        if (needed > slot.vertexCapacityBytes) {
            const std::size_t newCap = std::max(needed, std::max<std::size_t>(64u * 1024u, slot.vertexCapacityBytes * 2u));
            if (!ResizeVertexBufferLocked(slot, newCap)) return nullptr;
        }
        if (slot.vertexStaging.size() < needed) {
            slot.vertexStaging.resize(needed, 0u);
        }
        slot.pendingVertexStart = std::min(slot.pendingVertexStart, alignedOff);
        slot.vertexBytesUsed = needed;
        slot.vertexMapped = true;
        outByteOffset = alignedOff;
        return slot.vertexStaging.data() + alignedOff;
    }

    void UnmapVertices() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        FrameSlotData& slot = slots_[activeSlot_];
        if (slot.vertexMapped && slot.vertexBytesUsed > slot.pendingVertexStart && slot.vertexBuffer) {
            const std::size_t sz = slot.vertexBytesUsed - slot.pendingVertexStart;
            procs_.QueueWriteBuffer(
                queue_,
                slot.vertexBuffer,
                slot.pendingVertexStart,
                slot.vertexStaging.data() + slot.pendingVertexStart,
                sz);
            slot.pendingVertexStart = slot.vertexBytesUsed;
        }
        slot.vertexMapped = false;
    }

    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outFloatOffset = 0u;
        if (!initialized_ || floatCount == 0u) return nullptr;

        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.clipWFloatsUsed + 3u) & ~std::size_t{3u};
        const std::size_t alignedCount = (floatCount + 3u) & ~std::size_t{3u};
        const std::size_t neededFloats = alignedOff + alignedCount;
        const std::size_t neededBytes = neededFloats * kClipWStrideBytes;

        if (neededBytes > slot.clipWCapacityBytes) {
            const std::size_t newCap = std::max(neededBytes, std::max<std::size_t>(16u * 1024u, slot.clipWCapacityBytes * 2u));
            if (!ResizeClipWBufferLocked(slot, newCap)) return nullptr;
        }
        if (slot.clipWStaging.size() < neededFloats) {
            slot.clipWStaging.resize(neededFloats, 1.0f);
        }
        slot.pendingClipWStartFloats = std::min(slot.pendingClipWStartFloats, alignedOff);
        slot.clipWFloatsUsed = neededFloats;
        slot.clipWMapped = true;
        outFloatOffset = alignedOff;
        return slot.clipWStaging.data() + alignedOff;
    }

    void UnmapClipW() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        FrameSlotData& slot = slots_[activeSlot_];
        if (slot.clipWMapped && slot.clipWFloatsUsed > slot.pendingClipWStartFloats && slot.clipWBuffer) {
            const std::size_t byteOff = slot.pendingClipWStartFloats * kClipWStrideBytes;
            const std::size_t byteSz = (slot.clipWFloatsUsed - slot.pendingClipWStartFloats) * kClipWStrideBytes;
            procs_.QueueWriteBuffer(
                queue_,
                slot.clipWBuffer,
                byteOff,
                slot.clipWStaging.data() + slot.pendingClipWStartFloats,
                byteSz);
            slot.pendingClipWStartFloats = slot.clipWFloatsUsed;
        }
        slot.clipWMapped = false;
    }

    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outIndexOffset = 0u;
        if (!initialized_ || indexCount == 0u) return nullptr;

        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t alignedOff = (slot.dynIndicesUsed + 3u) & ~std::size_t{3u};
        const std::size_t alignedCount = (indexCount + 3u) & ~std::size_t{3u};
        const std::size_t neededIndices = alignedOff + alignedCount;
        const std::size_t neededBytes = neededIndices * sizeof(std::uint16_t);

        if (neededBytes > slot.dynIndexCapacityBytes) {
            const std::size_t newCap = std::max(neededBytes, std::max<std::size_t>(16u * 1024u, slot.dynIndexCapacityBytes * 2u));
            if (!ResizeDynIndexBufferLocked(slot, newCap)) return nullptr;
        }
        if (slot.dynIndexStaging.size() < neededIndices) {
            slot.dynIndexStaging.resize(neededIndices, 0u);
        }
        slot.pendingDynIndexStart = std::min(slot.pendingDynIndexStart, alignedOff);
        slot.dynIndicesUsed = neededIndices;
        slot.dynIndexMapped = true;
        outIndexOffset = alignedOff;
        return slot.dynIndexStaging.data() + alignedOff;
    }

    void UnmapDynamicIndices() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        FrameSlotData& slot = slots_[activeSlot_];
        if (slot.dynIndexMapped && slot.dynIndicesUsed > slot.pendingDynIndexStart && slot.dynIndexBuffer) {
            const std::size_t byteOff = slot.pendingDynIndexStart * sizeof(std::uint16_t);
            const std::size_t byteSz = (slot.dynIndicesUsed - slot.pendingDynIndexStart) * sizeof(std::uint16_t);
            procs_.QueueWriteBuffer(
                queue_,
                slot.dynIndexBuffer,
                byteOff,
                slot.dynIndexStaging.data() + slot.pendingDynIndexStart,
                byteSz);
            slot.pendingDynIndexStart = slot.dynIndicesUsed;
        }
        slot.dynIndexMapped = false;
    }

    void EndFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }
        activeRtStack_.clear();
        if (activeCommandEncoder_) {
            AeroWGPUCommandBuffer cb = procs_.CommandEncoderFinish
                ? procs_.CommandEncoderFinish(activeCommandEncoder_, nullptr)
                : nullptr;
            if (procs_.CommandEncoderRelease) procs_.CommandEncoderRelease(activeCommandEncoder_);
            activeCommandEncoder_ = nullptr;
            if (cb) {
                procs_.QueueSubmit(queue_, 1u, &cb);
                if (procs_.CommandBufferRelease) procs_.CommandBufferRelease(cb);
            }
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
        if (IsCompressedTextureFormat(fmt)) {
            if ((region.x % blockExt) != 0u || (region.y % blockExt) != 0u) return;
        }
        const std::uint32_t bx = 1u + (copyW - 1u) / blockExt;
        const std::uint32_t by = 1u + (copyH - 1u) / blockExt;
        const std::uint32_t effectivePitch = (rowPitch > 0u) ? rowPitch : (bx * unitBytes);
        const std::size_t uploadBytes = static_cast<std::size_t>(effectivePitch) * by;

        AeroWGPUImageCopyTexture dst{};
        dst.texture = slot->texture;
        dst.mipLevel = 0u;
        dst.origin = {region.x, region.y, 0u};

        AeroWGPUTextureDataLayout layout{};
        layout.offset = 0u;
        layout.bytesPerRow = effectivePitch;
        layout.rowsPerImage = by;

        AeroWGPUExtent3D writeSize{copyW, copyH, 1u};
        procs_.QueueWriteTexture(queue_, &dst, data, uploadBytes, &layout, &writeSize);
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !externalTex.IsValid()) return TextureHandle::Invalid();
        if (externalTex.backend != BackendKind::WebGPU &&
            externalTex.backend != BackendKind::CustomEngine) {
            return TextureHandle::Invalid();
        }
        if (externalTex.width == 0u || externalTex.height == 0u) return TextureHandle::Invalid();

        auto extView = reinterpret_cast<AeroWGPUTextureView>(externalTex.primary);
        auto extTex = reinterpret_cast<AeroWGPUTexture>(static_cast<std::uintptr_t>(externalTex.descriptor));
        if (!extView && !extTex) return TextureHandle::Invalid();
        if (!extView && extTex && procs_.TextureCreateView) {
            AeroWGPUTextureViewDescriptor vd{};
            vd.format = ToWgpuTextureFormat(externalTex.format);
            vd.dimension = AeroWGPUTextureViewDimension_2D;
            vd.mipLevelCount = 1u;
            vd.arrayLayerCount = 1u;
            extView = procs_.TextureCreateView(extTex, &vd);
        }

        const std::uint32_t idx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[idx0];
        slot.alive = true;
        slot.isExternal = true;
        slot.isRenderTarget = false;
        slot.ownsTexture = false;
        slot.ownsViews = (externalTex.primary == 0u && extView != nullptr);
        slot.texture = extTex;
        slot.viewUnorm = extView;
        slot.viewSrgb = externalTex.isSrgb ? extView : nullptr;
        slot.wgpuFormat = ToWgpuTextureFormat(externalTex.format);
        slot.desc = TextureDesc{};
        slot.desc.width = externalTex.width;
        slot.desc.height = externalTex.height;
        slot.desc.mipLevels = std::max<std::uint16_t>(1u, externalTex.mipLevels);
        slot.desc.format = (externalTex.format != TextureFormat::Unknown)
            ? externalTex.format
            : FromWgpuTextureFormat(slot.wgpuFormat);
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
            auto extView = static_cast<AeroWGPUTextureView>(desc.nativeTargetView);
            if (!extView) return RenderTargetHandle::Invalid();
            std::uint32_t fmt = ToWgpuTextureFormat(desc.format);
            if (fmt == AeroWGPUTextureFormat_Undefined) fmt = config_.defaultSwapChainFormat;

            const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
            RenderTargetSlot& rt = renderTargets_[rtIdx0];
            rt.alive = true;
            rt.isExternalBackbuffer = true;
            rt.desc = desc;
            rt.wgpuFormat = fmt;
            rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
            rt.extView = extView;
            rt.colorTexture = TextureHandle::Invalid();
            return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
        }

        const std::uint32_t wgpuFmt = ToWgpuTextureFormat(desc.format);
        if (wgpuFmt == AeroWGPUTextureFormat_Undefined || IsCompressedTextureFormat(desc.format)) {
            return RenderTargetHandle::Invalid();
        }

        AeroWGPUTextureDescriptor td{};
        td.label = desc.debugName;
        td.usage = AeroWGPUTextureUsage_RenderAttachment | AeroWGPUTextureUsage_TextureBinding |
                   AeroWGPUTextureUsage_CopySrc | AeroWGPUTextureUsage_CopyDst;
        td.size = {desc.width, desc.height, 1u};
        td.format = wgpuFmt;
        td.mipLevelCount = 1u;
        td.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        AeroWGPUTexture tex = procs_.DeviceCreateTexture(device_, &td);
        if (!tex) return RenderTargetHandle::Invalid();

        AeroWGPUTextureViewDescriptor vd{};
        vd.format = wgpuFmt;
        vd.dimension = AeroWGPUTextureViewDimension_2D;
        vd.mipLevelCount = 1u;
        vd.arrayLayerCount = 1u;
        AeroWGPUTextureView view = procs_.TextureCreateView ? procs_.TextureCreateView(tex, &vd) : nullptr;
        if (!view) {
            if (procs_.TextureDestroy) procs_.TextureDestroy(tex);
            if (procs_.TextureRelease) procs_.TextureRelease(tex);
            return RenderTargetHandle::Invalid();
        }

        const std::uint32_t texIdx0 = AllocateTextureSlotLocked();
        TextureSlot& tSlot = textures_[texIdx0];
        tSlot.alive = true;
        tSlot.isExternal = false;
        tSlot.isRenderTarget = true;
        tSlot.ownsTexture = true;
        tSlot.ownsViews = true;
        tSlot.texture = tex;
        tSlot.viewUnorm = view;
        tSlot.viewSrgb = nullptr;
        tSlot.wgpuFormat = wgpuFmt;
        tSlot.desc = TextureDesc{};
        tSlot.desc.width = desc.width;
        tSlot.desc.height = desc.height;
        tSlot.desc.mipLevels = 1u;
        tSlot.desc.format = desc.format;
        tSlot.desc.isDynamic = true;
        tSlot.desc.isSrgb = IsSrgbTextureFormat(desc.format);
        const TextureHandle texHandle{MakeHandleId(texIdx0 + 1u, tSlot.generation)};

        AeroWGPUTexture dsTex = nullptr;
        AeroWGPUTextureView dsView = nullptr;
        if (desc.needStencil) {
            AeroWGPUTextureDescriptor dsd{};
            dsd.label = "AeroWebGpuStencilRT";
            dsd.usage = AeroWGPUTextureUsage_RenderAttachment;
            dsd.size = {desc.width, desc.height, 1u};
            dsd.format = AeroWGPUTextureFormat_Depth24PlusStencil8;
            dsd.mipLevelCount = 1u;
            dsd.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
            dsTex = procs_.DeviceCreateTexture(device_, &dsd);
            if (dsTex && procs_.TextureCreateView) {
                AeroWGPUTextureViewDescriptor dsvd{};
                dsvd.format = AeroWGPUTextureFormat_Depth24PlusStencil8;
                dsvd.dimension = AeroWGPUTextureViewDimension_2D;
                dsvd.mipLevelCount = 1u;
                dsvd.arrayLayerCount = 1u;
                dsView = procs_.TextureCreateView(dsTex, &dsvd);
            }
            if (!dsView && dsTex) {
                if (procs_.TextureDestroy) procs_.TextureDestroy(dsTex);
                if (procs_.TextureRelease) procs_.TextureRelease(dsTex);
                dsTex = nullptr;
            }
        }

        const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
        RenderTargetSlot& rt = renderTargets_[rtIdx0];
        rt.alive = true;
        rt.isExternalBackbuffer = false;
        rt.desc = desc;
        rt.wgpuFormat = wgpuFmt;
        rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        rt.extView = nullptr;
        rt.dsTexture = dsTex;
        rt.dsView = dsView;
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
            slot.extView = nullptr;
            if (slot.dsView && procs_.TextureViewRelease) procs_.TextureViewRelease(slot.dsView);
            if (slot.dsTexture) {
                if (procs_.TextureDestroy) procs_.TextureDestroy(slot.dsTexture);
                if (procs_.TextureRelease) procs_.TextureRelease(slot.dsTexture);
            }
            slot.dsView = nullptr;
            slot.dsTexture = nullptr;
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
        if (pkg.backend != BackendKind::WebGPU &&
            !(pkg.backend == BackendKind::CustomEngine && pkg.nativePipelineOrShader != nullptr)) {
            diagnostics_ = "WebGpuRenderDevice only accepts BackendKind::WebGPU WGSL shaders.";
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
        slot.nativePipeline = nullptr;
        slot.vsModule = nullptr;
        slot.psModule = nullptr;
        slot.entryPoint = (pkg.entryPoint && pkg.entryPoint[0] != '\0') ? pkg.entryPoint : "CustomBrushMain";
        slot.userParamBytes = std::min<std::uint32_t>(pkg.userParamBytes, kMaxCustomShaderUserParamBytes);
        slot.customTextureSlots = std::min<std::uint32_t>(pkg.customTextureSlots, kMaxCustomShaderTextureSlots);

        if (pkg.nativePipelineOrShader != nullptr && pkg.pixelBytecode == nullptr) {
            slot.nativePipeline = static_cast<AeroWGPURenderPipeline>(pkg.nativePipelineOrShader);
            return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
        }

        CustomShaderPackage resolved = pkg;
        std::string entryStorage;
        if (pkg.vertexBytecode == nullptr && pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize >= 4u) {
            std::uint32_t magic = 0u;
            std::memcpy(&magic, pkg.pixelBytecode, sizeof(magic));
            if (magic == kAshaderMagic) {
                if (!ParseAshaderPackage(pkg.pixelBytecode, pkg.pixelBytecodeSize, BackendKind::WebGPU, resolved, &entryStorage, &err)) {
                    slot.alive = false;
                    diagnostics_ = err;
                    return CustomShaderHandle::Invalid();
                }
                if (!HasAshaderTargetBlob(pkg.pixelBytecode, pkg.pixelBytecodeSize, ShaderTargetFormat::Wgsl, ShaderStage::Pixel)) {
                    slot.alive = false;
                    diagnostics_ = "WebGpuRenderDevice requires WGSL shader blob in .ashader container.";
                    return CustomShaderHandle::Invalid();
                }
                if (!entryStorage.empty()) slot.entryPoint = entryStorage;
                slot.userParamBytes = std::min<std::uint32_t>(resolved.userParamBytes, kMaxCustomShaderUserParamBytes);
                slot.customTextureSlots = std::min<std::uint32_t>(resolved.customTextureSlots, kMaxCustomShaderTextureSlots);
            }
        }

        if (!IsValidWgslSource(resolved.pixelBytecode, resolved.pixelBytecodeSize, true)) {
            slot.alive = false;
            diagnostics_ = "CustomShaderPackage requires valid WGSL fragment shader source.";
            return CustomShaderHandle::Invalid();
        }
        if (resolved.vertexBytecode && resolved.vertexBytecodeSize > 0u &&
            !IsValidWgslSource(resolved.vertexBytecode, resolved.vertexBytecodeSize, false)) {
            slot.alive = false;
            diagnostics_ = "CustomShaderPackage requires valid WGSL vertex shader source.";
            return CustomShaderHandle::Invalid();
        }

        const std::string psSrc(static_cast<const char*>(resolved.pixelBytecode), resolved.pixelBytecodeSize);
        slot.psModule = CreateWgslShaderModuleLocked("AeroCustomPS", psSrc.c_str());
        if (resolved.vertexBytecode && resolved.vertexBytecodeSize > 0u) {
            const std::string vsSrc(static_cast<const char*>(resolved.vertexBytecode), resolved.vertexBytecodeSize);
            slot.vsModule = CreateWgslShaderModuleLocked("AeroCustomVS", vsSrc.c_str());
        } else {
            const ShaderBlobView plsVs = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, ShaderTargetFormat::Wgsl, ShaderStage::Vertex);
            if (plsVs.IsValid()) {
                const std::string vsSrc(static_cast<const char*>(plsVs.data), plsVs.size);
                slot.vsModule = CreateWgslShaderModuleLocked("AeroPlasmaVS", vsSrc.c_str());
            }
        }
        if (!slot.vsModule || !slot.psModule) {
            if (slot.vsModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(slot.vsModule);
            if (slot.psModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(slot.psModule);
            slot.vsModule = nullptr;
            slot.psModule = nullptr;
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
            if (it->first.customShaderId == handle.id) {
                if (it->second && procs_.RenderPipelineRelease) procs_.RenderPipelineRelease(it->second);
                it = psoCache_.erase(it);
            } else {
                ++it;
            }
        }
        if (slot.vsModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(slot.vsModule);
        if (slot.psModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(slot.psModule);
        slot.vsModule = nullptr;
        slot.psModule = nullptr;
        slot.nativePipeline = nullptr;
        slot.alive = false;
        slot.generation += 1u;
    }

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!rtSlot) return;

        AeroWGPUTextureView view = rtSlot->extView;
        if (!view && rtSlot->colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(rtSlot->colorTexture);
            view = t ? t->viewUnorm : nullptr;
        }
        if (!view) return;

        AeroWGPUCommandEncoder enc = ResolveEncoderLocked(ctx);
        if (!enc) return;

        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }

        AeroWGPURenderPassColorAttachment ca{};
        ca.view = view;
        ca.loadOp = clear.clearColor ? AeroWGPULoadOp_Clear : AeroWGPULoadOp_Load;
        ca.storeOp = AeroWGPUStoreOp_Store;
        ca.clearValue = {clear.color.r, clear.color.g, clear.color.b, clear.color.a};

        AeroWGPURenderPassDepthStencilAttachment dsa{};
        if (rtSlot->dsView) {
            dsa.view = rtSlot->dsView;
            dsa.depthLoadOp = AeroWGPULoadOp_Clear;
            dsa.depthStoreOp = AeroWGPUStoreOp_Discard;
            dsa.depthClearValue = 1.0f;
            dsa.stencilLoadOp = clear.clearStencil ? AeroWGPULoadOp_Clear : AeroWGPULoadOp_Load;
            dsa.stencilStoreOp = AeroWGPUStoreOp_Store;
            dsa.stencilClearValue = 0u;
        }

        AeroWGPURenderPassDescriptor rpd{};
        rpd.label = rtSlot->desc.debugName;
        rpd.colorAttachmentCount = 1u;
        rpd.colorAttachments = &ca;
        rpd.depthStencilAttachment = rtSlot->dsView ? &dsa : nullptr;

        activeRenderPass_ = procs_.CommandEncoderBeginRenderPass(enc, &rpd);
        activeRtStack_.push_back(rt);
    }

    void EndOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }
        for (auto it = activeRtStack_.rbegin(); it != activeRtStack_.rend(); ++it) {
            if (*it == rt) {
                activeRtStack_.erase(std::next(it).base());
                break;
            }
        }
        if (!activeRtStack_.empty()) {
            AeroWGPUCommandEncoder enc = ResolveEncoderLocked(ctx);
            const RenderTargetSlot* top = FindRenderTargetLocked(activeRtStack_.back());
            if (enc && top) {
                AeroWGPUTextureView view = top->extView;
                if (!view && top->colorTexture.IsValid()) {
                    const TextureSlot* t = FindTextureLocked(top->colorTexture);
                    view = t ? t->viewUnorm : nullptr;
                }
                if (view) {
                    AeroWGPURenderPassColorAttachment ca{};
                    ca.view = view;
                    ca.loadOp = AeroWGPULoadOp_Load;
                    ca.storeOp = AeroWGPUStoreOp_Store;
                    AeroWGPURenderPassDepthStencilAttachment dsa{};
                    if (top->dsView) {
                        dsa.view = top->dsView;
                        dsa.depthLoadOp = AeroWGPULoadOp_Load;
                        dsa.depthStoreOp = AeroWGPUStoreOp_Store;
                        dsa.stencilLoadOp = AeroWGPULoadOp_Load;
                        dsa.stencilStoreOp = AeroWGPUStoreOp_Store;
                    }
                    AeroWGPURenderPassDescriptor rpd{};
                    rpd.colorAttachmentCount = 1u;
                    rpd.colorAttachments = &ca;
                    rpd.depthStencilAttachment = top->dsView ? &dsa : nullptr;
                    activeRenderPass_ = procs_.CommandEncoderBeginRenderPass(enc, &rpd);
                }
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
        RenderTargetSlot* dstSlot = FindRenderTargetMutableLocked(dstRt);
        if (!srcSlot || !srcSlot->texture || !dstSlot || dstSlot->desc.width == 0u || dstSlot->desc.height == 0u) {
            return;
        }

        const std::uint32_t sx0 = std::min(srcRect.x, srcSlot->desc.width);
        const std::uint32_t sy0 = std::min(srcRect.y, srcSlot->desc.height);
        const std::uint32_t sx1 = std::min(srcRect.x + srcRect.width, srcSlot->desc.width);
        const std::uint32_t sy1 = std::min(srcRect.y + srcRect.height, srcSlot->desc.height);
        const std::uint32_t copyW = std::min(sx1 > sx0 ? (sx1 - sx0) : 0u, dstSlot->desc.width);
        const std::uint32_t copyH = std::min(sy1 > sy0 ? (sy1 - sy0) : 0u, dstSlot->desc.height);
        if (copyW == 0u || copyH == 0u) return;

        AeroWGPUCommandEncoder enc = ResolveEncoderLocked(ctx);
        if (!enc) return;

        const bool wasPassOpen = (activeRenderPass_ != nullptr);
        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }

        const TextureSlot* dstTexSlot = dstSlot->colorTexture.IsValid() ? FindTextureLocked(dstSlot->colorTexture) : nullptr;
        if (!dstSlot->isExternalBackbuffer &&
            dstTexSlot && dstTexSlot->texture &&
            dstTexSlot->texture != srcSlot->texture &&
            AreWgpuFormatsCopyCompatible(srcSlot->wgpuFormat, dstSlot->wgpuFormat) &&
            procs_.CommandEncoderCopyTextureToTexture) {
            AeroWGPUImageCopyTexture srcCopy{};
            srcCopy.texture = srcSlot->texture;
            srcCopy.origin = {sx0, sy0, 0u};
            AeroWGPUImageCopyTexture dstCopy{};
            dstCopy.texture = dstTexSlot->texture;
            dstCopy.origin = {0u, 0u, 0u};
            AeroWGPUExtent3D ext{copyW, copyH, 1u};
            procs_.CommandEncoderCopyTextureToTexture(enc, &srcCopy, &dstCopy, &ext);
        } else if (!(dstTexSlot && dstTexSlot->texture == srcSlot->texture)) {
            // Fallback: mode-0 EffectPostProcess textured-quad draw pass into dstRt
            AeroWGPUTextureView dstView = dstSlot->extView;
            if (!dstView && dstTexSlot) {
                dstView = dstTexSlot->viewUnorm;
            }
            AeroWGPUTextureView srcView = srcSlot->viewUnorm ? srcSlot->viewUnorm : srcSlot->viewSrgb;
            if (dstView && srcView && EnsureQuadIndexCapacityLocked(1u)) {
                const float dw = static_cast<float>(dstSlot->desc.width);
                const float dh = static_cast<float>(dstSlot->desc.height);
                const float srcW = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->desc.width));
                const float srcH = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->desc.height));
                const float u0 = static_cast<float>(sx0) / srcW;
                const float v0 = static_cast<float>(sy0) / srcH;
                const float u1 = static_cast<float>(sx0 + copyW) / srcW;
                const float v1 = static_cast<float>(sy0 + copyH) / srcH;

                const std::uint16_t prim = static_cast<std::uint16_t>(AeroPrimType::TexturedQuad);
                const std::array<AeroVertex, 4> quad{
                    AeroVertex{0.0f, 0.0f, u0, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                    AeroVertex{dw,   0.0f, u1, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                    AeroVertex{dw,   dh,   u1, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                    AeroVertex{0.0f, dh,   u0, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                };

                FrameSlotData& slot = slots_[activeSlot_];
                std::size_t vOff = 0u;
                AeroGlobalsUbo globals{};
                globals.viewportSize[0] = dw;
                globals.viewportSize[1] = dh;
                globals.outputEncoding = static_cast<std::uint32_t>(dstSlot->desc.outputEncoding);
                globals.paperWhiteNits = dstSlot->desc.paperWhiteNits;
                globals.maxLuminanceNits = 1000.0f;
                globals.globalFlags = 4u;

                WebGpuEffectParamsUbo ep{};
                ep.effectMode = 0;
                ep.effectParams[0] = 1.0f;
                ep.effectParams[1] = 1.0f;
                ep.effectUvMin[0] = u0;
                ep.effectUvMin[1] = v0;
                ep.effectUvMax[0] = u1;
                ep.effectUvMax[1] = v1;

                PsoKey pk{};
                pk.pipeline = static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess);
                pk.colorFormat = dstSlot->wgpuFormat;
                pk.blendMode = static_cast<std::uint8_t>(InternalBlendMode::Opaque);
                pk.hasPerspective3D = false;
                pk.sampleCount = dstSlot->sampleCount;
                AeroWGPURenderPipeline pso = GetOrCreatePipelineLocked(pk);

                std::uint32_t b0DynOff = 0u;
                std::uint32_t b1DynOff = 0u;
                AeroWGPUSampler s0 = GetOrCreateSamplerLocked(srcSlot->desc.sampler);
                if (!s0) s0 = defaultSampler_;
                if (pso &&
                    AllocateVertexSliceLocked(slot, quad.data(), sizeof(quad), vOff) &&
                    AllocateUniformSliceLocked(slot, &globals, sizeof(globals), b0DynOff) &&
                    AllocateUniformSliceLocked(slot, &ep, sizeof(ep), b1DynOff)) {
                    AeroWGPUBindGroup bg = GetOrCreateBindGroupLocked(slot, true, srcView, srcView, s0, s0);
                    if (bg) {
                        AeroWGPURenderPassColorAttachment ca{};
                        ca.view = dstView;
                        ca.loadOp = AeroWGPULoadOp_Clear;
                        ca.storeOp = AeroWGPUStoreOp_Store;
                        ca.clearValue = {0.0, 0.0, 0.0, 0.0};
                        AeroWGPURenderPassDescriptor rpd{};
                        rpd.label = "AeroCopyBackdropFallback";
                        rpd.colorAttachmentCount = 1u;
                        rpd.colorAttachments = &ca;
                        AeroWGPURenderPassEncoder copyPass = procs_.CommandEncoderBeginRenderPass(enc, &rpd);
                        if (copyPass) {
                            const std::uint32_t dynOffsets[2]{b0DynOff, b1DynOff};
                            procs_.RenderPassEncoderSetPipeline(copyPass, pso);
                            procs_.RenderPassEncoderSetBindGroup(copyPass, 0u, bg, 2u, dynOffsets);
                            if (procs_.RenderPassEncoderSetViewport) {
                                procs_.RenderPassEncoderSetViewport(copyPass, 0.0f, 0.0f, dw, dh, 0.0f, 1.0f);
                            }
                            if (procs_.RenderPassEncoderSetScissorRect) {
                                procs_.RenderPassEncoderSetScissorRect(copyPass, 0u, 0u, dstSlot->desc.width, dstSlot->desc.height);
                            }
                            procs_.RenderPassEncoderSetVertexBuffer(copyPass, 0u, slot.vertexBuffer, vOff, sizeof(quad));
                            procs_.RenderPassEncoderSetVertexBuffer(copyPass, 1u, defaultClipWBuffer_, 0u, sizeof(float));
                            procs_.RenderPassEncoderSetIndexBuffer(
                                copyPass,
                                quadIb_,
                                AeroWGPUIndexFormat_Uint32,
                                0u,
                                quadIbCapacity_ * 6u * sizeof(std::uint32_t));
                            procs_.RenderPassEncoderDrawIndexed(copyPass, 6u, 1u, 0u, 0, 0u);
                            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(copyPass);
                            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(copyPass);
                        }
                    }
                }
            }
        }

        if (wasPassOpen && !activeRtStack_.empty()) {
            const RenderTargetSlot* top = FindRenderTargetLocked(activeRtStack_.back());
            if (top) {
                AeroWGPUTextureView view = top->extView;
                if (!view && top->colorTexture.IsValid()) {
                    const TextureSlot* t = FindTextureLocked(top->colorTexture);
                    view = t ? t->viewUnorm : nullptr;
                }
                if (view) {
                    AeroWGPURenderPassColorAttachment ca{};
                    ca.view = view;
                    ca.loadOp = AeroWGPULoadOp_Load;
                    ca.storeOp = AeroWGPUStoreOp_Store;
                    AeroWGPURenderPassDepthStencilAttachment dsa{};
                    if (top->dsView) {
                        dsa.view = top->dsView;
                        dsa.depthLoadOp = AeroWGPULoadOp_Load;
                        dsa.depthStoreOp = AeroWGPUStoreOp_Store;
                        dsa.stencilLoadOp = AeroWGPULoadOp_Load;
                        dsa.stencilStoreOp = AeroWGPUStoreOp_Store;
                    }
                    AeroWGPURenderPassDescriptor rpd{};
                    rpd.colorAttachmentCount = 1u;
                    rpd.colorAttachments = &ca;
                    rpd.depthStencilAttachment = top->dsView ? &dsa : nullptr;
                    activeRenderPass_ = procs_.CommandEncoderBeginRenderPass(enc, &rpd);
                }
            }
        }
    }

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) return;

        AeroWGPURenderPassEncoder pass = activeRenderPass_;
        if (!pass && ctx.backend == BackendKind::WebGPU && ctx.extraContext != nullptr) {
            pass = static_cast<AeroWGPURenderPassEncoder>(ctx.extraContext);
        }
        if (!pass) return;

        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = std::max<std::size_t>(
                (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u,
                (static_cast<std::size_t>(cmd.vertexCount) + 3u) / 4u);
            if (!EnsureQuadIndexCapacityLocked(requiredQuads)) return;
        }

        std::uint32_t targetFmt = config_.defaultSwapChainFormat;
        std::uint32_t targetSamples = 1u;
        bool targetHasStencil = false;
        if (!activeRtStack_.empty()) {
            if (const RenderTargetSlot* rt = FindRenderTargetLocked(activeRtStack_.back())) {
                targetFmt = rt->wgpuFormat;
                targetSamples = rt->sampleCount;
                targetHasStencil = (rt->dsView != nullptr);
            }
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrScRgb) {
            targetFmt = AeroWGPUTextureFormat_RGBA16Float;
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrPq10) {
            targetFmt = AeroWGPUTextureFormat_RGB10A2Unorm;
        }

        PsoKey pk{};
        pk.pipeline = static_cast<std::uint8_t>(cmd.pipeline);
        pk.customShaderId = (cmd.pipeline == RenderPipelineKind::CustomBrush) ? cmd.customShader.id : 0u;
        pk.colorFormat = targetFmt;
        pk.blendMode = static_cast<std::uint8_t>(ToInternalBlendMode(cmd.blendMode));
        pk.hasPerspective3D = cmd.hasPerspective3D;
        pk.sampleCount = targetSamples;
        pk.stencilMode = static_cast<std::uint8_t>(cmd.stencilMode);
        pk.stencilClipMask = static_cast<std::uint8_t>(cmd.stencilClipMask & 0xE0u);
        pk.hasStencilAttachment = targetHasStencil || (cmd.stencilMode != StencilBatchMode::None);
        AeroWGPURenderPipeline pipeline = GetOrCreatePipelineLocked(pk);
        if (!pipeline) return;

        FrameSlotData& slot = slots_[activeSlot_];
        if (slot.vertexBytesUsed < cmd.vertexByteOffset + cmd.vertexCount * kVertexStrideBytes) return;

        const std::uint32_t vpW = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportWidth)));
        const std::uint32_t vpH = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportHeight)));
        const float dpiScale = std::clamp(
            (std::isfinite(cmd.dpiScale) && cmd.dpiScale > 0.0f) ? cmd.dpiScale : 1.0f,
            0.25f,
            8.0f);
        const float logicalVpW = std::max(1.0f, cmd.viewportWidth / dpiScale);
        const float logicalVpH = std::max(1.0f, cmd.viewportHeight / dpiScale);

        AeroGlobalsUbo globals{};
        globals.viewportSize[0] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess) ? static_cast<float>(vpW) : logicalVpW;
        globals.viewportSize[1] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess) ? static_cast<float>(vpH) : logicalVpH;
        globals.outputEncoding = static_cast<std::uint32_t>(cmd.outputEncoding);
        globals.paperWhiteNits = cmd.paperWhiteNits;
        globals.maxLuminanceNits = 1000.0f;
        globals.globalFlags = 4u;

        std::uint32_t b0DynOff = 0u;
        if (!AllocateUniformSliceLocked(slot, &globals, sizeof(globals), b0DynOff)) return;

        std::uint32_t b1DynOff = 0u;
        const bool isEffectOrCustom = (cmd.pipeline != RenderPipelineKind::UberUi);
        if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            const EffectUniformParams& srcEp = cmd.effectParams;
            WebGpuEffectParamsUbo ep{};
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
            if (!AllocateUniformSliceLocked(slot, &ep, sizeof(ep), b1DynOff)) return;
        } else if (cmd.pipeline == RenderPipelineKind::CustomBrush) {
            std::array<std::uint8_t, kEffectUboBytes> userBuf{};
            const std::size_t copyBytes = std::min<std::size_t>(cmd.customUserParamBytes, kCustomUboBytes);
            if (copyBytes > 0u) {
                std::memcpy(userBuf.data(), cmd.customUserParams.data(), copyBytes);
            }
            if (!AllocateUniformSliceLocked(slot, userBuf.data(), userBuf.size(), b1DynOff)) return;
        }

        const TextureSlot* t0Slot = nullptr;
        const TextureSlot* t1Slot = nullptr;
        bool t0PreferSrgb = false;
        bool t1PreferSrgb = false;
        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            t0Slot = ResolveTextureOrFallbackLocked(cmd.uiAtlasTex);
            t1Slot = ResolveTextureOrFallbackLocked(cmd.imageTex);
            t1PreferSrgb = RequiresSrgbImageView(cmd.outputEncoding);
        } else {
            t0Slot = ResolveTextureOrFallbackLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackLocked(cmd.auxTex);
        }
        if (!t0Slot || !t1Slot) return;

        AeroWGPUTextureView t0View = (t0PreferSrgb && t0Slot->viewSrgb) ? t0Slot->viewSrgb : t0Slot->viewUnorm;
        AeroWGPUTextureView t1View = (t1PreferSrgb && t1Slot->viewSrgb) ? t1Slot->viewSrgb : t1Slot->viewUnorm;
        AeroWGPUSampler s0 = GetOrCreateSamplerLocked(t0Slot->desc.sampler);
        AeroWGPUSampler s1 = GetOrCreateSamplerLocked(t1Slot->desc.sampler);
        if (!s0) s0 = defaultSampler_;
        if (!s1) s1 = defaultSampler_;

        AeroWGPUBindGroup bg = GetOrCreateBindGroupLocked(slot, isEffectOrCustom, t0View, t1View, s0, s1);
        if (!bg) return;

        const std::uint32_t dynOffsets[2]{b0DynOff, b1DynOff};
        const std::size_t dynCount = isEffectOrCustom ? 2u : 1u;
        procs_.RenderPassEncoderSetPipeline(pass, pipeline);
        procs_.RenderPassEncoderSetBindGroup(pass, 0u, bg, dynCount, dynOffsets);

        if (procs_.RenderPassEncoderSetViewport) {
            procs_.RenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(vpW), static_cast<float>(vpH), 0.0f, 1.0f);
        }
        if (procs_.RenderPassEncoderSetScissorRect) {
            std::uint32_t sx = 0u, sy = 0u, sw = vpW, sh = vpH;
            if (cmd.scissorActive) {
                sx = std::min(cmd.scissorRect.x, vpW);
                sy = std::min(cmd.scissorRect.y, vpH);
                sw = std::min(cmd.scissorRect.width, vpW - sx);
                sh = std::min(cmd.scissorRect.height, vpH - sy);
            }
            procs_.RenderPassEncoderSetScissorRect(pass, sx, sy, sw, sh);
        }

        procs_.RenderPassEncoderSetVertexBuffer(
            pass,
            0u,
            slot.vertexBuffer,
            cmd.vertexByteOffset,
            cmd.vertexCount * kVertexStrideBytes);
        if (cmd.hasPerspective3D) {
            procs_.RenderPassEncoderSetVertexBuffer(
                pass,
                1u,
                slot.clipWBuffer,
                cmd.clipWFloatOffset * kClipWStrideBytes,
                cmd.vertexCount * kClipWStrideBytes);
        } else {
            procs_.RenderPassEncoderSetVertexBuffer(pass, 1u, defaultClipWBuffer_, 0u, sizeof(float));
        }
        if (cmd.stencilMode != StencilBatchMode::None && procs_.RenderPassEncoderSetStencilReference) {
            const std::uint32_t refVal = (cmd.stencilMode == StencilBatchMode::CoverAndZeroWinding ||
                                          cmd.stencilMode == StencilBatchMode::ClearClipBit)
                ? 0u
                : static_cast<std::uint32_t>(cmd.stencilClipMask & 0xE0u);
            procs_.RenderPassEncoderSetStencilReference(pass, refVal);
        }
        if (cmd.isTriangleList) {
            if (procs_.RenderPassEncoderDraw) {
                procs_.RenderPassEncoderDraw(pass, cmd.vertexCount, 1u, 0u, 0u);
            }
        } else if (cmd.isIndexedDynamicMesh) {
            if (slot.dynIndexBuffer &&
                slot.dynIndicesUsed >= cmd.dynamicIndexOffset + cmd.indexCount) {
                procs_.RenderPassEncoderSetIndexBuffer(
                    pass,
                    slot.dynIndexBuffer,
                    AeroWGPUIndexFormat_Uint16,
                    cmd.dynamicIndexOffset * sizeof(std::uint16_t),
                    cmd.indexCount * sizeof(std::uint16_t));
                procs_.RenderPassEncoderDrawIndexed(pass, cmd.indexCount, 1u, 0u, 0, 0u);
            }
        } else {
            procs_.RenderPassEncoderSetIndexBuffer(
                pass,
                quadIb_,
                AeroWGPUIndexFormat_Uint32,
                0u,
                quadIbCapacity_ * 6u * sizeof(std::uint32_t));
            procs_.RenderPassEncoderDrawIndexed(pass, cmd.indexCount, 1u, 0u, 0, 0u);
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
        if (!initialized_ || !procs_.ReadbackTextureRgba8) return false;
        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot || !rtSlot->colorTexture.IsValid()) return false;
        const TextureSlot* tSlot = FindTextureLocked(rtSlot->colorTexture);
        if (!tSlot || !tSlot->texture) return false;
        const std::uint32_t rw = (width > 0u) ? std::min(width, rtSlot->desc.width) : rtSlot->desc.width;
        const std::uint32_t rh = (height > 0u) ? std::min(height, rtSlot->desc.height) : rtSlot->desc.height;
        return procs_.ReadbackTextureRgba8(device_, tSlot->texture, rw, rh, outRgba8);
    }

    [[nodiscard]] AeroWGPUDevice NativeDevice() const noexcept { return device_; }
    [[nodiscard]] AeroWGPUQueue NativeQueue() const noexcept { return queue_; }
    [[nodiscard]] AeroWGPURenderPipeline UberPipelineHandle() const noexcept {
        for (const auto& kv : psoCache_) {
            if (kv.first.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::UberUi)) return kv.second;
        }
        return nullptr;
    }
    [[nodiscard]] AeroWGPURenderPipeline EffectPipelineHandle() const noexcept {
        for (const auto& kv : psoCache_) {
            if (kv.first.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess)) return kv.second;
        }
        return nullptr;
    }
    [[nodiscard]] AeroWGPURenderPipeline PlasmaPipelineHandle() const noexcept {
        for (const auto& kv : psoCache_) {
            if (kv.first.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::CustomBrush)) return kv.second;
        }
        return nullptr;
    }
    [[nodiscard]] AeroWGPUBindGroupLayout UberBindGroupLayoutHandle() const noexcept { return uberBgl_; }
    [[nodiscard]] AeroWGPUBindGroupLayout EffectCustomBindGroupLayoutHandle() const noexcept { return effectCustomBgl_; }
    [[nodiscard]] AeroWGPUBuffer RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
        return slots_[slotIndex % kFrameSlotCount].vertexBuffer;
    }
    [[nodiscard]] AeroWGPUBuffer RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
        return slots_[slotIndex % kFrameSlotCount].clipWBuffer;
    }
    [[nodiscard]] std::size_t PipelineCacheSize() const noexcept { return psoCache_.size(); }
    [[nodiscard]] std::size_t BindGroupCreateCount() const noexcept { return bindGroupCreateCount_; }
    [[nodiscard]] std::size_t RingGrowthCount() const noexcept { return ringGrowthCount_; }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }

private:
    struct FrameSlotData {
        AeroWGPUBuffer vertexBuffer = nullptr;
        std::size_t vertexCapacityBytes = 0u;
        std::size_t vertexBytesUsed = 0u;
        std::size_t pendingVertexStart = 0u;
        std::vector<std::uint8_t> vertexStaging;
        bool vertexMapped = false;

        AeroWGPUBuffer clipWBuffer = nullptr;
        std::size_t clipWCapacityBytes = 0u;
        std::size_t clipWFloatsUsed = 0u;
        std::size_t pendingClipWStartFloats = 0u;
        std::vector<float> clipWStaging;
        bool clipWMapped = false;

        AeroWGPUBuffer dynIndexBuffer = nullptr;
        std::size_t dynIndexCapacityBytes = 0u;
        std::size_t dynIndicesUsed = 0u;
        std::size_t pendingDynIndexStart = 0u;
        std::vector<std::uint16_t> dynIndexStaging;
        bool dynIndexMapped = false;

        AeroWGPUBuffer uniformBuffer = nullptr;
        std::size_t uniformCapacityBytes = 0u;
        std::size_t uniformBytesUsed = 0u;
        std::vector<std::uint8_t> uniformStaging;

        std::unordered_map<BindGroupCacheKey, AeroWGPUBindGroup, BindGroupCacheKeyHash> bindGroups;
        std::vector<AeroWGPUBuffer> retiredBuffers;
        std::vector<AeroWGPUBindGroup> retiredBindGroups;
    };

    struct TextureSlot {
        bool alive = false;
        bool isExternal = false;
        bool isRenderTarget = false;
        bool ownsTexture = false;
        bool ownsViews = false;
        std::uint32_t generation = 1u;
        TextureDesc desc{};
        std::uint32_t wgpuFormat = AeroWGPUTextureFormat_Undefined;
        AeroWGPUTexture texture = nullptr;
        AeroWGPUTextureView viewUnorm = nullptr;
        AeroWGPUTextureView viewSrgb = nullptr;
    };

    struct RenderTargetSlot {
        bool alive = false;
        bool isExternalBackbuffer = false;
        std::uint32_t generation = 1u;
        RenderTargetDesc desc{};
        std::uint32_t wgpuFormat = AeroWGPUTextureFormat_Undefined;
        std::uint32_t sampleCount = 1u;
        AeroWGPUTextureView extView = nullptr;
        AeroWGPUTexture dsTexture = nullptr;
        AeroWGPUTextureView dsView = nullptr;
        TextureHandle colorTexture{};
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        std::uint64_t shaderKey = 0u;
        AeroWGPURenderPipeline nativePipeline = nullptr;
        AeroWGPUShaderModule vsModule = nullptr;
        AeroWGPUShaderModule psModule = nullptr;
        std::string entryPoint = "CustomBrushMain";
        std::uint32_t userParamBytes = 0u;
        std::uint32_t customTextureSlots = 0u;
    };

    bool TryLoadNativeWebGpuLocked() {
#if defined(__EMSCRIPTEN__)
        return true;
#else
#if defined(_WIN32)
        const char* libs[] = {"webgpu_dawn.dll", "wgpu_native.dll"};
        for (const char* name : libs) {
            nativeModule_ = LoadLibraryA(name);
            if (nativeModule_) {
                if (std::strstr(name, "dawn") != nullptr) dialect_ = WebGpuAbiDialect::DawnV2;
                break;
            }
        }
        auto loadSym = [&](const char* sym) -> void* {
            return nativeModule_ ? reinterpret_cast<void*>(GetProcAddress(nativeModule_, sym)) : nullptr;
        };
#else
        const char* libs[] = {"libwebgpu_dawn.so", "libwgpu_native.so", "libwebgpu_dawn.dylib", "libwgpu_native.dylib"};
        for (const char* name : libs) {
            nativeModule_ = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (nativeModule_) {
                if (std::strstr(name, "dawn") != nullptr) dialect_ = WebGpuAbiDialect::DawnV2;
                break;
            }
        }
        auto loadSym = [&](const char* sym) -> void* {
            return nativeModule_ ? dlsym(nativeModule_, sym) : nullptr;
        };
#endif
        if (!nativeModule_) return false;
        procs_.CreateInstance = reinterpret_cast<decltype(procs_.CreateInstance)>(loadSym("wgpuCreateInstance"));
        procs_.InstanceProcessEvents = reinterpret_cast<decltype(procs_.InstanceProcessEvents)>(loadSym("wgpuInstanceProcessEvents"));
        procs_.InstanceRelease = reinterpret_cast<decltype(procs_.InstanceRelease)>(loadSym("wgpuInstanceRelease"));
        procs_.AdapterRequestDevice = reinterpret_cast<decltype(procs_.AdapterRequestDevice)>(loadSym("wgpuAdapterRequestDevice"));
        procs_.DeviceGetQueue = reinterpret_cast<decltype(procs_.DeviceGetQueue)>(loadSym("wgpuDeviceGetQueue"));
        procs_.DeviceCreateBuffer = reinterpret_cast<decltype(procs_.DeviceCreateBuffer)>(loadSym("wgpuDeviceCreateBuffer"));
        procs_.DeviceCreateTexture = reinterpret_cast<decltype(procs_.DeviceCreateTexture)>(loadSym("wgpuDeviceCreateTexture"));
        procs_.DeviceCreateSampler = reinterpret_cast<decltype(procs_.DeviceCreateSampler)>(loadSym("wgpuDeviceCreateSampler"));
        procs_.DeviceCreateShaderModule = reinterpret_cast<decltype(procs_.DeviceCreateShaderModule)>(loadSym("wgpuDeviceCreateShaderModule"));
        procs_.DeviceCreateBindGroupLayout = reinterpret_cast<decltype(procs_.DeviceCreateBindGroupLayout)>(loadSym("wgpuDeviceCreateBindGroupLayout"));
        procs_.DeviceCreatePipelineLayout = reinterpret_cast<decltype(procs_.DeviceCreatePipelineLayout)>(loadSym("wgpuDeviceCreatePipelineLayout"));
        procs_.DeviceCreateBindGroup = reinterpret_cast<decltype(procs_.DeviceCreateBindGroup)>(loadSym("wgpuDeviceCreateBindGroup"));
        procs_.DeviceCreateRenderPipeline = reinterpret_cast<decltype(procs_.DeviceCreateRenderPipeline)>(loadSym("wgpuDeviceCreateRenderPipeline"));
        procs_.DeviceCreateCommandEncoder = reinterpret_cast<decltype(procs_.DeviceCreateCommandEncoder)>(loadSym("wgpuDeviceCreateCommandEncoder"));
        procs_.DeviceRelease = reinterpret_cast<decltype(procs_.DeviceRelease)>(loadSym("wgpuDeviceRelease"));
        procs_.QueueWriteBuffer = reinterpret_cast<decltype(procs_.QueueWriteBuffer)>(loadSym("wgpuQueueWriteBuffer"));
        procs_.QueueWriteTexture = reinterpret_cast<decltype(procs_.QueueWriteTexture)>(loadSym("wgpuQueueWriteTexture"));
        procs_.QueueSubmit = reinterpret_cast<decltype(procs_.QueueSubmit)>(loadSym("wgpuQueueSubmit"));
        procs_.QueueRelease = reinterpret_cast<decltype(procs_.QueueRelease)>(loadSym("wgpuQueueRelease"));
        procs_.BufferDestroy = reinterpret_cast<decltype(procs_.BufferDestroy)>(loadSym("wgpuBufferDestroy"));
        procs_.BufferRelease = reinterpret_cast<decltype(procs_.BufferRelease)>(loadSym("wgpuBufferRelease"));
        procs_.TextureCreateView = reinterpret_cast<decltype(procs_.TextureCreateView)>(loadSym("wgpuTextureCreateView"));
        procs_.TextureDestroy = reinterpret_cast<decltype(procs_.TextureDestroy)>(loadSym("wgpuTextureDestroy"));
        procs_.TextureRelease = reinterpret_cast<decltype(procs_.TextureRelease)>(loadSym("wgpuTextureRelease"));
        procs_.TextureViewRelease = reinterpret_cast<decltype(procs_.TextureViewRelease)>(loadSym("wgpuTextureViewRelease"));
        procs_.SamplerRelease = reinterpret_cast<decltype(procs_.SamplerRelease)>(loadSym("wgpuSamplerRelease"));
        procs_.ShaderModuleRelease = reinterpret_cast<decltype(procs_.ShaderModuleRelease)>(loadSym("wgpuShaderModuleRelease"));
        procs_.BindGroupLayoutRelease = reinterpret_cast<decltype(procs_.BindGroupLayoutRelease)>(loadSym("wgpuBindGroupLayoutRelease"));
        procs_.PipelineLayoutRelease = reinterpret_cast<decltype(procs_.PipelineLayoutRelease)>(loadSym("wgpuPipelineLayoutRelease"));
        procs_.BindGroupRelease = reinterpret_cast<decltype(procs_.BindGroupRelease)>(loadSym("wgpuBindGroupRelease"));
        procs_.RenderPipelineRelease = reinterpret_cast<decltype(procs_.RenderPipelineRelease)>(loadSym("wgpuRenderPipelineRelease"));
        procs_.CommandEncoderBeginRenderPass = reinterpret_cast<decltype(procs_.CommandEncoderBeginRenderPass)>(loadSym("wgpuCommandEncoderBeginRenderPass"));
        procs_.CommandEncoderCopyTextureToTexture = reinterpret_cast<decltype(procs_.CommandEncoderCopyTextureToTexture)>(loadSym("wgpuCommandEncoderCopyTextureToTexture"));
        procs_.CommandEncoderFinish = reinterpret_cast<decltype(procs_.CommandEncoderFinish)>(loadSym("wgpuCommandEncoderFinish"));
        procs_.CommandEncoderRelease = reinterpret_cast<decltype(procs_.CommandEncoderRelease)>(loadSym("wgpuCommandEncoderRelease"));
        procs_.RenderPassEncoderSetPipeline = reinterpret_cast<decltype(procs_.RenderPassEncoderSetPipeline)>(loadSym("wgpuRenderPassEncoderSetPipeline"));
        procs_.RenderPassEncoderSetBindGroup = reinterpret_cast<decltype(procs_.RenderPassEncoderSetBindGroup)>(loadSym("wgpuRenderPassEncoderSetBindGroup"));
        procs_.RenderPassEncoderSetVertexBuffer = reinterpret_cast<decltype(procs_.RenderPassEncoderSetVertexBuffer)>(loadSym("wgpuRenderPassEncoderSetVertexBuffer"));
        procs_.RenderPassEncoderSetIndexBuffer = reinterpret_cast<decltype(procs_.RenderPassEncoderSetIndexBuffer)>(loadSym("wgpuRenderPassEncoderSetIndexBuffer"));
        procs_.RenderPassEncoderSetViewport = reinterpret_cast<decltype(procs_.RenderPassEncoderSetViewport)>(loadSym("wgpuRenderPassEncoderSetViewport"));
        procs_.RenderPassEncoderSetScissorRect = reinterpret_cast<decltype(procs_.RenderPassEncoderSetScissorRect)>(loadSym("wgpuRenderPassEncoderSetScissorRect"));
        procs_.RenderPassEncoderDrawIndexed = reinterpret_cast<decltype(procs_.RenderPassEncoderDrawIndexed)>(loadSym("wgpuRenderPassEncoderDrawIndexed"));
        procs_.RenderPassEncoderDraw = reinterpret_cast<decltype(procs_.RenderPassEncoderDraw)>(loadSym("wgpuRenderPassEncoderDraw"));
        procs_.RenderPassEncoderSetStencilReference = reinterpret_cast<decltype(procs_.RenderPassEncoderSetStencilReference)>(loadSym("wgpuRenderPassEncoderSetStencilReference"));
        procs_.RenderPassEncoderEnd = reinterpret_cast<decltype(procs_.RenderPassEncoderEnd)>(loadSym("wgpuRenderPassEncoderEnd"));
        procs_.RenderPassEncoderRelease = reinterpret_cast<decltype(procs_.RenderPassEncoderRelease)>(loadSym("wgpuRenderPassEncoderRelease"));
        procs_.CommandBufferRelease = reinterpret_cast<decltype(procs_.CommandBufferRelease)>(loadSym("wgpuCommandBufferRelease"));
        return procs_.DeviceCreateBuffer != nullptr;
#endif
    }

    bool CreateLayoutsAndStaticResourcesLocked() {
        AeroWGPUBindGroupLayoutEntry uberEntries[5]{};
        uberEntries[0].binding = 0u;
        uberEntries[0].visibility = AeroWGPUShaderStage_Vertex | AeroWGPUShaderStage_Fragment;
        uberEntries[0].buffer = {nullptr, AeroWGPUBufferBindingType_Uniform, kAeroWGPUTrue, kGlobalsUboBytes};
        uberEntries[1].binding = 2u;
        uberEntries[1].visibility = AeroWGPUShaderStage_Fragment;
        uberEntries[1].texture = {nullptr, AeroWGPUTextureSampleType_Float, AeroWGPUTextureViewDimension_2D, kAeroWGPUFalse};
        uberEntries[2].binding = 3u;
        uberEntries[2].visibility = AeroWGPUShaderStage_Fragment;
        uberEntries[2].texture = {nullptr, AeroWGPUTextureSampleType_Float, AeroWGPUTextureViewDimension_2D, kAeroWGPUFalse};
        uberEntries[3].binding = 4u;
        uberEntries[3].visibility = AeroWGPUShaderStage_Fragment;
        uberEntries[3].sampler = {nullptr, AeroWGPUSamplerBindingType_Filtering};
        uberEntries[4].binding = 5u;
        uberEntries[4].visibility = AeroWGPUShaderStage_Fragment;
        uberEntries[4].sampler = {nullptr, AeroWGPUSamplerBindingType_Filtering};

        AeroWGPUBindGroupLayoutDescriptor ubglDesc{nullptr, "AeroUberBGL", 5u, uberEntries};
        uberBgl_ = procs_.DeviceCreateBindGroupLayout(device_, &ubglDesc);
        if (!uberBgl_) return false;

        AeroWGPUBindGroupLayoutEntry effEntries[6]{};
        effEntries[0] = uberEntries[0];
        effEntries[1].binding = 1u;
        effEntries[1].visibility = AeroWGPUShaderStage_Vertex | AeroWGPUShaderStage_Fragment;
        effEntries[1].buffer = {nullptr, AeroWGPUBufferBindingType_Uniform, kAeroWGPUTrue, kEffectUboBytes};
        effEntries[2] = uberEntries[1];
        effEntries[3] = uberEntries[2];
        effEntries[4] = uberEntries[3];
        effEntries[5] = uberEntries[4];

        AeroWGPUBindGroupLayoutDescriptor ebglDesc{nullptr, "AeroEffectCustomBGL", 6u, effEntries};
        effectCustomBgl_ = procs_.DeviceCreateBindGroupLayout(device_, &ebglDesc);
        if (!effectCustomBgl_) return false;

        AeroWGPUPipelineLayoutDescriptor uplDesc{nullptr, "AeroUberPL", 1u, &uberBgl_};
        uberPl_ = procs_.DeviceCreatePipelineLayout(device_, &uplDesc);
        AeroWGPUPipelineLayoutDescriptor eplDesc{nullptr, "AeroEffectCustomPL", 1u, &effectCustomBgl_};
        effectCustomPl_ = procs_.DeviceCreatePipelineLayout(device_, &eplDesc);
        if (!uberPl_ || !effectCustomPl_) return false;

        defaultSampler_ = GetOrCreateSamplerLocked(SamplerDesc{});
        if (!defaultSampler_) return false;

        AeroWGPUBufferDescriptor cwDesc{nullptr, "AeroDefaultClipW", AeroWGPUBufferUsage_Vertex | AeroWGPUBufferUsage_CopyDst, sizeof(float), kAeroWGPUFalse};
        defaultClipWBuffer_ = procs_.DeviceCreateBuffer(device_, &cwDesc);
        if (!defaultClipWBuffer_) return false;
        const float one = 1.0f;
        procs_.QueueWriteBuffer(queue_, defaultClipWBuffer_, 0u, &one, sizeof(one));

        const std::size_t initQuads = std::max<std::size_t>(1024u, config_.initialQuadCapacity);
        if (!EnsureQuadIndexCapacityLocked(initQuads)) return false;

        // Pre-bake built-in WGSL modules & pre-warm default PSOs
        const BuiltinShaderId ids[3]{BuiltinShaderId::UberUi, BuiltinShaderId::EffectPostProcess, BuiltinShaderId::PlasmaBrush};
        for (std::size_t i = 0u; i < 3u; ++i) {
            const ShaderBlobView vs = GetBuiltinShaderBlob(ids[i], ShaderTargetFormat::Wgsl, ShaderStage::Vertex);
            const ShaderBlobView ps = GetBuiltinShaderBlob(ids[i], ShaderTargetFormat::Wgsl, ShaderStage::Pixel);
            if (!vs.IsValid() || !ps.IsValid()) return false;
            const std::string vsStr(static_cast<const char*>(vs.data), vs.size);
            const std::string psStr(static_cast<const char*>(ps.data), ps.size);
            builtinVsModules_[i] = CreateWgslShaderModuleLocked("AeroBuiltinVS", vsStr.c_str());
            builtinPsModules_[i] = CreateWgslShaderModuleLocked("AeroBuiltinPS", psStr.c_str());
            if (!builtinVsModules_[i] || !builtinPsModules_[i]) return false;
        }
        return true;
    }

    bool CreateUploadRingLocked() {
        const std::size_t initVertBytes = std::max<std::size_t>(64u * 1024u, config_.initialQuadCapacity * 4u * kVertexStrideBytes);
        const std::size_t initClipWBytes = std::max<std::size_t>(16u * 1024u, config_.initialQuadCapacity * 4u * kClipWStrideBytes);
        const std::size_t initUboBytes = std::max<std::size_t>(64u * 1024u, config_.uniformRingBytesPerSlot);
        for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            FrameSlotData& slot = slots_[i];
            AeroWGPUBufferDescriptor vbDesc{nullptr, "AeroRingVB", AeroWGPUBufferUsage_Vertex | AeroWGPUBufferUsage_CopyDst, initVertBytes, kAeroWGPUFalse};
            slot.vertexBuffer = procs_.DeviceCreateBuffer(device_, &vbDesc);
            slot.vertexCapacityBytes = initVertBytes;

            AeroWGPUBufferDescriptor cwDesc{nullptr, "AeroRingClipW", AeroWGPUBufferUsage_Vertex | AeroWGPUBufferUsage_CopyDst, initClipWBytes, kAeroWGPUFalse};
            slot.clipWBuffer = procs_.DeviceCreateBuffer(device_, &cwDesc);
            slot.clipWCapacityBytes = initClipWBytes;

            AeroWGPUBufferDescriptor ubDesc{nullptr, "AeroRingUBO", AeroWGPUBufferUsage_Uniform | AeroWGPUBufferUsage_CopyDst, initUboBytes, kAeroWGPUFalse};
            slot.uniformBuffer = procs_.DeviceCreateBuffer(device_, &ubDesc);
            slot.uniformCapacityBytes = initUboBytes;
            if (!slot.vertexBuffer || !slot.clipWBuffer || !slot.uniformBuffer) return false;
        }
        return true;
    }

    bool ResizeVertexBufferLocked(FrameSlotData& slot, std::size_t newCapBytes) {
        if (slot.vertexBuffer) {
            slot.retiredBuffers.push_back(slot.vertexBuffer);
            slot.vertexBuffer = nullptr;
        }
        AeroWGPUBufferDescriptor vbDesc{nullptr, "AeroRingVB_Grow", AeroWGPUBufferUsage_Vertex | AeroWGPUBufferUsage_CopyDst, newCapBytes, kAeroWGPUFalse};
        slot.vertexBuffer = procs_.DeviceCreateBuffer(device_, &vbDesc);
        if (!slot.vertexBuffer) return false;
        slot.vertexCapacityBytes = newCapBytes;
        const std::size_t committedBytes = std::min(slot.pendingVertexStart, slot.vertexStaging.size());
        if (committedBytes > 0u) {
            procs_.QueueWriteBuffer(queue_, slot.vertexBuffer, 0u, slot.vertexStaging.data(), committedBytes);
        }
        ringGrowthCount_ += 1u;
        return true;
    }

    bool ResizeClipWBufferLocked(FrameSlotData& slot, std::size_t newCapBytes) {
        if (slot.clipWBuffer) {
            slot.retiredBuffers.push_back(slot.clipWBuffer);
            slot.clipWBuffer = nullptr;
        }
        AeroWGPUBufferDescriptor cwDesc{nullptr, "AeroRingClipW_Grow", AeroWGPUBufferUsage_Vertex | AeroWGPUBufferUsage_CopyDst, newCapBytes, kAeroWGPUFalse};
        slot.clipWBuffer = procs_.DeviceCreateBuffer(device_, &cwDesc);
        if (!slot.clipWBuffer) return false;
        slot.clipWCapacityBytes = newCapBytes;
        const std::size_t committedFloats = std::min(slot.pendingClipWStartFloats, slot.clipWStaging.size());
        if (committedFloats > 0u) {
            procs_.QueueWriteBuffer(queue_, slot.clipWBuffer, 0u, slot.clipWStaging.data(), committedFloats * kClipWStrideBytes);
        }
        ringGrowthCount_ += 1u;
        return true;
    }

    bool ResizeDynIndexBufferLocked(FrameSlotData& slot, std::size_t newCapBytes) {
        if (slot.dynIndexBuffer) {
            slot.retiredBuffers.push_back(slot.dynIndexBuffer);
            slot.dynIndexBuffer = nullptr;
        }
        AeroWGPUBufferDescriptor ibDesc{nullptr, "AeroRingDynIB_Grow", AeroWGPUBufferUsage_Index | AeroWGPUBufferUsage_CopyDst, newCapBytes, kAeroWGPUFalse};
        slot.dynIndexBuffer = procs_.DeviceCreateBuffer(device_, &ibDesc);
        if (!slot.dynIndexBuffer) return false;
        slot.dynIndexCapacityBytes = newCapBytes;
        const std::size_t committed = std::min(slot.pendingDynIndexStart, slot.dynIndexStaging.size());
        if (committed > 0u) {
            procs_.QueueWriteBuffer(queue_, slot.dynIndexBuffer, 0u, slot.dynIndexStaging.data(), committed * sizeof(std::uint16_t));
        }
        ringGrowthCount_ += 1u;
        return true;
    }

    bool AllocateVertexSliceLocked(
        FrameSlotData& slot,
        const void* srcData,
        std::size_t byteCount,
        std::size_t& outByteOffset) {
        outByteOffset = 0u;
        if (!srcData || byteCount == 0u) return false;
        const std::size_t alignedOff = (slot.vertexBytesUsed + 15u) & ~std::size_t{15u};
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        const std::size_t needed = alignedOff + alignedBytes;
        if (needed > slot.vertexCapacityBytes) {
            const std::size_t newCap = std::max(needed, std::max<std::size_t>(64u * 1024u, slot.vertexCapacityBytes * 2u));
            if (!ResizeVertexBufferLocked(slot, newCap)) return false;
        }
        if (slot.vertexStaging.size() < needed) {
            slot.vertexStaging.resize(needed, 0u);
        }
        std::memcpy(slot.vertexStaging.data() + alignedOff, srcData, byteCount);
        procs_.QueueWriteBuffer(queue_, slot.vertexBuffer, alignedOff, slot.vertexStaging.data() + alignedOff, alignedBytes);
        slot.vertexBytesUsed = needed;
        if (!slot.vertexMapped) {
            slot.pendingVertexStart = needed;
        }
        outByteOffset = alignedOff;
        return true;
    }

    bool AllocateUniformSliceLocked(
        FrameSlotData& slot,
        const void* srcData,
        std::size_t srcBytes,
        std::uint32_t& outDynOffset) {
        const std::size_t alignedBytes = (srcBytes + kUniformAlignBytes - 1u) & ~(kUniformAlignBytes - 1u);
        const std::size_t off = (slot.uniformBytesUsed + kUniformAlignBytes - 1u) & ~(kUniformAlignBytes - 1u);
        if (off + alignedBytes > slot.uniformCapacityBytes) {
            const std::size_t newCap = std::max(off + alignedBytes, slot.uniformCapacityBytes * 2u);
            if (slot.uniformBuffer) {
                slot.retiredBuffers.push_back(slot.uniformBuffer);
                slot.uniformBuffer = nullptr;
            }
            AeroWGPUBufferDescriptor ubDesc{nullptr, "AeroRingUBO_Grow", AeroWGPUBufferUsage_Uniform | AeroWGPUBufferUsage_CopyDst, newCap, kAeroWGPUFalse};
            slot.uniformBuffer = procs_.DeviceCreateBuffer(device_, &ubDesc);
            if (!slot.uniformBuffer) return false;
            slot.uniformCapacityBytes = newCap;
            for (auto& kv : slot.bindGroups) {
                if (kv.second) slot.retiredBindGroups.push_back(kv.second);
            }
            slot.bindGroups.clear();
            if (slot.uniformBytesUsed > 0u && slot.uniformStaging.size() >= slot.uniformBytesUsed) {
                procs_.QueueWriteBuffer(queue_, slot.uniformBuffer, 0u, slot.uniformStaging.data(), slot.uniformBytesUsed);
            }
            ringGrowthCount_ += 1u;
        }
        if (slot.uniformStaging.size() < off + alignedBytes) {
            slot.uniformStaging.resize(off + alignedBytes, 0u);
        }
        std::uint8_t* dst = slot.uniformStaging.data() + off;
        std::memset(dst, 0, alignedBytes);
        if (srcData && srcBytes > 0u) {
            std::memcpy(dst, srcData, srcBytes);
        }
        procs_.QueueWriteBuffer(queue_, slot.uniformBuffer, off, dst, alignedBytes);
        slot.uniformBytesUsed = off + alignedBytes;
        outDynOffset = static_cast<std::uint32_t>(off);
        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t requiredQuads) {
        if (quadIb_ && requiredQuads <= quadIbCapacity_) return true;
        const std::size_t targetQuads = std::max<std::size_t>(requiredQuads, std::max<std::size_t>(1024u, quadIbCapacity_ * 2u));
        const std::size_t bytes = targetQuads * 6u * sizeof(std::uint32_t);
        AeroWGPUBufferDescriptor ibDesc{nullptr, "AeroQuadIB", AeroWGPUBufferUsage_Index | AeroWGPUBufferUsage_CopyDst, bytes, kAeroWGPUFalse};
        AeroWGPUBuffer newIb = procs_.DeviceCreateBuffer(device_, &ibDesc);
        if (!newIb) return false;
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
        procs_.QueueWriteBuffer(queue_, newIb, 0u, indices.data(), bytes);
        if (quadIb_) {
            if (activeCommandEncoder_ != nullptr) {
                slots_[activeSlot_].retiredBuffers.push_back(quadIb_);
            } else {
                if (procs_.BufferDestroy) procs_.BufferDestroy(quadIb_);
                if (procs_.BufferRelease) procs_.BufferRelease(quadIb_);
            }
        }
        quadIb_ = newIb;
        quadIbCapacity_ = targetQuads;
        return true;
    }

    [[nodiscard]] AeroWGPUShaderModule CreateWgslShaderModuleLocked(const char* label, const char* wgslCode) const {
        AeroWGPUShaderModuleWGSLDescriptor wgslDesc{};
        wgslDesc.chain.sType = (dialect_ == WebGpuAbiDialect::DawnV2)
            ? AeroWGPUSType_ShaderSourceWGSL_V2
            : AeroWGPUSType_ShaderModuleWGSLDescriptor_V1;
        wgslDesc.code = wgslCode;
        AeroWGPUShaderModuleDescriptor smDesc{};
        smDesc.nextInChain = &wgslDesc.chain;
        smDesc.label = label;
        return procs_.DeviceCreateShaderModule(device_, &smDesc);
    }

    [[nodiscard]] AeroWGPUSampler GetOrCreateSamplerLocked(const SamplerDesc& desc) {
        SamplerKey key{
            static_cast<std::uint8_t>(desc.minFilter),
            static_cast<std::uint8_t>(desc.magFilter),
            static_cast<std::uint8_t>(desc.addressU),
            static_cast<std::uint8_t>(desc.addressV),
        };
        if (auto it = samplerCache_.find(key); it != samplerCache_.end()) return it->second;
        auto toAddr = [](TextureAddressMode m) noexcept {
            switch (m) {
                case TextureAddressMode::Repeat: return AeroWGPUAddressMode_Repeat;
                case TextureAddressMode::Mirror: return AeroWGPUAddressMode_MirrorRepeat;
                case TextureAddressMode::ClampToEdge:
                default: return AeroWGPUAddressMode_ClampToEdge;
            }
        };
        AeroWGPUSamplerDescriptor sd{};
        sd.addressModeU = toAddr(desc.addressU);
        sd.addressModeV = toAddr(desc.addressV);
        sd.addressModeW = AeroWGPUAddressMode_ClampToEdge;
        sd.magFilter = (desc.magFilter == TextureFilter::Nearest) ? AeroWGPUFilterMode_Nearest : AeroWGPUFilterMode_Linear;
        sd.minFilter = (desc.minFilter == TextureFilter::Nearest) ? AeroWGPUFilterMode_Nearest : AeroWGPUFilterMode_Linear;
        sd.mipmapFilter = (desc.minFilter == TextureFilter::Nearest) ? AeroWGPUFilterMode_Nearest : AeroWGPUFilterMode_Linear;
        AeroWGPUSampler smp = procs_.DeviceCreateSampler(device_, &sd);
        if (smp) samplerCache_[key] = smp;
        return smp;
    }

    [[nodiscard]] AeroWGPURenderPipeline GetOrCreatePipelineLocked(const PsoKey& key) {
        if (auto it = psoCache_.find(key); it != psoCache_.end()) return it->second;

        AeroWGPUShaderModule vsMod = nullptr;
        AeroWGPUShaderModule psMod = nullptr;
        const char* psEntry = "PSMain";
        AeroWGPUPipelineLayout layout = uberPl_;
        if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::UberUi)) {
            vsMod = builtinVsModules_[0];
            psMod = builtinPsModules_[0];
            layout = uberPl_;
        } else if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess)) {
            vsMod = builtinVsModules_[1];
            psMod = builtinPsModules_[1];
            layout = effectCustomPl_;
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(CustomShaderHandle{key.customShaderId});
            if (!cs) {
                vsMod = builtinVsModules_[2];
                psMod = builtinPsModules_[2];
                psEntry = "CustomBrushMain";
            } else if (cs->nativePipeline) {
                return cs->nativePipeline;
            } else {
                vsMod = cs->vsModule;
                psMod = cs->psModule;
                psEntry = cs->entryPoint.c_str();
            }
            layout = effectCustomPl_;
        }
        if (!vsMod || !psMod || !layout) return nullptr;

        const AeroWGPUVertexAttribute vAttrs0[4]{
            {AeroWGPUVertexFormat_Float32x2, 0u, 0u},
            {AeroWGPUVertexFormat_Float32x2, 8u, 1u},
            {AeroWGPUVertexFormat_Uint32, 16u, 2u},
            {AeroWGPUVertexFormat_Uint32, 20u, 3u},
        };
        const AeroWGPUVertexAttribute vAttrs1[1]{
            {AeroWGPUVertexFormat_Float32, 0u, 4u},
        };
        const AeroWGPUVertexBufferLayout vbLayouts[2]{
            {kVertexStrideBytes, AeroWGPUVertexStepMode_Vertex, 4u, vAttrs0},
            {kClipWStrideBytes, key.hasPerspective3D ? AeroWGPUVertexStepMode_Vertex : AeroWGPUVertexStepMode_Instance, 1u, vAttrs1},
        };

        AeroWGPUBlendState blend{};
        const bool useBlend = (key.blendMode != static_cast<std::uint8_t>(InternalBlendMode::Opaque));
        if (useBlend) {
            blend.color.operation = AeroWGPUBlendOperation_Add;
            blend.alpha.operation = AeroWGPUBlendOperation_Add;
            switch (static_cast<InternalBlendMode>(key.blendMode)) {
                case InternalBlendMode::Additive:
                    blend.color.srcFactor = AeroWGPUBlendFactor_One;
                    blend.color.dstFactor = AeroWGPUBlendFactor_One;
                    blend.alpha.srcFactor = AeroWGPUBlendFactor_One;
                    blend.alpha.dstFactor = AeroWGPUBlendFactor_One;
                    break;
                case InternalBlendMode::Multiply:
                    blend.color.srcFactor = AeroWGPUBlendFactor_Dst;
                    blend.color.dstFactor = AeroWGPUBlendFactor_OneMinusSrcAlpha;
                    blend.alpha.srcFactor = AeroWGPUBlendFactor_One;
                    blend.alpha.dstFactor = AeroWGPUBlendFactor_OneMinusSrcAlpha;
                    break;
                case InternalBlendMode::Screen:
                    blend.color.srcFactor = AeroWGPUBlendFactor_One;
                    blend.color.dstFactor = AeroWGPUBlendFactor_OneMinusSrc;
                    blend.alpha.srcFactor = AeroWGPUBlendFactor_One;
                    blend.alpha.dstFactor = AeroWGPUBlendFactor_OneMinusSrcAlpha;
                    break;
                case InternalBlendMode::Normal:
                default:
                    blend.color.srcFactor = AeroWGPUBlendFactor_One;
                    blend.color.dstFactor = AeroWGPUBlendFactor_OneMinusSrcAlpha;
                    blend.alpha.srcFactor = AeroWGPUBlendFactor_One;
                    blend.alpha.dstFactor = AeroWGPUBlendFactor_OneMinusSrcAlpha;
                    break;
            }
        }

        AeroWGPUDepthStencilState ds{};
        const auto stMode = static_cast<StencilBatchMode>(key.stencilMode);
        const std::uint32_t clipMask = static_cast<std::uint32_t>(key.stencilClipMask & 0xE0u);
        bool disableColorWrite = false;
        if (key.hasStencilAttachment) {
            ds.format = AeroWGPUTextureFormat_Depth24PlusStencil8;
            ds.depthWriteEnabled = kAeroWGPUFalse;
            ds.depthCompare = AeroWGPUCompareFunction_Always;
            ds.stencilReadMask = 0x00u;
            ds.stencilWriteMask = 0x00u;
            if (stMode != StencilBatchMode::None) {
                constexpr std::uint32_t kWindMask = 0x1Fu;
                switch (stMode) {
                    case StencilBatchMode::FillNonZero:
                        disableColorWrite = true;
                        ds.stencilReadMask = clipMask;
                        ds.stencilWriteMask = kWindMask;
                        ds.stencilFront.compare = (clipMask != 0u) ? AeroWGPUCompareFunction_Equal : AeroWGPUCompareFunction_Always;
                        ds.stencilFront.passOp = AeroWGPUStencilOperation_IncrementWrap;
                        ds.stencilBack = ds.stencilFront;
                        ds.stencilBack.passOp = AeroWGPUStencilOperation_DecrementWrap;
                        break;
                    case StencilBatchMode::FillEvenOdd:
                        disableColorWrite = true;
                        ds.stencilReadMask = clipMask;
                        ds.stencilWriteMask = 0x01u;
                        ds.stencilFront.compare = (clipMask != 0u) ? AeroWGPUCompareFunction_Equal : AeroWGPUCompareFunction_Always;
                        ds.stencilFront.passOp = AeroWGPUStencilOperation_Invert;
                        ds.stencilBack = ds.stencilFront;
                        break;
                    case StencilBatchMode::CoverAndZeroWinding:
                        ds.stencilReadMask = kWindMask;
                        ds.stencilWriteMask = kWindMask;
                        ds.stencilFront.compare = AeroWGPUCompareFunction_NotEqual;
                        ds.stencilFront.passOp = AeroWGPUStencilOperation_Zero;
                        ds.stencilBack = ds.stencilFront;
                        break;
                    case StencilBatchMode::PromoteWindingToClip:
                        disableColorWrite = true;
                        ds.stencilReadMask = kWindMask;
                        ds.stencilWriteMask = clipMask | kWindMask;
                        ds.stencilFront.compare = AeroWGPUCompareFunction_NotEqual;
                        ds.stencilFront.passOp = AeroWGPUStencilOperation_Replace;
                        ds.stencilBack = ds.stencilFront;
                        break;
                    case StencilBatchMode::ClearClipBit:
                        disableColorWrite = true;
                        ds.stencilReadMask = 0x00u;
                        ds.stencilWriteMask = clipMask;
                        ds.stencilFront.compare = AeroWGPUCompareFunction_Always;
                        ds.stencilFront.failOp = AeroWGPUStencilOperation_Zero;
                        ds.stencilFront.depthFailOp = AeroWGPUStencilOperation_Zero;
                        ds.stencilFront.passOp = AeroWGPUStencilOperation_Zero;
                        ds.stencilBack = ds.stencilFront;
                        break;
                    case StencilBatchMode::TestClipOnly:
                        ds.stencilReadMask = clipMask;
                        ds.stencilWriteMask = 0x00u;
                        ds.stencilFront.compare = (clipMask != 0u) ? AeroWGPUCompareFunction_Equal : AeroWGPUCompareFunction_Always;
                        ds.stencilBack = ds.stencilFront;
                        break;
                    case StencilBatchMode::None:
                    default:
                        break;
                }
            }
        }

        AeroWGPUColorTargetState colorTarget{};
        colorTarget.format = key.colorFormat;
        colorTarget.blend = useBlend ? &blend : nullptr;
        colorTarget.writeMask = disableColorWrite ? 0u : 0xFu;

        AeroWGPUFragmentState frag{};
        frag.module = psMod;
        frag.entryPoint = psEntry;
        frag.targetCount = 1u;
        frag.targets = &colorTarget;

        AeroWGPURenderPipelineDescriptor rpd{};
        rpd.layout = layout;
        rpd.vertex.module = vsMod;
        rpd.vertex.entryPoint = "VSMain";
        rpd.vertex.bufferCount = 2u;
        rpd.vertex.buffers = vbLayouts;
        rpd.depthStencil = key.hasStencilAttachment ? &ds : nullptr;
        rpd.multisample.count = std::max<std::uint32_t>(1u, key.sampleCount);
        rpd.fragment = &frag;

        AeroWGPURenderPipeline pipe = procs_.DeviceCreateRenderPipeline(device_, &rpd);
        if (pipe) psoCache_[key] = pipe;
        return pipe;
    }

    [[nodiscard]] AeroWGPUBindGroup GetOrCreateBindGroupLocked(
        FrameSlotData& slot,
        bool isEffectOrCustom,
        AeroWGPUTextureView t0,
        AeroWGPUTextureView t1,
        AeroWGPUSampler s0,
        AeroWGPUSampler s1) {
        BindGroupCacheKey key{isEffectOrCustom, slot.uniformBuffer, slot.uniformBuffer, t0, t1, s0, s1};
        if (auto it = slot.bindGroups.find(key); it != slot.bindGroups.end()) return it->second;

        AeroWGPUBindGroupEntry entries[6]{};
        std::size_t count = 0u;
        entries[count++] = {nullptr, 0u, slot.uniformBuffer, 0u, kGlobalsUboBytes, nullptr, nullptr};
        if (isEffectOrCustom) {
            entries[count++] = {nullptr, 1u, slot.uniformBuffer, 0u, kEffectUboBytes, nullptr, nullptr};
        }
        entries[count++] = {nullptr, 2u, nullptr, 0u, 0u, nullptr, t0};
        entries[count++] = {nullptr, 3u, nullptr, 0u, 0u, nullptr, t1};
        entries[count++] = {nullptr, 4u, nullptr, 0u, 0u, s0, nullptr};
        entries[count++] = {nullptr, 5u, nullptr, 0u, 0u, s1, nullptr};

        AeroWGPUBindGroupDescriptor bgd{};
        bgd.layout = isEffectOrCustom ? effectCustomBgl_ : uberBgl_;
        bgd.entryCount = count;
        bgd.entries = entries;
        AeroWGPUBindGroup bg = procs_.DeviceCreateBindGroup(device_, &bgd);
        if (bg) {
            slot.bindGroups[key] = bg;
            bindGroupCreateCount_ += 1u;
        }
        return bg;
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

        const std::uint32_t unormFmt = ToWgpuViewFormat(effFmt, false);
        const std::uint32_t srgbFmt = ToWgpuViewFormat(effFmt, true);
        if (unormFmt == AeroWGPUTextureFormat_Undefined) return false;

        const std::uint32_t mipLevels = std::max<std::uint32_t>(1u, desc.mipLevels);
        const bool hasSrgbView = SupportsMutableSrgbPair(effFmt) && (srgbFmt != unormFmt);
        const std::uint32_t viewFormats[2]{unormFmt, srgbFmt};

        AeroWGPUTextureDescriptor td{};
        td.label = desc.debugName;
        td.usage = AeroWGPUTextureUsage_TextureBinding | AeroWGPUTextureUsage_CopyDst;
        td.size = {desc.width, desc.height, 1u};
        td.format = unormFmt;
        td.mipLevelCount = mipLevels;
        td.sampleCount = 1u;
        td.viewFormatCount = hasSrgbView ? 2u : 0u;
        td.viewFormats = hasSrgbView ? viewFormats : nullptr;

        AeroWGPUTexture tex = procs_.DeviceCreateTexture(device_, &td);
        if (!tex) return false;

        AeroWGPUTextureViewDescriptor vd{};
        vd.format = unormFmt;
        vd.dimension = AeroWGPUTextureViewDimension_2D;
        vd.mipLevelCount = mipLevels;
        vd.arrayLayerCount = 1u;
        AeroWGPUTextureView viewUnorm = procs_.TextureCreateView ? procs_.TextureCreateView(tex, &vd) : nullptr;
        AeroWGPUTextureView viewSrgb = nullptr;
        if (hasSrgbView && procs_.TextureCreateView) {
            vd.format = srgbFmt;
            viewSrgb = procs_.TextureCreateView(tex, &vd);
        }

        if (initialData != nullptr) {
            const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(effFmt);
            const std::uint32_t blockExt = TextureFormatBlockExtent(effFmt);
            if (unitBytes == 0u || blockExt == 0u) {
                if (viewUnorm && procs_.TextureViewRelease) procs_.TextureViewRelease(viewUnorm);
                if (viewSrgb && procs_.TextureViewRelease) procs_.TextureViewRelease(viewSrgb);
                if (procs_.TextureDestroy) procs_.TextureDestroy(tex);
                if (procs_.TextureRelease) procs_.TextureRelease(tex);
                return false;
            }
            const auto* srcPtr = static_cast<const std::uint8_t*>(initialData);
            std::uint32_t mw = desc.width;
            std::uint32_t mh = desc.height;
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                const std::uint32_t mbx = 1u + (mw - 1u) / blockExt;
                const std::uint32_t mby = 1u + (mh - 1u) / blockExt;
                const std::uint32_t rowBytes = mbx * unitBytes;
                const std::size_t sliceBytes = static_cast<std::size_t>(rowBytes) * mby;
                AeroWGPUImageCopyTexture dst{nullptr, tex, m, {0u, 0u, 0u}, 0u};
                AeroWGPUTextureDataLayout layout{nullptr, 0u, rowBytes, mby};
                AeroWGPUExtent3D writeSize{mw, mh, 1u};
                procs_.QueueWriteTexture(queue_, &dst, srcPtr, sliceBytes, &layout, &writeSize);
                srcPtr += sliceBytes;
                mw = std::max<std::uint32_t>(1u, mw / 2u);
                mh = std::max<std::uint32_t>(1u, mh / 2u);
            }
        }

        const std::uint32_t idx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[idx0];
        slot.alive = true;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.ownsTexture = true;
        slot.ownsViews = true;
        slot.texture = tex;
        slot.viewUnorm = viewUnorm;
        slot.viewSrgb = viewSrgb;
        slot.wgpuFormat = unormFmt;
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
        if (slot.ownsViews) {
            if (slot.viewUnorm && procs_.TextureViewRelease) procs_.TextureViewRelease(slot.viewUnorm);
            if (slot.viewSrgb && procs_.TextureViewRelease) procs_.TextureViewRelease(slot.viewSrgb);
        }
        if (slot.ownsTexture && slot.texture) {
            if (procs_.TextureDestroy) procs_.TextureDestroy(slot.texture);
            if (procs_.TextureRelease) procs_.TextureRelease(slot.texture);
        }
        slot.texture = nullptr;
        slot.viewUnorm = nullptr;
        slot.viewSrgb = nullptr;
        slot.alive = false;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.ownsTexture = false;
        slot.ownsViews = false;
        slot.generation += 1u;
    }

    [[nodiscard]] AeroWGPUCommandEncoder ResolveEncoderLocked(const NativeCommandContext& ctx) {
        if (ctx.backend == BackendKind::WebGPU && ctx.commandList != nullptr) {
            return static_cast<AeroWGPUCommandEncoder>(ctx.commandList);
        }
        if (!activeCommandEncoder_ && procs_.DeviceCreateCommandEncoder) {
            activeCommandEncoder_ = procs_.DeviceCreateCommandEncoder(device_, nullptr);
        }
        return activeCommandEncoder_;
    }

    void ShutdownLocked() noexcept {
        if (activeRenderPass_) {
            if (procs_.RenderPassEncoderEnd) procs_.RenderPassEncoderEnd(activeRenderPass_);
            if (procs_.RenderPassEncoderRelease) procs_.RenderPassEncoderRelease(activeRenderPass_);
            activeRenderPass_ = nullptr;
        }
        if (activeCommandEncoder_) {
            if (procs_.CommandEncoderRelease) procs_.CommandEncoderRelease(activeCommandEncoder_);
            activeCommandEncoder_ = nullptr;
        }
        activeRtStack_.clear();

        for (RenderTargetSlot& rt : renderTargets_) {
            if (rt.alive) rt.alive = false;
        }
        renderTargets_.clear();

        for (TextureSlot& t : textures_) {
            if (t.alive) {
                if (t.ownsViews) {
                    if (t.viewUnorm && procs_.TextureViewRelease) procs_.TextureViewRelease(t.viewUnorm);
                    if (t.viewSrgb && procs_.TextureViewRelease) procs_.TextureViewRelease(t.viewSrgb);
                }
                if (t.ownsTexture && t.texture) {
                    if (procs_.TextureDestroy) procs_.TextureDestroy(t.texture);
                    if (procs_.TextureRelease) procs_.TextureRelease(t.texture);
                }
                t.alive = false;
            }
        }
        textures_.clear();
        fallbackWhiteTex_ = TextureHandle::Invalid();

        for (CustomShaderSlot& cs : customShaders_) {
            if (cs.alive) {
                if (cs.vsModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(cs.vsModule);
                if (cs.psModule && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(cs.psModule);
                cs.alive = false;
            }
        }
        customShaders_.clear();

        for (auto& kv : psoCache_) {
            if (kv.second && procs_.RenderPipelineRelease) procs_.RenderPipelineRelease(kv.second);
        }
        psoCache_.clear();

        for (AeroWGPUShaderModule& m : builtinVsModules_) {
            if (m && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(m);
            m = nullptr;
        }
        for (AeroWGPUShaderModule& m : builtinPsModules_) {
            if (m && procs_.ShaderModuleRelease) procs_.ShaderModuleRelease(m);
            m = nullptr;
        }
        for (auto& kv : samplerCache_) {
            if (kv.second && procs_.SamplerRelease) procs_.SamplerRelease(kv.second);
        }
        samplerCache_.clear();
        defaultSampler_ = nullptr;

        for (FrameSlotData& slot : slots_) {
            for (auto& kv : slot.bindGroups) {
                if (kv.second && procs_.BindGroupRelease) procs_.BindGroupRelease(kv.second);
            }
            slot.bindGroups.clear();
            for (AeroWGPUBindGroup bg : slot.retiredBindGroups) {
                if (bg && procs_.BindGroupRelease) procs_.BindGroupRelease(bg);
            }
            slot.retiredBindGroups.clear();
            for (AeroWGPUBuffer buf : slot.retiredBuffers) {
                if (buf) {
                    if (procs_.BufferDestroy) procs_.BufferDestroy(buf);
                    if (procs_.BufferRelease) procs_.BufferRelease(buf);
                }
            }
            slot.retiredBuffers.clear();
            if (slot.vertexBuffer) {
                if (procs_.BufferDestroy) procs_.BufferDestroy(slot.vertexBuffer);
                if (procs_.BufferRelease) procs_.BufferRelease(slot.vertexBuffer);
            }
            if (slot.clipWBuffer) {
                if (procs_.BufferDestroy) procs_.BufferDestroy(slot.clipWBuffer);
                if (procs_.BufferRelease) procs_.BufferRelease(slot.clipWBuffer);
            }
            if (slot.dynIndexBuffer) {
                if (procs_.BufferDestroy) procs_.BufferDestroy(slot.dynIndexBuffer);
                if (procs_.BufferRelease) procs_.BufferRelease(slot.dynIndexBuffer);
            }
            if (slot.uniformBuffer) {
                if (procs_.BufferDestroy) procs_.BufferDestroy(slot.uniformBuffer);
                if (procs_.BufferRelease) procs_.BufferRelease(slot.uniformBuffer);
            }
            slot = FrameSlotData{};
        }

        if (quadIb_) {
            if (procs_.BufferDestroy) procs_.BufferDestroy(quadIb_);
            if (procs_.BufferRelease) procs_.BufferRelease(quadIb_);
            quadIb_ = nullptr;
        }
        quadIbCapacity_ = 0u;
        if (defaultClipWBuffer_) {
            if (procs_.BufferDestroy) procs_.BufferDestroy(defaultClipWBuffer_);
            if (procs_.BufferRelease) procs_.BufferRelease(defaultClipWBuffer_);
            defaultClipWBuffer_ = nullptr;
        }
        if (uberPl_ && procs_.PipelineLayoutRelease) procs_.PipelineLayoutRelease(uberPl_);
        if (effectCustomPl_ && procs_.PipelineLayoutRelease) procs_.PipelineLayoutRelease(effectCustomPl_);
        if (uberBgl_ && procs_.BindGroupLayoutRelease) procs_.BindGroupLayoutRelease(uberBgl_);
        if (effectCustomBgl_ && procs_.BindGroupLayoutRelease) procs_.BindGroupLayoutRelease(effectCustomBgl_);
        uberPl_ = nullptr;
        effectCustomPl_ = nullptr;
        uberBgl_ = nullptr;
        effectCustomBgl_ = nullptr;

        if (ownsDevice_) {
            if (queue_ && procs_.QueueRelease) procs_.QueueRelease(queue_);
            if (device_ && procs_.DeviceRelease) procs_.DeviceRelease(device_);
        }
        queue_ = nullptr;
        device_ = nullptr;
        if (instance_ && procs_.InstanceRelease) {
            procs_.InstanceRelease(instance_);
        }
        instance_ = nullptr;
        ownsDevice_ = false;

#if !defined(__EMSCRIPTEN__)
        if (nativeModule_) {
#if defined(_WIN32)
            FreeLibrary(nativeModule_);
#else
            dlclose(nativeModule_);
#endif
            nativeModule_ = nullptr;
        }
#endif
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

    WebGpuProcTable procs_{};
    bool hasCustomProcTable_ = false;
    WebGpuRenderDeviceConfig config_{};
    WebGpuAbiDialect dialect_ = WebGpuAbiDialect::StandardV1;
    DeviceCaps caps_{};
    bool initialized_ = false;
    bool ownsDevice_ = false;
    bool saveAndRestoreState_ = true;
    std::string diagnostics_;

#if !defined(__EMSCRIPTEN__)
#if defined(_WIN32)
    HMODULE nativeModule_ = nullptr;
#else
    void* nativeModule_ = nullptr;
#endif
#endif

    AeroWGPUInstance instance_ = nullptr;
    AeroWGPUDevice device_ = nullptr;
    AeroWGPUQueue queue_ = nullptr;
    AeroWGPUCommandEncoder activeCommandEncoder_ = nullptr;
    AeroWGPURenderPassEncoder activeRenderPass_ = nullptr;

    AeroWGPUBindGroupLayout uberBgl_ = nullptr;
    AeroWGPUBindGroupLayout effectCustomBgl_ = nullptr;
    AeroWGPUPipelineLayout uberPl_ = nullptr;
    AeroWGPUPipelineLayout effectCustomPl_ = nullptr;
    AeroWGPUSampler defaultSampler_ = nullptr;
    AeroWGPUBuffer defaultClipWBuffer_ = nullptr;
    AeroWGPUBuffer quadIb_ = nullptr;
    std::size_t quadIbCapacity_ = 0u;

    std::array<AeroWGPUShaderModule, 3> builtinVsModules_{};
    std::array<AeroWGPUShaderModule, 3> builtinPsModules_{};
    std::unordered_map<PsoKey, AeroWGPURenderPipeline, PsoKeyHash> psoCache_;
    std::unordered_map<SamplerKey, AeroWGPUSampler, SamplerKeyHash> samplerCache_;

    std::array<FrameSlotData, kFrameSlotCount> slots_{};
    std::uint32_t activeSlot_ = 0u;
    std::uint64_t currentFrameNumber_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::size_t drawBatchCount_ = 0u;
    std::size_t bindGroupCreateCount_ = 0u;
    std::size_t ringGrowthCount_ = 0u;

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    TextureHandle fallbackWhiteTex_{};
    std::vector<RenderTargetHandle> activeRtStack_;

    mutable std::mutex mutex_;
};

} // namespace rhi::detail

WebGpuRenderDevice::WebGpuRenderDevice()
    : impl_(std::make_unique<rhi::detail::WebGpuRhiDeviceImpl>()) {}

WebGpuRenderDevice::WebGpuRenderDevice(const WebGpuProcTable& customProcs)
    : impl_(std::make_unique<rhi::detail::WebGpuRhiDeviceImpl>(customProcs)) {}

WebGpuRenderDevice::~WebGpuRenderDevice() = default;

void WebGpuRenderDevice::SetCustomProcTable(const WebGpuProcTable& customProcs) noexcept {
    impl_->SetCustomProcTable(customProcs);
}
const WebGpuProcTable& WebGpuRenderDevice::ProcTable() const noexcept { return impl_->ProcTable(); }
bool WebGpuRenderDevice::Initialize(const WebGpuRenderDeviceConfig& config) { return impl_->Initialize(config); }
void WebGpuRenderDevice::Shutdown() noexcept { impl_->Shutdown(); }
bool WebGpuRenderDevice::IsInitialized() const noexcept { return impl_->IsInitialized(); }
std::string_view WebGpuRenderDevice::LastDiagnostics() const noexcept { return impl_->LastDiagnostics(); }
const DeviceCaps& WebGpuRenderDevice::Caps() const noexcept { return impl_->Caps(); }
void WebGpuRenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}
std::uint64_t WebGpuRenderDevice::BeginFrameGeneration() const noexcept { return impl_->BeginFrameGeneration(); }
void* WebGpuRenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}
void WebGpuRenderDevice::UnmapVertices() { impl_->UnmapVertices(); }
float* WebGpuRenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}
void WebGpuRenderDevice::UnmapClipW() { impl_->UnmapClipW(); }
std::uint16_t* WebGpuRenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}
void WebGpuRenderDevice::UnmapDynamicIndices() { impl_->UnmapDynamicIndices(); }
void WebGpuRenderDevice::EndFrame() { impl_->EndFrame(); }
TextureHandle WebGpuRenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}
void WebGpuRenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}
TextureHandle WebGpuRenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}
void WebGpuRenderDevice::DestroyTexture(TextureHandle tex) noexcept { impl_->DestroyTexture(tex); }
RenderTargetHandle WebGpuRenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}
TextureHandle WebGpuRenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}
void WebGpuRenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept { impl_->DestroyRenderTarget(rt); }
CustomShaderHandle WebGpuRenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}
void WebGpuRenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}
void WebGpuRenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}
void WebGpuRenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}
void WebGpuRenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}
void WebGpuRenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}
void WebGpuRenderDevice::SetSaveAndRestoreState(bool enabled) noexcept { impl_->SetSaveAndRestoreState(enabled); }
bool WebGpuRenderDevice::SaveAndRestoreState() const noexcept { return impl_->SaveAndRestoreState(); }
bool WebGpuRenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}
AeroWGPUDevice WebGpuRenderDevice::NativeDevice() const noexcept { return impl_->NativeDevice(); }
AeroWGPUQueue WebGpuRenderDevice::NativeQueue() const noexcept { return impl_->NativeQueue(); }
AeroWGPURenderPipeline WebGpuRenderDevice::UberPipelineHandle() const noexcept { return impl_->UberPipelineHandle(); }
AeroWGPURenderPipeline WebGpuRenderDevice::EffectPipelineHandle() const noexcept { return impl_->EffectPipelineHandle(); }
AeroWGPURenderPipeline WebGpuRenderDevice::PlasmaPipelineHandle() const noexcept { return impl_->PlasmaPipelineHandle(); }
AeroWGPUBindGroupLayout WebGpuRenderDevice::UberBindGroupLayoutHandle() const noexcept {
    return impl_->UberBindGroupLayoutHandle();
}
AeroWGPUBindGroupLayout WebGpuRenderDevice::EffectCustomBindGroupLayoutHandle() const noexcept {
    return impl_->EffectCustomBindGroupLayoutHandle();
}
AeroWGPUBuffer WebGpuRenderDevice::RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingVertexBufferHandle(slotIndex);
}
AeroWGPUBuffer WebGpuRenderDevice::RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingClipWBufferHandle(slotIndex);
}
std::size_t WebGpuRenderDevice::PipelineCacheSize() const noexcept { return impl_->PipelineCacheSize(); }
std::size_t WebGpuRenderDevice::BindGroupCreateCount() const noexcept { return impl_->BindGroupCreateCount(); }
std::size_t WebGpuRenderDevice::RingGrowthCount() const noexcept { return impl_->RingGrowthCount(); }
std::uint32_t WebGpuRenderDevice::ActiveFrameSlot() const noexcept { return impl_->ActiveFrameSlot(); }
std::size_t WebGpuRenderDevice::DrawBatchCount() const noexcept { return impl_->DrawBatchCount(); }

} // namespace aero
