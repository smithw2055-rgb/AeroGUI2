#include "aero/render/rhi/VulkanRenderDevice.hpp"
#include "VulkanRhiAbi.hpp"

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

#if defined(_WIN32)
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

using namespace aero::rhi::vk;

inline constexpr std::uint32_t kFrameSlotCount = 3u;
inline constexpr std::uint32_t kMaxSamples = 1u;
inline constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex);
inline constexpr std::size_t kClipWStrideBytes = sizeof(float);
inline constexpr std::uint32_t kSpirvMagic = 0x07230203u;
inline constexpr std::size_t kVulkanUboSliceSize = 256u;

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
    std::uint32_t globalFlags = 5u; // bit 0: ndcKeepY=1, bit 2: textureOriginTopLeft=1
};
static_assert(sizeof(AeroGlobalsUbo) == 32u, "AeroGlobalsUbo must be 32 bytes.");

// Matches SPIR-V std140 layout of EffectParams : register(b1) where float3 u_EffectPad1 aligns to 160.
struct alignas(16) VulkanEffectParamsUbo {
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
    std::uint32_t std140Pad[3]{0u, 0u, 0u};
    float effectPad1[3]{0.0f, 0.0f, 0.0f};
    float tailPad = 0.0f;
};
static_assert(sizeof(VulkanEffectParamsUbo) == 176u, "VulkanEffectParamsUbo must be 176 bytes.");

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

[[nodiscard]] VkFormat ToVkFormat(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:   return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::RGBA8_SRGB:    return VK_FORMAT_R8G8B8A8_SRGB;
        case TextureFormat::BGRA8_UNORM:   return VK_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::BGRA8_SRGB:    return VK_FORMAT_B8G8R8A8_SRGB;
        case TextureFormat::R8_UNORM:      return VK_FORMAT_R8_UNORM;
        case TextureFormat::RGBA16F:       return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::RGB10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case TextureFormat::BC1_UNORM:     return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case TextureFormat::BC1_SRGB:      return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        case TextureFormat::BC2_UNORM:     return VK_FORMAT_BC2_UNORM_BLOCK;
        case TextureFormat::BC2_SRGB:      return VK_FORMAT_BC2_SRGB_BLOCK;
        case TextureFormat::BC3_UNORM:     return VK_FORMAT_BC3_UNORM_BLOCK;
        case TextureFormat::BC3_SRGB:      return VK_FORMAT_BC3_SRGB_BLOCK;
        case TextureFormat::BC4_UNORM:     return VK_FORMAT_BC4_UNORM_BLOCK;
        case TextureFormat::BC5_UNORM:     return VK_FORMAT_BC5_UNORM_BLOCK;
        case TextureFormat::BC6H_UF16:     return VK_FORMAT_BC6H_UFLOAT_BLOCK;
        case TextureFormat::BC7_UNORM:     return VK_FORMAT_BC7_UNORM_BLOCK;
        case TextureFormat::BC7_SRGB:      return VK_FORMAT_BC7_SRGB_BLOCK;
        case TextureFormat::ASTC_4x4_UNORM:return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        case TextureFormat::ASTC_4x4_SRGB: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
        case TextureFormat::ASTC_6x6_UNORM:return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
        case TextureFormat::ASTC_6x6_SRGB: return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
        case TextureFormat::ASTC_8x8_UNORM:return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
        case TextureFormat::ASTC_8x8_SRGB: return VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
        case TextureFormat::Unknown:
        default:                           return VK_FORMAT_UNDEFINED;
    }
}

[[nodiscard]] TextureFormat FromVkFormat(VkFormat fmt) noexcept {
    switch (fmt) {
        case VK_FORMAT_R8G8B8A8_UNORM:           return TextureFormat::RGBA8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:            return TextureFormat::RGBA8_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM:           return TextureFormat::BGRA8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB:            return TextureFormat::BGRA8_SRGB;
        case VK_FORMAT_R8_UNORM:                 return TextureFormat::R8_UNORM;
        case VK_FORMAT_R16G16B16A16_SFLOAT:      return TextureFormat::RGBA16F;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return TextureFormat::RGB10A2_UNORM;
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:     return TextureFormat::BC1_UNORM;
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:      return TextureFormat::BC1_SRGB;
        case VK_FORMAT_BC2_UNORM_BLOCK:          return TextureFormat::BC2_UNORM;
        case VK_FORMAT_BC2_SRGB_BLOCK:           return TextureFormat::BC2_SRGB;
        case VK_FORMAT_BC3_UNORM_BLOCK:          return TextureFormat::BC3_UNORM;
        case VK_FORMAT_BC3_SRGB_BLOCK:           return TextureFormat::BC3_SRGB;
        case VK_FORMAT_BC4_UNORM_BLOCK:          return TextureFormat::BC4_UNORM;
        case VK_FORMAT_BC5_UNORM_BLOCK:          return TextureFormat::BC5_UNORM;
        case VK_FORMAT_BC6H_UFLOAT_BLOCK:        return TextureFormat::BC6H_UF16;
        case VK_FORMAT_BC7_UNORM_BLOCK:          return TextureFormat::BC7_UNORM;
        case VK_FORMAT_BC7_SRGB_BLOCK:           return TextureFormat::BC7_SRGB;
        case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:     return TextureFormat::ASTC_4x4_UNORM;
        case VK_FORMAT_ASTC_4x4_SRGB_BLOCK:      return TextureFormat::ASTC_4x4_SRGB;
        case VK_FORMAT_ASTC_6x6_UNORM_BLOCK:     return TextureFormat::ASTC_6x6_UNORM;
        case VK_FORMAT_ASTC_6x6_SRGB_BLOCK:      return TextureFormat::ASTC_6x6_SRGB;
        case VK_FORMAT_ASTC_8x8_UNORM_BLOCK:     return TextureFormat::ASTC_8x8_UNORM;
        case VK_FORMAT_ASTC_8x8_SRGB_BLOCK:      return TextureFormat::ASTC_8x8_SRGB;
        default:                                 return TextureFormat::Unknown;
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

[[nodiscard]] VkFormat ToVkViewFormat(TextureFormat fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return wantSrgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return wantSrgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return wantSrgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return wantSrgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return wantSrgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return wantSrgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
            return wantSrgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
            return wantSrgb ? VK_FORMAT_ASTC_6x6_SRGB_BLOCK : VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return wantSrgb ? VK_FORMAT_ASTC_8x8_SRGB_BLOCK : VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
        default:
            return ToVkFormat(fmt);
    }
}

[[nodiscard]] bool AreVkFormatsCopyCompatible(VkFormat a, VkFormat b) noexcept {
    if (a == b) return true;
    const auto normalize = [](VkFormat f) noexcept -> VkFormat {
        switch (f) {
            case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
            case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
            default: return f;
        }
    };
    return normalize(a) == normalize(b);
}

[[nodiscard]] std::uint32_t BytesPerPixelForReadbackFormat(VkFormat fmt) noexcept {
    switch (fmt) {
        case VK_FORMAT_R8_UNORM:                 return 1u;
        case VK_FORMAT_R16G16B16A16_SFLOAT:      return 8u;
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        default:                                 return 4u;
    }
}

[[nodiscard]] std::uint8_t FloatToUnorm8(float v) noexcept {
    if (!std::isfinite(v)) return 0u;
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
}

[[nodiscard]] std::uint32_t PackColorRgbaU32(const Color& c) noexcept {
    const std::uint32_t r = FloatToUnorm8(c.r);
    const std::uint32_t g = FloatToUnorm8(c.g);
    const std::uint32_t b = FloatToUnorm8(c.b);
    const std::uint32_t a = FloatToUnorm8(c.a);
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

[[nodiscard]] bool IsValidSpirvBlob(const void* data, std::size_t size) noexcept {
    if (!data || size < 20u || (size & 3u) != 0u) {
        return false;
    }
    std::uint32_t magic = 0u;
    std::memcpy(&magic, data, sizeof(magic));
    return magic == kSpirvMagic;
}

struct PsoKey {
    std::uint8_t pipeline = 0u;
    std::uint64_t customShaderId = 0u;
    VkFormat vkFormat = VK_FORMAT_R8G8B8A8_UNORM;
    std::uint8_t blendMode = 0u;
    bool hasPerspective3D = false;
    std::uint32_t sampleCount = 1u;
    bool useLegacyRenderPass = false;
    std::uint64_t externalRenderPass = 0u;
    std::uint8_t stencilMode = 0u;
    std::uint8_t stencilClipMask = 0u;
    bool hasStencilAttachment = false;

    bool operator==(const PsoKey& o) const noexcept {
        return pipeline == o.pipeline &&
               customShaderId == o.customShaderId &&
               vkFormat == o.vkFormat &&
               blendMode == o.blendMode &&
               hasPerspective3D == o.hasPerspective3D &&
               sampleCount == o.sampleCount &&
               useLegacyRenderPass == o.useLegacyRenderPass &&
               externalRenderPass == o.externalRenderPass &&
               stencilMode == o.stencilMode &&
               stencilClipMask == o.stencilClipMask &&
               hasStencilAttachment == o.hasStencilAttachment;
    }
};

struct PsoKeyHash {
    std::size_t operator()(const PsoKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.pipeline);
        h = h * 1315423911u ^ std::hash<std::uint64_t>{}(k.customShaderId);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.vkFormat);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.blendMode);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.hasPerspective3D ? 1u : 0u);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.sampleCount);
        h = h * 1315423911u ^ static_cast<std::size_t>(k.useLegacyRenderPass ? 1u : 0u);
        h = h * 1315423911u ^ std::hash<std::uint64_t>{}(k.externalRenderPass);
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

struct RenderPassKey {
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    std::uint32_t sampleCount = 1u;
    bool clearOnLoad = true;
    bool hasStencil = false;
    bool clearStencil = false;

    bool operator==(const RenderPassKey& o) const noexcept {
        return format == o.format && sampleCount == o.sampleCount &&
               clearOnLoad == o.clearOnLoad && hasStencil == o.hasStencil &&
               clearStencil == o.clearStencil;
    }
};

struct RenderPassKeyHash {
    std::size_t operator()(const RenderPassKey& k) const noexcept {
        return static_cast<std::size_t>(k.format) * 1315423911u ^
               (static_cast<std::size_t>(k.sampleCount) << 4u) ^
               static_cast<std::size_t>(k.clearOnLoad ? 1u : 0u) ^
               (static_cast<std::size_t>(k.hasStencil ? 1u : 0u) << 1u) ^
               (static_cast<std::size_t>(k.clearStencil ? 1u : 0u) << 2u);
    }
};

void StageFlagsAndAccessForLayout(
    VkImageLayout layout,
    VkFlags& outStage,
    VkFlags& outAccess) noexcept {
    switch (layout) {
        case VK_IMAGE_LAYOUT_UNDEFINED:
            outStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            outAccess = 0u;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            outStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            outAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            outStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            outAccess = VK_ACCESS_TRANSFER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            outStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            outAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            outStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            outAccess = VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
            outStage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
            outAccess = 0u;
            break;
        default:
            outStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            outAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            break;
    }
}

} // namespace

class VulkanRhiDeviceImpl {
public:
    VulkanRhiDeviceImpl() = default;
    ~VulkanRhiDeviceImpl() { Shutdown(); }

