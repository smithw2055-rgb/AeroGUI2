#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "m4_d3d_rhi_tests.cpp MUST compile with RTTI disabled (/GR-)"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "aero/app/AeroAppHost.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/host/DisplaySurfaceFactory.hpp"
#include "aero/host/IDisplaySurface.hpp"
#include "aero/host/IRenderContext.hpp"
#include "aero/host/NativeWindowHost.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/rhi/D3D11RenderDevice.hpp"
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualTree.hpp"

namespace {

#define M4_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[M4_FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n";    \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

constexpr std::uint32_t PackRgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) noexcept {
    return static_cast<std::uint32_t>(r) |
           (static_cast<std::uint32_t>(g) << 8u) |
           (static_cast<std::uint32_t>(b) << 16u) |
           (static_cast<std::uint32_t>(a) << 24u);
}

[[nodiscard]] bool HasNonZeroPixels(const std::vector<std::uint8_t>& rgba) noexcept {
    for (std::size_t i = 0u; i + 3u < rgba.size(); i += 4u) {
        if (rgba[i] != 0u || rgba[i + 1u] != 0u || rgba[i + 2u] != 0u) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasNonUniformPixels(const std::vector<std::uint8_t>& rgba) noexcept {
    if (rgba.size() < 8u) return false;
    const std::uint8_t r0 = rgba[0], g0 = rgba[1], b0 = rgba[2], a0 = rgba[3];
    for (std::size_t i = 4u; i + 3u < rgba.size(); i += 4u) {
        if (rgba[i] != r0 || rgba[i + 1u] != g0 || rgba[i + 2u] != b0 || rgba[i + 3u] != a0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] double ComputeMaeRgb(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) noexcept {
    if (a.size() != b.size() || a.empty()) return 255.0;
    double sum = 0.0;
    const std::size_t pxCount = a.size() / 4u;
    for (std::size_t i = 0u; i < pxCount; ++i) {
        sum += std::abs(static_cast<int>(a[i * 4u + 0u]) - static_cast<int>(b[i * 4u + 0u]));
        sum += std::abs(static_cast<int>(a[i * 4u + 1u]) - static_cast<int>(b[i * 4u + 1u]));
        sum += std::abs(static_cast<int>(a[i * 4u + 2u]) - static_cast<int>(b[i * 4u + 2u]));
    }
    return sum / static_cast<double>(pxCount * 3u);
}

[[nodiscard]] aero::AshaderFileHeader MakeAshaderHeader(
    std::uint64_t key,
    std::uint32_t userBytes,
    std::uint32_t texSlots,
    std::uint32_t entryBytes,
    std::uint32_t blobCount) noexcept {
    aero::AshaderFileHeader h{};
    h.magic = aero::kAshaderMagic;
    h.version = aero::kAshaderFormatVersion;
    h.shaderKey = key;
    h.userParamBytes = userBytes;
    h.customTextureSlots = texSlots;
    h.entryPointBytes = entryBytes;
    h.blobCount = blobCount;
    return h;
}

[[nodiscard]] std::vector<std::uint8_t> BuildTestAshaderContainer(
    aero::ShaderTargetFormat fmt,
    const aero::ShaderBlobView& vs,
    const aero::ShaderBlobView& ps) {
    const char entry[] = "CustomBrushMain";
    const std::uint32_t entryLen = static_cast<std::uint32_t>(sizeof(entry) - 1u);
    const std::uint32_t entryPad = (entryLen + 3u) & ~3u;
    const std::uint32_t headerSize = sizeof(aero::AshaderFileHeader);
    const std::uint32_t tableOffset = headerSize + entryPad;
    const std::uint32_t blobCount = 2u;
    const std::uint32_t payloadOffset = tableOffset + blobCount * sizeof(aero::AshaderBlobEntry);

    std::vector<std::uint8_t> out(payloadOffset + vs.size + ps.size, 0u);
    const aero::AshaderFileHeader hdr = MakeAshaderHeader(0x1122334455667788ULL, 64u, 2u, entryLen, blobCount);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    std::memcpy(out.data() + headerSize, entry, entryLen);

    aero::AshaderBlobEntry entries[2]{};
    entries[0].targetFormat = static_cast<std::uint8_t>(fmt);
    entries[0].stage = static_cast<std::uint8_t>(aero::ShaderStage::Vertex);
    entries[0].offset = payloadOffset;
    entries[0].size = static_cast<std::uint32_t>(vs.size);
    entries[0].crc32 = aero::ComputeAshaderCrc32(vs.data, vs.size);

    entries[1].targetFormat = static_cast<std::uint8_t>(fmt);
    entries[1].stage = static_cast<std::uint8_t>(aero::ShaderStage::Pixel);
    entries[1].offset = payloadOffset + static_cast<std::uint32_t>(vs.size);
    entries[1].size = static_cast<std::uint32_t>(ps.size);
    entries[1].crc32 = aero::ComputeAshaderCrc32(ps.data, ps.size);

    std::memcpy(out.data() + tableOffset, entries, sizeof(entries));
    std::memcpy(out.data() + entries[0].offset, vs.data, vs.size);
    std::memcpy(out.data() + entries[1].offset, ps.data, ps.size);
    return out;
}

void BuildRichScene(aero::VisualWorld& world, bool includeBackdropBlur, bool includePlasma) {
    const auto root = world.CreateNode(aero::VisualKind::Box);
    world.SetRoot(root);
    world.SetSize(root, 320.0f, 240.0f);
    world.SetBoxStyle(root, PackRgba(20, 30, 52, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);

    const auto card = world.CreateNode(aero::VisualKind::Box);
    world.AddChild(root, card);
    world.SetSize(card, 140.0f, 96.0f);
    world.SetMargin(card, 24.0f, 24.0f, 0.0f, 0.0f);
    world.SetAlignment(card, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    world.SetBoxStyle(card, PackRgba(64, 140, 235, 255), PackRgba(220, 240, 255, 255), 1.0f, 1.0f, 1.0f, 1.0f, 12.0f, 12.0f, 12.0f, 12.0f);

    const auto text = world.CreateNode(aero::VisualKind::Text);
    world.AddChild(card, text);
    world.SetSize(text, 116.0f, 32.0f);
    world.SetMargin(text, 12.0f, 18.0f, 0.0f, 0.0f);
    world.SetAlignment(text, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    world.SetText(
        text,
        "Aero D3D",
        "Segoe UI",
        16.0f,
        0xFFFFFFFFu,
        aero::TextWrapping::NoWrap,
        aero::TextAlignment::Left,
        aero::TextTrimming::None);

    if (includePlasma) {
        const auto plasmaNode = world.CreateNode(aero::VisualKind::Image);
        world.AddChild(root, plasmaNode);
        world.SetSize(plasmaNode, 120.0f, 96.0f);
        world.SetMargin(plasmaNode, 176.0f, 24.0f, 0.0f, 0.0f);
        world.SetAlignment(plasmaNode, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        world.SetPlasmaImage(
            plasmaNode,
            32.0f,
            32.0f,
            1.25f,
            7.0f,
            PackRgba(38, 192, 242, 255),
            120.0f,
            96.0f,
            aero::Stretch::Fill,
            aero::StretchDirection::Both,
            0xFFFFFFFFu);
    }

    if (includeBackdropBlur) {
        const auto glass = world.CreateNode(aero::VisualKind::Box);
        world.AddChild(root, glass);
        world.SetSize(glass, 220.0f, 120.0f);
        world.SetMargin(glass, 40.0f, 80.0f, 0.0f, 0.0f);
        world.SetAlignment(glass, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        world.SetBoxStyle(glass, PackRgba(32, 46, 72, 115), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 8.0f, 8.0f);
        world.SetEffect(glass, aero::UIEffectKind::BackdropBlur, 12.0f, 0.0f, 0.0f, PackRgba(38, 64, 102, 90), 1.0f);
    }
}

bool TestD3D11DeviceAndSwapChainSmoke() {
    auto dev = std::make_shared<aero::D3D11RenderDevice>();
    aero::D3D11RenderDeviceConfig cfg{};
    cfg.enableDebugLayer = true;
    cfg.allowWarpFallback = true;
    cfg.saveAndRestoreState = true;
    cfg.initialQuadCapacity = 64u; // small to exercise mid-frame overflow page growth
    M4_CHECK(dev->Initialize(cfg));
    M4_CHECK(dev->IsInitialized());
    M4_CHECK(dev->Kind() == aero::BackendKind::D3D11);
    M4_CHECK(dev->D3DDevice() != nullptr && dev->ImmediateContext() != nullptr);
    M4_CHECK(dev->InputLayoutHandle() != nullptr);
    M4_CHECK(dev->UberVertexShaderHandle() != nullptr && dev->UberPixelShaderHandle() != nullptr);

    const aero::DeviceCaps& caps = dev->Caps();
    M4_CHECK(caps.ndcYUp && caps.ndcZZeroToOne && caps.textureOriginTopLeft);
    M4_CHECK(caps.supportsHdrScRgb && caps.supportsHdrPq10);
    M4_CHECK(caps.supportsBc1To3 && caps.supportsBc4To5 && caps.supportsBc6To7);
    M4_CHECK(caps.supportsCustomShaders && caps.maxFramesInFlight == 3u);

    // 1. Mid-frame upload ring overflow + 3-frame wraparound
    std::uint64_t prevGen = dev->BeginFrameGeneration();
    for (std::uint32_t f = 1u; f <= 6u; ++f) {
        dev->BeginFrame(f, f % 3u);
        const std::uint64_t gen = dev->BeginFrameGeneration();
        M4_CHECK(gen > prevGen);
        prevGen = gen;

        std::size_t off0 = 0u;
        void* p0 = dev->MapVertices(256u, off0);
        M4_CHECK(p0 != nullptr);
        std::memset(p0, 0x11, 256u);
        dev->UnmapVertices();

        // Exceed initialQuadCapacity (64 * 4 * 24 = 6144 bytes) mid-frame to trigger growth
        std::size_t off1 = 0u;
        void* p1 = dev->MapVertices(16384u, off1);
        M4_CHECK(p1 != nullptr && off1 >= 256u);
        std::memset(p1, 0x22, 16384u);
        dev->UnmapVertices();

        std::size_t cwOff0 = 0u;
        float* cw0 = dev->MapClipW(32u, cwOff0);
        M4_CHECK(cw0 != nullptr);
        std::fill(cw0, cw0 + 32u, 1.0f);
        dev->UnmapClipW();

        std::size_t cwOff1 = 0u;
        float* cw1 = dev->MapClipW(2048u, cwOff1);
        M4_CHECK(cw1 != nullptr && cwOff1 >= 32u);
        std::fill(cw1, cw1 + 2048u, 1.0f);
        dev->UnmapClipW();

        dev->EndFrame();
    }

    // 2. Verify texture formats: R8_UNORM (with mipLevels > 1 initialData), BC7_UNORM, WrapExternalTexture
    const std::array<std::uint8_t, 16> r8Init{
        64u, 64u, 64u, 64u, 64u, 64u, 64u, 64u,
        64u, 64u, 64u, 64u, 64u, 64u, 64u, 64u};
    aero::TextureDesc r8MipDesc{4u, 4u, 2u, aero::TextureFormat::R8_UNORM};
    const aero::TextureHandle texR8Mip = dev->CreateTexture(r8MipDesc, r8Init.data());
    M4_CHECK(texR8Mip.IsValid());
    const std::array<std::uint8_t, 4> r8Patch{255u, 255u, 255u, 255u};
    dev->UpdateTextureRegion(texR8Mip, aero::RectU32{1u, 1u, 2u, 2u}, r8Patch.data(), 2u);

    const std::array<std::uint8_t, 16> bc7Block{};
    const aero::TextureHandle texBc7 = dev->CreateTexture(aero::TextureDesc{8u, 8u, 1u, aero::TextureFormat::BC7_UNORM}, bc7Block.data());
    M4_CHECK(texBc7.IsValid());
    // Unaligned BC7 subrect width/height must be rejected cleanly without D3D11 error
    dev->UpdateTextureRegion(texBc7, aero::RectU32{0u, 0u, 3u, 3u}, bc7Block.data(), 16u);
    // Aligned BC7 4x4 subrect succeeds
    dev->UpdateTextureRegion(texBc7, aero::RectU32{0u, 0u, 4u, 4u}, bc7Block.data(), 16u);
    dev->DestroyTexture(texBc7);

    // WrapExternalTexture (ID3D11Texture2D TYPELESS + ID3D11ShaderResourceView + negative checks)
    ID3D11Device* d3dDev = dev->D3DDevice();
    ID3D11DeviceContext* d3dCtx = dev->ImmediateContext();
    {
        D3D11_TEXTURE2D_DESC extTd{};
        extTd.Width = 8u;
        extTd.Height = 8u;
        extTd.MipLevels = 1u;
        extTd.ArraySize = 1u;
        extTd.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        extTd.SampleDesc.Count = 1u;
        extTd.Usage = D3D11_USAGE_DEFAULT;
        extTd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* extTex2D = nullptr;
        M4_CHECK(SUCCEEDED(d3dDev->CreateTexture2D(&extTd, nullptr, &extTex2D)) && extTex2D);

        aero::NativeTextureHandle nth{};
        nth.backend = aero::BackendKind::D3D11;
        nth.primary = reinterpret_cast<std::uintptr_t>(extTex2D);
        nth.format = aero::TextureFormat::RGBA8_UNORM;
        nth.width = 8u;
        nth.height = 8u;
        const aero::TextureHandle wrappedTex2D = dev->WrapExternalTexture(nth);
        M4_CHECK(wrappedTex2D.IsValid());

        D3D11_SHADER_RESOURCE_VIEW_DESC extSrvDesc{};
        extSrvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        extSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        extSrvDesc.Texture2D.MipLevels = 1u;
        ID3D11ShaderResourceView* extSrv = nullptr;
        M4_CHECK(SUCCEEDED(d3dDev->CreateShaderResourceView(extTex2D, &extSrvDesc, &extSrv)) && extSrv);
        nth.primary = reinterpret_cast<std::uintptr_t>(extSrv);
        const aero::TextureHandle wrappedSrv = dev->WrapExternalTexture(nth);
        M4_CHECK(wrappedSrv.IsValid());

        aero::NativeTextureHandle badNth = nth;
        badNth.backend = aero::BackendKind::OpenGL;
        M4_CHECK(!dev->WrapExternalTexture(badNth).IsValid());
        badNth.backend = aero::BackendKind::D3D11;
        badNth.primary = 0u;
        M4_CHECK(!dev->WrapExternalTexture(badNth).IsValid());

        dev->DestroyTexture(wrappedSrv);
        dev->DestroyTexture(wrappedTex2D);
        extSrv->Release();
        extTex2D->Release();
    }

    // 3. Verify saveAndRestoreState preserves host D3D11 pipeline state across Offscreen, DrawBatch, UpdateTextureRegion, and Readback
    D3D11_TEXTURE2D_DESC hostTd{};
    hostTd.Width = 64u;
    hostTd.Height = 64u;
    hostTd.MipLevels = 1u;
    hostTd.ArraySize = 1u;
    hostTd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    hostTd.SampleDesc.Count = 1u;
    hostTd.Usage = D3D11_USAGE_DEFAULT;
    hostTd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* hostTex = nullptr;
    ID3D11Texture2D* hostSrvTex = nullptr;
    ID3D11RenderTargetView* hostRtv = nullptr;
    ID3D11ShaderResourceView* hostSrv = nullptr;
    M4_CHECK(SUCCEEDED(d3dDev->CreateTexture2D(&hostTd, nullptr, &hostTex)) && hostTex);
    M4_CHECK(SUCCEEDED(d3dDev->CreateTexture2D(&hostTd, nullptr, &hostSrvTex)) && hostSrvTex);
    M4_CHECK(SUCCEEDED(d3dDev->CreateRenderTargetView(hostTex, nullptr, &hostRtv)) && hostRtv);
    M4_CHECK(SUCCEEDED(d3dDev->CreateShaderResourceView(hostSrvTex, nullptr, &hostSrv)) && hostSrv);

    d3dCtx->OMSetRenderTargets(1u, &hostRtv, nullptr);
    d3dCtx->PSSetShaderResources(0u, 1u, &hostSrv);
    const D3D11_VIEWPORT hostVp{5.0f, 7.0f, 33.0f, 29.0f, 0.0f, 1.0f};
    d3dCtx->RSSetViewports(1u, &hostVp);
    const D3D11_RECT hostScissor{1, 2, 30, 28};
    d3dCtx->RSSetScissorRects(1u, &hostScissor);

    // UpdateTextureRegion with saveAndRestoreState=true must restore hostSrv!
    dev->UpdateTextureRegion(texR8Mip, aero::RectU32{0u, 0u, 2u, 2u}, r8Patch.data(), 2u);
    {
        ID3D11ShaderResourceView* checkSrv = nullptr;
        d3dCtx->PSGetShaderResources(0u, 1u, &checkSrv);
        M4_CHECK(checkSrv == hostSrv);
        if (checkSrv) checkSrv->Release();
    }

    aero::RenderTargetDesc rtDesc{};
    rtDesc.width = 320u;
    rtDesc.height = 240u;
    rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = dev->CreateRenderTarget(rtDesc);
    M4_CHECK(rt.IsValid());

    auto view = aero::CreateView(aero::ViewConfig{dev, nullptr, nullptr, 320u, 240u});
    M4_CHECK(view != nullptr);
    {
        aero::VisualWorld w(nullptr, view->ResourceStore());
        BuildRichScene(w, true, true);
        view->AttachVisualWorld(&w);
        view->Update(0.016);

        dev->BeginFrame(7u, 1u);
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D11, d3dCtx, nullptr, 1u};
        view->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
        view->RenderMainPass(cmdCtx, rt);
        dev->EndFrame();
        view->AttachVisualWorld(nullptr);
    }
    M4_CHECK(dev->DrawBatchCount() > 0u);
    M4_CHECK(dev->StateRestoreCount() > 0u);

    std::vector<std::uint8_t> px;
    M4_CHECK(dev->ReadbackRenderTargetRgba8(rt, 320u, 240u, px));
    M4_CHECK(HasNonZeroPixels(px) && HasNonUniformPixels(px));

    // Check host state STILL restored cleanly even after ReadbackRenderTargetRgba8!
    ID3D11RenderTargetView* restoredRtv = nullptr;
    ID3D11ShaderResourceView* restoredSrv = nullptr;
    D3D11_VIEWPORT restoredVp{};
    UINT vpCount = 1u;
    D3D11_RECT restoredScissor{};
    UINT scCount = 1u;
    d3dCtx->OMGetRenderTargets(1u, &restoredRtv, nullptr);
    d3dCtx->PSGetShaderResources(0u, 1u, &restoredSrv);
    d3dCtx->RSGetViewports(&vpCount, &restoredVp);
    d3dCtx->RSGetScissorRects(&scCount, &restoredScissor);
    M4_CHECK(restoredRtv == hostRtv);
    M4_CHECK(restoredSrv == hostSrv);
    M4_CHECK(vpCount == 1u && std::fabs(restoredVp.TopLeftX - 5.0f) < 1e-3f && std::fabs(restoredVp.Width - 33.0f) < 1e-3f);
    M4_CHECK(scCount == 1u && restoredScissor.left == 1 && restoredScissor.right == 30);
    if (restoredRtv) restoredRtv->Release();
    if (restoredSrv) restoredSrv->Release();
    d3dCtx->OMSetRenderTargets(0u, nullptr, nullptr);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    d3dCtx->PSSetShaderResources(0u, 1u, &nullSrv);
    hostSrv->Release();
    hostRtv->Release();
    hostSrvTex->Release();
    hostTex->Release();

    // 4. CustomShader (.ashader DXBC + missing-DXBC GLSL-only rejection + native PS + limits)
    const auto ashaderDxbc = BuildTestAshaderContainer(
        aero::ShaderTargetFormat::Dxbc,
        aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Dxbc, aero::ShaderStage::Vertex),
        aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Dxbc, aero::ShaderStage::Pixel));
    aero::CustomShaderPackage csPkg{};
    csPkg.shaderKey = 0x5544332211ULL;
    csPkg.backend = aero::BackendKind::D3D11;
    csPkg.pixelBytecode = ashaderDxbc.data();
    csPkg.pixelBytecodeSize = ashaderDxbc.size();
    csPkg.userParamBytes = 64u;
    csPkg.customTextureSlots = 2u;
    const aero::CustomShaderHandle csH = dev->RegisterCustomShader(csPkg);
    M4_CHECK(csH.IsValid());
    dev->UnregisterCustomShader(csH);

    // .ashader containing ONLY Glsl330 must be rejected (never passed to CreatePixelShader!)
    const auto ashaderGlslOnly = BuildTestAshaderContainer(
        aero::ShaderTargetFormat::Glsl330,
        aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Vertex),
        aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Pixel));
    aero::CustomShaderPackage glslOnlyPkg = csPkg;
    glslOnlyPkg.pixelBytecode = ashaderGlslOnly.data();
    glslOnlyPkg.pixelBytecodeSize = ashaderGlslOnly.size();
    M4_CHECK(!dev->RegisterCustomShader(glslOnlyPkg).IsValid());

    aero::CustomShaderPackage badPkg = csPkg;
    badPkg.userParamBytes = 129u;
    M4_CHECK(!dev->RegisterCustomShader(badPkg).IsValid());
    badPkg = csPkg;
    badPkg.customTextureSlots = 3u;
    M4_CHECK(!dev->RegisterCustomShader(badPkg).IsValid());

    // 5. OutputColorEncoding targets (LinearSRGB, HdrScRgb, HdrPq10) + RGBA16F/RGB10A2 readback
    for (const auto enc : {
             aero::OutputColorEncoding::LinearSRGB,
             aero::OutputColorEncoding::HdrScRgb,
             aero::OutputColorEncoding::HdrPq10}) {
        aero::RenderTargetDesc encRt{};
        encRt.width = 64u;
        encRt.height = 64u;
        encRt.outputEncoding = enc;
        encRt.paperWhiteNits = 200.0f;
        encRt.format = (enc == aero::OutputColorEncoding::HdrScRgb)
            ? aero::TextureFormat::RGBA16F
            : ((enc == aero::OutputColorEncoding::HdrPq10)
                ? aero::TextureFormat::RGB10A2_UNORM
                : aero::TextureFormat::RGBA8_UNORM);
        const aero::RenderTargetHandle h = dev->CreateRenderTarget(encRt);
        M4_CHECK(h.IsValid());
        dev->BeginFrame(8u, 2u);
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D11, d3dCtx, nullptr, 2u};
        dev->BeginOffscreenPass(cmdCtx, h, aero::ClearDesc{aero::Color{0.2f, 0.4f, 0.8f, 1.0f}, true});
        dev->EndOffscreenPass(cmdCtx, h);
        dev->EndFrame();
        std::vector<std::uint8_t> encPx;
        M4_CHECK(dev->ReadbackRenderTargetRgba8(h, 64u, 64u, encPx));
        // Clear was (0.2, 0.4, 0.8, 1.0) -> R~51, G~102, B~204, A~255
        M4_CHECK(encPx[0] >= 40u && encPx[0] <= 65u);
        M4_CHECK(encPx[1] >= 90u && encPx[1] <= 115u);
        M4_CHECK(encPx[2] >= 190u && encPx[2] <= 220u);
        dev->DestroyRenderTarget(h);
    }

    dev->DestroyTexture(texR8Mip);
    dev->DestroyRenderTarget(rt);
    view.reset();
    dev->Shutdown();

    // 6. D3D11RenderContext windowed DXGI_SWAP_EFFECT_FLIP_DISCARD + Resize + Capture
    aero::DisplaySurfaceConfig winCfg{};
    winCfg.title = "M4 D3D11 Flip Test";
    winCfg.width = 240u;
    winCfg.height = 180u;
    winCfg.headless = false;
    winCfg.allowHeadlessFallback = true;
    std::string diag;
    auto surface = aero::DisplaySurfaceFactory::CreateDisplaySurface(winCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M4_CHECK(surface != nullptr && surface->IsInitialized());

    aero::RenderContextConfig ctxCfg{};
    ctxCfg.requestedBackend = aero::RequestedBackend::D3D11;
    ctxCfg.surface = surface.get();
    ctxCfg.width = 240u;
    ctxCfg.height = 180u;
    ctxCfg.enableVsync = false;
    auto ctx11 = aero::RenderContextFactory::CreateRenderContext(ctxCfg, &diag);
    M4_CHECK(ctx11 != nullptr && ctx11->IsInitialized() && ctx11->Kind() == aero::BackendKind::D3D11);

    auto winView = aero::CreateView(aero::ViewConfig{ctx11->SharedDevice(), nullptr, nullptr, 240u, 180u});
    M4_CHECK(winView != nullptr);
    aero::VisualWorld wWin(nullptr, winView->ResourceStore());
    BuildRichScene(wWin, true, true);
    winView->AttachVisualWorld(&wWin);
    winView->Update(0.016);

    for (int i = 0; i < 3; ++i) {
        const aero::RenderTargetHandle backRt = ctx11->AcquireNextFrame();
        M4_CHECK(backRt.IsValid());
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D11, nullptr, nullptr, ctx11->FrameInFlightIndex()};
        winView->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
        winView->RenderMainPass(cmdCtx, backRt);
        ctx11->Present(backRt);
    }
    std::vector<std::uint8_t> cap;
    std::uint32_t capW = 0u, capH = 0u;
    M4_CHECK(ctx11->CaptureBackbufferRgba8(cap, capW, capH));
    M4_CHECK(capW == 240u && capH == 180u && HasNonZeroPixels(cap) && HasNonUniformPixels(cap));

    ctx11->Resize(300u, 200u);
    winView->Resize(300u, 200u, 1.0f);
    winView->Update(0.016);
    {
        const aero::RenderTargetHandle backRt = ctx11->AcquireNextFrame();
        M4_CHECK(backRt.IsValid());
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D11, nullptr, nullptr, ctx11->FrameInFlightIndex()};
        winView->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
        winView->RenderMainPass(cmdCtx, backRt);
        ctx11->Present(backRt);
    }
    M4_CHECK(ctx11->CaptureBackbufferRgba8(cap, capW, capH));
    M4_CHECK(capW == 300u && capH == 200u && HasNonZeroPixels(cap));

    winView->AttachVisualWorld(nullptr);
    winView.reset();
    ctx11->Shutdown();
    surface->Shutdown();
    return true;
}

bool TestD3D12DebugLayerAndDxilSmoke() {
    auto dev = std::make_shared<aero::D3D12RenderDevice>();
    aero::D3D12RenderDeviceConfig cfg{};
    cfg.enableDebugLayer = true;
    cfg.saveAndRestoreState = true;
    M4_CHECK(dev->Initialize(cfg));
    M4_CHECK(dev->IsInitialized());
    M4_CHECK(dev->IsDebugLayerActive());
    M4_CHECK(dev->HasInfoQueue());
    M4_CHECK(dev->Kind() == aero::BackendKind::D3D12);

    const aero::DeviceCaps& caps = dev->Caps();
    M4_CHECK(caps.ndcYUp && caps.ndcZZeroToOne && caps.textureOriginTopLeft);
    M4_CHECK(caps.supportsDynamicRendering && caps.supportsBindless && caps.supportsPersistentMap);
    M4_CHECK(caps.supportsHdrScRgb && caps.supportsHdrPq10);
    M4_CHECK(caps.supportsBc1To3 && caps.supportsBc4To5 && caps.supportsBc6To7);

    // Test all required texture formats including dual UNORM/SRGB and BC1-BC7
    const std::array<std::uint8_t, 16> bc1Block{};
    const std::array<std::uint8_t, 16> bc7Block{};
    const std::array<std::uint8_t, 64> rgba8Pixels{};
    const std::array<std::uint8_t, 16> r8Pixels{255u, 128u, 64u, 255u, 255u, 128u, 64u, 255u, 255u, 128u, 64u, 255u, 255u, 128u, 64u, 255u};
    const std::array<std::uint16_t, 16> rgba16fPixels{};
    const std::array<std::uint32_t, 4> rgb10a2Pixels{};

    auto makeTex = [&](aero::TextureFormat fmt, std::uint32_t w, std::uint32_t h, const void* data) {
        aero::TextureDesc td{};
        td.width = w;
        td.height = h;
        td.format = fmt;
        return dev->CreateTexture(td, data);
    };

    const aero::TextureHandle tRgba8 = makeTex(aero::TextureFormat::RGBA8_UNORM, 4u, 4u, rgba8Pixels.data());
    const aero::TextureHandle tRgba8Srgb = makeTex(aero::TextureFormat::RGBA8_SRGB, 4u, 4u, rgba8Pixels.data());
    const aero::TextureHandle tBgra8 = makeTex(aero::TextureFormat::BGRA8_UNORM, 4u, 4u, rgba8Pixels.data());
    const aero::TextureHandle tBgra8Srgb = makeTex(aero::TextureFormat::BGRA8_SRGB, 4u, 4u, rgba8Pixels.data());
    const aero::TextureHandle tR8 = makeTex(aero::TextureFormat::R8_UNORM, 4u, 4u, r8Pixels.data());
    const aero::TextureHandle t16f = makeTex(aero::TextureFormat::RGBA16F, 2u, 2u, rgba16fPixels.data());
    const aero::TextureHandle t10a2 = makeTex(aero::TextureFormat::RGB10A2_UNORM, 2u, 2u, rgb10a2Pixels.data());
    const std::array<std::uint8_t, 48> bc7MipData{};
    const aero::TextureHandle tBc1 = makeTex(aero::TextureFormat::BC1_UNORM, 4u, 4u, bc1Block.data());
    aero::TextureDesc bc7MipDesc{};
    bc7MipDesc.width = 4u;
    bc7MipDesc.height = 4u;
    bc7MipDesc.mipLevels = 3u;
    bc7MipDesc.format = aero::TextureFormat::BC7_UNORM;
    const aero::TextureHandle tBc7 = dev->CreateTexture(bc7MipDesc, bc7MipData.data());
    M4_CHECK(tRgba8.IsValid() && tRgba8Srgb.IsValid() && tBgra8.IsValid() && tBgra8Srgb.IsValid());
    M4_CHECK(tR8.IsValid() && t16f.IsValid() && t10a2.IsValid() && tBc1.IsValid() && tBc7.IsValid());

    // Reject .ashader containing ONLY Glsl330 on D3D12
    {
        const auto ashaderGlslOnly = BuildTestAshaderContainer(
            aero::ShaderTargetFormat::Glsl330,
            aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Vertex),
            aero::GetBuiltinShaderBlob(aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Pixel));
        aero::CustomShaderPackage badPkg{};
        badPkg.shaderKey = 0xDEADBEEF0012ULL;
        badPkg.backend = aero::BackendKind::D3D12;
        badPkg.pixelBytecode = ashaderGlslOnly.data();
        badPkg.pixelBytecodeSize = ashaderGlslOnly.size();
        badPkg.userParamBytes = 64u;
        badPkg.customTextureSlots = 2u;
        M4_CHECK(!dev->RegisterCustomShader(badPkg).IsValid());
    }

    // Render full IView scene with standalone BackdropBlur + GPU PlasmaBrush, plus null-SceneColor frosted fallback
    aero::RenderTargetDesc rtDesc{};
    rtDesc.width = 320u;
    rtDesc.height = 240u;
    rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = dev->CreateRenderTarget(rtDesc);
    M4_CHECK(rt.IsValid());

    auto viewStandalone = aero::CreateView(aero::ViewConfig{dev, nullptr, nullptr, 320u, 240u});
    auto viewEngine = aero::CreateView(aero::ViewConfig{dev, nullptr, nullptr, 320u, 240u});
    viewEngine->SetStandaloneSelfBackdropCapture(false);

    aero::VisualWorld w1(nullptr, viewStandalone->ResourceStore());
    BuildRichScene(w1, true, true);
    viewStandalone->AttachVisualWorld(&w1);
    viewStandalone->Update(0.016);

    aero::VisualWorld w2(nullptr, viewEngine->ResourceStore());
    BuildRichScene(w2, true, true);
    viewEngine->AttachVisualWorld(&w2);
    viewEngine->Update(0.016);

    dev->BeginFrame(1u, 1u);
    const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D12, dev->ActiveCommandList(), nullptr, 1u};
    viewStandalone->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
    viewStandalone->RenderMainPass(cmdCtx, rt);
    dev->EndFrame();

    std::vector<std::uint8_t> px1;
    M4_CHECK(dev->ReadbackRenderTargetRgba8(rt, 320u, 240u, px1));
    M4_CHECK(HasNonZeroPixels(px1) && HasNonUniformPixels(px1));

    // Engine mode with optSceneColor = nullptr (frosted fallback)
    dev->BeginFrame(2u, 2u);
    const aero::NativeCommandContext cmdCtx2{aero::BackendKind::D3D12, dev->ActiveCommandList(), nullptr, 2u};
    viewEngine->RenderOffscreen(cmdCtx2, aero::TextureHandle::Invalid());
    viewEngine->RenderMainPass(cmdCtx2, rt);
    dev->EndFrame();

    std::vector<std::uint8_t> px2;
    M4_CHECK(dev->ReadbackRenderTargetRgba8(rt, 320u, 240u, px2));
    M4_CHECK(HasNonZeroPixels(px2) && HasNonUniformPixels(px2));

    // Test OutputColorEncoding targets (LinearSRGB, HdrScRgb, HdrPq10) + sRGB image view selection
    for (const auto enc : {
             aero::OutputColorEncoding::LinearSRGB,
             aero::OutputColorEncoding::HdrScRgb,
             aero::OutputColorEncoding::HdrPq10}) {
        aero::RenderTargetDesc encRt{};
        encRt.width = 64u;
        encRt.height = 64u;
        encRt.outputEncoding = enc;
        encRt.paperWhiteNits = 200.0f;
        encRt.format = (enc == aero::OutputColorEncoding::HdrScRgb)
            ? aero::TextureFormat::RGBA16F
            : ((enc == aero::OutputColorEncoding::HdrPq10)
                ? aero::TextureFormat::RGB10A2_UNORM
                : aero::TextureFormat::RGBA8_UNORM);
        const aero::RenderTargetHandle h = dev->CreateRenderTarget(encRt);
        M4_CHECK(h.IsValid());
        dev->BeginFrame(3u + static_cast<std::uint64_t>(enc), 0u);
        const aero::NativeCommandContext ec{aero::BackendKind::D3D12, dev->ActiveCommandList(), nullptr, 0u};
        dev->BeginOffscreenPass(ec, h, aero::ClearDesc{aero::Color{0.25f, 0.50f, 0.75f, 1.0f}, true});
        dev->EndOffscreenPass(ec, h);
        dev->EndFrame();
        std::vector<std::uint8_t> ep;
        M4_CHECK(dev->ReadbackRenderTargetRgba8(h, 64u, 64u, ep));
        M4_CHECK(ep[0] >= 50u && ep[0] <= 80u);
        M4_CHECK(ep[1] >= 115u && ep[1] <= 145u);
        M4_CHECK(ep[2] >= 175u && ep[2] <= 210u);
        dev->DestroyRenderTarget(h);
    }

    M4_CHECK(dev->PsoCacheSize() >= 2u);
    const std::size_t errWarn = dev->DebugErrorAndWarningCount();
    if (errWarn > 0u) {
        std::vector<aero::D3D12DebugMessage> msgs;
        dev->DrainDebugMessages(msgs);
        for (const auto& m : msgs) {
            std::cerr << "[D3D12Debug] sev=" << m.severity << " id=" << m.id << " " << m.description << "\n";
        }
    }
    M4_CHECK(errWarn == 0u);

    viewStandalone->AttachVisualWorld(nullptr);
    viewEngine->AttachVisualWorld(nullptr);
    viewStandalone.reset();
    viewEngine.reset();
    dev->DestroyRenderTarget(rt);
    for (const auto th : {tRgba8, tRgba8Srgb, tBgra8, tBgra8Srgb, tR8, t16f, t10a2, tBc1, tBc7}) {
        dev->DestroyTexture(th);
    }
    dev->WaitForGpuIdle();
    M4_CHECK(dev->DebugErrorAndWarningCount() == 0u);
    dev->Shutdown();
    return true;
}

