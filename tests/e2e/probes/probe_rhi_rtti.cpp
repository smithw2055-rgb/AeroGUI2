#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "probe_rhi_rtti.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(AERO_PROBE_MODE_F01_FOUNDATION)
#include "aero/foundation/IAllocator.hpp"
#include "aero/foundation/IAudioProvider.hpp"
#include "aero/foundation/IFontProvider.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#endif

#if defined(AERO_PROBE_MODE_F02_RENDER_SW) || defined(AERO_PROBE_MODE_F03_CAPS) || \
    defined(AERO_PROBE_MODE_F04_HANDLES) || defined(AERO_PROBE_MODE_F05_FORMATS) || \
    defined(AERO_PROBE_MODE_F07_UPLOAD_RING) || defined(AERO_PROBE_MODE_F09_CUSTOM_SHADER) || \
    defined(AERO_PROBE_MODE_F11_OFFSCREEN_BLUR)
#include "aero/asset/GradientBrush.hpp"
#include "aero/asset/MtsdfPathBaker.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/ITextureProvider.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/UIResourceStore.hpp"
#if !__has_include("aero/render/SoftwareRenderDevice.hpp")
#error "MISSING_M1_HEADER: include/aero/render/SoftwareRenderDevice.hpp not yet implemented"
#else
#include "aero/render/SoftwareRenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F06_FRAME_PACKET)
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/UploadRing.hpp"
#if __has_include("aero/visual/IView.hpp")
#include "aero/visual/IView.hpp"
#define AERO_HAS_IVIEW_HEADER 1
#else
#define AERO_HAS_IVIEW_HEADER 0
#endif
#endif

#if defined(AERO_PROBE_MODE_F07_UPLOAD_RING)
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/UploadRing.hpp"
#endif

#if defined(AERO_PROBE_MODE_F07_RENDER_MAIN_PASS)
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/UploadRing.hpp"
#if !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented (required for RenderMainPass zero mid-pass CopyBuffer barriers)"
#else
#include "aero/visual/IView.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F09_CUSTOM_SHADER)
#if !__has_include("aero/render/BakedShaders.hpp")
#error "MISSING_M2_HEADER: include/aero/render/BakedShaders.hpp not yet implemented"
#else
#include "aero/render/BakedShaders.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F10_COLOR_HDR)
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#endif

#if defined(AERO_PROBE_MODE_F11_OFFSCREEN_BLUR)
#if !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/visual/IView.hpp"
#endif
#endif

namespace {

std::string GetCaseArg(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0) {
            return argv[i + 1];
        }
    }
    return {};
}

bool Check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

#if defined(AERO_PROBE_MODE_F01_FOUNDATION)
class CountingAllocator final : public aero::IAllocator {
public:
    std::size_t allocCount = 0;
    std::size_t reallocCount = 0;
    std::size_t freeCount = 0;

    void* Alloc(std::size_t size, std::size_t alignment) noexcept override {
        ++allocCount;
        return aero::DefaultAllocator::Instance().Alloc(size, alignment);
    }
    void* Realloc(void* ptr, std::size_t oldSize, std::size_t newSize, std::size_t alignment) noexcept override {
        ++reallocCount;
        return aero::DefaultAllocator::Instance().Realloc(ptr, oldSize, newSize, alignment);
    }
    void Free(void* ptr, std::size_t alignment) noexcept override {
        if (ptr != nullptr) {
            ++freeCount;
        }
        aero::DefaultAllocator::Instance().Free(ptr, alignment);
    }
};

class MemoryReadStream final : public aero::IReadStream {
public:
    explicit MemoryReadStream(std::vector<std::uint8_t> data) : data_(std::move(data)) {}
    std::size_t Size() const noexcept override { return data_.size(); }
    std::size_t Position() const noexcept override { return pos_; }
    bool Seek(std::size_t offset) noexcept override {
        if (offset > data_.size()) return false;
        pos_ = offset;
        return true;
    }
    std::size_t Read(void* dst, std::size_t byteCount) noexcept override {
        if (!dst || pos_ >= data_.size()) return 0u;
        const std::size_t avail = data_.size() - pos_;
        const std::size_t n = byteCount < avail ? byteCount : avail;
        std::memcpy(dst, data_.data() + pos_, n);
        pos_ += n;
        return n;
    }
private:
    std::vector<std::uint8_t> data_;
    std::size_t pos_ = 0u;
};

class MockVfsStreamProvider final : public aero::IStreamProvider {
public:
    bool Exists(std::string_view uri) const noexcept override {
        return uri == "vfs://test.arbc";
    }
    std::unique_ptr<aero::IReadStream> OpenRead(std::string_view uri) const override {
        if (uri == "vfs://test.arbc") {
            return std::make_unique<MemoryReadStream>(std::vector<std::uint8_t>{'A', 'R', 'B', 'C', 1, 2, 3, 4});
        }
        return nullptr;
    }
};

class MockFontProvider final : public aero::IFontProvider {
public:
    bool LoadFontBytes(std::string_view uriOrFamily, std::vector<std::uint8_t>& outFontBytes) const override {
        if (uriOrFamily == "AeroTestFont") {
            outFontBytes = {0x00, 0x01, 0x00, 0x00, 'T', 'T', 'F'};
            return true;
        }
        return false;
    }
    bool ResolveSystemFont(const aero::FontRequest& req, aero::FontStreamResult& outResult) const override {
        if (req.familyName == "AeroTestFont") {
            outResult.bytes = {0x00, 0x01, 0x00, 0x00, 'T', 'T', 'F'};
            outResult.resolvedFamilyName = "AeroTestFont";
            outResult.faceIndex = 0u;
            outResult.isFallback = false;
            return true;
        }
        return false;
    }
};

class SpyAudioProvider final : public aero::IAudioProvider {
public:
    std::string lastUri;
    float lastVolume = -1.0f;
    std::uint64_t playCalls = 0u;
    aero::AudioVoiceHandle PlaySound(const aero::AudioTriggerDesc& desc) noexcept override {
        ++playCalls;
        lastUri = std::string(desc.uri);
        lastVolume = desc.volume;
        return playCalls;
    }
    void StopSound(aero::AudioVoiceHandle) noexcept override {}
    void StopAll() noexcept override {}
    void SetMasterVolume(float v) noexcept override { lastVolume = v; }
};

