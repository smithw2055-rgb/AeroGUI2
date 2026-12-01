#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/asset/GradientBrush.hpp"
#include "aero/asset/MtsdfPathBaker.hpp"

namespace aero {

class FontAtlas;
class IAudioProvider;
class IFontProvider;
class ImageAtlas;
class IStreamProvider;
class ITextureProvider;

struct RasterizedPathMaskEntry {
    std::uint32_t textureId = 0u;
    std::uint32_t texWidth = 0u;
    std::uint32_t texHeight = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
    std::uint64_t lastUsedTick = 0u;
    std::uint64_t groupHash = 0u;
    std::size_t byteSize = 0u;
};

/// Explicit per-view render resource store owning FontAtlas, ImageAtlas,
/// GradientBrushRegistry, MTSDF path cache, and asset search directories.
class UIResourceStore final {
public:
    static constexpr std::uint16_t kDefaultFontAtlasSize = 1024u;

    explicit UIResourceStore(std::uint16_t fontAtlasSize = kDefaultFontAtlasSize);
    ~UIResourceStore();

    UIResourceStore(const UIResourceStore&) = delete;
    UIResourceStore& operator=(const UIResourceStore&) = delete;
    UIResourceStore(UIResourceStore&&) = delete;
    UIResourceStore& operator=(UIResourceStore&&) = delete;

    [[nodiscard]] static UIResourceStore& Default() noexcept;

    [[nodiscard]] FontAtlas& Fonts();
    [[nodiscard]] const FontAtlas& Fonts() const;
    [[nodiscard]] FontAtlas* TryFonts() noexcept { return fonts_.get(); }
    [[nodiscard]] const FontAtlas* TryFonts() const noexcept { return fonts_.get(); }
    void SetFontAtlas(std::shared_ptr<FontAtlas> fonts) noexcept;

    [[nodiscard]] ImageAtlas& Images();
    [[nodiscard]] const ImageAtlas& Images() const;
    [[nodiscard]] ImageAtlas* TryImages() noexcept { return images_.get(); }
    [[nodiscard]] const ImageAtlas* TryImages() const noexcept { return images_.get(); }
    void SetImageAtlas(std::shared_ptr<ImageAtlas> images) noexcept;

    [[nodiscard]] GradientBrushRegistry& GradientBrushes() noexcept { return gradientBrushes_; }
    [[nodiscard]] const GradientBrushRegistry& GradientBrushes() const noexcept { return gradientBrushes_; }

    void SetStreamProvider(IStreamProvider* provider) noexcept;
    [[nodiscard]] IStreamProvider* StreamProvider() const noexcept;
    void SetTextureProvider(ITextureProvider* provider) noexcept;
    [[nodiscard]] ITextureProvider* TextureProvider() const noexcept;
    void SetFontProvider(IFontProvider* provider) noexcept;
    [[nodiscard]] IFontProvider* FontProvider() const noexcept;
    void SetAudioProvider(IAudioProvider* provider) noexcept;
    [[nodiscard]] IAudioProvider* AudioProvider() const noexcept;

    void AddAssetSearchDirectory(std::string_view directory);
    void ClearAssetSearchDirectories() noexcept;
    [[nodiscard]] std::vector<std::string> AssetSearchDirectoriesSnapshot() const;

    void RegisterMtsdfPath(const AxbMtsdfPathEntry& entry);
    [[nodiscard]] const AxbMtsdfPathEntry* FindMtsdfPath(std::uint64_t pathHash) const noexcept;
    void ClearMtsdfPaths() noexcept;

    [[nodiscard]] bool LookupCachedPathMask(
        std::uint64_t key,
        RasterizedPathMaskEntry& outEntry) noexcept;

    [[nodiscard]] bool StoreCachedPathMask(
        std::uint64_t key,
        std::uint32_t texW,
        std::uint32_t texH,
        float u0,
        float v0,
        float u1,
        float v1,
        std::vector<std::uint8_t>&& rgba8,
        RasterizedPathMaskEntry& outEntry,
        std::uint64_t groupHash = 0u);

