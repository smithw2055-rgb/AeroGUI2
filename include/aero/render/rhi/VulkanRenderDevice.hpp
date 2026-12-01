#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aero/render/RenderDevice.hpp"

namespace aero {

namespace rhi::detail {
class VulkanRhiDeviceImpl;
} // namespace rhi::detail

enum class VulkanRenderingPath : std::uint8_t {
    Auto = 0,
    ForceDynamicRendering = 1,
    ForceLegacyRenderPass = 2,
};

struct VulkanDebugMessage {
    std::uint32_t severity = 0u;
    std::uint32_t messageType = 0u;
    std::int32_t messageIdNumber = 0;
    std::string messageIdName;
    std::string message;
};

struct VulkanExternalDescriptorCallbacks {
    void* userData = nullptr;
    bool (*allocateDescriptorSet)(
        void* userData,
        std::uint32_t frameSlot,
        std::uint64_t& outVkDescriptorSet) noexcept = nullptr;
    void (*freeDescriptorSet)(
        void* userData,
        std::uint64_t vkDescriptorSet) noexcept = nullptr;
};

struct VulkanHostStateCallbacks {
    void* userData = nullptr;
    void (*restoreHostState)(
        void* userData,
        void* vkCommandBuffer) noexcept = nullptr;
};

struct VulkanRenderDeviceConfig {
    void* instance = nullptr;                   // Optional external VkInstance
    void* physicalDevice = nullptr;             // Optional external VkPhysicalDevice
    void* device = nullptr;                     // Optional external VkDevice
    void* graphicsQueue = nullptr;              // Optional external VkQueue
    std::uint32_t graphicsQueueFamilyIndex = 0u;
    std::uint64_t externalRenderPass = 0u;      // Optional external VkRenderPass
    std::uint32_t externalSubpass = 0u;

    std::vector<const char*> extraInstanceExtensions;
    std::vector<const char*> extraDeviceExtensions;

    VulkanRenderingPath renderingPath = VulkanRenderingPath::Auto;
    bool enableValidation = false;
    bool preferDiscreteGpu = true;
    bool saveAndRestoreState = true;
    std::uint32_t initialQuadCapacity = 4096u;
    std::uint32_t maxTextureSize = 16384u;
    std::uint32_t ringUploadBytesPerSlot = 4u * 1024u * 1024u;
    std::uint32_t ringDescriptorSetsPerSlot = 4096u;
    std::uint32_t defaultBackbufferVkFormat = 37u; // VK_FORMAT_R8G8B8A8_UNORM

    VulkanExternalDescriptorCallbacks externalDescriptors{};
    VulkanHostStateCallbacks hostStateCallbacks{};
};

class VulkanRenderDevice final : public IRenderDevice {
public:
    VulkanRenderDevice();
    ~VulkanRenderDevice() override;

    VulkanRenderDevice(const VulkanRenderDevice&) = delete;
    VulkanRenderDevice& operator=(const VulkanRenderDevice&) = delete;

    bool Initialize(const VulkanRenderDeviceConfig& config = VulkanRenderDeviceConfig{});
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::Vulkan; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept override;

    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) override;
    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept override;
    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) override;
    void UnmapVertices() override;
    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) override;
    void UnmapClipW() override;
    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) override;
    void UnmapDynamicIndices() override;
    void EndFrame() override;
    void EndFrameWithSemaphores(
        std::uint64_t waitSemaphore,
        std::uint32_t waitDstStageMask,
        std::uint64_t signalSemaphore);

    TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData = nullptr) override;
    void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) override;
    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) override;
    void DestroyTexture(TextureHandle tex) noexcept override;

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) override;
    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept override;
    void DestroyRenderTarget(RenderTargetHandle rt) noexcept override;

    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) override;
    void UnregisterCustomShader(CustomShaderHandle handle) noexcept override;

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) override;
    void EndOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt) override;
    void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) override;

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) override;

    void SetSaveAndRestoreState(bool enabled) noexcept override;
    [[nodiscard]] bool SaveAndRestoreState() const noexcept override;

    // Explicit external Vulkan resource wrapping & layout tracking helpers
    TextureHandle WrapExternalImage(
        std::uint64_t vkImage,
        std::uint64_t vkImageView,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        std::uint32_t currentVkImageLayout,
        bool isSrgb);
    [[nodiscard]] std::uint64_t GetNativeImage(TextureHandle tex) const noexcept;
    [[nodiscard]] std::uint64_t GetNativeImageView(TextureHandle tex, bool srgb = false) const noexcept;
    [[nodiscard]] std::uint32_t GetTextureLayout(TextureHandle tex) const noexcept;
    void SetTextureLayout(TextureHandle tex, std::uint32_t vkImageLayout) noexcept;
    [[nodiscard]] std::uint64_t GetRenderTargetImage(RenderTargetHandle rt) const noexcept;
    [[nodiscard]] std::uint64_t GetRenderTargetImageView(RenderTargetHandle rt) const noexcept;
    [[nodiscard]] std::uint32_t GetRenderTargetLayout(RenderTargetHandle rt) const noexcept;
    void SetRenderTargetLayout(RenderTargetHandle rt, std::uint32_t vkImageLayout) noexcept;
    void TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt);
    bool CopyRenderTarget(
        const NativeCommandContext& ctx,
        RenderTargetHandle srcRt,
        RenderTargetHandle dstRt);

    // Owned-mode / diagnostic accessors
    [[nodiscard]] void* ActiveInstance() const noexcept;
    [[nodiscard]] void* ActivePhysicalDevice() const noexcept;
    [[nodiscard]] void* ActiveDevice() const noexcept;
    [[nodiscard]] void* ActiveGraphicsQueue() const noexcept;
    [[nodiscard]] std::uint32_t GraphicsQueueFamilyIndex() const noexcept;
    [[nodiscard]] void* ActiveCommandBuffer() const noexcept;
    [[nodiscard]] std::uint64_t CurrentFrameFence() const noexcept;
    [[nodiscard]] void* GetInstanceProcAddrPtr() const noexcept;
    void WaitForGpuIdle();

    [[nodiscard]] bool IsDynamicRenderingActive() const noexcept;
    [[nodiscard]] bool IsValidationActive() const noexcept;
    std::size_t DrainDebugMessages(std::vector<VulkanDebugMessage>& outMessages);
    [[nodiscard]] std::size_t DebugErrorAndWarningCount() const noexcept;

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const;

    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept;
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept;
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept;
    [[nodiscard]] std::size_t PsoCacheSize() const noexcept;
    [[nodiscard]] std::size_t RingGrowthCount() const noexcept;
    [[nodiscard]] std::size_t PendingReleaseCount() const noexcept;

private:
    std::unique_ptr<rhi::detail::VulkanRhiDeviceImpl> impl_;
};

} // namespace aero