bool TestD3D12RingWraparoundDeferredReleaseAndOverflow() {
    auto dev = std::make_shared<aero::D3D12RenderDevice>();
    aero::D3D12RenderDeviceConfig cfg{};
    cfg.enableDebugLayer = true;
    cfg.ringUploadBytesPerSlot = 64u * 1024u; // small slot size to trigger upload page growth
    cfg.ringSrvDescriptorsPerSlot = 64u;     // small SRV ring to exercise overflow SRV heap
    cfg.initialQuadCapacity = 256u;
    M4_CHECK(dev->Initialize(cfg));
    M4_CHECK(dev->IsDebugLayerActive());

    aero::RenderTargetDesc rtDesc{};
    rtDesc.width = 160u;
    rtDesc.height = 120u;
    rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = dev->CreateRenderTarget(rtDesc);
    M4_CHECK(rt.IsValid());

    std::uint64_t prevGen = dev->BeginFrameGeneration();
    for (std::uint32_t frame = 1u; frame <= 10u; ++frame) {
        dev->BeginFrame(frame, frame % 3u);
        const std::uint64_t gen = dev->BeginFrameGeneration();
        M4_CHECK(gen > prevGen);
        prevGen = gen;

        std::size_t offA = 0u;
        void* ptrA = dev->MapVertices(4u * sizeof(aero::AeroVertex), offA);
        M4_CHECK(ptrA != nullptr);
        const std::uint32_t col = 0xFF2080F0u;
        const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
        std::array<aero::AeroVertex, 4> q{
            aero::AeroVertex{10.0f, 10.0f, 0.0f, 0.0f, col, prim, 0u},
            aero::AeroVertex{150.0f, 10.0f, 1.0f, 0.0f, col, prim, 0u},
            aero::AeroVertex{150.0f, 110.0f, 1.0f, 1.0f, col, prim, 0u},
            aero::AeroVertex{10.0f, 110.0f, 0.0f, 1.0f, col, prim, 0u},
        };
        std::memcpy(ptrA, q.data(), sizeof(q));
        dev->UnmapVertices();

        std::size_t offOverflow = 0u;
        void* ptrOverflow = dev->MapVertices(96u * 1024u, offOverflow);
        M4_CHECK(ptrOverflow != nullptr && offOverflow >= 4u * sizeof(aero::AeroVertex));
        std::memset(ptrOverflow, 0, 96u * 1024u);
        dev->UnmapVertices();

        std::array<std::uint8_t, 64> texPx{};
        std::fill(texPx.begin(), texPx.end(), static_cast<std::uint8_t>(40u + frame * 10u));
        aero::TextureDesc td{};
        td.width = 4u;
        td.height = 4u;
        td.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::TextureHandle dynTex = dev->CreateTexture(td, texPx.data());
        M4_CHECK(dynTex.IsValid());
        const std::array<std::uint8_t, 16> subPx{255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u};
        dev->UpdateTextureRegion(dynTex, aero::RectU32{0u, 0u, 2u, 2u}, subPx.data(), 8u);

        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D12, dev->ActiveCommandList(), nullptr, frame % 3u};
        dev->BeginOffscreenPass(cmdCtx, rt, aero::ClearDesc{aero::Color{0.05f, 0.05f, 0.08f, 1.0f}, true});

        aero::RenderBatchCommand batch{};
        batch.pipeline = aero::RenderPipelineKind::UberUi;
        batch.vertexByteOffset = offA;
        batch.vertexCount = 4u;
        batch.indexCount = 6u;
        batch.imageTex = dynTex;
        batch.viewportWidth = 160.0f;
        batch.viewportHeight = 120.0f;
        // Draw 36 times in frame 1 to exceed 64 SRV descriptors per slot and test overflow SRV heap
        const std::uint32_t draws = (frame == 1u) ? 36u : 1u;
        for (std::uint32_t d = 0u; d < draws; ++d) {
            dev->DrawBatch(cmdCtx, batch);
        }
        dev->EndOffscreenPass(cmdCtx, rt);
        dev->EndFrame();

        // Destroy right after EndFrame while GPU may still execute this frame -> must defer safely
        dev->DestroyTexture(dynTex);
    }

    M4_CHECK(dev->RingGrowthCount() > 0u);
    std::vector<std::uint8_t> px;
    M4_CHECK(dev->ReadbackRenderTargetRgba8(rt, 160u, 120u, px));
    M4_CHECK(HasNonZeroPixels(px) && HasNonUniformPixels(px));
    M4_CHECK(dev->DebugErrorAndWarningCount() == 0u);

    dev->DestroyRenderTarget(rt);
    dev->WaitForGpuIdle();
    M4_CHECK(dev->DebugErrorAndWarningCount() == 0u);
    dev->Shutdown();
    return true;
}