    [[nodiscard]] bool TouchCachedPathMasks(
        const std::uint64_t* keys,
        std::size_t count) noexcept;

    [[nodiscard]] bool StoreCachedAlpha8PathMask(
        std::uint64_t key,
        std::uint32_t texW,
        std::uint32_t texH,
        float u0,
        float v0,
        float u1,
        float v1,
        std::vector<std::uint8_t>&& alpha8,
        RasterizedPathMaskEntry& outEntry,
        std::uint64_t groupHash = 0u,
        bool allowSharedAtlasPack = true,
        bool isDynamicSingleSlot = false);

    [[nodiscard]] bool StoreCachedRgbaSprite(
        std::uint64_t key,
        std::uint32_t texW,
        std::uint32_t texH,
        float u0,
        float v0,
        float u1,
        float v1,
        std::vector<std::uint8_t>&& rgba8,
        RasterizedPathMaskEntry& outEntry,
        std::uint64_t groupHash = 0u,
        bool isDynamicSingleSlot = true);

    [[nodiscard]] bool GetOrRasterizePathMask(
        std::uint64_t pathHash,
        std::string_view pathData,
        const Rect& rawBounds,
        std::uint32_t innerW,
        std::uint32_t innerH,
        std::uint32_t padPx,
        RasterizedPathMaskEntry& outEntry);

    [[nodiscard]] bool GetOrRasterizePathStrokeMask(
        std::uint64_t pathHash,
        std::string_view pathData,
        const Rect& rawBounds,
        std::uint32_t innerW,
        std::uint32_t innerH,
        float strokeWidthPx,
        std::uint32_t padPx,
        RasterizedPathMaskEntry& outEntry,
        std::uint8_t startLineCap = 2u,
        std::uint8_t endLineCap = 2u);

    [[nodiscard]] std::size_t PathMaskCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return pathMaskEntries_.size();
    }
    [[nodiscard]] std::size_t PathMaskTotalBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return pathMaskTotalBytes_;
    }
    [[nodiscard]] std::size_t EstimatedMemoryBytes() const noexcept;

    void BeginPathMaskFrame() noexcept;
    void ClearAll() noexcept;

private:
    void EnsureFontsInitialized() const;
    void EnsureImagesInitialized() const;
    [[nodiscard]] bool StoreOrLookupPathMaskLocked(
        std::uint64_t key,
        std::uint64_t groupHash,
        std::uint32_t texW,
        std::uint32_t texH,
        float u0,
        float v0,
        float u1,
        float v1,
        std::vector<std::uint8_t>&& rgba8,
        RasterizedPathMaskEntry& outEntry,
        bool allowSharedAtlasPack = false,
        bool isPureWhiteAlphaMask = false);

    std::uint16_t fontAtlasSize_ = kDefaultFontAtlasSize;
    mutable std::shared_ptr<FontAtlas> fonts_;
    mutable std::shared_ptr<ImageAtlas> images_;
    GradientBrushRegistry gradientBrushes_;
    IStreamProvider* streamProvider_ = nullptr;
    ITextureProvider* textureProvider_ = nullptr;
    IFontProvider* fontProvider_ = nullptr;
    IAudioProvider* audioProvider_ = nullptr;

    mutable std::mutex mutex_;
    std::vector<std::string> assetSearchDirs_;
    std::unordered_map<std::uint64_t, AxbMtsdfPathEntry> mtsdfEntries_;
    std::unordered_map<std::uint64_t, RasterizedPathMaskEntry> pathMaskEntries_;
    std::size_t pathMaskTotalBytes_ = 0u;
    std::uint64_t pathMaskAccessSeq_ = 0u;
    std::uint64_t pathMaskFrameStartSeq_ = 0u;
};

} // namespace aero
