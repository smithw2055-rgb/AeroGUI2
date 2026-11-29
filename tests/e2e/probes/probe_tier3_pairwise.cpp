#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "probe_tier3_pairwise.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(AERO_PROBE_MODE_T3_M1_RENDER)
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/foundation/IAllocator.hpp"
#include "aero/foundation/IFontProvider.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/render/ITextureProvider.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/UploadRing.hpp"
#endif

#if defined(AERO_PROBE_MODE_T3_M1_DUAL_DOMAIN)
#include "aero/foundation/IAllocator.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/VisualTree.hpp"
#include "realscript/AbiGovernance.h"
#include "realscript/game/GameProductization.h"
#include "realscript/game/GameplayScripting.h"
#endif

#if defined(AERO_PROBE_MODE_T3_M2_BAKED_SHADERS)
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/RenderDevice.hpp"
#if !__has_include("aero/render/BakedShaders.hpp")
#error "MISSING_M2_HEADER: include/aero/render/BakedShaders.hpp not yet implemented"
#else
#include "aero/render/BakedShaders.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M3_IVIEW)
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/UploadRing.hpp"
#if !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/visual/IView.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M3_GL_OFFSCREEN)
#if !__has_include("aero/render/rhi/GlRenderDevice.hpp")
#error "MISSING_M3_HEADER: include/aero/render/rhi/GlRenderDevice.hpp not yet implemented"
#elif !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/render/rhi/GlRenderDevice.hpp"
#include "aero/visual/IView.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M4_D3D12_OFFSCREEN)
#if !__has_include("aero/render/rhi/D3D12RenderDevice.hpp")
#error "MISSING_M4_HEADER: include/aero/render/rhi/D3D12RenderDevice.hpp not yet implemented"
#elif !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#include "aero/visual/IView.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M4_D3D12_EXT)
#if !__has_include("aero/render/rhi/D3D12RenderDevice.hpp")
#error "MISSING_M4_HEADER: include/aero/render/rhi/D3D12RenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M5_VK_EXT)
#if !__has_include("aero/render/rhi/VulkanRenderDevice.hpp")
#error "MISSING_M5_HEADER: include/aero/render/rhi/VulkanRenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/VulkanRenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M6_IVIEW_INPUT)
#include "aero/visual/VisualInputRouter.hpp"
#if !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/visual/IView.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_T3_M6_BRIDGE)
#if !__has_include("aero/bridge/GamePackBridge.hpp")
#error "MISSING_M6_HEADER: include/aero/bridge/GamePackBridge.hpp not yet implemented"
#elif !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/bridge/GamePackBridge.hpp"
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
        std::fprintf(stderr, "ASSERT_FAILED: %s\n", msg);
        return false;
    }
    return true;
}

#if defined(AERO_PROBE_MODE_T3_M1_RENDER) || defined(AERO_PROBE_MODE_T3_M1_DUAL_DOMAIN)
class CountingAllocator final : public aero::IAllocator {
public:
    void* Alloc(std::size_t size, std::size_t alignment) noexcept override {
        ++allocs;
        return aero::DefaultAllocator::Instance().Alloc(size, alignment);
    }
    void* Realloc(void* ptr, std::size_t oldSize, std::size_t newSize, std::size_t alignment) noexcept override {
        ++reallocs;
        return aero::DefaultAllocator::Instance().Realloc(ptr, oldSize, newSize, alignment);
    }
    void Free(void* ptr, std::size_t alignment) noexcept override {
        ++frees;
        aero::DefaultAllocator::Instance().Free(ptr, alignment);
    }
    std::size_t allocs = 0u;
    std::size_t reallocs = 0u;
    std::size_t frees = 0u;
};

struct GlobalAllocatorGuard {
    explicit GlobalAllocatorGuard(aero::IAllocator* a) noexcept {
        aero::SetGlobalAllocator(a);
    }
    ~GlobalAllocatorGuard() {
        aero::SetGlobalAllocator(nullptr);
    }
};
#endif

