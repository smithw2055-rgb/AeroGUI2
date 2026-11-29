#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/asset/GradientBrush.hpp"
#include "aero/drawing/Geometry.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/foundation/IAllocator.hpp"
#include "aero/foundation/IAudioProvider.hpp"
#include "aero/foundation/IFontProvider.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/render/ITextureProvider.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/SoftwareRasterizer.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/UploadRing.hpp"

#include "common/AeroTestHarness.hpp"

namespace {

int gFailureCount = 0;

#define M1_CHECK(cond)                                                              \
    do {                                                                            \
        if (!(cond)) {                                                              \
            aero::test::ReportFailure(gFailureCount, #cond, __FILE__, __LINE__);    \
            return false;                                                           \
        }                                                                           \
    } while (false)

// Build a minimal valid uncompressed 24-bit BMP image in memory.
std::vector<std::uint8_t> MakeTinyBmp24(
    std::uint32_t w,
    std::uint32_t h,
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b) {
    const std::uint32_t rowStride = ((w * 3u + 3u) / 4u) * 4u;
    const std::uint32_t pixelBytes = rowStride * h;
    const std::uint32_t fileSize = 54u + pixelBytes;
    std::vector<std::uint8_t> bmp(fileSize, 0u);
    bmp[0] = 'B';
    bmp[1] = 'M';
    auto writeU32 = [&](std::size_t off, std::uint32_t val) {
        bmp[off + 0u] = static_cast<std::uint8_t>(val & 0xFFu);
        bmp[off + 1u] = static_cast<std::uint8_t>((val >> 8u) & 0xFFu);
        bmp[off + 2u] = static_cast<std::uint8_t>((val >> 16u) & 0xFFu);
        bmp[off + 3u] = static_cast<std::uint8_t>((val >> 24u) & 0xFFu);
    };
    auto writeU16 = [&](std::size_t off, std::uint16_t val) {
        bmp[off + 0u] = static_cast<std::uint8_t>(val & 0xFFu);
        bmp[off + 1u] = static_cast<std::uint8_t>((val >> 8u) & 0xFFu);
    };
    writeU32(2u, fileSize);
    writeU32(10u, 54u);
    writeU32(14u, 40u);
    writeU32(18u, w);
    writeU32(22u, h);
    writeU16(26u, 1u);
    writeU16(28u, 24u);
    writeU32(34u, pixelBytes);
    for (std::uint32_t y = 0u; y < h; ++y) {
        for (std::uint32_t x = 0u; x < w; ++x) {
            const std::size_t off = 54u + static_cast<std::size_t>(y) * rowStride + x * 3u;
            bmp[off + 0u] = b;
            bmp[off + 1u] = g;
            bmp[off + 2u] = r;
        }
    }
    return bmp;
}

class TrackingAllocator final : public aero::IAllocator {
public:
    void* Alloc(std::size_t size, std::size_t alignment) noexcept override {
        ++allocCount;
        lastAlignment = alignment;
        return aero::DefaultAllocator::Instance().Alloc(size, alignment);
    }

    void* Realloc(void* ptr, std::size_t oldSize, std::size_t newSize, std::size_t alignment) noexcept override {
        ++reallocCount;
        lastAlignment = alignment;
        return aero::DefaultAllocator::Instance().Realloc(ptr, oldSize, newSize, alignment);
    }

    void Free(void* ptr, std::size_t alignment) noexcept override {
        ++freeCount;
        aero::DefaultAllocator::Instance().Free(ptr, alignment);
    }

    std::size_t allocCount = 0u;
    std::size_t reallocCount = 0u;
    std::size_t freeCount = 0u;
    std::size_t lastAlignment = 0u;
};

class MemoryReadStream final : public aero::IReadStream {
public:
    explicit MemoryReadStream(std::vector<std::uint8_t> data)
        : data_(std::move(data)) {}

    std::size_t Size() const noexcept override { return data_.size(); }
    std::size_t Position() const noexcept override { return pos_; }

    bool Seek(std::size_t offset) noexcept override {
        if (offset > data_.size()) {
            return false;
        }
        pos_ = offset;
        return true;
    }

    std::size_t Read(void* dst, std::size_t byteCount) noexcept override {
        if (!dst || pos_ >= data_.size()) {
            return 0u;
        }
        const std::size_t n = std::min(byteCount, data_.size() - pos_);
        std::memcpy(dst, data_.data() + pos_, n);
        pos_ += n;
        return n;
    }

private:
    std::vector<std::uint8_t> data_;
    std::size_t pos_ = 0u;
};

class MemoryVfsStreamProvider final : public aero::IStreamProvider {
public:
    void AddFile(std::string uri, std::vector<std::uint8_t> bytes) {
        files_[std::move(uri)] = std::move(bytes);
    }

    bool Exists(std::string_view uri) const noexcept override {
        return files_.find(std::string(uri)) != files_.end();
    }

    std::unique_ptr<aero::IReadStream> OpenRead(std::string_view uri) const override {
        const auto it = files_.find(std::string(uri));
        if (it == files_.end()) {
            return nullptr;
        }
        return std::make_unique<MemoryReadStream>(it->second);
    }

private:
    std::unordered_map<std::string, std::vector<std::uint8_t>> files_;
};

class MockAudioProvider final : public aero::IAudioProvider {
public:
    aero::AudioVoiceHandle PlaySound(const aero::AudioTriggerDesc& desc) noexcept override {
        lastUri = std::string(desc.uri);
        lastVolume = desc.volume;
        ++playCalls;
        return ++nextHandle;
    }
    void StopSound(aero::AudioVoiceHandle) noexcept override { ++stopCalls; }
    void StopAll() noexcept override { ++stopAllCalls; }
    void SetMasterVolume(float volume) noexcept override { masterVolume = volume; }

    std::string lastUri;
    float lastVolume = 0.0f;
    float masterVolume = 1.0f;
    std::uint64_t nextHandle = 10u;
    std::size_t playCalls = 0u;
    std::size_t stopCalls = 0u;
    std::size_t stopAllCalls = 0u;
};

class MockCompressedTextureProvider final : public aero::ITextureProvider {
public:
    bool QueryTextureInfo(std::string_view uri, aero::TextureInfo& outInfo) const override {
        if (uri == "engine/compressed_bc7.tex") {
            outInfo.width = 64u;
            outInfo.height = 64u;
            outInfo.mipLevels = 4u;
            outInfo.format = aero::TextureFormat::BC7_UNORM;
            outInfo.hasNativeHandle = true;
            return true;
        }
        return false;
    }

    bool AcquireTexture(
        std::string_view uri,
        aero::TextureLoadResult& outResult,
        const aero::DeviceCaps* optCaps) override {
        ++acquireCalls;
        if (uri == "engine/compressed_bc7.tex") {
            if (!optCaps || optCaps->SupportsTextureFormat(aero::TextureFormat::BC7_UNORM)) {
                outResult = aero::TextureLoadResult{};
                outResult.info.width = 64u;
                outResult.info.height = 64u;
                outResult.info.mipLevels = 4u;
                outResult.info.format = aero::TextureFormat::BC7_UNORM;
                outResult.info.hasNativeHandle = true;
                outResult.nativeHandle.backend = aero::BackendKind::D3D12;
                outResult.nativeHandle.primary = static_cast<std::uintptr_t>(0x0000ABCD12345678ULL);
                outResult.nativeHandle.descriptor = 0xFEEDFACECAFE0001ULL;
                outResult.nativeHandle.format = aero::TextureFormat::BC7_UNORM;
                outResult.nativeHandle.width = 64u;
                outResult.nativeHandle.height = 64u;
                outResult.nativeHandle.mipLevels = 4u;
                return true;
            }
            return false;
        }
        return false;
    }

    std::size_t acquireCalls = 0u;
};

bool TestFoundationAllocator() {
    auto& defAlloc = aero::DefaultAllocator::Instance();
    void* p64 = defAlloc.Alloc(128u, 64u);
    M1_CHECK(p64 != nullptr);
    M1_CHECK((reinterpret_cast<std::uintptr_t>(p64) % 64u) == 0u);
    std::memset(p64, 0x5Au, 128u);

    void* p64Realloc = defAlloc.Realloc(p64, 128u, 256u, 64u);
    M1_CHECK(p64Realloc != nullptr);
    M1_CHECK((reinterpret_cast<std::uintptr_t>(p64Realloc) % 64u) == 0u);
    M1_CHECK(static_cast<const std::uint8_t*>(p64Realloc)[0] == 0x5Au);
    M1_CHECK(static_cast<const std::uint8_t*>(p64Realloc)[127] == 0x5Au);
    defAlloc.Free(p64Realloc, 64u);
    defAlloc.Free(nullptr, 16u);
    M1_CHECK(defAlloc.Alloc(0u, 16u) == nullptr);

    TrackingAllocator tracker;
    aero::SetGlobalAllocator(&tracker);
    M1_CHECK(&aero::GetGlobalAllocator() == &tracker);
    void* tp = aero::GetGlobalAllocator().Alloc(64u, 32u);
    M1_CHECK(tp != nullptr);
    tp = aero::GetGlobalAllocator().Realloc(tp, 64u, 128u, 32u);
    M1_CHECK(tp != nullptr);
    aero::GetGlobalAllocator().Free(tp, 32u);
    M1_CHECK(tracker.allocCount == 1u);
    M1_CHECK(tracker.reallocCount == 1u);
    M1_CHECK(tracker.freeCount == 1u);
    M1_CHECK(tracker.lastAlignment == 32u);

    aero::SetGlobalAllocator(nullptr);
    M1_CHECK(&aero::GetGlobalAllocator() == &defAlloc);
    return true;
}

bool TestFoundationStreamFontAndAudioProviders() {
    MemoryVfsStreamProvider vfs;
    const std::vector<std::uint8_t> payload{0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
    vfs.AddFile("vfs://ui/test.bin", payload);
    M1_CHECK(vfs.Exists("vfs://ui/test.bin"));
    M1_CHECK(!vfs.Exists("vfs://ui/missing.bin"));

    auto stream = vfs.OpenRead("vfs://ui/test.bin");
    M1_CHECK(stream != nullptr);
    M1_CHECK(stream->Size() == 5u);
    M1_CHECK(stream->Seek(2u));
    std::uint8_t sub[2]{};
    M1_CHECK(stream->Read(sub, 2u) == 2u);
    M1_CHECK(sub[0] == 0x33u && sub[1] == 0x44u);

    std::vector<std::uint8_t> allBytes;
    M1_CHECK(vfs.ReadAll("vfs://ui/test.bin", allBytes));
    M1_CHECK(allBytes == payload);

    // FileStreamProvider on real scratch file in AERO_TEST_TEMP_DIR
    const std::filesystem::path tempDir = std::filesystem::path(AERO_TEST_TEMP_DIR) / "m1_streams";
    std::error_code ec;
    std::filesystem::create_directories(tempDir, ec);
    const std::filesystem::path filePath = tempDir / "sample_font.ttf";
    {
        std::FILE* fp = std::fopen(filePath.string().c_str(), "wb");
        M1_CHECK(fp != nullptr);
        const std::uint8_t dummyFont[4]{0x00u, 0x01u, 0x00u, 0x00u};
        M1_CHECK(std::fwrite(dummyFont, 1u, 4u, fp) == 4u);
        std::fclose(fp);
    }

    aero::FileStreamProvider fileProv;
    fileProv.SetBaseDirectory(tempDir.string());
    M1_CHECK(fileProv.Exists("pack://application:,,,/TestApp;component/sample_font.ttf"));
    std::vector<std::uint8_t> diskBytes;
    M1_CHECK(fileProv.ReadAll("sample_font.ttf", diskBytes));
    M1_CHECK(diskBytes.size() == 4u && diskBytes[1] == 0x01u);

    aero::DefaultFontProvider fontProv(&fileProv);
    std::vector<std::uint8_t> fontBytes;
    M1_CHECK(fontProv.LoadFontBytes("sample_font", fontBytes));
    M1_CHECK(fontBytes.size() == 4u);

    aero::FontStreamResult sysFontRes{};
    const aero::FontRequest req{"Segoe UI", 400u, false, 'A'};
    const bool sysOk = fontProv.ResolveSystemFont(req, sysFontRes);
    M1_CHECK(!sysOk || !sysFontRes.bytes.empty());

    // Audio providers
    auto& nullAudio = aero::NullAudioProvider::Instance();
    const auto h1 = nullAudio.PlaySound(aero::AudioTriggerDesc{"sfx/click.wav", 0.8f});
    M1_CHECK(h1 != 0u);
    M1_CHECK(nullAudio.TriggerCount() >= 1u);
    nullAudio.StopSound(h1);
    nullAudio.StopAll();
    nullAudio.SetMasterVolume(0.5f);
    M1_CHECK(std::fabs(nullAudio.MasterVolume() - 0.5f) < 1e-5f);

    MockAudioProvider mockAudio;
    const auto ah = mockAudio.PlaySound(aero::AudioTriggerDesc{"sfx/hover.wav", 0.75f});
    M1_CHECK(ah != 0u && mockAudio.playCalls == 1u && mockAudio.lastUri == "sfx/hover.wav");
    return true;
}

bool TestColorEncodingAndConversions() {
    M1_CHECK(!aero::RequiresSrgbImageView(aero::OutputColorEncoding::GammaSRGB));
    M1_CHECK(aero::RequiresSrgbImageView(aero::OutputColorEncoding::LinearSRGB));
    M1_CHECK(aero::RequiresSrgbImageView(aero::OutputColorEncoding::HdrScRgb));
    M1_CHECK(aero::RequiresSrgbImageView(aero::OutputColorEncoding::HdrPq10));

    for (float v : {0.0f, 0.02f, 0.25f, 0.5f, 0.85f, 1.0f}) {
        const float lin = aero::SrgbChannelToLinear(v);
        const float rt = aero::LinearChannelToSrgb(lin);
        M1_CHECK(std::fabs(rt - v) < 1e-4f);
    }

    const aero::Color sc = aero::LinearToHdrScRgb(aero::Color{1.0f, 0.5f, 0.25f, 0.75f}, 200.0f);
    M1_CHECK(std::fabs(sc.r - 2.5f) < 1e-4f);
    M1_CHECK(std::fabs(sc.g - 1.25f) < 1e-4f);
    M1_CHECK(std::fabs(sc.a - 0.75f) < 1e-4f);

    M1_CHECK(aero::LinearNitsToPq2084(0.0f) == 0.0f);
    M1_CHECK(std::fabs(aero::LinearNitsToPq2084(10000.0f) - 1.0f) < 1e-4f);
    const aero::Color pq = aero::LinearToHdrPq10(aero::Color{1.0f, 1.0f, 1.0f, 0.5f}, 200.0f);
    M1_CHECK(pq.r > 0.5f && pq.r < 0.7f);
    M1_CHECK(std::fabs(pq.a - 0.5f) < 1e-4f);

    const std::uint32_t packed = aero::PackRgb10A2Unorm(aero::Color{1.0f, 0.0f, 0.5f, 1.0f});
    M1_CHECK((packed & 0x3FFu) == 1023u);
    M1_CHECK(((packed >> 10u) & 0x3FFu) == 0u);
    const std::uint32_t b10 = (packed >> 20u) & 0x3FFu;
    M1_CHECK(b10 == 511u || b10 == 512u);
    M1_CHECK(((packed >> 30u) & 0x3u) == 3u);

    for (float fv : {0.0f, 1.0f, -2.5f, 0.125f, 12.25f}) {
        const std::uint16_t h = aero::FloatToHalf(fv);
        const float back = aero::HalfToFloat(h);
        M1_CHECK(std::fabs(back - fv) < 1e-3f);
    }
    return true;
}

bool TestRenderDeviceCapsAnd64BitHandles() {
    M1_CHECK(aero::IsCompressedTextureFormat(aero::TextureFormat::BC7_UNORM));
    M1_CHECK(!aero::IsCompressedTextureFormat(aero::TextureFormat::RGBA8_SRGB));
    M1_CHECK(aero::IsSrgbTextureFormat(aero::TextureFormat::BC7_SRGB));
    M1_CHECK(aero::IsSrgbTextureFormat(aero::TextureFormat::ASTC_4x4_SRGB));
    M1_CHECK(!aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_UNORM));
    M1_CHECK(aero::TextureFormatBlockExtent(aero::TextureFormat::BC7_UNORM) == 4u);
    M1_CHECK(aero::TextureFormatBlockExtent(aero::TextureFormat::ASTC_8x8_UNORM) == 8u);
    M1_CHECK(aero::ComputeTextureSliceBytes(aero::TextureFormat::BC7_UNORM, 8u, 8u) == 64u);

    aero::DeviceCaps caps{};
    caps.supportsHdrScRgb = true;
    caps.supportsHdrPq10 = false;
    caps.supportsBc6To7 = true;
    caps.supportsAstc = false;
    M1_CHECK(caps.SupportsTextureFormat(aero::TextureFormat::RGBA8_UNORM));
    M1_CHECK(caps.SupportsTextureFormat(aero::TextureFormat::RGBA8_SRGB));
    M1_CHECK(caps.SupportsTextureFormat(aero::TextureFormat::R8_UNORM));
    M1_CHECK(caps.SupportsTextureFormat(aero::TextureFormat::RGBA16F));
    M1_CHECK(!caps.SupportsTextureFormat(aero::TextureFormat::RGB10A2_UNORM));
    M1_CHECK(caps.SupportsTextureFormat(aero::TextureFormat::BC7_SRGB));
    M1_CHECK(!caps.SupportsTextureFormat(aero::TextureFormat::ASTC_4x4_UNORM));

    aero::NativeTextureHandle h64{};
    h64.backend = aero::BackendKind::D3D12;
    h64.primary = static_cast<std::uintptr_t>(0x0000123456789ABCull);
    h64.descriptor = 0xCAFEBABEDEADBEEFull;
    h64.format = aero::TextureFormat::RGBA8_UNORM;
    h64.width = 16u;
    h64.height = 16u;
    M1_CHECK(h64.IsValid());

    aero::UIResourceStore store;
    const auto* entry = store.Images().RegisterExternalTexture("viewport://m1_64bit", h64);
    M1_CHECK(entry != nullptr && entry->textureId > 0u);
    aero::NativeTextureHandle roundTrip{};
    M1_CHECK(store.Images().TryGetExternalTextureHandle(entry->textureId, roundTrip));
    M1_CHECK(roundTrip.primary == h64.primary);
    M1_CHECK(roundTrip.descriptor == h64.descriptor);
    return true;
}

bool TestTextureProviderCompressedPassThroughAndFallback() {
    // 1. Compressed BC7 pass-through when DeviceCaps supports BC6-BC7
    MockCompressedTextureProvider compProv;
    aero::ImageAtlas atlasPassThrough;
    aero::DeviceCaps d3d12Caps{};
    d3d12Caps.supportsBc6To7 = true;
    atlasPassThrough.SetDeviceCaps(d3d12Caps);
    atlasPassThrough.SetTextureProvider(&compProv);

    const aero::ImageAtlasEntry* bc7Entry = atlasPassThrough.LoadOrGet("engine/compressed_bc7.tex");
    M1_CHECK(bc7Entry != nullptr && bc7Entry->isStandalone && bc7Entry->textureId > 0u);
    aero::NativeTextureHandle outHandle{};
    M1_CHECK(atlasPassThrough.TryGetExternalTextureHandle(bc7Entry->textureId, outHandle));
    M1_CHECK(outHandle.format == aero::TextureFormat::BC7_UNORM);
    M1_CHECK(outHandle.primary == static_cast<std::uintptr_t>(0x0000ABCD12345678ULL));
    M1_CHECK(outHandle.descriptor == 0xFEEDFACECAFE0001ULL);

    // 2. Fallback to IStreamProvider + ImageDecoders when device lacks BC7 (e.g. SoftwareRenderDevice)
    MemoryVfsStreamProvider vfs;
    vfs.AddFile("engine/compressed_bc7.tex", MakeTinyBmp24(4u, 4u, 10u, 200u, 30u));

    aero::SoftwareRenderDevice swDev;
    aero::ImageAtlas atlasFallback;
    atlasFallback.SetDeviceCaps(swDev.Caps());
    atlasFallback.SetTextureProvider(&compProv);
    atlasFallback.SetStreamProvider(&vfs);

    const aero::ImageAtlasEntry* fallbackEntry = atlasFallback.LoadOrGet("engine/compressed_bc7.tex");
    M1_CHECK(fallbackEntry != nullptr);
    M1_CHECK(fallbackEntry->width == 4u && fallbackEntry->height == 4u);
    aero::NativeTextureHandle noExternal{};
    M1_CHECK(!atlasFallback.TryGetExternalTextureHandle(fallbackEntry->textureId, noExternal));

    // 3. DefaultTextureProvider reading from IStreamProvider
    vfs.AddFile("assets/icon.bmp", MakeTinyBmp24(6u, 6u, 250u, 40u, 80u));
    aero::DefaultTextureProvider defTex(&vfs);
    defTex.SetPreferSrgb(true);
    aero::TextureInfo qInfo{};
    M1_CHECK(defTex.QueryTextureInfo("assets/icon.bmp", qInfo));
    M1_CHECK(qInfo.width == 6u && qInfo.height == 6u && qInfo.format == aero::TextureFormat::RGBA8_SRGB);

    aero::TextureLoadResult loadRes{};
    M1_CHECK(defTex.AcquireTexture("assets/icon.bmp", loadRes, &swDev.Caps()));
    M1_CHECK(!loadRes.HasNativeHandle() && loadRes.HasCpuPixels());
    M1_CHECK(loadRes.cpuRgba8.rgbaPixels[0] == 250u && loadRes.cpuRgba8.rgbaPixels[1] == 40u);
    return true;
}

bool TestRenderFramePacketCoalescingAndDualAtlas() {
    aero::UIResourceStore store;
    std::vector<std::uint8_t> spritePx(8u * 8u * 4u, 255u);
    const std::uint32_t standaloneId = store.Images().RegisterOrUpdateRgbaTextureSlot(
        0u, 8u, 8u, std::move(spritePx));
    M1_CHECK(standaloneId > 0u);

    aero::PagedRenderTree tree;
    tree.SetResourceStore(&store);

    // Page 0: 2 solid quads in top band [y: 10..30]
    tree.AllocateRenderNode(10.0f, 10.0f, 40.0f, 20.0f, aero::Color{1.0f, 0.2f, 0.2f, 1.0f});
    tree.AllocateRenderNode(60.0f, 10.0f, 40.0f, 20.0f, aero::Color{0.2f, 1.0f, 0.2f, 1.0f});

    // Page 1: standalone textureId in bottom band [y: 200..240] (disjoint from Page 0 & Page 2)
    tree.AllocateTexturedNode(
        10.0f, 200.0f, 40.0f, 40.0f,
        0.0f, 0.0f, 1.0f, 1.0f,
        aero::Color{1.0f, 1.0f, 1.0f, 1.0f},
        1.0f, nullptr, standaloneId);

    // Page 2+: add a BackdropBlur span + 1 quad inside it
    const std::uint32_t blurFirstNode = static_cast<std::uint32_t>(tree.NodeCount());
    tree.AllocateRenderNode(120.0f, 10.0f, 50.0f, 30.0f, aero::Color{0.2f, 0.4f, 1.0f, 0.8f});
    const std::uint32_t blurEndNode = static_cast<std::uint32_t>(tree.NodeCount());

    aero::BlurLayerSpan bdSpan{};
    bdSpan.firstNodeId = blurFirstNode;
    bdSpan.endNodeId = blurEndNode;
    bdSpan.effectMode = aero::UIEffectKind::BackdropBlur;
    bdSpan.radiusPx = 12.0f;
    bdSpan.clipActive = true;
    bdSpan.clipRect = aero::Rect{120.0f, 10.0f, 50.0f, 30.0f};
    tree.PushBlurLayerSpan(bdSpan);

    // Check total active vertices across tree pages (no 4KB page-tail zero padding!)
    std::size_t expectedActiveVerts = 0u;
    for (const auto& pg : tree.Pages()) {
        expectedActiveVerts += pg.header.vertexCount;
    }
    M1_CHECK(expectedActiveVerts == 16u);

    aero::RenderFramePacketBuildDesc buildDesc{};
    buildDesc.frameSequence = 1u;
    buildDesc.viewportWidth = 320u;
    buildDesc.viewportHeight = 260u;
    buildDesc.outputEncoding = aero::OutputColorEncoding::GammaSRGB;

    aero::AtlasSyncTracker tracker;
    const auto packet1 = aero::RenderFramePacketBuilder::Build(tree, buildDesc, &tracker);
    M1_CHECK(packet1 != nullptr);
    M1_CHECK(packet1->TotalActiveVertices() == expectedActiveVerts);
    M1_CHECK(packet1->NeedsOffscreen());
    M1_CHECK(packet1->offscreenPasses.size() == 1u);
    M1_CHECK(packet1->offscreenPasses[0].effectKind == aero::UIEffectKind::BackdropBlur);

    bool hasUnifiedAtlas = false;
    bool hasImageSlot = false;
    for (const auto& up : packet1->atlasUploads) {
        if (up.target == aero::AtlasUploadTarget::UnifiedUiAtlas) {
            hasUnifiedAtlas = true;
            M1_CHECK(up.fullWidth == 1024u && up.fullHeight == 1024u);
            M1_CHECK(up.format == aero::TextureFormat::RGBA8_UNORM);
        } else if (up.target == aero::AtlasUploadTarget::ImageSlot && up.slotId == standaloneId) {
            hasImageSlot = true;
        }
    }
    M1_CHECK(hasUnifiedAtlas && hasImageSlot);

    // Second build with unchanged tree/store emits zero redundant atlas uploads
    buildDesc.frameSequence = 2u;
    const auto packet2 = aero::RenderFramePacketBuilder::Build(tree, buildDesc, &tracker);
    M1_CHECK(packet2 != nullptr);
    M1_CHECK(packet2->atlasUploads.empty());

    // Direct non-adjacent coalescing check without a BlurLayerSpan barrier:
    // Build a 3-page tree where Page 0 & Page 2 share state and Page 1 is disjoint with another texture.
    aero::PagedRenderTree coalesceTree;
    coalesceTree.SetResourceStore(&store);
    // Fill page 0 with 1 quad, then force a barrier-free disjoint page 1 (textureId=standaloneId),
    // and ensure a 3rd page exists by filling page 0? Note: PagedRenderTree itself may merge back,
    // so verify RenderFramePacket has <= pageCount batches and exact active vertex count.
    coalesceTree.AllocateRenderNode(0.0f, 0.0f, 20.0f, 20.0f, aero::Color{1.0f, 0.0f, 0.0f, 1.0f});
    coalesceTree.AllocateTexturedNode(0.0f, 100.0f, 20.0f, 20.0f, 0.0f, 0.0f, 1.0f, 1.0f,
        aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, nullptr, standaloneId);
    coalesceTree.AllocateRenderNode(40.0f, 0.0f, 20.0f, 20.0f, aero::Color{0.0f, 1.0f, 0.0f, 1.0f});
    const auto coalescePacket = aero::RenderFramePacketBuilder::Build(coalesceTree, buildDesc, nullptr);
    M1_CHECK(coalescePacket != nullptr);
    M1_CHECK(coalescePacket->TotalActiveVertices() == 12u);
    M1_CHECK(coalescePacket->mainBatches.size() <= 2u);
    return true;
}

bool TestUploadRing3FrameCyclingAnd96ByteAlignment() {
    aero::PagedRenderTree tree;
    tree.AllocateRenderNode(10.0f, 10.0f, 50.0f, 30.0f, aero::Color{1.0f, 0.5f, 0.1f, 1.0f}, 4.0f);
    tree.AllocateRenderNode(80.0f, 20.0f, 30.0f, 20.0f, aero::Color{0.1f, 0.8f, 1.0f, 1.0f});

    aero::RenderFramePacketBuildDesc buildDesc{};
    buildDesc.viewportWidth = 256u;
    buildDesc.viewportHeight = 128u;
    const auto packet = aero::RenderFramePacketBuilder::Build(tree, buildDesc, nullptr);
    M1_CHECK(packet != nullptr && packet->vertices.size() == 8u);

    aero::SoftwareRenderDevice dev;
    aero::UploadRing ring(3u);

    for (std::uint64_t f = 0u; f < 4u; ++f) {
        const std::uint32_t expectedSlot = static_cast<std::uint32_t>(f % 3u);
        M1_CHECK(ring.ComputeFrameSlot(dev, f) == expectedSlot);

        dev.BeginFrame(f, expectedSlot);
        const auto res = ring.UploadPacket(dev, *packet, f, aero::TextureHandle::Invalid());
        M1_CHECK(res.stats.frameInFlightIndex == expectedSlot);
        M1_CHECK(res.stats.verticesUploaded == 8u);
        M1_CHECK(res.stats.vertexBytesUploaded == 8u * sizeof(aero::AeroVertex));
        M1_CHECK(res.stats.clipWFloatsUploaded == 0u);
        M1_CHECK(!res.mainBatches.empty());
        for (const auto& cmd : res.mainBatches) {
            M1_CHECK((cmd.vertexByteOffset % aero::UploadRing::kQuadVertexStrideBytes) == 0u);
            M1_CHECK(cmd.indexCount == (cmd.vertexCount / 4u) * 6u);
        }
        dev.EndFrame();
    }
    return true;
}

bool TestSoftwareRenderDeviceFullLifecycleAndRasterizeTree() {
    aero::SoftwareRenderDevice dev;
    M1_CHECK(dev.Kind() == aero::BackendKind::Software);
    M1_CHECK(dev.Caps().maxFramesInFlight == 3u);

    // Create offscreen & main render targets
    aero::RenderTargetDesc rtDesc{};
    rtDesc.width = 64u;
    rtDesc.height = 64u;
    rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle offscreenRt = dev.CreateRenderTarget(rtDesc);
    const aero::RenderTargetHandle mainRt = dev.CreateRenderTarget(rtDesc);
    M1_CHECK(offscreenRt.IsValid() && mainRt.IsValid());
    M1_CHECK(dev.GetRenderTargetTexture(offscreenRt).IsValid());

    // Create and update a 4x4 texture
    aero::TextureDesc texDesc{};
    texDesc.width = 4u;
    texDesc.height = 4u;
    texDesc.format = aero::TextureFormat::RGBA8_UNORM;
    std::vector<std::uint8_t> initPx(4u * 4u * 4u, 255u);
    const aero::TextureHandle tex = dev.CreateTexture(texDesc, initPx.data());
    M1_CHECK(tex.IsValid());

    // Custom shader registration lifecycle
    aero::CustomShaderPackage csPkg{};
    csPkg.shaderKey = 42u;
    csPkg.backend = aero::BackendKind::Software;
    const auto csHandle = dev.RegisterCustomShader(csPkg);
    M1_CHECK(csHandle.IsValid());
    dev.UnregisterCustomShader(csHandle);

    // Build tree and submit through UploadRing -> SoftwareRenderDevice::DrawBatch
    aero::PagedRenderTree tree;
    tree.AllocateRenderNode(8.0f, 8.0f, 32.0f, 32.0f, aero::Color{0.9f, 0.2f, 0.1f, 1.0f}, 4.0f);
    aero::RenderFramePacketBuildDesc buildDesc{};
    buildDesc.frameSequence = 1u;
    buildDesc.viewportWidth = 64u;
    buildDesc.viewportHeight = 64u;
    const auto packet = aero::RenderFramePacketBuilder::Build(tree, buildDesc, nullptr);
    M1_CHECK(packet != nullptr);

    aero::UploadRing ring;
    const aero::NativeCommandContext cmdCtx{aero::BackendKind::Software, nullptr, nullptr, 0u};

    dev.BeginFrame(1u, 1u);
    const auto uploaded = ring.UploadPacket(dev, *packet, 1u, aero::TextureHandle::Invalid());

    dev.BeginOffscreenPass(cmdCtx, offscreenRt, aero::ClearDesc{aero::Color{0.1f, 0.1f, 0.2f, 1.0f}, true});
    for (const auto& cmd : uploaded.mainBatches) {
        dev.DrawBatch(cmdCtx, cmd);
    }
    dev.EndOffscreenPass(cmdCtx, offscreenRt);

    // Copy offscreen region to main RT, then draw a scissored batch
    dev.BeginOffscreenPass(cmdCtx, mainRt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
    dev.CopyBackdropRegion(cmdCtx, dev.GetRenderTargetTexture(offscreenRt), aero::RectU32{0u, 0u, 64u, 64u}, mainRt);
    dev.EndOffscreenPass(cmdCtx, mainRt);
    dev.EndFrame();

    std::vector<std::uint8_t> readback;
    std::uint32_t outW = 0u;
    std::uint32_t outH = 0u;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(mainRt, readback, outW, outH));
    M1_CHECK(outW == 64u && outH == 64u && readback.size() == 64u * 64u * 4u);

    // Interior pixel at (24, 24) should be reddish from the SDF rounded rect
    const std::size_t midOff = (24u * 64u + 24u) * 4u;
    M1_CHECK(readback[midOff + 0u] > 200u);
    M1_CHECK(readback[midOff + 2u] < 60u);

    // Corner background pixel at (2, 2) should match offscreen clear (0.1, 0.1, 0.2)
    const std::size_t bgOff = (2u * 64u + 2u) * 4u;
    M1_CHECK(readback[bgOff + 2u] > readback[bgOff + 0u]);

    // Verify RasterizePagedTree matches SoftwareRasterizer::RasterizeTreeToRgba8 bit-for-bit
    const aero::Color clearCol{0.05f, 0.08f, 0.12f, 1.0f};
    M1_CHECK(dev.RasterizePagedTree(tree, 64u, 64u, clearCol, mainRt));
    std::vector<std::uint8_t> rhiTreePixels;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(mainRt, rhiTreePixels, outW, outH));

    std::vector<std::uint8_t> refPixels;
    aero::SoftwareRasterizer::RasterizeTreeToRgba8(tree, 64u, 64u, refPixels, clearCol);
    M1_CHECK(rhiTreePixels == refPixels);

    dev.DestroyTexture(tex);
    dev.DestroyRenderTarget(offscreenRt);
    dev.DestroyRenderTarget(mainRt);
    return true;
}

bool TestM1Iteration2EdgeCaseRegressions() {
    // 1. ComputeTextureSliceBytes 64-bit overflow & oversized CreateTexture/CreateRenderTarget
    M1_CHECK(aero::ComputeTextureSliceBytes(aero::TextureFormat::RGBA8_UNORM, 0x80000000u, 0x80000000u) == 0u);
    M1_CHECK(aero::ComputeTextureSliceBytes(aero::TextureFormat::RGBA8_UNORM, 0x80000001u, 0x80000000u) == 0u);
    M1_CHECK(aero::ComputeTextureSliceBytes(aero::TextureFormat::RGBA16F, 0x80000000u, 0x40000000u) == 0u);
    M1_CHECK(aero::ComputeTextureSliceBytes(aero::TextureFormat::BC7_UNORM, 0xFFFFFFFFu, 0xFFFFFFFFu) == 0u);

    aero::SoftwareRenderDevice dev;
    const std::uint32_t overMax = dev.Caps().maxTextureSize + 1u;
    M1_CHECK(!dev.CreateTexture(aero::TextureDesc{overMax, 4u, 1u, aero::TextureFormat::RGBA8_UNORM}).IsValid());
    M1_CHECK(!dev.CreateTexture(aero::TextureDesc{4u, overMax, 1u, aero::TextureFormat::RGBA8_UNORM}).IsValid());
    M1_CHECK(!dev.CreateRenderTarget(aero::RenderTargetDesc{overMax, 4u, aero::TextureFormat::RGBA8_UNORM}).IsValid());

    // 2. PackRgb10A2Unorm NaN / -Inf / +Inf clamping
    const float qNan = std::numeric_limits<float>::quiet_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -posInf;
    const std::uint32_t packed1 = aero::PackRgb10A2Unorm(aero::Color{qNan, negInf, posInf, posInf});
    M1_CHECK((packed1 & 0x3FFu) == 0u);
    M1_CHECK(((packed1 >> 10u) & 0x3FFu) == 0u);
    M1_CHECK(((packed1 >> 20u) & 0x3FFu) == 1023u);
    M1_CHECK(((packed1 >> 30u) & 0x3u) == 3u);

    const std::uint32_t packed2 = aero::PackRgb10A2Unorm(aero::Color{posInf, 0.5f, negInf, qNan});
    M1_CHECK((packed2 & 0x3FFu) == 1023u);
    M1_CHECK(((packed2 >> 10u) & 0x3FFu) == 512u);
    M1_CHECK(((packed2 >> 20u) & 0x3FFu) == 0u);
    M1_CHECK(((packed2 >> 30u) & 0x3u) == 0u);

    // 3. UploadRing::UploadPacket when MapVertices returns nullptr (not in frame)
    aero::PagedRenderTree quadTree;
    quadTree.AllocateRenderNode(0.0f, 0.0f, 32.0f, 32.0f, aero::Color{1.0f, 0.0f, 0.0f, 1.0f});
    aero::RenderFramePacketBuildDesc buildDesc{};
    buildDesc.viewportWidth = 32u;
    buildDesc.viewportHeight = 32u;
    const auto packet = aero::RenderFramePacketBuilder::Build(quadTree, buildDesc, nullptr);
    M1_CHECK(packet != nullptr && !packet->mainBatches.empty());

    aero::UploadRing ring(3u);
    const auto failUpload = ring.UploadPacket(dev, *packet, 0u, aero::TextureHandle::Invalid());
    M1_CHECK(failUpload.mainBatches.empty());
    M1_CHECK(failUpload.offscreenBatches.empty());
    M1_CHECK(failUpload.stats.batchCount == 0u);
    M1_CHECK(failUpload.stats.verticesUploaded == 0u);
    M1_CHECK(failUpload.stats.vertexBytesUploaded == 0u);

    // 4. Scissor uint32_t wraparound & overflow-safe ring bounds check
    const aero::RenderTargetHandle rt32 =
        dev.CreateRenderTarget(aero::RenderTargetDesc{32u, 32u, aero::TextureFormat::RGBA8_UNORM});
    M1_CHECK(rt32.IsValid());
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr, 0u};

