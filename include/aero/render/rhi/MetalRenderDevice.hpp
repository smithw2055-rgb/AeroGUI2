#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "aero/render/RenderDevice.hpp"

namespace aero {

namespace rhi::detail {
class MetalRhiDeviceImpl;
} // namespace rhi::detail

struct MetalRenderDeviceConfig {
    void* externalDevice = nullptr;       // Optional id<MTLDevice>
    void* externalCommandQueue = nullptr; // Optional id<MTLCommandQueue>
    std::uint32_t defaultBackbufferMtlPixelFormat = 80u; // MTLPixelFormatBGRA8Unorm
    bool saveAndRestoreState = true;
    std::uint32_t initialQuadCapacity = 4096u;
    std::uint32_t maxTextureSize = 16384u;
};

class MetalRenderDevice final : public IRenderDevice {
public:
    MetalRenderDevice();
    ~MetalRenderDevice() override;

    MetalRenderDevice(const MetalRenderDevice&) = delete;
    MetalRenderDevice& operator=(const MetalRenderDevice&) = delete;

    bool Initialize(const MetalRenderDeviceConfig& config = MetalRenderDeviceConfig{});
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::Metal; }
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

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const;

    void WaitForGpuIdle();

    [[nodiscard]] bool ConfigureLayer(
        void* caMetalLayer,
        std::uint32_t width,
        std::uint32_t height,
        OutputColorEncoding encoding);
    [[nodiscard]] bool AcquireLayerDrawable(void* caMetalLayer, void** outTexture);

    [[nodiscard]] void* NativeDevice() const noexcept;
    [[nodiscard]] void* NativeCommandQueue() const noexcept;
    [[nodiscard]] void* ActiveCommandBuffer() const noexcept;
    [[nodiscard]] void* ActiveRenderEncoder() const noexcept;
    [[nodiscard]] void* RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] void* RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept;
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept;
    [[nodiscard]] std::size_t PipelineCacheSize() const noexcept;

private:
    std::unique_ptr<rhi::detail::MetalRhiDeviceImpl> impl_;
};

} // namespace aero
