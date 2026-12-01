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
class D3D12RhiDeviceImpl;
} // namespace rhi::detail

struct D3D12DebugMessage {
    std::uint32_t severity = 0u; // D3D12_MESSAGE_SEVERITY
    std::uint32_t id = 0u;       // D3D12_MESSAGE_ID
    std::string description;
};

struct D3D12ExternalDescriptorCallbacks {
    void* userData = nullptr;
    bool (*allocateDescriptor)(
        void* userData,
        std::uint32_t& outSlotIndex,
        std::uint64_t& outCpuHandlePtr,
        std::uint64_t& outGpuHandlePtr) noexcept = nullptr;
    void (*freeDescriptor)(
        void* userData,
        std::uint32_t slotIndex) noexcept = nullptr;
    void* externalSrvHeap = nullptr; // Optional host-owned shader-visible ID3D12DescriptorHeap*
};

struct D3D12HostStateCallbacks {
    void* userData = nullptr;
    void (*restoreHostState)(
        void* userData,
        void* commandList /* ID3D12GraphicsCommandList* */) noexcept = nullptr;
};

struct D3D12RenderDeviceConfig {
    void* device = nullptr;          // Optional external ID3D12Device*
    void* commandQueue = nullptr;    // Optional external ID3D12CommandQueue*
    void* frameFence = nullptr;      // Optional external ID3D12Fence*
    bool enableDebugLayer = false;
    bool preferWarpAdapter = false;
    bool saveAndRestoreState = true;
    std::uint32_t initialQuadCapacity = 4096u;
    std::uint32_t maxTextureSize = 16384u;
    std::uint32_t ringUploadBytesPerSlot = 4u * 1024u * 1024u;
    std::uint32_t ringSrvDescriptorsPerSlot = 8192u;
    std::uint32_t defaultBackbufferDxgiFormat = 28u; // DXGI_FORMAT_R8G8B8A8_UNORM
    D3D12ExternalDescriptorCallbacks externalDescriptors{};
    D3D12HostStateCallbacks hostStateCallbacks{};
};

class D3D12RenderDevice final : public IRenderDevice {
public:
    D3D12RenderDevice();
    ~D3D12RenderDevice() override;

    D3D12RenderDevice(const D3D12RenderDevice&) = delete;
    D3D12RenderDevice& operator=(const D3D12RenderDevice&) = delete;

    bool Initialize(const D3D12RenderDeviceConfig& config = D3D12RenderDeviceConfig{});
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::D3D12; }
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

    // Explicit external resource wrapping & state tracking helpers
    TextureHandle WrapExternalResource(
        void* id3d12Resource,
        std::uint32_t width,
        std::uint32_t height,
        TextureFormat fmt,
        std::uint32_t initialResourceState,
        std::uint64_t externalGpuDescriptorPtr = 0u);
    [[nodiscard]] void* GetNativeResource(TextureHandle tex) const noexcept;
    [[nodiscard]] std::uint32_t GetTextureResourceState(TextureHandle tex) const noexcept;
    void SetTextureResourceState(TextureHandle tex, std::uint32_t state) noexcept;
    [[nodiscard]] void* GetRenderTargetResource(RenderTargetHandle rt) const noexcept;
    [[nodiscard]] std::uint32_t GetRenderTargetResourceState(RenderTargetHandle rt) const noexcept;
    void SetRenderTargetResourceState(RenderTargetHandle rt, std::uint32_t state) noexcept;
    void TransitionRenderTargetForPresent(const NativeCommandContext& ctx, RenderTargetHandle rt);
    bool CopyRenderTarget(
        const NativeCommandContext& ctx,
        RenderTargetHandle srcRt,
        RenderTargetHandle dstRt);

    // Owned-mode / diagnostic accessors
    [[nodiscard]] void* ActiveDevice() const noexcept;
    [[nodiscard]] void* ActiveCommandQueue() const noexcept;
    [[nodiscard]] void* ActiveCommandList() const noexcept;
    [[nodiscard]] std::uint64_t CurrentFrameFenceValue() const noexcept;
    void WaitForGpuIdle();

    [[nodiscard]] bool IsDebugLayerActive() const noexcept;
    std::size_t DrainDebugMessages(std::vector<D3D12DebugMessage>& outMessages);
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
    [[nodiscard]] bool HasInfoQueue() const noexcept;

private:
    std::unique_ptr<rhi::detail::D3D12RhiDeviceImpl> impl_;
};

} // namespace aero