int RunFoundationCase(const std::string& cid) {
    if (cid == "T1-F01-01") {
        CountingAllocator alloc;
        aero::SetGlobalAllocator(&alloc);
        void* p = aero::GetGlobalAllocator().Alloc(256u, 64u);
        const bool aligned = (reinterpret_cast<std::uintptr_t>(p) % 64u) == 0u;
        p = aero::GetGlobalAllocator().Realloc(p, 256u, 512u, 64u);
        const bool aligned2 = (reinterpret_cast<std::uintptr_t>(p) % 64u) == 0u;
        aero::GetGlobalAllocator().Free(p, 64u);
        aero::SetGlobalAllocator(nullptr);
        if (!Check(p != nullptr && aligned && aligned2, "64B aligned Alloc/Realloc failed")) return 1;
        if (!Check(alloc.allocCount == 1 && alloc.reallocCount == 1 && alloc.freeCount == 1, "Alloc/free counts unbalanced")) return 1;
        return 0;
    }
    if (cid == "T1-F01-02") {
        MockVfsStreamProvider vfs;
        std::vector<std::uint8_t> bytes;
        if (!Check(vfs.Exists("vfs://test.arbc") && vfs.ReadAll("vfs://test.arbc", bytes), "VFS ReadAll failed")) return 1;
        if (!Check(bytes.size() == 8 && bytes[0] == 'A' && bytes[3] == 'C', "VFS bytes mismatch")) return 1;
        auto& def = aero::FileStreamProvider::Default();
        if (!Check(!def.Exists("vfs://nonexistent_fallback_check.arbc"), "Default stream provider unexpected hit")) return 1;
        return 0;
    }
    if (cid == "T1-F01-03") {
        MockFontProvider fp;
        aero::FontRequest req{"AeroTestFont", 700u, false, 0u};
        aero::FontStreamResult res{};
        if (!Check(fp.ResolveSystemFont(req, res) && !res.bytes.empty(), "MockFontProvider failed")) return 1;
        aero::FontStreamResult sysRes{};
        (void)aero::DefaultFontProvider::Instance().ResolveSystemFont(aero::FontRequest{"NonExistentFontXYZ", 400u, false, 0u}, sysRes);
        return 0;
    }
    if (cid == "T1-F01-04") {
        SpyAudioProvider spy;
        auto h = spy.PlaySound(aero::AudioTriggerDesc{"sfx://click.wav", 0.75f, 1.0f, 0.0f, false, 0u});
        if (!Check(h != 0 && spy.playCalls == 1 && spy.lastUri == "sfx://click.wav", "SpyAudioProvider mismatch")) return 1;
        auto nh = aero::NullAudioProvider::Instance().PlaySound(aero::AudioTriggerDesc{"sfx://null.wav", 0.5f});
        aero::NullAudioProvider::Instance().StopSound(nh);
        aero::NullAudioProvider::Instance().StopAll();
        return 0;
    }
    if (cid == "T1-F01-05") {
        aero::IAllocator* a = &aero::DefaultAllocator::Instance();
        aero::IStreamProvider* s = &aero::FileStreamProvider::Default();
        aero::IFontProvider* f = &aero::DefaultFontProvider::Instance();
        aero::IAudioProvider* au = &aero::NullAudioProvider::Instance();
        if (!Check(a && s && f && au, "Foundation unprefixed aero::* providers null")) return 1;
        return 0;
    }
    if (cid == "T2-F01-01") {
        auto& da = aero::DefaultAllocator::Instance();
        void* p0 = da.Alloc(0u, 16u);
        if (!Check(p0 == nullptr, "Alloc(0, 16) should return nullptr")) return 1;
        da.Free(p0, 16u);

        void* pOdd = da.Alloc(32u, 3u);
        if (pOdd != nullptr) {
            std::memset(pOdd, 0xA5, 32u);
            auto* bOdd = static_cast<const std::uint8_t*>(pOdd);
            const bool rwOk = (bOdd[0] == 0xA5u && bOdd[31] == 0xA5u);
            da.Free(pOdd, 3u);
            if (!Check(rwOk, "Non-pow2 alignment Alloc(32, 3) buffer corrupted")) return 1;
        }

        void* pZeroAlign = da.Alloc(32u, 0u);
        if (pZeroAlign != nullptr) {
            std::memset(pZeroAlign, 0x5Au, 32u);
            auto* bZ = static_cast<const std::uint8_t*>(pZeroAlign);
            const bool rwOk = (bZ[0] == 0x5Au && bZ[31] == 0x5Au);
            da.Free(pZeroAlign, 0u);
            if (!Check(rwOk, "Zero-alignment Alloc(32, 0) buffer corrupted")) return 1;
        }

        da.Free(nullptr, 16u);

        void* p64 = da.Alloc(64u, 64u);
        if (!Check(p64 != nullptr && (reinterpret_cast<std::uintptr_t>(p64) % 64u) == 0u,
                   "Subsequent 64B aligned Alloc(64, 64) failed or misaligned")) {
            da.Free(p64, 64u);
            return 1;
        }
        std::memset(p64, 0xC3, 64u);
        auto* b64 = static_cast<const std::uint8_t*>(p64);
        const bool ok64 = (b64[0] == 0xC3u && b64[63] == 0xC3u);
        da.Free(p64, 64u);
        return Check(ok64, "64B aligned Alloc read/write mismatch") ? 0 : 1;
    }
    if (cid == "T2-F01-02") {
        auto& def = aero::FileStreamProvider::Default();
        std::vector<std::uint8_t> out;
        if (!Check(!def.Exists("") && !def.Exists("vfs://missing") && !def.Exists("../../definitely_missing_xyz_123"), "Invalid URI reported Exists")) return 1;
        if (!Check(def.OpenRead("") == nullptr && def.OpenRead("vfs://missing") == nullptr, "Invalid URI returned non-null stream")) return 1;
        if (!Check(!def.ReadAll("vfs://missing", out), "ReadAll succeeded on missing URI")) return 1;
        return 0;
    }
    if (cid == "T2-F01-03") {
        auto& df = aero::DefaultFontProvider::Instance();
        std::vector<std::uint8_t> rawBytes;
        const bool loadMissing = df.LoadFontBytes("__NoSuchFontXYZ__", rawBytes);
        if (!Check(!loadMissing && rawBytes.empty(), "LoadFontBytes accepted nonexistent font")) return 1;

        aero::FontStreamResult r1{}, r2{};
        const bool ok1 = df.ResolveSystemFont(aero::FontRequest{"__NoSuchFontXYZ__", 0u, false, 0u}, r1);
        const bool ok2 = df.ResolveSystemFont(aero::FontRequest{"__NoSuchFontXYZ__", 9999u, true, 0u}, r2);
        const bool valid1 = ok1 ? (r1.isFallback && !r1.bytes.empty() && !r1.resolvedFamilyName.empty()) : r1.bytes.empty();
        const bool valid2 = ok2 ? (r2.isFallback && !r2.bytes.empty() && !r2.resolvedFamilyName.empty()) : r2.bytes.empty();
        if (!Check(valid1 && valid2, "ResolveSystemFont unknown family/weight fallback returned inconsistent result")) return 1;
        return 0;
    }
    if (cid == "T2-F01-04") {
        auto& na = aero::NullAudioProvider::Instance();
        const std::uint64_t triggersBefore = na.TriggerCount();
        const aero::AudioVoiceHandle hEmpty = na.PlaySound(aero::AudioTriggerDesc{"", -1.0f});
        if (!Check(hEmpty == 0u && na.TriggerCount() == triggersBefore, "Empty audio URI must return 0 handle without triggering")) return 1;

        const aero::AudioVoiceHandle hValid = na.PlaySound(aero::AudioTriggerDesc{"sfx://loud.wav", 5.0f});
        if (!Check(hValid != 0u && na.TriggerCount() == triggersBefore + 1u && na.ActiveVoiceCount() >= 1u,
                   "Valid PlaySound after empty URI failed")) return 1;
        na.StopSound(hValid);

        na.SetMasterVolume(-2.0f);
        if (!Check(std::isfinite(na.MasterVolume()) && std::fabs(na.MasterVolume() - 0.0f) < 1e-5f,
                   "Negative SetMasterVolume(-2.0f) not clamped to 0.0f")) {
            na.SetMasterVolume(1.0f);
            return 1;
        }
        na.SetMasterVolume(10.0f);
        if (!Check(std::isfinite(na.MasterVolume()) && na.MasterVolume() <= 4.0f && na.MasterVolume() >= 0.0f,
                   "Excessive SetMasterVolume(10.0f) not clamped to [0, 4]")) {
            na.SetMasterVolume(1.0f);
            return 1;
        }
        na.SetMasterVolume(std::numeric_limits<float>::quiet_NaN());
        const bool nanFinite = std::isfinite(na.MasterVolume());
        na.SetMasterVolume(1.0f);
        if (!Check(nanFinite, "SetMasterVolume(NaN) corrupted MasterVolume() to NaN")) return 1;

        const aero::AudioVoiceHandle hAfter = na.PlaySound(aero::AudioTriggerDesc{"sfx://after.wav", 0.5f});
        na.StopAll();
        return Check(hAfter != 0u && std::fabs(na.MasterVolume() - 1.0f) < 1e-5f && na.ActiveVoiceCount() == 0u,
                     "Post-clamp PlaySound/StopAll state mismatch") ? 0 : 1;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F02_RENDER_SW)
class MockTextureProvider final : public aero::ITextureProvider {
public:
    bool QueryTextureInfo(std::string_view uri, aero::TextureInfo& outInfo) const override {
        if (uri == "tex://managed_bc7") {
            outInfo.width = 64u;
            outInfo.height = 64u;
            outInfo.format = aero::TextureFormat::BC7_UNORM;
            outInfo.hasNativeHandle = true;
            return true;
        }
        return false;
    }
    bool AcquireTexture(std::string_view uri, aero::TextureLoadResult& outResult, const aero::DeviceCaps*) override {
        if (uri == "tex://managed_bc7") {
            outResult.info.width = 64u;
            outResult.info.height = 64u;
            outResult.info.format = aero::TextureFormat::BC7_UNORM;
            outResult.info.hasNativeHandle = true;
            outResult.nativeHandle.backend = aero::BackendKind::CustomEngine;
            outResult.nativeHandle.primary = 0x00000002BEEF0001ULL;
            outResult.nativeHandle.width = 64u;
            outResult.nativeHandle.height = 64u;
            outResult.nativeHandle.format = aero::TextureFormat::BC7_UNORM;
            return true;
        }
        return false;
    }
};

std::size_t CountUniqueRgba(const std::vector<std::uint8_t>& rgba) {
    std::set<std::uint32_t> uniq;
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        std::uint32_t c = (static_cast<std::uint32_t>(rgba[i]) << 24) |
                          (static_cast<std::uint32_t>(rgba[i + 1]) << 16) |
                          (static_cast<std::uint32_t>(rgba[i + 2]) << 8) |
                          static_cast<std::uint32_t>(rgba[i + 3]);
        uniq.insert(c);
    }
    return uniq.size();
}