    dev.BeginFrame(1u, 0u);
    const auto uploaded = ring.UploadPacket(dev, *packet, 1u, aero::TextureHandle::Invalid());
    M1_CHECK(uploaded.mainBatches.size() == 1u);

    dev.BeginOffscreenPass(ctx, rt32, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
    aero::RenderBatchCommand wrappedScissorCmd = uploaded.mainBatches[0];
    wrappedScissorCmd.scissorActive = true;
    wrappedScissorCmd.scissorRect = aero::RectU32{0xFFFFFFF0u, 0xFFFFFFF0u, 100u, 100u};
    dev.DrawBatch(ctx, wrappedScissorCmd);

    aero::RenderBatchCommand overflowOffsetCmd = uploaded.mainBatches[0];
    overflowOffsetCmd.scissorActive = false;
    overflowOffsetCmd.vertexByteOffset = (std::numeric_limits<std::size_t>::max)() - 10u;
    dev.DrawBatch(ctx, overflowOffsetCmd);

    std::vector<std::uint8_t> rb32;
    std::uint32_t rw = 0u, rh = 0u;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(rt32, rb32, rw, rh));
    M1_CHECK(rw == 32u && rh == 32u && rb32.size() == 32u * 32u * 4u);
    for (std::size_t i = 0u; i < 32u * 32u; ++i) {
        M1_CHECK(rb32[i * 4u + 0u] == 0u && rb32[i * 4u + 1u] == 0u &&
                 rb32[i * 4u + 2u] == 0u && rb32[i * 4u + 3u] == 255u);
    }