#if defined(AERO_PROBE_MODE_T3_M1_RENDER)
std::vector<std::uint8_t> MakeSolidBmp24(
    std::uint32_t w,
    std::uint32_t h,
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b) {
    const std::uint32_t rowStride = ((w * 3u + 3u) / 4u) * 4u;
    const std::uint32_t pxBytes = rowStride * h;
    const std::uint32_t total = 54u + pxBytes;
    std::vector<std::uint8_t> bmp(total, 0u);
    bmp[0] = 'B';
    bmp[1] = 'M';
    auto u32 = [&](std::size_t off, std::uint32_t v) {
        bmp[off + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
        bmp[off + 1u] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
        bmp[off + 2u] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
        bmp[off + 3u] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
    };
    auto u16 = [&](std::size_t off, std::uint16_t v) {
        bmp[off + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
        bmp[off + 1u] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    };
    u32(2u, total);
    u32(10u, 54u);
    u32(14u, 40u);
    u32(18u, w);
    u32(22u, h);
    u16(26u, 1u);
    u16(28u, 24u);
    u32(34u, pxBytes);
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

class MemoryReadStream final : public aero::IReadStream {
public:
    explicit MemoryReadStream(std::vector<std::uint8_t> d) : data_(std::move(d)) {}
    std::size_t Size() const noexcept override { return data_.size(); }
    std::size_t Position() const noexcept override { return pos_; }
    bool Seek(std::size_t offset) noexcept override {
        if (offset > data_.size()) return false;
        pos_ = offset;
        return true;
    }
    std::size_t Read(void* dst, std::size_t byteCount) noexcept override {
        if (!dst || pos_ >= data_.size()) return 0u;
        const std::size_t n = std::min(byteCount, data_.size() - pos_);
        std::memcpy(dst, data_.data() + pos_, n);
        pos_ += n;
        return n;
    }
private:
    std::vector<std::uint8_t> data_;
    std::size_t pos_ = 0u;
};

class MemoryStreamProvider final : public aero::IStreamProvider {
public:
    void Put(std::string uri, std::vector<std::uint8_t> bytes) {
        files_[std::move(uri)] = std::move(bytes);
    }
    bool Exists(std::string_view uri) const noexcept override {
        return files_.find(std::string(uri)) != files_.end();
    }
    std::unique_ptr<aero::IReadStream> OpenRead(std::string_view uri) const override {
        const auto it = files_.find(std::string(uri));
        if (it == files_.end()) return nullptr;
        return std::make_unique<MemoryReadStream>(it->second);
    }
private:
    std::unordered_map<std::string, std::vector<std::uint8_t>> files_;
};

class MockBc7TextureProvider final : public aero::ITextureProvider {
public:
    bool QueryTextureInfo(std::string_view uri, aero::TextureInfo& outInfo) const override {
        if (uri == "engine/albedo_bc7.tex") {
            outInfo.width = 32u;
            outInfo.height = 32u;
            outInfo.mipLevels = 3u;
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
        if (uri == "engine/albedo_bc7.tex" &&
            (!optCaps || optCaps->SupportsTextureFormat(aero::TextureFormat::BC7_UNORM))) {
            outResult = aero::TextureLoadResult{};
            outResult.info.width = 32u;
            outResult.info.height = 32u;
            outResult.info.mipLevels = 3u;
            outResult.info.format = aero::TextureFormat::BC7_UNORM;
            outResult.info.hasNativeHandle = true;
            outResult.nativeHandle.backend = aero::BackendKind::D3D11;
            outResult.nativeHandle.primary = static_cast<std::uintptr_t>(0x1000AABBCCDDEEFFULL);
            outResult.nativeHandle.descriptor = 0x9988776655443322ULL;
            outResult.nativeHandle.format = aero::TextureFormat::BC7_UNORM;
            outResult.nativeHandle.width = 32u;
            outResult.nativeHandle.height = 32u;
            outResult.nativeHandle.mipLevels = 3u;
            return true;
        }
        return false;
    }
};

int RunM1RenderCase(const std::string& cid) {
    if (cid == "T3-01") {
        // F1 + F2: IStreamProvider -> DefaultTextureProvider -> SoftwareRenderDevice + RasterizePagedTree
        MemoryStreamProvider vfs;
        vfs.Put("vfs://ui/badge.bmp", MakeSolidBmp24(8u, 8u, 240u, 30u, 50u));

        aero::DefaultTextureProvider texProv(&vfs);
        aero::SoftwareRenderDevice swDev;
        aero::TextureLoadResult loaded{};
        if (!Check(texProv.AcquireTexture("vfs://ui/badge.bmp", loaded, &swDev.Caps()),
                   "DefaultTextureProvider failed to acquire BMP from IStreamProvider")) {
            return 1;
        }
        if (!Check(loaded.HasCpuPixels() && loaded.cpuRgba8.width == 8u && loaded.cpuRgba8.height == 8u,
                   "Loaded CPU texture dimensions invalid")) {
            return 1;
        }
        auto gpuTex = swDev.CreateTexture(
            aero::TextureDesc{loaded.cpuRgba8.width, loaded.cpuRgba8.height, 1u, aero::TextureFormat::RGBA8_UNORM},
            loaded.cpuRgba8.rgbaPixels.data());
        if (!Check(gpuTex.IsValid(), "SoftwareRenderDevice::CreateTexture failed")) return 1;

        aero::UIResourceStore store;
        store.SetStreamProvider(&vfs);
        store.SetTextureProvider(&texProv);
        const auto slotId = store.Images().RegisterOrUpdateRgbaTextureSlot(
            0u, loaded.cpuRgba8.width, loaded.cpuRgba8.height, std::move(loaded.cpuRgba8.rgbaPixels));
        if (!Check(slotId > 0u, "ImageAtlas slot registration failed")) return 1;

        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        tree.AllocateTexturedNode(0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, nullptr, slotId);

        auto rt = swDev.CreateRenderTarget(aero::RenderTargetDesc{32u, 32u});
        swDev.SetResourceStore(&store);
        if (!Check(swDev.RasterizePagedTree(tree, 32u, 32u, aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, rt),
                   "RasterizePagedTree failed")) {
            return 1;
        }
        std::vector<std::uint8_t> rb;
        std::uint32_t rw = 0u, rh = 0u;
        if (!Check(swDev.ReadbackRenderTargetRgba8(rt, rb, rw, rh) && rw == 32u && rh == 32u,
                   "ReadbackRenderTargetRgba8 failed")) {
            return 1;
        }
        const std::size_t mid = (16u * 32u + 16u) * 4u;
        if (!Check(rb[mid + 0u] > 200u && rb[mid + 1u] < 60u && rb[mid + 2u] < 80u,
                   "Rasterized textured quad color mismatch")) {
            return 1;
        }
        swDev.DestroyRenderTarget(rt);
        swDev.DestroyTexture(gpuTex);
        return 0;
    }

    if (cid == "T3-02") {
        // F1 + F4: IAllocator + ImageAtlas 64-bit NativeTextureHandle + WrapExternalTexture
        CountingAllocator alloc;
        GlobalAllocatorGuard guard(&alloc);
        void* p = aero::GetGlobalAllocator().Alloc(128u, 64u);
        if (!Check(p != nullptr && (reinterpret_cast<std::uintptr_t>(p) % 64u) == 0u,
                   "Custom global allocator alignment failed")) {
            return 1;
        }
        aero::GetGlobalAllocator().Free(p, 64u);

        aero::NativeTextureHandle ext{};
        ext.backend = aero::BackendKind::Software;
        ext.primary = static_cast<std::uintptr_t>(0x00001234DEADBEEFULL);
        ext.descriptor = 0xCAFEBABE11223344ULL;
        ext.format = aero::TextureFormat::RGBA8_UNORM;
        ext.width = 16u;
        ext.height = 16u;

        aero::UIResourceStore store;
        const auto* entry = store.Images().RegisterExternalTexture("viewport://t3_ext64", ext);
        if (!Check(entry != nullptr && entry->textureId > 0u, "RegisterExternalTexture failed")) return 1;
        aero::NativeTextureHandle outH{};
        if (!Check(store.Images().TryGetExternalTextureHandle(entry->textureId, outH) &&
                   outH.primary == ext.primary && outH.descriptor == ext.descriptor,
                   "64-bit NativeTextureHandle high bits lost")) {
            return 1;
        }

        aero::SoftwareRenderDevice swDev;
        const auto wrapped = swDev.WrapExternalTexture(outH);
        if (!Check(wrapped.IsValid(), "WrapExternalTexture failed on valid Software 64-bit handle")) return 1;
        swDev.DestroyTexture(wrapped);
        if (!Check(alloc.allocs >= 1u && alloc.frees >= 1u, "Custom allocator was not invoked")) return 1;
        return 0;
    }

    if (cid == "T3-03") {
        // F2 + F5: ITextureProvider BC7 pass-through vs SoftwareRenderDevice fallback + RGBA8_SRGB + R8_UNORM
        MockBc7TextureProvider bc7Prov;
        aero::DeviceCaps d3d11Caps{};
        d3d11Caps.supportsBc6To7 = true;
        aero::ImageAtlas gpuAtlas;
        gpuAtlas.SetDeviceCaps(d3d11Caps);
        gpuAtlas.SetTextureProvider(&bc7Prov);
        const auto* bc7Entry = gpuAtlas.LoadOrGet("engine/albedo_bc7.tex");
        if (!Check(bc7Entry != nullptr && bc7Entry->isStandalone, "BC7 pass-through failed")) return 1;

        MemoryStreamProvider vfs;
        vfs.Put("engine/albedo_bc7.tex", MakeSolidBmp24(4u, 4u, 20u, 210u, 40u));
        aero::SoftwareRenderDevice swDev;
        aero::ImageAtlas swAtlas;
        swAtlas.SetDeviceCaps(swDev.Caps());
        swAtlas.SetTextureProvider(&bc7Prov);
        swAtlas.SetStreamProvider(&vfs);
        const auto* fbEntry = swAtlas.LoadOrGet("engine/albedo_bc7.tex");
        aero::NativeTextureHandle fbExt{};
        if (!Check(fbEntry != nullptr && fbEntry->width == 4u &&
                   !swAtlas.TryGetExternalTextureHandle(fbEntry->textureId, fbExt),
                   "SoftwareRenderDevice BC7 fallback failed")) {
            return 1;
        }

        const std::uint8_t srgbPx[16] = {
            128u, 64u, 32u, 255u, 128u, 64u, 32u, 255u,
            128u, 64u, 32u, 255u, 128u, 64u, 32u, 255u};
        const std::uint8_t r8Px[4] = {10u, 80u, 160u, 240u};
        auto tSrgb = swDev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::RGBA8_SRGB}, srgbPx);
        auto tR8 = swDev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::R8_UNORM}, r8Px);
        if (!Check(tSrgb.IsValid() && tR8.IsValid(), "RGBA8_SRGB / R8_UNORM creation failed")) return 1;
        swDev.DestroyTexture(tSrgb);
        swDev.DestroyTexture(tR8);
        return 0;
    }

    if (cid == "T3-04") {
        // F3 + F5 + F10: DeviceCaps + OutputColorEncoding + RGBA16F/RGB10A2_UNORM HDR
        aero::SoftwareRenderDevice swDev;
        const auto& caps = swDev.Caps();
        if (!Check(caps.textureOriginTopLeft && caps.SupportsTextureFormat(aero::TextureFormat::RGBA8_SRGB) &&
                   caps.SupportsTextureFormat(aero::TextureFormat::R8_UNORM),
                   "SoftwareRenderDevice DeviceCaps mismatch")) {
            return 1;
        }
        if (!Check(!aero::RequiresSrgbImageView(aero::OutputColorEncoding::GammaSRGB) &&
                   aero::RequiresSrgbImageView(aero::OutputColorEncoding::LinearSRGB) &&
                   aero::RequiresSrgbImageView(aero::OutputColorEncoding::HdrScRgb) &&
                   aero::RequiresSrgbImageView(aero::OutputColorEncoding::HdrPq10),
                   "OutputColorEncoding RequiresSrgbImageView mismatch")) {
            return 1;
        }

        const aero::Color sc = aero::LinearToHdrScRgb(aero::Color{1.0f, 0.5f, 0.25f, 1.0f}, 200.0f);
        const aero::Color pq = aero::LinearToHdrPq10(aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 200.0f);
        if (!Check(std::fabs(sc.r - 2.5f) < 1e-4f && pq.r > 0.5f && pq.r < 0.7f,
                   "HDR scRGB / PQ10 conversion mismatch")) {
            return 1;
        }

        aero::RenderTargetDesc rt16f{};
        rt16f.width = 4u;
        rt16f.height = 4u;
        rt16f.format = aero::TextureFormat::RGBA16F;
        rt16f.outputEncoding = aero::OutputColorEncoding::HdrScRgb;
        rt16f.paperWhiteNits = 200.0f;

        aero::RenderTargetDesc rt10{};
        rt10.width = 4u;
        rt10.height = 4u;
        rt10.format = aero::TextureFormat::RGB10A2_UNORM;
        rt10.outputEncoding = aero::OutputColorEncoding::HdrPq10;
        rt10.paperWhiteNits = 200.0f;

        auto h16f = swDev.CreateRenderTarget(rt16f);
        auto h10 = swDev.CreateRenderTarget(rt10);
        if (!Check(h16f.IsValid() && h10.IsValid(), "HDR RenderTarget creation failed")) return 1;

        aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr, 0u};
        swDev.BeginFrame(1u, 0u);
        swDev.BeginOffscreenPass(ctx, h16f, aero::ClearDesc{aero::Color{0.8f, 0.4f, 0.2f, 1.0f}, true});
        swDev.EndOffscreenPass(ctx, h16f);
        swDev.BeginOffscreenPass(ctx, h10, aero::ClearDesc{aero::Color{0.8f, 0.4f, 0.2f, 1.0f}, true});
        swDev.EndOffscreenPass(ctx, h10);
        swDev.EndFrame();

        std::vector<std::uint8_t> rb16f, rb10;
        std::uint32_t w = 0u, h = 0u;
        if (!Check(swDev.ReadbackRenderTargetRgba8(h16f, rb16f, w, h) &&
                   swDev.ReadbackRenderTargetRgba8(h10, rb10, w, h) &&
                   rb16f.size() == 64u && rb10.size() == 64u,
                   "HDR RenderTarget readback failed")) {
            return 1;
        }
        swDev.DestroyRenderTarget(h16f);
        swDev.DestroyRenderTarget(h10);
        return 0;
    }

    if (cid == "T3-05") {
        // F4 + F6 + F7: Multi-page RenderFramePacket (dual atlas + 64-bit external handle + Blur) + 3-frame UploadRing + DrawBatch
        aero::UIResourceStore store;
        std::vector<std::uint8_t> spritePx(8u * 8u * 4u, 255u);
        const auto slotId = store.Images().RegisterOrUpdateRgbaTextureSlot(0u, 8u, 8u, std::move(spritePx));
        aero::NativeTextureHandle ext{};
        ext.backend = aero::BackendKind::Software;
        ext.primary = static_cast<std::uintptr_t>(0x0000ABCD00001234ULL);
        ext.descriptor = 0x1122334455667788ULL;
        ext.format = aero::TextureFormat::RGBA8_UNORM;
        ext.width = 8u;
        ext.height = 8u;
        const auto* extEntry = store.Images().RegisterExternalTexture("viewport://t3_05", ext);
        if (!Check(slotId > 0u && extEntry != nullptr && extEntry->textureId > 0u,
                   "Resource store dual-atlas/external registration failed")) {
            return 1;
        }

        aero::PagedRenderTree tree;
        tree.SetResourceStore(&store);
        tree.AllocateRenderNode(4.0f, 4.0f, 24.0f, 24.0f, aero::Color{0.9f, 0.2f, 0.1f, 1.0f}, 4.0f);
        tree.AllocateTexturedNode(32.0f, 4.0f, 24.0f, 24.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, nullptr, slotId);

        aero::AtlasSyncTracker tracker;
        aero::RenderFramePacketBuildDesc bdesc{};
        bdesc.frameSequence = 1u;
        bdesc.viewportWidth = 64u;
        bdesc.viewportHeight = 64u;
        const auto pkt = aero::RenderFramePacketBuilder::Build(tree, bdesc, &tracker);
        if (!Check(pkt != nullptr && pkt->TotalActiveVertices() == 8u && !pkt->atlasUploads.empty(),
                   "RenderFramePacket build failed")) {
            return 1;
        }

        aero::SoftwareRenderDevice swDev;
        auto rt = swDev.CreateRenderTarget(aero::RenderTargetDesc{64u, 64u});
        auto slotTex = swDev.CreateTexture(aero::TextureDesc{8u, 8u}, std::vector<std::uint8_t>(256u, 255u).data());
        aero::UploadRing ring(3u);

        for (std::uint64_t f = 0u; f < 4u; ++f) {
            const std::uint32_t slot = ring.ComputeFrameSlot(swDev, f);
            if (!Check(slot == static_cast<std::uint32_t>(f % 3u), "UploadRing frame slot mismatch")) return 1;
            aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr, slot};
            swDev.BeginFrame(f + 1u, slot);
            const auto up = ring.UploadPacket(
                swDev, *pkt, f + 1u, aero::TextureHandle::Invalid(),
                [&](std::uint32_t sid) -> aero::TextureHandle {
                    return (sid == slotId) ? slotTex : aero::TextureHandle::Invalid();
                });
            if (!Check(!up.mainBatches.empty() && up.stats.verticesUploaded == 8u,
                       "UploadRing packet upload failed")) {
                return 1;
            }
            swDev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
            for (const auto& cmd : up.mainBatches) {
                swDev.DrawBatch(ctx, cmd);
            }
            swDev.EndOffscreenPass(ctx, rt);
            swDev.EndFrame();
        }
        std::vector<std::uint8_t> rb;
        std::uint32_t rw = 0u, rh = 0u;
        if (!Check(swDev.ReadbackRenderTargetRgba8(rt, rb, rw, rh) && rw == 64u && rh == 64u,
                   "RT readback failed")) {
            return 1;
        }
        const std::size_t q0 = (16u * 64u + 16u) * 4u;
        const std::size_t q1 = (16u * 64u + 44u) * 4u;
        if (!Check(rb[q0 + 0u] > 180u && rb[q1 + 0u] > 200u && rb[q1 + 1u] > 200u,
                   "Drawn quad pixels mismatch")) {
            return 1;
        }
        swDev.DestroyTexture(slotTex);
        swDev.DestroyRenderTarget(rt);
        return 0;
    }

    if (cid == "T3-06") {
        // F1 + F10: FileStreamProvider + DefaultFontProvider + UIResourceStore + linear/sRGB glyph mask invariants
        const std::filesystem::path dir = std::filesystem::current_path() / "t3_06_fonts";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const std::filesystem::path fontFile = dir / "ui_test_font.ttf";
        {
            std::ofstream ofs(fontFile, std::ios::binary);
            if (!Check(ofs.is_open(), "Failed to create scratch font file")) return 1;
            const char dummy[8] = {0x00, 0x01, 0x00, 0x00, 0x41, 0x42, 0x43, 0x44};
            ofs.write(dummy, sizeof(dummy));
            if (!Check(ofs.good(), "Failed writing scratch font file")) return 1;
        }

        aero::FileStreamProvider fs;
        fs.SetBaseDirectory(dir.string());
        aero::DefaultFontProvider fontProv(&fs);
        aero::UIResourceStore store;
        store.SetStreamProvider(&fs);
        store.SetFontProvider(&fontProv);

        std::vector<std::uint8_t> bytes;
        if (!Check(fontProv.LoadFontBytes("ui_test_font", bytes) && bytes.size() == 8u,
                   "DefaultFontProvider failed to load font via FileStreamProvider")) {
            return 1;
        }
        if (!Check(!aero::IsSrgbTextureFormat(aero::TextureFormat::R8_UNORM) &&
                   aero::IsSrgbTextureFormat(aero::TextureFormat::RGBA8_SRGB),
                   "R8_UNORM SDF/glyph mask must remain non-sRGB")) {
            return 1;
        }
        std::filesystem::remove_all(dir, ec);
        return 0;
    }

    if (cid == "T3-07") {
        // F2 + F7: Tight 24B AeroVertex MapVertices + MapClipW perspective 3D quad -> SoftwareRenderDevice::DrawBatch
        static_assert(sizeof(aero::AeroVertex) == 24u, "AeroVertex must be 24B");
        aero::SoftwareRenderDevice swDev;
        auto rt = swDev.CreateRenderTarget(aero::RenderTargetDesc{32u, 32u});
        std::vector<std::uint8_t> splitPx(4u * 4u * 4u, 0u);
        for (std::uint32_t y = 0u; y < 4u; ++y) {
            for (std::uint32_t x = 0u; x < 4u; ++x) {
                const std::size_t off = (static_cast<std::size_t>(y) * 4u + x) * 4u;
                splitPx[off + 0u] = (x < 2u) ? 255u : 0u;
                splitPx[off + 2u] = (x >= 2u) ? 255u : 0u;
                splitPx[off + 3u] = 255u;
            }
        }
        auto tex = swDev.CreateTexture(aero::TextureDesc{4u, 4u}, splitPx.data());
        if (!Check(rt.IsValid() && tex.IsValid(), "RT/Tex creation failed")) return 1;

        aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr, 0u};
        swDev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u;
        auto* q = static_cast<aero::AeroVertex*>(swDev.MapVertices(4u * sizeof(aero::AeroVertex), vOff));
        if (!Check(q != nullptr, "MapVertices returned nullptr")) return 1;
        const std::uint16_t tp = static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad);
        q[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, tp, 0u};
        q[1] = aero::AeroVertex{32.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, tp, 0u};
        q[2] = aero::AeroVertex{32.0f, 32.0f, 1.0f, 1.0f, 0xFFFFFFFFu, tp, 0u};
        q[3] = aero::AeroVertex{0.0f, 32.0f, 0.0f, 1.0f, 0xFFFFFFFFu, tp, 0u};
        swDev.UnmapVertices();

        std::size_t cwOff = 0u;
        float* cw = swDev.MapClipW(4u, cwOff);
        if (!Check(cw != nullptr, "MapClipW returned nullptr")) return 1;
        cw[0] = 1.0f;
        cw[1] = 1.0f;
        cw[2] = 8.0f;
        cw[3] = 1.0f;
        swDev.UnmapClipW();

        aero::RenderBatchCommand cmd{};
        cmd.vertexByteOffset = vOff;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.clipWFloatOffset = cwOff;
        cmd.hasPerspective3D = true;
        cmd.imageTex = tex;
        cmd.viewportWidth = 32.0f;
        cmd.viewportHeight = 32.0f;

        swDev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
        swDev.DrawBatch(ctx, cmd);
        swDev.EndOffscreenPass(ctx, rt);
        swDev.EndFrame();

        std::vector<std::uint8_t> rb;
        std::uint32_t w = 0u, h = 0u;
        if (!Check(swDev.ReadbackRenderTargetRgba8(rt, rb, w, h) && rb.size() == 32u * 32u * 4u,
                   "Readback failed")) {
            return 1;
        }
        const std::size_t diagOff = (24u * 32u + 24u) * 4u;
        if (!Check(rb[diagOff + 0u] > rb[diagOff + 2u],
                   "Perspective clipW interpolation did not shift UV toward w=1 side")) {
            return 1;
        }
        swDev.DestroyTexture(tex);
        swDev.DestroyRenderTarget(rt);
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