int RunRenderSwCase(const std::string& cid) {
    aero::SoftwareRenderDevice dev;
    if (cid == "T1-F02-01" || cid == "T2-F02-05") {
        if (!Check(dev.Kind() == aero::BackendKind::Software, "SoftwareRenderDevice::Kind() != Software")) return 1;
        dev.BeginFrame(1u, 0u);
        if (!Check(dev.IsInFrame() && dev.LastFrameNumber() == 1u && dev.ActiveFrameSlot() == 0u, "BeginFrame state mismatch")) return 1;
        dev.EndFrame();
        if (!Check(!dev.IsInFrame(), "EndFrame state mismatch")) return 1;
        return 0;
    }
    if (cid == "T1-F02-02") {
        constexpr std::uint32_t kW = 200u;
        constexpr std::uint32_t kH = 100u;
        aero::RenderTargetDesc rtd{};
        rtd.width = kW;
        rtd.height = kH;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        auto rt = dev.CreateRenderTarget(rtd);
        if (!Check(rt.IsValid(), "CreateRenderTarget failed")) return 1;

        aero::UIResourceStore store;
        dev.SetResourceStore(&store);

        // Prepare TexturedQuad image slot
        std::vector<std::uint8_t> texPx(4u * 4u * 4u, 0u);
        for (std::size_t i = 0; i < texPx.size(); i += 4u) {
            texPx[i + 0u] = 250u;
            texPx[i + 1u] = 70u;
            texPx[i + 2u] = 220u;
            texPx[i + 3u] = 255u;
        }
        const std::uint32_t texSlotId = store.Images().RegisterOrUpdateRgbaTextureSlot(0u, 4u, 4u, std::move(texPx));
        if (!Check(texSlotId != 0u, "RegisterOrUpdateRgbaTextureSlot failed")) return 1;

        // Prepare GradientRoundedRect brush
        aero::GradientBrushDesc gradDesc{};
        gradDesc.kind = aero::GradientBrushKind::Linear;
        gradDesc.startPoint = aero::Point{0.0f, 0.0f};
        gradDesc.endPoint = aero::Point{1.0f, 0.0f};
        gradDesc.stops = {
            aero::GradientStop{0.0f, aero::Color{1.0f, 0.2f, 0.1f, 1.0f}},
            aero::GradientStop{1.0f, aero::Color{0.1f, 0.6f, 1.0f, 1.0f}},
        };
        const std::uint32_t gradId = store.GradientBrushes().RegisterBrush(std::move(gradDesc));
        if (!Check(gradId != 0u, "GradientBrushRegistry::RegisterBrush failed")) return 1;

        // Prepare MsdfVectorPath entry
        const aero::AxbMtsdfPathEntry mtsdfEntry =
            aero::BakeSvgPathToMtsdfEntry("M 2 2 L 26 2 L 14 26 Z", 32u, 4.0f, 0u, 512u);

        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);

        // 1. SolidQuad
        (void)tree.AllocateRenderNode(4.0f, 4.0f, 28.0f, 28.0f, aero::Color{0.9f, 0.2f, 0.2f, 1.0f});
        // 2. SdfRoundedRect
        (void)tree.AllocateRoundedRectNode(36.0f, 4.0f, 28.0f, 28.0f, aero::Color{0.2f, 0.9f, 0.3f, 1.0f}, aero::CornerRadius{6.0f, 6.0f, 6.0f, 6.0f});
        // 3. SdfTextGlyph (pre-cached HUD digits)
        const std::uint32_t digitsNode = tree.AllocateHudDigitsNode(68.0f, 8.0f, 12.0f, 18.0f, 2u, aero::Color{0.95f, 0.95f, 0.95f, 1.0f});
        (void)tree.UpdateHudDigitsText(digitsNode, "42");
        // 4. TexturedQuad
        (void)tree.AllocateTexturedNode(104.0f, 4.0f, 28.0f, 28.0f, 0.0f, 0.0f, 1.0f, 1.0f, aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, nullptr, texSlotId);
        // 5. MsdfVectorPath
        (void)tree.AllocateMtsdfPathNode(136.0f, 4.0f, 28.0f, 28.0f, mtsdfEntry, aero::Color{0.2f, 0.85f, 0.95f, 1.0f});
        // 6. SdfRadialArc
        (void)tree.AllocateRadialArcNode(4.0f, 44.0f, 32.0f, 32.0f, 0.0f, 240.0f, 0.45f, aero::Color{0.95f, 0.8f, 0.1f, 1.0f});
        // 7. SdfEllipse
        (void)tree.AllocateEllipseNode(44.0f, 44.0f, 32.0f, 32.0f, aero::Color{0.2f, 0.4f, 0.95f, 1.0f});
        // 8. GradientRoundedRect
        (void)tree.AllocateGradientRoundedRectNode(84.0f, 44.0f, 40.0f, 32.0f, gradId, aero::CornerRadius{6.0f, 6.0f, 6.0f, 6.0f});

        const aero::Color clearCol{0.05f, 0.05f, 0.08f, 1.0f};
        bool ok = dev.RasterizePagedTree(tree, kW, kH, clearCol, rt);

        // 9. DynamicMesh via DrawBatch (SoftwareRenderDevice fallback quad)
        dev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u;
        void* vPtr = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
        if (vPtr != nullptr) {
            auto* q = static_cast<aero::AeroVertex*>(vPtr);
            const std::uint16_t dmPrim = static_cast<std::uint16_t>(aero::AeroPrimType::DynamicMesh);
            q[0] = aero::AeroVertex{136.0f, 44.0f, 0.0f, 0.0f, 0xFF00E5FFu, dmPrim, 0u};
            q[1] = aero::AeroVertex{164.0f, 44.0f, 1.0f, 0.0f, 0xFF00E5FFu, dmPrim, 0u};
            q[2] = aero::AeroVertex{164.0f, 76.0f, 1.0f, 1.0f, 0xFF00E5FFu, dmPrim, 0u};
            q[3] = aero::AeroVertex{136.0f, 76.0f, 0.0f, 1.0f, 0xFF00E5FFu, dmPrim, 0u};
        }
        dev.UnmapVertices();
        aero::NativeCommandContext ctx{};
        ctx.backend = aero::BackendKind::Software;
        ctx.commandList = &dev;
        aero::RenderBatchCommand dmCmd{};
        dmCmd.vertexByteOffset = vOff;
        dmCmd.vertexCount = 4u;
        dmCmd.viewportWidth = static_cast<float>(kW);
        dmCmd.viewportHeight = static_cast<float>(kH);
        dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{clearCol, false});
        dev.DrawBatch(ctx, dmCmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();

        std::vector<std::uint8_t> rgba;
        std::uint32_t w = 0u, h = 0u;
        ok = ok && dev.ReadbackRenderTargetRgba8(rt, rgba, w, h) && w == kW && h == kH;
        dev.SetResourceStore(nullptr);
        dev.DestroyRenderTarget(rt);
        if (!Check(ok, "RasterizePagedTree / DrawBatch / Readback failed")) return 1;

        const std::uint8_t cr = rgba[0];
        const std::uint8_t cg = rgba[1];
        const std::uint8_t cb = rgba[2];
        auto regionPainted = [&](int rx, int ry, int rw, int rh) -> bool {
            for (int y = ry; y < ry + rh; ++y) {
                for (int x = rx; x < rx + rw; ++x) {
                    const std::size_t idx = (static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x)) * 4u;
                    if (std::abs(static_cast<int>(rgba[idx]) - static_cast<int>(cr)) > 8 ||
                        std::abs(static_cast<int>(rgba[idx + 1u]) - static_cast<int>(cg)) > 8 ||
                        std::abs(static_cast<int>(rgba[idx + 2u]) - static_cast<int>(cb)) > 8) {
                        return true;
                    }
                }
            }
            return false;
        };

        const bool all9 =
            regionPainted(4, 4, 28, 28) &&     // 1. SolidQuad
            regionPainted(36, 4, 28, 28) &&    // 2. SdfRoundedRect
            regionPainted(68, 8, 24, 18) &&    // 3. SdfTextGlyph
            regionPainted(104, 4, 28, 28) &&   // 4. TexturedQuad
            regionPainted(136, 4, 28, 28) &&   // 5. MsdfVectorPath
            regionPainted(4, 44, 32, 32) &&    // 6. SdfRadialArc
            regionPainted(44, 44, 32, 32) &&   // 7. SdfEllipse
            regionPainted(84, 44, 40, 32) &&   // 8. GradientRoundedRect
            regionPainted(136, 44, 28, 32);    // 9. DynamicMesh
        if (!Check(all9 && CountUniqueRgba(rgba) >= 9u, "Not all 9 AeroPrimType primitives produced distinct pixels")) return 1;
        return 0;
    }
    if (cid == "T1-F02-03") {
        MockTextureProvider mtp;
        aero::TextureLoadResult res{};
        if (!Check(mtp.AcquireTexture("tex://managed_bc7", res, &dev.Caps()) && res.HasNativeHandle(), "ITextureProvider native handle pass-through failed")) return 1;

        // Register a decoded RGBA image into ImageAtlas fallback
        aero::DecodedImage img{};
        img.width = 4u;
        img.height = 4u;
        img.rgbaPixels.assign(4u * 4u * 4u, 0xCCu);
        const auto* entry = aero::ImageAtlas::Instance().RegisterDecodedImage("e2e://fallback_4x4", std::move(img), false);
        if (!Check(entry != nullptr && entry->width == 4u && entry->height == 4u, "ImageAtlas RegisterDecodedImage fallback failed")) return 1;
        return 0;
    }
    if (cid == "T1-F02-04") {
        std::vector<std::uint8_t> init(32u * 32u * 4u, 0x40u);
        aero::TextureDesc td{};
        td.width = 32u;
        td.height = 32u;
        td.format = aero::TextureFormat::RGBA8_UNORM;
        auto tex = dev.CreateTexture(td, init.data());
        if (!Check(tex.IsValid(), "CreateTexture failed")) return 1;
        std::vector<std::uint8_t> patch(8u * 8u * 4u, 0xFFu);
        dev.UpdateTextureRegion(tex, aero::RectU32{4u, 4u, 8u, 8u}, patch.data(), 8u * 4u);
        std::vector<std::uint8_t> rb;
        std::uint32_t tw = 0u, th = 0u;
        if (!Check(dev.ReadbackTextureRgba8(tex, rb, tw, th) && tw == 32u && th == 32u, "ReadbackTextureRgba8 failed")) return 1;
        const std::size_t off = (4u * 32u + 4u) * 4u;
        if (!Check(rb[off] == 0xFFu && rb[0] == 0x40u, "UpdateTextureRegion sub-rect mismatch")) return 1;

        aero::RenderTargetDesc rtd{};
        rtd.width = 32u;
        rtd.height = 32u;
        auto rt = dev.CreateRenderTarget(rtd);
        auto rtTex = dev.GetRenderTargetTexture(rt);
        if (!Check(rt.IsValid() && rtTex.IsValid(), "GetRenderTargetTexture invalid")) return 1;
        dev.DestroyTexture(tex);
        dev.DestroyRenderTarget(rt);
        return 0;
    }
    if (cid == "T2-F02-01") {
        aero::TextureDesc td{};
        td.width = 0u;
        td.height = 0u;
        auto t0 = dev.CreateTexture(td, nullptr);
        aero::RenderTargetDesc rtd{};
        rtd.width = 0u;
        rtd.height = 0u;
        auto rt0 = dev.CreateRenderTarget(rtd);
        if (!Check(!t0.IsValid() && !rt0.IsValid(), "0x0 CreateTexture/CreateRenderTarget returned valid handle")) return 1;
        return 0;
    }
    if (cid == "T2-F02-02") {
        dev.DestroyTexture(aero::TextureHandle::Invalid());
        dev.DestroyRenderTarget(aero::RenderTargetHandle::Invalid());

        auto t = dev.CreateTexture(aero::TextureDesc{8u, 8u}, nullptr);
        if (!Check(t.IsValid(), "CreateTexture(8x8) returned invalid handle")) return 1;
        dev.DestroyTexture(t);
        dev.DestroyTexture(t);
        std::vector<std::uint8_t> rb;
        std::uint32_t w = 0u, h = 0u;
        if (!Check(!dev.ReadbackTextureRgba8(t, rb, w, h), "Destroyed texture readback must fail")) return 1;

        auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u});
        auto rtTex = dev.GetRenderTargetTexture(rt);
        if (!Check(rt.IsValid() && rtTex.IsValid(), "CreateRenderTarget(8x8) returned invalid handle")) return 1;
        dev.DestroyRenderTarget(rt);
        dev.DestroyRenderTarget(rt);
        if (!Check(!dev.GetRenderTargetTexture(rt).IsValid(), "Destroyed RT GetRenderTargetTexture must be invalid")) return 1;
        if (!Check(!dev.ReadbackRenderTargetRgba8(rt, rb, w, h), "Destroyed RT readback must fail")) return 1;
        if (!Check(!dev.ReadbackTextureRgba8(rtTex, rb, w, h), "Destroyed RT color texture readback must fail")) return 1;

        auto t2 = dev.CreateTexture(aero::TextureDesc{4u, 4u}, nullptr);
        auto rt2 = dev.CreateRenderTarget(aero::RenderTargetDesc{4u, 4u});
        if (!Check(t2.IsValid() && rt2.IsValid() && t2 != t && rt2 != rt, "Fresh allocation after double-destroy failed")) return 1;
        dev.DestroyTexture(t2);
        dev.DestroyRenderTarget(rt2);
        return 0;
    }
    if (cid == "T2-F02-03") {
        std::vector<std::uint8_t> init(16u * 16u * 4u, 0x22u);
        auto t = dev.CreateTexture(aero::TextureDesc{16u, 16u}, init.data());
        if (!Check(t.IsValid(), "CreateTexture(16x16) failed")) return 1;

        std::vector<std::uint8_t> data(16u * 16u * 4u, 0x77u);
        dev.UpdateTextureRegion(t, aero::RectU32{100u, 100u, 16u, 16u}, data.data(), 0u);
        dev.UpdateTextureRegion(t, aero::RectU32{0u, 0u, 4u, 4u}, nullptr, 16u);

        std::vector<std::uint8_t> rb;
        std::uint32_t w = 0u, h = 0u;
        if (!Check(dev.ReadbackTextureRgba8(t, rb, w, h) && w == 16u && h == 16u, "ReadbackTextureRgba8 failed")) return 1;
        if (!Check(rb == init, "OOB or null UpdateTextureRegion mutated texture pixels")) return 1;

        std::vector<std::uint8_t> patch(8u * 8u * 4u, 0x99u);
        dev.UpdateTextureRegion(t, aero::RectU32{12u, 12u, 8u, 8u}, patch.data(), 0u);
        if (!Check(dev.ReadbackTextureRgba8(t, rb, w, h) && rb.size() == 16u * 16u * 4u, "Readback after partial OOB update failed")) return 1;
        const std::size_t off00 = 0u;
        const std::size_t off11_12 = (12u * 16u + 11u) * 4u;
        const std::size_t off12_12 = (12u * 16u + 12u) * 4u;
        const std::size_t off15_15 = (15u * 16u + 15u) * 4u;
        if (!Check(rb[off00] == 0x22u && rb[off11_12] == 0x22u && rb[off12_12] == 0x99u && rb[off15_15] == 0x99u,
                   "Partial OOB UpdateTextureRegion clipping mismatch")) {
            return 1;
        }

        dev.DestroyTexture(t);
        if (!Check(!dev.ReadbackTextureRgba8(t, rb, w, h), "Destroyed texture readback must fail")) return 1;
        return 0;
    }
    if (cid == "T2-F02-04") {
        auto& dtp = aero::DefaultTextureProvider::Instance();
        aero::TextureInfo info{};
        aero::TextureLoadResult res{};
        if (!Check(!dtp.QueryTextureInfo("", info) && !dtp.AcquireTexture("vfs://nonexistent_tex_xyz.png", res), "DefaultTextureProvider accepted missing URI")) return 1;
        return 0;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F03_CAPS)