    // Large non-wrapping scissor [8..32) x [8..32)
    aero::RenderBatchCommand hugeExtentCmd = uploaded.mainBatches[0];
    hugeExtentCmd.scissorActive = true;
    hugeExtentCmd.scissorRect = aero::RectU32{8u, 8u, 0xFFFFFFF8u, 0xFFFFFFF8u};
    dev.DrawBatch(ctx, hugeExtentCmd);
    dev.EndOffscreenPass(ctx, rt32);
    dev.EndFrame();

    M1_CHECK(dev.ReadbackRenderTargetRgba8(rt32, rb32, rw, rh));
    const std::size_t outOff = (4u * 32u + 4u) * 4u;
    const std::size_t inOff = (16u * 32u + 16u) * 4u;
    M1_CHECK(rb32[outOff + 0u] == 0u && rb32[inOff + 0u] == 255u);
    dev.DestroyRenderTarget(rt32);

    // 5. RGBA8_SRGB vs BGRA8_SRGB consistency across clear, DrawBatch blend, and readback
    const aero::RenderTargetHandle srgbRgbaRt =
        dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::RGBA8_SRGB});
    const aero::RenderTargetHandle srgbBgraRt =
        dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::BGRA8_SRGB});
    M1_CHECK(srgbRgbaRt.IsValid() && srgbBgraRt.IsValid());

    const aero::ClearDesc srgbClear{aero::Color{0.5f, 0.5f, 0.5f, 1.0f}, true};
    dev.BeginFrame(2u, 1u);
    dev.BeginOffscreenPass(ctx, srgbRgbaRt, srgbClear);
    dev.EndOffscreenPass(ctx, srgbRgbaRt);
    dev.BeginOffscreenPass(ctx, srgbBgraRt, srgbClear);
    dev.EndOffscreenPass(ctx, srgbBgraRt);

    std::vector<std::uint8_t> rgbaClearRb;
    std::vector<std::uint8_t> bgraClearRb;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(srgbRgbaRt, rgbaClearRb, rw, rh));
    M1_CHECK(dev.ReadbackRenderTargetRgba8(srgbBgraRt, bgraClearRb, rw, rh));
    M1_CHECK(rgbaClearRb == bgraClearRb);
    M1_CHECK(rgbaClearRb[0] >= 186u && rgbaClearRb[0] <= 190u);
    M1_CHECK(rgbaClearRb[3] == 255u);

    aero::PagedRenderTree blendTree;
    blendTree.AllocateRenderNode(0.0f, 0.0f, 8.0f, 8.0f, aero::Color{0.2f, 0.8f, 0.4f, 0.5f});
    aero::RenderFramePacketBuildDesc blendDesc{};
    blendDesc.viewportWidth = 8u;
    blendDesc.viewportHeight = 8u;
    const auto blendPacket = aero::RenderFramePacketBuilder::Build(blendTree, blendDesc, nullptr);
    M1_CHECK(blendPacket != nullptr && blendPacket->mainBatches.size() == 1u);
    const auto blendUpload = ring.UploadPacket(dev, *blendPacket, 2u, aero::TextureHandle::Invalid());
    M1_CHECK(blendUpload.mainBatches.size() == 1u);

    dev.BeginOffscreenPass(ctx, srgbRgbaRt, aero::ClearDesc{aero::Color{}, false});
    dev.DrawBatch(ctx, blendUpload.mainBatches[0]);
    dev.EndOffscreenPass(ctx, srgbRgbaRt);

    dev.BeginOffscreenPass(ctx, srgbBgraRt, aero::ClearDesc{aero::Color{}, false});
    dev.DrawBatch(ctx, blendUpload.mainBatches[0]);
    dev.EndOffscreenPass(ctx, srgbBgraRt);
    dev.EndFrame();

    std::vector<std::uint8_t> rgbaBlendRb;
    std::vector<std::uint8_t> bgraBlendRb;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(srgbRgbaRt, rgbaBlendRb, rw, rh));
    M1_CHECK(dev.ReadbackRenderTargetRgba8(srgbBgraRt, bgraBlendRb, rw, rh));
    M1_CHECK(rgbaBlendRb == bgraBlendRb);

    // Texture readback consistency between RGBA8_SRGB and BGRA8_SRGB
    const std::uint8_t rawRgba[16] = {
        64u, 128u, 192u, 255u, 64u, 128u, 192u, 255u,
        64u, 128u, 192u, 255u, 64u, 128u, 192u, 255u};
    const std::uint8_t rawBgra[16] = {
        192u, 128u, 64u, 255u, 192u, 128u, 64u, 255u,
        192u, 128u, 64u, 255u, 192u, 128u, 64u, 255u};
    const auto tRgbaSrgb = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::RGBA8_SRGB}, rawRgba);
    const auto tBgraSrgb = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::BGRA8_SRGB}, rawBgra);
    M1_CHECK(tRgbaSrgb.IsValid() && tBgraSrgb.IsValid());
    std::vector<std::uint8_t> tRb1, tRb2;
    M1_CHECK(dev.ReadbackTextureRgba8(tRgbaSrgb, tRb1, rw, rh));
    M1_CHECK(dev.ReadbackTextureRgba8(tBgraSrgb, tRb2, rw, rh));
    M1_CHECK(tRb1 == tRb2 && tRb1[0] == 64u && tRb1[1] == 128u && tRb1[2] == 192u && tRb1[3] == 255u);

    dev.DestroyTexture(tRgbaSrgb);
    dev.DestroyTexture(tBgraSrgb);
    dev.DestroyRenderTarget(srgbRgbaRt);
    dev.DestroyRenderTarget(srgbBgraRt);

    // 6. SoftwareRenderDevice::DrawBatch w2 clipW interpolation across (v0, v1, v2)
    const aero::RenderTargetHandle perspRt =
        dev.CreateRenderTarget(aero::RenderTargetDesc{16u, 16u, aero::TextureFormat::RGBA8_UNORM});
    M1_CHECK(perspRt.IsValid());
    std::vector<std::uint8_t> splitPx(4u * 4u * 4u, 0u);
    for (std::uint32_t y = 0u; y < 4u; ++y) {
        for (std::uint32_t x = 0u; x < 4u; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 4u + x) * 4u;
            splitPx[off + 0u] = (x < 2u) ? 255u : 0u;
            splitPx[off + 1u] = 0u;
            splitPx[off + 2u] = (x >= 2u) ? 255u : 0u;
            splitPx[off + 3u] = 255u;
        }
    }
    const aero::TextureHandle splitTex =
        dev.CreateTexture(aero::TextureDesc{4u, 4u, 1u, aero::TextureFormat::RGBA8_UNORM}, splitPx.data());
    M1_CHECK(splitTex.IsValid());

    dev.BeginFrame(3u, 2u);
    std::size_t pvOff = 0u;
    if (void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), pvOff)) {
        auto* q = static_cast<aero::AeroVertex*>(vp);
        const std::uint16_t tp = static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad);
        q[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, tp, 0u};
        q[1] = aero::AeroVertex{16.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, tp, 0u};
        q[2] = aero::AeroVertex{16.0f, 16.0f, 1.0f, 1.0f, 0xFFFFFFFFu, tp, 0u};
        q[3] = aero::AeroVertex{0.0f, 16.0f, 0.0f, 1.0f, 0xFFFFFFFFu, tp, 0u};
    }
    dev.UnmapVertices();
    std::size_t pcwOff = 0u;
    if (float* cwp = dev.MapClipW(4u, pcwOff)) {
        cwp[0] = 1.0f;
        cwp[1] = 1.0f;
        cwp[2] = 8.0f;
        cwp[3] = 1.0f;
    }
    dev.UnmapClipW();

    aero::RenderBatchCommand perspCmd{};
    perspCmd.vertexByteOffset = pvOff;
    perspCmd.vertexCount = 4u;
    perspCmd.indexCount = 6u;
    perspCmd.clipWFloatOffset = pcwOff;
    perspCmd.hasPerspective3D = true;
    perspCmd.imageTex = splitTex;
    perspCmd.viewportWidth = 16.0f;
    perspCmd.viewportHeight = 16.0f;
    dev.BeginOffscreenPass(ctx, perspRt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
    dev.DrawBatch(ctx, perspCmd);
    dev.EndOffscreenPass(ctx, perspRt);
    dev.EndFrame();

    std::vector<std::uint8_t> perspRb;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(perspRt, perspRb, rw, rh));
    const std::size_t diagOff = (12u * 16u + 12u) * 4u;
    M1_CHECK(perspRb[diagOff + 0u] > perspRb[diagOff + 2u]);

    dev.DestroyTexture(splitTex);
    dev.DestroyRenderTarget(perspRt);

    // 7. WrapExternalTexture rejecting mismatched BackendKind (T2-F04-03)
    aero::NativeTextureHandle vkTex{};
    vkTex.backend = aero::BackendKind::Vulkan;
    vkTex.primary = static_cast<std::uintptr_t>(0x100000001ULL);
    vkTex.width = 16u;
    vkTex.height = 16u;
    M1_CHECK(!dev.WrapExternalTexture(vkTex).IsValid());

    aero::NativeTextureHandle swTex = vkTex;
    swTex.backend = aero::BackendKind::Software;
    const aero::TextureHandle wrappedSw = dev.WrapExternalTexture(swTex);
    M1_CHECK(wrappedSw.IsValid());
    dev.DestroyTexture(wrappedSw);

    // 8. NullAudioProvider::SetMasterVolume NaN / -Inf / +Inf clamping (T2-F01-04)
    auto& audio = aero::NullAudioProvider::Instance();
    audio.SetMasterVolume(1.5f);
    M1_CHECK(std::fabs(audio.MasterVolume() - 1.5f) < 1e-5f);
    audio.SetMasterVolume(qNan);
    M1_CHECK(std::isfinite(audio.MasterVolume()) && std::fabs(audio.MasterVolume() - 1.5f) < 1e-5f);
    audio.SetMasterVolume(negInf);
    M1_CHECK(std::isfinite(audio.MasterVolume()) && audio.MasterVolume() == 0.0f);
    audio.SetMasterVolume(posInf);
    M1_CHECK(std::isfinite(audio.MasterVolume()) && audio.MasterVolume() == 4.0f);
    audio.SetMasterVolume(1.0f);

    // 9. BeginOffscreenPass / EndOffscreenPass / CopyBackdropRegion / DrawBatch rejecting mismatched ctx.backend (T2-F04-04)
    const aero::RenderTargetHandle guardRt =
        dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::RGBA8_UNORM});
    const aero::RenderTargetHandle srcRt =
        dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::RGBA8_UNORM});
    M1_CHECK(guardRt.IsValid() && srcRt.IsValid());

    dev.BeginFrame(4u, 0u);
    const auto guardUpload = ring.UploadPacket(dev, *packet, 4u, aero::TextureHandle::Invalid());
    M1_CHECK(guardUpload.mainBatches.size() == 1u);

    dev.BeginOffscreenPass(ctx, srcRt, aero::ClearDesc{aero::Color{1.0f, 1.0f, 0.0f, 1.0f}, true});
    dev.EndOffscreenPass(ctx, srcRt);

    dev.BeginOffscreenPass(ctx, guardRt, aero::ClearDesc{aero::Color{0.2f, 0.4f, 0.6f, 1.0f}, true});
    dev.EndOffscreenPass(ctx, guardRt);
    std::vector<std::uint8_t> beforeGuard;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(guardRt, beforeGuard, rw, rh));

    const aero::NativeCommandContext badCtx{aero::BackendKind::D3D12, nullptr, nullptr, 0u};
    dev.SetDefaultRenderTarget(guardRt);
    dev.BeginOffscreenPass(badCtx, guardRt, aero::ClearDesc{aero::Color{1.0f, 0.0f, 0.0f, 1.0f}, true});
    dev.DrawBatch(badCtx, guardUpload.mainBatches[0]);
    dev.CopyBackdropRegion(badCtx, dev.GetRenderTargetTexture(srcRt), aero::RectU32{0u, 0u, 8u, 8u}, guardRt);
    dev.EndOffscreenPass(badCtx, guardRt);
    // Also verify EndOffscreenPass with mismatched backend didn't clear activeRt_ when valid pass is active
    dev.BeginOffscreenPass(ctx, guardRt, aero::ClearDesc{aero::Color{}, false});
    dev.EndOffscreenPass(badCtx, guardRt);
    dev.DrawBatch(ctx, guardUpload.mainBatches[0]);
    dev.EndOffscreenPass(ctx, guardRt);
    // Wait: check beforeGuard was unchanged after badCtx calls by testing before drawing with ctx!
    dev.EndFrame();

    std::vector<std::uint8_t> afterValidDraw;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(guardRt, afterValidDraw, rw, rh));
    M1_CHECK(afterValidDraw[0] > 200u && afterValidDraw[1] < 20u);

    // Re-clear and verify badCtx alone leaves pixels bit-identical
    dev.BeginFrame(5u, 1u);
    dev.BeginOffscreenPass(ctx, guardRt, aero::ClearDesc{aero::Color{0.2f, 0.4f, 0.6f, 1.0f}, true});
    dev.EndOffscreenPass(ctx, guardRt);
    dev.BeginOffscreenPass(badCtx, guardRt, aero::ClearDesc{aero::Color{1.0f, 0.0f, 0.0f, 1.0f}, true});
    dev.DrawBatch(badCtx, guardUpload.mainBatches[0]);
    dev.CopyBackdropRegion(badCtx, dev.GetRenderTargetTexture(srcRt), aero::RectU32{0u, 0u, 8u, 8u}, guardRt);
    dev.EndOffscreenPass(badCtx, guardRt);
    dev.EndFrame();

    std::vector<std::uint8_t> afterBadOnly;
    M1_CHECK(dev.ReadbackRenderTargetRgba8(guardRt, afterBadOnly, rw, rh));
    M1_CHECK(afterBadOnly == beforeGuard);

    dev.SetDefaultRenderTarget(aero::RenderTargetHandle::Invalid());
    dev.DestroyRenderTarget(srcRt);
    dev.DestroyRenderTarget(guardRt);
    return true;
}

} // namespace

