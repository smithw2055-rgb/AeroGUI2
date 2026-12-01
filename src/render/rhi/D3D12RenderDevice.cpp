#include "aero/render/rhi/D3D12RenderDevice.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "aero/render/BakedShaders.hpp"
#include "aero/render/PagedRenderTree.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#endif

namespace aero {

namespace rhi::detail {

#if defined(_WIN32)

namespace {

constexpr std::uint32_t kFrameSlotCount = 3u;
constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex); // 24 bytes
constexpr std::size_t kClipWStrideBytes = sizeof(float);       // 4 bytes
constexpr std::uint32_t kInvalidDescSlot = 0xFFFFFFFFu;
constexpr std::uint32_t kMaxRtvDescriptors = 512u;
constexpr std::uint32_t kMaxDsvDescriptors = 256u;
constexpr std::uint32_t kMaxCpuSrvDescriptors = 2048u;

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

[[nodiscard]] std::uint32_t PackColorRgbaU32(const Color& c) noexcept {
    const auto toByte = [](float v) noexcept -> std::uint32_t {
        const float clamped = std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
        return static_cast<std::uint32_t>(std::lround(clamped * 255.0f));
    };
    return toByte(c.r) | (toByte(c.g) << 8u) | (toByte(c.b) << 16u) | (toByte(c.a) << 24u);
}

[[nodiscard]] std::uint64_t MakeHandleId(std::uint32_t slotIdx1, std::uint32_t generation) noexcept {
    return (static_cast<std::uint64_t>(generation) << 32u) | static_cast<std::uint64_t>(slotIdx1);
}

[[nodiscard]] std::uint32_t ExtractSlotIndex0(std::uint64_t handleId) noexcept {
    const std::uint32_t idx1 = static_cast<std::uint32_t>(handleId & 0xFFFFFFFFu);
    return idx1 > 0u ? (idx1 - 1u) : 0xFFFFFFFFu;
}

[[nodiscard]] std::uint32_t ExtractGeneration(std::uint64_t handleId) noexcept {
    return static_cast<std::uint32_t>(handleId >> 32u);
}

struct alignas(16) AeroGlobalsCBuffer {
    float viewportSize[2]{1.0f, 1.0f};
    float quadHalfExtent[2]{0.0f, 0.0f};
    std::uint32_t outputEncoding = 0u;
    float paperWhiteNits = 80.0f;
    float maxLuminanceNits = 1000.0f;
    std::uint32_t globalFlags = 0u;
};
static_assert(sizeof(AeroGlobalsCBuffer) == 32u, "AeroGlobalsCBuffer must be 32 bytes.");

struct alignas(16) EffectParamsCBuffer {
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
    float effectPad1[3]{0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(EffectParamsCBuffer) == 160u, "EffectParamsCBuffer must be 160 bytes.");

[[nodiscard]] DXGI_FORMAT ToDxgiFormat(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:   return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::RGBA8_SRGB:    return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case TextureFormat::BGRA8_UNORM:   return DXGI_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::BGRA8_SRGB:    return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case TextureFormat::R8_UNORM:      return DXGI_FORMAT_R8_UNORM;
        case TextureFormat::RGBA16F:       return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case TextureFormat::RGB10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case TextureFormat::BC1_UNORM:     return DXGI_FORMAT_BC1_UNORM;
        case TextureFormat::BC1_SRGB:      return DXGI_FORMAT_BC1_UNORM_SRGB;
        case TextureFormat::BC2_UNORM:     return DXGI_FORMAT_BC2_UNORM;
        case TextureFormat::BC2_SRGB:      return DXGI_FORMAT_BC2_UNORM_SRGB;
        case TextureFormat::BC3_UNORM:     return DXGI_FORMAT_BC3_UNORM;
        case TextureFormat::BC3_SRGB:      return DXGI_FORMAT_BC3_UNORM_SRGB;
        case TextureFormat::BC4_UNORM:     return DXGI_FORMAT_BC4_UNORM;
        case TextureFormat::BC5_UNORM:     return DXGI_FORMAT_BC5_UNORM;
        case TextureFormat::BC6H_UF16:     return DXGI_FORMAT_BC6H_UF16;
        case TextureFormat::BC7_UNORM:     return DXGI_FORMAT_BC7_UNORM;
        case TextureFormat::BC7_SRGB:      return DXGI_FORMAT_BC7_UNORM_SRGB;
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
        case TextureFormat::Unknown:
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

[[nodiscard]] TextureFormat FromDxgiFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:      return TextureFormat::RGBA8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return TextureFormat::RGBA8_SRGB;
        case DXGI_FORMAT_B8G8R8A8_UNORM:      return TextureFormat::BGRA8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return TextureFormat::BGRA8_SRGB;
        case DXGI_FORMAT_R8_UNORM:            return TextureFormat::R8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:  return TextureFormat::RGBA16F;
        case DXGI_FORMAT_R10G10B10A2_UNORM:   return TextureFormat::RGB10A2_UNORM;
        case DXGI_FORMAT_BC1_UNORM:           return TextureFormat::BC1_UNORM;
        case DXGI_FORMAT_BC1_UNORM_SRGB:      return TextureFormat::BC1_SRGB;
        case DXGI_FORMAT_BC2_UNORM:           return TextureFormat::BC2_UNORM;
        case DXGI_FORMAT_BC2_UNORM_SRGB:      return TextureFormat::BC2_SRGB;
        case DXGI_FORMAT_BC3_UNORM:           return TextureFormat::BC3_UNORM;
        case DXGI_FORMAT_BC3_UNORM_SRGB:      return TextureFormat::BC3_SRGB;
        case DXGI_FORMAT_BC4_UNORM:           return TextureFormat::BC4_UNORM;
        case DXGI_FORMAT_BC5_UNORM:           return TextureFormat::BC5_UNORM;
        case DXGI_FORMAT_BC6H_UF16:           return TextureFormat::BC6H_UF16;
        case DXGI_FORMAT_BC7_UNORM:           return TextureFormat::BC7_UNORM;
        case DXGI_FORMAT_BC7_UNORM_SRGB:      return TextureFormat::BC7_SRGB;
        default:                              return TextureFormat::Unknown;
    }
}

[[nodiscard]] bool SupportsSrgbTextureView(TextureFormat fmt) noexcept {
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
            return true;
        default:
            return false;
    }
}

[[nodiscard]] DXGI_FORMAT ToDxgiTypelessForTexture(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return DXGI_FORMAT_BC1_TYPELESS;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return DXGI_FORMAT_BC2_TYPELESS;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return DXGI_FORMAT_BC3_TYPELESS;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return DXGI_FORMAT_BC7_TYPELESS;
        default:
            return ToDxgiFormat(fmt);
    }
}

[[nodiscard]] DXGI_FORMAT ToDxgiViewFormat(TextureFormat fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return wantSrgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return wantSrgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        default:
            return ToDxgiFormat(fmt);
    }
}

[[nodiscard]] bool IsTypelessDxgiFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC7_TYPELESS:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] DXGI_FORMAT ResolveTypelessFormat(DXGI_FORMAT fmt, bool isSrgb) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return isSrgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return isSrgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            return isSrgb ? DXGI_FORMAT_B8G8R8X8_UNORM_SRGB : DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_R8_TYPELESS:
            return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_BC1_TYPELESS:
            return isSrgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case DXGI_FORMAT_BC2_TYPELESS:
            return isSrgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
        case DXGI_FORMAT_BC3_TYPELESS:
            return isSrgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case DXGI_FORMAT_BC4_TYPELESS:
            return DXGI_FORMAT_BC4_UNORM;
        case DXGI_FORMAT_BC5_TYPELESS:
            return DXGI_FORMAT_BC5_UNORM;
        case DXGI_FORMAT_BC6H_TYPELESS:
            return DXGI_FORMAT_BC6H_UF16;
        case DXGI_FORMAT_BC7_TYPELESS:
            return isSrgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        default:
            return fmt;
    }
}

[[nodiscard]] DXGI_FORMAT CanonicalCopyFamily(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS:
            return DXGI_FORMAT_R8_TYPELESS;
        default:
            return fmt;
    }
}

[[nodiscard]] bool AreDxgiFormatsCopyCompatible(DXGI_FORMAT a, DXGI_FORMAT b) noexcept {
    return a != DXGI_FORMAT_UNKNOWN && b != DXGI_FORMAT_UNKNOWN &&
           CanonicalCopyFamily(a) == CanonicalCopyFamily(b);
}

[[nodiscard]] D3D12_HEAP_PROPERTIES MakeHeapProps(D3D12_HEAP_TYPE type) noexcept {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = type;
    hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    hp.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    hp.CreationNodeMask = 1u;
    hp.VisibleNodeMask = 1u;
    return hp;
}

[[nodiscard]] D3D12_RESOURCE_DESC MakeBufferDesc(UINT64 bytes) noexcept {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Alignment = 0u;
    rd.Width = bytes;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.SampleDesc.Quality = 0u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;
    return rd;
}

[[nodiscard]] D3D12_RESOURCE_BARRIER MakeTransitionBarrier(
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES beforeState,
    D3D12_RESOURCE_STATES afterState) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = beforeState;
    b.Transition.StateAfter = afterState;
    return b;
}

[[nodiscard]] float HalfToFloat(std::uint16_t h) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16u;
    const std::uint32_t exp = (h >> 10u) & 0x1Fu;
    const std::uint32_t mant = h & 0x03FFu;
    std::uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            float f = static_cast<float>(mant) / 1024.0f;
            f = std::ldexp(f, -14);
            return sign ? -f : f;
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

[[nodiscard]] std::uint8_t FloatToUnorm8(float v) noexcept {
    const float clamped = std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
}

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

struct PsoKey {
    std::uint8_t pipeline = 0u;
    std::uint64_t customShaderId = 0u;
    DXGI_FORMAT rtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::uint8_t blendMode = 0u;
    bool hasPerspective3D = false;
    std::uint32_t sampleCount = 1u;
    std::uint8_t stencilMode = 0u;
    std::uint8_t stencilClipMask = 0u;

    bool operator==(const PsoKey& other) const noexcept {
        return pipeline == other.pipeline &&
               customShaderId == other.customShaderId &&
               rtvFormat == other.rtvFormat &&
               blendMode == other.blendMode &&
               hasPerspective3D == other.hasPerspective3D &&
               sampleCount == other.sampleCount &&
               stencilMode == other.stencilMode &&
               stencilClipMask == other.stencilClipMask;
    }
};

struct PsoKeyHash {
    std::size_t operator()(const PsoKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.pipeline);
        h = h * 1315423911u ^ std::hash<std::uint64_t>{}(k.customShaderId);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.rtvFormat);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.blendMode);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.hasPerspective3D ? 1u : 0u);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.sampleCount);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.stencilMode);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.stencilClipMask);
        return h;
    }
};

} // namespace

class D3D12RhiDeviceImpl {
public:
    D3D12RhiDeviceImpl() = default;
    ~D3D12RhiDeviceImpl() {
        Shutdown();
    }

    bool Initialize(const D3D12RenderDeviceConfig& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        config_ = config;
        saveAndRestoreState_ = config.saveAndRestoreState;
        diagnostics_.clear();

        d3d12Module_ = LoadLibraryA("d3d12.dll");
        if (!d3d12Module_) {
            diagnostics_ = "Failed to load d3d12.dll dynamically.";
            return false;
        }
        auto pfnGetDebug = reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(
            GetProcAddress(d3d12Module_, "D3D12GetDebugInterface"));
        auto pfnCreateDev = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(
            GetProcAddress(d3d12Module_, "D3D12CreateDevice"));
        pfnSerializeRootSig_ = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(
            GetProcAddress(d3d12Module_, "D3D12SerializeRootSignature"));
        if (!pfnCreateDev || !pfnSerializeRootSig_) {
            diagnostics_ = "d3d12.dll missing required exports.";
            ShutdownLocked();
            return false;
        }

        if (config.device != nullptr) {
            device_ = static_cast<ID3D12Device*>(config.device);
            device_->AddRef();
            ownsDevice_ = false;
            if (config.commandQueue != nullptr) {
                queue_ = static_cast<ID3D12CommandQueue*>(config.commandQueue);
                queue_->AddRef();
                ownsQueue_ = false;
            }
            if (config.frameFence != nullptr) {
                fence_ = static_cast<ID3D12Fence*>(config.frameFence);
                fence_->AddRef();
                ownsFence_ = false;
            }
            if (config.enableDebugLayer) {
                if (SUCCEEDED(device_->QueryInterface(__uuidof(ID3D12InfoQueue), reinterpret_cast<void**>(&infoQueue_))) && infoQueue_) {
                    debugLayerActive_ = true;
                }
            }
        } else {
            if (config.enableDebugLayer && pfnGetDebug) {
                ID3D12Debug* dbg = nullptr;
                if (SUCCEEDED(pfnGetDebug(__uuidof(ID3D12Debug), reinterpret_cast<void**>(&dbg))) && dbg) {
                    dbg->EnableDebugLayer();
                    debugLayerActive_ = true;
                    SafeRelease(dbg);
                }
            }

            dxgiModule_ = LoadLibraryA("dxgi.dll");
            if (!dxgiModule_) {
                diagnostics_ = "Failed to load dxgi.dll dynamically.";
                ShutdownLocked();
                return false;
            }
            using PFN_CreateDXGIFactory2Local = HRESULT (WINAPI*)(UINT, REFIID, void**);
            auto pfnCreateFactory2 = reinterpret_cast<PFN_CreateDXGIFactory2Local>(
                GetProcAddress(dxgiModule_, "CreateDXGIFactory2"));
            if (!pfnCreateFactory2) {
                diagnostics_ = "dxgi.dll missing CreateDXGIFactory2.";
                ShutdownLocked();
                return false;
            }

            IDXGIFactory4* factory = nullptr;
            const UINT factoryFlags = config.enableDebugLayer ? DXGI_CREATE_FACTORY_DEBUG : 0u;
            if (FAILED(pfnCreateFactory2(factoryFlags, __uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory)))) {
                (void)pfnCreateFactory2(0u, __uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory));
            }