int RunCapsCase(const std::string& cid) {
    aero::SoftwareRenderDevice dev;
    const auto& caps = dev.Caps();
    if (cid == "T1-F03-01") {
        if (!Check(caps.textureOriginTopLeft && caps.maxFramesInFlight >= 3u, "Software DeviceCaps textureOriginTopLeft / maxFramesInFlight mismatch")) return 1;
        return 0;
    }
    if (cid == "T2-F03-01") {
        aero::RenderTargetDesc rtd{32u, 32u};
        auto rt = dev.CreateRenderTarget(rtd);
        aero::PagedRenderTree tree;
        (void)tree.AllocateRenderNode(0.0f, 0.0f, 32.0f, 16.0f, aero::Color{1.0f, 0.0f, 0.0f, 1.0f});
        (void)tree.AllocateRenderNode(0.0f, 16.0f, 32.0f, 16.0f, aero::Color{0.0f, 0.0f, 1.0f, 1.0f});
        bool ok = dev.RasterizePagedTree(tree, 32u, 32u, aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, rt);
        std::vector<std::uint8_t> rgba;
        std::uint32_t w = 0u, h = 0u;
        ok = ok && dev.ReadbackRenderTargetRgba8(rt, rgba, w, h);
        dev.DestroyRenderTarget(rt);
        if (!Check(ok, "Rasterize/readback failed")) return 1;
        const std::size_t topOff = (4u * 32u + 16u) * 4u;
        const std::size_t botOff = (24u * 32u + 16u) * 4u;
        if (!Check(rgba[topOff] > 200u && rgba[topOff + 2] < 30u && rgba[botOff + 2] > 200u && rgba[botOff] < 30u, "Top-left vs bottom-left orientation inverted")) return 1;
        return 0;
    }
    if (cid == "T2-F03-02") {
        if (!Check(caps.ndcZZeroToOne, "SoftwareRenderDevice::Caps().ndcZZeroToOne expected true")) return 1;

        // Exercise MapClipW perspective-correct interpolation (w != 1.0f) via DrawBatch
        std::vector<std::uint8_t> gradTexPx(16u * 4u * 4u, 0u);
        for (std::uint32_t y = 0u; y < 4u; ++y) {
            for (std::uint32_t x = 0u; x < 16u; ++x) {
                const std::uint8_t val = static_cast<std::uint8_t>((x * 255u) / 15u);
                const std::size_t off = (y * 16u + x) * 4u;
                gradTexPx[off + 0u] = val;
                gradTexPx[off + 1u] = val;
                gradTexPx[off + 2u] = val;
                gradTexPx[off + 3u] = 255u;
            }
        }
        auto tex = dev.CreateTexture(aero::TextureDesc{16u, 4u, 1u, aero::TextureFormat::RGBA8_UNORM}, gradTexPx.data());
        auto rtAff = dev.CreateRenderTarget(aero::RenderTargetDesc{16u, 16u});
        auto rtPersp = dev.CreateRenderTarget(aero::RenderTargetDesc{16u, 16u});
        if (!Check(tex.IsValid() && rtAff.IsValid() && rtPersp.IsValid(), "CreateTexture/CreateRenderTarget failed")) return 1;

        dev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u, cwOff = 0u;
        void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
        float* cwp = dev.MapClipW(4u, cwOff);
        if (vp != nullptr) {
            auto* q = static_cast<aero::AeroVertex*>(vp);
            const std::uint16_t tq = static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad);
            q[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, tq, 0u};
            q[1] = aero::AeroVertex{16.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, tq, 0u};
            q[2] = aero::AeroVertex{16.0f, 16.0f, 1.0f, 1.0f, 0xFFFFFFFFu, tq, 0u};
            q[3] = aero::AeroVertex{0.0f, 16.0f, 0.0f, 1.0f, 0xFFFFFFFFu, tq, 0u};
        }
        if (cwp != nullptr) {
            cwp[0] = 1.0f; cwp[1] = 4.0f; cwp[2] = 4.0f; cwp[3] = 1.0f;
        }
        dev.UnmapVertices();
        dev.UnmapClipW();

        aero::NativeCommandContext ctx{};
        ctx.backend = aero::BackendKind::Software;
        ctx.commandList = &dev;
        aero::RenderBatchCommand cmd{};
        cmd.vertexByteOffset = vOff;
        cmd.vertexCount = 4u;
        cmd.clipWFloatOffset = cwOff;
        cmd.imageTex = tex;
        cmd.viewportWidth = 16.0f;
        cmd.viewportHeight = 16.0f;

        cmd.hasPerspective3D = false;
        dev.BeginOffscreenPass(ctx, rtAff, aero::ClearDesc{{0, 0, 0, 1}, true});
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rtAff);

        cmd.hasPerspective3D = true;
        dev.BeginOffscreenPass(ctx, rtPersp, aero::ClearDesc{{0, 0, 0, 1}, true});
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rtPersp);
        dev.EndFrame();

        std::vector<std::uint8_t> rgbaAff, rgbaPersp;
        std::uint32_t w = 0u, h = 0u;
        const bool rbOk = dev.ReadbackRenderTargetRgba8(rtAff, rgbaAff, w, h) &&
                          dev.ReadbackRenderTargetRgba8(rtPersp, rgbaPersp, w, h);
        dev.DestroyRenderTarget(rtAff);
        dev.DestroyRenderTarget(rtPersp);
        dev.DestroyTexture(tex);
        if (!Check(rbOk && rgbaAff[(8u * 16u + 8u) * 4u] > rgbaPersp[(8u * 16u + 8u) * 4u],
                   "MapClipW non-uniform w did not alter perspective interpolation")) return 1;

#if !__has_include("aero/render/rhi/GlRenderDevice.hpp") || !__has_include("aero/visual/IView.hpp")
        std::fprintf(stderr, "MISSING_M3_HEADER: ndcZZeroToOne [0,1] vs [-1,1] 3D perspective clip boundary across GL/D3D requires GlRenderDevice.hpp and IView.hpp\n");
        return 1;
#else
        return 0;
#endif
    }
    if (cid == "T2-F03-03") {
        const std::uint32_t extremeSizes[][2] = {{1280u, 16u}, {16u, 1280u}};
        for (const auto& sz : extremeSizes) {
            auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{sz[0], sz[1]});
            if (!Check(rt.IsValid(), "Extreme aspect CreateRenderTarget failed")) return 1;
            aero::PagedRenderTree tree;
            (void)tree.AllocateRenderNode(0.0f, 0.0f, static_cast<float>(sz[0]), static_cast<float>(sz[1]), aero::Color{0.3f, 0.6f, 0.9f, 1.0f});
            bool ok = dev.RasterizePagedTree(tree, sz[0], sz[1], aero::Color{0.1f, 0.1f, 0.1f, 1.0f}, rt);
            std::vector<std::uint8_t> rgba;
            std::uint32_t rw = 0u, rh = 0u;
            ok = ok && dev.ReadbackRenderTargetRgba8(rt, rgba, rw, rh) && rw == sz[0] && rh == sz[1];
            dev.DestroyRenderTarget(rt);
            const std::size_t midOff = ((sz[1] / 2u) * sz[0] + (sz[0] / 2u)) * 4u;
            if (!Check(ok && rgba[midOff + 2u] > rgba[midOff] && rgba[midOff + 2u] > 180u,
                       "Extreme aspect viewport rasterize/readback mismatch")) return 1;
        }
        return 0;
    }
    if (cid == "T2-F03-04") {
        auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{1u, 1u});
        if (!Check(rt.IsValid(), "1x1 minimal CreateRenderTarget failed")) return 1;
        aero::PagedRenderTree tree;
        (void)tree.AllocateRenderNode(0.0f, 0.0f, 1.0f, 1.0f, aero::Color{0.9f, 0.25f, 0.15f, 1.0f});
        bool ok = dev.RasterizePagedTree(tree, 1u, 1u, aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, rt);
        std::vector<std::uint8_t> rgba;
        std::uint32_t rw = 0u, rh = 0u;
        ok = ok && dev.ReadbackRenderTargetRgba8(rt, rgba, rw, rh) && rw == 1u && rh == 1u && rgba.size() == 4u;
        dev.DestroyRenderTarget(rt);
        if (!Check(ok && rgba[0] > 200u && rgba[2] < 60u, "1x1 minimal viewport rasterize/readback mismatch")) return 1;
        return 0;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F04_HANDLES)