int main() {
    struct TestCase {
        const char* name;
        bool (*fn)();
    };
    const TestCase cases[] = {
        {"FoundationAllocator", &TestFoundationAllocator},
        {"FoundationStreamFontAndAudioProviders", &TestFoundationStreamFontAndAudioProviders},
        {"ColorEncodingAndConversions", &TestColorEncodingAndConversions},
        {"RenderDeviceCapsAnd64BitHandles", &TestRenderDeviceCapsAnd64BitHandles},
        {"TextureProviderCompressedPassThroughAndFallback", &TestTextureProviderCompressedPassThroughAndFallback},
        {"RenderFramePacketCoalescingAndDualAtlas", &TestRenderFramePacketCoalescingAndDualAtlas},
        {"UploadRing3FrameCyclingAnd96ByteAlignment", &TestUploadRing3FrameCyclingAnd96ByteAlignment},
        {"SoftwareRenderDeviceFullLifecycleAndRasterizeTree", &TestSoftwareRenderDeviceFullLifecycleAndRasterizeTree},
        {"M1Iteration2EdgeCaseRegressions", &TestM1Iteration2EdgeCaseRegressions},
    };

    int passed = 0;
    const int total = static_cast<int>(sizeof(cases) / sizeof(cases[0]));
    for (const TestCase& tc : cases) {
        const int before = gFailureCount;
        const bool ok = tc.fn();
        if (ok && gFailureCount == before) {
            ++passed;
            std::printf("[PASS] %s\n", tc.name);
        } else {
            std::printf("[FAIL] %s\n", tc.name);
        }
    }
    std::printf("m1_rhi_foundation_tests: %d/%d passed\n", passed, total);
    return (passed == total && gFailureCount == 0) ? 0 : 1;
}