            IDXGIAdapter1* chosenAdapter = nullptr;
            if (factory) {
                if (config.preferWarpAdapter) {
                    (void)factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&chosenAdapter));
                } else {
                    for (UINT idx = 0u;; ++idx) {
                        IDXGIAdapter1* cand = nullptr;
                        if (factory->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) {
                            break;
                        }
                        DXGI_ADAPTER_DESC1 desc{};
                        if (SUCCEEDED(cand->GetDesc1(&desc)) &&
                            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0u) {
                            if (SUCCEEDED(pfnCreateDev(cand, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
                                chosenAdapter = cand;
                                break;
                            }
                        }
                        SafeRelease(cand);
                    }
                    if (!chosenAdapter) {
                        (void)factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&chosenAdapter));
                    }
                }
            }

            HRESULT devHr = pfnCreateDev(
                chosenAdapter,
                D3D_FEATURE_LEVEL_11_0,
                __uuidof(ID3D12Device),
                reinterpret_cast<void**>(&device_));
            if (FAILED(devHr) && chosenAdapter != nullptr) {
                SafeRelease(chosenAdapter);
                if (factory) {
                    (void)factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&chosenAdapter));
                }
                devHr = pfnCreateDev(
                    chosenAdapter,
                    D3D_FEATURE_LEVEL_11_0,
                    __uuidof(ID3D12Device),
                    reinterpret_cast<void**>(&device_));
            }
            SafeRelease(chosenAdapter);
            SafeRelease(factory);

            if (FAILED(devHr) || !device_) {
                diagnostics_ = "D3D12CreateDevice failed.";
                ShutdownLocked();
                return false;
            }
            ownsDevice_ = true;

            if (config.enableDebugLayer) {
                (void)device_->QueryInterface(__uuidof(ID3D12InfoQueue), reinterpret_cast<void**>(&infoQueue_));
                if (infoQueue_) {
                    debugLayerActive_ = true;
                }
            }

            D3D12_COMMAND_QUEUE_DESC qd{};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
            if (FAILED(device_->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&queue_))) || !queue_) {
                diagnostics_ = "ID3D12Device::CreateCommandQueue failed.";
                ShutdownLocked();
                return false;
            }
            ownsQueue_ = true;

            if (FAILED(device_->CreateFence(0u, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&fence_))) || !fence_) {
                diagnostics_ = "ID3D12Device::CreateFence failed.";
                ShutdownLocked();
                return false;
            }
            ownsFence_ = true;
            fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!fenceEvent_) {
                diagnostics_ = "Failed to create D3D12 fence event.";
                ShutdownLocked();
                return false;
            }

            for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
                if (FAILED(device_->CreateCommandAllocator(
                        D3D12_COMMAND_LIST_TYPE_DIRECT,
                        __uuidof(ID3D12CommandAllocator),
                        reinterpret_cast<void**>(&slots_[i].cmdAlloc))) || !slots_[i].cmdAlloc) {
                    diagnostics_ = "Failed to create D3D12 command allocator.";
                    ShutdownLocked();
                    return false;
                }
            }
            if (FAILED(device_->CreateCommandList(
                    0u,
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    slots_[0].cmdAlloc,
                    nullptr,
                    __uuidof(ID3D12GraphicsCommandList),
                    reinterpret_cast<void**>(&cmdList_))) || !cmdList_) {
                diagnostics_ = "Failed to create D3D12 graphics command list.";
                ShutdownLocked();
                return false;
            }
            cmdList_->Close();
            ownedCmdListOpen_ = false;

            if (FAILED(device_->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    __uuidof(ID3D12CommandAllocator),
                    reinterpret_cast<void**>(&readbackAlloc_))) ||
                FAILED(device_->CreateCommandList(
                    0u,
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    readbackAlloc_,
                    nullptr,
                    __uuidof(ID3D12GraphicsCommandList),
                    reinterpret_cast<void**>(&readbackCmdList_)))) {
                diagnostics_ = "Failed to create D3D12 readback command list.";
                ShutdownLocked();
                return false;
            }
            readbackCmdList_->Close();
        }

        if (config.device != nullptr) {
            if (fence_ != nullptr && !fenceEvent_) {
                fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (!fenceEvent_) {
                    diagnostics_ = "Failed to create D3D12 external fence event.";
                    ShutdownLocked();
                    return false;
                }
            }
            if (!ownsFence_ && queue_ != nullptr) {
                if (FAILED(device_->CreateFence(0u, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&idleFence_))) || !idleFence_) {
                    diagnostics_ = "Failed to create internal D3D12 idle fence.";
                    ShutdownLocked();
                    return false;
                }
                idleFenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (!idleFenceEvent_) {
                    diagnostics_ = "Failed to create internal D3D12 idle fence event.";
                    ShutdownLocked();
                    return false;
                }
            }
            if (FAILED(device_->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    __uuidof(ID3D12CommandAllocator),
                    reinterpret_cast<void**>(&readbackAlloc_))) ||
                FAILED(device_->CreateCommandList(
                    0u,
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    readbackAlloc_,
                    nullptr,
                    __uuidof(ID3D12GraphicsCommandList),
                    reinterpret_cast<void**>(&readbackCmdList_)))) {
                diagnostics_ = "Failed to create D3D12 readback command list.";
                ShutdownLocked();
                return false;
            }
            readbackCmdList_->Close();
        }

        caps_ = DeviceCaps{};
        caps_.ndcYUp = true;
        caps_.ndcZZeroToOne = true;
        caps_.textureOriginTopLeft = true;
        caps_.supportsDynamicRendering = true;
        caps_.supportsBindless = true;
        caps_.supportsHdrScRgb = true;
        caps_.supportsHdrPq10 = true;
        caps_.supportsPersistentMap = true;
        caps_.supportsBc1To3 = true;
        caps_.supportsBc4To5 = true;
        caps_.supportsBc6To7 = true;
        caps_.supportsAstc = false;
        caps_.supportsCustomShaders = true;
        caps_.supportsGpuVectorStencil = true;
        caps_.requiresGrayscaleSdfText = false;
        caps_.maxFramesInFlight = kFrameSlotCount;
        caps_.maxTextureSize = std::min<std::uint32_t>(
            D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION,
            std::max<std::uint32_t>(256u, config.maxTextureSize));

        if (!CreateDescriptorHeapsLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateRootSignatureAndStaticResourcesLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateUploadRingLocked()) {
            ShutdownLocked();
            return false;
        }

        const std::uint32_t whitePixel = 0xFFFFFFFFu;
        TextureDesc whiteDesc{};
        whiteDesc.width = 1u;
        whiteDesc.height = 1u;
        whiteDesc.format = TextureFormat::RGBA8_UNORM;
        whiteDesc.debugName = "D3D12FallbackWhite";
        if (!CreateTextureInternalLocked(whiteDesc, &whitePixel, fallbackWhiteTex_)) {
            diagnostics_ = "Failed to create 1x1 fallback white D3D12 texture.";
            ShutdownLocked();
            return false;
        }

        initialized_ = true;
        beginFrameGeneration_.store(0u, std::memory_order_release);
        diagnostics_ = debugLayerActive_
            ? "D3D12RenderDevice initialized (DXIL SM6, Debug Layer active)."
            : "D3D12RenderDevice initialized (DXIL SM6).";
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
        if (!initialized_) {
            return;
        }

        currentFrameNumber_ = (frameNumber > currentFrameNumber_) ? frameNumber : (currentFrameNumber_ + 1u);
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        FrameSlotData& slot = slots_[activeSlot_];

        if (ownsDevice_ && fence_ && slot.fenceValue > 0u) {
            WaitForFenceValueLocked(slot.fenceValue);
        }

        if (ownsDevice_ && slot.cmdAlloc && cmdList_) {
            if (ownedCmdListOpen_) {
                cmdList_->Close();
                ownedCmdListOpen_ = false;
            }
            if (SUCCEEDED(slot.cmdAlloc->Reset()) && SUCCEEDED(cmdList_->Reset(slot.cmdAlloc, nullptr))) {
                ownedCmdListOpen_ = true;
            }
        }

        ProcessPendingReleasesLocked(false);

        if (slot.pages.size() > 1u) {
            for (std::size_t i = 1u; i < slot.pages.size(); ++i) {
                if (slot.pages[i].resource) {
                    slot.pages[i].resource->Unmap(0u, nullptr);
                    if (ownsDevice_) {
                        SafeRelease(slot.pages[i].resource);
                    } else {
                        QueuePendingReleaseLocked(
                            slot.pages[i].resource, nullptr, nullptr,
                            kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                        slot.pages[i].resource = nullptr;
                    }
                }
            }
            slot.pages.resize(1u);
        }
        if (!slot.overflowSrvHeaps.empty()) {
            for (OverflowSrvHeap& ov : slot.overflowSrvHeaps) {
                if (ov.heap) {
                    if (ownsDevice_) {
                        SafeRelease(ov.heap);
                    } else {
                        QueuePendingReleaseLocked(
                            nullptr, nullptr, ov.heap,
                            kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                        ov.heap = nullptr;
                    }
                }
            }
            slot.overflowSrvHeaps.clear();
        }
        if (!slot.pages.empty()) {
            slot.pages[0].usedBytes = 0u;
        }
        slot.vertexSlices.clear();
        slot.clipWSlices.clear();
        slot.dynamicIndexSlices.clear();
        slot.virtualVertexCursor = 0u;
        slot.virtualClipWCursorFloats = 0u;
        slot.virtualDynamicIndexCursor = 0u;
        slot.srvRingCursor = 0u;
        InvalidatePassStateCacheLocked();

        if (ownedCmdListOpen_) {
            FlushPendingUploadsLocked(cmdList_);
        }

        beginFrameGeneration_.fetch_add(1u, std::memory_order_acq_rel);
    }

    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept {
        return beginFrameGeneration_.load(std::memory_order_acquire);
    }

    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outByteOffset = 0u;
        if (!initialized_ || byteCount == 0u) {
            return nullptr;
        }
        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        const std::size_t virtualStart = (slot.virtualVertexCursor + 15u) & ~std::size_t{15u};

        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, alignedBytes, 16u, pageIdx, pageOffset)) {
            return nullptr;
        }

        MappedSlice slice{};
        slice.virtualStart = virtualStart;
        slice.sizeBytes = alignedBytes;
        slice.pageIdx = pageIdx;
        slice.pageOffset = pageOffset;
        slot.vertexSlices.push_back(slice);

        outByteOffset = virtualStart;
        slot.virtualVertexCursor = virtualStart + alignedBytes;
        return slot.pages[pageIdx].cpuPtr + pageOffset;
    }

    void UnmapVertices() {}

    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outFloatOffset = 0u;
        if (!initialized_ || floatCount == 0u) {
            return nullptr;
        }
        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t byteCount = floatCount * kClipWStrideBytes;
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        const std::size_t virtualStart = (slot.virtualClipWCursorFloats * kClipWStrideBytes + 15u) & ~std::size_t{15u};

        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, alignedBytes, 16u, pageIdx, pageOffset)) {
            return nullptr;
        }

        MappedSlice slice{};
        slice.virtualStart = virtualStart;
        slice.sizeBytes = alignedBytes;
        slice.pageIdx = pageIdx;
        slice.pageOffset = pageOffset;
        slot.clipWSlices.push_back(slice);

        outFloatOffset = virtualStart / kClipWStrideBytes;
        slot.virtualClipWCursorFloats = (virtualStart + alignedBytes) / kClipWStrideBytes;
        return reinterpret_cast<float*>(slot.pages[pageIdx].cpuPtr + pageOffset);
    }

    void UnmapClipW() {}

    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outIndexOffset = 0u;
        if (!initialized_ || indexCount == 0u) {
            return nullptr;
        }
        FrameSlotData& slot = slots_[activeSlot_];
        const std::size_t byteCount = indexCount * sizeof(std::uint16_t);
        const std::size_t alignedBytes = (byteCount + 15u) & ~std::size_t{15u};
        const std::size_t virtualStart = (slot.virtualDynamicIndexCursor * sizeof(std::uint16_t) + 15u) & ~std::size_t{15u};

        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, alignedBytes, 16u, pageIdx, pageOffset)) {
            return nullptr;
        }

        MappedSlice slice{};
        slice.virtualStart = virtualStart;
        slice.sizeBytes = alignedBytes;
        slice.pageIdx = pageIdx;
        slice.pageOffset = pageOffset;
        slot.dynamicIndexSlices.push_back(slice);

        outIndexOffset = virtualStart / sizeof(std::uint16_t);
        slot.virtualDynamicIndexCursor = (virtualStart + alignedBytes) / sizeof(std::uint16_t);
        return reinterpret_cast<std::uint16_t*>(slot.pages[pageIdx].cpuPtr + pageOffset);
    }

    void UnmapDynamicIndices() {}

    void EndFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        InvalidatePassStateCacheLocked();
        if (ownsDevice_ && ownedCmdListOpen_ && cmdList_ && queue_ && fence_) {
            FlushPendingUploadsLocked(cmdList_);
            cmdList_->Close();
            ownedCmdListOpen_ = false;
            ID3D12CommandList* lists[1]{cmdList_};
            queue_->ExecuteCommandLists(1u, lists);
            ++nextFenceValue_;
            (void)queue_->Signal(fence_, nextFenceValue_);
            slots_[activeSlot_].fenceValue = nextFenceValue_;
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
        if (!initialized_ || !device_ || !data || region.width == 0u || region.height == 0u) {
            return;
        }
        TextureSlot* slot = FindTextureMutableLocked(tex);
        if (!slot || !slot->resource || slot->isExternal || IsCompressedTextureFormat(slot->desc.format)) {
            return;
        }
        if (region.x >= slot->desc.width || region.y >= slot->desc.height) {
            return;
        }
        const std::uint32_t copyW = std::min(region.width, slot->desc.width - region.x);
        const std::uint32_t copyH = std::min(region.height, slot->desc.height - region.y);
        if (copyW == 0u || copyH == 0u) {
            return;
        }
        const std::uint32_t bpp = TextureFormatBytesPerPixelOrBlock(slot->desc.format);
        if (bpp == 0u) {
            return;
        }
        const std::uint32_t srcRowPitch = (rowPitch > 0u) ? rowPitch : (copyW * bpp);
        const std::uint32_t tightRowBytes = copyW * bpp;
        const std::uint32_t alignedPitch = (tightRowBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
            ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        const std::size_t uploadBytes = static_cast<std::size_t>(alignedPitch) * copyH;

        ID3D12Resource* stagingRes = nullptr;
        std::uint8_t* stagingCpu = nullptr;
        if (!CreateStagingUploadBufferLocked(uploadBytes, stagingRes, stagingCpu)) {
            return;
        }
        const auto* srcBytes = static_cast<const std::uint8_t*>(data);
        for (std::uint32_t y = 0u; y < copyH; ++y) {
            std::memcpy(
                stagingCpu + static_cast<std::size_t>(y) * alignedPitch,
                srcBytes + static_cast<std::size_t>(y) * srcRowPitch,
                tightRowBytes);
        }
        stagingRes->Unmap(0u, nullptr);

        PendingTextureRegionCopy op{};
        op.texture = slot->resource;
        op.textureHandle = tex;
        op.stagingBuffer = stagingRes;
        op.dxgiFormat = slot->dxgiFormat;
        op.dstX = region.x;
        op.dstY = region.y;
        op.width = copyW;
        op.height = copyH;
        op.rowPitch = alignedPitch;

        if (ownedCmdListOpen_ && cmdList_) {
            ExecuteTextureRegionCopyLocked(cmdList_, op);
        } else {
            pendingTextureCopies_.push_back(op);
        }
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !externalTex.IsValid()) {
            return TextureHandle::Invalid();
        }
        if (externalTex.backend != BackendKind::D3D12 &&
            externalTex.backend != BackendKind::CustomEngine) {
            return TextureHandle::Invalid();
        }
        ID3D12Resource* res = reinterpret_cast<ID3D12Resource*>(externalTex.primary);
        return WrapExternalResourceLocked(
            res,
            externalTex.width,
            externalTex.height,
            externalTex.format,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            externalTex.descriptor,
            externalTex.isSrgb);
    }

    TextureHandle WrapExternalResource(
        void* id3d12Resource,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        std::uint32_t initialResourceState,
        std::uint64_t externalGpuDescriptorPtr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_) {
            return TextureHandle::Invalid();
        }
        return WrapExternalResourceLocked(
            static_cast<ID3D12Resource*>(id3d12Resource),
            width,
            height,
            fmt,
            static_cast<D3D12_RESOURCE_STATES>(initialResourceState),
            externalGpuDescriptorPtr,
            IsSrgbTextureFormat(fmt));
    }

    void DestroyTexture(TextureHandle tex) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        DestroyTextureLocked(tex);
    }

    void DestroyTextureLocked(TextureHandle tex) noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(tex.id);
        if (idx0 >= textures_.size()) {
            return;
        }
        TextureSlot& slot = textures_[idx0];
        if (!slot.alive || slot.generation != ExtractGeneration(tex.id)) {
            return;
        }

        // Purge any un-executed pending inits/copies targeting this dead resource before retiring
        for (auto it = pendingTextureInits_.begin(); it != pendingTextureInits_.end();) {
            if (it->textureHandle == tex) {
                QueuePendingReleaseLocked(it->stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                it = pendingTextureInits_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = pendingTextureCopies_.begin(); it != pendingTextureCopies_.end();) {
            if (it->textureHandle == tex) {
                QueuePendingReleaseLocked(it->stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                it = pendingTextureCopies_.erase(it);
            } else {
                ++it;
            }
        }

        QueuePendingReleaseLocked(
            slot.resource,
            nullptr,
            nullptr,
            slot.cpuSrvSlot,
            slot.cpuSrvSlotSrgb,
            kInvalidDescSlot,
            slot.ownsExtDesc ? slot.extDescSlot : kInvalidDescSlot,
            slot.ownsExtDescSrgb ? slot.extDescSlotSrgb : kInvalidDescSlot);

        slot.resource = nullptr;
        slot.cpuSrvSlot = kInvalidDescSlot;
        slot.cpuSrvSlotSrgb = kInvalidDescSlot;
        slot.extDescSlot = kInvalidDescSlot;
        slot.extGpuDescPtr = 0u;
        slot.ownsExtDesc = false;
        slot.extDescSlotSrgb = kInvalidDescSlot;
        slot.extGpuDescPtrSrgb = 0u;
        slot.ownsExtDescSrgb = false;
        slot.alive = false;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.generation += 1u;
    }

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return RenderTargetHandle::Invalid();
        }

        if (desc.isExternalBackbuffer) {
            auto* extRes = static_cast<ID3D12Resource*>(desc.nativeTargetView);
            if (!extRes) {
                return RenderTargetHandle::Invalid();
            }
            const std::uint32_t rtvSlot = AllocateRtvSlotLocked();
            if (rtvSlot == kInvalidDescSlot) {
                return RenderTargetHandle::Invalid();
            }
            const D3D12_RESOURCE_DESC rd = extRes->GetDesc();
            DXGI_FORMAT fmt = rd.Format;
            if (fmt == DXGI_FORMAT_UNKNOWN) {
                fmt = ToDxgiFormat(desc.format);
            }
            fmt = ResolveTypelessFormat(fmt, IsSrgbTextureFormat(desc.format));

            D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtvDesc.Format = fmt;
            rtvDesc.ViewDimension = (rd.SampleDesc.Count > 1u)
                ? D3D12_RTV_DIMENSION_TEXTURE2DMS
                : D3D12_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(extRes, &rtvDesc, GetRtvCpuHandle(rtvSlot));
            extRes->AddRef();

            const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
            RenderTargetSlot& rt = renderTargets_[rtIdx0];
            rt.alive = true;
            rt.isExternalBackbuffer = true;
            rt.desc = desc;
            rt.dxgiFormat = fmt;
            rt.sampleCount = std::max<std::uint32_t>(1u, rd.SampleDesc.Count);
            rt.rtvSlot = rtvSlot;
            rt.extResource = extRes;
            rt.extState = D3D12_RESOURCE_STATE_PRESENT;
            rt.colorTexture = TextureHandle::Invalid();
            rt.dsvSlot = kInvalidDescSlot;
            rt.depthStencilResource = nullptr;
            if (desc.needStencil && dsvHeap_) {
                const std::uint32_t dsvSlot = AllocateDsvSlotLocked();
                if (dsvSlot != kInvalidDescSlot) {
                    D3D12_HEAP_PROPERTIES defHeap{};
                    defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
                    D3D12_RESOURCE_DESC dsd{};
                    dsd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                    dsd.Width = desc.width;
                    dsd.Height = desc.height;
                    dsd.DepthOrArraySize = 1u;
                    dsd.MipLevels = 1u;
                    dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                    dsd.SampleDesc.Count = rt.sampleCount;
                    dsd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                    dsd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
                    D3D12_CLEAR_VALUE dsClear{};
                    dsClear.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                    dsClear.DepthStencil.Depth = 1.0f;
                    dsClear.DepthStencil.Stencil = 0u;
                    ID3D12Resource* dsRes = nullptr;
                    if (SUCCEEDED(device_->CreateCommittedResource(
                            &defHeap, D3D12_HEAP_FLAG_NONE, &dsd, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                            &dsClear, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&dsRes))) && dsRes) {
                        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
                        dsvDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                        dsvDesc.ViewDimension = (rt.sampleCount > 1u)
                            ? D3D12_DSV_DIMENSION_TEXTURE2DMS
                            : D3D12_DSV_DIMENSION_TEXTURE2D;
                        device_->CreateDepthStencilView(dsRes, &dsvDesc, GetDsvCpuHandle(dsvSlot));
                        rt.depthStencilResource = dsRes;
                        rt.dsvSlot = dsvSlot;
                    } else {
                        FreeDsvSlotLocked(dsvSlot);
                    }
                }
            }
            return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
        }

        const DXGI_FORMAT dxgiFmt = ToDxgiFormat(desc.format);
        if (dxgiFmt == DXGI_FORMAT_UNKNOWN || IsCompressedTextureFormat(desc.format)) {
            return RenderTargetHandle::Invalid();
        }

        const std::uint32_t rtvSlot = AllocateRtvSlotLocked();
        if (rtvSlot == kInvalidDescSlot) {
            return RenderTargetHandle::Invalid();
        }
        const std::uint32_t cpuSrvSlot = AllocateCpuSrvSlotLocked();
        if (cpuSrvSlot == kInvalidDescSlot) {
            FreeRtvSlotLocked(rtvSlot);
            return RenderTargetHandle::Invalid();
        }

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Alignment = 0u;
        td.Width = desc.width;
        td.Height = desc.height;
        td.DepthOrArraySize = 1u;
        td.MipLevels = 1u;
        td.Format = dxgiFmt;
        td.SampleDesc.Count = std::max<std::uint32_t>(1u, desc.sampleCount);
        td.SampleDesc.Quality = 0u;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE optClear{};
        optClear.Format = dxgiFmt;
        optClear.Color[0] = 0.0f;
        optClear.Color[1] = 0.0f;
        optClear.Color[2] = 0.0f;
        optClear.Color[3] = 0.0f;

        const D3D12_HEAP_PROPERTIES defHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
        ID3D12Resource* texRes = nullptr;
        if (FAILED(device_->CreateCommittedResource(
                &defHeap,
                D3D12_HEAP_FLAG_NONE,
                &td,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                &optClear,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&texRes))) || !texRes) {
            FreeCpuSrvSlotLocked(cpuSrvSlot);
            FreeRtvSlotLocked(rtvSlot);
            return RenderTargetHandle::Invalid();
        }

        device_->CreateRenderTargetView(texRes, nullptr, GetRtvCpuHandle(rtvSlot));

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = dxgiFmt;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(texRes, &srvDesc, GetCpuSrvHandle(cpuSrvSlot));

        std::uint32_t extDescSlot = kInvalidDescSlot;
        std::uint64_t extGpuPtr = 0u;
        bool ownsExtDesc = false;
        if (config_.externalDescriptors.allocateDescriptor != nullptr) {
            std::uint64_t extCpuPtr = 0u;
            if (config_.externalDescriptors.allocateDescriptor(
                    config_.externalDescriptors.userData,
                    extDescSlot,
                    extCpuPtr,
                    extGpuPtr) && extCpuPtr != 0u) {
                device_->CreateShaderResourceView(texRes, &srvDesc, D3D12_CPU_DESCRIPTOR_HANDLE{extCpuPtr});
                ownsExtDesc = true;
            }
        }

        const std::uint32_t texIdx0 = AllocateTextureSlotLocked();
        TextureSlot& tSlot = textures_[texIdx0];
        tSlot.alive = true;
        tSlot.isExternal = false;
        tSlot.isRenderTarget = true;
        tSlot.resource = texRes;
        tSlot.currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        tSlot.dxgiFormat = dxgiFmt;
        tSlot.cpuSrvSlot = cpuSrvSlot;
        tSlot.cpuSrvSlotSrgb = kInvalidDescSlot;
        tSlot.extDescSlot = extDescSlot;
        tSlot.extGpuDescPtr = extGpuPtr;
        tSlot.ownsExtDesc = ownsExtDesc;
        tSlot.extDescSlotSrgb = kInvalidDescSlot;
        tSlot.extGpuDescPtrSrgb = 0u;
        tSlot.ownsExtDescSrgb = false;
        tSlot.desc = TextureDesc{};
        tSlot.desc.width = desc.width;
        tSlot.desc.height = desc.height;
        tSlot.desc.mipLevels = 1u;
        tSlot.desc.format = desc.format;
        tSlot.desc.isDynamic = true;
        tSlot.desc.isSrgb = IsSrgbTextureFormat(desc.format);
        const TextureHandle texHandle{MakeHandleId(texIdx0 + 1u, tSlot.generation)};

        const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
        RenderTargetSlot& rt = renderTargets_[rtIdx0];
        rt.alive = true;
        rt.isExternalBackbuffer = false;
        rt.desc = desc;
        rt.dxgiFormat = dxgiFmt;
        rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        rt.rtvSlot = rtvSlot;
        rt.dsvSlot = kInvalidDescSlot;
        rt.depthStencilResource = nullptr;
        rt.extResource = nullptr;
        rt.colorTexture = texHandle;
        rt.hasOptimizedClearColor = true;
        if (desc.needStencil && dsvHeap_) {
            const std::uint32_t dsvSlot = AllocateDsvSlotLocked();
            if (dsvSlot != kInvalidDescSlot) {
                D3D12_RESOURCE_DESC dsd{};
                dsd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                dsd.Alignment = 0u;
                dsd.Width = desc.width;
                dsd.Height = desc.height;
                dsd.DepthOrArraySize = 1u;
                dsd.MipLevels = 1u;
                dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                dsd.SampleDesc.Count = rt.sampleCount;
                dsd.SampleDesc.Quality = 0u;
                dsd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                dsd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

                D3D12_CLEAR_VALUE dsClear{};
                dsClear.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                dsClear.DepthStencil.Depth = 1.0f;
                dsClear.DepthStencil.Stencil = 0u;

                ID3D12Resource* dsRes = nullptr;
                if (SUCCEEDED(device_->CreateCommittedResource(
                        &defHeap,
                        D3D12_HEAP_FLAG_NONE,
                        &dsd,
                        D3D12_RESOURCE_STATE_DEPTH_WRITE,
                        &dsClear,
                        __uuidof(ID3D12Resource),
                        reinterpret_cast<void**>(&dsRes))) && dsRes) {
                    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
                    dsvDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                    dsvDesc.ViewDimension = (rt.sampleCount > 1u)
                        ? D3D12_DSV_DIMENSION_TEXTURE2DMS
                        : D3D12_DSV_DIMENSION_TEXTURE2D;
                    device_->CreateDepthStencilView(dsRes, &dsvDesc, GetDsvCpuHandle(dsvSlot));
                    rt.dsvSlot = dsvSlot;
                    rt.depthStencilResource = dsRes;
                } else {
                    FreeDsvSlotLocked(dsvSlot);
                }
            }
        }
        return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
    }

    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        return slot ? slot->colorTexture : TextureHandle::Invalid();
    }

    void DestroyRenderTarget(RenderTargetHandle rt) noexcept {
        TextureHandle texToDestroy = TextureHandle::Invalid();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::uint32_t idx0 = ExtractSlotIndex0(rt.id);
            if (idx0 >= renderTargets_.size()) {
                return;
            }
            RenderTargetSlot& slot = renderTargets_[idx0];
            if (!slot.alive || slot.generation != ExtractGeneration(rt.id)) {
                return;
            }

            QueuePendingReleaseLocked(
                slot.extResource,
                nullptr,
                nullptr,
                kInvalidDescSlot,
                kInvalidDescSlot,
                slot.rtvSlot,
                kInvalidDescSlot,
                kInvalidDescSlot,
                slot.depthStencilResource,
                slot.dsvSlot);

            texToDestroy = slot.colorTexture;
            slot.extResource = nullptr;
            slot.depthStencilResource = nullptr;
            slot.rtvSlot = kInvalidDescSlot;
            slot.dsvSlot = kInvalidDescSlot;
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
        if (!initialized_ || !device_) {
            return CustomShaderHandle::Invalid();
        }
        std::string err;
        if (!ValidateCustomShaderPackage(pkg, &err)) {
            diagnostics_ = err;
            return CustomShaderHandle::Invalid();
        }
        if (pkg.backend != BackendKind::D3D12 &&
            !(pkg.backend == BackendKind::CustomEngine && pkg.nativePipelineOrShader != nullptr)) {
            diagnostics_ = "D3D12RenderDevice only accepts BackendKind::D3D12 DXIL/DXBC shaders or native ID3D12PipelineState hooks.";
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
        slot.nativePso = nullptr;
        slot.vsBytecode.clear();
        slot.psBytecode.clear();
        slot.userParamBytes = std::min<std::uint32_t>(pkg.userParamBytes, kMaxCustomShaderUserParamBytes);
        slot.customTextureSlots = std::min<std::uint32_t>(pkg.customTextureSlots, kMaxCustomShaderTextureSlots);

        if (pkg.nativePipelineOrShader != nullptr && pkg.pixelBytecode == nullptr) {
            auto* pso = static_cast<ID3D12PipelineState*>(pkg.nativePipelineOrShader);
            pso->AddRef();
            slot.nativePso = pso;
        } else {
            CustomShaderPackage resolved = pkg;
            std::string entryStorage;
            bool parsedAshader = false;
            bool hasDxilPs = false;
            bool hasDxbcPs = false;
            if (pkg.vertexBytecode == nullptr && pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize >= 4u) {
                std::uint32_t magic = 0u;
                std::memcpy(&magic, pkg.pixelBytecode, sizeof(magic));
                if (magic == kAshaderMagic) {
                    parsedAshader = true;
                    if (!ParseAshaderPackage(
                            pkg.pixelBytecode,
                            pkg.pixelBytecodeSize,
                            BackendKind::D3D12,
                            resolved,
                            &entryStorage,
                            &err)) {
                        slot.alive = false;
                        diagnostics_ = err;
                        return CustomShaderHandle::Invalid();
                    }
                    const auto* rawBytes = static_cast<const std::uint8_t*>(pkg.pixelBytecode);
                    if (pkg.pixelBytecodeSize >= sizeof(AshaderFileHeader)) {
                        AshaderFileHeader hdr{};
                        std::memcpy(&hdr, rawBytes, sizeof(hdr));
                        const std::size_t entryPad = (hdr.entryPointBytes + 3u) & ~3u;
                        const std::size_t tableOff = sizeof(AshaderFileHeader) + entryPad;
                        const std::size_t tableBytes = static_cast<std::size_t>(hdr.blobCount) * sizeof(AshaderBlobEntry);
                        if (tableOff <= pkg.pixelBytecodeSize && tableBytes <= pkg.pixelBytecodeSize - tableOff) {
                            for (std::uint32_t bi = 0u; bi < hdr.blobCount; ++bi) {
                                AshaderBlobEntry be{};
                                std::memcpy(&be, rawBytes + tableOff + static_cast<std::size_t>(bi) * sizeof(AshaderBlobEntry), sizeof(be));
                                if (static_cast<ShaderStage>(be.stage) == ShaderStage::Pixel && be.size > 0u) {
                                    if (static_cast<ShaderTargetFormat>(be.targetFormat) == ShaderTargetFormat::Dxil) {
                                        hasDxilPs = true;
                                    } else if (static_cast<ShaderTargetFormat>(be.targetFormat) == ShaderTargetFormat::Dxbc) {
                                        hasDxbcPs = true;
                                    }
                                }
                            }
                        }
                    }
                    if (!hasDxilPs && !hasDxbcPs) {
                        slot.alive = false;
                        diagnostics_ = "D3D12 .ashader package missing required DXIL or DXBC pixel shader blob.";
                        return CustomShaderHandle::Invalid();
                    }
                    slot.userParamBytes = std::min<std::uint32_t>(resolved.userParamBytes, kMaxCustomShaderUserParamBytes);
                    slot.customTextureSlots = std::min<std::uint32_t>(resolved.customTextureSlots, kMaxCustomShaderTextureSlots);
                }
            }
            auto isDxContainer = [](const void* data, std::size_t sz) noexcept -> bool {
                if (!data || sz < 4u) return false;
                const auto* b = static_cast<const char*>(data);
                return b[0] == 'D' && b[1] == 'X' && b[2] == 'B' && b[3] == 'C';
            };
            if (resolved.pixelBytecode == nullptr || resolved.pixelBytecodeSize == 0u ||
                !isDxContainer(resolved.pixelBytecode, resolved.pixelBytecodeSize)) {
                slot.alive = false;
                diagnostics_ = "CustomShaderPackage requires valid DXIL/DXBC D3D12 pixel bytecode.";
                return CustomShaderHandle::Invalid();
            }
            const auto* psPtr = static_cast<const std::uint8_t*>(resolved.pixelBytecode);
            slot.psBytecode.assign(psPtr, psPtr + resolved.pixelBytecodeSize);
            if (resolved.vertexBytecode != nullptr && resolved.vertexBytecodeSize > 0u) {
                if (!isDxContainer(resolved.vertexBytecode, resolved.vertexBytecodeSize)) {
                    slot.alive = false;
                    slot.psBytecode.clear();
                    diagnostics_ = "CustomShaderPackage requires valid DXIL/DXBC D3D12 vertex bytecode.";
                    return CustomShaderHandle::Invalid();
                }
                const auto* vsPtr = static_cast<const std::uint8_t*>(resolved.vertexBytecode);
                slot.vsBytecode.assign(vsPtr, vsPtr + resolved.vertexBytecodeSize);
            } else {
                const ShaderTargetFormat vsFmt = (parsedAshader && hasDxbcPs && !hasDxilPs)
                    ? ShaderTargetFormat::Dxbc
                    : ShaderTargetFormat::Dxil;
                const ShaderBlobView plsVs = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, vsFmt, ShaderStage::Vertex);
                if (!plsVs.IsValid()) {
                    slot.alive = false;
                    slot.psBytecode.clear();
                    return CustomShaderHandle::Invalid();
                }
                const auto* vsPtr = static_cast<const std::uint8_t*>(plsVs.data);
                slot.vsBytecode.assign(vsPtr, vsPtr + plsVs.size);
            }
        }
        return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void UnregisterCustomShader(CustomShaderHandle handle) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::uint32_t idx0 = ExtractSlotIndex0(handle.id);
        if (idx0 >= customShaders_.size()) {
            return;
        }
        CustomShaderSlot& slot = customShaders_[idx0];
        if (!slot.alive || slot.generation != ExtractGeneration(handle.id)) {
            return;
        }
        for (auto it = psoCache_.begin(); it != psoCache_.end();) {
            if (it->first.customShaderId == handle.id) {
                QueuePendingReleaseLocked(nullptr, it->second, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                it = psoCache_.erase(it);
            } else {
                ++it;
            }
        }
        if (slot.nativePso) {
            QueuePendingReleaseLocked(nullptr, slot.nativePso, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
            slot.nativePso = nullptr;
        }
        slot.vsBytecode.clear();
        slot.psBytecode.clear();
        slot.alive = false;
        slot.shaderKey = 0u;
        slot.generation += 1u;
    }

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        if (!cl) {
            return;
        }
        FlushPendingUploadsLocked(cl);

        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!rtSlot || rtSlot->rtvSlot == kInvalidDescSlot) {
            return;
        }

        TransitionRenderTargetLocked(cl, *rtSlot, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu = GetRtvCpuHandle(rtSlot->rtvSlot);
        D3D12_CPU_DESCRIPTOR_HANDLE dsvCpu{};
        const bool hasDsv = (rtSlot->dsvSlot != kInvalidDescSlot);
        if (hasDsv) {
            dsvCpu = GetDsvCpuHandle(rtSlot->dsvSlot);
        }
        cl->OMSetRenderTargets(1u, &rtvCpu, FALSE, hasDsv ? &dsvCpu : nullptr);

        const D3D12_VIEWPORT vp{
            0.0f,
            0.0f,
            static_cast<float>(std::max<std::uint32_t>(1u, rtSlot->desc.width)),
            static_cast<float>(std::max<std::uint32_t>(1u, rtSlot->desc.height)),
            0.0f,
            1.0f};
        const D3D12_RECT sc{
            0,
            0,
            static_cast<LONG>(std::max<std::uint32_t>(1u, rtSlot->desc.width)),
            static_cast<LONG>(std::max<std::uint32_t>(1u, rtSlot->desc.height))};
        cl->RSSetViewports(1u, &vp);
        cl->RSSetScissorRects(1u, &sc);

        activeRtStack_.push_back(rt);

        if (clear.clearColor) {
            const bool matchesOptZero =
                rtSlot->hasOptimizedClearColor &&
                clear.color.r == 0.0f &&
                clear.color.g == 0.0f &&
                clear.color.b == 0.0f &&
                clear.color.a == 0.0f;
            if (matchesOptZero) {
                const float rgba[4]{0.0f, 0.0f, 0.0f, 0.0f};
                cl->ClearRenderTargetView(rtvCpu, rgba, 0u, nullptr);
            } else {
                ClearRenderTargetWithOpaqueQuadLocked(cl, *rtSlot, clear.color);
            }
        }
        if (hasDsv && (clear.clearStencil || clear.clearColor)) {
            cl->ClearDepthStencilView(dsvCpu, D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0u, 0u, nullptr);
        }
        InvalidatePassStateCacheLocked();
        cachedPass_.cmdList = cl;
    }

    void EndOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        if (!cl) {
            return;
        }
        InvalidatePassStateCacheLocked();
        for (auto it = activeRtStack_.rbegin(); it != activeRtStack_.rend(); ++it) {
            if (*it == rt) {
                activeRtStack_.erase(std::next(it).base());
                break;
            }
        }
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (rtSlot && !rtSlot->isExternalBackbuffer) {
            TransitionRenderTargetLocked(cl, *rtSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (!activeRtStack_.empty()) {
            RebindActiveRenderTargetLocked(cl);
            RestoreHostStateIfNeededLocked(cl, false);
        } else {
            RestoreHostStateIfNeededLocked(cl, true);
        }
    }

    void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || srcRect.width == 0u || srcRect.height == 0u) {
            return;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        if (!cl) {
            return;
        }
        InvalidatePassStateCacheLocked();
        FlushPendingUploadsLocked(cl);

        TextureSlot* srcSlot = FindTextureMutableLocked(srcSceneOrRt);
        RenderTargetSlot* dstSlot = FindRenderTargetMutableLocked(dstRt);
        if (!srcSlot || !srcSlot->resource || !dstSlot ||
            dstSlot->desc.width == 0u || dstSlot->desc.height == 0u) {
            return;
        }

        const std::uint32_t sx0 = std::min(srcRect.x, srcSlot->desc.width);
        const std::uint32_t sy0 = std::min(srcRect.y, srcSlot->desc.height);
        const std::uint32_t sx1 = std::min(srcRect.x + srcRect.width, srcSlot->desc.width);
        const std::uint32_t sy1 = std::min(srcRect.y + srcRect.height, srcSlot->desc.height);
        const std::uint32_t copyW = std::min(sx1 > sx0 ? (sx1 - sx0) : 0u, dstSlot->desc.width);
        const std::uint32_t copyH = std::min(sy1 > sy0 ? (sy1 - sy0) : 0u, dstSlot->desc.height);
        if (copyW == 0u || copyH == 0u) {
            return;
        }

        TextureSlot* dstTexSlot = dstSlot->colorTexture.IsValid()
            ? FindTextureMutableLocked(dstSlot->colorTexture)
            : nullptr;
        ID3D12Resource* dstRes = dstTexSlot ? dstTexSlot->resource : dstSlot->extResource;

        if (!dstSlot->isExternalBackbuffer &&
            dstRes &&
            AreDxgiFormatsCopyCompatible(srcSlot->dxgiFormat, dstSlot->dxgiFormat) &&
            srcSlot->resource != dstRes) {
            TransitionTextureLocked(cl, *srcSlot, D3D12_RESOURCE_STATE_COPY_SOURCE);
            TransitionRenderTargetLocked(cl, *dstSlot, D3D12_RESOURCE_STATE_COPY_DEST);

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = srcSlot->resource;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            srcLoc.SubresourceIndex = 0u;

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = dstRes;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0u;

            const D3D12_BOX box{sx0, sy0, 0u, sx0 + copyW, sy0 + copyH, 1u};
            cl->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, &box);

            TransitionTextureLocked(cl, *srcSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            TransitionRenderTargetLocked(cl, *dstSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (!activeRtStack_.empty()) {
                RebindActiveRenderTargetLocked(cl);
            }
            RestoreHostStateIfNeededLocked(cl, activeRtStack_.empty());
            return;
        }

        // Fallback for incompatible formats: draw mode-0 EffectPostProcess quad
        if (dstSlot->rtvSlot == kInvalidDescSlot) {
            return;
        }
        TransitionTextureLocked(cl, *srcSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        TransitionRenderTargetLocked(cl, *dstSlot, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu = GetRtvCpuHandle(dstSlot->rtvSlot);
        cl->OMSetRenderTargets(1u, &rtvCpu, FALSE, nullptr);

        const float dw = static_cast<float>(dstSlot->desc.width);
        const float dh = static_cast<float>(dstSlot->desc.height);
        const float srcW = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->desc.width));
        const float srcH = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->desc.height));
        const float u0 = static_cast<float>(sx0) / srcW;
        const float v0 = static_cast<float>(sy0) / srcH;
        const float u1 = static_cast<float>(sx0 + copyW) / srcW;
        const float v1 = static_cast<float>(sy0 + copyH) / srcH;

        const std::uint16_t prim = static_cast<std::uint16_t>(AeroPrimType::TexturedQuad);
        std::array<AeroVertex, 4> quad{
            AeroVertex{0.0f, 0.0f, u0, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{dw,   0.0f, u1, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{dw,   dh,   u1, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{0.0f, dh,   u0, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
        };
        FrameSlotData& slot = slots_[activeSlot_];
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (AllocateSlotRingMemoryLocked(slot, sizeof(quad), 16u, pageIdx, pageOffset) &&
            EnsureQuadIndexCapacityLocked(1u, cl)) {
            std::memcpy(slot.pages[pageIdx].cpuPtr + pageOffset, quad.data(), sizeof(quad));

            AeroGlobalsCBuffer globals{};
            globals.viewportSize[0] = dw;
            globals.viewportSize[1] = dh;
            globals.outputEncoding = static_cast<std::uint32_t>(dstSlot->desc.outputEncoding);
            globals.paperWhiteNits = dstSlot->desc.paperWhiteNits;
            globals.maxLuminanceNits = 1000.0f;
            globals.globalFlags = 4u; // bit 2: textureOriginTopLeft = 1

            EffectParamsCBuffer ep{};
            ep.effectMode = 0;
            ep.effectParams[0] = 1.0f;
            ep.effectParams[1] = 1.0f;
            ep.effectUvMin[0] = u0;
            ep.effectUvMin[1] = v0;
            ep.effectUvMax[0] = u1;
            ep.effectUvMax[1] = v1;

            const D3D12_GPU_VIRTUAL_ADDRESS b0Addr = AllocateConstantBufferLocked(slot, &globals, sizeof(globals));
            const D3D12_GPU_VIRTUAL_ADDRESS b1Addr = AllocateConstantBufferLocked(slot, &ep, sizeof(ep));
            PsoKey pk{};
            pk.pipeline = static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess);
            pk.rtvFormat = dstSlot->dxgiFormat;
            pk.blendMode = static_cast<std::uint8_t>(InternalBlendMode::Opaque);
            pk.hasPerspective3D = false;
            pk.sampleCount = dstSlot->sampleCount;
            ID3D12PipelineState* pso = GetOrCreatePsoLocked(pk);
            if (pso && b0Addr != 0u && b1Addr != 0u) {
                const D3D12_VIEWPORT vp{0.0f, 0.0f, dw, dh, 0.0f, 1.0f};
                const D3D12_RECT sc{0, 0, static_cast<LONG>(dstSlot->desc.width), static_cast<LONG>(dstSlot->desc.height)};
                cl->RSSetViewports(1u, &vp);
                cl->RSSetScissorRects(1u, &sc);
                BindCommonGraphicsStateLocked(cl, pso);
                const D3D12_VERTEX_BUFFER_VIEW vbvs[2]{
                    {slot.pages[pageIdx].gpuAddr + pageOffset, static_cast<UINT>(sizeof(quad)), static_cast<UINT>(kVertexStrideBytes)},
                    {defaultClipWBuffer_->GetGPUVirtualAddress(), sizeof(float), sizeof(float)},
                };
                cl->IASetVertexBuffers(0u, 2u, vbvs);
                cl->SetGraphicsRootConstantBufferView(0u, b0Addr);
                cl->SetGraphicsRootConstantBufferView(1u, b1Addr);
                if (BindTextureTablesLocked(cl, *srcSlot, false, *srcSlot, false)) {
                    cl->DrawIndexedInstanced(6u, 1u, 0u, 0, 0u);
                }
            }
        }

        if (!dstSlot->isExternalBackbuffer) {
            TransitionRenderTargetLocked(cl, *dstSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (!activeRtStack_.empty()) {
            RebindActiveRenderTargetLocked(cl);
        }
        InvalidatePassStateCacheLocked();
        RestoreHostStateIfNeededLocked(cl, activeRtStack_.empty());
    }

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) {
            return;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        if (!cl) {
            return;
        }
        if (cachedPass_.cmdList != cl || (saveAndRestoreState_ && activeRtStack_.empty())) {
            InvalidatePassStateCacheLocked();
            cachedPass_.cmdList = cl;
        }
        FlushPendingUploadsLocked(cl);

        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = std::max<std::size_t>(
                (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u,
                (static_cast<std::size_t>(cmd.vertexCount) + 3u) / 4u);
            if (!EnsureQuadIndexCapacityLocked(requiredQuads, cl)) {
                return;
            }
        }

        FrameSlotData& slot = slots_[activeSlot_];
        D3D12_VERTEX_BUFFER_VIEW vbvs[2]{};
        if (!ResolveVertexSliceLocked(slot, cmd.vertexByteOffset, cmd.vertexCount * kVertexStrideBytes, vbvs[0])) {
            return;
        }
        if (cmd.hasPerspective3D) {
            if (!ResolveClipWSliceLocked(slot, cmd.clipWFloatOffset, cmd.vertexCount * kClipWStrideBytes, vbvs[1])) {
                vbvs[1] = D3D12_VERTEX_BUFFER_VIEW{defaultClipWBuffer_->GetGPUVirtualAddress(), sizeof(float), sizeof(float)};
            }
        } else {
            vbvs[1] = D3D12_VERTEX_BUFFER_VIEW{defaultClipWBuffer_->GetGPUVirtualAddress(), sizeof(float), sizeof(float)};
        }

        DXGI_FORMAT activeRtvFmt = (config_.defaultBackbufferDxgiFormat != 0u)
            ? ResolveTypelessFormat(static_cast<DXGI_FORMAT>(config_.defaultBackbufferDxgiFormat), false)
            : DXGI_FORMAT_R8G8B8A8_UNORM;
        std::uint32_t activeSamples = 1u;
        if (!activeRtStack_.empty()) {
            if (const RenderTargetSlot* rtSlot = FindRenderTargetLocked(activeRtStack_.back())) {
                activeRtvFmt = rtSlot->dxgiFormat;
                activeSamples = rtSlot->sampleCount;
            }
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrScRgb) {
            activeRtvFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
        } else if (cmd.outputEncoding == OutputColorEncoding::HdrPq10) {
            activeRtvFmt = DXGI_FORMAT_R10G10B10A2_UNORM;
        }

        PsoKey pk{};
        pk.pipeline = static_cast<std::uint8_t>(cmd.pipeline);
        pk.customShaderId = (cmd.pipeline == RenderPipelineKind::CustomBrush) ? cmd.customShader.id : 0u;
        pk.rtvFormat = activeRtvFmt;
        pk.blendMode = static_cast<std::uint8_t>(ToInternalBlendMode(cmd.blendMode));
        pk.hasPerspective3D = cmd.hasPerspective3D;
        pk.sampleCount = activeSamples;
        pk.stencilMode = static_cast<std::uint8_t>(cmd.stencilMode);
        pk.stencilClipMask = static_cast<std::uint8_t>(cmd.stencilClipMask & 0xE0u);

        ID3D12PipelineState* pso = GetOrCreatePsoLocked(pk);
        if (!pso) {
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

        AeroGlobalsCBuffer globals{};
        globals.viewportSize[0] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess)
            ? static_cast<float>(vpW)
            : logicalVpW;
        globals.viewportSize[1] = (cmd.pipeline == RenderPipelineKind::EffectPostProcess)
            ? static_cast<float>(vpH)
            : logicalVpH;
        globals.quadHalfExtent[0] = 0.0f;
        globals.quadHalfExtent[1] = 0.0f;
        globals.outputEncoding = static_cast<std::uint32_t>(cmd.outputEncoding);
        globals.paperWhiteNits = cmd.paperWhiteNits;
        globals.maxLuminanceNits = 1000.0f;
        globals.globalFlags = 4u; // bit 2: textureOriginTopLeft = 1

        D3D12_GPU_VIRTUAL_ADDRESS b0Addr = 0u;
        if (cachedPass_.globalsValid &&
            cachedPass_.lastGlobalsAddr != 0u &&
            std::memcmp(&cachedPass_.lastGlobals, &globals, sizeof(globals)) == 0) {
            b0Addr = cachedPass_.lastGlobalsAddr;
        } else {
            b0Addr = AllocateConstantBufferLocked(slot, &globals, sizeof(globals));
            if (b0Addr == 0u) {
                return;
            }
            cachedPass_.lastGlobals = globals;
            cachedPass_.lastGlobalsAddr = b0Addr;
            cachedPass_.globalsValid = true;
        }

        D3D12_GPU_VIRTUAL_ADDRESS b1Addr = zeroB1GpuAddr_;
        TextureSlot* t0Slot = nullptr;
        TextureSlot* t1Slot = nullptr;
        bool t0PreferSrgb = false;
        bool t1PreferSrgb = false;
        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            t0Slot = ResolveTextureOrFallbackMutableLocked(cmd.uiAtlasTex);
            t1Slot = ResolveTextureOrFallbackMutableLocked(cmd.imageTex);
            t0PreferSrgb = false;
            t1PreferSrgb = RequiresSrgbImageView(cmd.outputEncoding);
        } else if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            const EffectUniformParams& srcEp = cmd.effectParams;
            EffectParamsCBuffer ep{};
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
            b1Addr = AllocateConstantBufferLocked(slot, &ep, sizeof(ep));
            t0Slot = ResolveTextureOrFallbackMutableLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackMutableLocked(cmd.auxTex);
        } else {
            std::array<std::uint8_t, kMaxCustomShaderUserParamBytes> userBuf{};
            const std::size_t copyBytes = std::min<std::size_t>(
                cmd.customUserParamBytes,
                kMaxCustomShaderUserParamBytes);
            if (copyBytes > 0u) {
                std::memcpy(userBuf.data(), cmd.customUserParams.data(), copyBytes);
            }
            b1Addr = AllocateConstantBufferLocked(slot, userBuf.data(), userBuf.size());
            t0Slot = ResolveTextureOrFallbackMutableLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackMutableLocked(cmd.auxTex);
        }

        if (!t0Slot || !t1Slot || b1Addr == 0u) {
            return;
        }

        TransitionTextureLocked(cl, *t0Slot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        TransitionTextureLocked(cl, *t1Slot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        if (!cachedPass_.vpValid || cachedPass_.vpW != vpW || cachedPass_.vpH != vpH) {
            const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(vpW), static_cast<float>(vpH), 0.0f, 1.0f};
            cl->RSSetViewports(1u, &vp);
            cachedPass_.vpValid = true;
            cachedPass_.vpW = vpW;
            cachedPass_.vpH = vpH;
        }
        D3D12_RECT sc{0, 0, static_cast<LONG>(vpW), static_cast<LONG>(vpH)};
        if (cmd.scissorActive) {
            const std::uint64_t x0 = std::min<std::uint64_t>(cmd.scissorRect.x, vpW);
            const std::uint64_t y0 = std::min<std::uint64_t>(cmd.scissorRect.y, vpH);
            const std::uint64_t x1 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(cmd.scissorRect.x) + static_cast<std::uint64_t>(cmd.scissorRect.width),
                vpW);
            const std::uint64_t y1 = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(cmd.scissorRect.y) + static_cast<std::uint64_t>(cmd.scissorRect.height),
                vpH);
            sc.left = static_cast<LONG>(x0);
            sc.top = static_cast<LONG>(y0);
            sc.right = static_cast<LONG>(std::max(x0, x1));
            sc.bottom = static_cast<LONG>(std::max(y0, y1));
        }
        if (!cachedPass_.scValid ||
            cachedPass_.sc.left != sc.left ||
            cachedPass_.sc.top != sc.top ||
            cachedPass_.sc.right != sc.right ||
            cachedPass_.sc.bottom != sc.bottom) {
            cl->RSSetScissorRects(1u, &sc);
            cachedPass_.scValid = true;
            cachedPass_.sc = sc;
        }

        D3D12_INDEX_BUFFER_VIEW dynIbv{};
        if (cmd.isIndexedDynamicMesh) {
            if (!ResolveDynamicIndexSliceLocked(
                    slot,
                    cmd.dynamicIndexOffset,
                    static_cast<std::size_t>(cmd.indexCount) * sizeof(std::uint16_t),
                    dynIbv)) {
                return;
            }
        }

        BindCommonGraphicsStateLocked(cl, pso, !cmd.isIndexedDynamicMesh);
        if (cmd.isIndexedDynamicMesh) {
            cl->IASetIndexBuffer(&dynIbv);
            if (cachedPass_.cmdList == cl) {
                cachedPass_.boundIbGpuAddr = dynIbv.BufferLocation;
                cachedPass_.boundIbSizeBytes = dynIbv.SizeInBytes;
            }
        }
        cl->IASetVertexBuffers(0u, 2u, vbvs);
        if (cachedPass_.boundB0Addr != b0Addr) {
            cl->SetGraphicsRootConstantBufferView(0u, b0Addr);
            cachedPass_.boundB0Addr = b0Addr;
        }
        if (cachedPass_.boundB1Addr != b1Addr) {
            cl->SetGraphicsRootConstantBufferView(1u, b1Addr);
            cachedPass_.boundB1Addr = b1Addr;
        }
        if (!BindTextureTablesLocked(cl, *t0Slot, t0PreferSrgb, *t1Slot, t1PreferSrgb)) {
            RestoreHostStateIfNeededLocked(cl, activeRtStack_.empty());
            return;
        }

        if (cmd.stencilMode != StencilBatchMode::None) {
            const UINT refVal = (cmd.stencilMode == StencilBatchMode::CoverAndZeroWinding ||
                                 cmd.stencilMode == StencilBatchMode::ClearClipBit)
                ? 0u
                : static_cast<UINT>(cmd.stencilClipMask & 0xE0u);
            cl->OMSetStencilRef(refVal);
        }
        if (cmd.isTriangleList) {
            cl->DrawInstanced(cmd.vertexCount, 1u, 0u, 0u);
        } else {
            cl->DrawIndexedInstanced(cmd.indexCount, 1u, 0u, 0, 0u);
        }
        drawBatchCount_ += 1u;

        RestoreHostStateIfNeededLocked(cl, activeRtStack_.empty());
    }

    void SetSaveAndRestoreState(bool enabled) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        saveAndRestoreState_ = enabled;
    }

    [[nodiscard]] bool SaveAndRestoreState() const noexcept {
        return saveAndRestoreState_;
    }

    [[nodiscard]] void* GetNativeResource(TextureHandle tex) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const TextureSlot* s = FindTextureLocked(tex);
        return s ? s->resource : nullptr;
    }

    [[nodiscard]] std::uint32_t GetTextureResourceState(TextureHandle tex) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const TextureSlot* s = FindTextureLocked(tex);
        return s ? static_cast<std::uint32_t>(s->currentState) : 0u;
    }

    void SetTextureResourceState(TextureHandle tex, std::uint32_t state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (TextureSlot* s = FindTextureMutableLocked(tex)) {
            s->currentState = static_cast<D3D12_RESOURCE_STATES>(state);
        }
    }

    [[nodiscard]] void* GetRenderTargetResource(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot) {
            return nullptr;
        }
        if (rtSlot->colorTexture.IsValid()) {
            const TextureSlot* tSlot = FindTextureLocked(rtSlot->colorTexture);
            return tSlot ? tSlot->resource : nullptr;
        }
        return rtSlot->extResource;
    }

    [[nodiscard]] std::uint32_t GetRenderTargetResourceState(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot) {
            return 0u;
        }
        if (rtSlot->colorTexture.IsValid()) {
            const TextureSlot* tSlot = FindTextureLocked(rtSlot->colorTexture);
            return tSlot ? static_cast<std::uint32_t>(tSlot->currentState) : 0u;
        }
        return static_cast<std::uint32_t>(rtSlot->extState);
    }

    void SetRenderTargetResourceState(RenderTargetHandle rt, std::uint32_t state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!rtSlot) {
            return;
        }
        if (rtSlot->colorTexture.IsValid()) {
            if (TextureSlot* tSlot = FindTextureMutableLocked(rtSlot->colorTexture)) {
                tSlot->currentState = static_cast<D3D12_RESOURCE_STATES>(state);
            }
        } else {
            rtSlot->extState = static_cast<D3D12_RESOURCE_STATES>(state);
        }
    }

    void TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (cl && rtSlot) {
            TransitionRenderTargetLocked(cl, *rtSlot, D3D12_RESOURCE_STATE_PRESENT);
        }
    }

    bool CopyRenderTarget(
        const NativeCommandContext& ctx,
        RenderTargetHandle srcRt,
        RenderTargetHandle dstRt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return false;
        }
        ID3D12GraphicsCommandList* cl = ResolveCommandListLocked(ctx);
        RenderTargetSlot* srcSlot = FindRenderTargetMutableLocked(srcRt);
        RenderTargetSlot* dstSlot = FindRenderTargetMutableLocked(dstRt);
        if (!cl || !srcSlot || !dstSlot) {
            return false;
        }
        auto getRes = [&](RenderTargetSlot& s) -> ID3D12Resource* {
            if (s.colorTexture.IsValid()) {
                TextureSlot* t = FindTextureMutableLocked(s.colorTexture);
                return t ? t->resource : nullptr;
            }
            return s.extResource;
        };
        ID3D12Resource* srcRes = getRes(*srcSlot);
        ID3D12Resource* dstRes = getRes(*dstSlot);
        if (!srcRes || !dstRes || srcRes == dstRes) {
            return false;
        }
        const D3D12_RESOURCE_DESC sDesc = srcRes->GetDesc();
        const D3D12_RESOURCE_DESC dDesc = dstRes->GetDesc();
        if (sDesc.Width != dDesc.Width ||
            sDesc.Height != dDesc.Height ||
            sDesc.SampleDesc.Count != dDesc.SampleDesc.Count ||
            !AreDxgiFormatsCopyCompatible(sDesc.Format, dDesc.Format)) {
            return false;
        }
        const D3D12_RESOURCE_STATES prevSrc = srcSlot->colorTexture.IsValid()
            ? FindTextureMutableLocked(srcSlot->colorTexture)->currentState
            : srcSlot->extState;
        const D3D12_RESOURCE_STATES prevDst = dstSlot->colorTexture.IsValid()
            ? FindTextureMutableLocked(dstSlot->colorTexture)->currentState
            : dstSlot->extState;

        TransitionRenderTargetLocked(cl, *srcSlot, D3D12_RESOURCE_STATE_COPY_SOURCE);
        TransitionRenderTargetLocked(cl, *dstSlot, D3D12_RESOURCE_STATE_COPY_DEST);
        cl->CopyResource(dstRes, srcRes);
        TransitionRenderTargetLocked(cl, *srcSlot, prevSrc);
        TransitionRenderTargetLocked(cl, *dstSlot, prevDst);
        return true;
    }

    [[nodiscard]] void* ActiveDevice() const noexcept { return device_; }
    [[nodiscard]] void* ActiveCommandQueue() const noexcept { return queue_; }
    [[nodiscard]] void* ActiveCommandList() const noexcept { return cmdList_; }
    [[nodiscard]] std::uint64_t CurrentFrameFenceValue() const noexcept { return nextFenceValue_; }

    void WaitForGpuIdle() {
        std::lock_guard<std::mutex> lock(mutex_);
        WaitForGpuIdleLocked();
        ProcessPendingReleasesLocked(true);
    }

    [[nodiscard]] bool IsDebugLayerActive() const noexcept { return debugLayerActive_; }

    std::size_t DrainDebugMessages(std::vector<D3D12DebugMessage>& outMessages) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!infoQueue_) {
            return 0u;
        }
        const UINT64 count = infoQueue_->GetNumStoredMessages();
        std::size_t added = 0u;
        std::vector<std::uint8_t> storage;
        for (UINT64 i = 0u; i < count; ++i) {
            SIZE_T msgSize = 0u;
            (void)infoQueue_->GetMessage(i, nullptr, &msgSize);
            if (msgSize == 0u) {
                continue;
            }
            storage.resize(msgSize);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(infoQueue_->GetMessage(i, msg, &msgSize))) {
                D3D12DebugMessage entry{};
                entry.severity = static_cast<std::uint32_t>(msg->Severity);
                entry.id = static_cast<std::uint32_t>(msg->ID);
                if (msg->pDescription && msg->DescriptionByteLength > 0u) {
                    entry.description.assign(msg->pDescription);
                }
                outMessages.push_back(std::move(entry));
                ++added;
            }
        }
        infoQueue_->ClearStoredMessages();
        return added;
    }

    [[nodiscard]] std::size_t DebugErrorAndWarningCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!infoQueue_) {
            return 0u;
        }
        const UINT64 count = infoQueue_->GetNumStoredMessages();
        std::size_t errWarn = 0u;
        std::vector<std::uint8_t> storage;
        for (UINT64 i = 0u; i < count; ++i) {
            SIZE_T msgSize = 0u;
            (void)infoQueue_->GetMessage(i, nullptr, &msgSize);
            if (msgSize == 0u) {
                continue;
            }
            storage.resize(msgSize);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(infoQueue_->GetMessage(i, msg, &msgSize))) {
                if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                    msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
                    msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING) {
                    ++errWarn;
                }
            }
        }
        return errWarn;
    }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !queue_ || (!fence_ && !idleFence_) || !readbackAlloc_ || !readbackCmdList_) {
            return false;
        }

        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot) {
            return false;
        }
        ID3D12Resource* srcRes = nullptr;
        D3D12_RESOURCE_STATES prevState = D3D12_RESOURCE_STATE_COMMON;
        if (rtSlot->colorTexture.IsValid()) {
            const TextureSlot* tSlot = FindTextureLocked(rtSlot->colorTexture);
            if (!tSlot || !tSlot->resource) {
                return false;
            }
            srcRes = tSlot->resource;
            prevState = tSlot->currentState;
        } else {
            srcRes = rtSlot->extResource;
            prevState = rtSlot->extState;
        }
        if (!srcRes) {
            return false;
        }

        const D3D12_RESOURCE_DESC rd = srcRes->GetDesc();
        const std::uint32_t rw = (width > 0u)
            ? std::min<std::uint32_t>(width, static_cast<std::uint32_t>(rd.Width))
            : static_cast<std::uint32_t>(rd.Width);
        const std::uint32_t rh = (height > 0u)
            ? std::min<std::uint32_t>(height, rd.Height)
            : rd.Height;
        if (rw == 0u || rh == 0u) {
            return false;
        }

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT numRows = 0u;
        UINT64 rowSizeBytes = 0u;
        UINT64 totalBytes = 0u;
        device_->GetCopyableFootprints(&rd, 0u, 1u, 0u, &footprint, &numRows, &rowSizeBytes, &totalBytes);
        if (totalBytes == 0u) {
            return false;
        }

        const D3D12_HEAP_PROPERTIES rbHeap = MakeHeapProps(D3D12_HEAP_TYPE_READBACK);
        const D3D12_RESOURCE_DESC rbDesc = MakeBufferDesc(totalBytes);
        ID3D12Resource* readbackBuf = nullptr;
        if (FAILED(device_->CreateCommittedResource(
                &rbHeap,
                D3D12_HEAP_FLAG_NONE,
                &rbDesc,
                D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&readbackBuf))) || !readbackBuf) {
            return false;
        }

        WaitForGpuIdleLocked();

        if (FAILED(readbackAlloc_->Reset()) || FAILED(readbackCmdList_->Reset(readbackAlloc_, nullptr))) {
            SafeRelease(readbackBuf);
            return false;
        }

        if (prevState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            const D3D12_RESOURCE_BARRIER b0 = MakeTransitionBarrier(srcRes, prevState, D3D12_RESOURCE_STATE_COPY_SOURCE);
            readbackCmdList_->ResourceBarrier(1u, &b0);
        }

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = srcRes;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0u;

        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = readbackBuf;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dstLoc.PlacedFootprint = footprint;
        readbackCmdList_->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, nullptr);

        if (prevState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            const D3D12_RESOURCE_BARRIER b1 = MakeTransitionBarrier(srcRes, D3D12_RESOURCE_STATE_COPY_SOURCE, prevState);
            readbackCmdList_->ResourceBarrier(1u, &b1);
        }

        readbackCmdList_->Close();
        ID3D12CommandList* lists[1]{readbackCmdList_};
        queue_->ExecuteCommandLists(1u, lists);
        WaitForGpuIdleLocked();

        void* mappedPtr = nullptr;
        D3D12_RANGE readRange{0u, static_cast<SIZE_T>(totalBytes)};
        if (FAILED(readbackBuf->Map(0u, &readRange, &mappedPtr)) || !mappedPtr) {
            SafeRelease(readbackBuf);
            return false;
        }

        outRgba8.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * 4u);
        const auto* srcBase = static_cast<const std::uint8_t*>(mappedPtr);
        const DXGI_FORMAT fmt = ResolveTypelessFormat(rd.Format, false);
        const std::uint32_t srcPitch = footprint.Footprint.RowPitch;

        for (std::uint32_t y = 0u; y < rh; ++y) {
            const std::uint8_t* row = srcBase + static_cast<std::size_t>(y) * srcPitch;
            std::uint8_t* dstRow = outRgba8.data() + static_cast<std::size_t>(y) * rw * 4u;
            if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = row[x * 4u + 2u];
                    dstRow[x * 4u + 1u] = row[x * 4u + 1u];
                    dstRow[x * 4u + 2u] = row[x * 4u + 0u];
                    dstRow[x * 4u + 3u] = row[x * 4u + 3u];
                }
            } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const auto* hrow = reinterpret_cast<const std::uint16_t*>(row);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 0u]));
                    dstRow[x * 4u + 1u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 1u]));
                    dstRow[x * 4u + 2u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 2u]));
                    dstRow[x * 4u + 3u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 3u]));
                }
            } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
                const auto* urow = reinterpret_cast<const std::uint32_t*>(row);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint32_t p = urow[x];
                    dstRow[x * 4u + 0u] = static_cast<std::uint8_t>(((p >> 0u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 1u] = static_cast<std::uint8_t>(((p >> 10u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 2u] = static_cast<std::uint8_t>(((p >> 20u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 3u] = static_cast<std::uint8_t>(((p >> 30u) & 0x3u) * 255u / 3u);
                }
            } else if (fmt == DXGI_FORMAT_R8_UNORM) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint8_t v = row[x];
                    dstRow[x * 4u + 0u] = v;
                    dstRow[x * 4u + 1u] = v;
                    dstRow[x * 4u + 2u] = v;
                    dstRow[x * 4u + 3u] = 255u;
                }
            } else {
                std::memcpy(dstRow, row, static_cast<std::size_t>(rw) * 4u);
            }
        }

        const D3D12_RANGE emptyWrite{0u, 0u};
        readbackBuf->Unmap(0u, &emptyWrite);
        SafeRelease(readbackBuf);
        return true;
    }

    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept { return stateRestoreCount_; }
    [[nodiscard]] std::size_t PsoCacheSize() const noexcept { return psoCache_.size(); }
    [[nodiscard]] std::size_t RingGrowthCount() const noexcept { return ringGrowthCount_; }
    [[nodiscard]] std::size_t PendingReleaseCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return pendingReleases_.size();
    }
    [[nodiscard]] bool HasInfoQueue() const noexcept { return infoQueue_ != nullptr; }

