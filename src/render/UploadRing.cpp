#include "aero/render/UploadRing.hpp"

#include <algorithm>
#include <cstring>

namespace aero {

UploadRing::UploadRing(std::uint32_t framesInFlight) noexcept
    : configuredFramesInFlight_(std::clamp(framesInFlight, 1u, 4u)) {}

std::uint32_t UploadRing::ComputeFrameSlot(
    const IRenderDevice& device,
    std::uint64_t frameNumber) const noexcept {
    const std::uint32_t deviceMax = std::max<std::uint32_t>(1u, device.Caps().maxFramesInFlight);
    const std::uint32_t effectiveFrames = std::min(configuredFramesInFlight_, deviceMax);
    return static_cast<std::uint32_t>(frameNumber % effectiveFrames);
}

const UploadRingFrameStats& UploadRing::LastFrameStats(std::uint32_t slotIndex) const noexcept {
    static const UploadRingFrameStats sEmpty{};
    if (slotIndex >= frameStats_.size()) {
        return sEmpty;
    }
    return frameStats_[slotIndex];
}

UploadRingResult UploadRing::UploadPacket(
    IRenderDevice& device,
    const RenderFramePacket& packet,
    std::uint64_t frameNumber,
    TextureHandle uiAtlasTex,
    const TextureLookupFn& resolveImageTex,
    const CustomShaderLookupFn& resolveCustomShader) {
    UploadRingResult result{};
    const std::uint32_t frameSlot = ComputeFrameSlot(device, frameNumber);
    result.stats.frameNumber = frameNumber;
    result.stats.frameInFlightIndex = frameSlot;

    const std::size_t activeVerts = packet.vertices.size();
    const std::size_t activeVertexBytes = activeVerts * sizeof(AeroVertex);
    if (activeVertexBytes > 0u) {
        std::size_t rawByteOffset = 0u;
        const std::size_t allocBytes = activeVertexBytes + (kQuadVertexStrideBytes - 1u);
        void* mappedBase = device.MapVertices(allocBytes, rawByteOffset);
        if (mappedBase != nullptr) {
            const std::size_t alignedByteOffset =
                ((rawByteOffset + (kQuadVertexStrideBytes - 1u)) / kQuadVertexStrideBytes) *
                kQuadVertexStrideBytes;
            const std::size_t padLead = alignedByteOffset - rawByteOffset;
            std::memcpy(
                static_cast<std::uint8_t*>(mappedBase) + padLead,
                packet.vertices.data(),
                activeVertexBytes);
            device.UnmapVertices();
            result.baseVertexByteOffset = alignedByteOffset;
            result.stats.verticesUploaded = static_cast<std::uint32_t>(activeVerts);
            result.stats.vertexBytesUploaded = activeVertexBytes;
            result.stats.baseVertexByteOffset = alignedByteOffset;
        } else {
            device.UnmapVertices();
            result.offscreenBatches.clear();
            result.mainBatches.clear();
            result.stats.batchCount = 0u;
            result.stats.verticesUploaded = 0u;
            result.stats.vertexBytesUploaded = 0u;
            if (frameSlot < frameStats_.size()) {
                frameStats_[frameSlot] = result.stats;
            }
            return result;
        }
    }

    if (packet.hasAnyPerspective3D && !packet.clipW.empty()) {
        std::size_t rawFloatOffset = 0u;
        float* mappedClipW = device.MapClipW(packet.clipW.size(), rawFloatOffset);
        if (mappedClipW != nullptr) {
            std::memcpy(
                mappedClipW,
                packet.clipW.data(),
                packet.clipW.size() * sizeof(float));
            device.UnmapClipW();
            result.baseClipWFloatOffset = rawFloatOffset;
            result.stats.clipWFloatsUploaded = packet.clipW.size();
            result.stats.clipWBytesUploaded = packet.clipW.size() * sizeof(float);
            result.stats.baseClipWFloatOffset = rawFloatOffset;
        } else {
            device.UnmapClipW();
        }
    }

    auto buildCmds = [&](const std::vector<RenderBatchRecord>& src,
                         std::vector<RenderBatchCommand>& dst) {
        dst.reserve(src.size());
        for (const RenderBatchRecord& rec : src) {
            RenderBatchCommand cmd{};
            cmd.pipeline = rec.pipeline;
            cmd.vertexByteOffset =
                result.baseVertexByteOffset + static_cast<std::size_t>(rec.firstVertex) * sizeof(AeroVertex);
            cmd.vertexCount = rec.vertexCount;
            cmd.indexCount = (rec.vertexCount / 4u) * 6u;
            cmd.clipWFloatOffset = (rec.hasPerspective3D && rec.firstClipW != RenderBatchRecord::kNoClipW)
                ? (result.baseClipWFloatOffset + rec.firstClipW)
                : 0u;
            cmd.hasPerspective3D = rec.hasPerspective3D && packet.hasAnyPerspective3D;
            cmd.uiAtlasTex = uiAtlasTex;
            cmd.imageTex = resolveImageTex ? resolveImageTex(rec.imageSlotId) : TextureHandle::Invalid();
            cmd.auxTex = (rec.auxImageSlotId != 0u && resolveImageTex)
                ? resolveImageTex(rec.auxImageSlotId)
                : TextureHandle::Invalid();
            cmd.customShader = rec.customShader.IsValid()
                ? rec.customShader
                : (resolveCustomShader && rec.customShaderKey != 0u
                       ? resolveCustomShader(rec.customShaderKey)
                       : CustomShaderHandle::Invalid());
            cmd.blendMode = rec.blendMode;
            cmd.scissorActive = rec.scissorActive;
            cmd.scissorRect = rec.scissorRectPx;
            cmd.viewportWidth = static_cast<float>(packet.viewportWidth > 0u ? packet.viewportWidth : 1u);
            cmd.viewportHeight = static_cast<float>(packet.viewportHeight > 0u ? packet.viewportHeight : 1u);
            cmd.dpiScale = packet.dpiScale;
            cmd.outputEncoding = packet.outputEncoding;
            cmd.paperWhiteNits = packet.paperWhiteNits;
            cmd.customUserParams = rec.customUserParams;
            cmd.customUserParamBytes = rec.customUserParamBytes;
            dst.push_back(cmd);
        }
    };

    buildCmds(packet.offscreenBatches, result.offscreenBatches);
    buildCmds(packet.mainBatches, result.mainBatches);
    result.stats.batchCount = result.offscreenBatches.size() + result.mainBatches.size();
    if (frameSlot < frameStats_.size()) {
        frameStats_[frameSlot] = result.stats;
    }
    return result;
}

} // namespace aero