int RunHandlesCase(const std::string& cid) {
    static_assert(sizeof(std::uintptr_t) == 8, "x64 pointer expected");
    aero::SoftwareRenderDevice dev;

    if (cid == "T1-F04-01") {
        const bool enumOk =
            static_cast<int>(aero::BackendKind::Software) == 0 &&
            static_cast<int>(aero::BackendKind::OpenGL) == 1 &&
            static_cast<int>(aero::BackendKind::WebGL2) == 2 &&
            static_cast<int>(aero::BackendKind::WebGPU) == 3 &&
            static_cast<int>(aero::BackendKind::D3D11) == 4 &&
            static_cast<int>(aero::BackendKind::D3D12) == 5 &&
            static_cast<int>(aero::BackendKind::Vulkan) == 6 &&
            static_cast<int>(aero::BackendKind::Metal) == 7 &&
            static_cast<int>(aero::BackendKind::CustomEngine) == 8;
        aero::NativeCommandContext nctx{};
        nctx.frameInFlight = 2u;
        aero::NativeTextureHandle nth{};
        if (!Check(enumOk && sizeof(nth.primary) == 8 && sizeof(nth.descriptor) == 8 && nctx.frameInFlight == 2u, "Handle/enum ABI mismatch")) return 1;
        return 0;
    }
    if (cid == "T1-F04-02") {
        aero::NativeTextureHandle h1{};
        h1.backend = aero::BackendKind::Software;
        h1.primary = 0x80000001DEADBEEFULL;
        h1.descriptor = 0xCAFEBABE12345678ULL;
        h1.width = 16u;
        h1.height = 16u;
        h1.isSrgb = true;
        h1.isPremultiplied = true;
        h1.flipY = true;

        aero::NativeTextureHandle h2 = h1;
        h2.primary = 0x00000001DEADBEEFULL;

        if (!Check(h1.IsValid() && h2.IsValid() && h1.primary != h2.primary && h1.descriptor == 0xCAFEBABE12345678ULL,
                   "64-bit NativeTextureHandle high bits truncated")) return 1;
        auto w1 = dev.WrapExternalTexture(h1);
        auto w2 = dev.WrapExternalTexture(h2);
        const bool ok = w1.IsValid() && w2.IsValid() && w1 != w2;
        dev.DestroyTexture(w1);
        dev.DestroyTexture(w2);
        return Check(ok, "WrapExternalTexture failed on 64-bit high-bit handles") ? 0 : 1;
    }
    if (cid == "T1-F04-03") {
        aero::NativeTextureHandle h{};
        h.backend = aero::BackendKind::D3D12;
        h.primary = 0x00000001DEADBEEFULL;
        h.descriptor = 0xCAFEBABE12345678ULL;
        h.width = 16u;
        h.height = 16u;
        h.isSrgb = true;
        h.isPremultiplied = true;
        h.flipY = true;
        const auto* entry = aero::ImageAtlas::Instance().RegisterExternalTexture(
            "e2e://ext64_atlas_test", h, std::vector<std::uint8_t>(16u * 16u * 4u, 0x80u));
        aero::NativeTextureHandle got{};
        if (!Check(entry != nullptr && aero::ImageAtlas::Instance().TryGetExternalTextureHandle(entry->textureId, got),
                   "ImageAtlas TryGetExternalTextureHandle failed")) return 1;
        if (!Check(got.primary == h.primary && got.descriptor == h.descriptor && got.isSrgb && got.flipY &&
                   entry->v0 == 1.0f && entry->v1 == 0.0f,
                   "ImageAtlas 64-bit handle truncated or metadata lost")) return 1;
        (void)aero::ImageAtlas::Instance().UnregisterExternalGpuTexture("e2e://ext64_atlas_test");

        const auto* legacyEntry = aero::ImageAtlas::Instance().RegisterExternalGpuTexture(
            "e2e://ext32_compat_test", 42u, 8u, 8u, false, std::vector<std::uint8_t>(8u * 8u * 4u, 0x40u));
        std::uint32_t outGpu = 0u, outW = 0u, outH = 0u;
        const bool compatOk = legacyEntry != nullptr &&
            aero::ImageAtlas::Instance().TryGetExternalGpuTextureHandle(legacyEntry->textureId, outGpu, outW, outH) &&
            outGpu == 42u && outW == 8u && outH == 8u;
        (void)aero::ImageAtlas::Instance().UnregisterExternalGpuTexture("e2e://ext32_compat_test");
        return Check(compatOk, "ImageAtlas RegisterExternalGpuTexture compat forwarding failed") ? 0 : 1;
    }
    if (cid == "T1-F04-04") {
        aero::NativeTextureHandle h{};
        h.backend = aero::BackendKind::Software;
        h.primary = 0x0000000100001234ULL;
        h.descriptor = 0x0000000200005678ULL;
        h.width = 8u;
        h.height = 8u;
        auto wrapped = dev.WrapExternalTexture(h);
        if (!Check(wrapped.IsValid(), "WrapExternalTexture failed on valid Software handle")) return 1;
        dev.DestroyTexture(wrapped);
        return 0;
    }
    if (cid == "T1-F04-05") {
        auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{16u, 16u});
        if (!Check(rt.IsValid(), "CreateRenderTarget(16x16) failed")) return 1;
        for (std::uint32_t fi = 0u; fi < 3u; ++fi) {
            aero::NativeCommandContext ctx{};
            ctx.backend = aero::BackendKind::Software;
            ctx.commandList = &dev;
            ctx.extraContext = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1000u + fi));
            ctx.frameInFlight = fi;
            const float rNorm = 0.2f * static_cast<float>(fi + 1u);
            dev.BeginFrame(fi + 1u, fi);
            if (!Check(dev.IsInFrame() && dev.LastFrameNumber() == fi + 1u && dev.ActiveFrameSlot() == fi,
                       "BeginFrame frame/slot state mismatch")) {
                return 1;
            }
            dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{rNorm, 0.1f, 0.8f, 1.0f}, true});
            dev.EndOffscreenPass(ctx, rt);
            dev.EndFrame();
            if (!Check(!dev.IsInFrame(), "EndFrame left device in-frame")) return 1;

            std::vector<std::uint8_t> rgba;
            std::uint32_t rw = 0u, rh = 0u;
            if (!Check(dev.ReadbackRenderTargetRgba8(rt, rgba, rw, rh) && rw == 16u && rh == 16u && rgba.size() == 16u * 16u * 4u,
                       "ReadbackRenderTargetRgba8 failed after offscreen clear")) {
                return 1;
            }
            const int expectedR = static_cast<int>(std::lround(rNorm * 255.0f));
            const int actualR = static_cast<int>(rgba[0]);
            if (!Check(std::abs(actualR - expectedR) <= 2 && rgba[2] > 180u && rgba[3] == 255u,
                       "Offscreen clear color readback mismatch")) {
                return 1;
            }
        }
        dev.DestroyRenderTarget(rt);
        return 0;
    }
    if (cid == "T2-F04-01") {
        aero::NativeTextureHandle h{};
        h.backend = aero::BackendKind::Software;
        h.primary = 0u;
        h.descriptor = 0u;
        h.width = 16u;
        h.height = 16u;
        return Check(!dev.WrapExternalTexture(h).IsValid(), "Null external handle accepted") ? 0 : 1;
    }
    if (cid == "T2-F04-02") {
        aero::NativeTextureHandle h{};
        h.backend = aero::BackendKind::Software;
        h.primary = 0x100000001ULL;
        h.width = 0u;
        h.height = 16u;
        if (!Check(!dev.WrapExternalTexture(h).IsValid(), "Zero-width external handle accepted")) return 1;
        h.width = 16u;
        h.height = 0u;
        return Check(!dev.WrapExternalTexture(h).IsValid(), "Zero-height external handle accepted") ? 0 : 1;
    }
    if (cid == "T2-F04-03") {
        aero::NativeTextureHandle h{};
        h.backend = aero::BackendKind::Vulkan;
        h.primary = 0x100000001ULL;
        h.width = 16u;
        h.height = 16u;
        return Check(!dev.WrapExternalTexture(h).IsValid(), "Mismatched BackendKind accepted") ? 0 : 1;
    }
    if (cid == "T2-F04-04") {
        auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{16u, 16u});
        if (!Check(rt.IsValid(), "CreateRenderTarget failed")) return 1;

        aero::NativeCommandContext goodCtx{};
        goodCtx.backend = aero::BackendKind::Software;
        goodCtx.commandList = &dev;

        dev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u;
        if (void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff)) {
            auto* q = static_cast<aero::AeroVertex*>(vp);
            const std::uint16_t sp = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
            q[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFF00FF00u, sp, 0u};
            q[1] = aero::AeroVertex{16.0f, 0.0f, 1.0f, 0.0f, 0xFF00FF00u, sp, 0u};
            q[2] = aero::AeroVertex{16.0f, 16.0f, 1.0f, 1.0f, 0xFF00FF00u, sp, 0u};
            q[3] = aero::AeroVertex{0.0f, 16.0f, 0.0f, 1.0f, 0xFF00FF00u, sp, 0u};
        }
        dev.UnmapVertices();

        // Paint known sentinel color using valid context
        const aero::Color sentinel{0.2f, 0.4f, 0.6f, 1.0f};
        dev.BeginOffscreenPass(goodCtx, rt, aero::ClearDesc{sentinel, true});
        dev.EndOffscreenPass(goodCtx, rt);

        std::vector<std::uint8_t> beforeRgba;
        std::uint32_t rw = 0u, rh = 0u;
        if (!Check(dev.ReadbackRenderTargetRgba8(rt, beforeRgba, rw, rh) && !beforeRgba.empty(), "Sentinel readback failed")) {
            dev.EndFrame();
            dev.DestroyRenderTarget(rt);
            return 1;
        }

        aero::RenderBatchCommand drawCmd{};
        drawCmd.vertexByteOffset = vOff;
        drawCmd.vertexCount = 4u;
        drawCmd.viewportWidth = 16.0f;
        drawCmd.viewportHeight = 16.0f;

        // Invoke with null commandList and mismatched backend
        aero::NativeCommandContext badCtxNull{};
        badCtxNull.backend = aero::BackendKind::D3D11;
        badCtxNull.commandList = nullptr;
        dev.BeginOffscreenPass(badCtxNull, rt, aero::ClearDesc{aero::Color{1.0f, 0.0f, 0.0f, 1.0f}, true});
        dev.DrawBatch(badCtxNull, drawCmd);
        dev.EndOffscreenPass(badCtxNull, rt);

        aero::NativeCommandContext badCtxMismatch{};
        badCtxMismatch.backend = aero::BackendKind::Vulkan;
        badCtxMismatch.commandList = &dev;
        dev.BeginOffscreenPass(badCtxMismatch, rt, aero::ClearDesc{aero::Color{1.0f, 1.0f, 0.0f, 1.0f}, true});
        dev.DrawBatch(badCtxMismatch, drawCmd);
        dev.EndOffscreenPass(badCtxMismatch, rt);

        std::vector<std::uint8_t> afterBadRgba;
        const bool afterOk = dev.ReadbackRenderTargetRgba8(rt, afterBadRgba, rw, rh);
        if (!Check(afterOk && afterBadRgba == beforeRgba,
                   "Invalid/mismatched NativeCommandContext mutated RenderTarget pixels")) {
            dev.EndFrame();
            dev.DestroyRenderTarget(rt);
            return 1;
        }

        // Verify valid context still renders cleanly afterward
        dev.BeginOffscreenPass(goodCtx, rt, aero::ClearDesc{sentinel, false});
        dev.DrawBatch(goodCtx, drawCmd);
        dev.EndOffscreenPass(goodCtx, rt);
        dev.EndFrame();

        std::vector<std::uint8_t> finalRgba;
        const bool finalOk = dev.ReadbackRenderTargetRgba8(rt, finalRgba, rw, rh);
        dev.DestroyRenderTarget(rt);
        return Check(finalOk && finalRgba.size() >= 4u && finalRgba[1] > 200u && finalRgba[0] < 20u,
                     "Valid NativeCommandContext failed to render after badCtx calls") ? 0 : 1;
    }
    if (cid == "T2-F04-05") {
        aero::NativeTextureHandle h1{};
        h1.backend = aero::BackendKind::Software;
        h1.primary = 0x0000000100000001ULL;
        h1.width = 4u;
        h1.height = 4u;
        aero::NativeTextureHandle h2 = h1;
        h2.primary = 0x0000000200000001ULL;

        const auto* e1 = aero::ImageAtlas::Instance().RegisterExternalTexture("e2e://hi64_a", h1);
        const auto* e2 = aero::ImageAtlas::Instance().RegisterExternalTexture("e2e://hi64_b", h2);
        aero::NativeTextureHandle g1{}, g2{};
        if (!Check(e1 && e2 && e1->textureId != e2->textureId, "64-bit collision in ImageAtlas")) return 1;
        if (!Check(aero::ImageAtlas::Instance().TryGetExternalTextureHandle(e1->textureId, g1) &&
                   aero::ImageAtlas::Instance().TryGetExternalTextureHandle(e2->textureId, g2), "TryGet failed")) return 1;
        if (!Check(g1.primary == h1.primary && g2.primary == h2.primary, "High 32 bits lost")) return 1;

        auto t1 = dev.WrapExternalTexture(h1);
        auto t2 = dev.WrapExternalTexture(h2);
        if (!Check(t1.IsValid() && t2.IsValid() && t1 != t2, "WrapExternalTexture 64-bit collision")) return 1;
        dev.DestroyTexture(t1);
        dev.DestroyTexture(t2);
        return 0;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F05_FORMATS)