struct ExternalHostMock {
    ID3D12Device* device = nullptr;
    ID3D12DescriptorHeap* srvHeap = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
    UINT incSize = 0u;
    std::vector<bool> usedSlots;
    std::uint32_t allocCount = 0u;
    std::uint32_t freeCount = 0u;
    std::uint32_t restoreCount = 0u;
    ID3D12GraphicsCommandList* lastRestoredCl = nullptr;

    static bool AllocateDesc(
        void* userData,
        std::uint32_t& outSlot,
        std::uint64_t& outCpu,
        std::uint64_t& outGpu) noexcept {
        auto* self = static_cast<ExternalHostMock*>(userData);
        for (std::uint32_t i = 0u; i < self->usedSlots.size(); ++i) {
            if (!self->usedSlots[i]) {
                self->usedSlots[i] = true;
                outSlot = i;
                outCpu = self->cpuStart.ptr + static_cast<std::uint64_t>(i) * self->incSize;
                outGpu = self->gpuStart.ptr + static_cast<std::uint64_t>(i) * self->incSize;
                self->allocCount += 1u;
                return true;
            }
        }
        return false;
    }

    static void FreeDesc(void* userData, std::uint32_t slot) noexcept {
        auto* self = static_cast<ExternalHostMock*>(userData);
        if (slot < self->usedSlots.size() && self->usedSlots[slot]) {
            self->usedSlots[slot] = false;
            self->freeCount += 1u;
        }
    }