private:
    struct UploadPage {
        ID3D12Resource* resource = nullptr;
        std::uint8_t* cpuPtr = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS gpuAddr = 0u;
        std::size_t capacityBytes = 0u;
        std::size_t usedBytes = 0u;
    };

    struct MappedSlice {
        std::size_t virtualStart = 0u;
        std::size_t sizeBytes = 0u;
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
    };

    struct OverflowSrvHeap {
        ID3D12DescriptorHeap* heap = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
        std::uint32_t capacity = 0u;
        std::uint32_t cursor = 0u;
    };

    struct FrameSlotData {
        ID3D12CommandAllocator* cmdAlloc = nullptr;
        std::uint64_t fenceValue = 0u;
        std::vector<UploadPage> pages;
        std::vector<OverflowSrvHeap> overflowSrvHeaps;
        std::vector<MappedSlice> vertexSlices;
        std::vector<MappedSlice> clipWSlices;
        std::vector<MappedSlice> dynamicIndexSlices;
        std::size_t virtualVertexCursor = 0u;
        std::size_t virtualClipWCursorFloats = 0u;
        std::size_t virtualDynamicIndexCursor = 0u;
        std::uint32_t srvRingCursor = 0u;
    };

    struct PendingRelease {
        ID3D12Resource* resource = nullptr;
        ID3D12Resource* extraResource = nullptr;
        ID3D12PipelineState* pso = nullptr;
        ID3D12DescriptorHeap* heap = nullptr;
        std::uint32_t cpuSrvSlot = kInvalidDescSlot;
        std::uint32_t cpuSrvSlot2 = kInvalidDescSlot;
        std::uint32_t rtvSlot = kInvalidDescSlot;
        std::uint32_t dsvSlot = kInvalidDescSlot;
        std::uint32_t extDescSlot = kInvalidDescSlot;
        std::uint32_t extDescSlot2 = kInvalidDescSlot;
        std::uint64_t retireFence = 0u;
        std::uint64_t retireFrame = 0u;
    };

    struct PendingBufferUpload {
        ID3D12Resource* dstBuffer = nullptr;
        ID3D12Resource* stagingBuffer = nullptr;
        std::size_t bytes = 0u;
        D3D12_RESOURCE_STATES afterState = D3D12_RESOURCE_STATE_COMMON;
    };

    struct PendingTextureInitUpload {
        ID3D12Resource* texture = nullptr;
        TextureHandle textureHandle{};
        ID3D12Resource* stagingBuffer = nullptr;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        std::uint32_t mipLevels = 1u;
        std::uint32_t blockExt = 1u;
        std::uint32_t unitBytes = 4u;
        std::vector<std::size_t> mipOffsets;
        std::vector<std::uint32_t> mipPitches;
    };

    struct PendingTextureRegionCopy {
        ID3D12Resource* texture = nullptr;
        TextureHandle textureHandle{};
        ID3D12Resource* stagingBuffer = nullptr;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        std::uint32_t dstX = 0u;
        std::uint32_t dstY = 0u;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        std::uint32_t rowPitch = 0u;
    };

    struct TextureSlot {
        bool alive = false;
        bool isExternal = false;
        bool isRenderTarget = false;
        std::uint32_t generation = 1u;
        TextureDesc desc{};
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        ID3D12Resource* resource = nullptr;
        D3D12_RESOURCE_STATES currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        std::uint32_t cpuSrvSlot = kInvalidDescSlot;
        std::uint32_t cpuSrvSlotSrgb = kInvalidDescSlot;
        std::uint32_t extDescSlot = kInvalidDescSlot;
        std::uint64_t extGpuDescPtr = 0u;
        bool ownsExtDesc = false;
        std::uint32_t extDescSlotSrgb = kInvalidDescSlot;
        std::uint64_t extGpuDescPtrSrgb = 0u;
        bool ownsExtDescSrgb = false;
    };

    struct RenderTargetSlot {
        bool alive = false;
        bool isExternalBackbuffer = false;
        bool hasOptimizedClearColor = false;
        std::uint32_t generation = 1u;
        RenderTargetDesc desc{};
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        std::uint32_t sampleCount = 1u;
        std::uint32_t rtvSlot = kInvalidDescSlot;
        std::uint32_t dsvSlot = kInvalidDescSlot;
        ID3D12Resource* depthStencilResource = nullptr;
        ID3D12Resource* extResource = nullptr;
        D3D12_RESOURCE_STATES extState = D3D12_RESOURCE_STATE_PRESENT;
        TextureHandle colorTexture{};
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        std::uint64_t shaderKey = 0u;
        ID3D12PipelineState* nativePso = nullptr;
        std::vector<std::uint8_t> vsBytecode;
        std::vector<std::uint8_t> psBytecode;
        std::uint32_t userParamBytes = 0u;
        std::uint32_t customTextureSlots = 0u;
    };

    void WaitForFenceValueLocked(std::uint64_t targetFence) const noexcept {
        if (!fence_ || targetFence == 0u) {
            return;
        }
        if (fence_->GetCompletedValue() >= targetFence) {
            return;
        }
        if (fenceEvent_) {
            if (SUCCEEDED(fence_->SetEventOnCompletion(targetFence, fenceEvent_))) {
                (void)WaitForSingleObjectEx(fenceEvent_, INFINITE, FALSE);
            }
        }
    }

    void WaitForGpuIdleLocked() const noexcept {
        if (!queue_) {
            return;
        }
        if (ownsFence_ && fence_) {
            const std::uint64_t waitVal = ++nextFenceValue_;
            if (SUCCEEDED(queue_->Signal(fence_, waitVal))) {
                WaitForFenceValueLocked(waitVal);
            }
        } else if (idleFence_ && idleFenceEvent_) {
            const std::uint64_t waitVal = ++idleFenceValue_;
            if (SUCCEEDED(queue_->Signal(idleFence_, waitVal))) {
                if (idleFence_->GetCompletedValue() < waitVal) {
                    if (SUCCEEDED(idleFence_->SetEventOnCompletion(waitVal, idleFenceEvent_))) {
                        (void)WaitForSingleObjectEx(idleFenceEvent_, INFINITE, FALSE);
                    }
                }
            }
        }
    }

    void ShutdownLocked() noexcept {
        if (ownsDevice_ && queue_ && fence_) {
            WaitForGpuIdleLocked();
        }
        if (ownedCmdListOpen_ && cmdList_) {
            cmdList_->Close();
            ownedCmdListOpen_ = false;
        }

        for (auto& op : pendingBufferUploads_) {
            SafeRelease(op.stagingBuffer);
        }
        pendingBufferUploads_.clear();
        for (auto& op : pendingTextureInits_) {
            SafeRelease(op.stagingBuffer);
        }
        pendingTextureInits_.clear();
        for (auto& op : pendingTextureCopies_) {
            SafeRelease(op.stagingBuffer);
        }
        pendingTextureCopies_.clear();

        for (auto& rt : renderTargets_) {
            if (rt.alive && rt.extResource) {
                QueuePendingReleaseLocked(rt.extResource, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, rt.rtvSlot, kInvalidDescSlot, kInvalidDescSlot);
                rt.extResource = nullptr;
                rt.rtvSlot = kInvalidDescSlot;
            }
            rt.alive = false;
            rt.colorTexture = TextureHandle::Invalid();
        }
        renderTargets_.clear();

        for (auto& tex : textures_) {
            if (tex.alive) {
                QueuePendingReleaseLocked(
                    tex.resource,
                    nullptr,
                    nullptr,
                    tex.cpuSrvSlot,
                    tex.cpuSrvSlotSrgb,
                    kInvalidDescSlot,
                    tex.ownsExtDesc ? tex.extDescSlot : kInvalidDescSlot,
                    tex.ownsExtDescSrgb ? tex.extDescSlotSrgb : kInvalidDescSlot);
                tex.resource = nullptr;
                tex.cpuSrvSlot = kInvalidDescSlot;
                tex.cpuSrvSlotSrgb = kInvalidDescSlot;
                tex.extDescSlot = kInvalidDescSlot;
                tex.ownsExtDesc = false;
                tex.extDescSlotSrgb = kInvalidDescSlot;
                tex.ownsExtDescSrgb = false;
            }
            tex.alive = false;
        }
        textures_.clear();
        fallbackWhiteTex_ = TextureHandle::Invalid();

        for (auto& kv : psoCache_) {
            SafeRelease(kv.second);
        }
        psoCache_.clear();

        for (auto& cs : customShaders_) {
            SafeRelease(cs.nativePso);
            cs.vsBytecode.clear();
            cs.psBytecode.clear();
            cs.alive = false;
        }
        customShaders_.clear();

        ProcessPendingReleasesLocked(true);

        for (auto& slot : slots_) {
            for (auto& p : slot.pages) {
                if (p.resource) {
                    p.resource->Unmap(0u, nullptr);
                    SafeRelease(p.resource);
                }
            }
            slot.pages.clear();
            for (auto& ov : slot.overflowSrvHeaps) {
                SafeRelease(ov.heap);
            }
            slot.overflowSrvHeaps.clear();
            slot.vertexSlices.clear();
            slot.clipWSlices.clear();
            SafeRelease(slot.cmdAlloc);
            slot.fenceValue = 0u;
        }

        if (zeroB1Buffer_) {
            SafeRelease(zeroB1Buffer_);
            zeroB1GpuAddr_ = 0u;
        }
        SafeRelease(defaultClipWBuffer_);
        SafeRelease(quadIb_);
        quadIbCapacity_ = 0u;
        SafeRelease(rootSignature_);
        SafeRelease(rtvHeap_);
        SafeRelease(dsvHeap_);
        SafeRelease(cpuSrvHeap_);
        SafeRelease(shaderVisibleSrvHeap_);
        rtvFreeList_.clear();
        dsvFreeList_.clear();
        cpuSrvFreeList_.clear();
        activeRtStack_.clear();

        SafeRelease(readbackCmdList_);
        SafeRelease(readbackAlloc_);
        SafeRelease(cmdList_);
        if (idleFenceEvent_) {
            CloseHandle(idleFenceEvent_);
            idleFenceEvent_ = nullptr;
        }
        SafeRelease(idleFence_);
        if (fenceEvent_) {
            CloseHandle(fenceEvent_);
            fenceEvent_ = nullptr;
        }
        SafeRelease(fence_);
        SafeRelease(queue_);
        SafeRelease(infoQueue_);
        SafeRelease(device_);

        if (dxgiModule_) {
            FreeLibrary(dxgiModule_);
            dxgiModule_ = nullptr;
        }
        if (d3d12Module_) {
            FreeLibrary(d3d12Module_);
            d3d12Module_ = nullptr;
        }

        ownsDevice_ = false;
        ownsQueue_ = false;
        ownsFence_ = false;
        debugLayerActive_ = false;
        initialized_ = false;
        activeSlot_ = 0u;
        currentFrameNumber_ = 0u;
        nextFenceValue_ = 0u;
        idleFenceValue_ = 0u;
        drawBatchCount_ = 0u;
        stateRestoreCount_ = 0u;
        ringGrowthCount_ = 0u;
        beginFrameGeneration_.store(0u, std::memory_order_release);
    }

    bool CreateDescriptorHeapsLocked() {
        rtvIncSize_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        dsvIncSize_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        srvIncSize_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
        rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvDesc.NumDescriptors = kMaxRtvDescriptors;
        rtvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(device_->CreateDescriptorHeap(&rtvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&rtvHeap_))) || !rtvHeap_) {
            diagnostics_ = "Failed to create D3D12 RTV descriptor heap.";
            return false;
        }
        rtvHeapStart_ = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
        rtvFreeList_.resize(kMaxRtvDescriptors);
        for (std::uint32_t i = 0u; i < kMaxRtvDescriptors; ++i) {
            rtvFreeList_[i] = kMaxRtvDescriptors - 1u - i;
        }

        D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
        dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        dsvDesc.NumDescriptors = kMaxDsvDescriptors;
        dsvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (SUCCEEDED(device_->CreateDescriptorHeap(&dsvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&dsvHeap_))) && dsvHeap_) {
            dsvHeapStart_ = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
            dsvFreeList_.resize(kMaxDsvDescriptors);
            for (std::uint32_t i = 0u; i < kMaxDsvDescriptors; ++i) {
                dsvFreeList_[i] = kMaxDsvDescriptors - 1u - i;
            }
        }

        D3D12_DESCRIPTOR_HEAP_DESC cpuSrvDesc{};
        cpuSrvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        cpuSrvDesc.NumDescriptors = kMaxCpuSrvDescriptors;
        cpuSrvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(device_->CreateDescriptorHeap(&cpuSrvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&cpuSrvHeap_))) || !cpuSrvHeap_) {
            diagnostics_ = "Failed to create D3D12 CPU SRV staging heap.";
            return false;
        }
        cpuSrvHeapStart_ = cpuSrvHeap_->GetCPUDescriptorHandleForHeapStart();
        cpuSrvFreeList_.resize(kMaxCpuSrvDescriptors);
        for (std::uint32_t i = 0u; i < kMaxCpuSrvDescriptors; ++i) {
            cpuSrvFreeList_[i] = kMaxCpuSrvDescriptors - 1u - i;
        }

        ringSrvsPerSlot_ = std::max<std::uint32_t>(64u, config_.ringSrvDescriptorsPerSlot);
        D3D12_DESCRIPTOR_HEAP_DESC svDesc{};
        svDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        svDesc.NumDescriptors = kFrameSlotCount * ringSrvsPerSlot_;
        svDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device_->CreateDescriptorHeap(&svDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&shaderVisibleSrvHeap_))) || !shaderVisibleSrvHeap_) {
            diagnostics_ = "Failed to create D3D12 shader-visible ring descriptor heap.";
            return false;
        }
        svSrvCpuStart_ = shaderVisibleSrvHeap_->GetCPUDescriptorHandleForHeapStart();
        svSrvGpuStart_ = shaderVisibleSrvHeap_->GetGPUDescriptorHandleForHeapStart();
        return true;
    }

    bool CreateRootSignatureAndStaticResourcesLocked() {
        D3D12_DESCRIPTOR_RANGE rangeT0{};
        rangeT0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT0.NumDescriptors = 1u;
        rangeT0.BaseShaderRegister = 0u;
        rangeT0.RegisterSpace = 0u;
        rangeT0.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_DESCRIPTOR_RANGE rangeT1{};
        rangeT1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        rangeT1.NumDescriptors = 1u;
        rangeT1.BaseShaderRegister = 1u;
        rangeT1.RegisterSpace = 0u;
        rangeT1.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0u;
        params[0].Descriptor.RegisterSpace = 0u;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor.ShaderRegister = 1u;
        params[1].Descriptor.RegisterSpace = 0u;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1u;
        params[2].DescriptorTable.pDescriptorRanges = &rangeT0;
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1u;
        params[3].DescriptorTable.pDescriptorRanges = &rangeT1;
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        for (UINT s = 0u; s < 2u; ++s) {
            samplers[s].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            samplers[s].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samplers[s].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samplers[s].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            samplers[s].MipLODBias = 0.0f;
            samplers[s].MaxAnisotropy = 1u;
            samplers[s].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            samplers[s].BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
            samplers[s].MinLOD = 0.0f;
            samplers[s].MaxLOD = D3D12_FLOAT32_MAX;
            samplers[s].ShaderRegister = s;
            samplers[s].RegisterSpace = 0u;
            samplers[s].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 4u;
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = 2u;
        rsDesc.pStaticSamplers = samplers;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ID3DBlob* serialized = nullptr;
        ID3DBlob* errBlob = nullptr;
        const HRESULT serHr = pfnSerializeRootSig_(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &serialized, &errBlob);
        SafeRelease(errBlob);
        if (FAILED(serHr) || !serialized) {
            SafeRelease(serialized);
            diagnostics_ = "D3D12SerializeRootSignature failed.";
            return false;
        }
        const HRESULT rootHr = device_->CreateRootSignature(
            0u,
            serialized->GetBufferPointer(),
            serialized->GetBufferSize(),
            __uuidof(ID3D12RootSignature),
            reinterpret_cast<void**>(&rootSignature_));
        SafeRelease(serialized);
        if (FAILED(rootHr) || !rootSignature_) {
            diagnostics_ = "ID3D12Device::CreateRootSignature failed.";
            return false;
        }

        // Static 256-byte zeroed b1 CBV
        const D3D12_HEAP_PROPERTIES upHeap = MakeHeapProps(D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RESOURCE_DESC zDesc = MakeBufferDesc(256u);
        if (FAILED(device_->CreateCommittedResource(
                &upHeap,
                D3D12_HEAP_FLAG_NONE,
                &zDesc,
                D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&zeroB1Buffer_))) || !zeroB1Buffer_) {
            return false;
        }
        void* zPtr = nullptr;
        const D3D12_RANGE emptyRead{0u, 0u};
        if (SUCCEEDED(zeroB1Buffer_->Map(0u, &emptyRead, &zPtr)) && zPtr) {
            std::memset(zPtr, 0, 256u);
            zeroB1Buffer_->Unmap(0u, nullptr);
        }
        zeroB1GpuAddr_ = zeroB1Buffer_->GetGPUVirtualAddress();

        // Static default 4-byte {1.0f} clipW buffer on DEFAULT heap via pending buffer upload
        const D3D12_HEAP_PROPERTIES defHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
        const D3D12_RESOURCE_DESC cwDesc = MakeBufferDesc(sizeof(float));
        if (FAILED(device_->CreateCommittedResource(
                &defHeap,
                D3D12_HEAP_FLAG_NONE,
                &cwDesc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&defaultClipWBuffer_))) || !defaultClipWBuffer_) {
            return false;
        }
        ID3D12Resource* cwStage = nullptr;
        std::uint8_t* cwCpu = nullptr;
        if (!CreateStagingUploadBufferLocked(sizeof(float), cwStage, cwCpu)) {
            return false;
        }
        const float one = 1.0f;
        std::memcpy(cwCpu, &one, sizeof(one));
        cwStage->Unmap(0u, nullptr);
        pendingBufferUploads_.push_back(PendingBufferUpload{
            defaultClipWBuffer_,
            cwStage,
            sizeof(float),
            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER});

        const std::size_t initQuads = std::max<std::size_t>(1024u, config_.initialQuadCapacity);
        if (!EnsureQuadIndexCapacityLocked(initQuads)) {
            diagnostics_ = "Failed to initialize D3D12 quad index buffer.";
            return false;
        }
        return true;
    }

    bool CreateUploadRingLocked() {
        const std::size_t slotBytes = std::max<std::size_t>(64u * 1024u, config_.ringUploadBytesPerSlot);
        for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            UploadPage page{};
            if (!CreateUploadPageLocked(slotBytes, page)) {
                diagnostics_ = "Failed to create D3D12 persistent-mapped upload ring page.";
                return false;
            }
            slots_[i].pages.push_back(page);
        }
        return true;
    }

    bool CreateUploadPageLocked(std::size_t capacityBytes, UploadPage& outPage) {
        outPage = UploadPage{};
        const D3D12_HEAP_PROPERTIES upHeap = MakeHeapProps(D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RESOURCE_DESC bd = MakeBufferDesc(capacityBytes);
        if (FAILED(device_->CreateCommittedResource(
                &upHeap,
                D3D12_HEAP_FLAG_NONE,
                &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&outPage.resource))) || !outPage.resource) {
            return false;
        }
        void* mapped = nullptr;
        const D3D12_RANGE emptyRead{0u, 0u};
        if (FAILED(outPage.resource->Map(0u, &emptyRead, &mapped)) || !mapped) {
            SafeRelease(outPage.resource);
            return false;
        }
        outPage.cpuPtr = static_cast<std::uint8_t*>(mapped);
        outPage.gpuAddr = outPage.resource->GetGPUVirtualAddress();
        outPage.capacityBytes = capacityBytes;
        outPage.usedBytes = 0u;
        return true;
    }

    bool AllocateSlotRingMemoryLocked(
        FrameSlotData& slot,
        std::size_t bytes,
        std::size_t alignment,
        std::size_t& outPageIdx,
        std::size_t& outPageOffset) {
        const std::size_t mask = alignment - 1u;
        for (std::size_t i = 0u; i < slot.pages.size(); ++i) {
            UploadPage& p = slot.pages[i];
            const std::size_t alignedOff = (p.usedBytes + mask) & ~mask;
            if (alignedOff + bytes <= p.capacityBytes) {
                p.usedBytes = alignedOff + bytes;
                outPageIdx = i;
                outPageOffset = alignedOff;
                return true;
            }
        }
        const std::size_t defaultPageBytes = std::max<std::size_t>(64u * 1024u, config_.ringUploadBytesPerSlot);
        const std::size_t newCap = std::max(defaultPageBytes, (bytes + mask) & ~mask);
        UploadPage extra{};
        if (!CreateUploadPageLocked(newCap, extra)) {
            return false;
        }
        extra.usedBytes = bytes;
        slot.pages.push_back(extra);
        ringGrowthCount_ += 1u;
        outPageIdx = slot.pages.size() - 1u;
        outPageOffset = 0u;
        return true;
    }

    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS AllocateConstantBufferLocked(
        FrameSlotData& slot,
        const void* srcData,
        std::size_t bytes) {
        const std::size_t alignedBytes = (bytes + 255u) & ~std::size_t{255u};
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, alignedBytes, 256u, pageIdx, pageOffset)) {
            return 0u;
        }
        std::memcpy(slot.pages[pageIdx].cpuPtr + pageOffset, srcData, bytes);
        return slot.pages[pageIdx].gpuAddr + pageOffset;
    }

    bool CreateStagingUploadBufferLocked(
        std::size_t bytes,
        ID3D12Resource*& outRes,
        std::uint8_t*& outCpuPtr) {
        outRes = nullptr;
        outCpuPtr = nullptr;
        const D3D12_HEAP_PROPERTIES upHeap = MakeHeapProps(D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RESOURCE_DESC bd = MakeBufferDesc(std::max<std::size_t>(256u, bytes));
        if (FAILED(device_->CreateCommittedResource(
                &upHeap,
                D3D12_HEAP_FLAG_NONE,
                &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&outRes))) || !outRes) {
            return false;
        }
        void* p = nullptr;
        const D3D12_RANGE emptyRead{0u, 0u};
        if (FAILED(outRes->Map(0u, &emptyRead, &p)) || !p) {
            SafeRelease(outRes);
            return false;
        }
        outCpuPtr = static_cast<std::uint8_t*>(p);
        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t requiredQuads, ID3D12GraphicsCommandList* cl = nullptr) {
        if (quadIb_ && requiredQuads <= quadIbCapacity_) {
            return true;
        }
        const std::size_t targetQuads = std::max<std::size_t>(
            requiredQuads,
            std::max<std::size_t>(1024u, quadIbCapacity_ * 2u));
        const std::size_t bytes = targetQuads * 6u * sizeof(std::uint32_t);

        const D3D12_HEAP_PROPERTIES defHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
        const D3D12_RESOURCE_DESC ibDesc = MakeBufferDesc(bytes);
        ID3D12Resource* newIb = nullptr;
        if (FAILED(device_->CreateCommittedResource(
                &defHeap,
                D3D12_HEAP_FLAG_NONE,
                &ibDesc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&newIb))) || !newIb) {
            return false;
        }

        ID3D12Resource* stage = nullptr;
        std::uint8_t* cpuPtr = nullptr;
        if (!CreateStagingUploadBufferLocked(bytes, stage, cpuPtr)) {
            SafeRelease(newIb);
            return false;
        }
        auto* idxOut = reinterpret_cast<std::uint32_t*>(cpuPtr);
        for (std::size_t q = 0u; q < targetQuads; ++q) {
            const std::uint32_t base = static_cast<std::uint32_t>(q * 4u);
            idxOut[q * 6u + 0u] = base + 0u;
            idxOut[q * 6u + 1u] = base + 1u;
            idxOut[q * 6u + 2u] = base + 2u;
            idxOut[q * 6u + 3u] = base + 0u;
            idxOut[q * 6u + 4u] = base + 2u;
            idxOut[q * 6u + 5u] = base + 3u;
        }
        stage->Unmap(0u, nullptr);

        if (quadIb_) {
            for (auto it = pendingBufferUploads_.begin(); it != pendingBufferUploads_.end();) {
                if (it->dstBuffer == quadIb_) {
                    QueuePendingReleaseLocked(it->stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
                    it = pendingBufferUploads_.erase(it);
                } else {
                    ++it;
                }
            }
            QueuePendingReleaseLocked(quadIb_, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
            quadIb_ = nullptr;
        }
        quadIb_ = newIb;
        quadIbCapacity_ = targetQuads;

        PendingBufferUpload op{quadIb_, stage, bytes, D3D12_RESOURCE_STATE_INDEX_BUFFER};
        ID3D12GraphicsCommandList* execCl = (cl != nullptr) ? cl : (ownedCmdListOpen_ ? cmdList_ : nullptr);
        if (execCl != nullptr) {
            ExecuteBufferUploadLocked(execCl, op);
        } else {
            pendingBufferUploads_.push_back(op);
        }
        return true;
    }

    void ExecuteBufferUploadLocked(ID3D12GraphicsCommandList* cl, const PendingBufferUpload& op) {
        cl->CopyBufferRegion(op.dstBuffer, 0u, op.stagingBuffer, 0u, op.bytes);
        const D3D12_RESOURCE_BARRIER b = MakeTransitionBarrier(
            op.dstBuffer,
            D3D12_RESOURCE_STATE_COPY_DEST,
            op.afterState);
        cl->ResourceBarrier(1u, &b);
        QueuePendingReleaseLocked(op.stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
    }

    void ExecuteTextureInitUploadLocked(ID3D12GraphicsCommandList* cl, const PendingTextureInitUpload& op) {
        TextureSlot* slot = FindTextureMutableLocked(op.textureHandle);
        if (slot && slot->currentState != D3D12_RESOURCE_STATE_COPY_DEST) {
            const D3D12_RESOURCE_BARRIER b0 = MakeTransitionBarrier(
                op.texture,
                slot->currentState,
                D3D12_RESOURCE_STATE_COPY_DEST);
            cl->ResourceBarrier(1u, &b0);
            slot->currentState = D3D12_RESOURCE_STATE_COPY_DEST;
        }

        std::uint32_t mw = op.width;
        std::uint32_t mh = op.height;
        for (UINT mip = 0u; mip < op.mipLevels; ++mip) {
            const std::uint32_t footprintW = (op.blockExt > 1u)
                ? (((mw + op.blockExt - 1u) / op.blockExt) * op.blockExt)
                : mw;
            const std::uint32_t footprintH = (op.blockExt > 1u)
                ? (((mh + op.blockExt - 1u) / op.blockExt) * op.blockExt)
                : mh;
            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = op.stagingBuffer;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint.Offset = op.mipOffsets[mip];
            srcLoc.PlacedFootprint.Footprint.Format = op.dxgiFormat;
            srcLoc.PlacedFootprint.Footprint.Width = footprintW;
            srcLoc.PlacedFootprint.Footprint.Height = footprintH;
            srcLoc.PlacedFootprint.Footprint.Depth = 1u;
            srcLoc.PlacedFootprint.Footprint.RowPitch = op.mipPitches[mip];

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = op.texture;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = mip;

            cl->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, nullptr);
            mw = std::max<std::uint32_t>(1u, mw / 2u);
            mh = std::max<std::uint32_t>(1u, mh / 2u);
        }

        const D3D12_RESOURCE_BARRIER b1 = MakeTransitionBarrier(
            op.texture,
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cl->ResourceBarrier(1u, &b1);
        if (slot) {
            slot->currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }
        QueuePendingReleaseLocked(op.stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
    }

    void ExecuteTextureRegionCopyLocked(ID3D12GraphicsCommandList* cl, const PendingTextureRegionCopy& op) {
        TextureSlot* slot = FindTextureMutableLocked(op.textureHandle);
        const D3D12_RESOURCE_STATES prevState = slot ? slot->currentState : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (prevState != D3D12_RESOURCE_STATE_COPY_DEST) {
            const D3D12_RESOURCE_BARRIER b0 = MakeTransitionBarrier(op.texture, prevState, D3D12_RESOURCE_STATE_COPY_DEST);
            cl->ResourceBarrier(1u, &b0);
        }

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = op.stagingBuffer;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint.Offset = 0u;
        srcLoc.PlacedFootprint.Footprint.Format = op.dxgiFormat;
        srcLoc.PlacedFootprint.Footprint.Width = op.width;
        srcLoc.PlacedFootprint.Footprint.Height = op.height;
        srcLoc.PlacedFootprint.Footprint.Depth = 1u;
        srcLoc.PlacedFootprint.Footprint.RowPitch = op.rowPitch;

        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = op.texture;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0u;

        const D3D12_BOX box{0u, 0u, 0u, op.width, op.height, 1u};
        cl->CopyTextureRegion(&dstLoc, op.dstX, op.dstY, 0u, &srcLoc, &box);

        const D3D12_RESOURCE_BARRIER b1 = MakeTransitionBarrier(
            op.texture,
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cl->ResourceBarrier(1u, &b1);
        if (slot) {
            slot->currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }
        QueuePendingReleaseLocked(op.stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
    }

    void FlushPendingUploadsLocked(ID3D12GraphicsCommandList* cl) {
        if (!cl) {
            return;
        }
        for (const auto& op : pendingBufferUploads_) {
            ExecuteBufferUploadLocked(cl, op);
        }
        pendingBufferUploads_.clear();

        for (const auto& op : pendingTextureInits_) {
            if (FindTextureLocked(op.textureHandle) != nullptr) {
                ExecuteTextureInitUploadLocked(cl, op);
            } else {
                QueuePendingReleaseLocked(op.stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
            }
        }
        pendingTextureInits_.clear();

        for (const auto& op : pendingTextureCopies_) {
            if (FindTextureLocked(op.textureHandle) != nullptr) {
                ExecuteTextureRegionCopyLocked(cl, op);
            } else {
                QueuePendingReleaseLocked(op.stagingBuffer, nullptr, nullptr, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot, kInvalidDescSlot);
            }
        }
        pendingTextureCopies_.clear();
    }

    bool CreateTextureInternalLocked(
        const TextureDesc& desc,
        const void* initialData,
        TextureHandle& outHandle) {
        outHandle = TextureHandle::Invalid();
        if (!device_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return false;
        }

        TextureFormat effFmt = desc.format;
        if (desc.isSrgb && effFmt == TextureFormat::RGBA8_UNORM) {
            effFmt = TextureFormat::RGBA8_SRGB;
        } else if (desc.isSrgb && effFmt == TextureFormat::BGRA8_UNORM) {
            effFmt = TextureFormat::BGRA8_SRGB;
        } else if (effFmt == TextureFormat::R8_UNORM) {
            // R8_UNORM masks/glyph atlases are always linear
        }

        const DXGI_FORMAT resFmt = ToDxgiTypelessForTexture(effFmt);
        const DXGI_FORMAT unormFmt = ToDxgiViewFormat(effFmt, false);
        const DXGI_FORMAT srgbFmt = ToDxgiViewFormat(effFmt, true);
        if (resFmt == DXGI_FORMAT_UNKNOWN || unormFmt == DXGI_FORMAT_UNKNOWN) {
            return false;
        }

        const std::uint32_t cpuSrvSlot = AllocateCpuSrvSlotLocked();
        if (cpuSrvSlot == kInvalidDescSlot) {
            return false;
        }
        std::uint32_t cpuSrvSlotSrgb = kInvalidDescSlot;
        if (srgbFmt != unormFmt) {
            cpuSrvSlotSrgb = AllocateCpuSrvSlotLocked();
            if (cpuSrvSlotSrgb == kInvalidDescSlot) {
                FreeCpuSrvSlotLocked(cpuSrvSlot);
                return false;
            }
        }

        const std::uint32_t mipLevels = std::max<std::uint32_t>(1u, desc.mipLevels);
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Alignment = 0u;
        td.Width = desc.width;
        td.Height = desc.height;
        td.DepthOrArraySize = 1u;
        td.MipLevels = static_cast<UINT16>(mipLevels);
        td.Format = resFmt;
        td.SampleDesc.Count = 1u;
        td.SampleDesc.Quality = 0u;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        td.Flags = D3D12_RESOURCE_FLAG_NONE;

        const D3D12_RESOURCE_STATES initialState = (initialData != nullptr)
            ? D3D12_RESOURCE_STATE_COPY_DEST
            : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        const D3D12_HEAP_PROPERTIES defHeap = MakeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
        ID3D12Resource* texRes = nullptr;
        if (FAILED(device_->CreateCommittedResource(
                &defHeap,
                D3D12_HEAP_FLAG_NONE,
                &td,
                initialState,
                nullptr,
                __uuidof(ID3D12Resource),
                reinterpret_cast<void**>(&texRes))) || !texRes) {
            if (cpuSrvSlotSrgb != kInvalidDescSlot) {
                FreeCpuSrvSlotLocked(cpuSrvSlotSrgb);
            }
            FreeCpuSrvSlotLocked(cpuSrvSlot);
            return false;
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = unormFmt;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = (effFmt == TextureFormat::R8_UNORM)
            ? D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(5, 5, 5, 0)
            : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = mipLevels;
        device_->CreateShaderResourceView(texRes, &srvDesc, GetCpuSrvHandle(cpuSrvSlot));

        if (cpuSrvSlotSrgb != kInvalidDescSlot) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srgbSrvDesc = srvDesc;
            srgbSrvDesc.Format = srgbFmt;
            device_->CreateShaderResourceView(texRes, &srgbSrvDesc, GetCpuSrvHandle(cpuSrvSlotSrgb));
        }

        std::uint32_t extDescSlot = kInvalidDescSlot;
        std::uint64_t extGpuPtr = 0u;
        bool ownsExtDesc = false;
        std::uint32_t extDescSlotSrgb = kInvalidDescSlot;
        std::uint64_t extGpuPtrSrgb = 0u;
        bool ownsExtDescSrgb = false;
        if (config_.externalDescriptors.allocateDescriptor != nullptr) {
            std::uint64_t extCpuPtr = 0u;
            if (config_.externalDescriptors.allocateDescriptor(
                    config_.externalDescriptors.userData,
                    extDescSlot,
                    extCpuPtr,
                    extGpuPtr) && extCpuPtr != 0u) {
                device_->CreateShaderResourceView(texRes, &srvDesc, D3D12_CPU_DESCRIPTOR_HANDLE{extCpuPtr});
                ownsExtDesc = true;
            }
            if (srgbFmt != unormFmt) {
                std::uint64_t extCpuPtrSrgb = 0u;
                if (config_.externalDescriptors.allocateDescriptor(
                        config_.externalDescriptors.userData,
                        extDescSlotSrgb,
                        extCpuPtrSrgb,
                        extGpuPtrSrgb) && extCpuPtrSrgb != 0u) {
                    D3D12_SHADER_RESOURCE_VIEW_DESC srgbSrvDesc = srvDesc;
                    srgbSrvDesc.Format = srgbFmt;
                    device_->CreateShaderResourceView(texRes, &srgbSrvDesc, D3D12_CPU_DESCRIPTOR_HANDLE{extCpuPtrSrgb});
                    ownsExtDescSrgb = true;
                }
            }
        }

        const std::uint32_t slotIdx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[slotIdx0];
        slot.alive = true;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.resource = texRes;
        slot.currentState = initialState;
        slot.dxgiFormat = unormFmt;
        slot.cpuSrvSlot = cpuSrvSlot;
        slot.cpuSrvSlotSrgb = cpuSrvSlotSrgb;
        slot.extDescSlot = extDescSlot;
        slot.extGpuDescPtr = extGpuPtr;
        slot.ownsExtDesc = ownsExtDesc;
        slot.extDescSlotSrgb = extDescSlotSrgb;
        slot.extGpuDescPtrSrgb = extGpuPtrSrgb;
        slot.ownsExtDescSrgb = ownsExtDescSrgb;
        slot.desc = desc;
        slot.desc.mipLevels = mipLevels;
        slot.desc.format = effFmt;
        slot.desc.isSrgb = (effFmt != TextureFormat::R8_UNORM) && IsSrgbTextureFormat(effFmt);
        outHandle = TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};

        if (initialData != nullptr) {
            const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(effFmt);
            const std::uint32_t blockExt = TextureFormatBlockExtent(effFmt);
            if (unitBytes == 0u || blockExt == 0u) {
                DestroyTextureLocked(outHandle);
                outHandle = TextureHandle::Invalid();
                return false;
            }

            std::size_t totalUploadBytes = 0u;
            std::vector<std::size_t> mipOffsets(mipLevels);
            std::vector<std::uint32_t> mipPitches(mipLevels);
            std::uint32_t mw = desc.width;
            std::uint32_t mh = desc.height;
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                totalUploadBytes = (totalUploadBytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u) &
                    ~(std::size_t{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT} - 1u);
                mipOffsets[m] = totalUploadBytes;
                const std::uint32_t mbx = 1u + (mw - 1u) / blockExt;
                const std::uint32_t mby = 1u + (mh - 1u) / blockExt;
                const std::uint32_t rowBytes = mbx * unitBytes;
                const std::uint32_t alignedPitch = (rowBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
                    ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
                mipPitches[m] = alignedPitch;
                totalUploadBytes += static_cast<std::size_t>(alignedPitch) * mby;
                mw = std::max<std::uint32_t>(1u, mw / 2u);
                mh = std::max<std::uint32_t>(1u, mh / 2u);
            }

            ID3D12Resource* stagingRes = nullptr;
            std::uint8_t* stagingCpu = nullptr;
            if (!CreateStagingUploadBufferLocked(totalUploadBytes, stagingRes, stagingCpu)) {
                DestroyTextureLocked(outHandle);
                outHandle = TextureHandle::Invalid();
                return false;
            }

            const auto* srcPtr = static_cast<const std::uint8_t*>(initialData);
            mw = desc.width;
            mh = desc.height;
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                const std::uint32_t mbx = 1u + (mw - 1u) / blockExt;
                const std::uint32_t mby = 1u + (mh - 1u) / blockExt;
                const std::uint32_t rowBytes = mbx * unitBytes;
                const std::uint32_t alignedPitch = mipPitches[m];
                std::uint8_t* dstMip = stagingCpu + mipOffsets[m];
                for (std::uint32_t row = 0u; row < mby; ++row) {
                    std::memcpy(
                        dstMip + static_cast<std::size_t>(row) * alignedPitch,
                        srcPtr + static_cast<std::size_t>(row) * rowBytes,
                        rowBytes);
                }
                srcPtr += static_cast<std::size_t>(rowBytes) * mby;
                mw = std::max<std::uint32_t>(1u, mw / 2u);
                mh = std::max<std::uint32_t>(1u, mh / 2u);
            }
            stagingRes->Unmap(0u, nullptr);

            PendingTextureInitUpload op{};
            op.texture = texRes;
            op.textureHandle = outHandle;
            op.stagingBuffer = stagingRes;
            op.dxgiFormat = unormFmt;
            op.width = desc.width;
            op.height = desc.height;
            op.mipLevels = mipLevels;
            op.blockExt = blockExt;
            op.unitBytes = unitBytes;
            op.mipOffsets = std::move(mipOffsets);
            op.mipPitches = std::move(mipPitches);

            if (ownedCmdListOpen_ && cmdList_) {
                ExecuteTextureInitUploadLocked(cmdList_, op);
            } else {
                pendingTextureInits_.push_back(std::move(op));
            }
        }

        return true;
    }

    TextureHandle WrapExternalResourceLocked(
        ID3D12Resource* res,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        D3D12_RESOURCE_STATES initialState,
        std::uint64_t externalGpuDescPtr,
        bool isSrgb) {
        if (!res && externalGpuDescPtr == 0u) {
            return TextureHandle::Invalid();
        }
        DXGI_FORMAT dxgiFmt = ToDxgiFormat(fmt);
        DXGI_FORMAT srgbViewFmt = DXGI_FORMAT_UNKNOWN;
        std::uint32_t w = width;
        std::uint32_t h = height;
        std::uint16_t mips = 1u;
        bool isTypelessRes = false;
        if (res) {
            const D3D12_RESOURCE_DESC rd = res->GetDesc();
            if (w == 0u) w = static_cast<std::uint32_t>(rd.Width);
            if (h == 0u) h = rd.Height;
            mips = std::max<std::uint16_t>(1u, rd.MipLevels);
            isTypelessRes = IsTypelessDxgiFormat(rd.Format);
            if (isTypelessRes) {
                dxgiFmt = ResolveTypelessFormat(rd.Format, false);
                const DXGI_FORMAT candSrgb = ResolveTypelessFormat(rd.Format, true);
                if (candSrgb != dxgiFmt && fmt != TextureFormat::R8_UNORM) {
                    srgbViewFmt = candSrgb;
                }
            } else if (rd.Format != DXGI_FORMAT_UNKNOWN) {
                dxgiFmt = rd.Format;
            } else if (dxgiFmt != DXGI_FORMAT_UNKNOWN) {
                dxgiFmt = ResolveTypelessFormat(dxgiFmt, isSrgb);
            }
            res->AddRef();
        }
        if (dxgiFmt == DXGI_FORMAT_UNKNOWN) {
            dxgiFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        }

        std::uint32_t cpuSrvSlot = kInvalidDescSlot;
        std::uint32_t cpuSrvSlotSrgb = kInvalidDescSlot;
        std::uint32_t extDescSlot = kInvalidDescSlot;
        std::uint64_t finalExtGpuPtr = externalGpuDescPtr;
        bool ownsExtDesc = false;
        std::uint32_t extDescSlotSrgb = kInvalidDescSlot;
        std::uint64_t extGpuPtrSrgb = 0u;
        bool ownsExtDescSrgb = false;

        if (res) {
            cpuSrvSlot = AllocateCpuSrvSlotLocked();
            if (cpuSrvSlot == kInvalidDescSlot) {
                SafeRelease(res);
                return TextureHandle::Invalid();
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = dxgiFmt;
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Shader4ComponentMapping = (dxgiFmt == DXGI_FORMAT_R8_UNORM)
                ? D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(5, 5, 5, 0)
                : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srvDesc.Texture2D.MipLevels = mips;
            device_->CreateShaderResourceView(res, &srvDesc, GetCpuSrvHandle(cpuSrvSlot));

            if (srgbViewFmt != DXGI_FORMAT_UNKNOWN) {
                cpuSrvSlotSrgb = AllocateCpuSrvSlotLocked();
                if (cpuSrvSlotSrgb != kInvalidDescSlot) {
                    D3D12_SHADER_RESOURCE_VIEW_DESC srgbDesc = srvDesc;
                    srgbDesc.Format = srgbViewFmt;
                    device_->CreateShaderResourceView(res, &srgbDesc, GetCpuSrvHandle(cpuSrvSlotSrgb));
                }
            }

            if (finalExtGpuPtr == 0u && config_.externalDescriptors.allocateDescriptor != nullptr) {
                std::uint64_t extCpuPtr = 0u;
                if (config_.externalDescriptors.allocateDescriptor(
                        config_.externalDescriptors.userData,
                        extDescSlot,
                        extCpuPtr,
                        finalExtGpuPtr) && extCpuPtr != 0u) {
                    device_->CreateShaderResourceView(res, &srvDesc, D3D12_CPU_DESCRIPTOR_HANDLE{extCpuPtr});
                    ownsExtDesc = true;
                }
                if (srgbViewFmt != DXGI_FORMAT_UNKNOWN) {
                    std::uint64_t extCpuPtrSrgb = 0u;
                    if (config_.externalDescriptors.allocateDescriptor(
                            config_.externalDescriptors.userData,
                            extDescSlotSrgb,
                            extCpuPtrSrgb,
                            extGpuPtrSrgb) && extCpuPtrSrgb != 0u) {
                        D3D12_SHADER_RESOURCE_VIEW_DESC srgbDesc = srvDesc;
                        srgbDesc.Format = srgbViewFmt;
                        device_->CreateShaderResourceView(res, &srgbDesc, D3D12_CPU_DESCRIPTOR_HANDLE{extCpuPtrSrgb});
                        ownsExtDescSrgb = true;
                    }
                }
            }
        }

        const std::uint32_t slotIdx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[slotIdx0];
        slot.alive = true;
        slot.isExternal = true;
        slot.isRenderTarget = false;
        slot.resource = res;
        slot.currentState = initialState;
        slot.dxgiFormat = dxgiFmt;
        slot.cpuSrvSlot = cpuSrvSlot;
        slot.cpuSrvSlotSrgb = cpuSrvSlotSrgb;
        slot.extDescSlot = extDescSlot;
        slot.extGpuDescPtr = finalExtGpuPtr;
        slot.ownsExtDesc = ownsExtDesc;
        slot.extDescSlotSrgb = extDescSlotSrgb;
        slot.extGpuDescPtrSrgb = extGpuPtrSrgb;
        slot.ownsExtDescSrgb = ownsExtDescSrgb;
        slot.desc = TextureDesc{};
        slot.desc.width = w;
        slot.desc.height = h;
        slot.desc.mipLevels = mips;
        slot.desc.format = (fmt != TextureFormat::Unknown) ? fmt : FromDxgiFormat(dxgiFmt);
        slot.desc.isSrgb = (slot.desc.format != TextureFormat::R8_UNORM) &&
            (isSrgb || IsSrgbTextureFormat(slot.desc.format));
        return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    ID3D12PipelineState* GetOrCreatePsoLocked(const PsoKey& key) {
        if (auto it = psoCache_.find(key); it != psoCache_.end()) {
            return it->second;
        }

        ShaderBlobView vsBlob{};
        ShaderBlobView psBlob{};
        ShaderBlobView fallbackVsBlob{};
        ShaderBlobView fallbackPsBlob{};
        if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::UberUi)) {
            vsBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxil, ShaderStage::Vertex);
            psBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxil, ShaderStage::Pixel);
            fallbackVsBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxbc, ShaderStage::Vertex);
            fallbackPsBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxbc, ShaderStage::Pixel);
        } else if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess)) {
            vsBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxil, ShaderStage::Vertex);
            psBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxil, ShaderStage::Pixel);
            fallbackVsBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxbc, ShaderStage::Vertex);
            fallbackPsBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxbc, ShaderStage::Pixel);
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(CustomShaderHandle{key.customShaderId});
            if (!cs) {
                return nullptr;
            }
            if (cs->nativePso) {
                return cs->nativePso;
            }
            vsBlob.data = cs->vsBytecode.data();
            vsBlob.size = cs->vsBytecode.size();
            psBlob.data = cs->psBytecode.data();
            psBlob.size = cs->psBytecode.size();
        }
        if ((!vsBlob.IsValid() || !psBlob.IsValid()) &&
            (!fallbackVsBlob.IsValid() || !fallbackPsBlob.IsValid())) {
            return nullptr;
        }

        const D3D12_INPUT_ELEMENT_DESC elems[] = {
            {"POSITION", 0u, DXGI_FORMAT_R32G32_FLOAT, 0u, 0u,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0u},
            {"TEXCOORD", 0u, DXGI_FORMAT_R32G32_FLOAT, 0u, 8u,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0u},
            {"COLOR",    0u, DXGI_FORMAT_R32_UINT,     0u, 16u, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0u},
            {"TEXCOORD", 1u, DXGI_FORMAT_R32_UINT,     0u, 20u, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0u},
            {"TEXCOORD", 2u, DXGI_FORMAT_R32_FLOAT,    1u, 0u,
                key.hasPerspective3D
                    ? D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA
                    : D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA,
                0u},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rootSignature_;
        pd.InputLayout = D3D12_INPUT_LAYOUT_DESC{elems, 5u};
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1u;
        pd.RTVFormats[0] = key.rtvFormat;
        pd.SampleDesc.Count = std::max<std::uint32_t>(1u, key.sampleCount);
        pd.SampleDesc.Quality = 0u;
        pd.SampleMask = 0xFFFFFFFFu;

        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;

        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.StencilEnable = FALSE;

        const auto stMode = static_cast<StencilBatchMode>(key.stencilMode);
        const UINT8 clipMask = static_cast<UINT8>(key.stencilClipMask & 0xE0u);
        bool disableColorWrite = false;
        if (stMode != StencilBatchMode::None) {
            constexpr UINT8 kWindMask = 0x1Fu;
            pd.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
            pd.DepthStencilState.StencilEnable = TRUE;
            pd.DepthStencilState.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
            pd.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
            pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
            pd.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            pd.DepthStencilState.BackFace = pd.DepthStencilState.FrontFace;
            switch (stMode) {
                case StencilBatchMode::FillNonZero:
                    disableColorWrite = true;
                    pd.DepthStencilState.StencilReadMask = clipMask;
                    pd.DepthStencilState.StencilWriteMask = kWindMask;
                    pd.DepthStencilState.FrontFace.StencilFunc = (clipMask != 0u) ? D3D12_COMPARISON_FUNC_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS;
                    pd.DepthStencilState.BackFace.StencilFunc = pd.DepthStencilState.FrontFace.StencilFunc;
                    pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_INCR;
                    pd.DepthStencilState.BackFace.StencilPassOp = D3D12_STENCIL_OP_DECR;
                    break;
                case StencilBatchMode::FillEvenOdd:
                    disableColorWrite = true;
                    pd.DepthStencilState.StencilReadMask = clipMask;
                    pd.DepthStencilState.StencilWriteMask = 0x01u;
                    pd.DepthStencilState.FrontFace.StencilFunc = (clipMask != 0u) ? D3D12_COMPARISON_FUNC_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS;
                    pd.DepthStencilState.BackFace.StencilFunc = pd.DepthStencilState.FrontFace.StencilFunc;
                    pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_INVERT;
                    pd.DepthStencilState.BackFace.StencilPassOp = D3D12_STENCIL_OP_INVERT;
                    break;
                case StencilBatchMode::CoverAndZeroWinding:
                    pd.DepthStencilState.StencilReadMask = kWindMask;
                    pd.DepthStencilState.StencilWriteMask = kWindMask;
                    pd.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_NOT_EQUAL;
                    pd.DepthStencilState.BackFace.StencilFunc = D3D12_COMPARISON_FUNC_NOT_EQUAL;
                    pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_ZERO;
                    pd.DepthStencilState.BackFace.StencilPassOp = D3D12_STENCIL_OP_ZERO;
                    break;
                case StencilBatchMode::PromoteWindingToClip:
                    disableColorWrite = true;
                    pd.DepthStencilState.StencilReadMask = kWindMask;
                    pd.DepthStencilState.StencilWriteMask = static_cast<UINT8>(clipMask | kWindMask);
                    pd.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_NOT_EQUAL;
                    pd.DepthStencilState.BackFace.StencilFunc = D3D12_COMPARISON_FUNC_NOT_EQUAL;
                    pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_REPLACE;
                    pd.DepthStencilState.BackFace.StencilPassOp = D3D12_STENCIL_OP_REPLACE;
                    break;
                case StencilBatchMode::ClearClipBit:
                    disableColorWrite = true;
                    pd.DepthStencilState.StencilReadMask = 0x00u;
                    pd.DepthStencilState.StencilWriteMask = clipMask;
                    pd.DepthStencilState.FrontFace.StencilFailOp = D3D12_STENCIL_OP_ZERO;
                    pd.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_ZERO;
                    pd.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_ZERO;
                    pd.DepthStencilState.BackFace = pd.DepthStencilState.FrontFace;
                    break;
                case StencilBatchMode::TestClipOnly:
                    pd.DepthStencilState.StencilReadMask = clipMask;
                    pd.DepthStencilState.StencilWriteMask = 0x00u;
                    pd.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_EQUAL;
                    pd.DepthStencilState.BackFace.StencilFunc = D3D12_COMPARISON_FUNC_EQUAL;
                    break;
                case StencilBatchMode::None:
                default:
                    break;
            }
        }

        auto& rtBlend = pd.BlendState.RenderTarget[0];
        rtBlend.RenderTargetWriteMask = disableColorWrite ? 0u : D3D12_COLOR_WRITE_ENABLE_ALL;
        if (key.blendMode == static_cast<std::uint8_t>(InternalBlendMode::Opaque)) {
            rtBlend.BlendEnable = FALSE;
        } else {
            rtBlend.BlendEnable = TRUE;
            rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
            rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            switch (static_cast<InternalBlendMode>(key.blendMode)) {
                case InternalBlendMode::Additive:
                    rtBlend.SrcBlend = D3D12_BLEND_ONE;
                    rtBlend.DestBlend = D3D12_BLEND_ONE;
                    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
                    rtBlend.DestBlendAlpha = D3D12_BLEND_ONE;
                    break;
                case InternalBlendMode::Multiply:
                    rtBlend.SrcBlend = D3D12_BLEND_DEST_COLOR;
                    rtBlend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
                    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
                    rtBlend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
                    break;
                case InternalBlendMode::Screen:
                    rtBlend.SrcBlend = D3D12_BLEND_ONE;
                    rtBlend.DestBlend = D3D12_BLEND_INV_SRC_COLOR;
                    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
                    rtBlend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
                    break;
                case InternalBlendMode::Normal:
                default:
                    rtBlend.SrcBlend = D3D12_BLEND_ONE;
                    rtBlend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
                    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
                    rtBlend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
                    break;
            }
        }

        ID3D12PipelineState* created = nullptr;
        if (vsBlob.IsValid() && psBlob.IsValid()) {
            pd.VS = D3D12_SHADER_BYTECODE{vsBlob.data, vsBlob.size};
            pd.PS = D3D12_SHADER_BYTECODE{psBlob.data, psBlob.size};
            if (FAILED(device_->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&created)))) {
                created = nullptr;
            }
        }
        if (!created && fallbackVsBlob.IsValid() && fallbackPsBlob.IsValid()) {
            pd.VS = D3D12_SHADER_BYTECODE{fallbackVsBlob.data, fallbackVsBlob.size};
            pd.PS = D3D12_SHADER_BYTECODE{fallbackPsBlob.data, fallbackPsBlob.size};
            if (FAILED(device_->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&created)))) {
                created = nullptr;
            }
        }
        if (!created) {
            return nullptr;
        }
        psoCache_[key] = created;
        return created;
    }

    void ClearRenderTargetWithOpaqueQuadLocked(
        ID3D12GraphicsCommandList* cl,
        const RenderTargetSlot& rtSlot,
        const Color& color) {
        if (!cl || !EnsureQuadIndexCapacityLocked(1u, cl)) {
            return;
        }
        const float w = static_cast<float>(std::max<std::uint32_t>(1u, rtSlot.desc.width));
        const float h = static_cast<float>(std::max<std::uint32_t>(1u, rtSlot.desc.height));
        const std::uint32_t packed = PackColorRgbaU32(color);
        const std::uint16_t prim = static_cast<std::uint16_t>(AeroPrimType::SolidQuad);
        const std::array<AeroVertex, 4> quad{
            AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, packed, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{w,    0.0f, 1.0f, 0.0f, packed, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{w,    h,    1.0f, 1.0f, packed, prim, AeroVertexFlag_PremultipliedAlpha},
            AeroVertex{0.0f, h,    0.0f, 1.0f, packed, prim, AeroVertexFlag_PremultipliedAlpha},
        };

        FrameSlotData& slot = slots_[activeSlot_];
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, sizeof(quad), 16u, pageIdx, pageOffset)) {
            return;
        }
        std::memcpy(slot.pages[pageIdx].cpuPtr + pageOffset, quad.data(), sizeof(quad));

        AeroGlobalsCBuffer globals{};
        globals.viewportSize[0] = w;
        globals.viewportSize[1] = h;
        globals.outputEncoding = 0u;
        globals.paperWhiteNits = 80.0f;
        globals.maxLuminanceNits = 1000.0f;
        globals.globalFlags = 4u;
        const D3D12_GPU_VIRTUAL_ADDRESS b0Addr = AllocateConstantBufferLocked(slot, &globals, sizeof(globals));
        if (b0Addr == 0u) {
            return;
        }

        PsoKey pk{};
        pk.pipeline = static_cast<std::uint8_t>(RenderPipelineKind::UberUi);
        pk.rtvFormat = rtSlot.dxgiFormat;
        pk.blendMode = static_cast<std::uint8_t>(InternalBlendMode::Opaque);
        pk.hasPerspective3D = false;
        pk.sampleCount = rtSlot.sampleCount;
        ID3D12PipelineState* pso = GetOrCreatePsoLocked(pk);
        TextureSlot* whiteSlot = FindTextureMutableLocked(fallbackWhiteTex_);
        if (!pso || !whiteSlot) {
            return;
        }

        TransitionTextureLocked(cl, *whiteSlot, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        BindCommonGraphicsStateLocked(cl, pso);
        const D3D12_VERTEX_BUFFER_VIEW vbvs[2]{
            {slot.pages[pageIdx].gpuAddr + pageOffset, static_cast<UINT>(sizeof(quad)), static_cast<UINT>(kVertexStrideBytes)},
            {defaultClipWBuffer_->GetGPUVirtualAddress(), sizeof(float), sizeof(float)},
        };
        cl->IASetVertexBuffers(0u, 2u, vbvs);
        cl->SetGraphicsRootConstantBufferView(0u, b0Addr);
        cl->SetGraphicsRootConstantBufferView(1u, zeroB1GpuAddr_);
        if (BindTextureTablesLocked(cl, *whiteSlot, false, *whiteSlot, false)) {
            cl->DrawIndexedInstanced(6u, 1u, 0u, 0, 0u);
        }
    }

    void BindCommonGraphicsStateLocked(
        ID3D12GraphicsCommandList* cl,
        ID3D12PipelineState* pso,
        bool bindQuadIb = true) {
        const bool track = (cachedPass_.cmdList == cl);
        if (!track || cachedPass_.boundRootSig != rootSignature_) {
            cl->SetGraphicsRootSignature(rootSignature_);
            if (track) cachedPass_.boundRootSig = rootSignature_;
        }
        if (!track || cachedPass_.boundPso != pso) {
            cl->SetPipelineState(pso);
            if (track) cachedPass_.boundPso = pso;
        }
        if (!track || !cachedPass_.topologyTriangleList) {
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            if (track) cachedPass_.topologyTriangleList = true;
        }
        if (bindQuadIb) {
            const D3D12_GPU_VIRTUAL_ADDRESS ibGpu = quadIb_->GetGPUVirtualAddress();
            const UINT ibBytes = static_cast<UINT>(quadIbCapacity_ * 6u * sizeof(std::uint32_t));
            if (!track || cachedPass_.boundIbGpuAddr != ibGpu || cachedPass_.boundIbSizeBytes != ibBytes) {
                const D3D12_INDEX_BUFFER_VIEW ibv{ibGpu, ibBytes, DXGI_FORMAT_R32_UINT};
                cl->IASetIndexBuffer(&ibv);
                if (track) {
                    cachedPass_.boundIbGpuAddr = ibGpu;
                    cachedPass_.boundIbSizeBytes = ibBytes;
                }
            }
        }
    }

    bool BindTextureTablesLocked(
        ID3D12GraphicsCommandList* cl,
        const TextureSlot& t0,
        bool t0PreferSrgb,
        const TextureSlot& t1,
        bool t1PreferSrgb) {
        auto resolveSlotDesc = [](const TextureSlot& t, bool preferSrgb, std::uint32_t& outCpuSlot, std::uint64_t& outExtGpu) {
            const bool useSrgb = !t.isRenderTarget &&
                SupportsSrgbTextureView(t.desc.format) &&
                (t.desc.isSrgb || preferSrgb);
            outCpuSlot = (useSrgb && t.cpuSrvSlotSrgb != kInvalidDescSlot) ? t.cpuSrvSlotSrgb : t.cpuSrvSlot;
            outExtGpu = (useSrgb && t.extGpuDescPtrSrgb != 0u) ? t.extGpuDescPtrSrgb : t.extGpuDescPtr;
        };

        std::uint32_t t0Cpu = kInvalidDescSlot;
        std::uint32_t t1Cpu = kInvalidDescSlot;
        std::uint64_t t0ExtGpu = 0u;
        std::uint64_t t1ExtGpu = 0u;
        resolveSlotDesc(t0, t0PreferSrgb, t0Cpu, t0ExtGpu);
        resolveSlotDesc(t1, t1PreferSrgb, t1Cpu, t1ExtGpu);

        const bool track = (cachedPass_.cmdList == cl);
        if (config_.externalDescriptors.externalSrvHeap != nullptr &&
            t0ExtGpu != 0u && t1ExtGpu != 0u) {
            auto* extHeap = static_cast<ID3D12DescriptorHeap*>(config_.externalDescriptors.externalSrvHeap);
            if (!track || cachedPass_.boundSrvHeap != extHeap) {
                cl->SetDescriptorHeaps(1u, &extHeap);
                if (track) {
                    cachedPass_.boundSrvHeap = extHeap;
                    cachedPass_.srvTablesValid = false;
                }
            }
            cl->SetGraphicsRootDescriptorTable(2u, D3D12_GPU_DESCRIPTOR_HANDLE{t0ExtGpu});
            cl->SetGraphicsRootDescriptorTable(3u, D3D12_GPU_DESCRIPTOR_HANDLE{t1ExtGpu});
            if (track) cachedPass_.srvTablesValid = false;
            return true;
        }

        if (t0Cpu == kInvalidDescSlot || t1Cpu == kInvalidDescSlot) {
            return false;
        }

        if (track &&
            cachedPass_.boundSrvHeap == shaderVisibleSrvHeap_ &&
            cachedPass_.srvTablesValid &&
            cachedPass_.t0Cpu == t0Cpu &&
            cachedPass_.t0Gen == t0.generation &&
            cachedPass_.t1Cpu == t1Cpu &&
            cachedPass_.t1Gen == t1.generation) {
            return true;
        }

        FrameSlotData& slot = slots_[activeSlot_];
        if (slot.srvRingCursor + 2u <= ringSrvsPerSlot_) {
            if (!track || cachedPass_.boundSrvHeap != shaderVisibleSrvHeap_) {
                ID3D12DescriptorHeap* heaps[1]{shaderVisibleSrvHeap_};
                cl->SetDescriptorHeaps(1u, heaps);
                if (track) cachedPass_.boundSrvHeap = shaderVisibleSrvHeap_;
            }

            const std::uint32_t ringIdx0 = activeSlot_ * ringSrvsPerSlot_ + slot.srvRingCursor;
            const std::uint32_t ringIdx1 = ringIdx0 + 1u;
            slot.srvRingCursor += 2u;

            D3D12_CPU_DESCRIPTOR_HANDLE dst0 = svSrvCpuStart_;
            dst0.ptr += static_cast<SIZE_T>(ringIdx0) * srvIncSize_;
            device_->CopyDescriptorsSimple(1u, dst0, GetCpuSrvHandle(t0Cpu), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            D3D12_CPU_DESCRIPTOR_HANDLE dst1 = svSrvCpuStart_;
            dst1.ptr += static_cast<SIZE_T>(ringIdx1) * srvIncSize_;
            device_->CopyDescriptorsSimple(1u, dst1, GetCpuSrvHandle(t1Cpu), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

            D3D12_GPU_DESCRIPTOR_HANDLE gpu0 = svSrvGpuStart_;
            gpu0.ptr += static_cast<UINT64>(ringIdx0) * srvIncSize_;
            D3D12_GPU_DESCRIPTOR_HANDLE gpu1 = svSrvGpuStart_;
            gpu1.ptr += static_cast<UINT64>(ringIdx1) * srvIncSize_;

            cl->SetGraphicsRootDescriptorTable(2u, gpu0);
            cl->SetGraphicsRootDescriptorTable(3u, gpu1);
            if (track) {
                cachedPass_.srvTablesValid = true;
                cachedPass_.t0Cpu = t0Cpu;
                cachedPass_.t0Gen = t0.generation;
                cachedPass_.t1Cpu = t1Cpu;
                cachedPass_.t1Gen = t1.generation;
            }
            return true;
        }

        // Ring SRV overflow: allocate/reuse an overflow shader-visible heap for this frame slot
        OverflowSrvHeap* ov = nullptr;
        for (OverflowSrvHeap& cand : slot.overflowSrvHeaps) {
            if (cand.heap && cand.cursor + 2u <= cand.capacity) {
                ov = &cand;
                break;
            }
        }
        if (!ov) {
            const std::uint32_t cap = std::max<std::uint32_t>(256u, ringSrvsPerSlot_);
            D3D12_DESCRIPTOR_HEAP_DESC hd{};
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            hd.NumDescriptors = cap;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            OverflowSrvHeap created{};
            if (FAILED(device_->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&created.heap))) || !created.heap) {
                return false;
            }
            created.cpuStart = created.heap->GetCPUDescriptorHandleForHeapStart();
            created.gpuStart = created.heap->GetGPUDescriptorHandleForHeapStart();
            created.capacity = cap;
            created.cursor = 0u;
            slot.overflowSrvHeaps.push_back(created);
            ringGrowthCount_ += 1u;
            ov = &slot.overflowSrvHeaps.back();
        }

        ID3D12DescriptorHeap* ovHeaps[1]{ov->heap};
        cl->SetDescriptorHeaps(1u, ovHeaps);
        if (track) {
            cachedPass_.boundSrvHeap = ov->heap;
            cachedPass_.srvTablesValid = false;
        }

        const std::uint32_t idx0 = ov->cursor;
        const std::uint32_t idx1 = idx0 + 1u;
        ov->cursor += 2u;

        D3D12_CPU_DESCRIPTOR_HANDLE dst0 = ov->cpuStart;
        dst0.ptr += static_cast<SIZE_T>(idx0) * srvIncSize_;
        device_->CopyDescriptorsSimple(1u, dst0, GetCpuSrvHandle(t0Cpu), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_CPU_DESCRIPTOR_HANDLE dst1 = ov->cpuStart;
        dst1.ptr += static_cast<SIZE_T>(idx1) * srvIncSize_;
        device_->CopyDescriptorsSimple(1u, dst1, GetCpuSrvHandle(t1Cpu), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_GPU_DESCRIPTOR_HANDLE gpu0 = ov->gpuStart;
        gpu0.ptr += static_cast<UINT64>(idx0) * srvIncSize_;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu1 = ov->gpuStart;
        gpu1.ptr += static_cast<UINT64>(idx1) * srvIncSize_;

        cl->SetGraphicsRootDescriptorTable(2u, gpu0);
        cl->SetGraphicsRootDescriptorTable(3u, gpu1);
        return true;
    }

    void TransitionTextureLocked(
        ID3D12GraphicsCommandList* cl,
        TextureSlot& slot,
        D3D12_RESOURCE_STATES targetState) noexcept {
        if (!cl || !slot.resource || slot.currentState == targetState) {
            return;
        }
        const D3D12_RESOURCE_BARRIER b = MakeTransitionBarrier(slot.resource, slot.currentState, targetState);
        cl->ResourceBarrier(1u, &b);
        slot.currentState = targetState;
    }

    void TransitionRenderTargetLocked(
        ID3D12GraphicsCommandList* cl,
        RenderTargetSlot& rtSlot,
        D3D12_RESOURCE_STATES targetState) noexcept {
        if (!cl) {
            return;
        }
        if (rtSlot.colorTexture.IsValid()) {
            if (TextureSlot* tSlot = FindTextureMutableLocked(rtSlot.colorTexture)) {
                TransitionTextureLocked(cl, *tSlot, targetState);
            }
            return;
        }
        if (rtSlot.extResource && rtSlot.extState != targetState) {
            const D3D12_RESOURCE_BARRIER b = MakeTransitionBarrier(rtSlot.extResource, rtSlot.extState, targetState);
            cl->ResourceBarrier(1u, &b);
            rtSlot.extState = targetState;
        }
    }

    void RebindActiveRenderTargetLocked(ID3D12GraphicsCommandList* cl) noexcept {
        if (!cl || activeRtStack_.empty()) {
            return;
        }
        RenderTargetSlot* parentRt = FindRenderTargetMutableLocked(activeRtStack_.back());
        if (!parentRt || parentRt->rtvSlot == kInvalidDescSlot) {
            return;
        }
        TransitionRenderTargetLocked(cl, *parentRt, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu = GetRtvCpuHandle(parentRt->rtvSlot);
        D3D12_CPU_DESCRIPTOR_HANDLE dsvCpu{};
        const bool hasDsv = (parentRt->dsvSlot != kInvalidDescSlot);
        if (hasDsv) {
            dsvCpu = GetDsvCpuHandle(parentRt->dsvSlot);
        }
        cl->OMSetRenderTargets(1u, &rtvCpu, FALSE, hasDsv ? &dsvCpu : nullptr);
        const D3D12_VIEWPORT vp{
            0.0f,
            0.0f,
            static_cast<float>(std::max<std::uint32_t>(1u, parentRt->desc.width)),
            static_cast<float>(std::max<std::uint32_t>(1u, parentRt->desc.height)),
            0.0f,
            1.0f};
        const D3D12_RECT sc{
            0,
            0,
            static_cast<LONG>(std::max<std::uint32_t>(1u, parentRt->desc.width)),
            static_cast<LONG>(std::max<std::uint32_t>(1u, parentRt->desc.height))};
        cl->RSSetViewports(1u, &vp);
        cl->RSSetScissorRects(1u, &sc);
    }

    void RestoreHostStateIfNeededLocked(ID3D12GraphicsCommandList* cl, bool allowHostCallback) noexcept {
        if (!saveAndRestoreState_ || !cl) {
            return;
        }
        if (allowHostCallback && config_.hostStateCallbacks.restoreHostState != nullptr) {
            InvalidatePassStateCacheLocked();
            config_.hostStateCallbacks.restoreHostState(config_.hostStateCallbacks.userData, cl);
            stateRestoreCount_ += 1u;
        } else if (config_.externalDescriptors.externalSrvHeap != nullptr) {
            InvalidatePassStateCacheLocked();
            auto* extHeap = static_cast<ID3D12DescriptorHeap*>(config_.externalDescriptors.externalSrvHeap);
            cl->SetDescriptorHeaps(1u, &extHeap);
            stateRestoreCount_ += 1u;
        }
    }

    bool ResolveVertexSliceLocked(
        const FrameSlotData& slot,
        std::size_t virtualOffset,
        std::size_t minBytes,
        D3D12_VERTEX_BUFFER_VIEW& outView) const noexcept {
        for (const auto& s : slot.vertexSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                const std::size_t rel = virtualOffset - s.virtualStart;
                const std::size_t avail = s.sizeBytes - rel;
                outView.BufferLocation = p.gpuAddr + s.pageOffset + rel;
                outView.SizeInBytes = static_cast<UINT>(std::max<std::size_t>(avail, std::min(avail, minBytes)));
                outView.StrideInBytes = static_cast<UINT>(kVertexStrideBytes);
                return true;
            }
        }
        return false;
    }

    bool ResolveClipWSliceLocked(
        const FrameSlotData& slot,
        std::size_t floatOffset,
        std::size_t minBytes,
        D3D12_VERTEX_BUFFER_VIEW& outView) const noexcept {
        const std::size_t virtualOffset = floatOffset * kClipWStrideBytes;
        for (const auto& s : slot.clipWSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                const std::size_t rel = virtualOffset - s.virtualStart;
                const std::size_t avail = s.sizeBytes - rel;
                outView.BufferLocation = p.gpuAddr + s.pageOffset + rel;
                outView.SizeInBytes = static_cast<UINT>(std::max<std::size_t>(avail, std::min(avail, minBytes)));
                outView.StrideInBytes = static_cast<UINT>(kClipWStrideBytes);
                return true;
            }
        }
        return false;
    }

    bool ResolveDynamicIndexSliceLocked(
        const FrameSlotData& slot,
        std::size_t indexOffset,
        std::size_t minBytes,
        D3D12_INDEX_BUFFER_VIEW& outView) const noexcept {
        const std::size_t virtualOffset = indexOffset * sizeof(std::uint16_t);
        for (const auto& s : slot.dynamicIndexSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                const std::size_t rel = virtualOffset - s.virtualStart;
                const std::size_t avail = s.sizeBytes - rel;
                outView.BufferLocation = p.gpuAddr + s.pageOffset + rel;
                outView.SizeInBytes = static_cast<UINT>(std::max<std::size_t>(avail, std::min(avail, minBytes)));
                outView.Format = DXGI_FORMAT_R16_UINT;
                return true;
            }
        }
        return false;
    }

    void QueuePendingReleaseLocked(
        ID3D12Resource* res,
        ID3D12PipelineState* pso,
        ID3D12DescriptorHeap* heap,
        std::uint32_t cpuSrvSlot,
        std::uint32_t cpuSrvSlot2,
        std::uint32_t rtvSlot,
        std::uint32_t extDescSlot,
        std::uint32_t extDescSlot2,
        ID3D12Resource* extraRes = nullptr,
        std::uint32_t dsvSlot = kInvalidDescSlot) {
        if (!res && !extraRes && !pso && !heap &&
            cpuSrvSlot == kInvalidDescSlot && cpuSrvSlot2 == kInvalidDescSlot &&
            rtvSlot == kInvalidDescSlot && dsvSlot == kInvalidDescSlot &&
            extDescSlot == kInvalidDescSlot && extDescSlot2 == kInvalidDescSlot) {
            return;
        }
        PendingRelease pr{};
        pr.resource = res;
        pr.extraResource = extraRes;
        pr.pso = pso;
        pr.heap = heap;
        pr.cpuSrvSlot = cpuSrvSlot;
        pr.cpuSrvSlot2 = cpuSrvSlot2;
        pr.rtvSlot = rtvSlot;
        pr.dsvSlot = dsvSlot;
        pr.extDescSlot = extDescSlot;
        pr.extDescSlot2 = extDescSlot2;
        if (ownsDevice_) {
            pr.retireFence = nextFenceValue_ + 1u;
        } else if (fence_) {
            pr.retireFence = std::max<std::uint64_t>(nextFenceValue_, fence_->GetCompletedValue()) + 1u;
        } else {
            pr.retireFence = 0u;
        }
        pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
        pendingReleases_.push_back(pr);
    }

    void ProcessPendingReleasesLocked(bool force) noexcept {
        const std::uint64_t completedFence = fence_ ? fence_->GetCompletedValue() : 0u;
        for (auto it = pendingReleases_.begin(); it != pendingReleases_.end();) {
            bool ready = force;
            if (!ready) {
                if (fence_) {
                    ready = (completedFence >= it->retireFence);
                } else {
                    ready = (currentFrameNumber_ >= it->retireFrame);
                }
            }
            if (!ready) {
                ++it;
                continue;
            }
            SafeRelease(it->resource);
            SafeRelease(it->extraResource);
            SafeRelease(it->pso);
            SafeRelease(it->heap);
            if (it->cpuSrvSlot != kInvalidDescSlot) {
                FreeCpuSrvSlotLocked(it->cpuSrvSlot);
            }
            if (it->cpuSrvSlot2 != kInvalidDescSlot) {
                FreeCpuSrvSlotLocked(it->cpuSrvSlot2);
            }
            if (it->rtvSlot != kInvalidDescSlot) {
                FreeRtvSlotLocked(it->rtvSlot);
            }
            if (it->dsvSlot != kInvalidDescSlot) {
                FreeDsvSlotLocked(it->dsvSlot);
            }
            if (it->extDescSlot != kInvalidDescSlot && config_.externalDescriptors.freeDescriptor != nullptr) {
                config_.externalDescriptors.freeDescriptor(config_.externalDescriptors.userData, it->extDescSlot);
            }
            if (it->extDescSlot2 != kInvalidDescSlot && config_.externalDescriptors.freeDescriptor != nullptr) {
                config_.externalDescriptors.freeDescriptor(config_.externalDescriptors.userData, it->extDescSlot2);
            }
            it = pendingReleases_.erase(it);
        }
    }

    [[nodiscard]] std::uint32_t AllocateRtvSlotLocked() noexcept {
        if (rtvFreeList_.empty()) return kInvalidDescSlot;
        const std::uint32_t s = rtvFreeList_.back();
        rtvFreeList_.pop_back();
        return s;
    }

    void FreeRtvSlotLocked(std::uint32_t s) noexcept {
        if (s < kMaxRtvDescriptors) rtvFreeList_.push_back(s);
    }

    [[nodiscard]] std::uint32_t AllocateDsvSlotLocked() noexcept {
        if (dsvFreeList_.empty()) return kInvalidDescSlot;
        const std::uint32_t s = dsvFreeList_.back();
        dsvFreeList_.pop_back();
        return s;
    }

    void FreeDsvSlotLocked(std::uint32_t s) noexcept {
        if (s < kMaxDsvDescriptors) dsvFreeList_.push_back(s);
    }

    [[nodiscard]] std::uint32_t AllocateCpuSrvSlotLocked() noexcept {
        if (cpuSrvFreeList_.empty()) return kInvalidDescSlot;
        const std::uint32_t s = cpuSrvFreeList_.back();
        cpuSrvFreeList_.pop_back();
        return s;
    }

    void FreeCpuSrvSlotLocked(std::uint32_t s) noexcept {
        if (s < kMaxCpuSrvDescriptors) cpuSrvFreeList_.push_back(s);
    }

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetRtvCpuHandle(std::uint32_t s) const noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeapStart_;
        h.ptr += static_cast<SIZE_T>(s) * rtvIncSize_;
        return h;
    }

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetDsvCpuHandle(std::uint32_t s) const noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = dsvHeapStart_;
        h.ptr += static_cast<SIZE_T>(s) * dsvIncSize_;
        return h;
    }

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetCpuSrvHandle(std::uint32_t s) const noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuSrvHeapStart_;
        h.ptr += static_cast<SIZE_T>(s) * srvIncSize_;
        return h;
    }

    [[nodiscard]] ID3D12GraphicsCommandList* ResolveCommandListLocked(const NativeCommandContext& ctx) const noexcept {
        if (ctx.backend == BackendKind::D3D12 && ctx.commandList != nullptr) {
            return static_cast<ID3D12GraphicsCommandList*>(ctx.commandList);
        }
        return cmdList_;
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

    [[nodiscard]] TextureSlot* ResolveTextureOrFallbackMutableLocked(TextureHandle h) noexcept {
        if (TextureSlot* s = FindTextureMutableLocked(h)) {
            return s;
        }
        return FindTextureMutableLocked(fallbackWhiteTex_);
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

    D3D12RenderDeviceConfig config_{};
    DeviceCaps caps_{};
    bool initialized_ = false;
    bool ownsDevice_ = false;
    bool ownsQueue_ = false;
    bool ownsFence_ = false;
    bool ownedCmdListOpen_ = false;
    bool saveAndRestoreState_ = true;
    bool debugLayerActive_ = false;
    std::string diagnostics_;

    HMODULE d3d12Module_ = nullptr;
    HMODULE dxgiModule_ = nullptr;
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE pfnSerializeRootSig_ = nullptr;

    ID3D12Device* device_ = nullptr;
    ID3D12InfoQueue* infoQueue_ = nullptr;
    ID3D12CommandQueue* queue_ = nullptr;
    ID3D12Fence* fence_ = nullptr;
    HANDLE fenceEvent_ = nullptr;
    ID3D12Fence* idleFence_ = nullptr;
    HANDLE idleFenceEvent_ = nullptr;
    mutable std::uint64_t idleFenceValue_ = 0u;
    ID3D12GraphicsCommandList* cmdList_ = nullptr;
    ID3D12CommandAllocator* readbackAlloc_ = nullptr;
    ID3D12GraphicsCommandList* readbackCmdList_ = nullptr;

    ID3D12DescriptorHeap* rtvHeap_ = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHeapStart_{};
    UINT rtvIncSize_ = 0u;
    std::vector<std::uint32_t> rtvFreeList_;

    ID3D12DescriptorHeap* dsvHeap_ = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHeapStart_{};
    UINT dsvIncSize_ = 0u;
    std::vector<std::uint32_t> dsvFreeList_;

    ID3D12DescriptorHeap* cpuSrvHeap_ = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE cpuSrvHeapStart_{};
    UINT srvIncSize_ = 0u;
    std::vector<std::uint32_t> cpuSrvFreeList_;

    ID3D12DescriptorHeap* shaderVisibleSrvHeap_ = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE svSrvCpuStart_{};
    D3D12_GPU_DESCRIPTOR_HANDLE svSrvGpuStart_{};
    std::uint32_t ringSrvsPerSlot_ = 8192u;

    ID3D12RootSignature* rootSignature_ = nullptr;
    ID3D12Resource* quadIb_ = nullptr;
    std::size_t quadIbCapacity_ = 0u;
    ID3D12Resource* defaultClipWBuffer_ = nullptr;
    ID3D12Resource* zeroB1Buffer_ = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS zeroB1GpuAddr_ = 0u;

    std::unordered_map<PsoKey, ID3D12PipelineState*, PsoKeyHash> psoCache_;
    std::array<FrameSlotData, kFrameSlotCount> slots_{};
    std::uint32_t activeSlot_ = 0u;
    std::uint64_t currentFrameNumber_ = 0u;
    mutable std::uint64_t nextFenceValue_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::size_t drawBatchCount_ = 0u;
    std::size_t stateRestoreCount_ = 0u;
    std::size_t ringGrowthCount_ = 0u;

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    TextureHandle fallbackWhiteTex_{};
    std::vector<RenderTargetHandle> activeRtStack_;
    std::vector<PendingRelease> pendingReleases_;
    std::vector<PendingBufferUpload> pendingBufferUploads_;
    std::vector<PendingTextureInitUpload> pendingTextureInits_;
    std::vector<PendingTextureRegionCopy> pendingTextureCopies_;

    struct CachedD3D12PassState {
        ID3D12GraphicsCommandList* cmdList = nullptr;
        ID3D12RootSignature* boundRootSig = nullptr;
        ID3D12PipelineState* boundPso = nullptr;
        bool topologyTriangleList = false;
        D3D12_GPU_VIRTUAL_ADDRESS boundIbGpuAddr = 0u;
        UINT boundIbSizeBytes = 0u;
        bool vpValid = false;
        std::uint32_t vpW = 0u;
        std::uint32_t vpH = 0u;
        bool scValid = false;
        D3D12_RECT sc{};
        bool globalsValid = false;
        AeroGlobalsCBuffer lastGlobals{};
        D3D12_GPU_VIRTUAL_ADDRESS lastGlobalsAddr = 0u;
        D3D12_GPU_VIRTUAL_ADDRESS boundB0Addr = 0u;
        D3D12_GPU_VIRTUAL_ADDRESS boundB1Addr = 0u;
        ID3D12DescriptorHeap* boundSrvHeap = nullptr;
        bool srvTablesValid = false;
        std::uint32_t t0Cpu = kInvalidDescSlot;
        std::uint32_t t0Gen = 0u;
        std::uint32_t t1Cpu = kInvalidDescSlot;
        std::uint32_t t1Gen = 0u;
    };

    void InvalidatePassStateCacheLocked() noexcept {
        cachedPass_ = CachedD3D12PassState{};
    }

    mutable std::mutex mutex_;
    CachedD3D12PassState cachedPass_{};
};

#else

class D3D12RhiDeviceImpl {
public:
    bool Initialize(const D3D12RenderDeviceConfig&) {
        diagnostics_ = "D3D12RenderDevice is only supported on Windows targets.";
        return false;
    }
    void Shutdown() noexcept {}
    bool IsInitialized() const noexcept { return false; }
    std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    const DeviceCaps& Caps() const noexcept { return caps_; }
    void BeginFrame(std::uint64_t, std::uint32_t) {}
    std::uint64_t BeginFrameGeneration() const noexcept { return 0u; }
    void* MapVertices(std::size_t, std::size_t& off) { off = 0u; return nullptr; }
    void UnmapVertices() {}
    float* MapClipW(std::size_t, std::size_t& off) { off = 0u; return nullptr; }
    void UnmapClipW() {}
    std::uint16_t* MapDynamicIndices(std::size_t, std::size_t& off) { off = 0u; return nullptr; }
    void UnmapDynamicIndices() {}
    void EndFrame() {}
    TextureHandle CreateTexture(const TextureDesc&, const void*) { return {}; }
    void UpdateTextureRegion(TextureHandle, const RectU32&, const void*, std::uint32_t) {}
    TextureHandle WrapExternalTexture(const NativeTextureHandle&) { return {}; }
    void DestroyTexture(TextureHandle) noexcept {}
    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc&) { return {}; }
    TextureHandle GetRenderTargetTexture(RenderTargetHandle) const noexcept { return {}; }
    void DestroyRenderTarget(RenderTargetHandle) noexcept {}
    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage&) { return {}; }
    void UnregisterCustomShader(CustomShaderHandle) noexcept {}
    void BeginOffscreenPass(const NativeCommandContext&, RenderTargetHandle, const ClearDesc&) {}
    void EndOffscreenPass(const NativeCommandContext&, RenderTargetHandle) {}
    void CopyBackdropRegion(const NativeCommandContext&, TextureHandle, const RectU32&, RenderTargetHandle) {}
    void DrawBatch(const NativeCommandContext&, const RenderBatchCommand&) {}
    void SetSaveAndRestoreState(bool) noexcept {}
    bool SaveAndRestoreState() const noexcept { return false; }
    TextureHandle WrapExternalResource(void*, std::uint32_t, std::uint32_t, TextureFormat, std::uint32_t, std::uint64_t) { return {}; }
    void* GetNativeResource(TextureHandle) const noexcept { return nullptr; }
    std::uint32_t GetTextureResourceState(TextureHandle) const noexcept { return 0u; }
    void SetTextureResourceState(TextureHandle, std::uint32_t) noexcept {}
    void* GetRenderTargetResource(RenderTargetHandle) const noexcept { return nullptr; }
    std::uint32_t GetRenderTargetResourceState(RenderTargetHandle) const noexcept { return 0u; }
    void SetRenderTargetResourceState(RenderTargetHandle, std::uint32_t) noexcept {}
    void TransitionRenderTargetForPresent(const NativeCommandContext&, RenderTargetHandle) {}
    void* ActiveDevice() const noexcept { return nullptr; }
    void* ActiveCommandQueue() const noexcept { return nullptr; }
    void* ActiveCommandList() const noexcept { return nullptr; }
    std::uint64_t CurrentFrameFenceValue() const noexcept { return 0u; }
    void WaitForGpuIdle() {}
    bool IsDebugLayerActive() const noexcept { return false; }
    std::size_t DrainDebugMessages(std::vector<D3D12DebugMessage>&) { return 0u; }
    std::size_t DebugErrorAndWarningCount() const noexcept { return 0u; }
    bool ReadbackRenderTargetRgba8(RenderTargetHandle, std::uint32_t, std::uint32_t, std::vector<std::uint8_t>&) const { return false; }
    std::uint32_t ActiveFrameSlot() const noexcept { return 0u; }
    std::size_t DrawBatchCount() const noexcept { return 0u; }
    std::size_t StateRestoreCount() const noexcept { return 0u; }
    std::size_t PsoCacheSize() const noexcept { return 0u; }
    std::size_t RingGrowthCount() const noexcept { return 0u; }
    std::size_t PendingReleaseCount() const noexcept { return 0u; }
    bool HasInfoQueue() const noexcept { return false; }