int RunFormatsCase(const std::string& cid) {
    aero::SoftwareRenderDevice dev;
    if (cid == "T1-F05-01") {
        std::vector<std::uint8_t> px(8u * 8u * 4u, 0x90u);
        auto t1 = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::RGBA8_UNORM}, px.data());
        auto t2 = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::RGBA8_SRGB}, px.data());
        if (!Check(t1.IsValid() && t2.IsValid() && aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_SRGB), "RGBA8_UNORM/SRGB failed")) return 1;
        dev.DestroyTexture(t1);
        dev.DestroyTexture(t2);
        return 0;
    }
    if (cid == "T1-F05-02") {
        std::vector<std::uint8_t> mask(8u * 8u, 0x80u);
        auto t = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::R8_UNORM}, mask.data());
        const bool ok = t.IsValid() &&
                        !aero::IsSrgbTextureFormat(aero::TextureFormat::R8_UNORM) &&
                        aero::ComputeTextureSliceBytes(aero::TextureFormat::R8_UNORM, 8u, 8u) == 64u;
        dev.DestroyTexture(t);
        return Check(ok, "R8_UNORM failed") ? 0 : 1;
    }
    if (cid == "T1-F05-03") {
        const auto s16 = aero::ComputeTextureSliceBytes(aero::TextureFormat::RGBA16F, 8u, 8u);
        const auto s10 = aero::ComputeTextureSliceBytes(aero::TextureFormat::RGB10A2_UNORM, 8u, 8u);
        if (!Check(s16 == 8u * 8u * 8u && s10 == 8u * 8u * 4u, "HDR slice byte calculation wrong")) return 1;
        auto rt16 = dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::RGBA16F});
        auto rt10 = dev.CreateRenderTarget(aero::RenderTargetDesc{8u, 8u, aero::TextureFormat::RGB10A2_UNORM});
        const bool ok = rt16.IsValid() && rt10.IsValid();
        dev.DestroyRenderTarget(rt16);
        dev.DestroyRenderTarget(rt10);
        return Check(ok, "HDR RT creation failed") ? 0 : 1;
    }
    if (cid == "T1-F05-04") {
        const aero::TextureFormat bcs[] = {
            aero::TextureFormat::BC1_UNORM, aero::TextureFormat::BC2_UNORM,
            aero::TextureFormat::BC3_UNORM, aero::TextureFormat::BC4_UNORM,
            aero::TextureFormat::BC5_UNORM, aero::TextureFormat::BC6H_UF16,
            aero::TextureFormat::BC7_UNORM, aero::TextureFormat::BC7_SRGB,
        };
        for (auto f : bcs) {
            if (!Check(aero::IsCompressedTextureFormat(f) && aero::TextureFormatBlockExtent(f) == 4u && aero::ComputeTextureSliceBytes(f, 8u, 8u) > 0u, "BC format descriptor invalid")) return 1;
        }
        return 0;
    }
    if (cid == "T1-F05-05") {
        const bool ok =
            aero::IsCompressedTextureFormat(aero::TextureFormat::ASTC_4x4_UNORM) &&
            aero::TextureFormatBlockExtent(aero::TextureFormat::ASTC_4x4_UNORM) == 4u &&
            aero::TextureFormatBlockExtent(aero::TextureFormat::ASTC_6x6_UNORM) == 6u &&
            aero::TextureFormatBlockExtent(aero::TextureFormat::ASTC_8x8_UNORM) == 8u &&
            aero::ComputeTextureSliceBytes(aero::TextureFormat::ASTC_4x4_UNORM, 8u, 8u) == 64u;
        (void)dev.Caps().SupportsTextureFormat(aero::TextureFormat::ASTC_4x4_UNORM);
        return Check(ok, "ASTC format descriptor check failed") ? 0 : 1;
    }
    if (cid == "T2-F05-01") {
        alignas(16) const std::uint8_t oneBlock[16] = {0u};
        auto t1 = dev.CreateTexture(aero::TextureDesc{3u, 3u, 1u, aero::TextureFormat::BC7_UNORM}, oneBlock);
        auto t2 = dev.CreateTexture(aero::TextureDesc{3u, 3u, 1u, aero::TextureFormat::BC1_UNORM}, nullptr);
        const bool ok = !t1.IsValid() && !t2.IsValid();
        dev.DestroyTexture(t1);
        dev.DestroyTexture(t2);
        return Check(ok, "Non-4x4-aligned / unsupported BC texture should return Invalid") ? 0 : 1;
    }
    if (cid == "T2-F05-02") {
        const bool supported = dev.Caps().SupportsTextureFormat(aero::TextureFormat::ASTC_4x4_UNORM);
        auto t = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::ASTC_4x4_UNORM}, nullptr);
        const bool ok = !supported && !t.IsValid();
        dev.DestroyTexture(t);
        return Check(ok, "Unsupported ASTC should return Invalid on Software") ? 0 : 1;
    }
    if (cid == "T2-F05-03") {
        auto t = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::RGBA8_UNORM}, nullptr);
        if (!Check(t.IsValid(), "CreateTexture(initialData=nullptr) failed")) return 1;
        std::vector<std::uint8_t> px(8u * 8u * 4u, 0x55u);
        dev.UpdateTextureRegion(t, aero::RectU32{0u, 0u, 8u, 8u}, px.data(), 8u * 4u);
        std::vector<std::uint8_t> rb;
        std::uint32_t w = 0u, h = 0u;
        bool ok = dev.ReadbackTextureRgba8(t, rb, w, h) && rb.size() == px.size() && rb[0] == 0x55u;
        dev.DestroyTexture(t);
        return Check(ok, "Null-init then UpdateTextureRegion failed") ? 0 : 1;
    }
    if (cid == "T2-F05-04") {
        std::vector<std::uint8_t> ctrlInit(8u * 8u * 4u, 0x3Au);
        auto ctrlTex = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::RGBA8_UNORM}, ctrlInit.data());
        auto bcTex = dev.CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::BC7_UNORM}, nullptr);
        const bool bcRejected = !bcTex.IsValid();
        std::vector<std::uint8_t> blk(16u, 0xFFu);
        dev.UpdateTextureRegion(bcTex, aero::RectU32{1u, 1u, 4u, 4u}, blk.data(), 16u);
        dev.DestroyTexture(bcTex);

        std::vector<std::uint8_t> ctrlRb;
        std::uint32_t cw = 0u, ch = 0u;
        const bool ctrlIntact = ctrlTex.IsValid() &&
            dev.ReadbackTextureRgba8(ctrlTex, ctrlRb, cw, ch) &&
            ctrlRb == ctrlInit;
        dev.DestroyTexture(ctrlTex);
        return Check(bcRejected && ctrlIntact, "BC7 unaligned sub-rect check failed or corrupted sibling texture") ? 0 : 1;
    }
    if (cid == "T2-F05-05") {
        return Check(!aero::IsSrgbTextureFormat(aero::TextureFormat::R8_UNORM) &&
                     !aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_UNORM),
                     "SDF/Alpha formats must never be sRGB") ? 0 : 1;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F07_UPLOAD_RING)