    static void RestoreState(void* userData, void* commandList) noexcept {
        auto* self = static_cast<ExternalHostMock*>(userData);
        self->restoreCount += 1u;
        self->lastRestoredCl = static_cast<ID3D12GraphicsCommandList*>(commandList);
    }
};

bool TestD3D12ExternalBindlessAndSaveRestoreState() {
    HMODULE d3d12Mod = LoadLibraryA("d3d12.dll");
    HMODULE dxgiMod = LoadLibraryA("dxgi.dll");
    M4_CHECK(d3d12Mod != nullptr && dxgiMod != nullptr);

    auto pfnDbg = reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(GetProcAddress(d3d12Mod, "D3D12GetDebugInterface"));
    auto pfnCreateDev = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12Mod, "D3D12CreateDevice"));
    M4_CHECK(pfnCreateDev != nullptr);
    if (pfnDbg) {
        ID3D12Debug* dbg = nullptr;
        if (SUCCEEDED(pfnDbg(__uuidof(ID3D12Debug), reinterpret_cast<void**>(&dbg))) && dbg) {
            dbg->EnableDebugLayer();
            dbg->Release();
        }
    }

    ID3D12Device* extDev = nullptr;
    M4_CHECK(SUCCEEDED(pfnCreateDev(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&extDev))) && extDev);

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* extQueue = nullptr;
    ID3D12Fence* extFence = nullptr;
    ID3D12CommandAllocator* extAlloc = nullptr;
    ID3D12GraphicsCommandList* extCl = nullptr;
    ID3D12DescriptorHeap* extSrvHeap = nullptr;
    M4_CHECK(SUCCEEDED(extDev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&extQueue))));
    M4_CHECK(SUCCEEDED(extDev->CreateFence(0u, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&extFence))));
    M4_CHECK(SUCCEEDED(extDev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&extAlloc))));
    M4_CHECK(SUCCEEDED(extDev->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, extAlloc, nullptr, __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&extCl))));
    extCl->Close();

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 64u;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    M4_CHECK(SUCCEEDED(extDev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&extSrvHeap))));

    ExternalHostMock mock{};
    mock.device = extDev;
    mock.srvHeap = extSrvHeap;
    mock.cpuStart = extSrvHeap->GetCPUDescriptorHandleForHeapStart();
    mock.gpuStart = extSrvHeap->GetGPUDescriptorHandleForHeapStart();
    mock.incSize = extDev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    mock.usedSlots.assign(64u, false);

    D3D12_HEAP_PROPERTIES defHp{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1u, 1u};
    D3D12_RESOURCE_DESC texRd{};
    texRd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texRd.Width = 16u;
    texRd.Height = 16u;
    texRd.DepthOrArraySize = 1u;
    texRd.MipLevels = 1u;
    texRd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texRd.SampleDesc.Count = 1u;
    ID3D12Resource* extTexRes = nullptr;
    M4_CHECK(SUCCEEDED(extDev->CreateCommittedResource(
        &defHp, D3D12_HEAP_FLAG_NONE, &texRd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&extTexRes))));
    mock.usedSlots[0] = true;
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1u;
    extDev->CreateShaderResourceView(extTexRes, &srvDesc, mock.cpuStart);

    {
        aero::D3D12RenderDevice dev;
        aero::D3D12RenderDeviceConfig cfg{};
        cfg.device = extDev;
        cfg.commandQueue = extQueue;
        cfg.frameFence = extFence;
        cfg.enableDebugLayer = true;
        cfg.saveAndRestoreState = true;
        cfg.externalDescriptors.userData = &mock;
        cfg.externalDescriptors.allocateDescriptor = &ExternalHostMock::AllocateDesc;
        cfg.externalDescriptors.freeDescriptor = &ExternalHostMock::FreeDesc;
        cfg.externalDescriptors.externalSrvHeap = extSrvHeap;
        cfg.hostStateCallbacks.userData = &mock;
        cfg.hostStateCallbacks.restoreHostState = &ExternalHostMock::RestoreState;
        M4_CHECK(dev.Initialize(cfg));
        M4_CHECK(dev.IsDebugLayerActive());
        M4_CHECK(mock.allocCount >= 1u); // fallbackWhiteTex_

        const aero::TextureHandle wrapped = dev.WrapExternalResource(
            extTexRes,
            16u,
            16u,
            aero::TextureFormat::RGBA8_UNORM,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            mock.gpuStart.ptr);
        M4_CHECK(wrapped.IsValid());
        M4_CHECK(dev.GetNativeResource(wrapped) == extTexRes);
        M4_CHECK(dev.GetTextureResourceState(wrapped) == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // Also wrap a second resource WITHOUT external GPU descriptor to verify mixed-heap fallback
        const aero::TextureHandle wrappedNoExtGpu = dev.WrapExternalResource(
            extTexRes,
            16u,
            16u,
            aero::TextureFormat::RGBA8_UNORM,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            0u);
        M4_CHECK(wrappedNoExtGpu.IsValid());

        aero::RenderTargetDesc rtDesc{};
        rtDesc.width = 64u;
        rtDesc.height = 64u;
        rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtDesc);
        M4_CHECK(rt.IsValid());

        const std::array<std::uint8_t, 16> texBytes{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
        aero::TextureDesc td{};
        td.width = 2u;
        td.height = 2u;
        td.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::TextureHandle ownedTex1 = dev.CreateTexture(td, texBytes.data());
        const aero::TextureHandle ownedTex2 = dev.CreateTexture(td, texBytes.data());
        M4_CHECK(ownedTex1.IsValid() && ownedTex2.IsValid());
        dev.DestroyTexture(ownedTex1);
        M4_CHECK(dev.PendingReleaseCount() >= 1u);
        M4_CHECK(mock.freeCount == 0u);

        // Frame 1 on external command list (includes create->destroy purge test!)
        const aero::TextureHandle transientTex = dev.CreateTexture(td, texBytes.data());
        M4_CHECK(transientTex.IsValid());
        dev.DestroyTexture(transientTex);

        M4_CHECK(SUCCEEDED(extAlloc->Reset()));
        M4_CHECK(SUCCEEDED(extCl->Reset(extAlloc, nullptr)));
        dev.BeginFrame(1u, 1u);
        std::size_t vOff = 0u;
        void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
        M4_CHECK(vp != nullptr);
        const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad);
        std::array<aero::AeroVertex, 4> q{
            aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, prim, 0u},
            aero::AeroVertex{64.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, prim, 0u},
            aero::AeroVertex{64.0f, 64.0f, 1.0f, 1.0f, 0xFFFFFFFFu, prim, 0u},
            aero::AeroVertex{0.0f, 64.0f, 0.0f, 1.0f, 0xFFFFFFFFu, prim, 0u},
        };
        std::memcpy(vp, q.data(), sizeof(q));
        dev.UnmapVertices();

        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D12, extCl, nullptr, 1u};
        const std::uint32_t restoresBeforePass = mock.restoreCount;
        dev.BeginOffscreenPass(cmdCtx, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 0.0f}, true});
        aero::RenderBatchCommand batch{};
        batch.pipeline = aero::RenderPipelineKind::UberUi;
        batch.vertexByteOffset = vOff;
        batch.vertexCount = 4u;
        batch.indexCount = 6u;
        batch.imageTex = wrapped;
        batch.viewportWidth = 64.0f;
        batch.viewportHeight = 64.0f;
        dev.DrawBatch(cmdCtx, batch);
        // hostStateCallbacks.restoreHostState MUST NOT fire mid-offscreen-pass between batches!
        M4_CHECK(mock.restoreCount == restoresBeforePass);
        batch.imageTex = wrappedNoExtGpu;
        dev.DrawBatch(cmdCtx, batch);
        M4_CHECK(mock.restoreCount == restoresBeforePass);
        dev.EndOffscreenPass(cmdCtx, rt);
        M4_CHECK(mock.restoreCount == restoresBeforePass + 1u);
        dev.EndFrame();

        extCl->Close();
        ID3D12CommandList* lists[1]{extCl};
        extQueue->ExecuteCommandLists(1u, lists);
        M4_CHECK(SUCCEEDED(extQueue->Signal(extFence, 1u)));
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        M4_CHECK(ev != nullptr);
        if (extFence->GetCompletedValue() < 1u) {
            extFence->SetEventOnCompletion(1u, ev);
            WaitForSingleObject(ev, INFINITE);
        }

        M4_CHECK(mock.restoreCount > 0u && mock.lastRestoredCl == extCl);
        M4_CHECK(dev.StateRestoreCount() > 0u);

        // Next BeginFrame should reclaim deferred descriptors from completed fence 1
        dev.BeginFrame(2u, 2u);
        const std::uint32_t freesAfterFence1 = mock.freeCount;
        M4_CHECK(freesAfterFence1 >= 1u);

        // Frame 2: destroying ownedTex2 while extFence == 1 MUST NOT free on BeginFrame(3) until extFence >= 2!
        dev.DestroyTexture(ownedTex2);
        dev.EndFrame();
        dev.BeginFrame(3u, 0u);
        M4_CHECK(mock.freeCount == freesAfterFence1);
        dev.EndFrame();

        M4_CHECK(SUCCEEDED(extQueue->Signal(extFence, 2u)));
        if (extFence->GetCompletedValue() < 2u) {
            extFence->SetEventOnCompletion(2u, ev);
            WaitForSingleObject(ev, INFINITE);
        }
        CloseHandle(ev);

        dev.BeginFrame(4u, 1u);
        M4_CHECK(mock.freeCount > freesAfterFence1);
        dev.EndFrame();

        M4_CHECK(dev.DebugErrorAndWarningCount() == 0u);
        dev.DestroyTexture(wrappedNoExtGpu);
        dev.DestroyTexture(wrapped);
        dev.DestroyRenderTarget(rt);
        dev.Shutdown();
    }

    // Verify mixed-heap fallback when externalSrvHeap is set WITHOUT allocateDescriptor
    {
        aero::D3D12RenderDevice devMixed;
        aero::D3D12RenderDeviceConfig cfg{};
        cfg.device = extDev;
        cfg.commandQueue = extQueue;
        cfg.frameFence = extFence;
        cfg.enableDebugLayer = true;
        cfg.saveAndRestoreState = true;
        cfg.externalDescriptors.externalSrvHeap = extSrvHeap;
        M4_CHECK(devMixed.Initialize(cfg));

        const aero::TextureHandle wrapped = devMixed.WrapExternalResource(
            extTexRes, 16u, 16u, aero::TextureFormat::RGBA8_UNORM,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, mock.gpuStart.ptr);
        const aero::RenderTargetHandle rt = devMixed.CreateRenderTarget(aero::RenderTargetDesc{64u, 64u, aero::TextureFormat::RGBA8_UNORM});
        M4_CHECK(wrapped.IsValid() && rt.IsValid());

        M4_CHECK(SUCCEEDED(extAlloc->Reset()));
        M4_CHECK(SUCCEEDED(extCl->Reset(extAlloc, nullptr)));
        devMixed.BeginFrame(1u, 0u);
        constexpr std::size_t kGrowQuads = 1200u; // > initial 1024 quadIb_ capacity to test mid-frame quadIb_ growth on external CL
        std::size_t vOff = 0u;
        void* vp = devMixed.MapVertices(kGrowQuads * 4u * sizeof(aero::AeroVertex), vOff);
        M4_CHECK(vp != nullptr);
        const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad);
        auto* vDst = static_cast<aero::AeroVertex*>(vp);
        for (std::size_t qi = 0u; qi < kGrowQuads; ++qi) {
            vDst[qi * 4u + 0u] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, prim, 0u};
            vDst[qi * 4u + 1u] = aero::AeroVertex{64.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, prim, 0u};
            vDst[qi * 4u + 2u] = aero::AeroVertex{64.0f, 64.0f, 1.0f, 1.0f, 0xFFFFFFFFu, prim, 0u};
            vDst[qi * 4u + 3u] = aero::AeroVertex{0.0f, 64.0f, 0.0f, 1.0f, 0xFFFFFFFFu, prim, 0u};
        }
        devMixed.UnmapVertices();

        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D12, extCl, nullptr, 0u};
        devMixed.BeginOffscreenPass(cmdCtx, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
        aero::RenderBatchCommand batch{};
        batch.pipeline = aero::RenderPipelineKind::UberUi;
        batch.vertexByteOffset = vOff;
        batch.vertexCount = static_cast<std::uint32_t>(kGrowQuads * 4u);
        batch.indexCount = static_cast<std::uint32_t>(kGrowQuads * 6u);
        batch.imageTex = wrapped; // t0 is internal fallbackWhiteTex_ (no extGpuDescPtr), t1 has extGpuDescPtr!
        batch.viewportWidth = 64.0f;
        batch.viewportHeight = 64.0f;
        devMixed.DrawBatch(cmdCtx, batch);
        devMixed.EndOffscreenPass(cmdCtx, rt);
        devMixed.EndFrame();

        extCl->Close();
        ID3D12CommandList* lists[1]{extCl};
        extQueue->ExecuteCommandLists(1u, lists);
        M4_CHECK(SUCCEEDED(extQueue->Signal(extFence, 3u)));
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (extFence->GetCompletedValue() < 3u) {
            extFence->SetEventOnCompletion(3u, ev);
            WaitForSingleObject(ev, INFINITE);
        }
        CloseHandle(ev);

        M4_CHECK(devMixed.DebugErrorAndWarningCount() == 0u);
        devMixed.DestroyTexture(wrapped);
        devMixed.DestroyRenderTarget(rt);
        devMixed.Shutdown();
    }

    extTexRes->Release();
    extSrvHeap->Release();
    extCl->Release();
    extAlloc->Release();
    extFence->Release();
    extQueue->Release();
    extDev->Release();
    FreeLibrary(dxgiMod);
    FreeLibrary(d3d12Mod);
    return true;
}

