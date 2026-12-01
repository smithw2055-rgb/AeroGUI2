#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "aero/drawing/Geometry.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero {

class UIResourceStore;

class SoftwareRenderDevice final : public IRenderDevice {
public:
    static constexpr std::uint32_t kFrameSlotCount = 3u;

    SoftwareRenderDevice() noexcept;
    ~SoftwareRenderDevice() override = default;

    SoftwareRenderDevice(const SoftwareRenderDevice&) = delete;
    SoftwareRenderDevice& operator=(const SoftwareRenderDevice&) = delete;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::Software; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept override { return caps_; }

    // 1. Frame lifecycle & 3-frame transient upload ring
    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) override;
    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept override {
        return beginFrameGeneration_.load(std::memory_order_acquire);
    }
    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) override;
    void UnmapVertices() override;
    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) override;
    void UnmapClipW() override;
    void EndFrame() override;

    // 2. Texture & Offscreen RenderTarget management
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

    // 3. Custom pixel shader extension slot
    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) override;
    void UnregisterCustomShader(CustomShaderHandle handle) noexcept override;

    // 4. Two-stage rendering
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

    void SetSaveAndRestoreState(bool enabled) noexcept override { saveAndRestoreState_ = enabled; }
    [[nodiscard]] bool SaveAndRestoreState() const noexcept override { return saveAndRestoreState_; }

    // Software helpers & M0 golden-frame bridge
    void SetDefaultRenderTarget(RenderTargetHandle rt) noexcept;
    [[nodiscard]] RenderTargetHandle DefaultRenderTarget() const noexcept;
    void SetResourceStore(const UIResourceStore* store) noexcept override { resourceStore_ = store; }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const;

    [[nodiscard]] bool ReadbackTextureRgba8(
        TextureHandle tex,
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const;

    bool RasterizePagedTree(
        const PagedRenderTree& tree,
        std::uint32_t width,
        std::uint32_t height,
        Color clearColor,
        RenderTargetHandle dstRt = {});

    [[nodiscard]] std::uint64_t LastFrameNumber() const noexcept { return lastFrameNumber_; }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeFrameSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }
    [[nodiscard]] bool IsInFrame() const noexcept { return inFrame_; }

private:
    struct TextureSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        TextureDesc desc{};
        bool isExternal = false;
        NativeTextureHandle externalHandle{};
        std::vector<std::uint8_t> pixels;
    };

    struct RenderTargetSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        RenderTargetDesc desc{};
        TextureHandle colorTexture{};
        std::vector<std::uint8_t> stencilPixels;
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        CustomShaderPackage pkg{};
    };

    [[nodiscard]] static std::uint64_t MakeHandleId(std::uint32_t index1Based, std::uint32_t gen) noexcept {
        return (static_cast<std::uint64_t>(gen) << 32u) | static_cast<std::uint64_t>(index1Based);
    }
    [[nodiscard]] static std::uint32_t HandleSlotIndex(std::uint64_t id) noexcept {
        return static_cast<std::uint32_t>(id & 0xFFFFFFFFULL);
    }
    [[nodiscard]] static std::uint32_t HandleGeneration(std::uint64_t id) noexcept {
        return static_cast<std::uint32_t>(id >> 32u);
    }

    [[nodiscard]] TextureSlot* FindTextureLocked(TextureHandle h) noexcept;
    [[nodiscard]] const TextureSlot* FindTextureLocked(TextureHandle h) const noexcept;
    [[nodiscard]] RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) noexcept;
    [[nodiscard]] const RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) const noexcept;
    [[nodiscard]] const CustomShaderSlot* FindCustomShaderLocked(CustomShaderHandle h) const noexcept;

    static void WriteClearColorToTexture(TextureSlot& tex, const Color& clearColor);
    [[nodiscard]] static Color SampleTextureBilinear(
        const TextureSlot& tex,
        float u,
        float v,
        bool decodeSrgb) noexcept;

    DeviceCaps caps_{};
    mutable std::mutex mutex_;
    std::array<std::vector<std::uint8_t>, kFrameSlotCount> vertexRings_;
    std::array<std::vector<float>, kFrameSlotCount> clipWRings_;
    std::uint32_t activeFrameSlot_ = 0u;
    std::uint64_t lastFrameNumber_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::size_t drawBatchCount_ = 0u;
    bool inFrame_ = false;
    bool verticesMapped_ = false;
    bool clipWMapped_ = false;
    bool saveAndRestoreState_ = false;

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;

    RenderTargetHandle activeRt_{};
    RenderTargetHandle defaultRt_{};
    const UIResourceStore* resourceStore_ = nullptr;
};

} // namespace aero