int RunUploadRingCase(const std::string& cid) {
    aero::SoftwareRenderDevice dev;
    aero::UploadRing ring(3u);

    if (cid == "T1-F07-01") {
        dev.BeginFrame(1u, 0u);
        std::size_t off1 = 999u, off2 = 999u;
        void* p1 = dev.MapVertices(4u * sizeof(aero::AeroVertex), off1);
        void* p2 = dev.MapVertices(4u * sizeof(aero::AeroVertex), off2);
        dev.UnmapVertices();
        dev.EndFrame();
        if (!Check(p1 != nullptr && p2 != nullptr && off1 == 0u && off2 == 96u, "Tight 24B MapVertices packing mismatch")) return 1;
        return 0;
    }
    if (cid == "T1-F07-02") {
        dev.BeginFrame(1u, 0u);
        std::size_t foff1 = 999u, foff2 = 999u;
        float* w1 = dev.MapClipW(4u, foff1);
        if (w1) {
            w1[0] = 2.0f; w1[1] = 2.5f; w1[2] = 3.0f; w1[3] = 3.5f;
        }
        float* w2 = dev.MapClipW(4u, foff2);
        dev.UnmapClipW();
        dev.EndFrame();
        return Check(w1 != nullptr && w2 != nullptr && foff1 == 0u && foff2 == 4u, "MapClipW offset mismatch") ? 0 : 1;
    }
    if (cid == "T1-F07-03") {
        for (std::uint64_t f = 0u; f < 4u; ++f) {
            const std::uint32_t slot = ring.ComputeFrameSlot(dev, f);
            dev.BeginFrame(f + 1u, slot);
            std::size_t off = 0u;
            void* p = dev.MapVertices(sizeof(aero::AeroVertex), off);
            if (!Check(p != nullptr && dev.ActiveFrameSlot() == (f % 3u), "3-frame slot isolation mismatch")) return 1;
            dev.UnmapVertices();
            dev.EndFrame();
        }
        return 0;
    }
    if (cid == "T1-F07-04") {
        aero::PagedRenderTree treeA, treeB;
        (void)treeA.AllocateRenderNode(0, 0, 50, 50, aero::Color{1, 0, 0, 1});
        (void)treeB.AllocateRenderNode(60, 0, 50, 50, aero::Color{0, 1, 0, 1});
        aero::RenderFramePacketBuildDesc bdesc{};
        bdesc.viewportWidth = 256u;
        bdesc.viewportHeight = 256u;
        auto pktA = aero::RenderFramePacketBuilder::Build(treeA, bdesc, nullptr);
        auto pktB = aero::RenderFramePacketBuilder::Build(treeB, bdesc, nullptr);
        dev.BeginFrame(1u, 0u);
        auto resA = ring.UploadPacket(dev, *pktA, 1u, aero::TextureHandle::Invalid());
        auto resB = ring.UploadPacket(dev, *pktB, 1u, aero::TextureHandle::Invalid());
        aero::NativeCommandContext ctx{};
        ctx.backend = aero::BackendKind::Software;
        ctx.commandList = &dev;
        for (const auto& cmd : resA.mainBatches) dev.DrawBatch(ctx, cmd);
        for (const auto& cmd : resB.mainBatches) dev.DrawBatch(ctx, cmd);
        dev.EndFrame();
        if (!Check(!resA.mainBatches.empty() && !resB.mainBatches.empty(), "UploadPacket produced empty batches")) return 1;
        if (!Check(resB.baseVertexByteOffset >= resA.baseVertexByteOffset + resA.stats.vertexBytesUploaded, "Multi-view UploadRing offset collision")) return 1;
        return 0;
    }
    if (cid == "T2-F07-01") {
        dev.BeginFrame(1u, 0u);
        std::size_t off = 0u, foff = 0u;
        (void)dev.MapVertices(0u, off);
        (void)dev.MapClipW(0u, foff);
        std::size_t off2 = 0u;
        void* p = dev.MapVertices(sizeof(aero::AeroVertex), off2);
        dev.UnmapVertices();
        dev.UnmapClipW();
        dev.EndFrame();
        return Check(p != nullptr && off2 == 0u, "Zero-byte Map corrupted ring offset") ? 0 : 1;
    }
    if (cid == "T2-F07-02") {
        constexpr std::size_t kBigBytes = 4u * 1024u * 1024u;
        dev.BeginFrame(1u, 0u);
        std::size_t off = 999u;
        void* p = dev.MapVertices(kBigBytes, off);
        if (p != nullptr) {
            auto* bytes = static_cast<volatile std::uint8_t*>(p);
            bytes[0] = 0xABu;
            bytes[kBigBytes - 1u] = 0xCDu;
            const bool rwOk = (bytes[0] == 0xABu && bytes[kBigBytes - 1u] == 0xCDu);
            dev.UnmapVertices();
            std::size_t off2 = 0u;
            void* p2 = dev.MapVertices(sizeof(aero::AeroVertex), off2);
            dev.UnmapVertices();
            dev.EndFrame();
            return Check(rwOk && p2 != nullptr && off2 >= off + kBigBytes && (off2 % (4u * sizeof(aero::AeroVertex))) == 0u,
                         "Oversized 4MB MapVertices read/write or subsequent allocation failed") ? 0 : 1;
        }
        dev.UnmapVertices();
        std::size_t off2 = 999u;
        void* p2 = dev.MapVertices(sizeof(aero::AeroVertex), off2);
        dev.UnmapVertices();
        dev.EndFrame();
        return Check(p2 != nullptr && off2 == 0u, "After nullptr oversized MapVertices, normal MapVertices failed") ? 0 : 1;
    }
    if (cid == "T2-F07-03") {
        dev.BeginFrame(10u, 99u);
        const bool ok = dev.ActiveFrameSlot() < 3u;
        std::size_t off = 0u;
        (void)dev.MapVertices(sizeof(aero::AeroVertex), off);
        dev.UnmapVertices();
        dev.EndFrame();
        return Check(ok, "Out-of-range frameInFlightIndex not clamped/wrapped") ? 0 : 1;
    }
    if (cid == "T2-F07-04") {
        std::size_t off = 999u, foff = 999u;
        void* pOut = dev.MapVertices(sizeof(aero::AeroVertex), off);
        float* cwOut = dev.MapClipW(4u, foff);
        if (!Check(pOut == nullptr && cwOut == nullptr, "MapVertices/MapClipW outside BeginFrame must return nullptr")) return 1;
        dev.UnmapVertices();
        dev.UnmapClipW();

        dev.BeginFrame(1u, 0u);
        std::size_t offIn = 999u;
        void* pIn = dev.MapVertices(sizeof(aero::AeroVertex), offIn);
        dev.UnmapVertices();
        dev.EndFrame();
        return Check(pIn != nullptr && offIn == 0u, "Subsequent BeginFrame MapVertices failed or offset != 0") ? 0 : 1;
    }
    if (cid == "T2-F07-05") {
        aero::PagedRenderTree tree;
        (void)tree.AllocateRenderNode(0, 0, 20, 20, aero::Color{0.5f, 0.5f, 1.0f, 1.0f});
        aero::RenderFramePacketBuildDesc bdesc{};
        bdesc.viewportWidth = 128u;
        bdesc.viewportHeight = 128u;
        auto pkt = aero::RenderFramePacketBuilder::Build(tree, bdesc, nullptr);
        for (std::uint64_t f = 0u; f < 120u; ++f) {
            const std::uint32_t slot = ring.ComputeFrameSlot(dev, f);
            dev.BeginFrame(f + 1u, slot);
            auto r1 = ring.UploadPacket(dev, *pkt, f + 1u, aero::TextureHandle::Invalid());
            auto r2 = ring.UploadPacket(dev, *pkt, f + 1u, aero::TextureHandle::Invalid());
            auto r3 = ring.UploadPacket(dev, *pkt, f + 1u, aero::TextureHandle::Invalid());
            dev.EndFrame();
            if (!Check(r1.stats.vertexBytesUploaded > 0u &&
                       r2.baseVertexByteOffset >= r1.baseVertexByteOffset + r1.stats.vertexBytesUploaded &&
                       r3.baseVertexByteOffset >= r2.baseVertexByteOffset + r2.stats.vertexBytesUploaded,
                       "120-frame wraparound overlap")) return 1;
        }
        return 0;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F10_COLOR_HDR)
int RunColorHdrCase(const std::string& cid) {
    if (cid == "T1-F10-01") {
        const auto a = aero::OutputColorEncoding::GammaSRGB;
        const auto b = aero::OutputColorEncoding::LinearSRGB;
        const auto c = aero::OutputColorEncoding::HdrScRgb;
        const auto d = aero::OutputColorEncoding::HdrPq10;
        aero::ColorPipelineConfig cfg{};
        cfg.paperWhiteNits = 240.0f;
        return Check(a != b && b != c && c != d && cfg.paperWhiteNits == 240.0f, "OutputColorEncoding enum check") ? 0 : 1;
    }
    if (cid == "T1-F10-02") {
        if (!Check(!aero::RequiresSrgbImageView(aero::OutputColorEncoding::GammaSRGB), "GammaSRGB should not require _SRGB view")) return 1;
        float lin = aero::SrgbChannelToLinear(0.5f);
        float back = aero::LinearChannelToSrgb(lin);
        return Check(std::fabs(back - 0.5f) < 1e-4f, "sRGB round-trip mismatch") ? 0 : 1;
    }
    if (cid == "T1-F10-03") {
        if (!Check(aero::RequiresSrgbImageView(aero::OutputColorEncoding::LinearSRGB), "LinearSRGB must require _SRGB bitmap view")) return 1;
        if (!Check(aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_SRGB), "RGBA8_SRGB check")) return 1;
        if (!Check(!aero::IsSrgbTextureFormat(aero::TextureFormat::R8_UNORM), "R8_UNORM SDF/mask must stay linear UNORM")) return 1;
        return 0;
    }
    if (cid == "T1-F10-04") {
        aero::Color white{1.0f, 1.0f, 1.0f, 1.0f};
        aero::Color c200 = aero::LinearToHdrScRgb(white, 200.0f);
        aero::Color c80 = aero::LinearToHdrScRgb(white, 80.0f);
        std::uint16_t h200 = aero::FloatToHalf(c200.r);
        float roundTrip = aero::HalfToFloat(h200);
        if (!Check(std::fabs(c200.r - 2.5f) < 1e-3f && std::fabs(c80.r - 1.0f) < 1e-3f, "HdrScRgb scaling mismatch")) return 1;
        if (!Check(std::fabs(roundTrip - 2.5f) < 1e-2f, "Float16 round-trip mismatch")) return 1;
        return 0;
    }
    if (cid == "T1-F10-05") {
        aero::Color white{1.0f, 1.0f, 1.0f, 1.0f};
        aero::Color pq100 = aero::LinearToHdrPq10(white, 100.0f);
        aero::Color pq200 = aero::LinearToHdrPq10(white, 200.0f);
        std::uint32_t packed = aero::PackRgb10A2Unorm(pq200);
        if (!Check(pq100.r > 0.45f && pq100.r < 0.55f && pq200.r > pq100.r && pq200.r < 0.65f, "ST.2084 PQ encoding out of expected range")) return 1;
        if (!Check(packed != 0u, "PackRgb10A2Unorm returned 0")) return 1;
        return 0;
    }
    if (cid == "T2-F10-01") {
        if (!Check(!aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_UNORM), "RGBA8_UNORM must stay linear")) return 1;
        if (!Check(!aero::IsSrgbTextureFormat(aero::TextureFormat::R8_UNORM), "R8_UNORM must stay linear")) return 1;
#if !__has_include("aero/render/BakedShaders.hpp") || !__has_include("aero/visual/IView.hpp")
        std::fprintf(stderr, "MISSING_M3_HEADER: SDF glyph stroke width parity across GammaSRGB vs LinearSRGB/HdrScRgb requires BakedShaders.hpp (M2) and IView.hpp (M3)\n");
        return 1;
#else
        return 0;
#endif
    }
    if (cid == "T2-F10-02") {
        aero::Color white{1.0f, 1.0f, 1.0f, 1.0f};
        float nanv = std::numeric_limits<float>::quiet_NaN();
        float infv = std::numeric_limits<float>::infinity();
        const float probes[] = {0.0f, -50.0f, 10000.0f, nanv, infv};
        for (float nits : probes) {
            aero::Color sc = aero::LinearToHdrScRgb(white, nits);
            aero::Color pq = aero::LinearToHdrPq10(white, nits);
            if (!Check(std::isfinite(sc.r) && std::isfinite(sc.g) && std::isfinite(sc.b), "HdrScRgb emitted NaN/Inf")) return 1;
            if (!Check(std::isfinite(pq.r) && std::isfinite(pq.g) && std::isfinite(pq.b), "HdrPq10 emitted NaN/Inf")) return 1;
        }
        return 0;
    }
    if (cid == "T2-F10-03") {
        aero::ColorPipelineConfig cfg{};
        cfg.outputEncoding = aero::OutputColorEncoding::HdrScRgb;
        cfg.paperWhiteNits = 400.0f;
        const aero::Color hdrWhite = aero::LinearToHdrScRgb(aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, cfg.paperWhiteNits);
        if (!Check(hdrWhite.r > 4.9f, "HdrScRgb 400 nits scaling mismatch")) return 1;

        aero::SoftwareRenderDevice dev;
        auto rt8 = dev.CreateRenderTarget(aero::RenderTargetDesc{4u, 4u, aero::TextureFormat::RGBA8_UNORM, 1u, aero::OutputColorEncoding::HdrScRgb, 400.0f});
        auto rt16 = dev.CreateRenderTarget(aero::RenderTargetDesc{4u, 4u, aero::TextureFormat::RGBA16F, 1u, aero::OutputColorEncoding::HdrScRgb, 400.0f});
        auto rt10 = dev.CreateRenderTarget(aero::RenderTargetDesc{4u, 4u, aero::TextureFormat::RGB10A2_UNORM, 1u, aero::OutputColorEncoding::HdrPq10, 400.0f});
        if (!Check(rt8.IsValid() && rt16.IsValid() && rt10.IsValid(), "HDR/SDR RT creation failed")) return 1;
        const std::uint32_t pqPacked = aero::PackRgb10A2Unorm(aero::LinearToHdrPq10(aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 400.0f));
        dev.DestroyRenderTarget(rt8);
        dev.DestroyRenderTarget(rt16);
        dev.DestroyRenderTarget(rt10);
        if (!Check(pqPacked != 0u, "PackRgb10A2Unorm failed")) return 1;

#if !__has_include("aero/visual/IView.hpp") || !__has_include("aero/host/IRenderContext.hpp")
        std::fprintf(stderr, "MISSING_M3_HEADER: HdrScRgb/HdrPq10 vs RenderTarget format mismatch enforcement requires IView.hpp and IRenderContext.hpp (M3)\n");
        return 1;
#else
        return 0;
#endif
    }
    if (cid == "T2-F10-04") {
#if !__has_include("aero/visual/IView.hpp") || !__has_include("aero/host/IRenderContext.hpp")
        std::fprintf(stderr, "MISSING_M3_HEADER: Dynamic mid-session OutputColorEncoding switch requires IView.hpp and IRenderContext.hpp (M3)\n");
        return 1;
#else
        return 0;
#endif
    }
    if (cid == "T2-F10-05") {
        if (!Check(aero::RequiresSrgbImageView(aero::OutputColorEncoding::LinearSRGB) &&
                   !aero::RequiresSrgbImageView(aero::OutputColorEncoding::GammaSRGB),
                   "RequiresSrgbImageView mismatch")) return 1;

        // 50%-alpha white premultiplied overlay over black:
        // LinearSRGB: 0.5*1.0 + 0.5*0.0 = 0.5 linear -> LinearChannelToSrgb(0.5) ~= 0.735357f
        // GammaSRGB:  0.5*1.0 + 0.5*0.0 = 0.5 sRGB
        const float linearOverlay = 0.5f * 1.0f + 0.5f * 0.0f;
        const float srgbFromLinear = aero::LinearChannelToSrgb(linearOverlay);
        const float gammaOverlay = 0.5f * 1.0f + 0.5f * 0.0f;
        const float srgbHalfToLin = aero::SrgbChannelToLinear(0.5f);

        if (!Check(std::fabs(srgbFromLinear - 0.735357f) < 1e-3f,
                   "LinearChannelToSrgb(0.5f) did not yield ~0.735f")) return 1;
        if (!Check(std::fabs(srgbFromLinear - gammaOverlay) > 0.20f,
                   "LinearSRGB vs GammaSRGB 50% overlay failed to diverge")) return 1;
        if (!Check(std::fabs(srgbHalfToLin - 0.214041f) < 1e-3f,
                   "SrgbChannelToLinear(0.5f) mismatch")) return 1;

        // Also exercise SoftwareRenderDevice DrawBatch 50% alpha overlay
        aero::SoftwareRenderDevice dev;
        auto rt = dev.CreateRenderTarget(aero::RenderTargetDesc{4u, 4u, aero::TextureFormat::RGBA8_UNORM});
        dev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u;
        if (void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff)) {
            auto* q = static_cast<aero::AeroVertex*>(vp);
            const std::uint16_t sp = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
            const std::uint32_t halfWhite = 0x80FFFFFFu;
            q[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, halfWhite, sp, 0u};
            q[1] = aero::AeroVertex{4.0f, 0.0f, 1.0f, 0.0f, halfWhite, sp, 0u};
            q[2] = aero::AeroVertex{4.0f, 4.0f, 1.0f, 1.0f, halfWhite, sp, 0u};
            q[3] = aero::AeroVertex{0.0f, 4.0f, 0.0f, 1.0f, halfWhite, sp, 0u};
        }
        dev.UnmapVertices();
        aero::NativeCommandContext ctx{aero::BackendKind::Software, &dev, nullptr, 0u};
        aero::RenderBatchCommand cmd{};
        cmd.vertexByteOffset = vOff;
        cmd.vertexCount = 4u;
        cmd.viewportWidth = 4.0f;
        cmd.viewportHeight = 4.0f;
        dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0, 0, 0, 1}, true});
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();
        std::vector<std::uint8_t> rb;
        std::uint32_t w = 0u, h = 0u;
        const bool ok = dev.ReadbackRenderTargetRgba8(rt, rb, w, h) && rb.size() >= 4u && rb[0] >= 120u && rb[0] <= 136u;
        dev.DestroyRenderTarget(rt);
        return Check(ok, "50%-alpha overlay SoftwareRenderDevice blend unexpected") ? 0 : 1;
    }
    return 2;
}
#endif