private:
    DeviceCaps caps_{};
    std::string diagnostics_;
};

#endif

} // namespace rhi::detail

D3D12RenderDevice::D3D12RenderDevice()
    : impl_(std::make_unique<rhi::detail::D3D12RhiDeviceImpl>()) {}

D3D12RenderDevice::~D3D12RenderDevice() = default;

bool D3D12RenderDevice::Initialize(const D3D12RenderDeviceConfig& config) {
    return impl_->Initialize(config);
}

void D3D12RenderDevice::Shutdown() noexcept {
    impl_->Shutdown();
}

bool D3D12RenderDevice::IsInitialized() const noexcept {
    return impl_->IsInitialized();
}

std::string_view D3D12RenderDevice::LastDiagnostics() const noexcept {
    return impl_->LastDiagnostics();
}

const DeviceCaps& D3D12RenderDevice::Caps() const noexcept {
    return impl_->Caps();
}

void D3D12RenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}

std::uint64_t D3D12RenderDevice::BeginFrameGeneration() const noexcept {
    return impl_->BeginFrameGeneration();
}

void* D3D12RenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}

void D3D12RenderDevice::UnmapVertices() {
    impl_->UnmapVertices();
}

float* D3D12RenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}

void D3D12RenderDevice::UnmapClipW() {
    impl_->UnmapClipW();
}

