#include "aero/render/RenderDevice.hpp"

#include <algorithm>
#include <limits>

namespace aero {

std::uint32_t TextureFormatBytesPerPixelOrBlock(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::R8_UNORM:
            return 1u;
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
        case TextureFormat::RGB10A2_UNORM:
            return 4u;
        case TextureFormat::RGBA16F:
            return 8u;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
        case TextureFormat::BC4_UNORM:
            return 8u;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
        case TextureFormat::BC5_UNORM:
        case TextureFormat::BC6H_UF16:
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return 16u;
        case TextureFormat::Unknown:
        default:
            return 0u;
    }
}

std::uint32_t TextureFormatBlockExtent(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
        case TextureFormat::BC4_UNORM:
        case TextureFormat::BC5_UNORM:
        case TextureFormat::BC6H_UF16:
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
            return 4u;
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
            return 6u;
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return 8u;
        case TextureFormat::Unknown:
            return 0u;
        default:
            return 1u;
    }
}

std::size_t ComputeTextureSliceBytes(
    TextureFormat fmt,
    std::uint32_t width,
    std::uint32_t height) noexcept {
    const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(fmt);
    const std::uint32_t blockExtent = TextureFormatBlockExtent(fmt);
    if (unitBytes == 0u || blockExtent == 0u || width == 0u || height == 0u) {
        return 0u;
    }
    const std::size_t blocksX =
        1u + (static_cast<std::size_t>(width) - 1u) / static_cast<std::size_t>(blockExtent);
    const std::size_t blocksY =
        1u + (static_cast<std::size_t>(height) - 1u) / static_cast<std::size_t>(blockExtent);
    const std::size_t maxSize = (std::numeric_limits<std::size_t>::max)();
    if (blocksX > maxSize / blocksY) {
        return 0u;
    }
    const std::size_t totalBlocks = blocksX * blocksY;
    if (totalBlocks > maxSize / static_cast<std::size_t>(unitBytes)) {
        return 0u;
    }
    return totalBlocks * static_cast<std::size_t>(unitBytes);
}

bool DeviceCaps::SupportsTextureFormat(TextureFormat fmt) const noexcept {
    switch (fmt) {
        case TextureFormat::Unknown:
            return false;
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
        case TextureFormat::R8_UNORM:
            return true;
        case TextureFormat::RGBA16F:
            return supportsHdrScRgb;
        case TextureFormat::RGB10A2_UNORM:
            return supportsHdrPq10;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return supportsBc1To3;
        case TextureFormat::BC4_UNORM:
        case TextureFormat::BC5_UNORM:
            return supportsBc4To5;
        case TextureFormat::BC6H_UF16:
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return supportsBc6To7;
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_8x8_SRGB:
            return supportsAstc;
        default:
            return false;
    }
}

} // namespace aero