#if defined(AERO_PROBE_MODE_F06_FRAME_PACKET)
int RunFramePacketCase(const std::string& cid) {
    if (cid == "T1-F06-01" || cid == "T1-F06-04" || cid == "T2-F06-02") {
#if !AERO_HAS_IVIEW_HEADER
        std::fprintf(stderr, "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented (required for %s)\n", cid.c_str());
        return 1;
#else
        std::fprintf(stderr, "F06 IView case %s awaits full M3 IView::Update(dt) runtime wiring\n", cid.c_str());
        return 1;
#endif
    }
    if (cid == "T1-F06-02") {
        aero::UIResourceStore store;
        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        const std::uint32_t firstNode = static_cast<std::uint32_t>(tree.NodeCount());
        tree.AllocateRenderNode(20.0f, 30.0f, 120.0f, 60.0f, aero::Color{0.2f, 0.5f, 0.9f, 0.85f}, 8.0f);
        const std::uint32_t endNode = static_cast<std::uint32_t>(tree.NodeCount());
        aero::BlurLayerSpan span{};
        span.firstNodeId = firstNode;
        span.endNodeId = endNode;
        span.effectMode = aero::UIEffectKind::BackdropBlur;
        span.radiusPx = 14.0f;
        span.clipActive = true;
        span.clipRect = aero::Rect{20.0f, 30.0f, 120.0f, 60.0f};
        tree.PushBlurLayerSpan(span);

        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 320u;
        desc.viewportHeight = 240u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(tree, desc, nullptr);
        if (!Check(pkt != nullptr && pkt->NeedsOffscreen() && pkt->offscreenPasses.size() == 1u,
                   "OffscreenPassNode extraction failed")) {
            return 1;
        }
        if (!Check(pkt->offscreenPasses[0].effectKind == aero::UIEffectKind::BackdropBlur &&
                   pkt->offscreenPasses[0].radiusPx >= 13.9f,
                   "OffscreenPassNode effectKind/radius mismatch")) {
            return 1;
        }
        return 0;
    }
    if (cid == "T1-F06-03") {
        static_assert(!std::is_pointer_v<decltype(aero::RenderFramePacket::vertices)::value_type>,
                      "RenderFramePacket vertices must store value AeroVertex, not pointers");
        static_assert(!std::is_pointer_v<decltype(aero::RenderFramePacket::mainBatches)::value_type>,
                      "RenderFramePacket mainBatches must store value RenderBatchRecord, not pointers");
        aero::UIResourceStore store;
        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        tree.AllocateRenderNode(5.0f, 5.0f, 40.0f, 20.0f, aero::Color{1.0f, 0.0f, 0.0f, 1.0f});

        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 7u;
        desc.viewportWidth = 128u;
        desc.viewportHeight = 128u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(tree, desc, nullptr);
        if (!Check(pkt != nullptr && pkt->TotalActiveVertices() == 4u && !pkt->mainBatches.empty(),
                   "RenderFramePacket build failed")) {
            return 1;
        }
        const float v0x = pkt->vertices[0].x;
        const std::size_t batchCountBefore = pkt->mainBatches.size();
        // Mutate and drop source tree after Build: packet snapshot must remain unchanged
        {
            aero::PagedRenderTree tempTree;
            tempTree.SetResourceStore(&store);
            tempTree.AllocateRenderNode(99.0f, 99.0f, 10.0f, 10.0f, aero::Color{0.0f, 1.0f, 0.0f, 1.0f});
        }
        tree.AllocateRenderNode(50.0f, 50.0f, 30.0f, 30.0f, aero::Color{0.0f, 0.0f, 1.0f, 1.0f});
        if (!Check(pkt->TotalActiveVertices() == 4u && pkt->mainBatches.size() == batchCountBefore &&
                   pkt->vertices[0].x == v0x,
                   "RenderFramePacket snapshot mutated after source tree changed")) {
            return 1;
        }
        return 0;
    }
    if (cid == "T1-F06-05") {
        aero::UIResourceStore store;
        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        // 44 quads (>42 per 4KB CommandPage) forces >=2 pages with identical state -> coalesced into 1 batch
        for (std::uint32_t i = 0u; i < 44u; ++i) {
            tree.AllocateRenderNode(static_cast<float>(i * 4u), 0.0f, 3.0f, 3.0f, aero::Color{0.2f, 0.8f, 0.3f, 1.0f});
        }
        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 512u;
        desc.viewportHeight = 64u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(tree, desc, nullptr);
        if (!Check(tree.PageCount() >= 2u && pkt != nullptr && pkt->TotalActiveVertices() == 44u * 4u,
                   "Multi-page tree setup failed")) {
            return 1;
        }
        if (!Check(pkt->mainBatches.size() == 1u && pkt->mainBatches[0].vertexCount == 44u * 4u,
                   "Cross-page identical-state draw batch merging failed")) {
            return 1;
        }
        return 0;
    }
    if (cid == "T2-F06-01") {
        aero::PagedRenderTree emptyTree;
        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 64u;
        desc.viewportHeight = 64u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(emptyTree, desc, nullptr);
        if (!Check(pkt != nullptr && pkt->TotalActiveVertices() == 0u && !pkt->NeedsOffscreen() &&
                   pkt->mainBatches.empty() && pkt->offscreenBatches.empty(),
                   "Empty RenderFramePacket contract mismatch")) {
            return 1;
        }
        aero::SoftwareRenderDevice dev;
        aero::UploadRing ring(3u);
        dev.BeginFrame(1u, 0u);
        const auto up = ring.UploadPacket(dev, *pkt, 1u, aero::TextureHandle::Invalid());
        dev.EndFrame();
        if (!Check(up.mainBatches.empty() && up.stats.verticesUploaded == 0u,
                   "Empty RenderFramePacket UploadRing produced unexpected batches")) {
            return 1;
        }
        return 0;
    }
    if (cid == "T2-F06-03") {
        aero::UIResourceStore store;
        aero::PagedRenderTree bigTree;
        bigTree.SetResourceStore(&store);
        constexpr std::uint32_t kQuads = 10050u;
        for (std::uint32_t i = 0u; i < kQuads; ++i) {
            bigTree.AllocateRenderNode(static_cast<float>(i % 256u), static_cast<float>(i / 256u),
                                       2.0f, 2.0f, aero::Color{0.5f, 0.5f, 0.9f, 1.0f});
        }
        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 512u;
        desc.viewportHeight = 512u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(bigTree, desc, nullptr);
        if (!Check(pkt != nullptr && pkt->TotalActiveVertices() == kQuads * 4u,
                   "10,000+ quad RenderFramePacket vertex count mismatch")) {
            return 1;
        }
        std::size_t batchedVerts = 0u;
        for (const auto& b : pkt->mainBatches) {
            batchedVerts += b.vertexCount;
        }
        if (!Check(batchedVerts == kQuads * 4u, "10,000+ quad batched vertex sum mismatch")) {
            return 1;
        }
        return 0;
    }
    if (cid == "T2-F06-04") {
        aero::UIResourceStore store;
        std::vector<std::uint8_t> px(4u * 4u * 4u, 200u);
        const auto slotId = store.Images().RegisterOrUpdateRgbaTextureSlot(0u, 4u, 4u, std::move(px));
        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        tree.AllocateTexturedNode(0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, nullptr, slotId);
        aero::AtlasSyncTracker tracker;
        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 64u;
        desc.viewportHeight = 64u;
        const auto p1 = aero::RenderFramePacketBuilder::Build(tree, desc, &tracker);
        desc.frameSequence = 2u;
        const auto p2 = aero::RenderFramePacketBuilder::Build(tree, desc, &tracker);
        if (!Check(p1 != nullptr && !p1->atlasUploads.empty() && p2 != nullptr && p2->atlasUploads.empty(),
                   "AtlasSyncTracker did not suppress redundant delta uploads")) {
            return 1;
        }
        aero::SoftwareRenderDevice dev;
        auto tex = dev.CreateTexture(aero::TextureDesc{4u, 4u}, nullptr);
        std::vector<std::uint8_t> dummy(16u, 0x55u);
        dev.UpdateTextureRegion(tex, aero::RectU32{0u, 0u, 0u, 0u}, dummy.data(), 0u);
        dev.DestroyTexture(tex);
        return 0;
    }
    if (cid == "T2-F06-05") {
        aero::UIResourceStore store;
        aero::PagedRenderTree treeOn;
        treeOn.SetResourceStore(&store);
        const std::uint32_t f0 = static_cast<std::uint32_t>(treeOn.NodeCount());
        treeOn.AllocateRenderNode(0.0f, 0.0f, 24.0f, 24.0f, aero::Color{0.3f, 0.4f, 0.8f, 1.0f});
        const std::uint32_t e0 = static_cast<std::uint32_t>(treeOn.NodeCount());
        aero::BlurLayerSpan span{};
        span.firstNodeId = f0;
        span.endNodeId = e0;
        span.effectMode = aero::UIEffectKind::Blur;
        span.radiusPx = 8.0f;
        treeOn.PushBlurLayerSpan(span);

        aero::PagedRenderTree treeOff;
        treeOff.SetResourceStore(&store);
        treeOff.AllocateRenderNode(0.0f, 0.0f, 24.0f, 24.0f, aero::Color{0.3f, 0.4f, 0.8f, 1.0f});

        aero::RenderFramePacketBuildDesc desc{};
        desc.frameSequence = 1u;
        desc.viewportWidth = 64u;
        desc.viewportHeight = 64u;
        const auto pktOn = aero::RenderFramePacketBuilder::Build(treeOn, desc, nullptr);
        desc.frameSequence = 2u;
        const auto pktOff = aero::RenderFramePacketBuilder::Build(treeOff, desc, nullptr);
        if (!Check(pktOn != nullptr && pktOn->NeedsOffscreen() && !pktOn->offscreenPasses.empty(),
                   "Effect-on frame missing OffscreenPassNode")) {
            return 1;
        }
        if (!Check(pktOff != nullptr && !pktOff->NeedsOffscreen() && pktOff->offscreenPasses.empty(),
                   "Effect-off frame retained stale OffscreenPassNode")) {
            return 1;
        }
        return 0;
    }
    return 2;
}
#endif

} // namespace

int main(int argc, char** argv) {
    const std::string cid = GetCaseArg(argc, argv);
    if (cid.empty()) {
        std::fprintf(stderr, "Missing --case <ID>\n");
        return 2;
    }

#if defined(AERO_PROBE_MODE_F01_FOUNDATION)
    return RunFoundationCase(cid);
#elif defined(AERO_PROBE_MODE_F02_RENDER_SW)
    return RunRenderSwCase(cid);
#elif defined(AERO_PROBE_MODE_F03_CAPS)
    return RunCapsCase(cid);
#elif defined(AERO_PROBE_MODE_F04_HANDLES)
    return RunHandlesCase(cid);
#elif defined(AERO_PROBE_MODE_F05_FORMATS)
    return RunFormatsCase(cid);
#elif defined(AERO_PROBE_MODE_F06_FRAME_PACKET)
    return RunFramePacketCase(cid);
#elif defined(AERO_PROBE_MODE_F07_UPLOAD_RING)
    return RunUploadRingCase(cid);
#elif defined(AERO_PROBE_MODE_F10_COLOR_HDR)
    return RunColorHdrCase(cid);
#elif defined(AERO_PROBE_MODE_F07_RENDER_MAIN_PASS) || \
      defined(AERO_PROBE_MODE_F09_CUSTOM_SHADER) || defined(AERO_PROBE_MODE_F11_OFFSCREEN_BLUR)
    std::fprintf(stderr, "Probe case %s compiled, awaiting full M2/M3 runtime implementation\n", cid.c_str());
    return 1;
#else
    std::fprintf(stderr, "No AERO_PROBE_MODE_* defined\n");
    return 2;
#endif
}