    static VkBool32 AERO_VKAPI DebugMessengerTrampoline(
        VkFlags messageSeverity,
        VkFlags messageTypes,
        const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
        void* pUserData) {
        auto* self = static_cast<VulkanRhiDeviceImpl*>(pUserData);
        if (!self || !pCallbackData) {
            return VK_FALSE;
        }
        std::lock_guard<std::mutex> lock(self->debugMutex_);
        if (messageSeverity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)) {
            self->debugErrorAndWarningCount_.fetch_add(1u, std::memory_order_relaxed);
        }
        VulkanDebugMessage msg{};
        msg.severity = messageSeverity;
        msg.messageType = messageTypes;
        msg.messageIdNumber = pCallbackData->messageIdNumber;
        if (pCallbackData->pMessageIdName) {
            msg.messageIdName = pCallbackData->pMessageIdName;
        }
        if (pCallbackData->pMessage) {
            msg.message = pCallbackData->pMessage;
        }
        self->debugMessages_.push_back(std::move(msg));
        return VK_FALSE;
    }

    bool Initialize(const VulkanRenderDeviceConfig& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        config_ = config;
        saveAndRestoreState_ = config.saveAndRestoreState;
        diagnostics_.clear();

        if (!LoadVulkanLibraryLocked()) {
            return false;
        }
        if (!CreateOrAdoptInstanceLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!SelectPhysicalDeviceLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateOrAdoptDeviceLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!ResolveDeviceFunctionsLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateCommandInfrastructureLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreatePipelineResourcesLocked()) {
            ShutdownLocked();
            return false;
        }
        if (!CreateUploadRingLocked()) {
            ShutdownLocked();
            return false;
        }

        // Create 1x1 white fallback texture
        const std::uint32_t whitePx = 0xFFFFFFFFu;
        TextureDesc whiteDesc{};
        whiteDesc.width = 1u;
        whiteDesc.height = 1u;
        whiteDesc.mipLevels = 1u;
        whiteDesc.format = TextureFormat::RGBA8_UNORM;
        whiteDesc.debugName = "AeroVulkanFallbackWhite";
        if (!CreateTextureInternalLocked(whiteDesc, &whitePx, fallbackWhiteTex_)) {
            diagnostics_ = "Failed to create fallback white Vulkan texture.";
            ShutdownLocked();
            return false;
        }

        PopulateCapsLocked();
        initialized_ = true;
        diagnostics_ = useDynamicRendering_
            ? "VulkanRenderDevice initialized (VK_KHR_dynamic_rendering)."
            : "VulkanRenderDevice initialized (legacy VkRenderPass).";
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

        const std::uint32_t prevSlotIdx = activeSlot_;
        bool abortedUnsubmittedOwnedFrame = false;
        if (ownsDevice_ && ownedCmdBufOpen_ && prevSlotIdx < kFrameSlotCount && slots_[prevSlotIdx].cmdBuf) {
            SuspendActivePassLocked(slots_[prevSlotIdx].cmdBuf);
            (void)pfnEndCommandBuffer_(slots_[prevSlotIdx].cmdBuf);
            ownedCmdBufOpen_ = false;
            abortedUnsubmittedOwnedFrame = true;
        }
        if (abortedUnsubmittedOwnedFrame) {
            for (TextureSlot& t : textures_) {
                if (t.alive) {
                    t.currentLayout = t.committedLayout;
                }
            }
            for (RenderTargetSlot& rt : renderTargets_) {
                if (rt.alive) {
                    rt.extLayout = rt.committedExtLayout;
                }
            }
        }
        for (const ActivePassEntry& entry : activePassStack_) {
            if (RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(entry.rt)) {
                SetRenderTargetLayoutInternalLocked(*rtSlot, VK_IMAGE_LAYOUT_UNDEFINED);
                if (rtSlot->colorTexture.IsValid()) {
                    if (TextureSlot* t = FindTextureMutableLocked(rtSlot->colorTexture)) {
                        t->committedLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                    }
                } else {
                    rtSlot->committedExtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                }
            }
        }
        activePassStack_.clear();

        currentFrameNumber_ = (frameNumber > currentFrameNumber_) ? frameNumber : (currentFrameNumber_ + 1u);
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        FrameSlotData& slot = slots_[activeSlot_];

        if (ownsDevice_ && slot.fence && slot.submitted) {
            (void)pfnWaitForFences_(device_, 1u, &slot.fence, VK_TRUE, ~0ULL);
            slot.submitted = false;
        }
        if (ownsDevice_ && slot.fence) {
            (void)pfnResetFences_(device_, 1u, &slot.fence);
        }

        ProcessPendingReleasesLocked(false);

        if (slot.pages.size() > 1u) {
            for (std::size_t i = 1u; i < slot.pages.size(); ++i) {
                if (ownsDevice_) {
                    DestroyUploadPageLocked(slot.pages[i]);
                } else {
                    QueuePendingBufferReleaseLocked(slot.pages[i].buffer, slot.pages[i].memory);
                    slot.pages[i].buffer = VK_NULL_HANDLE;
                    slot.pages[i].memory = VK_NULL_HANDLE;
                }
            }
            slot.pages.resize(1u);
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

        for (VkDescriptorPool dp : slot.descPools) {
            if (dp && pfnResetDescriptorPool_) {
                (void)pfnResetDescriptorPool_(device_, dp, 0u);
            }
        }
        slot.descPoolCursor = 0u;

        if (ownsDevice_ && slot.cmdBuf && pfnResetCommandBuffer_ && pfnBeginCommandBuffer_) {
            (void)pfnResetCommandBuffer_(slot.cmdBuf, 0u);
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (pfnBeginCommandBuffer_(slot.cmdBuf, &bi) == VK_SUCCESS) {
                ownedCmdBufOpen_ = true;
                FlushPendingUploadsOutOfBandLocked();
            }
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

    void EndFrameWithSemaphores(
        std::uint64_t waitSemaphore,
        std::uint32_t waitDstStageMask,
        std::uint64_t signalSemaphore) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        FrameSlotData& slot = slots_[activeSlot_];
        if (ownsDevice_ && ownedCmdBufOpen_ && slot.cmdBuf && queue_ && slot.fence) {
            SuspendActivePassLocked(slot.cmdBuf);
            FlushPendingUploadsLocked(slot.cmdBuf);
            (void)pfnEndCommandBuffer_(slot.cmdBuf);
            ownedCmdBufOpen_ = false;

            const VkSemaphore waitSems[1]{waitSemaphore};
            const VkFlags waitStages[1]{waitDstStageMask != 0u ? waitDstStageMask : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
            const VkSemaphore sigSems[1]{signalSemaphore};

            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = (waitSemaphore != VK_NULL_HANDLE) ? 1u : 0u;
            si.pWaitSemaphores = (waitSemaphore != VK_NULL_HANDLE) ? waitSems : nullptr;
            si.pWaitDstStageMask = (waitSemaphore != VK_NULL_HANDLE) ? waitStages : nullptr;
            si.commandBufferCount = 1u;
            si.pCommandBuffers = &slot.cmdBuf;
            si.signalSemaphoreCount = (signalSemaphore != VK_NULL_HANDLE) ? 1u : 0u;
            si.pSignalSemaphores = (signalSemaphore != VK_NULL_HANDLE) ? sigSems : nullptr;

            if (pfnQueueSubmit_(queue_, 1u, &si, slot.fence) == VK_SUCCESS) {
                slot.submitted = true;
                for (TextureSlot& t : textures_) {
                    if (t.alive) {
                        t.committedLayout = t.currentLayout;
                    }
                }
                for (RenderTargetSlot& rt : renderTargets_) {
                    if (rt.alive) {
                        rt.committedExtLayout = rt.extLayout;
                    }
                }
            }
        } else if (!ownsDevice_) {
            for (TextureSlot& t : textures_) {
                if (t.alive) {
                    t.committedLayout = t.currentLayout;
                }
            }
            for (RenderTargetSlot& rt : renderTargets_) {
                if (rt.alive) {
                    rt.committedExtLayout = rt.extLayout;
                }
            }
        }
        activePassStack_.clear();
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
        if (!slot || !slot->image || slot->isExternal || slot->isRenderTarget) {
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

        const TextureFormat fmt = slot->desc.format;
        const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(fmt);
        const std::uint32_t blockExt = TextureFormatBlockExtent(fmt);
        if (unitBytes == 0u || blockExt == 0u) {
            return;
        }
        if (IsCompressedTextureFormat(fmt)) {
            if ((region.x % blockExt) != 0u || (region.y % blockExt) != 0u) {
                return;
            }
            if (((copyW % blockExt) != 0u && (region.x + copyW) != slot->desc.width) ||
                ((copyH % blockExt) != 0u && (region.y + copyH) != slot->desc.height)) {
                return;
            }
        }

        const std::uint32_t bx = 1u + (copyW - 1u) / blockExt;
        const std::uint32_t by = 1u + (copyH - 1u) / blockExt;
        const std::uint32_t tightRowBytes = bx * unitBytes;
        const std::uint32_t srcRowPitch = (rowPitch > 0u) ? rowPitch : tightRowBytes;
        const std::size_t uploadBytes = static_cast<std::size_t>(tightRowBytes) * by;

        VkBuffer stagingBuf = VK_NULL_HANDLE;
        VkDeviceMemory stagingMem = VK_NULL_HANDLE;
        std::uint8_t* stagingCpu = nullptr;
        if (!CreateStagingBufferLocked(uploadBytes, stagingBuf, stagingMem, stagingCpu)) {
            return;
        }
        const auto* srcBytes = static_cast<const std::uint8_t*>(data);
        for (std::uint32_t y = 0u; y < by; ++y) {
            std::memcpy(
                stagingCpu + static_cast<std::size_t>(y) * tightRowBytes,
                srcBytes + static_cast<std::size_t>(y) * srcRowPitch,
                tightRowBytes);
        }
        pfnUnmapMemory_(device_, stagingMem);

        PendingTextureRegionCopy op{};
        op.image = slot->image;
        op.textureHandle = tex;
        op.stagingBuffer = stagingBuf;
        op.stagingMemory = stagingMem;
        op.dstX = region.x;
        op.dstY = region.y;
        op.width = copyW;
        op.height = copyH;

        pendingTextureCopies_.push_back(op);
        FlushPendingUploadsOutOfBandLocked();
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !externalTex.IsValid()) {
            return TextureHandle::Invalid();
        }
        if (externalTex.backend != BackendKind::Vulkan &&
            externalTex.backend != BackendKind::CustomEngine) {
            return TextureHandle::Invalid();
        }
        const VkImageView extView = static_cast<VkImageView>(externalTex.primary);
        const VkImageLayout extLayout = (externalTex.descriptor != 0u)
            ? static_cast<VkImageLayout>(externalTex.descriptor)
            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return WrapExternalImageLocked(
            VK_NULL_HANDLE,
            extView,
            externalTex.width,
            externalTex.height,
            externalTex.format,
            extLayout,
            externalTex.isSrgb);
    }

    TextureHandle WrapExternalImage(
        std::uint64_t vkImage,
        std::uint64_t vkImageView,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        std::uint32_t currentVkImageLayout,
        bool isSrgb) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_) {
            return TextureHandle::Invalid();
        }
        return WrapExternalImageLocked(
            vkImage,
            vkImageView,
            width,
            height,
            fmt,
            static_cast<VkImageLayout>(currentVkImageLayout),
            isSrgb);
    }

    void DestroyTexture(TextureHandle tex) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        DestroyTextureLocked(tex);
    }

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return RenderTargetHandle::Invalid();
        }

        if (desc.isExternalBackbuffer) {
            const VkImage extImage = static_cast<VkImage>(reinterpret_cast<std::uintptr_t>(desc.nativeTargetView));
            if (extImage == VK_NULL_HANDLE) {
                return RenderTargetHandle::Invalid();
            }
            VkFormat vkFmt = ToVkFormat(desc.format);
            if (vkFmt == VK_FORMAT_UNDEFINED) {
                vkFmt = static_cast<VkFormat>(config_.defaultBackbufferVkFormat);
            }
            if (vkFmt == VK_FORMAT_UNDEFINED) {
                vkFmt = VK_FORMAT_B8G8R8A8_UNORM;
            }
            const VkImageView view = CreateImageViewLocked(extImage, vkFmt, 1u, false);
            if (view == VK_NULL_HANDLE) {
                return RenderTargetHandle::Invalid();
            }

            const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
            RenderTargetSlot& rt = renderTargets_[rtIdx0];
            rt.alive = true;
            rt.isExternalBackbuffer = true;
            rt.desc = desc;
            rt.vkFormat = vkFmt;
            rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
            rt.extImage = extImage;
            rt.extView = view;
            rt.extLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            rt.committedExtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            rt.colorTexture = TextureHandle::Invalid();
            rt.dsImage = VK_NULL_HANDLE;
            rt.dsMemory = VK_NULL_HANDLE;
            rt.dsView = VK_NULL_HANDLE;
            rt.dsLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (desc.needStencil && stencilVkFormat_ != VK_FORMAT_UNDEFINED) {
                VkImage dsImage = VK_NULL_HANDLE;
                VkDeviceMemory dsMemory = VK_NULL_HANDLE;
                VkImageView dsView = VK_NULL_HANDLE;
                if (CreateImageAndMemoryLocked(
                        desc.width, desc.height, 1u, stencilVkFormat_, 0u,
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, dsImage, dsMemory)) {
                    VkImageViewCreateInfo ivci{};
                    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                    ivci.image = dsImage;
                    ivci.viewType = 1u;
                    ivci.format = stencilVkFormat_;
                    ivci.subresourceRange.aspectMask = (stencilVkFormat_ == VK_FORMAT_S8_UINT)
                        ? VK_IMAGE_ASPECT_STENCIL_BIT
                        : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
                    ivci.subresourceRange.levelCount = 1u;
                    ivci.subresourceRange.layerCount = 1u;
                    if (pfnCreateImageView_(device_, &ivci, nullptr, &dsView) == VK_SUCCESS && dsView != VK_NULL_HANDLE) {
                        rt.dsImage = dsImage;
                        rt.dsMemory = dsMemory;
                        rt.dsView = dsView;
                    } else {
                        pfnDestroyImage_(device_, dsImage, nullptr);
                        pfnFreeMemory_(device_, dsMemory, nullptr);
                    }
                }
            }
            rt.framebuffers.clear();
            return RenderTargetHandle{MakeHandleId(rtIdx0 + 1u, rt.generation)};
        }

        const VkFormat vkFmt = ToVkFormat(desc.format);
        if (vkFmt == VK_FORMAT_UNDEFINED || IsCompressedTextureFormat(desc.format)) {
            return RenderTargetHandle::Invalid();
        }

        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        const VkFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!CreateImageAndMemoryLocked(desc.width, desc.height, 1u, vkFmt, 0u, usage, image, memory)) {
            return RenderTargetHandle::Invalid();
        }

        const bool isR8 = (desc.format == TextureFormat::R8_UNORM);
        const VkImageView view = CreateImageViewLocked(image, vkFmt, 1u, isR8);
        if (view == VK_NULL_HANDLE) {
            pfnDestroyImage_(device_, image, nullptr);
            pfnFreeMemory_(device_, memory, nullptr);
            return RenderTargetHandle::Invalid();
        }

        const std::uint32_t texIdx0 = AllocateTextureSlotLocked();
        TextureSlot& tSlot = textures_[texIdx0];
        tSlot.alive = true;
        tSlot.isExternal = false;
        tSlot.isRenderTarget = true;
        tSlot.ownsImage = true;
        tSlot.ownsView = true;
        tSlot.image = image;
        tSlot.memory = memory;
        tSlot.viewUnorm = view;
        tSlot.viewSrgb = VK_NULL_HANDLE;
        tSlot.vkFormat = vkFmt;
        tSlot.currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        tSlot.committedLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        tSlot.desc = TextureDesc{};
        tSlot.desc.width = desc.width;
        tSlot.desc.height = desc.height;
        tSlot.desc.mipLevels = 1u;
        tSlot.desc.format = desc.format;
        tSlot.desc.isDynamic = true;
        tSlot.desc.isSrgb = IsSrgbTextureFormat(desc.format);
        const TextureHandle texHandle{MakeHandleId(texIdx0 + 1u, tSlot.generation)};

        VkImage dsImage = VK_NULL_HANDLE;
        VkDeviceMemory dsMemory = VK_NULL_HANDLE;
        VkImageView dsView = VK_NULL_HANDLE;
        if (desc.needStencil && stencilVkFormat_ != VK_FORMAT_UNDEFINED) {
            if (CreateImageAndMemoryLocked(
                    desc.width, desc.height, 1u, stencilVkFormat_, 0u,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, dsImage, dsMemory)) {
                VkImageViewCreateInfo ivci{};
                ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                ivci.image = dsImage;
                ivci.viewType = 1u; // 2D
                ivci.format = stencilVkFormat_;
                ivci.subresourceRange.aspectMask = (stencilVkFormat_ == VK_FORMAT_S8_UINT)
                    ? VK_IMAGE_ASPECT_STENCIL_BIT
                    : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
                ivci.subresourceRange.baseMipLevel = 0u;
                ivci.subresourceRange.levelCount = 1u;
                ivci.subresourceRange.baseArrayLayer = 0u;
                ivci.subresourceRange.layerCount = 1u;
                if (pfnCreateImageView_(device_, &ivci, nullptr, &dsView) != VK_SUCCESS || dsView == VK_NULL_HANDLE) {
                    pfnDestroyImage_(device_, dsImage, nullptr);
                    pfnFreeMemory_(device_, dsMemory, nullptr);
                    dsImage = VK_NULL_HANDLE;
                    dsMemory = VK_NULL_HANDLE;
                    dsView = VK_NULL_HANDLE;
                }
            }
        }

        const std::uint32_t rtIdx0 = AllocateRenderTargetSlotLocked();
        RenderTargetSlot& rt = renderTargets_[rtIdx0];
        rt.alive = true;
        rt.isExternalBackbuffer = false;
        rt.desc = desc;
        rt.vkFormat = vkFmt;
        rt.sampleCount = std::max<std::uint32_t>(1u, desc.sampleCount);
        rt.extImage = VK_NULL_HANDLE;
        rt.extView = VK_NULL_HANDLE;
        rt.extLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        rt.committedExtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        rt.dsImage = dsImage;
        rt.dsMemory = dsMemory;
        rt.dsView = dsView;
        rt.dsLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        rt.colorTexture = texHandle;
        rt.framebuffers.clear();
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

            for (auto& fbKv : slot.framebuffers) {
                if (fbKv.second != VK_NULL_HANDLE) {
                    QueuePendingHandleReleaseLocked(0u, 0u, fbKv.second, 0u);
                }
            }
            slot.framebuffers.clear();
            if (slot.extView != VK_NULL_HANDLE) {
                QueuePendingHandleReleaseLocked(slot.extView, 0u, 0u, 0u);
                slot.extView = VK_NULL_HANDLE;
            }
            if (slot.dsImage != VK_NULL_HANDLE || slot.dsMemory != VK_NULL_HANDLE || slot.dsView != VK_NULL_HANDLE) {
                PendingRelease pr{};
                pr.image = slot.dsImage;
                pr.memory = slot.dsMemory;
                pr.view1 = slot.dsView;
                pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
                pendingReleases_.push_back(pr);
                slot.dsImage = VK_NULL_HANDLE;
                slot.dsMemory = VK_NULL_HANDLE;
                slot.dsView = VK_NULL_HANDLE;
                slot.dsLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            }
            slot.extImage = VK_NULL_HANDLE;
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
        if (!initialized_ || !device_) {
            return CustomShaderHandle::Invalid();
        }
        std::string err;
        if (!ValidateCustomShaderPackage(pkg, &err)) {
            diagnostics_ = err;
            return CustomShaderHandle::Invalid();
        }
        if (pkg.backend != BackendKind::Vulkan &&
            !(pkg.backend == BackendKind::CustomEngine && pkg.nativePipelineOrShader != nullptr)) {
            diagnostics_ = "VulkanRenderDevice only accepts BackendKind::Vulkan SPIR-V shaders or native VkPipeline hooks.";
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
        slot.nativePipeline = VK_NULL_HANDLE;
        slot.vsModule = VK_NULL_HANDLE;
        slot.psModule = VK_NULL_HANDLE;
        slot.userParamBytes = std::min<std::uint32_t>(pkg.userParamBytes, kMaxCustomShaderUserParamBytes);
        slot.customTextureSlots = std::min<std::uint32_t>(pkg.customTextureSlots, kMaxCustomShaderTextureSlots);

        if (pkg.nativePipelineOrShader != nullptr && pkg.pixelBytecode == nullptr) {
            slot.nativePipeline = static_cast<VkPipeline>(reinterpret_cast<std::uintptr_t>(pkg.nativePipelineOrShader));
            return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
        }

        CustomShaderPackage resolved = pkg;
        std::string entryStorage;
        if (pkg.vertexBytecode == nullptr && pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize >= 4u) {
            std::uint32_t magic = 0u;
            std::memcpy(&magic, pkg.pixelBytecode, sizeof(magic));
            if (magic == kAshaderMagic) {
                if (!ParseAshaderPackage(
                        pkg.pixelBytecode,
                        pkg.pixelBytecodeSize,
                        BackendKind::Vulkan,
                        resolved,
                        &entryStorage,
                        &err)) {
                    slot.alive = false;
                    diagnostics_ = err;
                    return CustomShaderHandle::Invalid();
                }
                slot.userParamBytes = std::min<std::uint32_t>(resolved.userParamBytes, kMaxCustomShaderUserParamBytes);
                slot.customTextureSlots = std::min<std::uint32_t>(resolved.customTextureSlots, kMaxCustomShaderTextureSlots);
            }
        }

        if (!IsValidSpirvBlob(resolved.pixelBytecode, resolved.pixelBytecodeSize)) {
            slot.alive = false;
            diagnostics_ = "CustomShaderPackage requires valid SPIR-V pixel bytecode.";
            return CustomShaderHandle::Invalid();
        }

        const void* vsData = resolved.vertexBytecode;
        std::size_t vsSize = resolved.vertexBytecodeSize;
        if (!vsData || vsSize == 0u) {
            const ShaderBlobView plsVs = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, ShaderTargetFormat::Spirv, ShaderStage::Vertex);
            if (!plsVs.IsValid()) {
                slot.alive = false;
                return CustomShaderHandle::Invalid();
            }
            vsData = plsVs.data;
            vsSize = plsVs.size;
        }
        if (!IsValidSpirvBlob(vsData, vsSize)) {
            slot.alive = false;
            diagnostics_ = "CustomShaderPackage requires valid SPIR-V vertex bytecode.";
            return CustomShaderHandle::Invalid();
        }

        slot.vsModule = CreateShaderModuleLocked(vsData, vsSize);
        slot.psModule = CreateShaderModuleLocked(resolved.pixelBytecode, resolved.pixelBytecodeSize);
        if (slot.vsModule == VK_NULL_HANDLE || slot.psModule == VK_NULL_HANDLE) {
            if (slot.vsModule != VK_NULL_HANDLE) pfnDestroyShaderModule_(device_, slot.vsModule, nullptr);
            if (slot.psModule != VK_NULL_HANDLE) pfnDestroyShaderModule_(device_, slot.psModule, nullptr);
            slot.vsModule = VK_NULL_HANDLE;
            slot.psModule = VK_NULL_HANDLE;
            slot.alive = false;
            diagnostics_ = "vkCreateShaderModule failed for CustomShaderPackage SPIR-V.";
            return CustomShaderHandle::Invalid();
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
                QueuePendingHandleReleaseLocked(0u, it->second, 0u, 0u);
                it = psoCache_.erase(it);
            } else {
                ++it;
            }
        }
        if (slot.vsModule != VK_NULL_HANDLE) {
            QueuePendingHandleReleaseLocked(0u, 0u, 0u, slot.vsModule);
            slot.vsModule = VK_NULL_HANDLE;
        }
        if (slot.psModule != VK_NULL_HANDLE) {
            QueuePendingHandleReleaseLocked(0u, 0u, 0u, slot.psModule);
            slot.psModule = VK_NULL_HANDLE;
        }
        slot.nativePipeline = VK_NULL_HANDLE;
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
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        if (!cb) {
            return;
        }
        SuspendActivePassLocked(cb);
        FlushPendingUploadsLocked(cb);

        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!rtSlot) {
            ResumeActivePassLocked(cb);
            return;
        }
        VkImage rtImg = VK_NULL_HANDLE;
        VkImageView rtView = VK_NULL_HANDLE;
        VkImageLayout rtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ResolveRenderTargetHandlesLocked(*rtSlot, rtImg, rtView, rtLayout);
        if (rtImg == VK_NULL_HANDLE || rtView == VK_NULL_HANDLE) {
            ResumeActivePassLocked(cb);
            return;
        }

        if (rtLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            TransitionImageLayoutLocked(cb, rtImg, rtLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1u);
            SetRenderTargetLayoutInternalLocked(*rtSlot, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        if (rtSlot->dsImage != VK_NULL_HANDLE &&
            rtSlot->dsLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL &&
            stencilVkFormat_ != VK_FORMAT_UNDEFINED) {
            VkImageMemoryBarrier dsBarrier{};
            dsBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            dsBarrier.srcAccessMask = 0u;
            dsBarrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dsBarrier.oldLayout = rtSlot->dsLayout;
            dsBarrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            dsBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            dsBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            dsBarrier.image = rtSlot->dsImage;
            dsBarrier.subresourceRange.aspectMask = (stencilVkFormat_ == VK_FORMAT_S8_UINT)
                ? VK_IMAGE_ASPECT_STENCIL_BIT
                : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
            dsBarrier.subresourceRange.baseMipLevel = 0u;
            dsBarrier.subresourceRange.levelCount = 1u;
            dsBarrier.subresourceRange.baseArrayLayer = 0u;
            dsBarrier.subresourceRange.layerCount = 1u;
            pfnCmdPipelineBarrier_(
                cb,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                0u, 0u, nullptr, 0u, nullptr, 1u, &dsBarrier);
            rtSlot->dsLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }

        ActivePassEntry entry{};
        entry.rt = rt;
        entry.format = rtSlot->vkFormat;
        entry.width = std::max<std::uint32_t>(1u, rtSlot->desc.width);
        entry.height = std::max<std::uint32_t>(1u, rtSlot->desc.height);
        entry.sampleCount = rtSlot->sampleCount;
        entry.image = rtImg;
        entry.view = rtView;
        entry.dsView = rtSlot->dsView;
        entry.isExternalBackbuffer = rtSlot->isExternalBackbuffer;
        activePassStack_.push_back(entry);

        BeginPassOnEntryLocked(cb, *rtSlot, entry, clear.clearColor, clear.color, clear.clearStencil);
    }

    void EndOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        if (!cb) {
            return;
        }

        bool endedPass = false;
        if (!activePassStack_.empty() && activePassStack_.back().rt == rt) {
            if (useDynamicRendering_) {
                pfnCmdEndRendering_(cb);
            } else {
                pfnCmdEndRenderPass_(cb);
            }
            activePassStack_.pop_back();
            endedPass = true;
        } else {
            // Defensive cleanup if caller closed out of LIFO order
            for (auto it = activePassStack_.rbegin(); it != activePassStack_.rend(); ++it) {
                if (it->rt == rt) {
                    SuspendActivePassLocked(cb);
                    activePassStack_.erase(std::next(it).base());
                    endedPass = true;
                    break;
                }
            }
        }
        if (!endedPass) {
            return;
        }

        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (rtSlot && !rtSlot->isExternalBackbuffer) {
            VkImage rtImg = VK_NULL_HANDLE;
            VkImageView rtView = VK_NULL_HANDLE;
            VkImageLayout rtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ResolveRenderTargetHandlesLocked(*rtSlot, rtImg, rtView, rtLayout);
            if (rtImg != VK_NULL_HANDLE && rtLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                TransitionImageLayoutLocked(cb, rtImg, rtLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1u);
                SetRenderTargetLayoutInternalLocked(*rtSlot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }

        if (!activePassStack_.empty()) {
            ResumeActivePassLocked(cb);
            RestoreHostStateIfNeededLocked(cb, false);
        } else {
            RestoreHostStateIfNeededLocked(cb, true);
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
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        if (!cb) {
            return;
        }
        TextureSlot* srcSlot = FindTextureMutableLocked(srcSceneOrRt);
        RenderTargetSlot* dstSlot = FindRenderTargetMutableLocked(dstRt);
        if (!srcSlot || !srcSlot->image || !dstSlot ||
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

        SuspendActivePassLocked(cb);
        FlushPendingUploadsLocked(cb);

        VkImage dstImg = VK_NULL_HANDLE;
        VkImageView dstView = VK_NULL_HANDLE;
        VkImageLayout dstLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ResolveRenderTargetHandlesLocked(*dstSlot, dstImg, dstView, dstLayout);

        if (!dstSlot->isExternalBackbuffer &&
            dstImg != VK_NULL_HANDLE &&
            srcSlot->image != dstImg &&
            AreVkFormatsCopyCompatible(srcSlot->vkFormat, dstSlot->vkFormat)) {
            if (srcSlot->currentLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
                TransitionImageLayoutLocked(cb, srcSlot->image, srcSlot->currentLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcSlot->desc.mipLevels);
                srcSlot->currentLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            }
            if (dstLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
                TransitionImageLayoutLocked(cb, dstImg, dstLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u);
                SetRenderTargetLayoutInternalLocked(*dstSlot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            }

            VkImageCopy region{};
            region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.srcSubresource.mipLevel = 0u;
            region.srcSubresource.baseArrayLayer = 0u;
            region.srcSubresource.layerCount = 1u;
            region.srcOffset = {static_cast<std::int32_t>(sx0), static_cast<std::int32_t>(sy0), 0};
            region.dstSubresource = region.srcSubresource;
            region.dstOffset = {0, 0, 0};
            region.extent = {copyW, copyH, 1u};
            pfnCmdCopyImage_(cb, srcSlot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);

            TransitionImageLayoutLocked(cb, srcSlot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, srcSlot->desc.mipLevels);
            srcSlot->currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            TransitionImageLayoutLocked(cb, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1u);
            SetRenderTargetLayoutInternalLocked(*dstSlot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

            ResumeActivePassLocked(cb);
            RestoreHostStateIfNeededLocked(cb, activePassStack_.empty());
            return;
        }

        // Fallback: mode-0 EffectPostProcess quad
        if (dstImg != VK_NULL_HANDLE && dstView != VK_NULL_HANDLE) {
            if (srcSlot->currentLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                TransitionImageLayoutLocked(cb, srcSlot->image, srcSlot->currentLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, srcSlot->desc.mipLevels);
                srcSlot->currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (dstLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
                TransitionImageLayoutLocked(cb, dstImg, dstLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1u);
                SetRenderTargetLayoutInternalLocked(*dstSlot, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            }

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
            std::size_t vPageIdx = 0u;
            std::size_t vPageOffset = 0u;
            if (AllocateSlotRingMemoryLocked(slot, sizeof(quad), 16u, vPageIdx, vPageOffset) &&
                EnsureQuadIndexCapacityLocked(1u)) {
                FlushPendingUploadsLocked(cb);
                std::memcpy(slot.pages[vPageIdx].cpuPtr + vPageOffset, quad.data(), sizeof(quad));

                AeroGlobalsUbo globals{};
                globals.viewportSize[0] = dw;
                globals.viewportSize[1] = dh;
                globals.outputEncoding = static_cast<std::uint32_t>(dstSlot->desc.outputEncoding);
                globals.paperWhiteNits = dstSlot->desc.paperWhiteNits;
                globals.maxLuminanceNits = 1000.0f;
                globals.globalFlags = 5u;

                VulkanEffectParamsUbo ep{};
                ep.effectMode = 0;
                ep.effectParams[0] = 1.0f;
                ep.effectParams[1] = 1.0f;
                ep.effectUvMin[0] = u0;
                ep.effectUvMin[1] = v0;
                ep.effectUvMax[0] = u1;
                ep.effectUvMax[1] = v1;

                VkBuffer b0Buf = VK_NULL_HANDLE;
                VkDeviceSize b0Off = 0u;
                VkBuffer b1Buf = VK_NULL_HANDLE;
                VkDeviceSize b1Off = 0u;
                PsoKey pk{};
                pk.pipeline = static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess);
                pk.vkFormat = dstSlot->vkFormat;
                pk.blendMode = static_cast<std::uint8_t>(InternalBlendMode::Opaque);
                pk.hasPerspective3D = false;
                pk.sampleCount = dstSlot->sampleCount;
                pk.useLegacyRenderPass = !useDynamicRendering_;
                VkPipeline pso = GetOrCreatePsoLocked(pk);
                if (pso != VK_NULL_HANDLE &&
                    AllocateUniformSliceLocked(slot, &globals, sizeof(globals), b0Buf, b0Off) &&
                    AllocateUniformSliceLocked(slot, &ep, sizeof(ep), b1Buf, b1Off)) {
                    VkDescriptorSet descSet = VK_NULL_HANDLE;
                    if (WriteDrawDescriptorSetLocked(slot, b0Buf, b0Off, b1Buf, b1Off, *srcSlot, false, *srcSlot, false, descSet)) {
                        ActivePassEntry tmpEntry{};
                        tmpEntry.rt = dstRt;
                        tmpEntry.format = dstSlot->vkFormat;
                        tmpEntry.width = dstSlot->desc.width;
                        tmpEntry.height = dstSlot->desc.height;
                        tmpEntry.sampleCount = dstSlot->sampleCount;
                        tmpEntry.image = dstImg;
                        tmpEntry.view = dstView;
                        tmpEntry.isExternalBackbuffer = dstSlot->isExternalBackbuffer;
                        BeginPassOnEntryLocked(cb, *dstSlot, tmpEntry, true, Color{0, 0, 0, 0});

                        const VkViewport vp{0.0f, 0.0f, dw, dh, 0.0f, 1.0f};
                        const VkRect2D sc{{0, 0}, {dstSlot->desc.width, dstSlot->desc.height}};
                        pfnCmdSetViewport_(cb, 0u, 1u, &vp);
                        pfnCmdSetScissor_(cb, 0u, 1u, &sc);
                        pfnCmdBindPipeline_(cb, 0u, pso);
                        pfnCmdBindDescriptorSets_(cb, 0u, pipelineLayout_, 0u, 1u, &descSet, 0u, nullptr);
                        const VkBuffer vbs[2]{slot.pages[vPageIdx].buffer, defaultClipWBuffer_};
                        const VkDeviceSize vOffs[2]{static_cast<VkDeviceSize>(vPageOffset), 0u};
                        pfnCmdBindVertexBuffers_(cb, 0u, 2u, vbs, vOffs);
                        pfnCmdBindIndexBuffer_(cb, quadIb_, 0u, 1u); // VK_INDEX_TYPE_UINT32
                        pfnCmdDrawIndexed_(cb, 6u, 1u, 0u, 0, 0u);

                        if (useDynamicRendering_) {
                            pfnCmdEndRendering_(cb);
                        } else {
                            pfnCmdEndRenderPass_(cb);
                        }
                    }
                }
            }
            if (!dstSlot->isExternalBackbuffer) {
                TransitionImageLayoutLocked(cb, dstImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1u);
                SetRenderTargetLayoutInternalLocked(*dstSlot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }

        ResumeActivePassLocked(cb);
        RestoreHostStateIfNeededLocked(cb, activePassStack_.empty());
    }

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) {
            return;
        }
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        if (!cb) {
            return;
        }

        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = std::max<std::size_t>(
                (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u,
                (static_cast<std::size_t>(cmd.vertexCount) + 3u) / 4u);
            if (!EnsureQuadIndexCapacityLocked(requiredQuads)) {
                return;
            }
        }

        FrameSlotData& slot = slots_[activeSlot_];
        VkBuffer vb0 = VK_NULL_HANDLE;
        VkDeviceSize vb0Off = 0u;
        if (!ResolveVertexSliceLocked(slot, cmd.vertexByteOffset, vb0, vb0Off)) {
            return;
        }
        VkBuffer vb1 = defaultClipWBuffer_;
        VkDeviceSize vb1Off = 0u;
        if (cmd.hasPerspective3D) {
            if (!ResolveClipWSliceLocked(slot, cmd.clipWFloatOffset, vb1, vb1Off)) {
                vb1 = defaultClipWBuffer_;
                vb1Off = 0u;
            }
        }

        TextureSlot* t0Slot = nullptr;
        TextureSlot* t1Slot = nullptr;
        bool t0PreferSrgb = false;
        bool t1PreferSrgb = false;
        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            t0Slot = ResolveTextureOrFallbackMutableLocked(cmd.uiAtlasTex);
            t1Slot = ResolveTextureOrFallbackMutableLocked(cmd.imageTex);
            t0PreferSrgb = false;
            t1PreferSrgb = RequiresSrgbImageView(cmd.outputEncoding);
        } else {
            t0Slot = ResolveTextureOrFallbackMutableLocked(cmd.imageTex);
            t1Slot = ResolveTextureOrFallbackMutableLocked(cmd.auxTex);
        }
        if (!t0Slot || !t1Slot) {
            return;
        }

        const bool hasPendingUploads =
            !pendingBufferUploads_.empty() || !pendingTextureInits_.empty() || !pendingTextureCopies_.empty();
        const bool needLayoutFix =
            (t0Slot->image != VK_NULL_HANDLE && t0Slot->currentLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
            (t1Slot->image != VK_NULL_HANDLE && t1Slot->currentLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        if (hasPendingUploads || needLayoutFix) {
            if (!activePassStack_.empty()) {
                SuspendActivePassLocked(cb);
                FlushPendingUploadsLocked(cb);
                EnsureTextureReadOnlyLocked(cb, *t0Slot);
                EnsureTextureReadOnlyLocked(cb, *t1Slot);
                ResumeActivePassLocked(cb);
            } else if (config_.externalRenderPass == 0u) {
                FlushPendingUploadsLocked(cb);
                EnsureTextureReadOnlyLocked(cb, *t0Slot);
                EnsureTextureReadOnlyLocked(cb, *t1Slot);
            } else {
                // External render pass is active on cb: flush uploads on internal queue cb so we never issue barriers/copies inside external VkRenderPass
                FlushPendingUploadsOutOfBandLocked();
            }
        }

        VkFormat activeVkFmt = (config_.defaultBackbufferVkFormat != 0u)
            ? static_cast<VkFormat>(config_.defaultBackbufferVkFormat)
            : VK_FORMAT_R8G8B8A8_UNORM;
        std::uint32_t activeSamples = 1u;
        bool usingExternalRp = false;
        if (!activePassStack_.empty()) {
            activeVkFmt = activePassStack_.back().format;
            activeSamples = activePassStack_.back().sampleCount;
        } else {
            if (config_.externalRenderPass != 0u) {
                usingExternalRp = true;
            }
            if (cmd.outputEncoding == OutputColorEncoding::HdrScRgb) {
                activeVkFmt = VK_FORMAT_R16G16B16A16_SFLOAT;
            } else if (cmd.outputEncoding == OutputColorEncoding::HdrPq10) {
                activeVkFmt = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
            }
        }

        PsoKey pk{};
        pk.pipeline = static_cast<std::uint8_t>(cmd.pipeline);
        pk.customShaderId = (cmd.pipeline == RenderPipelineKind::CustomBrush) ? cmd.customShader.id : 0u;
        pk.vkFormat = activeVkFmt;
        pk.blendMode = static_cast<std::uint8_t>(ToInternalBlendMode(cmd.blendMode));
        pk.hasPerspective3D = cmd.hasPerspective3D;
        pk.sampleCount = activeSamples;
        pk.useLegacyRenderPass = usingExternalRp ? true : !useDynamicRendering_;
        pk.externalRenderPass = usingExternalRp ? config_.externalRenderPass : 0u;
        pk.stencilMode = static_cast<std::uint8_t>(cmd.stencilMode);
        pk.stencilClipMask = static_cast<std::uint8_t>(cmd.stencilClipMask & 0xE0u);
        pk.hasStencilAttachment = (!activePassStack_.empty() && activePassStack_.back().dsView != VK_NULL_HANDLE);

        VkPipeline pso = GetOrCreatePsoLocked(pk);
        if (pso == VK_NULL_HANDLE) {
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

        AeroGlobalsUbo globals{};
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
        globals.globalFlags = 5u; // bit 0: ndcKeepY=1, bit 2: textureOriginTopLeft=1

        VkBuffer b0Buf = VK_NULL_HANDLE;
        VkDeviceSize b0Off = 0u;
        if (!AllocateUniformSliceLocked(slot, &globals, sizeof(globals), b0Buf, b0Off)) {
            return;
        }

        VkBuffer b1Buf = zeroB1Buffer_;
        VkDeviceSize b1Off = 0u;
        if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            const EffectUniformParams& srcEp = cmd.effectParams;
            VulkanEffectParamsUbo ep{};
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
            if (!AllocateUniformSliceLocked(slot, &ep, sizeof(ep), b1Buf, b1Off)) {
                return;
            }
        } else if (cmd.pipeline == RenderPipelineKind::CustomBrush) {
            std::array<std::uint8_t, kMaxCustomShaderUserParamBytes> userBuf{};
            const std::size_t copyBytes = std::min<std::size_t>(
                cmd.customUserParamBytes,
                kMaxCustomShaderUserParamBytes);
            if (copyBytes > 0u) {
                std::memcpy(userBuf.data(), cmd.customUserParams.data(), copyBytes);
            }
            if (!AllocateUniformSliceLocked(slot, userBuf.data(), userBuf.size(), b1Buf, b1Off)) {
                return;
            }
        }

        VkDescriptorSet descSet = VK_NULL_HANDLE;
        if (!WriteDrawDescriptorSetLocked(slot, b0Buf, b0Off, b1Buf, b1Off, *t0Slot, t0PreferSrgb, *t1Slot, t1PreferSrgb, descSet)) {
            return;
        }

        const VkViewport vp{0.0f, 0.0f, static_cast<float>(vpW), static_cast<float>(vpH), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {vpW, vpH}};
        if (cmd.scissorActive) {
            const std::uint32_t sx0 = std::min(cmd.scissorRect.x, vpW);
            const std::uint32_t sy0 = std::min(cmd.scissorRect.y, vpH);
            const std::uint32_t sx1 = std::min(cmd.scissorRect.x + cmd.scissorRect.width, vpW);
            const std::uint32_t sy1 = std::min(cmd.scissorRect.y + cmd.scissorRect.height, vpH);
            sc.offset = {static_cast<std::int32_t>(sx0), static_cast<std::int32_t>(sy0)};
            sc.extent = {sx1 > sx0 ? (sx1 - sx0) : 0u, sy1 > sy0 ? (sy1 - sy0) : 0u};
        }

        pfnCmdSetViewport_(cb, 0u, 1u, &vp);
        pfnCmdSetScissor_(cb, 0u, 1u, &sc);
        pfnCmdBindPipeline_(cb, 0u, pso);
        pfnCmdBindDescriptorSets_(cb, 0u, pipelineLayout_, 0u, 1u, &descSet, 0u, nullptr);
        const VkBuffer vbs[2]{vb0, vb1};
        const VkDeviceSize vOffs[2]{vb0Off, vb1Off};
        pfnCmdBindVertexBuffers_(cb, 0u, 2u, vbs, vOffs);
        if (cmd.isTriangleList) {
            if (pfnCmdDraw_) {
                pfnCmdDraw_(cb, cmd.vertexCount, 1u, 0u, 0u);
            }
        } else if (cmd.isIndexedDynamicMesh) {
            VkBuffer dynIb = VK_NULL_HANDLE;
            VkDeviceSize dynIbOff = 0u;
            if (ResolveDynamicIndexSliceLocked(slot, cmd.dynamicIndexOffset, dynIb, dynIbOff)) {
                pfnCmdBindIndexBuffer_(cb, dynIb, dynIbOff, 0u); // VK_INDEX_TYPE_UINT16
                pfnCmdDrawIndexed_(cb, cmd.indexCount, 1u, 0u, 0, 0u);
            }
        } else {
            pfnCmdBindIndexBuffer_(cb, quadIb_, 0u, 1u); // VK_INDEX_TYPE_UINT32
            pfnCmdDrawIndexed_(cb, cmd.indexCount, 1u, 0u, 0, 0u);
        }
        drawBatchCount_ += 1u;
    }

    void SetSaveAndRestoreState(bool enabled) noexcept { saveAndRestoreState_ = enabled; }
    [[nodiscard]] bool SaveAndRestoreState() const noexcept { return saveAndRestoreState_; }

    [[nodiscard]] std::uint64_t GetNativeImage(TextureHandle tex) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const TextureSlot* s = FindTextureLocked(tex);
        return s ? s->image : 0u;
    }

    [[nodiscard]] std::uint64_t GetNativeImageView(TextureHandle tex, bool srgb) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const TextureSlot* s = FindTextureLocked(tex);
        if (!s) return 0u;
        return (srgb && s->viewSrgb != VK_NULL_HANDLE) ? s->viewSrgb : s->viewUnorm;
    }

    [[nodiscard]] std::uint32_t GetTextureLayout(TextureHandle tex) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const TextureSlot* s = FindTextureLocked(tex);
        return s ? static_cast<std::uint32_t>(s->currentLayout) : 0u;
    }

    void SetTextureLayout(TextureHandle tex, std::uint32_t vkImageLayout) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (TextureSlot* s = FindTextureMutableLocked(tex)) {
            const VkImageLayout layout = static_cast<VkImageLayout>(vkImageLayout);
            s->currentLayout = layout;
            s->committedLayout = layout;
        }
    }

    [[nodiscard]] std::uint64_t GetRenderTargetImage(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* s = FindRenderTargetLocked(rt);
        if (!s) return 0u;
        if (s->colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(s->colorTexture);
            return t ? t->image : 0u;
        }
        return s->extImage;
    }

    [[nodiscard]] std::uint64_t GetRenderTargetImageView(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* s = FindRenderTargetLocked(rt);
        if (!s) return 0u;
        if (s->colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(s->colorTexture);
            return t ? t->viewUnorm : 0u;
        }
        return s->extView;
    }

    [[nodiscard]] std::uint32_t GetRenderTargetLayout(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* s = FindRenderTargetLocked(rt);
        if (!s) return 0u;
        if (s->colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(s->colorTexture);
            return t ? static_cast<std::uint32_t>(t->currentLayout) : 0u;
        }
        return static_cast<std::uint32_t>(s->extLayout);
    }

    void SetRenderTargetLayout(RenderTargetHandle rt, std::uint32_t vkImageLayout) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (RenderTargetSlot* s = FindRenderTargetMutableLocked(rt)) {
            const VkImageLayout layout = static_cast<VkImageLayout>(vkImageLayout);
            SetRenderTargetLayoutInternalLocked(*s, layout);
            if (s->colorTexture.IsValid()) {
                if (TextureSlot* t = FindTextureMutableLocked(s->colorTexture)) {
                    t->committedLayout = layout;
                }
            } else {
                s->committedExtLayout = layout;
            }
        }
    }

    void TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return;
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(rt);
        if (!cb || !rtSlot) return;
        SuspendActivePassLocked(cb);
        VkImage img = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        ResolveRenderTargetHandlesLocked(*rtSlot, img, view, layout);
        if (img != VK_NULL_HANDLE && layout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
            TransitionImageLayoutLocked(cb, img, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 1u);
            SetRenderTargetLayoutInternalLocked(*rtSlot, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        }
    }

    bool CopyRenderTarget(
        const NativeCommandContext& ctx,
        RenderTargetHandle srcRt,
        RenderTargetHandle dstRt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return false;
        VkCommandBuffer cb = ResolveCommandBufferLocked(ctx);
        RenderTargetSlot* srcSlot = FindRenderTargetMutableLocked(srcRt);
        RenderTargetSlot* dstSlot = FindRenderTargetMutableLocked(dstRt);
        if (!cb || !srcSlot || !dstSlot) return false;

        VkImage srcImg = VK_NULL_HANDLE, dstImg = VK_NULL_HANDLE;
        VkImageView srcView = VK_NULL_HANDLE, dstView = VK_NULL_HANDLE;
        VkImageLayout srcLayout = VK_IMAGE_LAYOUT_UNDEFINED, dstLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ResolveRenderTargetHandlesLocked(*srcSlot, srcImg, srcView, srcLayout);
        ResolveRenderTargetHandlesLocked(*dstSlot, dstImg, dstView, dstLayout);
        if (srcImg == VK_NULL_HANDLE || dstImg == VK_NULL_HANDLE || srcImg == dstImg) {
            return false;
        }
        if (srcSlot->desc.width != dstSlot->desc.width ||
            srcSlot->desc.height != dstSlot->desc.height ||
            srcSlot->sampleCount != dstSlot->sampleCount ||
            !AreVkFormatsCopyCompatible(srcSlot->vkFormat, dstSlot->vkFormat)) {
            return false;
        }

        SuspendActivePassLocked(cb);
        if (srcLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            TransitionImageLayoutLocked(cb, srcImg, srcLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1u);
        }
        if (dstLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            TransitionImageLayoutLocked(cb, dstImg, dstLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u);
        }

        VkImageCopy region{};
        region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.srcSubresource.layerCount = 1u;
        region.dstSubresource = region.srcSubresource;
        region.extent = {srcSlot->desc.width, srcSlot->desc.height, 1u};
        pfnCmdCopyImage_(cb, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);

        const VkImageLayout restoreSrc = (srcLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : srcLayout;
        const VkImageLayout restoreDst = dstSlot->isExternalBackbuffer ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        TransitionImageLayoutLocked(cb, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, restoreSrc, 1u);
        TransitionImageLayoutLocked(cb, dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, restoreDst, 1u);
        SetRenderTargetLayoutInternalLocked(*srcSlot, restoreSrc);
        SetRenderTargetLayoutInternalLocked(*dstSlot, restoreDst);
        return true;
    }

    [[nodiscard]] void* ActiveInstance() const noexcept { return instance_; }
    [[nodiscard]] void* ActivePhysicalDevice() const noexcept { return physicalDevice_; }
    [[nodiscard]] void* ActiveDevice() const noexcept { return device_; }
    [[nodiscard]] void* ActiveGraphicsQueue() const noexcept { return queue_; }
    [[nodiscard]] std::uint32_t GraphicsQueueFamilyIndex() const noexcept { return graphicsQueueFamilyIndex_; }
    [[nodiscard]] void* ActiveCommandBuffer() const noexcept {
        return (activeSlot_ < kFrameSlotCount) ? slots_[activeSlot_].cmdBuf : nullptr;
    }
    [[nodiscard]] std::uint64_t CurrentFrameFence() const noexcept {
        return (activeSlot_ < kFrameSlotCount) ? slots_[activeSlot_].fence : 0u;
    }
    [[nodiscard]] void* GetInstanceProcAddrPtr() const noexcept {
        return reinterpret_cast<void*>(pfnGetInstanceProcAddr_);
    }

    void WaitForGpuIdle() {
        std::lock_guard<std::mutex> lock(mutex_);
        WaitForGpuIdleLocked();
        ProcessPendingReleasesLocked(true);
    }

    [[nodiscard]] bool IsDynamicRenderingActive() const noexcept { return useDynamicRendering_; }
    [[nodiscard]] bool IsValidationActive() const noexcept { return validationActive_; }

    std::size_t DrainDebugMessages(std::vector<VulkanDebugMessage>& outMessages) {
        std::lock_guard<std::mutex> lock(debugMutex_);
        const std::size_t count = debugMessages_.size();
        for (auto& m : debugMessages_) {
            outMessages.push_back(std::move(m));
        }
        debugMessages_.clear();
        return count;
    }

    [[nodiscard]] std::size_t DebugErrorAndWarningCount() const noexcept {
        return debugErrorAndWarningCount_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !queue_ || !utilityCmdBuf_ || !utilityFence_) {
            return false;
        }
        const RenderTargetSlot* rtSlot = FindRenderTargetLocked(rt);
        if (!rtSlot) {
            return false;
        }
        VkImage srcImg = VK_NULL_HANDLE;
        VkImageLayout prevLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (rtSlot->colorTexture.IsValid()) {
            const TextureSlot* tSlot = FindTextureLocked(rtSlot->colorTexture);
            if (!tSlot || tSlot->image == VK_NULL_HANDLE) return false;
            srcImg = tSlot->image;
            prevLayout = tSlot->currentLayout;
        } else {
            srcImg = rtSlot->extImage;
            prevLayout = rtSlot->extLayout;
        }
        if (srcImg == VK_NULL_HANDLE) {
            return false;
        }

        const std::uint32_t rw = (width > 0u) ? std::min(width, rtSlot->desc.width) : rtSlot->desc.width;
        const std::uint32_t rh = (height > 0u) ? std::min(height, rtSlot->desc.height) : rtSlot->desc.height;
        if (rw == 0u || rh == 0u) {
            return false;
        }
        const std::uint32_t bpp = BytesPerPixelForReadbackFormat(rtSlot->vkFormat);
        const std::size_t totalBytes = static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * bpp;

        VkBuffer rbBuf = VK_NULL_HANDLE;
        VkDeviceMemory rbMem = VK_NULL_HANDLE;
        if (!CreateBufferAndMemoryLocked(
                totalBytes,
                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                rbBuf,
                rbMem)) {
            return false;
        }

        WaitForGpuIdleLocked();

        (void)pfnResetFences_(device_, 1u, &utilityFence_);
        (void)pfnResetCommandBuffer_(utilityCmdBuf_, 0u);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (pfnBeginCommandBuffer_(utilityCmdBuf_, &bi) != VK_SUCCESS) {
            pfnDestroyBuffer_(device_, rbBuf, nullptr);
            pfnFreeMemory_(device_, rbMem, nullptr);
            return false;
        }

        if (prevLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            TransitionImageLayoutLocked(utilityCmdBuf_, srcImg, prevLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1u);
        }

        VkBufferImageCopy region{};
        region.bufferOffset = 0u;
        region.bufferRowLength = 0u;
        region.bufferImageHeight = 0u;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0u;
        region.imageSubresource.baseArrayLayer = 0u;
        region.imageSubresource.layerCount = 1u;
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {rw, rh, 1u};
        pfnCmdCopyImageToBuffer_(utilityCmdBuf_, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbBuf, 1u, &region);

        const VkImageLayout restoreLayout = (prevLayout == VK_IMAGE_LAYOUT_UNDEFINED)
            ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            : prevLayout;
        TransitionImageLayoutLocked(utilityCmdBuf_, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, restoreLayout, 1u);
        (void)pfnEndCommandBuffer_(utilityCmdBuf_);

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1u;
        si.pCommandBuffers = &utilityCmdBuf_;
        if (pfnQueueSubmit_(queue_, 1u, &si, utilityFence_) != VK_SUCCESS) {
            pfnDestroyBuffer_(device_, rbBuf, nullptr);
            pfnFreeMemory_(device_, rbMem, nullptr);
            return false;
        }
        (void)pfnWaitForFences_(device_, 1u, &utilityFence_, VK_TRUE, ~0ULL);

        void* mapped = nullptr;
        if (pfnMapMemory_(device_, rbMem, 0u, totalBytes, 0u, &mapped) != VK_SUCCESS || !mapped) {
            pfnDestroyBuffer_(device_, rbBuf, nullptr);
            pfnFreeMemory_(device_, rbMem, nullptr);
            return false;
        }

        outRgba8.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * 4u);
        const auto* srcBase = static_cast<const std::uint8_t*>(mapped);
        const std::size_t srcPitch = static_cast<std::size_t>(rw) * bpp;

        for (std::uint32_t y = 0u; y < rh; ++y) {
            const std::uint8_t* row = srcBase + static_cast<std::size_t>(y) * srcPitch;
            std::uint8_t* dstRow = outRgba8.data() + static_cast<std::size_t>(y) * rw * 4u;
            if (rtSlot->vkFormat == VK_FORMAT_B8G8R8A8_UNORM || rtSlot->vkFormat == VK_FORMAT_B8G8R8A8_SRGB) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = row[x * 4u + 2u];
                    dstRow[x * 4u + 1u] = row[x * 4u + 1u];
                    dstRow[x * 4u + 2u] = row[x * 4u + 0u];
                    dstRow[x * 4u + 3u] = row[x * 4u + 3u];
                }
            } else if (rtSlot->vkFormat == VK_FORMAT_R16G16B16A16_SFLOAT) {
                const auto* hrow = reinterpret_cast<const std::uint16_t*>(row);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 0u]));
                    dstRow[x * 4u + 1u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 1u]));
                    dstRow[x * 4u + 2u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 2u]));
                    dstRow[x * 4u + 3u] = FloatToUnorm8(HalfToFloat(hrow[x * 4u + 3u]));
                }
            } else if (rtSlot->vkFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                const auto* urow = reinterpret_cast<const std::uint32_t*>(row);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint32_t p = urow[x];
                    dstRow[x * 4u + 0u] = static_cast<std::uint8_t>(((p >> 0u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 1u] = static_cast<std::uint8_t>(((p >> 10u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 2u] = static_cast<std::uint8_t>(((p >> 20u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 3u] = static_cast<std::uint8_t>(((p >> 30u) & 0x3u) * 255u / 3u);
                }
            } else if (rtSlot->vkFormat == VK_FORMAT_R8_UNORM) {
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

        pfnUnmapMemory_(device_, rbMem);
        pfnDestroyBuffer_(device_, rbBuf, nullptr);
        pfnFreeMemory_(device_, rbMem, nullptr);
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

private:
    struct UploadPage {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::uint8_t* cpuPtr = nullptr;
        std::size_t capacityBytes = 0u;
        std::size_t usedBytes = 0u;
    };

    struct MappedSlice {
        std::size_t virtualStart = 0u;
        std::size_t sizeBytes = 0u;
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
    };

    struct FrameSlotData {
        VkCommandPool cmdPool = VK_NULL_HANDLE;
        VkCommandBuffer cmdBuf = nullptr;
        VkFence fence = VK_NULL_HANDLE;
        bool submitted = false;
        std::vector<UploadPage> pages;
        std::vector<VkDescriptorPool> descPools;
        std::size_t descPoolCursor = 0u;
        std::vector<MappedSlice> vertexSlices;
        std::vector<MappedSlice> clipWSlices;
        std::vector<MappedSlice> dynamicIndexSlices;
        std::size_t virtualVertexCursor = 0u;
        std::size_t virtualClipWCursorFloats = 0u;
        std::size_t virtualDynamicIndexCursor = 0u;
    };

    struct PendingRelease {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view1 = VK_NULL_HANDLE;
        VkImageView view2 = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkShaderModule shaderModule = VK_NULL_HANDLE;
        std::uint64_t extDescSet = 0u;
        std::uint64_t retireFrame = 0u;
    };

    struct PendingBufferUpload {
        VkBuffer dstBuffer = VK_NULL_HANDLE;
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0u;
    };

    struct PendingTextureInitUpload {
        VkImage image = VK_NULL_HANDLE;
        TextureHandle textureHandle{};
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        std::uint32_t mipLevels = 1u;
        std::vector<VkDeviceSize> mipOffsets;
    };

    struct PendingTextureRegionCopy {
        VkImage image = VK_NULL_HANDLE;
        TextureHandle textureHandle{};
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        std::uint32_t dstX = 0u;
        std::uint32_t dstY = 0u;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
    };

    struct TextureSlot {
        bool alive = false;
        bool isExternal = false;
        bool isRenderTarget = false;
        bool ownsImage = false;
        bool ownsView = false;
        std::uint32_t generation = 1u;
        TextureDesc desc{};
        VkFormat vkFormat = VK_FORMAT_UNDEFINED;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView viewUnorm = VK_NULL_HANDLE;
        VkImageView viewSrgb = VK_NULL_HANDLE;
        VkImageLayout currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageLayout committedLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    struct RenderTargetSlot {
        bool alive = false;
        bool isExternalBackbuffer = false;
        std::uint32_t generation = 1u;
        RenderTargetDesc desc{};
        VkFormat vkFormat = VK_FORMAT_UNDEFINED;
        std::uint32_t sampleCount = 1u;
        VkImage extImage = VK_NULL_HANDLE;
        VkImageView extView = VK_NULL_HANDLE;
        VkImageLayout extLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageLayout committedExtLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage dsImage = VK_NULL_HANDLE;
        VkDeviceMemory dsMemory = VK_NULL_HANDLE;
        VkImageView dsView = VK_NULL_HANDLE;
        VkImageLayout dsLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        TextureHandle colorTexture{};
        std::unordered_map<VkRenderPass, VkFramebuffer> framebuffers;
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        std::uint64_t shaderKey = 0u;
        VkPipeline nativePipeline = VK_NULL_HANDLE;
        VkShaderModule vsModule = VK_NULL_HANDLE;
        VkShaderModule psModule = VK_NULL_HANDLE;
        std::uint32_t userParamBytes = 0u;
        std::uint32_t customTextureSlots = 0u;
    };

    struct ActivePassEntry {
        RenderTargetHandle rt{};
        VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        std::uint32_t width = 1u;
        std::uint32_t height = 1u;
        std::uint32_t sampleCount = 1u;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkImageView dsView = VK_NULL_HANDLE;
        bool isExternalBackbuffer = false;
    };

    bool LoadVulkanLibraryLocked() {
#if defined(_WIN32)
        vulkanModule_ = LoadLibraryW(L"vulkan-1.dll");
        if (!vulkanModule_) {
            diagnostics_ = "Failed to load vulkan-1.dll dynamically.";
            return false;
        }
        pfnGetInstanceProcAddr_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(vulkanModule_, "vkGetInstanceProcAddr"));
#else
        const char* candidates[] = {
#if defined(__APPLE__)
            "libvulkan.1.dylib",
            "libvulkan.dylib",
            "libMoltenVK.dylib",
#else
            "libvulkan.so.1",
            "libvulkan.so",
#endif
        };
        for (const char* name : candidates) {
            vulkanModule_ = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (vulkanModule_) break;
        }
        if (!vulkanModule_) {
            diagnostics_ = "Failed to load libvulkan dynamically.";
            return false;
        }
        pfnGetInstanceProcAddr_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(vulkanModule_, "vkGetInstanceProcAddr"));
#endif
        if (!pfnGetInstanceProcAddr_) {
            diagnostics_ = "Vulkan loader missing vkGetInstanceProcAddr.";
            return false;
        }
        return true;
    }

    template <typename PfnT>
    [[nodiscard]] PfnT GetInstProc(VkInstance inst, const char* name) const noexcept {
        return pfnGetInstanceProcAddr_
            ? reinterpret_cast<PfnT>(pfnGetInstanceProcAddr_(inst, name))
            : nullptr;
    }

    template <typename PfnT>
    [[nodiscard]] PfnT GetDevProc(const char* name) const noexcept {
        return (pfnGetDeviceProcAddr_ && device_)
            ? reinterpret_cast<PfnT>(pfnGetDeviceProcAddr_(device_, name))
            : nullptr;
    }

    bool CreateOrAdoptInstanceLocked() {
        auto pfnEnumVersion = GetInstProc<PFN_vkEnumerateInstanceVersion>(nullptr, "vkEnumerateInstanceVersion");
        auto pfnEnumLayers = GetInstProc<PFN_vkEnumerateInstanceLayerProperties>(nullptr, "vkEnumerateInstanceLayerProperties");
        auto pfnEnumExts = GetInstProc<PFN_vkEnumerateInstanceExtensionProperties>(nullptr, "vkEnumerateInstanceExtensionProperties");
        auto pfnCreateInst = GetInstProc<PFN_vkCreateInstance>(nullptr, "vkCreateInstance");

        instanceApiVersion_ = VK_API_VERSION_1_0;
        if (pfnEnumVersion) {
            std::uint32_t ver = 0u;
            if (pfnEnumVersion(&ver) == VK_SUCCESS && ver >= VK_API_VERSION_1_0) {
                instanceApiVersion_ = ver;
            }
        }

        if (config_.instance != nullptr) {
            instance_ = static_cast<VkInstance>(config_.instance);
            ownsInstance_ = false;
        } else {
            if (!pfnCreateInst) {
                diagnostics_ = "vkGetInstanceProcAddr(nullptr, \"vkCreateInstance\") returned null.";
                return false;
            }

            std::vector<const char*> layers;
            bool hasValidationLayer = false;
            if (config_.enableValidation && pfnEnumLayers) {
                std::uint32_t lc = 0u;
                if (pfnEnumLayers(&lc, nullptr) == VK_SUCCESS && lc > 0u) {
                    std::vector<VkLayerProperties> props(lc);
                    if (pfnEnumLayers(&lc, props.data()) == VK_SUCCESS) {
                        for (const auto& lp : props) {
                            if (std::strcmp(lp.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                                hasValidationLayer = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (hasValidationLayer) {
                layers.push_back("VK_LAYER_KHRONOS_validation");
            }

            std::vector<const char*> exts;
            auto addUniqueExt = [&](const char* e) {
                if (!e || e[0] == '\0') return;
                for (const char* cur : exts) {
                    if (std::strcmp(cur, e) == 0) return;
                }
                exts.push_back(e);
            };
            for (const char* e : config_.extraInstanceExtensions) {
                addUniqueExt(e);
            }

            bool hasDebugUtilsExt = false;
            if (pfnEnumExts) {
                std::uint32_t ec = 0u;
                if (pfnEnumExts(nullptr, &ec, nullptr) == VK_SUCCESS && ec > 0u) {
                    std::vector<VkExtensionProperties> extProps(ec);
                    if (pfnEnumExts(nullptr, &ec, extProps.data()) == VK_SUCCESS) {
                        for (const auto& ep : extProps) {
                            if (std::strcmp(ep.extensionName, "VK_EXT_debug_utils") == 0) {
                                hasDebugUtilsExt = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (hasValidationLayer && hasDebugUtilsExt) {
                addUniqueExt("VK_EXT_debug_utils");
            }

            VkApplicationInfo appInfo{};
            appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
            appInfo.pApplicationName = "AeroGUI2";
            appInfo.applicationVersion = 3u;
            appInfo.pEngineName = "AeroGUI2";
            appInfo.engineVersion = 3u;
            appInfo.apiVersion = (instanceApiVersion_ >= VK_API_VERSION_1_3) ? VK_API_VERSION_1_3
                : (instanceApiVersion_ >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0);

            VkInstanceCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
            ici.pApplicationInfo = &appInfo;
            ici.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
            ici.ppEnabledLayerNames = layers.empty() ? nullptr : layers.data();
            ici.enabledExtensionCount = static_cast<std::uint32_t>(exts.size());
            ici.ppEnabledExtensionNames = exts.empty() ? nullptr : exts.data();

            if (pfnCreateInst(&ici, nullptr, &instance_) != VK_SUCCESS || !instance_) {
                diagnostics_ = "vkCreateInstance failed.";
                return false;
            }
            ownsInstance_ = true;
            validationActive_ = hasValidationLayer;
        }

        pfnDestroyInstance_ = GetInstProc<PFN_vkDestroyInstance>(instance_, "vkDestroyInstance");
        pfnEnumeratePhysicalDevices_ = GetInstProc<PFN_vkEnumeratePhysicalDevices>(instance_, "vkEnumeratePhysicalDevices");
        pfnGetPhysicalDeviceProperties_ = GetInstProc<PFN_vkGetPhysicalDeviceProperties>(instance_, "vkGetPhysicalDeviceProperties");
        pfnGetPhysicalDeviceMemoryProperties_ = GetInstProc<PFN_vkGetPhysicalDeviceMemoryProperties>(instance_, "vkGetPhysicalDeviceMemoryProperties");
        pfnGetPhysicalDeviceFormatProperties_ = GetInstProc<PFN_vkGetPhysicalDeviceFormatProperties>(instance_, "vkGetPhysicalDeviceFormatProperties");
        pfnGetPhysicalDeviceQueueFamilyProperties_ = GetInstProc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(instance_, "vkGetPhysicalDeviceQueueFamilyProperties");
        pfnEnumerateDeviceExtensionProperties_ = GetInstProc<PFN_vkEnumerateDeviceExtensionProperties>(instance_, "vkEnumerateDeviceExtensionProperties");
        pfnGetPhysicalDeviceFeatures2_ = GetInstProc<PFN_vkGetPhysicalDeviceFeatures2>(instance_, "vkGetPhysicalDeviceFeatures2");
        if (!pfnGetPhysicalDeviceFeatures2_) {
            pfnGetPhysicalDeviceFeatures2_ = GetInstProc<PFN_vkGetPhysicalDeviceFeatures2>(instance_, "vkGetPhysicalDeviceFeatures2KHR");
        }
        pfnCreateDevice_ = GetInstProc<PFN_vkCreateDevice>(instance_, "vkCreateDevice");
        pfnGetDeviceProcAddr_ = GetInstProc<PFN_vkGetDeviceProcAddr>(instance_, "vkGetDeviceProcAddr");
        pfnCreateDebugUtilsMessengerEXT_ = GetInstProc<PFN_vkCreateDebugUtilsMessengerEXT>(instance_, "vkCreateDebugUtilsMessengerEXT");
        pfnDestroyDebugUtilsMessengerEXT_ = GetInstProc<PFN_vkDestroyDebugUtilsMessengerEXT>(instance_, "vkDestroyDebugUtilsMessengerEXT");

        if (!pfnEnumeratePhysicalDevices_ || !pfnGetPhysicalDeviceProperties_ ||
            !pfnGetPhysicalDeviceMemoryProperties_ || !pfnGetPhysicalDeviceQueueFamilyProperties_ ||
            !pfnCreateDevice_ || !pfnGetDeviceProcAddr_) {
            diagnostics_ = "Failed to resolve core Vulkan instance PFNs.";
            return false;
        }

        if (ownsInstance_ && validationActive_ && pfnCreateDebugUtilsMessengerEXT_) {
            VkDebugUtilsMessengerCreateInfoEXT dci{};
            dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            dci.pfnUserCallback = &VulkanRhiDeviceImpl::DebugMessengerTrampoline;
            dci.pUserData = this;
            (void)pfnCreateDebugUtilsMessengerEXT_(instance_, &dci, nullptr, &debugMessenger_);
        }
        return true;
    }

    bool SelectPhysicalDeviceLocked() {
        auto findGraphicsQueueFamily = [&](VkPhysicalDevice pd, std::uint32_t& outFam) -> bool {
            std::uint32_t qc = 0u;
            pfnGetPhysicalDeviceQueueFamilyProperties_(pd, &qc, nullptr);
            if (qc == 0u) return false;
            std::vector<VkQueueFamilyProperties> qps(qc);
            pfnGetPhysicalDeviceQueueFamilyProperties_(pd, &qc, qps.data());
            for (std::uint32_t i = 0u; i < qc; ++i) {
                if ((qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u && qps[i].queueCount > 0u) {
                    outFam = i;
                    return true;
                }
            }
            return false;
        };

        if (config_.physicalDevice != nullptr) {
            physicalDevice_ = static_cast<VkPhysicalDevice>(config_.physicalDevice);
            graphicsQueueFamilyIndex_ = config_.graphicsQueueFamilyIndex;
        } else {
            std::uint32_t pdCount = 0u;
            if (pfnEnumeratePhysicalDevices_(instance_, &pdCount, nullptr) != VK_SUCCESS || pdCount == 0u) {
                diagnostics_ = "No Vulkan physical devices found.";
                return false;
            }
            std::vector<VkPhysicalDevice> pds(pdCount);
            if (pfnEnumeratePhysicalDevices_(instance_, &pdCount, pds.data()) != VK_SUCCESS) {
                diagnostics_ = "vkEnumeratePhysicalDevices failed.";
                return false;
            }

            int bestScore = -1;
            VkPhysicalDevice bestPd = nullptr;
            std::uint32_t bestFam = 0u;
            for (VkPhysicalDevice pd : pds) {
                std::uint32_t fam = 0u;
                if (!findGraphicsQueueFamily(pd, fam)) continue;
                VkPhysicalDeviceProperties props{};
                pfnGetPhysicalDeviceProperties_(pd, &props);
                int score = 10;
                if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                    score = config_.preferDiscreteGpu ? 1000 : 500;
                } else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
                    score = config_.preferDiscreteGpu ? 500 : 1000;
                } else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) {
                    score = 200;
                } else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                    score = 100;
                }
                if (score > bestScore) {
                    bestScore = score;
                    bestPd = pd;
                    bestFam = fam;
                }
            }
            if (!bestPd) {
                diagnostics_ = "No Vulkan physical device with a graphics queue family.";
                return false;
            }
            physicalDevice_ = bestPd;
            graphicsQueueFamilyIndex_ = bestFam;
        }

        pfnGetPhysicalDeviceProperties_(physicalDevice_, &physProps_);
        pfnGetPhysicalDeviceMemoryProperties_(physicalDevice_, &memProps_);

        // Query extensions & dynamic rendering capability
        bool hasDynRendExt = false;
        bool hasDepthStencilResolve = false;
        bool hasCreateRp2 = false;
        if (pfnEnumerateDeviceExtensionProperties_) {
            std::uint32_t ec = 0u;
            if (pfnEnumerateDeviceExtensionProperties_(physicalDevice_, nullptr, &ec, nullptr) == VK_SUCCESS && ec > 0u) {
                deviceExtensions_.resize(ec);
                if (pfnEnumerateDeviceExtensionProperties_(physicalDevice_, nullptr, &ec, deviceExtensions_.data()) == VK_SUCCESS) {
                    for (const auto& ep : deviceExtensions_) {
                        if (std::strcmp(ep.extensionName, "VK_KHR_dynamic_rendering") == 0) hasDynRendExt = true;
                        else if (std::strcmp(ep.extensionName, "VK_KHR_depth_stencil_resolve") == 0) hasDepthStencilResolve = true;
                        else if (std::strcmp(ep.extensionName, "VK_KHR_create_renderpass2") == 0) hasCreateRp2 = true;
                    }
                }
            }
        }
        hasDynamicRenderingExt_ = hasDynRendExt;
        hasDepthStencilResolveExt_ = hasDepthStencilResolve;
        hasCreateRenderpass2Ext_ = hasCreateRp2;

        supportsDynamicRendering_ = false;
        if (pfnGetPhysicalDeviceFeatures2_ &&
            (physProps_.apiVersion >= VK_API_VERSION_1_3 || hasDynRendExt)) {
            VkPhysicalDeviceDynamicRenderingFeatures dynFeat{};
            dynFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
            VkPhysicalDeviceFeatures2 feats2{};
            feats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            feats2.pNext = &dynFeat;
            pfnGetPhysicalDeviceFeatures2_(physicalDevice_, &feats2);
            supportsDynamicRendering_ = (dynFeat.dynamicRendering == VK_TRUE);
        }
        return true;
    }

    bool CreateOrAdoptDeviceLocked() {
        if (config_.renderingPath == VulkanRenderingPath::ForceDynamicRendering) {
            if (config_.externalRenderPass != 0u || !supportsDynamicRendering_) {
                diagnostics_ = "ForceDynamicRendering requested but VK_KHR_dynamic_rendering is unsupported or externalRenderPass is set.";
                return false;
            }
            useDynamicRendering_ = true;
        } else if (config_.renderingPath == VulkanRenderingPath::ForceLegacyRenderPass) {
            useDynamicRendering_ = false;
        } else {
            useDynamicRendering_ = supportsDynamicRendering_ && (config_.externalRenderPass == 0u);
        }

        if (config_.device != nullptr) {
            device_ = static_cast<VkDevice>(config_.device);
            queue_ = static_cast<VkQueue>(config_.graphicsQueue);
            ownsDevice_ = false;
            if (!queue_) {
                auto pfnGetQueue = GetDevProc<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
                if (pfnGetQueue) {
                    pfnGetQueue(device_, graphicsQueueFamilyIndex_, 0u, &queue_);
                }
            }
            return queue_ != nullptr;
        }

        std::vector<const char*> devExts;
        auto addDevExt = [&](const char* e) {
            if (!e || e[0] == '\0') return;
            for (const char* cur : devExts) {
                if (std::strcmp(cur, e) == 0) return;
            }
            devExts.push_back(e);
        };
        for (const char* e : config_.extraDeviceExtensions) {
            addDevExt(e);
        }
        if (useDynamicRendering_ && physProps_.apiVersion < VK_API_VERSION_1_3) {
            if (hasDynamicRenderingExt_) addDevExt("VK_KHR_dynamic_rendering");
            if (hasDepthStencilResolveExt_) addDevExt("VK_KHR_depth_stencil_resolve");
            if (hasCreateRenderpass2Ext_) addDevExt("VK_KHR_create_renderpass2");
        }

        const float queuePrio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = graphicsQueueFamilyIndex_;
        qci.queueCount = 1u;
        qci.pQueuePriorities = &queuePrio;

        VkPhysicalDeviceDynamicRenderingFeatures dynEnable{};
        dynEnable.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
        dynEnable.dynamicRendering = VK_TRUE;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = useDynamicRendering_ ? &dynEnable : nullptr;
        dci.queueCreateInfoCount = 1u;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<std::uint32_t>(devExts.size());
        dci.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();

        if (pfnCreateDevice_(physicalDevice_, &dci, nullptr, &device_) != VK_SUCCESS || !device_) {
            diagnostics_ = "vkCreateDevice failed.";
            return false;
        }
        ownsDevice_ = true;

        auto pfnGetQueue = GetDevProc<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
        if (!pfnGetQueue) {
            diagnostics_ = "vkGetDeviceQueue missing.";
            return false;
        }
        pfnGetQueue(device_, graphicsQueueFamilyIndex_, 0u, &queue_);
        return queue_ != nullptr;
    }

    bool ResolveDeviceFunctionsLocked() {
        pfnDestroyDevice_ = GetDevProc<PFN_vkDestroyDevice>("vkDestroyDevice");
        pfnDeviceWaitIdle_ = GetDevProc<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
        pfnQueueSubmit_ = GetDevProc<PFN_vkQueueSubmit>("vkQueueSubmit");
        pfnQueueWaitIdle_ = GetDevProc<PFN_vkQueueWaitIdle>("vkQueueWaitIdle");
        pfnAllocateMemory_ = GetDevProc<PFN_vkAllocateMemory>("vkAllocateMemory");
        pfnFreeMemory_ = GetDevProc<PFN_vkFreeMemory>("vkFreeMemory");
        pfnMapMemory_ = GetDevProc<PFN_vkMapMemory>("vkMapMemory");
        pfnUnmapMemory_ = GetDevProc<PFN_vkUnmapMemory>("vkUnmapMemory");
        pfnCreateBuffer_ = GetDevProc<PFN_vkCreateBuffer>("vkCreateBuffer");
        pfnDestroyBuffer_ = GetDevProc<PFN_vkDestroyBuffer>("vkDestroyBuffer");
        pfnGetBufferMemoryRequirements_ = GetDevProc<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements");
        pfnBindBufferMemory_ = GetDevProc<PFN_vkBindBufferMemory>("vkBindBufferMemory");
        pfnCreateImage_ = GetDevProc<PFN_vkCreateImage>("vkCreateImage");
        pfnDestroyImage_ = GetDevProc<PFN_vkDestroyImage>("vkDestroyImage");
        pfnGetImageMemoryRequirements_ = GetDevProc<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements");
        pfnBindImageMemory_ = GetDevProc<PFN_vkBindImageMemory>("vkBindImageMemory");
        pfnCreateImageView_ = GetDevProc<PFN_vkCreateImageView>("vkCreateImageView");
        pfnDestroyImageView_ = GetDevProc<PFN_vkDestroyImageView>("vkDestroyImageView");
        pfnCreateSampler_ = GetDevProc<PFN_vkCreateSampler>("vkCreateSampler");
        pfnDestroySampler_ = GetDevProc<PFN_vkDestroySampler>("vkDestroySampler");
        pfnCreateShaderModule_ = GetDevProc<PFN_vkCreateShaderModule>("vkCreateShaderModule");
        pfnDestroyShaderModule_ = GetDevProc<PFN_vkDestroyShaderModule>("vkDestroyShaderModule");
        pfnCreateDescriptorSetLayout_ = GetDevProc<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout");
        pfnDestroyDescriptorSetLayout_ = GetDevProc<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout");
        pfnCreateDescriptorPool_ = GetDevProc<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool");
        pfnDestroyDescriptorPool_ = GetDevProc<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool");
        pfnResetDescriptorPool_ = GetDevProc<PFN_vkResetDescriptorPool>("vkResetDescriptorPool");
        pfnAllocateDescriptorSets_ = GetDevProc<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets");
        pfnUpdateDescriptorSets_ = GetDevProc<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets");
        pfnCreatePipelineLayout_ = GetDevProc<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout");
        pfnDestroyPipelineLayout_ = GetDevProc<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout");
        pfnCreateRenderPass_ = GetDevProc<PFN_vkCreateRenderPass>("vkCreateRenderPass");
        pfnDestroyRenderPass_ = GetDevProc<PFN_vkDestroyRenderPass>("vkDestroyRenderPass");
        pfnCreateFramebuffer_ = GetDevProc<PFN_vkCreateFramebuffer>("vkCreateFramebuffer");
        pfnDestroyFramebuffer_ = GetDevProc<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer");
        pfnCreateGraphicsPipelines_ = GetDevProc<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines");
        pfnDestroyPipeline_ = GetDevProc<PFN_vkDestroyPipeline>("vkDestroyPipeline");
        pfnCreateCommandPool_ = GetDevProc<PFN_vkCreateCommandPool>("vkCreateCommandPool");
        pfnDestroyCommandPool_ = GetDevProc<PFN_vkDestroyCommandPool>("vkDestroyCommandPool");
        pfnAllocateCommandBuffers_ = GetDevProc<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers");
        pfnBeginCommandBuffer_ = GetDevProc<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
        pfnEndCommandBuffer_ = GetDevProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer");
        pfnResetCommandBuffer_ = GetDevProc<PFN_vkResetCommandBuffer>("vkResetCommandBuffer");
        pfnCreateFence_ = GetDevProc<PFN_vkCreateFence>("vkCreateFence");
        pfnDestroyFence_ = GetDevProc<PFN_vkDestroyFence>("vkDestroyFence");
        pfnResetFences_ = GetDevProc<PFN_vkResetFences>("vkResetFences");
        pfnWaitForFences_ = GetDevProc<PFN_vkWaitForFences>("vkWaitForFences");
        pfnCmdBindPipeline_ = GetDevProc<PFN_vkCmdBindPipeline>("vkCmdBindPipeline");
        pfnCmdSetViewport_ = GetDevProc<PFN_vkCmdSetViewport>("vkCmdSetViewport");
        pfnCmdSetScissor_ = GetDevProc<PFN_vkCmdSetScissor>("vkCmdSetScissor");
        pfnCmdBindDescriptorSets_ = GetDevProc<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets");
        pfnCmdBindIndexBuffer_ = GetDevProc<PFN_vkCmdBindIndexBuffer>("vkCmdBindIndexBuffer");
        pfnCmdBindVertexBuffers_ = GetDevProc<PFN_vkCmdBindVertexBuffers>("vkCmdBindVertexBuffers");
        pfnCmdDraw_ = GetDevProc<PFN_vkCmdDraw>("vkCmdDraw");
        pfnCmdDrawIndexed_ = GetDevProc<PFN_vkCmdDrawIndexed>("vkCmdDrawIndexed");
        pfnCmdCopyBuffer_ = GetDevProc<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
        pfnCmdCopyBufferToImage_ = GetDevProc<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage");
        pfnCmdCopyImageToBuffer_ = GetDevProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer");
        pfnCmdCopyImage_ = GetDevProc<PFN_vkCmdCopyImage>("vkCmdCopyImage");
        pfnCmdPipelineBarrier_ = GetDevProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
        pfnCmdBeginRenderPass_ = GetDevProc<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass");
        pfnCmdEndRenderPass_ = GetDevProc<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass");

        pfnCmdBeginRendering_ = GetDevProc<PFN_vkCmdBeginRendering>("vkCmdBeginRendering");
        if (!pfnCmdBeginRendering_) {
            pfnCmdBeginRendering_ = GetDevProc<PFN_vkCmdBeginRendering>("vkCmdBeginRenderingKHR");
        }
        pfnCmdEndRendering_ = GetDevProc<PFN_vkCmdEndRendering>("vkCmdEndRendering");
        if (!pfnCmdEndRendering_) {
            pfnCmdEndRendering_ = GetDevProc<PFN_vkCmdEndRendering>("vkCmdEndRenderingKHR");
        }

        if (useDynamicRendering_ && (!pfnCmdBeginRendering_ || !pfnCmdEndRendering_)) {
            if (config_.renderingPath == VulkanRenderingPath::ForceDynamicRendering) {
                diagnostics_ = "vkCmdBeginRendering/vkCmdEndRendering unresolved for ForceDynamicRendering.";
                return false;
            }
            useDynamicRendering_ = false;
        }

        const bool ok = pfnQueueSubmit_ && pfnAllocateMemory_ && pfnFreeMemory_ && pfnMapMemory_ && pfnUnmapMemory_ &&
                        pfnCreateBuffer_ && pfnDestroyBuffer_ && pfnGetBufferMemoryRequirements_ && pfnBindBufferMemory_ &&
                        pfnCreateImage_ && pfnDestroyImage_ && pfnGetImageMemoryRequirements_ && pfnBindImageMemory_ &&
                        pfnCreateImageView_ && pfnDestroyImageView_ && pfnCreateSampler_ && pfnDestroySampler_ &&
                        pfnCreateShaderModule_ && pfnDestroyShaderModule_ && pfnCreateDescriptorSetLayout_ &&
                        pfnDestroyDescriptorSetLayout_ && pfnCreateDescriptorPool_ && pfnDestroyDescriptorPool_ &&
                        pfnResetDescriptorPool_ && pfnAllocateDescriptorSets_ && pfnUpdateDescriptorSets_ &&
                        pfnCreatePipelineLayout_ && pfnDestroyPipelineLayout_ && pfnCreateRenderPass_ &&
                        pfnDestroyRenderPass_ && pfnCreateFramebuffer_ && pfnDestroyFramebuffer_ &&
                        pfnCreateGraphicsPipelines_ && pfnDestroyPipeline_ && pfnCreateCommandPool_ &&
                        pfnDestroyCommandPool_ && pfnAllocateCommandBuffers_ && pfnBeginCommandBuffer_ &&
                        pfnEndCommandBuffer_ && pfnResetCommandBuffer_ && pfnCreateFence_ && pfnDestroyFence_ &&
                        pfnResetFences_ && pfnWaitForFences_ && pfnCmdBindPipeline_ && pfnCmdSetViewport_ &&
                        pfnCmdSetScissor_ && pfnCmdBindDescriptorSets_ && pfnCmdBindIndexBuffer_ &&
                        pfnCmdBindVertexBuffers_ && pfnCmdDrawIndexed_ && pfnCmdCopyBuffer_ &&
                        pfnCmdCopyBufferToImage_ && pfnCmdCopyImageToBuffer_ && pfnCmdCopyImage_ &&
                        pfnCmdPipelineBarrier_ && pfnCmdBeginRenderPass_ && pfnCmdEndRenderPass_;
        if (!ok) {
            diagnostics_ = "Failed to resolve required Vulkan device PFNs.";
            return false;
        }
        return true;
    }

    bool CreateCommandInfrastructureLocked() {
        VkCommandPoolCreateInfo upci{};
        upci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        upci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        upci.queueFamilyIndex = graphicsQueueFamilyIndex_;
        if (pfnCreateCommandPool_(device_, &upci, nullptr, &utilityCmdPool_) != VK_SUCCESS) {
            diagnostics_ = "Failed to create Vulkan utility command pool.";
            return false;
        }
        VkCommandBufferAllocateInfo ucbai{};
        ucbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ucbai.commandPool = utilityCmdPool_;
        ucbai.level = 0u;
        ucbai.commandBufferCount = 1u;
        if (pfnAllocateCommandBuffers_(device_, &ucbai, &utilityCmdBuf_) != VK_SUCCESS || !utilityCmdBuf_) {
            diagnostics_ = "Failed to allocate Vulkan utility command buffer.";
            return false;
        }
        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (pfnCreateFence_(device_, &fci, nullptr, &utilityFence_) != VK_SUCCESS) {
            diagnostics_ = "Failed to create Vulkan utility fence.";
            return false;
        }

        const std::uint32_t setsPerPool = std::max<std::uint32_t>(64u, config_.ringDescriptorSetsPerSlot);
        for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            FrameSlotData& slot = slots_[i];
            if (ownsDevice_) {
                if (pfnCreateCommandPool_(device_, &upci, nullptr, &slot.cmdPool) != VK_SUCCESS) {
                    return false;
                }
                VkCommandBufferAllocateInfo cbai{};
                cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                cbai.commandPool = slot.cmdPool;
                cbai.level = 0u;
                cbai.commandBufferCount = 1u;
                if (pfnAllocateCommandBuffers_(device_, &cbai, &slot.cmdBuf) != VK_SUCCESS || !slot.cmdBuf) {
                    return false;
                }
                VkFenceCreateInfo sfci{};
                sfci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                sfci.flags = 0u;
                if (pfnCreateFence_(device_, &sfci, nullptr, &slot.fence) != VK_SUCCESS) {
                    return false;
                }
            }

            VkDescriptorPool dp = VK_NULL_HANDLE;
            if (!CreateDescriptorPoolLocked(setsPerPool, dp)) {
                return false;
            }
            slot.descPools.push_back(dp);
        }
        return true;
    }

    bool CreateDescriptorPoolLocked(std::uint32_t maxSets, VkDescriptorPool& outPool) {
        outPool = VK_NULL_HANDLE;
        const VkDescriptorPoolSize poolSizes[3]{
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, maxSets * 2u},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, maxSets * 2u},
            {VK_DESCRIPTOR_TYPE_SAMPLER, maxSets * 2u},
        };
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = maxSets;
        dpci.poolSizeCount = 3u;
        dpci.pPoolSizes = poolSizes;
        return pfnCreateDescriptorPool_(device_, &dpci, nullptr, &outPool) == VK_SUCCESS && outPool != VK_NULL_HANDLE;
    }

    bool CreatePipelineResourcesLocked() {
        const VkDescriptorSetLayoutBinding bindings[6]{
            {0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {4u, VK_DESCRIPTOR_TYPE_SAMPLER, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {5u, VK_DESCRIPTOR_TYPE_SAMPLER, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = 6u;
        dslci.pBindings = bindings;
        if (pfnCreateDescriptorSetLayout_(device_, &dslci, nullptr, &descriptorSetLayout_) != VK_SUCCESS) {
            diagnostics_ = "vkCreateDescriptorSetLayout failed.";
            return false;
        }

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1u;
        plci.pSetLayouts = &descriptorSetLayout_;
        if (pfnCreatePipelineLayout_(device_, &plci, nullptr, &pipelineLayout_) != VK_SUCCESS) {
            diagnostics_ = "vkCreatePipelineLayout failed.";
            return false;
        }

        defaultSampler_ = GetOrCreateSamplerLocked(SamplerDesc{});
        if (defaultSampler_ == VK_NULL_HANDLE) {
            diagnostics_ = "Failed to create default Vulkan sampler.";
            return false;
        }

        // Static 256-byte zeroed b1 buffer
        if (!CreateBufferAndMemoryLocked(
                kVulkanUboSliceSize,
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                zeroB1Buffer_,
                zeroB1Memory_)) {
            return false;
        }
        void* zPtr = nullptr;
        if (pfnMapMemory_(device_, zeroB1Memory_, 0u, kVulkanUboSliceSize, 0u, &zPtr) == VK_SUCCESS && zPtr) {
            std::memset(zPtr, 0, kVulkanUboSliceSize);
            pfnUnmapMemory_(device_, zeroB1Memory_);
        }

        // Static 4-byte {1.0f} default clipW buffer (host-visible coherent avoids needing a transfer barrier)
        if (!CreateBufferAndMemoryLocked(
                sizeof(float),
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                defaultClipWBuffer_,
                defaultClipWMemory_)) {
            return false;
        }
        void* cwPtr = nullptr;
        if (pfnMapMemory_(device_, defaultClipWMemory_, 0u, sizeof(float), 0u, &cwPtr) == VK_SUCCESS && cwPtr) {
            const float one = 1.0f;
            std::memcpy(cwPtr, &one, sizeof(one));
            pfnUnmapMemory_(device_, defaultClipWMemory_);
        }

        const std::size_t initQuads = std::max<std::size_t>(1024u, config_.initialQuadCapacity);
        if (!EnsureQuadIndexCapacityLocked(initQuads)) {
            diagnostics_ = "Failed to create Vulkan quad index buffer.";
            return false;
        }
        return true;
    }

    bool CreateUploadRingLocked() {
        const std::size_t slotBytes = std::max<std::size_t>(64u * 1024u, config_.ringUploadBytesPerSlot);
        for (std::uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            UploadPage page{};
            if (!CreateUploadPageLocked(slotBytes, page)) {
                diagnostics_ = "Failed to create Vulkan upload ring page.";
                return false;
            }
            slots_[i].pages.push_back(page);
        }
        return true;
    }

    [[nodiscard]] std::uint32_t FindMemoryTypeIndexLocked(
        std::uint32_t typeBits,
        VkFlags requiredProps) const noexcept {
        for (std::uint32_t i = 0u; i < memProps_.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0u &&
                (memProps_.memoryTypes[i].propertyFlags & requiredProps) == requiredProps) {
                return i;
            }
        }
        return ~0u;
    }

    bool CreateBufferAndMemoryLocked(
        VkDeviceSize size,
        VkFlags usage,
        VkFlags memFlags,
        VkBuffer& outBuffer,
        VkDeviceMemory& outMemory) const {
        outBuffer = VK_NULL_HANDLE;
        outMemory = VK_NULL_HANDLE;

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = std::max<VkDeviceSize>(16u, size);
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (pfnCreateBuffer_(device_, &bci, nullptr, &outBuffer) != VK_SUCCESS || outBuffer == VK_NULL_HANDLE) {
            return false;
        }
        VkMemoryRequirements mr{};
        pfnGetBufferMemoryRequirements_(device_, outBuffer, &mr);
        std::uint32_t memIdx = FindMemoryTypeIndexLocked(mr.memoryTypeBits, memFlags);
        if (memIdx == ~0u && (memFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0u) {
            memIdx = FindMemoryTypeIndexLocked(mr.memoryTypeBits, 0u);
        }
        if (memIdx == ~0u) {
            pfnDestroyBuffer_(device_, outBuffer, nullptr);
            outBuffer = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = memIdx;
        if (pfnAllocateMemory_(device_, &mai, nullptr, &outMemory) != VK_SUCCESS || outMemory == VK_NULL_HANDLE) {
            pfnDestroyBuffer_(device_, outBuffer, nullptr);
            outBuffer = VK_NULL_HANDLE;
            return false;
        }
        if (pfnBindBufferMemory_(device_, outBuffer, outMemory, 0u) != VK_SUCCESS) {
            pfnDestroyBuffer_(device_, outBuffer, nullptr);
            pfnFreeMemory_(device_, outMemory, nullptr);
            outBuffer = VK_NULL_HANDLE;
            outMemory = VK_NULL_HANDLE;
            return false;
        }
        return true;
    }

    bool CreateImageAndMemoryLocked(
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t mipLevels,
        VkFormat format,
        VkFlags flags,
        VkFlags usage,
        VkImage& outImage,
        VkDeviceMemory& outMemory) const {
        outImage = VK_NULL_HANDLE;
        outMemory = VK_NULL_HANDLE;

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.flags = flags;
        ici.imageType = 1u;
        ici.format = format;
        ici.extent = {width, height, 1u};
        ici.mipLevels = std::max<std::uint32_t>(1u, mipLevels);
        ici.arrayLayers = 1u;
        ici.samples = 1u;
        ici.tiling = 0u;
        ici.usage = usage;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (pfnCreateImage_(device_, &ici, nullptr, &outImage) != VK_SUCCESS || outImage == VK_NULL_HANDLE) {
            return false;
        }
        VkMemoryRequirements mr{};
        pfnGetImageMemoryRequirements_(device_, outImage, &mr);
        std::uint32_t memIdx = FindMemoryTypeIndexLocked(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memIdx == ~0u) {
            memIdx = FindMemoryTypeIndexLocked(mr.memoryTypeBits, 0u);
        }
        if (memIdx == ~0u) {
            pfnDestroyImage_(device_, outImage, nullptr);
            outImage = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = memIdx;
        if (pfnAllocateMemory_(device_, &mai, nullptr, &outMemory) != VK_SUCCESS || outMemory == VK_NULL_HANDLE) {
            pfnDestroyImage_(device_, outImage, nullptr);
            outImage = VK_NULL_HANDLE;
            return false;
        }
        if (pfnBindImageMemory_(device_, outImage, outMemory, 0u) != VK_SUCCESS) {
            pfnDestroyImage_(device_, outImage, nullptr);
            pfnFreeMemory_(device_, outMemory, nullptr);
            outImage = VK_NULL_HANDLE;
            outMemory = VK_NULL_HANDLE;
            return false;
        }
        return true;
    }

    [[nodiscard]] VkImageView CreateImageViewLocked(
        VkImage image,
        VkFormat format,
        std::uint32_t mipLevels,
        bool isR8) const {
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = image;
        ivci.viewType = 1u;
        ivci.format = format;
        if (isR8) {
            ivci.components = {VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R};
        }
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.baseMipLevel = 0u;
        ivci.subresourceRange.levelCount = std::max<std::uint32_t>(1u, mipLevels);
        ivci.subresourceRange.baseArrayLayer = 0u;
        ivci.subresourceRange.layerCount = 1u;
        VkImageView view = VK_NULL_HANDLE;
        if (pfnCreateImageView_(device_, &ivci, nullptr, &view) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return view;
    }

    bool CreateStagingBufferLocked(
        std::size_t bytes,
        VkBuffer& outBuf,
        VkDeviceMemory& outMem,
        std::uint8_t*& outCpuPtr) const {
        outCpuPtr = nullptr;
        if (!CreateBufferAndMemoryLocked(
                bytes,
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                outBuf,
                outMem)) {
            return false;
        }
        void* mapped = nullptr;
        if (pfnMapMemory_(device_, outMem, 0u, std::max<std::size_t>(16u, bytes), 0u, &mapped) != VK_SUCCESS || !mapped) {
            pfnDestroyBuffer_(device_, outBuf, nullptr);
            pfnFreeMemory_(device_, outMem, nullptr);
            outBuf = VK_NULL_HANDLE;
            outMem = VK_NULL_HANDLE;
            return false;
        }
        outCpuPtr = static_cast<std::uint8_t*>(mapped);
        return true;
    }

    bool CreateUploadPageLocked(std::size_t capacityBytes, UploadPage& outPage) const {
        outPage = UploadPage{};
        if (!CreateBufferAndMemoryLocked(
                capacityBytes,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                outPage.buffer,
                outPage.memory)) {
            return false;
        }
        void* mapped = nullptr;
        if (pfnMapMemory_(device_, outPage.memory, 0u, capacityBytes, 0u, &mapped) != VK_SUCCESS || !mapped) {
            DestroyUploadPageLocked(outPage);
            return false;
        }
        outPage.cpuPtr = static_cast<std::uint8_t*>(mapped);
        outPage.capacityBytes = capacityBytes;
        outPage.usedBytes = 0u;
        return true;
    }

    void DestroyUploadPageLocked(UploadPage& page) const noexcept {
        if (page.memory != VK_NULL_HANDLE && page.cpuPtr != nullptr) {
            pfnUnmapMemory_(device_, page.memory);
            page.cpuPtr = nullptr;
        }
        if (page.buffer != VK_NULL_HANDLE) {
            pfnDestroyBuffer_(device_, page.buffer, nullptr);
            page.buffer = VK_NULL_HANDLE;
        }
        if (page.memory != VK_NULL_HANDLE) {
            pfnFreeMemory_(device_, page.memory, nullptr);
            page.memory = VK_NULL_HANDLE;
        }
        page.capacityBytes = 0u;
        page.usedBytes = 0u;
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

    bool AllocateUniformSliceLocked(
        FrameSlotData& slot,
        const void* srcData,
        std::size_t srcBytes,
        VkBuffer& outBuf,
        VkDeviceSize& outOffset) {
        const std::size_t minAlign = static_cast<std::size_t>(
            std::max<VkDeviceSize>(256u, physProps_.limits.minUniformBufferOffsetAlignment));
        const std::size_t allocBytes = std::max<std::size_t>(kVulkanUboSliceSize, srcBytes);
        std::size_t pageIdx = 0u;
        std::size_t pageOffset = 0u;
        if (!AllocateSlotRingMemoryLocked(slot, allocBytes, minAlign, pageIdx, pageOffset)) {
            return false;
        }
        std::uint8_t* dst = slot.pages[pageIdx].cpuPtr + pageOffset;
        std::memset(dst, 0, allocBytes);
        std::memcpy(dst, srcData, srcBytes);
        outBuf = slot.pages[pageIdx].buffer;
        outOffset = static_cast<VkDeviceSize>(pageOffset);
        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t requiredQuads) {
        if (quadIb_ != VK_NULL_HANDLE && requiredQuads <= quadIbCapacity_) {
            return true;
        }
        const std::size_t targetQuads = std::max<std::size_t>(
            requiredQuads,
            std::max<std::size_t>(1024u, quadIbCapacity_ * 2u));
        const std::size_t bytes = targetQuads * 6u * sizeof(std::uint32_t);

        VkBuffer newIb = VK_NULL_HANDLE;
        VkDeviceMemory newMem = VK_NULL_HANDLE;
        if (!CreateBufferAndMemoryLocked(
                bytes,
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                newIb,
                newMem)) {
            return false;
        }

        VkBuffer stageBuf = VK_NULL_HANDLE;
        VkDeviceMemory stageMem = VK_NULL_HANDLE;
        std::uint8_t* stageCpu = nullptr;
        if (!CreateStagingBufferLocked(bytes, stageBuf, stageMem, stageCpu)) {
            pfnDestroyBuffer_(device_, newIb, nullptr);
            pfnFreeMemory_(device_, newMem, nullptr);
            return false;
        }
        auto* idxOut = reinterpret_cast<std::uint32_t*>(stageCpu);
        for (std::size_t q = 0u; q < targetQuads; ++q) {
            const std::uint32_t base = static_cast<std::uint32_t>(q * 4u);
            idxOut[q * 6u + 0u] = base + 0u;
            idxOut[q * 6u + 1u] = base + 1u;
            idxOut[q * 6u + 2u] = base + 2u;
            idxOut[q * 6u + 3u] = base + 0u;
            idxOut[q * 6u + 4u] = base + 2u;
            idxOut[q * 6u + 5u] = base + 3u;
        }
        pfnUnmapMemory_(device_, stageMem);

        if (quadIb_ != VK_NULL_HANDLE) {
            for (auto it = pendingBufferUploads_.begin(); it != pendingBufferUploads_.end();) {
                if (it->dstBuffer == quadIb_) {
                    QueuePendingBufferReleaseLocked(it->stagingBuffer, it->stagingMemory);
                    it = pendingBufferUploads_.erase(it);
                } else {
                    ++it;
                }
            }
            QueuePendingBufferReleaseLocked(quadIb_, quadIbMemory_);
            quadIb_ = VK_NULL_HANDLE;
            quadIbMemory_ = VK_NULL_HANDLE;
        }
        quadIb_ = newIb;
        quadIbMemory_ = newMem;
        quadIbCapacity_ = targetQuads;

        PendingBufferUpload op{quadIb_, stageBuf, stageMem, bytes};
        pendingBufferUploads_.push_back(op);
        FlushPendingUploadsOutOfBandLocked();
        return true;
    }

    void ExecuteBufferUploadLocked(VkCommandBuffer cb, const PendingBufferUpload& op) {
        VkBufferCopy copy{0u, 0u, op.bytes};
        pfnCmdCopyBuffer_(cb, op.stagingBuffer, op.dstBuffer, 1u, &copy);
        QueuePendingBufferReleaseLocked(op.stagingBuffer, op.stagingMemory);
    }

    void ExecuteTextureInitUploadLocked(VkCommandBuffer cb, const PendingTextureInitUpload& op) {
        TextureSlot* slot = FindTextureMutableLocked(op.textureHandle);
        if (!slot || slot->image == VK_NULL_HANDLE) {
            QueuePendingBufferReleaseLocked(op.stagingBuffer, op.stagingMemory);
            return;
        }
        const VkImageLayout prevLayout = (cb == utilityCmdBuf_) ? slot->committedLayout : slot->currentLayout;
        if (prevLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            TransitionImageLayoutLocked(cb, op.image, prevLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, op.mipLevels);
            slot->currentLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        }

        std::vector<VkBufferImageCopy> copies(op.mipLevels);
        std::uint32_t mw = op.width;
        std::uint32_t mh = op.height;
        for (std::uint32_t m = 0u; m < op.mipLevels; ++m) {
            VkBufferImageCopy& c = copies[m];
            c.bufferOffset = op.mipOffsets[m];
            c.bufferRowLength = 0u;
            c.bufferImageHeight = 0u;
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c.imageSubresource.mipLevel = m;
            c.imageSubresource.baseArrayLayer = 0u;
            c.imageSubresource.layerCount = 1u;
            c.imageOffset = {0, 0, 0};
            c.imageExtent = {mw, mh, 1u};
            mw = std::max<std::uint32_t>(1u, mw / 2u);
            mh = std::max<std::uint32_t>(1u, mh / 2u);
        }
        pfnCmdCopyBufferToImage_(cb, op.stagingBuffer, op.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, op.mipLevels, copies.data());
        TransitionImageLayoutLocked(cb, op.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, op.mipLevels);
        slot->currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (cb == utilityCmdBuf_) {
            slot->committedLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        QueuePendingBufferReleaseLocked(op.stagingBuffer, op.stagingMemory);
    }

    void ExecuteTextureRegionCopyLocked(VkCommandBuffer cb, const PendingTextureRegionCopy& op) {
        TextureSlot* slot = FindTextureMutableLocked(op.textureHandle);
        if (!slot || slot->image == VK_NULL_HANDLE) {
            QueuePendingBufferReleaseLocked(op.stagingBuffer, op.stagingMemory);
            return;
        }
        const VkImageLayout prevLayout = (cb == utilityCmdBuf_) ? slot->committedLayout : slot->currentLayout;
        if (prevLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            TransitionImageLayoutLocked(cb, op.image, prevLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, slot->desc.mipLevels);
        }

        VkBufferImageCopy c{};
        c.bufferOffset = 0u;
        c.bufferRowLength = 0u;
        c.bufferImageHeight = 0u;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.mipLevel = 0u;
        c.imageSubresource.baseArrayLayer = 0u;
        c.imageSubresource.layerCount = 1u;
        c.imageOffset = {static_cast<std::int32_t>(op.dstX), static_cast<std::int32_t>(op.dstY), 0};
        c.imageExtent = {op.width, op.height, 1u};
        pfnCmdCopyBufferToImage_(cb, op.stagingBuffer, op.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &c);

        TransitionImageLayoutLocked(cb, op.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, slot->desc.mipLevels);
        slot->currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (cb == utilityCmdBuf_) {
            slot->committedLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        QueuePendingBufferReleaseLocked(op.stagingBuffer, op.stagingMemory);
    }

    void FlushPendingUploadsLocked(VkCommandBuffer cb) {
        if (!cb) return;
        for (const auto& op : pendingBufferUploads_) {
            ExecuteBufferUploadLocked(cb, op);
        }
        pendingBufferUploads_.clear();

        for (const auto& op : pendingTextureInits_) {
            ExecuteTextureInitUploadLocked(cb, op);
        }
        pendingTextureInits_.clear();

        for (const auto& op : pendingTextureCopies_) {
            ExecuteTextureRegionCopyLocked(cb, op);
        }
        pendingTextureCopies_.clear();
    }

    void FlushPendingUploadsOutOfBandLocked() {
        if (pendingBufferUploads_.empty() && pendingTextureInits_.empty() && pendingTextureCopies_.empty()) {
            return;
        }
        if (!utilityCmdBuf_ || !utilityFence_ || !queue_) {
            return;
        }
        (void)pfnResetFences_(device_, 1u, &utilityFence_);
        (void)pfnResetCommandBuffer_(utilityCmdBuf_, 0u);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (pfnBeginCommandBuffer_(utilityCmdBuf_, &bi) != VK_SUCCESS) {
            return;
        }
        FlushPendingUploadsLocked(utilityCmdBuf_);
        if (pfnEndCommandBuffer_(utilityCmdBuf_) == VK_SUCCESS) {
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1u;
            si.pCommandBuffers = &utilityCmdBuf_;
            if (pfnQueueSubmit_(queue_, 1u, &si, utilityFence_) == VK_SUCCESS) {
                (void)pfnWaitForFences_(device_, 1u, &utilityFence_, VK_TRUE, ~0ULL);
            }
        }
    }

    void TransitionImageLayoutLocked(
        VkCommandBuffer cb,
        VkImage image,
        VkImageLayout oldLayout,
        VkImageLayout newLayout,
        std::uint32_t mipLevels) const {
        if (!cb || image == VK_NULL_HANDLE || oldLayout == newLayout) {
            return;
        }
        VkFlags srcStage = 0u, srcAccess = 0u;
        VkFlags dstStage = 0u, dstAccess = 0u;
        StageFlagsAndAccessForLayout(oldLayout, srcStage, srcAccess);
        StageFlagsAndAccessForLayout(newLayout, dstStage, dstAccess);

        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel = 0u;
        barrier.subresourceRange.levelCount = std::max<std::uint32_t>(1u, mipLevels);
        barrier.subresourceRange.baseArrayLayer = 0u;
        barrier.subresourceRange.layerCount = 1u;
        pfnCmdPipelineBarrier_(cb, srcStage, dstStage, 0u, 0u, nullptr, 0u, nullptr, 1u, &barrier);
    }

    void EnsureTextureReadOnlyLocked(VkCommandBuffer cb, TextureSlot& t) {
        if (t.image != VK_NULL_HANDLE && t.currentLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            TransitionImageLayoutLocked(cb, t.image, t.currentLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, t.desc.mipLevels);
            t.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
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
        }

        // Check compressed format support against probed caps
        if (IsCompressedTextureFormat(effFmt)) {
            if ((effFmt == TextureFormat::BC1_UNORM || effFmt == TextureFormat::BC1_SRGB ||
                 effFmt == TextureFormat::BC2_UNORM || effFmt == TextureFormat::BC2_SRGB ||
                 effFmt == TextureFormat::BC3_UNORM || effFmt == TextureFormat::BC3_SRGB) && !caps_.supportsBc1To3) {
                return false;
            }
            if ((effFmt == TextureFormat::BC4_UNORM || effFmt == TextureFormat::BC5_UNORM) && !caps_.supportsBc4To5) {
                return false;
            }
            if ((effFmt == TextureFormat::BC6H_UF16 || effFmt == TextureFormat::BC7_UNORM ||
                 effFmt == TextureFormat::BC7_SRGB) && !caps_.supportsBc6To7) {
                return false;
            }
            if ((effFmt == TextureFormat::ASTC_4x4_UNORM || effFmt == TextureFormat::ASTC_4x4_SRGB ||
                 effFmt == TextureFormat::ASTC_6x6_UNORM || effFmt == TextureFormat::ASTC_6x6_SRGB ||
                 effFmt == TextureFormat::ASTC_8x8_UNORM || effFmt == TextureFormat::ASTC_8x8_SRGB) && !caps_.supportsAstc) {
                return false;
            }
        }

        const VkFormat unormFmt = ToVkViewFormat(effFmt, false);
        const VkFormat srgbFmt = ToVkViewFormat(effFmt, true);
        if (unormFmt == VK_FORMAT_UNDEFINED) {
            return false;
        }

        const std::uint32_t mipLevels = std::max<std::uint32_t>(1u, desc.mipLevels);
        const bool mutableSrgb = SupportsMutableSrgbPair(effFmt) && (srgbFmt != unormFmt);
        const VkFlags imgFlags = mutableSrgb ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0u;
        const VkFlags imgUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (!CreateImageAndMemoryLocked(desc.width, desc.height, mipLevels, unormFmt, imgFlags, imgUsage, image, memory)) {
            return false;
        }

        const bool isR8 = (effFmt == TextureFormat::R8_UNORM);
        const VkImageView viewUnorm = CreateImageViewLocked(image, unormFmt, mipLevels, isR8);
        if (viewUnorm == VK_NULL_HANDLE) {
            pfnDestroyImage_(device_, image, nullptr);
            pfnFreeMemory_(device_, memory, nullptr);
            return false;
        }
        VkImageView viewSrgb = VK_NULL_HANDLE;
        if (mutableSrgb) {
            viewSrgb = CreateImageViewLocked(image, srgbFmt, mipLevels, false);
        }

        const std::uint32_t slotIdx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[slotIdx0];
        slot.alive = true;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.ownsImage = true;
        slot.ownsView = true;
        slot.image = image;
        slot.memory = memory;
        slot.viewUnorm = viewUnorm;
        slot.viewSrgb = viewSrgb;
        slot.vkFormat = unormFmt;
        slot.currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        slot.committedLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        slot.desc = desc;
        slot.desc.mipLevels = mipLevels;
        slot.desc.format = effFmt;
        slot.desc.isSrgb = (!isR8) && IsSrgbTextureFormat(effFmt);
        outHandle = TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};

        if (initialData != nullptr) {
            const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(effFmt);
            const std::uint32_t blockExt = TextureFormatBlockExtent(effFmt);
            if (unitBytes == 0u || blockExt == 0u) {
                DestroyTextureLocked(outHandle);
                outHandle = TextureHandle::Invalid();
                return false;
            }
            const std::size_t offAlign = static_cast<std::size_t>(
                std::max<VkDeviceSize>(16u, physProps_.limits.optimalBufferCopyOffsetAlignment));
            std::size_t totalUploadBytes = 0u;
            std::vector<VkDeviceSize> mipOffsets(mipLevels);
            std::vector<std::size_t> mipSliceBytes(mipLevels);
            std::uint32_t mw = desc.width;
            std::uint32_t mh = desc.height;
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                totalUploadBytes = (totalUploadBytes + offAlign - 1u) & ~(offAlign - 1u);
                mipOffsets[m] = static_cast<VkDeviceSize>(totalUploadBytes);
                const std::uint32_t mbx = 1u + (mw - 1u) / blockExt;
                const std::uint32_t mby = 1u + (mh - 1u) / blockExt;
                const std::size_t sliceBytes = static_cast<std::size_t>(mbx) * mby * unitBytes;
                mipSliceBytes[m] = sliceBytes;
                totalUploadBytes += sliceBytes;
                mw = std::max<std::uint32_t>(1u, mw / 2u);
                mh = std::max<std::uint32_t>(1u, mh / 2u);
            }

            VkBuffer stagingBuf = VK_NULL_HANDLE;
            VkDeviceMemory stagingMem = VK_NULL_HANDLE;
            std::uint8_t* stagingCpu = nullptr;
            if (!CreateStagingBufferLocked(totalUploadBytes, stagingBuf, stagingMem, stagingCpu)) {
                DestroyTextureLocked(outHandle);
                outHandle = TextureHandle::Invalid();
                return false;
            }
            const auto* srcPtr = static_cast<const std::uint8_t*>(initialData);
            for (std::uint32_t m = 0u; m < mipLevels; ++m) {
                std::memcpy(stagingCpu + mipOffsets[m], srcPtr, mipSliceBytes[m]);
                srcPtr += mipSliceBytes[m];
            }
            pfnUnmapMemory_(device_, stagingMem);

            PendingTextureInitUpload op{};
            op.image = image;
            op.textureHandle = outHandle;
            op.stagingBuffer = stagingBuf;
            op.stagingMemory = stagingMem;
            op.width = desc.width;
            op.height = desc.height;
            op.mipLevels = mipLevels;
            op.mipOffsets = std::move(mipOffsets);

            pendingTextureInits_.push_back(std::move(op));
            FlushPendingUploadsOutOfBandLocked();
        }
        return true;
    }

    TextureHandle WrapExternalImageLocked(
        VkImage image,
        VkImageView imageView,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        VkImageLayout currentLayout,
        bool isSrgb) {
        if (image == VK_NULL_HANDLE && imageView == VK_NULL_HANDLE) {
            return TextureHandle::Invalid();
        }
        if (width == 0u || height == 0u) {
            return TextureHandle::Invalid();
        }
        VkFormat vkFmt = ToVkFormat(fmt);
        if (vkFmt == VK_FORMAT_UNDEFINED) {
            vkFmt = isSrgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        }
        VkImageView finalView = imageView;
        bool ownsView = false;
        if (finalView == VK_NULL_HANDLE && image != VK_NULL_HANDLE) {
            finalView = CreateImageViewLocked(image, vkFmt, 1u, fmt == TextureFormat::R8_UNORM);
            if (finalView == VK_NULL_HANDLE) {
                return TextureHandle::Invalid();
            }
            ownsView = true;
        }

        const std::uint32_t slotIdx0 = AllocateTextureSlotLocked();
        TextureSlot& slot = textures_[slotIdx0];
        slot.alive = true;
        slot.isExternal = true;
        slot.isRenderTarget = false;
        slot.ownsImage = false;
        slot.ownsView = ownsView;
        slot.image = image;
        slot.memory = VK_NULL_HANDLE;
        slot.viewUnorm = finalView;
        slot.viewSrgb = isSrgb ? finalView : VK_NULL_HANDLE;
        slot.vkFormat = vkFmt;
        slot.currentLayout = currentLayout;
        slot.committedLayout = currentLayout;
        slot.desc = TextureDesc{};
        slot.desc.width = width;
        slot.desc.height = height;
        slot.desc.mipLevels = 1u;
        slot.desc.format = (fmt != TextureFormat::Unknown) ? fmt : FromVkFormat(vkFmt);
        slot.desc.isSrgb = isSrgb || IsSrgbTextureFormat(slot.desc.format);
        return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void DestroyTextureLocked(TextureHandle tex) noexcept {
        const std::uint32_t idx0 = ExtractSlotIndex0(tex.id);
        if (idx0 >= textures_.size()) return;
        TextureSlot& slot = textures_[idx0];
        if (!slot.alive || slot.generation != ExtractGeneration(tex.id)) return;

        for (auto it = pendingTextureInits_.begin(); it != pendingTextureInits_.end();) {
            if (it->textureHandle == tex) {
                QueuePendingBufferReleaseLocked(it->stagingBuffer, it->stagingMemory);
                it = pendingTextureInits_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = pendingTextureCopies_.begin(); it != pendingTextureCopies_.end();) {
            if (it->textureHandle == tex) {
                QueuePendingBufferReleaseLocked(it->stagingBuffer, it->stagingMemory);
                it = pendingTextureCopies_.erase(it);
            } else {
                ++it;
            }
        }

        PendingRelease pr{};
        if (slot.ownsImage) {
            pr.image = slot.image;
            pr.memory = slot.memory;
        }
        if (slot.ownsView) {
            pr.view1 = slot.viewUnorm;
            pr.view2 = slot.viewSrgb;
        }
        if (pr.image || pr.memory || pr.view1 || pr.view2) {
            pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
            pendingReleases_.push_back(pr);
        }

        slot.image = VK_NULL_HANDLE;
        slot.memory = VK_NULL_HANDLE;
        slot.viewUnorm = VK_NULL_HANDLE;
        slot.viewSrgb = VK_NULL_HANDLE;
        slot.alive = false;
        slot.isExternal = false;
        slot.isRenderTarget = false;
        slot.ownsImage = false;
        slot.ownsView = false;
        slot.generation += 1u;
    }

    [[nodiscard]] VkSampler GetOrCreateSamplerLocked(const SamplerDesc& desc) {
        SamplerKey key{};
        key.minFilter = static_cast<std::uint8_t>(desc.minFilter);
        key.magFilter = static_cast<std::uint8_t>(desc.magFilter);
        key.addressU = static_cast<std::uint8_t>(desc.addressU);
        key.addressV = static_cast<std::uint8_t>(desc.addressV);
        if (auto it = samplerCache_.find(key); it != samplerCache_.end()) {
            return it->second;
        }
        auto toAddr = [](TextureAddressMode m) noexcept -> std::uint32_t {
            switch (m) {
                case TextureAddressMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
                case TextureAddressMode::Mirror: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                case TextureAddressMode::ClampToEdge:
                default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            }
        };
        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = (desc.magFilter == TextureFilter::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sci.minFilter = (desc.minFilter == TextureFilter::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sci.mipmapMode = (desc.minFilter == TextureFilter::Nearest)
            ? VK_SAMPLER_MIPMAP_MODE_NEAREST
            : VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = toAddr(desc.addressU);
        sci.addressModeV = toAddr(desc.addressV);
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxAnisotropy = 1.0f;
        sci.minLod = 0.0f;
        sci.maxLod = 16.0f;
        VkSampler smp = VK_NULL_HANDLE;
        if (pfnCreateSampler_(device_, &sci, nullptr, &smp) != VK_SUCCESS || smp == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }
        samplerCache_[key] = smp;
        return smp;
    }

    [[nodiscard]] VkRenderPass GetOrCreateLegacyRenderPassLocked(
        VkFormat format,
        std::uint32_t sampleCount,
        bool clearOnLoad,
        bool hasStencil = false,
        bool clearStencil = false) {
        RenderPassKey key{format, std::max<std::uint32_t>(1u, sampleCount), clearOnLoad, hasStencil, clearStencil};
        if (auto it = renderPassCache_.find(key); it != renderPassCache_.end()) {
            return it->second;
        }

        VkAttachmentDescription atts[2]{};
        atts[0].format = format;
        atts[0].samples = key.sampleCount;
        atts[0].loadOp = clearOnLoad ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        atts[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        atts[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference colorRef{};
        colorRef.attachment = 0u;
        colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference dsRef{};
        dsRef.attachment = 1u;
        dsRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        std::uint32_t attCount = 1u;
        if (hasStencil && stencilVkFormat_ != VK_FORMAT_UNDEFINED) {
            atts[1].format = stencilVkFormat_;
            atts[1].samples = key.sampleCount;
            atts[1].loadOp = 2u; // DONT_CARE
            atts[1].storeOp = 1u; // DONT_CARE
            atts[1].stencilLoadOp = clearStencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            attCount = 2u;
        }

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = 0u;
        subpass.colorAttachmentCount = 1u;
        subpass.pColorAttachments = &colorRef;
        subpass.pDepthStencilAttachment = (attCount == 2u) ? &dsRef : nullptr;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0u;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           (attCount == 2u ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT) : 0u);
        dep.dstStageMask = dep.srcStageMask;
        dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            (attCount == 2u ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0u);
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            (attCount == 2u ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) : 0u);

        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = attCount;
        rpci.pAttachments = atts;
        rpci.subpassCount = 1u;
        rpci.pSubpasses = &subpass;
        rpci.dependencyCount = 1u;
        rpci.pDependencies = &dep;

        VkRenderPass rp = VK_NULL_HANDLE;
        if (pfnCreateRenderPass_(device_, &rpci, nullptr, &rp) != VK_SUCCESS || rp == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }
        renderPassCache_[key] = rp;
        return rp;
    }

    [[nodiscard]] VkFramebuffer GetOrCreateFramebufferLocked(
        RenderTargetSlot& rtSlot,
        VkRenderPass rp,
        VkImageView view,
        VkImageView dsView,
        std::uint32_t width,
        std::uint32_t height) {
        if (auto it = rtSlot.framebuffers.find(rp); it != rtSlot.framebuffers.end()) {
            return it->second;
        }
        const VkImageView views[2]{view, dsView};
        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = rp;
        fbci.attachmentCount = (dsView != VK_NULL_HANDLE) ? 2u : 1u;
        fbci.pAttachments = views;
        fbci.width = width;
        fbci.height = height;
        fbci.layers = 1u;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (pfnCreateFramebuffer_(device_, &fbci, nullptr, &fb) != VK_SUCCESS || fb == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }
        rtSlot.framebuffers[rp] = fb;
        return fb;
    }

    void BeginPassOnEntryLocked(
        VkCommandBuffer cb,
        RenderTargetSlot& rtSlot,
        const ActivePassEntry& entry,
        bool clearColor,
        const Color& color,
        bool clearStencil = false) {
        const bool hasStencil = (entry.dsView != VK_NULL_HANDLE && stencilVkFormat_ != VK_FORMAT_UNDEFINED);
        if (useDynamicRendering_) {
            VkRenderingAttachmentInfo colorAtt{};
            colorAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            colorAtt.imageView = entry.view;
            colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorAtt.loadOp = clearColor ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            colorAtt.clearValue.color.float32[0] = color.r;
            colorAtt.clearValue.color.float32[1] = color.g;
            colorAtt.clearValue.color.float32[2] = color.b;
            colorAtt.clearValue.color.float32[3] = color.a;

            VkRenderingAttachmentInfo stencilAtt{};
            if (hasStencil) {
                stencilAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                stencilAtt.imageView = entry.dsView;
                stencilAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                stencilAtt.loadOp = clearStencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
                stencilAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                stencilAtt.clearValue.depthStencil = {1.0f, 0u};
            }

            VkRenderingInfo ri{};
            ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
            ri.renderArea = {{0, 0}, {entry.width, entry.height}};
            ri.layerCount = 1u;
            ri.colorAttachmentCount = 1u;
            ri.pColorAttachments = &colorAtt;
            if (hasStencil) {
                ri.pStencilAttachment = &stencilAtt;
                if (stencilVkFormat_ != VK_FORMAT_S8_UINT) {
                    ri.pDepthAttachment = &stencilAtt;
                }
            }
            pfnCmdBeginRendering_(cb, &ri);
        } else {
            const VkRenderPass rp = GetOrCreateLegacyRenderPassLocked(
                entry.format, entry.sampleCount, clearColor, hasStencil, clearStencil);
            if (rp == VK_NULL_HANDLE) return;
            const VkFramebuffer fb = GetOrCreateFramebufferLocked(
                rtSlot, rp, entry.view, hasStencil ? entry.dsView : VK_NULL_HANDLE, entry.width, entry.height);
            if (fb == VK_NULL_HANDLE) return;

            VkClearValue clearVals[2]{};
            clearVals[0].color.float32[0] = color.r;
            clearVals[0].color.float32[1] = color.g;
            clearVals[0].color.float32[2] = color.b;
            clearVals[0].color.float32[3] = color.a;
            clearVals[1].depthStencil = {1.0f, 0u};

            VkRenderPassBeginInfo rpbi{};
            rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rpbi.renderPass = rp;
            rpbi.framebuffer = fb;
            rpbi.renderArea = {{0, 0}, {entry.width, entry.height}};
            rpbi.clearValueCount = hasStencil ? 2u : (clearColor ? 1u : 0u);
            rpbi.pClearValues = (rpbi.clearValueCount > 0u) ? clearVals : nullptr;
            pfnCmdBeginRenderPass_(cb, &rpbi, 0u);
        }
        const VkViewport vp{0.0f, 0.0f, static_cast<float>(entry.width), static_cast<float>(entry.height), 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {entry.width, entry.height}};
        pfnCmdSetViewport_(cb, 0u, 1u, &vp);
        pfnCmdSetScissor_(cb, 0u, 1u, &sc);
    }

    void SuspendActivePassLocked(VkCommandBuffer cb) {
        if (activePassStack_.empty() || !cb) {
            return;
        }
        if (useDynamicRendering_) {
            pfnCmdEndRendering_(cb);
        } else {
            pfnCmdEndRenderPass_(cb);
        }
    }

    void ResumeActivePassLocked(VkCommandBuffer cb) {
        if (activePassStack_.empty() || !cb) {
            return;
        }
        const ActivePassEntry& top = activePassStack_.back();
        RenderTargetSlot* rtSlot = FindRenderTargetMutableLocked(top.rt);
        if (!rtSlot) {
            return;
        }
        VkImage img = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        ResolveRenderTargetHandlesLocked(*rtSlot, img, view, layout);
        if (img != VK_NULL_HANDLE && layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            TransitionImageLayoutLocked(cb, img, layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1u);
            SetRenderTargetLayoutInternalLocked(*rtSlot, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        BeginPassOnEntryLocked(cb, *rtSlot, top, false, Color{0, 0, 0, 0});
    }

    [[nodiscard]] VkShaderModule CreateShaderModuleLocked(const void* code, std::size_t sizeBytes) const {
        if (!IsValidSpirvBlob(code, sizeBytes)) {
            return VK_NULL_HANDLE;
        }
        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = sizeBytes;
        smci.pCode = static_cast<const std::uint32_t*>(code);
        VkShaderModule mod = VK_NULL_HANDLE;
        if (pfnCreateShaderModule_(device_, &smci, nullptr, &mod) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return mod;
    }

    bool EnsureBuiltinShaderModulesLocked(BuiltinShaderId id, VkShaderModule& outVs, VkShaderModule& outPs) {
        const std::size_t idx = static_cast<std::size_t>(id);
        if (idx >= builtinVsModules_.size()) return false;
        if (builtinVsModules_[idx] == VK_NULL_HANDLE) {
            const ShaderBlobView vs = GetBuiltinShaderBlob(id, ShaderTargetFormat::Spirv, ShaderStage::Vertex);
            builtinVsModules_[idx] = CreateShaderModuleLocked(vs.data, vs.size);
        }
        if (builtinPsModules_[idx] == VK_NULL_HANDLE) {
            const ShaderBlobView ps = GetBuiltinShaderBlob(id, ShaderTargetFormat::Spirv, ShaderStage::Pixel);
            builtinPsModules_[idx] = CreateShaderModuleLocked(ps.data, ps.size);
        }
        outVs = builtinVsModules_[idx];
        outPs = builtinPsModules_[idx];
        return outVs != VK_NULL_HANDLE && outPs != VK_NULL_HANDLE;
    }

    [[nodiscard]] VkPipeline GetOrCreatePsoLocked(const PsoKey& key) {
        if (auto it = psoCache_.find(key); it != psoCache_.end()) {
            return it->second;
        }

        VkShaderModule vsMod = VK_NULL_HANDLE;
        VkShaderModule psMod = VK_NULL_HANDLE;
        if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::UberUi)) {
            if (!EnsureBuiltinShaderModulesLocked(BuiltinShaderId::UberUi, vsMod, psMod)) return VK_NULL_HANDLE;
        } else if (key.pipeline == static_cast<std::uint8_t>(RenderPipelineKind::EffectPostProcess)) {
            if (!EnsureBuiltinShaderModulesLocked(BuiltinShaderId::EffectPostProcess, vsMod, psMod)) return VK_NULL_HANDLE;
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(CustomShaderHandle{key.customShaderId});
            if (!cs) return VK_NULL_HANDLE;
            if (cs->nativePipeline != VK_NULL_HANDLE) return cs->nativePipeline;
            vsMod = cs->vsModule;
            psMod = cs->psModule;
        }
        if (vsMod == VK_NULL_HANDLE || psMod == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }

        const VkPipelineShaderStageCreateInfo stages[2]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0u, VK_SHADER_STAGE_VERTEX_BIT, vsMod, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0u, VK_SHADER_STAGE_FRAGMENT_BIT, psMod, "main", nullptr},
        };

        const VkVertexInputBindingDescription bindings[2]{
            {0u, static_cast<std::uint32_t>(kVertexStrideBytes), 0u},
            {1u, static_cast<std::uint32_t>(kClipWStrideBytes), key.hasPerspective3D ? 0u : 1u},
        };
        const VkVertexInputAttributeDescription attrs[5]{
            {0u, 0u, VK_FORMAT_R32G32_SFLOAT, 0u},
            {1u, 0u, VK_FORMAT_R32G32_SFLOAT, 8u},
            {2u, 0u, VK_FORMAT_R32_UINT, 16u},
            {3u, 0u, VK_FORMAT_R32_UINT, 20u},
            {4u, 1u, VK_FORMAT_R32_SFLOAT, 0u},
        };
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi.vertexBindingDescriptionCount = 2u;
        vi.pVertexBindingDescriptions = bindings;
        vi.vertexAttributeDescriptionCount = 5u;
        vi.pVertexAttributeDescriptions = attrs;

        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = 3u; // TRIANGLE_LIST

        VkPipelineViewportStateCreateInfo vpState{};
        vpState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vpState.viewportCount = 1u;
        vpState.scissorCount = 1u;

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = 0u;
        rs.cullMode = 0u;
        rs.frontFace = 1u;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = std::max<std::uint32_t>(1u, key.sampleCount);

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        const auto stMode = static_cast<StencilBatchMode>(key.stencilMode);
        const std::uint32_t clipMask = static_cast<std::uint32_t>(key.stencilClipMask & 0xE0u);
        bool disableColorWrite = false;
        if (stMode != StencilBatchMode::None) {
            constexpr std::uint32_t kWindMask = 0x1Fu;
            ds.stencilTestEnable = VK_TRUE;
            ds.front.failOp = VK_STENCIL_OP_KEEP;
            ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
            ds.front.passOp = VK_STENCIL_OP_KEEP;
            ds.front.compareOp = VK_COMPARE_OP_ALWAYS;
            ds.front.reference = clipMask;
            ds.back = ds.front;
            switch (stMode) {
                case StencilBatchMode::FillNonZero:
                    disableColorWrite = true;
                    ds.front.compareMask = clipMask;
                    ds.front.writeMask = kWindMask;
                    ds.front.compareOp = (clipMask != 0u) ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_ALWAYS;
                    ds.front.passOp = VK_STENCIL_OP_INCREMENT_AND_WRAP;
                    ds.back = ds.front;
                    ds.back.passOp = VK_STENCIL_OP_DECREMENT_AND_WRAP;
                    break;
                case StencilBatchMode::FillEvenOdd:
                    disableColorWrite = true;
                    ds.front.compareMask = clipMask;
                    ds.front.writeMask = 0x01u;
                    ds.front.compareOp = (clipMask != 0u) ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_ALWAYS;
                    ds.front.passOp = VK_STENCIL_OP_INVERT;
                    ds.back = ds.front;
                    break;
                case StencilBatchMode::CoverAndZeroWinding:
                    ds.front.compareMask = kWindMask;
                    ds.front.writeMask = kWindMask;
                    ds.front.reference = 0u;
                    ds.front.compareOp = VK_COMPARE_OP_NOT_EQUAL;
                    ds.front.passOp = VK_STENCIL_OP_ZERO;
                    ds.back = ds.front;
                    break;
                case StencilBatchMode::PromoteWindingToClip:
                    disableColorWrite = true;
                    ds.front.compareMask = kWindMask;
                    ds.front.writeMask = clipMask | kWindMask;
                    ds.front.compareOp = VK_COMPARE_OP_NOT_EQUAL;
                    ds.front.passOp = VK_STENCIL_OP_REPLACE;
                    ds.back = ds.front;
                    break;
                case StencilBatchMode::ClearClipBit:
                    disableColorWrite = true;
                    ds.front.compareMask = 0x00u;
                    ds.front.writeMask = clipMask;
                    ds.front.reference = 0u;
                    ds.front.compareOp = VK_COMPARE_OP_ALWAYS;
                    ds.front.failOp = VK_STENCIL_OP_ZERO;
                    ds.front.depthFailOp = VK_STENCIL_OP_ZERO;
                    ds.front.passOp = VK_STENCIL_OP_ZERO;
                    ds.back = ds.front;
                    break;
                case StencilBatchMode::TestClipOnly:
                    ds.front.compareMask = clipMask;
                    ds.front.writeMask = 0x00u;
                    ds.front.compareOp = (clipMask != 0u) ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_ALWAYS;
                    ds.back = ds.front;
                    break;
                case StencilBatchMode::None:
                default:
                    break;
            }
        }

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = disableColorWrite ? 0u : 0xFu;
        if (key.blendMode == static_cast<std::uint8_t>(InternalBlendMode::Opaque)) {
            cba.blendEnable = VK_FALSE;
        } else {
            cba.blendEnable = VK_TRUE;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
            switch (static_cast<InternalBlendMode>(key.blendMode)) {
                case InternalBlendMode::Additive:
                    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    break;
                case InternalBlendMode::Multiply:
                    cba.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
                    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    break;
                case InternalBlendMode::Screen:
                    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
                    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    break;
                case InternalBlendMode::Normal:
                default:
                    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    break;
            }
        }
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1u;
        cb.pAttachments = &cba;

        const std::uint32_t dynStates[2]{0u, 1u}; // VIEWPORT, SCISSOR
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = 2u;
        dyn.pDynamicStates = dynStates;

        VkPipelineRenderingCreateInfo dynRendInfo{};
        dynRendInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        dynRendInfo.colorAttachmentCount = 1u;
        dynRendInfo.pColorAttachmentFormats = &key.vkFormat;
        if (key.hasStencilAttachment && stencilVkFormat_ != VK_FORMAT_UNDEFINED) {
            dynRendInfo.stencilAttachmentFormat = stencilVkFormat_;
            if (stencilVkFormat_ != VK_FORMAT_S8_UINT) {
                dynRendInfo.depthAttachmentFormat = stencilVkFormat_;
            }
        }

        VkRenderPass rp = VK_NULL_HANDLE;
        std::uint32_t subpass = 0u;
        if (key.externalRenderPass != 0u) {
            rp = key.externalRenderPass;
            subpass = config_.externalSubpass;
        } else if (key.useLegacyRenderPass) {
            rp = GetOrCreateLegacyRenderPassLocked(key.vkFormat, key.sampleCount, true, key.hasStencilAttachment, false);
            if (rp == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        }

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.pNext = (!key.useLegacyRenderPass && key.externalRenderPass == 0u) ? &dynRendInfo : nullptr;
        gpci.stageCount = 2u;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vpState;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = pipelineLayout_;
        gpci.renderPass = rp;
        gpci.subpass = subpass;

        VkPipeline created = VK_NULL_HANDLE;
        if (pfnCreateGraphicsPipelines_(device_, VK_NULL_HANDLE, 1u, &gpci, nullptr, &created) != VK_SUCCESS ||
            created == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }
        psoCache_[key] = created;
        return created;
    }

    bool WriteDrawDescriptorSetLocked(
        FrameSlotData& slot,
        VkBuffer b0Buf,
        VkDeviceSize b0Off,
        VkBuffer b1Buf,
        VkDeviceSize b1Off,
        const TextureSlot& t0,
        bool t0PreferSrgb,
        const TextureSlot& t1,
        bool t1PreferSrgb,
        VkDescriptorSet& outSet) {
        outSet = VK_NULL_HANDLE;
        bool allocatedFromExt = false;
        if (config_.externalDescriptors.allocateDescriptorSet != nullptr) {
            std::uint64_t extSet = 0u;
            if (config_.externalDescriptors.allocateDescriptorSet(
                    config_.externalDescriptors.userData,
                    activeSlot_,
                    extSet) && extSet != 0u) {
                outSet = extSet;
                allocatedFromExt = true;
                PendingRelease pr{};
                pr.extDescSet = extSet;
                pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
                pendingReleases_.push_back(pr);
            }
        }
        if (outSet == VK_NULL_HANDLE) {
            while (slot.descPoolCursor < slot.descPools.size()) {
                VkDescriptorSetAllocateInfo dsai{};
                dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dsai.descriptorPool = slot.descPools[slot.descPoolCursor];
                dsai.descriptorSetCount = 1u;
                dsai.pSetLayouts = &descriptorSetLayout_;
                if (pfnAllocateDescriptorSets_(device_, &dsai, &outSet) == VK_SUCCESS && outSet != VK_NULL_HANDLE) {
                    break;
                }
                slot.descPoolCursor += 1u;
            }
            if (outSet == VK_NULL_HANDLE) {
                const std::uint32_t setsPerPool = std::max<std::uint32_t>(64u, config_.ringDescriptorSetsPerSlot);
                VkDescriptorPool extraPool = VK_NULL_HANDLE;
                if (!CreateDescriptorPoolLocked(setsPerPool, extraPool)) {
                    return false;
                }
                slot.descPools.push_back(extraPool);
                slot.descPoolCursor = slot.descPools.size() - 1u;
                ringGrowthCount_ += 1u;

                VkDescriptorSetAllocateInfo dsai{};
                dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dsai.descriptorPool = extraPool;
                dsai.descriptorSetCount = 1u;
                dsai.pSetLayouts = &descriptorSetLayout_;
                if (pfnAllocateDescriptorSets_(device_, &dsai, &outSet) != VK_SUCCESS || outSet == VK_NULL_HANDLE) {
                    return false;
                }
            }
        }
        (void)allocatedFromExt;

        const VkImageView t0View = (t0PreferSrgb && t0.viewSrgb != VK_NULL_HANDLE) ? t0.viewSrgb : t0.viewUnorm;
        const VkImageView t1View = (t1PreferSrgb && t1.viewSrgb != VK_NULL_HANDLE) ? t1.viewSrgb : t1.viewUnorm;
        VkSampler s0 = GetOrCreateSamplerLocked(t0.desc.sampler);
        VkSampler s1 = GetOrCreateSamplerLocked(t1.desc.sampler);
        if (s0 == VK_NULL_HANDLE) s0 = defaultSampler_;
        if (s1 == VK_NULL_HANDLE) s1 = defaultSampler_;

        const VkDescriptorBufferInfo bufInfos[2]{
            {b0Buf, b0Off, kVulkanUboSliceSize},
            {b1Buf, b1Off, kVulkanUboSliceSize},
        };
        const VkDescriptorImageInfo imgInfos[2]{
            {VK_NULL_HANDLE, t0View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, t1View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        const VkDescriptorImageInfo smpInfos[2]{
            {s0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
            {s1, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        };
        VkWriteDescriptorSet writes[6]{};
        for (std::uint32_t i = 0u; i < 6u; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = outSet;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1u;
        }
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufInfos[0];
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo = &bufInfos[1];
        writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[2].pImageInfo = &imgInfos[0];
        writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[3].pImageInfo = &imgInfos[1];
        writes[4].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        writes[4].pImageInfo = &smpInfos[0];
        writes[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        writes[5].pImageInfo = &smpInfos[1];
        pfnUpdateDescriptorSets_(device_, 6u, writes, 0u, nullptr);
        return true;
    }

    bool ResolveVertexSliceLocked(
        const FrameSlotData& slot,
        std::size_t virtualOffset,
        VkBuffer& outBuf,
        VkDeviceSize& outOff) const noexcept {
        for (const auto& s : slot.vertexSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                outBuf = p.buffer;
                outOff = static_cast<VkDeviceSize>(s.pageOffset + (virtualOffset - s.virtualStart));
                return true;
            }
        }
        return false;
    }

    bool ResolveClipWSliceLocked(
        const FrameSlotData& slot,
        std::size_t floatOffset,
        VkBuffer& outBuf,
        VkDeviceSize& outOff) const noexcept {
        const std::size_t virtualOffset = floatOffset * kClipWStrideBytes;
        for (const auto& s : slot.clipWSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                outBuf = p.buffer;
                outOff = static_cast<VkDeviceSize>(s.pageOffset + (virtualOffset - s.virtualStart));
                return true;
            }
        }
        return false;
    }

    bool ResolveDynamicIndexSliceLocked(
        const FrameSlotData& slot,
        std::size_t indexOffset,
        VkBuffer& outBuf,
        VkDeviceSize& outOff) const noexcept {
        const std::size_t virtualOffset = indexOffset * sizeof(std::uint16_t);
        for (const auto& s : slot.dynamicIndexSlices) {
            if (virtualOffset >= s.virtualStart && virtualOffset < s.virtualStart + s.sizeBytes) {
                const UploadPage& p = slot.pages[s.pageIdx];
                outBuf = p.buffer;
                outOff = static_cast<VkDeviceSize>(s.pageOffset + (virtualOffset - s.virtualStart));
                return true;
            }
        }
        return false;
    }

    void PopulateCapsLocked() {
        auto formatSampled = [&](VkFormat fmt) -> bool {
            if (!pfnGetPhysicalDeviceFormatProperties_) return false;
            VkFormatProperties fp{};
            pfnGetPhysicalDeviceFormatProperties_(physicalDevice_, fmt, &fp);
            return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u;
        };
        auto formatColorRt = [&](VkFormat fmt) -> bool {
            if (!pfnGetPhysicalDeviceFormatProperties_) return false;
            VkFormatProperties fp{};
            pfnGetPhysicalDeviceFormatProperties_(physicalDevice_, fmt, &fp);
            return (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) ==
                   (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
        };

        caps_ = DeviceCaps{};
        caps_.ndcYUp = false;
        caps_.ndcZZeroToOne = true;
        caps_.textureOriginTopLeft = true;
        caps_.supportsDynamicRendering = useDynamicRendering_;
        caps_.supportsBindless = false;
        caps_.supportsHdrScRgb = formatColorRt(VK_FORMAT_R16G16B16A16_SFLOAT);
        caps_.supportsHdrPq10 = formatColorRt(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
        caps_.supportsPersistentMap = true;
        caps_.supportsBc1To3 = formatSampled(VK_FORMAT_BC1_RGBA_UNORM_BLOCK) && formatSampled(VK_FORMAT_BC3_UNORM_BLOCK);
        caps_.supportsBc4To5 = formatSampled(VK_FORMAT_BC4_UNORM_BLOCK) && formatSampled(VK_FORMAT_BC5_UNORM_BLOCK);
        caps_.supportsBc6To7 = formatSampled(VK_FORMAT_BC6H_UFLOAT_BLOCK) && formatSampled(VK_FORMAT_BC7_UNORM_BLOCK);
        caps_.supportsAstc = formatSampled(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
        auto formatDepthStencil = [&](VkFormat fmt) -> bool {
            if (!pfnGetPhysicalDeviceFormatProperties_) return false;
            VkFormatProperties fp{};
            pfnGetPhysicalDeviceFormatProperties_(physicalDevice_, fmt, &fp);
            return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u;
        };
        if (formatDepthStencil(VK_FORMAT_D24_UNORM_S8_UINT)) {
            stencilVkFormat_ = VK_FORMAT_D24_UNORM_S8_UINT;
        } else if (formatDepthStencil(VK_FORMAT_D32_SFLOAT_S8_UINT)) {
            stencilVkFormat_ = VK_FORMAT_D32_SFLOAT_S8_UINT;
        } else if (formatDepthStencil(VK_FORMAT_S8_UINT)) {
            stencilVkFormat_ = VK_FORMAT_S8_UINT;
        } else {
            stencilVkFormat_ = VK_FORMAT_UNDEFINED;
        }

        caps_.supportsCustomShaders = true;
        caps_.supportsGpuVectorStencil = (stencilVkFormat_ != VK_FORMAT_UNDEFINED);
        caps_.requiresGrayscaleSdfText = false;
        caps_.maxFramesInFlight = kFrameSlotCount;
        const std::uint32_t hwMaxTex = (physProps_.limits.maxImageDimension2D > 0u)
            ? physProps_.limits.maxImageDimension2D
            : 16384u;
        caps_.maxTextureSize = std::clamp(std::min(config_.maxTextureSize, hwMaxTex), 1024u, 32768u);
    }

    void RestoreHostStateIfNeededLocked(VkCommandBuffer cb, bool returnedToRoot) {
        if (!saveAndRestoreState_ || !returnedToRoot) {
            return;
        }
        stateRestoreCount_ += 1u;
        if (config_.hostStateCallbacks.restoreHostState != nullptr) {
            config_.hostStateCallbacks.restoreHostState(config_.hostStateCallbacks.userData, cb);
        }
    }

    void QueuePendingBufferReleaseLocked(VkBuffer buf, VkDeviceMemory mem) {
        if (buf == VK_NULL_HANDLE && mem == VK_NULL_HANDLE) return;
        PendingRelease pr{};
        pr.buffer = buf;
        pr.memory = mem;
        pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
        pendingReleases_.push_back(pr);
    }

    void QueuePendingHandleReleaseLocked(
        VkImageView view,
        VkPipeline pipe,
        VkFramebuffer fb,
        VkShaderModule mod) {
        PendingRelease pr{};
        pr.view1 = view;
        pr.pipeline = pipe;
        pr.framebuffer = fb;
        pr.shaderModule = mod;
        pr.retireFrame = currentFrameNumber_ + kFrameSlotCount;
        pendingReleases_.push_back(pr);
    }

    void ProcessPendingReleasesLocked(bool force) noexcept {
        for (auto it = pendingReleases_.begin(); it != pendingReleases_.end();) {
            if (!force && currentFrameNumber_ < it->retireFrame) {
                ++it;
                continue;
            }
            if (it->framebuffer != VK_NULL_HANDLE && pfnDestroyFramebuffer_) {
                pfnDestroyFramebuffer_(device_, it->framebuffer, nullptr);
            }
            if (it->pipeline != VK_NULL_HANDLE && pfnDestroyPipeline_) {
                pfnDestroyPipeline_(device_, it->pipeline, nullptr);
            }
            if (it->shaderModule != VK_NULL_HANDLE && pfnDestroyShaderModule_) {
                pfnDestroyShaderModule_(device_, it->shaderModule, nullptr);
            }
            if (it->view1 != VK_NULL_HANDLE && pfnDestroyImageView_) {
                pfnDestroyImageView_(device_, it->view1, nullptr);
            }
            if (it->view2 != VK_NULL_HANDLE && pfnDestroyImageView_) {
                pfnDestroyImageView_(device_, it->view2, nullptr);
            }
            if (it->image != VK_NULL_HANDLE && pfnDestroyImage_) {
                pfnDestroyImage_(device_, it->image, nullptr);
            }
            if (it->buffer != VK_NULL_HANDLE && pfnDestroyBuffer_) {
                pfnDestroyBuffer_(device_, it->buffer, nullptr);
            }
            if (it->memory != VK_NULL_HANDLE && pfnFreeMemory_) {
                pfnFreeMemory_(device_, it->memory, nullptr);
            }
            if (it->extDescSet != 0u && config_.externalDescriptors.freeDescriptorSet != nullptr) {
                config_.externalDescriptors.freeDescriptorSet(config_.externalDescriptors.userData, it->extDescSet);
            }
            it = pendingReleases_.erase(it);
        }
    }

    void WaitForGpuIdleLocked() const noexcept {
        if (device_ && pfnDeviceWaitIdle_) {
            (void)pfnDeviceWaitIdle_(device_);
        } else if (queue_ && pfnQueueWaitIdle_) {
            (void)pfnQueueWaitIdle_(queue_);
        }
    }

    void ShutdownLocked() noexcept {
        if (device_) {
            WaitForGpuIdleLocked();
        }
        activePassStack_.clear();
        for (auto& op : pendingBufferUploads_) {
            if (op.stagingBuffer != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, op.stagingBuffer, nullptr);
            if (op.stagingMemory != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, op.stagingMemory, nullptr);
        }
        pendingBufferUploads_.clear();
        for (auto& op : pendingTextureInits_) {
            if (op.stagingBuffer != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, op.stagingBuffer, nullptr);
            if (op.stagingMemory != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, op.stagingMemory, nullptr);
        }
        pendingTextureInits_.clear();
        for (auto& op : pendingTextureCopies_) {
            if (op.stagingBuffer != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, op.stagingBuffer, nullptr);
            if (op.stagingMemory != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, op.stagingMemory, nullptr);
        }
        pendingTextureCopies_.clear();

        if (device_) {
            for (RenderTargetSlot& rt : renderTargets_) {
                if (rt.alive) {
                    for (auto& fbKv : rt.framebuffers) {
                        if (fbKv.second != VK_NULL_HANDLE && pfnDestroyFramebuffer_) {
                            pfnDestroyFramebuffer_(device_, fbKv.second, nullptr);
                        }
                    }
                    rt.framebuffers.clear();
                    if (rt.extView != VK_NULL_HANDLE && pfnDestroyImageView_) {
                        pfnDestroyImageView_(device_, rt.extView, nullptr);
                    }
                    rt.extView = VK_NULL_HANDLE;
                    rt.alive = false;
                }
            }
            renderTargets_.clear();

            for (TextureSlot& t : textures_) {
                if (t.alive) {
                    if (t.ownsView) {
                        if (t.viewUnorm != VK_NULL_HANDLE && pfnDestroyImageView_) pfnDestroyImageView_(device_, t.viewUnorm, nullptr);
                        if (t.viewSrgb != VK_NULL_HANDLE && pfnDestroyImageView_) pfnDestroyImageView_(device_, t.viewSrgb, nullptr);
                    }
                    if (t.ownsImage) {
                        if (t.image != VK_NULL_HANDLE && pfnDestroyImage_) pfnDestroyImage_(device_, t.image, nullptr);
                        if (t.memory != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, t.memory, nullptr);
                    }
                    t.alive = false;
                }
            }
            textures_.clear();
            fallbackWhiteTex_ = TextureHandle::Invalid();

            for (CustomShaderSlot& cs : customShaders_) {
                if (cs.alive) {
                    if (cs.vsModule != VK_NULL_HANDLE && pfnDestroyShaderModule_) pfnDestroyShaderModule_(device_, cs.vsModule, nullptr);
                    if (cs.psModule != VK_NULL_HANDLE && pfnDestroyShaderModule_) pfnDestroyShaderModule_(device_, cs.psModule, nullptr);
                    cs.alive = false;
                }
            }
            customShaders_.clear();

            ProcessPendingReleasesLocked(true);

            for (auto& kv : psoCache_) {
                if (kv.second != VK_NULL_HANDLE && pfnDestroyPipeline_) {
                    pfnDestroyPipeline_(device_, kv.second, nullptr);
                }
            }
            psoCache_.clear();

            for (VkShaderModule& m : builtinVsModules_) {
                if (m != VK_NULL_HANDLE && pfnDestroyShaderModule_) pfnDestroyShaderModule_(device_, m, nullptr);
                m = VK_NULL_HANDLE;
            }
            for (VkShaderModule& m : builtinPsModules_) {
                if (m != VK_NULL_HANDLE && pfnDestroyShaderModule_) pfnDestroyShaderModule_(device_, m, nullptr);
                m = VK_NULL_HANDLE;
            }
            for (auto& kv : renderPassCache_) {
                if (kv.second != VK_NULL_HANDLE && pfnDestroyRenderPass_) pfnDestroyRenderPass_(device_, kv.second, nullptr);
            }
            renderPassCache_.clear();

            for (auto& kv : samplerCache_) {
                if (kv.second != VK_NULL_HANDLE && pfnDestroySampler_) pfnDestroySampler_(device_, kv.second, nullptr);
            }
            samplerCache_.clear();
            defaultSampler_ = VK_NULL_HANDLE;

            if (quadIb_ != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, quadIb_, nullptr);
            if (quadIbMemory_ != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, quadIbMemory_, nullptr);
            quadIb_ = VK_NULL_HANDLE;
            quadIbMemory_ = VK_NULL_HANDLE;
            quadIbCapacity_ = 0u;

            if (defaultClipWBuffer_ != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, defaultClipWBuffer_, nullptr);
            if (defaultClipWMemory_ != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, defaultClipWMemory_, nullptr);
            defaultClipWBuffer_ = VK_NULL_HANDLE;
            defaultClipWMemory_ = VK_NULL_HANDLE;

            if (zeroB1Buffer_ != VK_NULL_HANDLE && pfnDestroyBuffer_) pfnDestroyBuffer_(device_, zeroB1Buffer_, nullptr);
            if (zeroB1Memory_ != VK_NULL_HANDLE && pfnFreeMemory_) pfnFreeMemory_(device_, zeroB1Memory_, nullptr);
            zeroB1Buffer_ = VK_NULL_HANDLE;
            zeroB1Memory_ = VK_NULL_HANDLE;

            if (pipelineLayout_ != VK_NULL_HANDLE && pfnDestroyPipelineLayout_) pfnDestroyPipelineLayout_(device_, pipelineLayout_, nullptr);
            if (descriptorSetLayout_ != VK_NULL_HANDLE && pfnDestroyDescriptorSetLayout_) pfnDestroyDescriptorSetLayout_(device_, descriptorSetLayout_, nullptr);
            pipelineLayout_ = VK_NULL_HANDLE;
            descriptorSetLayout_ = VK_NULL_HANDLE;

            for (FrameSlotData& slot : slots_) {
                for (UploadPage& p : slot.pages) {
                    DestroyUploadPageLocked(p);
                }
                slot.pages.clear();
                for (VkDescriptorPool dp : slot.descPools) {
                    if (dp != VK_NULL_HANDLE && pfnDestroyDescriptorPool_) pfnDestroyDescriptorPool_(device_, dp, nullptr);
                }
                slot.descPools.clear();
                if (slot.fence != VK_NULL_HANDLE && pfnDestroyFence_) pfnDestroyFence_(device_, slot.fence, nullptr);
                if (slot.cmdPool != VK_NULL_HANDLE && pfnDestroyCommandPool_) pfnDestroyCommandPool_(device_, slot.cmdPool, nullptr);
                slot = FrameSlotData{};
            }

            if (utilityFence_ != VK_NULL_HANDLE && pfnDestroyFence_) pfnDestroyFence_(device_, utilityFence_, nullptr);
            if (utilityCmdPool_ != VK_NULL_HANDLE && pfnDestroyCommandPool_) pfnDestroyCommandPool_(device_, utilityCmdPool_, nullptr);
            utilityFence_ = VK_NULL_HANDLE;
            utilityCmdPool_ = VK_NULL_HANDLE;
            utilityCmdBuf_ = nullptr;

            if (ownsDevice_ && pfnDestroyDevice_) {
                pfnDestroyDevice_(device_, nullptr);
            }
            device_ = nullptr;
            queue_ = nullptr;
        }

        if (instance_) {
            if (debugMessenger_ != VK_NULL_HANDLE && pfnDestroyDebugUtilsMessengerEXT_) {
                pfnDestroyDebugUtilsMessengerEXT_(instance_, debugMessenger_, nullptr);
                debugMessenger_ = VK_NULL_HANDLE;
            }
            if (ownsInstance_ && pfnDestroyInstance_) {
                pfnDestroyInstance_(instance_, nullptr);
            }
            instance_ = nullptr;
        }

        if (vulkanModule_) {
#if defined(_WIN32)
            FreeLibrary(vulkanModule_);
#else
            dlclose(vulkanModule_);
#endif
            vulkanModule_ = nullptr;
        }

        pfnGetInstanceProcAddr_ = nullptr;
        physicalDevice_ = nullptr;
        ownsInstance_ = false;
        ownsDevice_ = false;
        ownedCmdBufOpen_ = false;
        useDynamicRendering_ = false;
        validationActive_ = false;
        initialized_ = false;
    }

    [[nodiscard]] VkCommandBuffer ResolveCommandBufferLocked(const NativeCommandContext& ctx) const noexcept {
        if (ctx.backend == BackendKind::Vulkan && ctx.commandList != nullptr) {
            return static_cast<VkCommandBuffer>(ctx.commandList);
        }
        return slots_[activeSlot_].cmdBuf;
    }

    void ResolveRenderTargetHandlesLocked(
        const RenderTargetSlot& rt,
        VkImage& outImg,
        VkImageView& outView,
        VkImageLayout& outLayout) const noexcept {
        if (rt.colorTexture.IsValid()) {
            const TextureSlot* t = FindTextureLocked(rt.colorTexture);
            outImg = t ? t->image : VK_NULL_HANDLE;
            outView = t ? t->viewUnorm : VK_NULL_HANDLE;
            outLayout = t ? t->currentLayout : VK_IMAGE_LAYOUT_UNDEFINED;
        } else {
            outImg = rt.extImage;
            outView = rt.extView;
            outLayout = rt.extLayout;
        }
    }

    void SetRenderTargetLayoutInternalLocked(RenderTargetSlot& rt, VkImageLayout layout) noexcept {
        if (rt.colorTexture.IsValid()) {
            if (TextureSlot* t = FindTextureMutableLocked(rt.colorTexture)) {
                t->currentLayout = layout;
            }
        } else {
            rt.extLayout = layout;
        }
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
        if (TextureSlot* s = FindTextureMutableLocked(h)) return s;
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

    VulkanRenderDeviceConfig config_{};
    DeviceCaps caps_{};
    bool initialized_ = false;
    bool ownsInstance_ = false;
    bool ownsDevice_ = false;
    bool ownedCmdBufOpen_ = false;
    bool saveAndRestoreState_ = true;
    bool supportsDynamicRendering_ = false;
    bool useDynamicRendering_ = false;
    bool validationActive_ = false;
    bool hasDynamicRenderingExt_ = false;
    bool hasDepthStencilResolveExt_ = false;
    bool hasCreateRenderpass2Ext_ = false;
    std::string diagnostics_;

#if defined(_WIN32)
    HMODULE vulkanModule_ = nullptr;
#else
    void* vulkanModule_ = nullptr;
#endif
    PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr_ = nullptr;
    std::uint32_t instanceApiVersion_ = VK_API_VERSION_1_0;
    VkInstance instance_ = nullptr;
    VkPhysicalDevice physicalDevice_ = nullptr;
    VkDevice device_ = nullptr;
    VkQueue queue_ = nullptr;
    std::uint32_t graphicsQueueFamilyIndex_ = 0u;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties physProps_{};
    VkPhysicalDeviceMemoryProperties memProps_{};
    std::vector<VkExtensionProperties> deviceExtensions_;

    // Instance PFNs
    PFN_vkDestroyInstance pfnDestroyInstance_ = nullptr;
    PFN_vkEnumeratePhysicalDevices pfnEnumeratePhysicalDevices_ = nullptr;
    PFN_vkGetPhysicalDeviceProperties pfnGetPhysicalDeviceProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties pfnGetPhysicalDeviceMemoryProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties pfnGetPhysicalDeviceFormatProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pfnGetPhysicalDeviceQueueFamilyProperties_ = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties pfnEnumerateDeviceExtensionProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceFeatures2 pfnGetPhysicalDeviceFeatures2_ = nullptr;
    PFN_vkCreateDevice pfnCreateDevice_ = nullptr;
    PFN_vkGetDeviceProcAddr pfnGetDeviceProcAddr_ = nullptr;
    PFN_vkCreateDebugUtilsMessengerEXT pfnCreateDebugUtilsMessengerEXT_ = nullptr;
    PFN_vkDestroyDebugUtilsMessengerEXT pfnDestroyDebugUtilsMessengerEXT_ = nullptr;

    // Device PFNs
    PFN_vkDestroyDevice pfnDestroyDevice_ = nullptr;
    PFN_vkDeviceWaitIdle pfnDeviceWaitIdle_ = nullptr;
    PFN_vkQueueSubmit pfnQueueSubmit_ = nullptr;
    PFN_vkQueueWaitIdle pfnQueueWaitIdle_ = nullptr;
    PFN_vkAllocateMemory pfnAllocateMemory_ = nullptr;
    PFN_vkFreeMemory pfnFreeMemory_ = nullptr;
    PFN_vkMapMemory pfnMapMemory_ = nullptr;
    PFN_vkUnmapMemory pfnUnmapMemory_ = nullptr;
    PFN_vkCreateBuffer pfnCreateBuffer_ = nullptr;
    PFN_vkDestroyBuffer pfnDestroyBuffer_ = nullptr;
    PFN_vkGetBufferMemoryRequirements pfnGetBufferMemoryRequirements_ = nullptr;
    PFN_vkBindBufferMemory pfnBindBufferMemory_ = nullptr;
    PFN_vkCreateImage pfnCreateImage_ = nullptr;
    PFN_vkDestroyImage pfnDestroyImage_ = nullptr;
    PFN_vkGetImageMemoryRequirements pfnGetImageMemoryRequirements_ = nullptr;
    PFN_vkBindImageMemory pfnBindImageMemory_ = nullptr;
    PFN_vkCreateImageView pfnCreateImageView_ = nullptr;
    PFN_vkDestroyImageView pfnDestroyImageView_ = nullptr;
    PFN_vkCreateSampler pfnCreateSampler_ = nullptr;
    PFN_vkDestroySampler pfnDestroySampler_ = nullptr;
    PFN_vkCreateShaderModule pfnCreateShaderModule_ = nullptr;
    PFN_vkDestroyShaderModule pfnDestroyShaderModule_ = nullptr;
    PFN_vkCreateDescriptorSetLayout pfnCreateDescriptorSetLayout_ = nullptr;
    PFN_vkDestroyDescriptorSetLayout pfnDestroyDescriptorSetLayout_ = nullptr;
    PFN_vkCreateDescriptorPool pfnCreateDescriptorPool_ = nullptr;
    PFN_vkDestroyDescriptorPool pfnDestroyDescriptorPool_ = nullptr;
    PFN_vkResetDescriptorPool pfnResetDescriptorPool_ = nullptr;
    PFN_vkAllocateDescriptorSets pfnAllocateDescriptorSets_ = nullptr;
    PFN_vkUpdateDescriptorSets pfnUpdateDescriptorSets_ = nullptr;
    PFN_vkCreatePipelineLayout pfnCreatePipelineLayout_ = nullptr;
    PFN_vkDestroyPipelineLayout pfnDestroyPipelineLayout_ = nullptr;
    PFN_vkCreateRenderPass pfnCreateRenderPass_ = nullptr;
    PFN_vkDestroyRenderPass pfnDestroyRenderPass_ = nullptr;
    PFN_vkCreateFramebuffer pfnCreateFramebuffer_ = nullptr;
    PFN_vkDestroyFramebuffer pfnDestroyFramebuffer_ = nullptr;
    PFN_vkCreateGraphicsPipelines pfnCreateGraphicsPipelines_ = nullptr;
    PFN_vkDestroyPipeline pfnDestroyPipeline_ = nullptr;
    PFN_vkCreateCommandPool pfnCreateCommandPool_ = nullptr;
    PFN_vkDestroyCommandPool pfnDestroyCommandPool_ = nullptr;
    PFN_vkAllocateCommandBuffers pfnAllocateCommandBuffers_ = nullptr;
    PFN_vkBeginCommandBuffer pfnBeginCommandBuffer_ = nullptr;
    PFN_vkEndCommandBuffer pfnEndCommandBuffer_ = nullptr;
    PFN_vkResetCommandBuffer pfnResetCommandBuffer_ = nullptr;
    PFN_vkCreateFence pfnCreateFence_ = nullptr;
    PFN_vkDestroyFence pfnDestroyFence_ = nullptr;
    PFN_vkResetFences pfnResetFences_ = nullptr;
    PFN_vkWaitForFences pfnWaitForFences_ = nullptr;
    PFN_vkCmdBindPipeline pfnCmdBindPipeline_ = nullptr;
    PFN_vkCmdSetViewport pfnCmdSetViewport_ = nullptr;
    PFN_vkCmdSetScissor pfnCmdSetScissor_ = nullptr;
    PFN_vkCmdBindDescriptorSets pfnCmdBindDescriptorSets_ = nullptr;
    PFN_vkCmdBindIndexBuffer pfnCmdBindIndexBuffer_ = nullptr;
    PFN_vkCmdBindVertexBuffers pfnCmdBindVertexBuffers_ = nullptr;
    PFN_vkCmdDraw pfnCmdDraw_ = nullptr;
    PFN_vkCmdDrawIndexed pfnCmdDrawIndexed_ = nullptr;
    PFN_vkCmdCopyBuffer pfnCmdCopyBuffer_ = nullptr;
    PFN_vkCmdCopyBufferToImage pfnCmdCopyBufferToImage_ = nullptr;
    PFN_vkCmdCopyImageToBuffer pfnCmdCopyImageToBuffer_ = nullptr;
    PFN_vkCmdCopyImage pfnCmdCopyImage_ = nullptr;
    PFN_vkCmdPipelineBarrier pfnCmdPipelineBarrier_ = nullptr;
    PFN_vkCmdBeginRenderPass pfnCmdBeginRenderPass_ = nullptr;
    PFN_vkCmdEndRenderPass pfnCmdEndRenderPass_ = nullptr;
    PFN_vkCmdBeginRendering pfnCmdBeginRendering_ = nullptr;
    PFN_vkCmdEndRendering pfnCmdEndRendering_ = nullptr;

    VkCommandPool utilityCmdPool_ = VK_NULL_HANDLE;
    VkCommandBuffer utilityCmdBuf_ = nullptr;
    VkFence utilityFence_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout descriptorSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkSampler defaultSampler_ = VK_NULL_HANDLE;
    VkBuffer zeroB1Buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory zeroB1Memory_ = VK_NULL_HANDLE;
    VkBuffer defaultClipWBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory defaultClipWMemory_ = VK_NULL_HANDLE;
    VkBuffer quadIb_ = VK_NULL_HANDLE;
    VkDeviceMemory quadIbMemory_ = VK_NULL_HANDLE;
    std::size_t quadIbCapacity_ = 0u;
    VkFormat stencilVkFormat_ = VK_FORMAT_UNDEFINED;

    std::array<VkShaderModule, 3> builtinVsModules_{};
    std::array<VkShaderModule, 3> builtinPsModules_{};
    std::unordered_map<PsoKey, VkPipeline, PsoKeyHash> psoCache_;
    std::unordered_map<SamplerKey, VkSampler, SamplerKeyHash> samplerCache_;
    std::unordered_map<RenderPassKey, VkRenderPass, RenderPassKeyHash> renderPassCache_;

    std::array<FrameSlotData, kFrameSlotCount> slots_{};
    std::uint32_t activeSlot_ = 0u;
    std::uint64_t currentFrameNumber_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::size_t drawBatchCount_ = 0u;
    std::size_t stateRestoreCount_ = 0u;
    std::size_t ringGrowthCount_ = 0u;

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    TextureHandle fallbackWhiteTex_{};
    std::vector<ActivePassEntry> activePassStack_;
    std::vector<PendingRelease> pendingReleases_;
    std::vector<PendingBufferUpload> pendingBufferUploads_;
    std::vector<PendingTextureInitUpload> pendingTextureInits_;
    std::vector<PendingTextureRegionCopy> pendingTextureCopies_;

    mutable std::mutex debugMutex_;
    std::vector<VulkanDebugMessage> debugMessages_;
    std::atomic<std::size_t> debugErrorAndWarningCount_{0u};

    mutable std::mutex mutex_;
};

} // namespace rhi::detail

VulkanRenderDevice::VulkanRenderDevice()
    : impl_(std::make_unique<rhi::detail::VulkanRhiDeviceImpl>()) {}

VulkanRenderDevice::~VulkanRenderDevice() = default;

bool VulkanRenderDevice::Initialize(const VulkanRenderDeviceConfig& config) { return impl_->Initialize(config); }
void VulkanRenderDevice::Shutdown() noexcept { impl_->Shutdown(); }
bool VulkanRenderDevice::IsInitialized() const noexcept { return impl_->IsInitialized(); }
std::string_view VulkanRenderDevice::LastDiagnostics() const noexcept { return impl_->LastDiagnostics(); }
const DeviceCaps& VulkanRenderDevice::Caps() const noexcept { return impl_->Caps(); }
void VulkanRenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}
std::uint64_t VulkanRenderDevice::BeginFrameGeneration() const noexcept { return impl_->BeginFrameGeneration(); }
void* VulkanRenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}
void VulkanRenderDevice::UnmapVertices() { impl_->UnmapVertices(); }
float* VulkanRenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}
void VulkanRenderDevice::UnmapClipW() { impl_->UnmapClipW(); }
std::uint16_t* VulkanRenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}
void VulkanRenderDevice::UnmapDynamicIndices() { impl_->UnmapDynamicIndices(); }
void VulkanRenderDevice::EndFrame() { impl_->EndFrameWithSemaphores(0u, 0u, 0u); }
void VulkanRenderDevice::EndFrameWithSemaphores(
    std::uint64_t waitSemaphore,
    std::uint32_t waitDstStageMask,
    std::uint64_t signalSemaphore) {
    impl_->EndFrameWithSemaphores(waitSemaphore, waitDstStageMask, signalSemaphore);
}
TextureHandle VulkanRenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}
void VulkanRenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}
TextureHandle VulkanRenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}
void VulkanRenderDevice::DestroyTexture(TextureHandle tex) noexcept { impl_->DestroyTexture(tex); }
RenderTargetHandle VulkanRenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}
TextureHandle VulkanRenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}
void VulkanRenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept { impl_->DestroyRenderTarget(rt); }
CustomShaderHandle VulkanRenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}
void VulkanRenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}
void VulkanRenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}
void VulkanRenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}
void VulkanRenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}
void VulkanRenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}
void VulkanRenderDevice::SetSaveAndRestoreState(bool enabled) noexcept { impl_->SetSaveAndRestoreState(enabled); }
bool VulkanRenderDevice::SaveAndRestoreState() const noexcept { return impl_->SaveAndRestoreState(); }

TextureHandle VulkanRenderDevice::WrapExternalImage(
    std::uint64_t vkImage,
    std::uint64_t vkImageView,
    std::uint32_t width,
    std::uint32_t height,
    TextureFormat fmt,
    std::uint32_t currentVkImageLayout,
    bool isSrgb) {
    return impl_->WrapExternalImage(vkImage, vkImageView, width, height, fmt, currentVkImageLayout, isSrgb);
}
std::uint64_t VulkanRenderDevice::GetNativeImage(TextureHandle tex) const noexcept {
    return impl_->GetNativeImage(tex);
}
std::uint64_t VulkanRenderDevice::GetNativeImageView(TextureHandle tex, bool srgb) const noexcept {
    return impl_->GetNativeImageView(tex, srgb);
}
std::uint32_t VulkanRenderDevice::GetTextureLayout(TextureHandle tex) const noexcept {
    return impl_->GetTextureLayout(tex);
}
void VulkanRenderDevice::SetTextureLayout(TextureHandle tex, std::uint32_t vkImageLayout) noexcept {
    impl_->SetTextureLayout(tex, vkImageLayout);
}
std::uint64_t VulkanRenderDevice::GetRenderTargetImage(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetImage(rt);
}
std::uint64_t VulkanRenderDevice::GetRenderTargetImageView(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetImageView(rt);
}
std::uint32_t VulkanRenderDevice::GetRenderTargetLayout(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetLayout(rt);
}
void VulkanRenderDevice::SetRenderTargetLayout(RenderTargetHandle rt, std::uint32_t vkImageLayout) noexcept {
    impl_->SetRenderTargetLayout(rt, vkImageLayout);
}
void VulkanRenderDevice::TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt) {
    impl_->TransitionRenderTargetForPresent(ctx, rt);
}
bool VulkanRenderDevice::CopyRenderTarget(
    const NativeCommandContext& ctx,
    RenderTargetHandle srcRt,
    RenderTargetHandle dstRt) {
    return impl_->CopyRenderTarget(ctx, srcRt, dstRt);
}

void* VulkanRenderDevice::ActiveInstance() const noexcept { return impl_->ActiveInstance(); }
void* VulkanRenderDevice::ActivePhysicalDevice() const noexcept { return impl_->ActivePhysicalDevice(); }
void* VulkanRenderDevice::ActiveDevice() const noexcept { return impl_->ActiveDevice(); }
void* VulkanRenderDevice::ActiveGraphicsQueue() const noexcept { return impl_->ActiveGraphicsQueue(); }
std::uint32_t VulkanRenderDevice::GraphicsQueueFamilyIndex() const noexcept { return impl_->GraphicsQueueFamilyIndex(); }
void* VulkanRenderDevice::ActiveCommandBuffer() const noexcept { return impl_->ActiveCommandBuffer(); }
std::uint64_t VulkanRenderDevice::CurrentFrameFence() const noexcept { return impl_->CurrentFrameFence(); }
void* VulkanRenderDevice::GetInstanceProcAddrPtr() const noexcept { return impl_->GetInstanceProcAddrPtr(); }
void VulkanRenderDevice::WaitForGpuIdle() { impl_->WaitForGpuIdle(); }
bool VulkanRenderDevice::IsDynamicRenderingActive() const noexcept { return impl_->IsDynamicRenderingActive(); }
bool VulkanRenderDevice::IsValidationActive() const noexcept { return impl_->IsValidationActive(); }
std::size_t VulkanRenderDevice::DrainDebugMessages(std::vector<VulkanDebugMessage>& outMessages) {
    return impl_->DrainDebugMessages(outMessages);
}
std::size_t VulkanRenderDevice::DebugErrorAndWarningCount() const noexcept {
    return impl_->DebugErrorAndWarningCount();
}
bool VulkanRenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}
std::uint32_t VulkanRenderDevice::ActiveFrameSlot() const noexcept { return impl_->ActiveFrameSlot(); }
std::size_t VulkanRenderDevice::DrawBatchCount() const noexcept { return impl_->DrawBatchCount(); }
std::size_t VulkanRenderDevice::StateRestoreCount() const noexcept { return impl_->StateRestoreCount(); }
std::size_t VulkanRenderDevice::PsoCacheSize() const noexcept { return impl_->PsoCacheSize(); }
std::size_t VulkanRenderDevice::RingGrowthCount() const noexcept { return impl_->RingGrowthCount(); }
std::size_t VulkanRenderDevice::PendingReleaseCount() const noexcept { return impl_->PendingReleaseCount(); }

} // namespace aero
