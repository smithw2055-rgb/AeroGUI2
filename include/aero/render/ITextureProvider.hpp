#pragma once

#include <cstdint>
#include <string_view>

#include "aero/render/ImageDecoders.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero {

class IStreamProvider;

struct TextureInfo {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t mipLevels = 1u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    bool isSrgb = false;
    bool isPremultiplied = true;
    bool flipY = false;
    bool hasNativeHandle = false;
};

struct TextureLoadResult {
    TextureInfo info{};
    NativeTextureHandle nativeHandle{};
    DecodedImage cpuRgba8{};

    [[nodiscard]] bool HasNativeHandle() const noexcept {
        return info.hasNativeHandle && nativeHandle.IsValid();
    }

    [[nodiscard]] bool HasCpuPixels() const noexcept {
        return cpuRgba8.Valid();
    }
};

class ITextureProvider {
public:
    virtual ~ITextureProvider() = default;

    [[nodiscard]] virtual bool QueryTextureInfo(
        std::string_view uri,
        TextureInfo& outInfo) const = 0;

    [[nodiscard]] virtual bool AcquireTexture(
        std::string_view uri,
        TextureLoadResult& outResult,
        const DeviceCaps* optCaps = nullptr) = 0;

    virtual void ReleaseTexture(std::string_view uri) noexcept {
        (void)uri;
    }
};

class DefaultTextureProvider final : public ITextureProvider {
public:
    explicit DefaultTextureProvider(const IStreamProvider* streamProvider = nullptr) noexcept;

    [[nodiscard]] static DefaultTextureProvider& Instance() noexcept;

    void SetStreamProvider(const IStreamProvider* streamProvider) noexcept;
    [[nodiscard]] const IStreamProvider* StreamProvider() const noexcept { return streamProvider_; }

    void SetPreferSrgb(bool srgb) noexcept { preferSrgb_ = srgb; }
    [[nodiscard]] bool PreferSrgb() const noexcept { return preferSrgb_; }

    [[nodiscard]] bool QueryTextureInfo(
        std::string_view uri,
        TextureInfo& outInfo) const override;

    [[nodiscard]] bool AcquireTexture(
        std::string_view uri,
        TextureLoadResult& outResult,
        const DeviceCaps* optCaps = nullptr) override;

private:
    const IStreamProvider* streamProvider_ = nullptr;
    bool preferSrgb_ = false;
};

} // namespace aero
