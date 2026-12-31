#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "aero/render/RenderDevice.hpp"

struct ID3D11Buffer;
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11InputLayout;
struct ID3D11PixelShader;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;
struct ID3D11Texture2D;
struct ID3D11VertexShader;

namespace aero {

namespace rhi::detail {
class D3D11RhiDeviceImpl;
} // namespace rhi::detail

struct D3D11RenderDeviceConfig {
    bool saveAndRestoreState = true;
    bool singleThreadedDevice = false;
    bool enableDebugLayer = false;
    bool allowWarpFallback = true;
    std::uint32_t initialQuadCapacity = 4096u;
    std::uint32_t maxTextureSize = 16384u;
    ID3D11Device* externalDevice = nullptr;
    ID3D11DeviceContext* externalContext = nullptr;
};

class D3D11RenderDevice final : public IRenderDevice {
public:
    D3D11RenderDevice();
    ~D3D11RenderDevice() override;

    D3D11RenderDevice(const D3D11RenderDevice&) = delete;
    D3D11RenderDevice& operator=(const D3D11RenderDevice&) = delete;

    bool Initialize(const D3D11RenderDeviceConfig& config = D3D11RenderDeviceConfig{});
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::D3D11; }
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

    // Explicit diagnostic/screenshot readback (never invoked during rendering passes)
    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const;

    [[nodiscard]] ID3D11Device* D3DDevice() const noexcept;
    [[nodiscard]] ID3D11DeviceContext* ImmediateContext() const noexcept;
    [[nodiscard]] ID3D11ShaderResourceView* RenderTargetD3D11Srv(RenderTargetHandle rt) const noexcept;
    [[nodiscard]] ID3D11Device* NativeDevice() const noexcept { return D3DDevice(); }
    [[nodiscard]] ID3D11DeviceContext* NativeContext() const noexcept { return ImmediateContext(); }
    [[nodiscard]] ID3D11InputLayout* InputLayoutHandle() const noexcept;
    [[nodiscard]] ID3D11VertexShader* UberVertexShaderHandle() const noexcept;
    [[nodiscard]] ID3D11PixelShader* UberPixelShaderHandle() const noexcept;
    [[nodiscard]] ID3D11Buffer* RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] ID3D11Buffer* RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept;
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept;
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept;
    [[nodiscard]] bool HasDebugLayer() const noexcept;
    [[nodiscard]] std::size_t DebugMessageCount() const noexcept;

private:
    std::unique_ptr<rhi::detail::D3D11RhiDeviceImpl> impl_;
};

} // namespace aero