std::uint16_t* D3D12RenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}

void D3D12RenderDevice::UnmapDynamicIndices() {
    impl_->UnmapDynamicIndices();
}

void D3D12RenderDevice::EndFrame() {
    impl_->EndFrame();
}

TextureHandle D3D12RenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}

void D3D12RenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}

TextureHandle D3D12RenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}

void D3D12RenderDevice::DestroyTexture(TextureHandle tex) noexcept {
    impl_->DestroyTexture(tex);
}

RenderTargetHandle D3D12RenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}

TextureHandle D3D12RenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}

void D3D12RenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept {
    impl_->DestroyRenderTarget(rt);
}

CustomShaderHandle D3D12RenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}

void D3D12RenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}

void D3D12RenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}

void D3D12RenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}

void D3D12RenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}

void D3D12RenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}

void D3D12RenderDevice::SetSaveAndRestoreState(bool enabled) noexcept {
    impl_->SetSaveAndRestoreState(enabled);
}

bool D3D12RenderDevice::SaveAndRestoreState() const noexcept {
    return impl_->SaveAndRestoreState();
}

TextureHandle D3D12RenderDevice::WrapExternalResource(
    void* id3d12Resource,
    std::uint32_t width,
    std::uint32_t height,
    TextureFormat fmt,
    std::uint32_t initialResourceState,
    std::uint64_t externalGpuDescriptorPtr) {
    return impl_->WrapExternalResource(
        id3d12Resource,
        width,
        height,
        fmt,
        initialResourceState,
        externalGpuDescriptorPtr);
}