bool TestBlendingModeAndDropShadowParity() {
    auto renderBlendAndShadow = [](aero::RequestedBackend req, std::vector<std::uint8_t>& outRgba) -> bool {
        aero::DisplaySurfaceConfig hCfg{};
        hCfg.width = 256u;
        hCfg.height = 192u;
        hCfg.headless = true;
        std::string diag;
        auto surf = aero::DisplaySurfaceFactory::CreateDisplaySurface(hCfg, aero::DisplaySurfaceCallbacks{}, &diag);
        if (!surf) return false;

        aero::RenderContextConfig rcCfg{};
        rcCfg.requestedBackend = req;
        rcCfg.surface = surf.get();
        rcCfg.width = 256u;
        rcCfg.height = 192u;
        auto ctx = aero::RenderContextFactory::CreateRenderContext(rcCfg, &diag);
        if (!ctx || !ctx->IsInitialized()) return false;

        auto view = aero::CreateView(aero::ViewConfig{ctx->SharedDevice(), nullptr, nullptr, 256u, 192u});
        if (!view) return false;
        aero::VisualWorld w(nullptr, view->ResourceStore());
        const auto root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 256.0f, 192.0f);
        w.SetBoxStyle(root, PackRgba(60, 100, 140, 255), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

        const std::array<aero::BlendingMode, 4> modes{
            aero::BlendingMode::Normal,
            aero::BlendingMode::Multiply,
            aero::BlendingMode::Screen,
            aero::BlendingMode::Additive};
        for (std::size_t i = 0u; i < 4u; ++i) {
            const auto b = w.CreateNode(aero::VisualKind::Box);
            w.AddChild(root, b);
            w.SetSize(b, 48.0f, 48.0f);
            w.SetMargin(b, 12.0f + static_cast<float>(i) * 56.0f, 20.0f, 0.0f, 0.0f);
            w.SetAlignment(b, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
            w.SetBoxStyle(b, PackRgba(180, 120, 60, 200), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
            w.SetBlendMode(b, modes[i]);
        }

        // DropShadow box to verify u_GlobalFlags bit 2 (textureOriginTopLeft) parity
        const auto dsBox = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, dsBox);
        w.SetSize(dsBox, 96.0f, 48.0f);
        w.SetMargin(dsBox, 80.0f, 96.0f, 0.0f, 0.0f);
        w.SetAlignment(dsBox, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        w.SetBoxStyle(dsBox, PackRgba(230, 230, 240, 255), 0u, 0, 0, 0, 0, 6, 6, 6, 6);
        w.SetEffect(dsBox, aero::UIEffectKind::DropShadow, 10.0f, 8.0f, 90.0f, PackRgba(0, 0, 0, 220), 1.0f);

        view->AttachVisualWorld(&w);
        view->Update(0.016);

        const aero::RenderTargetHandle backRt = ctx->AcquireNextFrame();
        if (!backRt.IsValid()) return false;
        const aero::NativeCommandContext cmdCtx{ctx->Kind(), nullptr, nullptr, ctx->FrameInFlightIndex()};
        view->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
        view->RenderMainPass(cmdCtx, backRt);
        ctx->Present(backRt);

        std::uint32_t rw = 0u, rh = 0u;
        const bool ok = ctx->CaptureBackbufferRgba8(outRgba, rw, rh);
        if (ctx->Kind() == aero::BackendKind::D3D12) {
            auto* d12 = static_cast<aero::D3D12RenderDevice*>(ctx->Device());
            if (d12->DebugErrorAndWarningCount() != 0u) {
                return false;
            }
        }
        view->AttachVisualWorld(nullptr);
        view.reset();
        ctx->Shutdown();
        surf->Shutdown();
        return ok && rw == 256u && rh == 192u;
    };

    std::vector<std::uint8_t> swPx, d11Px, d12Px;
    M4_CHECK(renderBlendAndShadow(aero::RequestedBackend::Software, swPx));
    M4_CHECK(renderBlendAndShadow(aero::RequestedBackend::D3D11, d11Px));
    M4_CHECK(renderBlendAndShadow(aero::RequestedBackend::D3D12, d12Px));

    const double mae11_12 = ComputeMaeRgb(d11Px, d12Px);
    const double maeSw_11 = ComputeMaeRgb(swPx, d11Px);
    const double maeSw_12 = ComputeMaeRgb(swPx, d12Px);
    std::cout << "[BLEND+SHADOW] MAE(D3D11,D3D12)=" << mae11_12
              << " MAE(SW,D3D11)=" << maeSw_11
              << " MAE(SW,D3D12)=" << maeSw_12 << "\n";
    M4_CHECK(mae11_12 < 4.0);
    M4_CHECK(maeSw_11 < 15.0);
    M4_CHECK(maeSw_12 < 15.0);
    return true;
}

bool TestMultiInstanceIViewHostAndCliBackendSelection() {
    M4_CHECK(aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::D3D11));
    M4_CHECK(aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::D3D12));

    const auto order = aero::RenderContextFactory::AutoProbeOrder(false);
    M4_CHECK(order.size() >= 4u);
    M4_CHECK(order[0] == aero::RequestedBackend::D3D11);
    M4_CHECK(order[1] == aero::RequestedBackend::D3D12);
    M4_CHECK(order[2] == aero::RequestedBackend::OpenGL);
    M4_CHECK(order[3] == aero::RequestedBackend::Software);

    aero::DisplaySurfaceConfig surfCfg{};
    surfCfg.width = 160u;
    surfCfg.height = 120u;
    surfCfg.headless = true;
    std::string diag;
    auto surface = aero::DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M4_CHECK(surface != nullptr && surface->IsInitialized());

    // --backend auto -> D3D11 on Windows
    {
        aero::RenderContextConfig cfg{};
        cfg.requestedBackend = aero::RequestedBackend::Auto;
        cfg.surface = surface.get();
        cfg.width = 160u;
        cfg.height = 120u;
        auto ctx = aero::RenderContextFactory::CreateRenderContext(cfg, &diag);
        M4_CHECK(ctx != nullptr && ctx->IsInitialized() && ctx->Kind() == aero::BackendKind::D3D11);
        ctx->Shutdown();
    }

    // Windowed NativeWindowHost with Win32D3D11 and Win32D3D12 Flip SwapChain
    for (auto req : {aero::RequestedBackend::D3D11, aero::RequestedBackend::D3D12}) {
        aero::NativeWindowHost host;
        aero::NativeWindowConfig wcfg{};
        wcfg.title = "M4_Windowed_Check";
        wcfg.width = 128u;
        wcfg.height = 96u;
        wcfg.forceHeadless = false;
        wcfg.allowHeadlessFallback = false;
        wcfg.requestedBackend = req;
        wcfg.clearColor = aero::Color{0.1f, 0.6f, 0.3f, 1.0f};
        M4_CHECK(host.Initialize(wcfg));
        const aero::NativeWindowMode expectedMode = (req == aero::RequestedBackend::D3D11)
            ? aero::NativeWindowMode::Win32D3D11
            : aero::NativeWindowMode::Win32D3D12;
        M4_CHECK(host.Mode() == expectedMode);
        M4_CHECK(host.RenderContext() != nullptr);

        auto* rc = host.RenderContext();
        const aero::RenderTargetHandle rt = rc->AcquireNextFrame();
        M4_CHECK(rt.IsValid());
        aero::NativeCommandContext cmdCtx{rc->Kind(), nullptr, nullptr, rc->FrameInFlightIndex()};
        rc->Device()->BeginOffscreenPass(cmdCtx, rt, aero::ClearDesc{aero::Color{0.1f, 0.7f, 0.3f, 1.0f}, true});
        rc->Device()->EndOffscreenPass(cmdCtx, rt);
        rc->Present(rt);

        std::vector<std::uint8_t> px;
        std::uint32_t rw = 0u, rh = 0u;
        M4_CHECK(rc->CaptureBackbufferRgba8(px, rw, rh));
        M4_CHECK(rw > 0u && rh > 0u && px.size() == static_cast<std::size_t>(rw) * rh * 4u);
        M4_CHECK(px[1] > 120u);
        host.Shutdown();
    }

    // Multi-instance IView sharing one D3D12RenderDevice (3 concurrent views)
    {
        aero::RenderContextConfig cfg{};
        cfg.requestedBackend = aero::RequestedBackend::D3D12;
        cfg.surface = surface.get();
        cfg.width = 160u;
        cfg.height = 120u;
        auto ctx = aero::RenderContextFactory::CreateRenderContext(cfg, &diag);
        M4_CHECK(ctx != nullptr && ctx->IsInitialized() && ctx->Kind() == aero::BackendKind::D3D12);

        auto sharedDev = ctx->SharedDevice();
        auto store = std::make_shared<aero::UIResourceStore>();
        std::array<std::unique_ptr<aero::IView>, 3> views;
        std::array<std::unique_ptr<aero::VisualWorld>, 3> worlds;
        std::array<aero::RenderTargetHandle, 3> rts{};

        for (std::size_t i = 0u; i < 3u; ++i) {
            views[i] = aero::CreateView(aero::ViewConfig{sharedDev, nullptr, store, 160u, 120u});
            worlds[i] = std::make_unique<aero::VisualWorld>(nullptr, store.get());
            BuildRichScene(*worlds[i], (i % 2u) == 0u, true);
            views[i]->AttachVisualWorld(worlds[i].get());
            views[i]->Update(0.016);

            aero::RenderTargetDesc rtd{};
            rtd.width = 160u;
            rtd.height = 120u;
            rtd.format = aero::TextureFormat::RGBA8_UNORM;
            rts[i] = sharedDev->CreateRenderTarget(rtd);
            M4_CHECK(rts[i].IsValid());
        }

        const aero::RenderTargetHandle frameRt = ctx->AcquireNextFrame();
        M4_CHECK(frameRt.IsValid());
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::D3D12, nullptr, nullptr, ctx->FrameInFlightIndex()};
        for (std::size_t i = 0u; i < 3u; ++i) {
            views[i]->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
            views[i]->RenderMainPass(cmdCtx, rts[i]);
        }
        ctx->Present(frameRt);

        auto* d3d12Dev = static_cast<aero::D3D12RenderDevice*>(sharedDev.get());
        for (std::size_t i = 0u; i < 3u; ++i) {
            std::vector<std::uint8_t> px;
            M4_CHECK(d3d12Dev->ReadbackRenderTargetRgba8(rts[i], 160u, 120u, px));
            M4_CHECK(HasNonZeroPixels(px) && HasNonUniformPixels(px));
            views[i]->AttachVisualWorld(nullptr);
            sharedDev->DestroyRenderTarget(rts[i]);
        }
        M4_CHECK(d3d12Dev->DebugErrorAndWarningCount() == 0u);
        ctx->Shutdown();
    }

    surface->Shutdown();
    return true;
}

