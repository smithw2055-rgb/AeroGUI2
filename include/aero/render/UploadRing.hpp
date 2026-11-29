#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"

namespace aero {

struct UploadRingFrameStats {
    std::uint64_t frameNumber = 0u;
    std::uint32_t frameInFlightIndex = 0u;
    std::uint32_t verticesUploaded = 0u;
    std::size_t vertexBytesUploaded = 0u;
    std::size_t clipWFloatsUploaded = 0u;
    std::size_t clipWBytesUploaded = 0u;
    std::size_t baseVertexByteOffset = 0u;
    std::size_t baseClipWFloatOffset = 0u;
    std::size_t batchCount = 0u;
};

struct UploadRingResult {
    std::size_t baseVertexByteOffset = 0u;
    std::size_t baseClipWFloatOffset = 0u;
    std::vector<RenderBatchCommand> mainBatches;
    std::vector<RenderBatchCommand> offscreenBatches;
    UploadRingFrameStats stats{};
};

class UploadRing final {
public:
    static constexpr std::uint32_t kDefaultFramesInFlight = 3u;
    static constexpr std::size_t kQuadVertexStrideBytes = 4u * sizeof(AeroVertex);

    using TextureLookupFn = std::function<TextureHandle(std::uint32_t imageSlotId)>;
    using CustomShaderLookupFn = std::function<CustomShaderHandle(std::uint64_t shaderKey)>;

    explicit UploadRing(std::uint32_t framesInFlight = kDefaultFramesInFlight) noexcept;

    [[nodiscard]] std::uint32_t ConfiguredFramesInFlight() const noexcept {
        return configuredFramesInFlight_;
    }

    [[nodiscard]] std::uint32_t ComputeFrameSlot(
        const IRenderDevice& device,
        std::uint64_t frameNumber) const noexcept;

    [[nodiscard]] UploadRingResult UploadPacket(
        IRenderDevice& device,
        const RenderFramePacket& packet,
        std::uint64_t frameNumber,
        TextureHandle uiAtlasTex,
        const TextureLookupFn& resolveImageTex = {},
        const CustomShaderLookupFn& resolveCustomShader = {});

    [[nodiscard]] const UploadRingFrameStats& LastFrameStats(std::uint32_t slotIndex) const noexcept;

private:
    std::uint32_t configuredFramesInFlight_ = kDefaultFramesInFlight;
    std::array<UploadRingFrameStats, 4> frameStats_{};
};

} // namespace aero
