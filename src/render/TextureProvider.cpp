#include "aero/render/ITextureProvider.hpp"

#include <vector>

#include "aero/foundation/IStreamProvider.hpp"

namespace aero {

DefaultTextureProvider::DefaultTextureProvider(const IStreamProvider* streamProvider) noexcept
    : streamProvider_(streamProvider) {}

DefaultTextureProvider& DefaultTextureProvider::Instance() noexcept {
    static DefaultTextureProvider sInstance;
    return sInstance;
}

void DefaultTextureProvider::SetStreamProvider(const IStreamProvider* streamProvider) noexcept {
    streamProvider_ = streamProvider;
}

bool DefaultTextureProvider::QueryTextureInfo(
    std::string_view uri,
    TextureInfo& outInfo) const {
    outInfo = TextureInfo{};
    TextureLoadResult temp{};
    const IStreamProvider& stream = streamProvider_ ? *streamProvider_ : FileStreamProvider::Default();
    std::vector<std::uint8_t> encodedBytes;
    if (!stream.ReadAll(uri, encodedBytes) || encodedBytes.empty()) {
        return false;
    }
    if (!DecodeImageFromMemory(encodedBytes.data(), encodedBytes.size(), temp.cpuRgba8) ||
        !temp.cpuRgba8.Valid()) {
        return false;
    }
    outInfo.width = temp.cpuRgba8.width;
    outInfo.height = temp.cpuRgba8.height;
    outInfo.mipLevels = 1u;
    outInfo.format = preferSrgb_ ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNORM;
    outInfo.isSrgb = preferSrgb_;
    outInfo.isPremultiplied = false;
    outInfo.flipY = false;
    outInfo.hasNativeHandle = false;
    return true;
}

bool DefaultTextureProvider::AcquireTexture(
    std::string_view uri,
    TextureLoadResult& outResult,
    const DeviceCaps* optCaps) {
    (void)optCaps;
    outResult = TextureLoadResult{};
    const IStreamProvider& stream = streamProvider_ ? *streamProvider_ : FileStreamProvider::Default();
    std::vector<std::uint8_t> encodedBytes;
    if (!stream.ReadAll(uri, encodedBytes) || encodedBytes.empty()) {
        return false;
    }
    if (!DecodeImageFromMemory(encodedBytes.data(), encodedBytes.size(), outResult.cpuRgba8) ||
        !outResult.cpuRgba8.Valid()) {
        outResult = TextureLoadResult{};
        return false;
    }
    outResult.info.width = outResult.cpuRgba8.width;
    outResult.info.height = outResult.cpuRgba8.height;
    outResult.info.mipLevels = 1u;
    outResult.info.format = preferSrgb_ ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNORM;
    outResult.info.isSrgb = preferSrgb_;
    outResult.info.isPremultiplied = false;
    outResult.info.flipY = false;
    outResult.info.hasNativeHandle = false;
    return true;
}

} // namespace aero