bool ReadPpmRgb(const std::filesystem::path& p, std::vector<std::uint8_t>& outRgba, std::uint32_t& outW, std::uint32_t& outH) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;
    std::string magic;
    int w = 0, h = 0, maxv = 0;
    ifs >> magic >> w >> h >> maxv;
    if (magic != "P6" || w <= 0 || h <= 0 || maxv != 255) return false;
    ifs.get();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> rgb(n * 3u);
    ifs.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    if (!ifs) return false;
    outW = static_cast<std::uint32_t>(w);
    outH = static_cast<std::uint32_t>(h);
    outRgba.resize(n * 4u);
    for (std::size_t i = 0u; i < n; ++i) {
        outRgba[i * 4u + 0u] = rgb[i * 3u + 0u];
        outRgba[i * 4u + 1u] = rgb[i * 3u + 1u];
        outRgba[i * 4u + 2u] = rgb[i * 3u + 2u];
        outRgba[i * 4u + 3u] = 255u;
    }
    return true;
}

bool TestSamplesParityD3D11AndD3D12() {
    namespace fs = std::filesystem;
#if !defined(AERO_VIEWER_EXE)
    return true;
#else
    const fs::path viewer(AERO_VIEWER_EXE);
    const fs::path samplesDir(AERO_SAMPLES_DIR);
    if (!fs::exists(viewer) || !fs::exists(samplesDir)) {
        return true;
    }

    const fs::path tempDir = fs::path(AERO_TEST_TEMP_DIR) / "m4_parity";
    std::error_code ec;
    fs::create_directories(tempDir, ec);

    const std::array<const char*, 4> sampleNames = {"Buttons", "BackgroundBlur", "BrushShaders", "Menu3D"};
    for (const char* name : sampleNames) {
        const fs::path dir = samplesDir / name;
        if (!fs::exists(dir / "Data" / "MainPage.xaml")) continue;

        auto renderSample = [&](const char* backendCli, std::vector<std::uint8_t>& outRgba, std::uint32_t& outW, std::uint32_t& outH) -> bool {
            const fs::path outPpm = tempDir / (std::string(name) + "_" + backendCli + ".ppm");
            const std::string cmd =
                "\"\"" + viewer.string() + "\" --headless --no-dpi --no-cache --fixed-dt 0.016 --frames 3 "
                "--width 640 --height 360 --backend " + backendCli +
                " --dir \"" + dir.string() + "\" --out \"" + outPpm.string() + "\"\"";
            const int rc = std::system(cmd.c_str());
            if (rc != 0) {
                std::cerr << "[FAIL] aero-viewer rc=" << rc << " cmd=" << cmd << "\n";
                return false;
            }
            const bool ok = ReadPpmRgb(outPpm, outRgba, outW, outH);
            fs::remove(outPpm, ec);
            return ok;
        };

        std::vector<std::uint8_t> swPx, d11Px, d12Px;
        std::uint32_t w0 = 0u, h0 = 0u, w1 = 0u, h1 = 0u, w2 = 0u, h2 = 0u;
        M4_CHECK(renderSample("sw", swPx, w0, h0));
        M4_CHECK(renderSample("d3d11", d11Px, w1, h1));
        M4_CHECK(renderSample("d3d12", d12Px, w2, h2));
        M4_CHECK(w0 == w1 && h0 == h1 && w0 == w2 && h0 == h2);

        const double mae11 = ComputeMaeRgb(swPx, d11Px);
        const double mae12 = ComputeMaeRgb(swPx, d12Px);
        const double mae11_12 = ComputeMaeRgb(d11Px, d12Px);
        std::cout << "[PARITY] " << name << " MAE(SW,D3D11)=" << mae11
                  << " MAE(SW,D3D12)=" << mae12
                  << " MAE(D3D11,D3D12)=" << mae11_12 << "\n";
        M4_CHECK(mae11 < 25.0);
        M4_CHECK(mae12 < 25.0);
        M4_CHECK(mae11_12 < 4.0);
    }
    fs::remove_all(tempDir, ec);
    return true;
#endif
}

} // namespace