void* D3D12RenderDevice::GetNativeResource(TextureHandle tex) const noexcept {
    return impl_->GetNativeResource(tex);
}

std::uint32_t D3D12RenderDevice::GetTextureResourceState(TextureHandle tex) const noexcept {
    return impl_->GetTextureResourceState(tex);
}

void D3D12RenderDevice::SetTextureResourceState(TextureHandle tex, std::uint32_t state) noexcept {
    impl_->SetTextureResourceState(tex, state);
}

void* D3D12RenderDevice::GetRenderTargetResource(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetResource(rt);
}

std::uint32_t D3D12RenderDevice::GetRenderTargetResourceState(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetResourceState(rt);
}

void D3D12RenderDevice::SetRenderTargetResourceState(RenderTargetHandle rt, std::uint32_t state) noexcept {
    impl_->SetRenderTargetResourceState(rt, state);
}

void D3D12RenderDevice::TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt) {
    impl_->TransitionRenderTargetForPresent(ctx, rt);
}

bool D3D12RenderDevice::CopyRenderTarget(
    const NativeCommandContext& ctx,
    RenderTargetHandle srcRt,
    RenderTargetHandle dstRt) {
    return impl_->CopyRenderTarget(ctx, srcRt, dstRt);
}

void* D3D12RenderDevice::ActiveDevice() const noexcept {
    return impl_->ActiveDevice();
}