#if defined(AERO_PROBE_MODE_T3_M1_RENDER)
    return RunM1RenderCase(cid);
#elif defined(AERO_PROBE_MODE_T3_M1_DUAL_DOMAIN)
    if (cid == "T3-08") {
        CountingAllocator alloc;
        GlobalAllocatorGuard guard(&alloc);
        void* buf = aero::GetGlobalAllocator().Alloc(64u, 32u);
        if (!Check(buf != nullptr, "Custom allocator Alloc failed")) return 1;
        aero::GetGlobalAllocator().Free(buf, 32u);

        aero::ExecutionDomainContext ctx;
        const auto manifest = realscript::currentAbiContractManifest();
        realscript::game::GameplayHost host(60u);
        const std::uint64_t h0 = host.stableHash();
        aero::VisualWorld world(&ctx.nativeHandles(), nullptr, &ctx.uiHeap());
        const std::uint64_t h1 = host.stableHash();
        if (!Check(manifest.hasValidDigest() && h0 == h1 && alloc.allocs >= 1u,
                   "Dual-domain + IAllocator + GameplayHost check failed")) {
            return 1;
        }
        return 0;
    }
    return 2;
#elif defined(AERO_PROBE_MODE_T3_M2_BAKED_SHADERS) || \
      defined(AERO_PROBE_MODE_T3_M3_IVIEW) || \
      defined(AERO_PROBE_MODE_T3_M3_GL_OFFSCREEN) || \
      defined(AERO_PROBE_MODE_T3_M4_D3D12_OFFSCREEN) || \
      defined(AERO_PROBE_MODE_T3_M4_D3D12_EXT) || \
      defined(AERO_PROBE_MODE_T3_M5_VK_EXT) || \
      defined(AERO_PROBE_MODE_T3_M6_IVIEW_INPUT) || \
      defined(AERO_PROBE_MODE_T3_M6_BRIDGE)
    std::fprintf(stderr, "Tier 3 pairwise case %s compiled, awaiting full M2-M6 runtime wiring\n", cid.c_str());
    return 1;
#else
    std::fprintf(stderr, "No AERO_PROBE_MODE_* defined\n");
    return 2;
#endif
}