int main() {
    struct Case {
        const char* name;
        bool (*fn)();
    };
    const std::array<Case, 7> cases{{
        {"D3D11DeviceAndSwapChainSmoke", &TestD3D11DeviceAndSwapChainSmoke},
        {"D3D12DebugLayerAndDxilSmoke", &TestD3D12DebugLayerAndDxilSmoke},
        {"D3D12RingWraparoundDeferredReleaseAndOverflow", &TestD3D12RingWraparoundDeferredReleaseAndOverflow},
        {"D3D12ExternalBindlessAndSaveRestoreState", &TestD3D12ExternalBindlessAndSaveRestoreState},
        {"BlendingModeAndDropShadowParity", &TestBlendingModeAndDropShadowParity},
        {"MultiInstanceIViewHostAndCliBackendSelection", &TestMultiInstanceIViewHostAndCliBackendSelection},
        {"SamplesParityD3D11AndD3D12", &TestSamplesParityD3D11AndD3D12},
    }};

    int passed = 0;
    for (const auto& c : cases) {
        std::cout << "[RUN] " << c.name << "\n";
        if (c.fn()) {
            std::cout << "[PASS] " << c.name << "\n";
            ++passed;
        } else {
            std::cerr << "[FAIL] " << c.name << "\n";
        }
    }
    std::cout << "M4 D3D11/D3D12 RHI tests: " << passed << "/" << cases.size() << " passed.\n";
    return (passed == static_cast<int>(cases.size())) ? 0 : 1;
}