void* D3D12RenderDevice::ActiveCommandQueue() const noexcept {
    return impl_->ActiveCommandQueue();
}

void* D3D12RenderDevice::ActiveCommandList() const noexcept {
    return impl_->ActiveCommandList();
}

std::uint64_t D3D12RenderDevice::CurrentFrameFenceValue() const noexcept {
    return impl_->CurrentFrameFenceValue();
}

void D3D12RenderDevice::WaitForGpuIdle() {
    impl_->WaitForGpuIdle();
}

bool D3D12RenderDevice::IsDebugLayerActive() const noexcept {
    return impl_->IsDebugLayerActive();
}

std::size_t D3D12RenderDevice::DrainDebugMessages(std::vector<D3D12DebugMessage>& outMessages) {
    return impl_->DrainDebugMessages(outMessages);
}

std::size_t D3D12RenderDevice::DebugErrorAndWarningCount() const noexcept {
    return impl_->DebugErrorAndWarningCount();
}

bool D3D12RenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}

std::uint32_t D3D12RenderDevice::ActiveFrameSlot() const noexcept {
    return impl_->ActiveFrameSlot();
}

std::size_t D3D12RenderDevice::DrawBatchCount() const noexcept {
    return impl_->DrawBatchCount();
}

std::size_t D3D12RenderDevice::StateRestoreCount() const noexcept {
    return impl_->StateRestoreCount();
}

std::size_t D3D12RenderDevice::PsoCacheSize() const noexcept {
    return impl_->PsoCacheSize();
}

std::size_t D3D12RenderDevice::RingGrowthCount() const noexcept {
    return impl_->RingGrowthCount();
}

std::size_t D3D12RenderDevice::PendingReleaseCount() const noexcept {
    return impl_->PendingReleaseCount();
}

bool D3D12RenderDevice::HasInfoQueue() const noexcept {
    return impl_->HasInfoQueue();
}

} // namespace aero
