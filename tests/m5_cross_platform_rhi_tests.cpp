#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "m5_cross_platform_rhi_tests.cpp MUST compile with RTTI disabled (/GR-)"
#endif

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
#include <unordered_map>
#include <vector>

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
#include "aero/render/rhi/MetalRenderDevice.hpp"
#include "aero/render/rhi/VulkanRenderDevice.hpp"
#include "aero/render/rhi/WebGpuRenderDevice.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualTree.hpp"
#include "../src/render/rhi/VulkanRhiAbi.hpp"

namespace {

#define M5_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[M5_FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n";    \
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
    aero::AshaderFileHeader hdr{};
    hdr.magic = aero::kAshaderMagic;
    hdr.version = aero::kAshaderFormatVersion;
    hdr.shaderKey = 0x1122334455667788ULL;
    hdr.userParamBytes = 64u;
    hdr.customTextureSlots = 2u;
    hdr.entryPointBytes = entryLen;
    hdr.blobCount = blobCount;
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
        "Aero VK",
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

bool TestVulkanDualPathAndOrientationParity() {
    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto vkDyn = std::make_shared<aero::VulkanRenderDevice>();
    auto vkLeg = std::make_shared<aero::VulkanRenderDevice>();

    aero::VulkanRenderDeviceConfig dynCfg{};
    dynCfg.renderingPath = aero::VulkanRenderingPath::ForceDynamicRendering;
    if (!vkDyn->Initialize(dynCfg)) {
        std::cout << "[INFO] Vulkan unavailable on this machine (" << vkDyn->LastDiagnostics() << "), skipping live Vulkan tests.\n";
        return true;
    }

    aero::VulkanRenderDeviceConfig legCfg{};
    legCfg.renderingPath = aero::VulkanRenderingPath::ForceLegacyRenderPass;
    M5_CHECK(vkLeg->Initialize(legCfg));
    M5_CHECK(vkDyn->IsDynamicRenderingActive());
    M5_CHECK(!vkLeg->IsDynamicRenderingActive());
    M5_CHECK(vkDyn->Kind() == aero::BackendKind::Vulkan);
    M5_CHECK(!vkDyn->Caps().ndcYUp);
    M5_CHECK(vkDyn->Caps().ndcZZeroToOne);
    M5_CHECK(vkDyn->Caps().textureOriginTopLeft);
    M5_CHECK(!vkDyn->Caps().requiresGrayscaleSdfText);
    M5_CHECK(vkDyn->Caps().supportsCustomShaders);

    auto renderRichOn = [&](const std::shared_ptr<aero::IRenderDevice>& dev, std::vector<std::uint8_t>& outRgba) -> bool {
        auto view = aero::CreateView(aero::ViewConfig{dev, nullptr, nullptr, 320u, 240u});
        M5_CHECK(view != nullptr);
        view->SetClearColor(aero::Color{0.08f, 0.12f, 0.20f, 1.0f}, true);
        aero::VisualWorld world(nullptr, view->ResourceStore());
        BuildRichScene(world, true, true);

        aero::RenderTargetDesc rtd{};
        rtd.width = 320u;
        rtd.height = 240u;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::RenderTargetHandle rt = dev->CreateRenderTarget(rtd);
        M5_CHECK(rt.IsValid());

        dev->BeginFrame(1u, 0u);
        view->AttachVisualWorld(&world);
        view->Update(0.016);
        const aero::NativeCommandContext ctx{dev->Kind(), nullptr, nullptr, 0u};
        view->RenderOffscreen(ctx);
        view->RenderMainPass(ctx, rt);
        dev->EndFrame();

        if (dev->Kind() == aero::BackendKind::Vulkan) {
            M5_CHECK(static_cast<aero::VulkanRenderDevice*>(dev.get())->ReadbackRenderTargetRgba8(rt, 320u, 240u, outRgba));
        } else {
            std::uint32_t swW = 0u, swH = 0u;
            M5_CHECK(static_cast<aero::SoftwareRenderDevice*>(dev.get())->ReadbackRenderTargetRgba8(rt, outRgba, swW, swH));
            M5_CHECK(swW == 320u && swH == 240u);
        }
        dev->DestroyRenderTarget(rt);
        return true;
    };

    std::vector<std::uint8_t> swPx, dynPx, legPx;
    M5_CHECK(renderRichOn(swDev, swPx));
    M5_CHECK(renderRichOn(vkDyn, dynPx));
    M5_CHECK(renderRichOn(vkLeg, legPx));
    M5_CHECK(HasNonZeroPixels(dynPx) && HasNonUniformPixels(dynPx));
    M5_CHECK(HasNonZeroPixels(legPx) && HasNonUniformPixels(legPx));

    const double maeDynLeg = ComputeMaeRgb(dynPx, legPx);
    const double maeSwDyn = ComputeMaeRgb(swPx, dynPx);
    std::cout << "[VK_PARITY] RichScene MAE(Dyn,Legacy)=" << maeDynLeg
              << " MAE(SW,Dyn)=" << maeSwDyn << "\n";
    M5_CHECK(maeDynLeg == 0.0);
    M5_CHECK(maeSwDyn < 25.0);

    // Coordinate orientation parity: top-left red quad vs bottom-right green quad (zero Y-flip)
    auto renderOrient = [&](const std::shared_ptr<aero::IRenderDevice>& dev, std::vector<std::uint8_t>& outRgba) -> bool {
        auto view = aero::CreateView(aero::ViewConfig{dev, nullptr, nullptr, 160u, 120u});
        M5_CHECK(view != nullptr);
        view->SetClearColor(aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true);
        aero::VisualWorld world(nullptr, view->ResourceStore());
        const auto root = world.CreateNode(aero::VisualKind::Box);
        world.SetRoot(root);
        world.SetSize(root, 160.0f, 120.0f);
        world.SetBoxStyle(root, PackRgba(0, 0, 255, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);

        const auto tl = world.CreateNode(aero::VisualKind::Box);
        world.AddChild(root, tl);
        world.SetSize(tl, 40.0f, 30.0f);
        world.SetMargin(tl, 4.0f, 4.0f, 0.0f, 0.0f);
        world.SetAlignment(tl, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        world.SetBoxStyle(tl, PackRgba(255, 0, 0, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);

        const auto br = world.CreateNode(aero::VisualKind::Box);
        world.AddChild(root, br);
        world.SetSize(br, 40.0f, 30.0f);
        world.SetMargin(br, 110.0f, 82.0f, 0.0f, 0.0f);
        world.SetAlignment(br, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        world.SetBoxStyle(br, PackRgba(0, 255, 0, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);

        aero::RenderTargetDesc rtd{};
        rtd.width = 160u;
        rtd.height = 120u;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::RenderTargetHandle rt = dev->CreateRenderTarget(rtd);
        M5_CHECK(rt.IsValid());

        dev->BeginFrame(1u, 0u);
        view->AttachVisualWorld(&world);
        view->Update(0.016);
        const aero::NativeCommandContext ctx{dev->Kind(), nullptr, nullptr, 0u};
        view->RenderOffscreen(ctx);
        view->RenderMainPass(ctx, rt);
        dev->EndFrame();

        if (dev->Kind() == aero::BackendKind::Vulkan) {
            M5_CHECK(static_cast<aero::VulkanRenderDevice*>(dev.get())->ReadbackRenderTargetRgba8(rt, 160u, 120u, outRgba));
        } else {
            std::uint32_t swW = 0u, swH = 0u;
            M5_CHECK(static_cast<aero::SoftwareRenderDevice*>(dev.get())->ReadbackRenderTargetRgba8(rt, outRgba, swW, swH));
            M5_CHECK(swW == 160u && swH == 120u);
        }
        dev->DestroyRenderTarget(rt);
        return true;
    };

    std::vector<std::uint8_t> swOrient, vkOrient;
    M5_CHECK(renderOrient(swDev, swOrient));
    M5_CHECK(renderOrient(vkDyn, vkOrient));
    const std::size_t tlIdx = (12u * 160u + 16u) * 4u;
    const std::size_t brIdx = (96u * 160u + 128u) * 4u;
    M5_CHECK(vkOrient[tlIdx + 0u] > 240u && vkOrient[tlIdx + 1u] < 15u);
    M5_CHECK(vkOrient[brIdx + 1u] > 240u && vkOrient[brIdx + 0u] < 15u);
    M5_CHECK(ComputeMaeRgb(swOrient, vkOrient) < 2.0);
    return true;
}

bool TestVulkanRingWraparoundOverflowAndDeferredRelease() {
    aero::VulkanRenderDevice dev;
    aero::VulkanRenderDeviceConfig cfg{};
    cfg.initialQuadCapacity = 64u;
    cfg.ringUploadBytesPerSlot = 64u * 1024u;
    cfg.ringDescriptorSetsPerSlot = 64u;
    if (!dev.Initialize(cfg)) {
        return true;
    }

    aero::RenderTargetDesc rtd{};
    rtd.width = 64u;
    rtd.height = 64u;
    rtd.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtd);
    M5_CHECK(rt.IsValid());

    const std::array<std::uint8_t, 4> px{255u, 128u, 64u, 255u};
    aero::TextureDesc td{};
    td.width = 1u;
    td.height = 1u;
    td.format = aero::TextureFormat::RGBA8_UNORM;

    for (std::uint64_t frame = 1u; frame <= 12u; ++frame) {
        const std::uint32_t slot = static_cast<std::uint32_t>(frame % 3u);
        dev.BeginFrame(frame, slot);

        // Force mid-frame upload ring growth on frame 1
        const std::size_t vertBytes = (frame == 1u) ? (128u * 1024u) : 256u;
        std::size_t vOff = 0u;
        void* vPtr = dev.MapVertices(vertBytes, vOff);
        M5_CHECK(vPtr != nullptr);
        std::memset(vPtr, 0, vertBytes);
        auto* verts = static_cast<aero::AeroVertex*>(vPtr);
        const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
        verts[0] = aero::AeroVertex{0.0f, 0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, prim, 0u};
        verts[1] = aero::AeroVertex{32.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, prim, 0u};
        verts[2] = aero::AeroVertex{32.0f, 32.0f, 1.0f, 1.0f, 0xFFFFFFFFu, prim, 0u};
        verts[3] = aero::AeroVertex{0.0f, 32.0f, 0.0f, 1.0f, 0xFFFFFFFFu, prim, 0u};
        dev.UnmapVertices();

        std::size_t cwOff = 0u;
        float* cwPtr = dev.MapClipW(4u, cwOff);
        M5_CHECK(cwPtr != nullptr);
        cwPtr[0] = cwPtr[1] = cwPtr[2] = cwPtr[3] = 1.0f;
        dev.UnmapClipW();

        const aero::TextureHandle tempTex = dev.CreateTexture(td, px.data());
        M5_CHECK(tempTex.IsValid());

        const aero::NativeCommandContext ctx{aero::BackendKind::Vulkan, nullptr, nullptr, slot};
        dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.1f, 0.2f, 0.3f, 1.0f}, true});

        // Exceed ringDescriptorSetsPerSlot (64) on frame 2 to trigger descriptor pool overflow
        const std::uint32_t draws = (frame == 2u) ? 72u : 2u;
        for (std::uint32_t d = 0u; d < draws; ++d) {
            aero::RenderBatchCommand cmd{};
            cmd.pipeline = aero::RenderPipelineKind::UberUi;
            cmd.vertexByteOffset = vOff;
            cmd.vertexCount = 4u;
            cmd.indexCount = 6u;
            cmd.clipWFloatOffset = cwOff;
            cmd.hasPerspective3D = true;
            cmd.uiAtlasTex = tempTex;
            cmd.imageTex = tempTex;
            cmd.viewportWidth = 64.0f;
            cmd.viewportHeight = 64.0f;
            dev.DrawBatch(ctx, cmd);
        }
        dev.EndOffscreenPass(ctx, rt);
        dev.DestroyTexture(tempTex);
        dev.EndFrame();
    }

    M5_CHECK(dev.RingGrowthCount() > 0u);
    M5_CHECK(dev.DrawBatchCount() >= 80u);
    dev.DestroyRenderTarget(rt);
    dev.WaitForGpuIdle();
    M5_CHECK(dev.PendingReleaseCount() == 0u);
    return true;
}

bool TestVulkanUnendedFrameRecoveryAndNonLifo() {
    const aero::VulkanRenderingPath paths[2]{
        aero::VulkanRenderingPath::ForceDynamicRendering,
        aero::VulkanRenderingPath::ForceLegacyRenderPass,
    };

    for (aero::VulkanRenderingPath path : paths) {
        aero::VulkanRenderDevice dev;
        aero::VulkanRenderDeviceConfig cfg{};
        cfg.renderingPath = path;
        if (!dev.Initialize(cfg)) {
            if (path == aero::VulkanRenderingPath::ForceDynamicRendering) {
                continue;
            }
            return false;
        }

        aero::RenderTargetDesc rtd{};
        rtd.width = 32u;
        rtd.height = 32u;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        const aero::RenderTargetHandle rtA = dev.CreateRenderTarget(rtd);
        const aero::RenderTargetHandle rtB = dev.CreateRenderTarget(rtd);
        M5_CHECK(rtA.IsValid() && rtB.IsValid());

        auto emitQuad = [&](std::uint32_t rgba, std::uint32_t slotIdx, float x0, float y0, float x1, float y1) -> aero::RenderBatchCommand {
            std::size_t vOff = 0u;
            void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
            auto* v = static_cast<aero::AeroVertex*>(vp);
            const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
            v[0] = aero::AeroVertex{x0, y0, 0.0f, 0.0f, rgba, prim, 0u};
            v[1] = aero::AeroVertex{x1, y0, 1.0f, 0.0f, rgba, prim, 0u};
            v[2] = aero::AeroVertex{x1, y1, 1.0f, 1.0f, rgba, prim, 0u};
            v[3] = aero::AeroVertex{x0, y1, 0.0f, 1.0f, rgba, prim, 0u};
            dev.UnmapVertices();

            std::size_t cwOff = 0u;
            float* cw = dev.MapClipW(4u, cwOff);
            cw[0] = cw[1] = cw[2] = cw[3] = 1.0f;
            dev.UnmapClipW();

            aero::RenderBatchCommand cmd{};
            cmd.pipeline = aero::RenderPipelineKind::UberUi;
            cmd.vertexByteOffset = vOff;
            cmd.vertexCount = 4u;
            cmd.indexCount = 6u;
            cmd.clipWFloatOffset = cwOff;
            cmd.hasPerspective3D = true;
            cmd.viewportWidth = 32.0f;
            cmd.viewportHeight = 32.0f;
            (void)slotIdx;
            return cmd;
        };

        // 1. Non-LIFO EndOffscreenPass: Begin(rtA) -> Begin(rtB) -> End(rtA) -> End(rtB)
        {
            dev.BeginFrame(1u, 0u);
            const aero::NativeCommandContext ctx{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
            dev.BeginOffscreenPass(ctx, rtA, aero::ClearDesc{aero::Color{0.2f, 0.0f, 0.0f, 1.0f}, true});
            const auto cmdA = emitQuad(PackRgba(255u, 0u, 0u, 255u), 0u, 4.0f, 4.0f, 28.0f, 28.0f);
            dev.DrawBatch(ctx, cmdA);

            dev.BeginOffscreenPass(ctx, rtB, aero::ClearDesc{aero::Color{0.0f, 0.2f, 0.0f, 1.0f}, true});
            const auto cmdB = emitQuad(PackRgba(0u, 255u, 0u, 255u), 0u, 4.0f, 4.0f, 28.0f, 28.0f);
            dev.DrawBatch(ctx, cmdB);

            dev.EndOffscreenPass(ctx, rtA);
            dev.EndOffscreenPass(ctx, rtB);
            dev.EndFrame();

            std::vector<std::uint8_t> pxA, pxB;
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtA, 32u, 32u, pxA));
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtB, 32u, 32u, pxB));
            const std::size_t center = (16u * 32u + 16u) * 4u;
            M5_CHECK(pxA[center + 0u] > 240u && pxA[center + 1u] < 15u);
            M5_CHECK(pxB[center + 1u] > 240u && pxB[center + 0u] < 15u);
        }

        // 2. Same-slot un-ended frame recovery (slot 0 -> slot 0)
        {
            dev.BeginFrame(2u, 0u);
            const aero::NativeCommandContext ctx0{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
            dev.BeginOffscreenPass(ctx0, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
            const auto cmd0 = emitQuad(PackRgba(128u, 128u, 0u, 255u), 0u, 0.0f, 0.0f, 32.0f, 32.0f);
            dev.DrawBatch(ctx0, cmd0);
            // Intentionally omit EndOffscreenPass and EndFrame

            dev.BeginFrame(3u, 0u);
            dev.BeginOffscreenPass(ctx0, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.5f, 1.0f}, true});
            const auto cmd1 = emitQuad(PackRgba(0u, 0u, 255u, 255u), 0u, 8.0f, 8.0f, 24.0f, 24.0f);
            dev.DrawBatch(ctx0, cmd1);
            dev.EndOffscreenPass(ctx0, rtA);
            dev.EndFrame();

            std::vector<std::uint8_t> pxA;
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtA, 32u, 32u, pxA));
            const std::size_t center = (16u * 32u + 16u) * 4u;
            M5_CHECK(pxA[center + 2u] > 240u && pxA[center + 0u] < 15u);
        }

        // 3. Cross-slot un-ended frame recovery (slot 0 -> slot 1 -> slot 2 -> wrap back to slot 0)
        {
            dev.BeginFrame(4u, 0u);
            const aero::NativeCommandContext ctx0{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
            dev.BeginOffscreenPass(ctx0, rtA, aero::ClearDesc{aero::Color{0.1f, 0.1f, 0.1f, 1.0f}, true});
            const auto cmdAbandoned = emitQuad(PackRgba(200u, 100u, 50u, 255u), 0u, 0.0f, 0.0f, 32.0f, 32.0f);
            dev.DrawBatch(ctx0, cmdAbandoned);
            // Intentionally omit EndOffscreenPass and EndFrame

            // Cross-slot BeginFrame on slot 1 must cleanly close slot 0's open pass/command buffer
            dev.BeginFrame(5u, 1u);
            const aero::NativeCommandContext ctx1{aero::BackendKind::Vulkan, nullptr, nullptr, 1u};
            dev.BeginOffscreenPass(ctx1, rtB, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
            const auto cmdSlot1 = emitQuad(PackRgba(0u, 255u, 0u, 255u), 1u, 4.0f, 4.0f, 28.0f, 28.0f);
            dev.DrawBatch(ctx1, cmdSlot1);
            dev.EndOffscreenPass(ctx1, rtB);
            dev.EndFrame();

            std::vector<std::uint8_t> pxB;
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtB, 32u, 32u, pxB));
            const std::size_t center = (16u * 32u + 16u) * 4u;
            M5_CHECK(pxB[center + 1u] > 240u && pxB[center + 0u] < 15u && pxB[center + 2u] < 15u);

            // Advance through slot 2 and wrap back around to slot 0
            dev.BeginFrame(6u, 2u);
            const aero::NativeCommandContext ctx2{aero::BackendKind::Vulkan, nullptr, nullptr, 2u};
            dev.BeginOffscreenPass(ctx2, rtB, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
            dev.EndOffscreenPass(ctx2, rtB);
            dev.EndFrame();

            dev.BeginFrame(7u, 0u);
            dev.BeginOffscreenPass(ctx0, rtA, aero::ClearDesc{aero::Color{1.0f, 0.0f, 0.0f, 1.0f}, true});
            const auto cmdWrap0 = emitQuad(PackRgba(255u, 255u, 255u, 255u), 0u, 8.0f, 8.0f, 24.0f, 24.0f);
            dev.DrawBatch(ctx0, cmdWrap0);
            dev.EndOffscreenPass(ctx0, rtA);
            dev.EndFrame();

            std::vector<std::uint8_t> pxA;
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtA, 32u, 32u, pxA));
            const std::size_t corner = (2u * 32u + 2u) * 4u;
            M5_CHECK(pxA[corner + 0u] > 240u && pxA[corner + 1u] < 15u && pxA[corner + 2u] < 15u);
            M5_CHECK(pxA[center + 0u] > 240u && pxA[center + 1u] > 240u && pxA[center + 2u] > 240u);
        }

        dev.DestroyRenderTarget(rtB);
        dev.DestroyRenderTarget(rtA);
        dev.WaitForGpuIdle();
        M5_CHECK(dev.PendingReleaseCount() == 0u);
        M5_CHECK(dev.DebugErrorAndWarningCount() == 0u);
        dev.Shutdown();
    }
    return true;
}

bool TestVulkanPersistentUploadsAcrossUnendedFrames() {
    const aero::VulkanRenderingPath paths[2]{
        aero::VulkanRenderingPath::ForceDynamicRendering,
        aero::VulkanRenderingPath::ForceLegacyRenderPass,
    };

    for (aero::VulkanRenderingPath path : paths) {
        // 1. Startup consecutive un-ended frames across slots 0 -> 1 -> 2 -> 0 before any EndFrame()
        {
            aero::VulkanRenderDevice dev;
            aero::VulkanRenderDeviceConfig cfg{};
            cfg.renderingPath = path;
            if (!dev.Initialize(cfg)) {
                if (path == aero::VulkanRenderingPath::ForceDynamicRendering) {
                    continue;
                }
                return false;
            }

            aero::RenderTargetDesc rtd{};
            rtd.width = 32u;
            rtd.height = 32u;
            rtd.format = aero::TextureFormat::RGBA8_UNORM;
            const aero::RenderTargetHandle rtA = dev.CreateRenderTarget(rtd);
            M5_CHECK(rtA.IsValid());

            auto emitSolidQuad = [&](std::uint32_t rgba, std::uint32_t quadCount) -> aero::RenderBatchCommand {
                const std::size_t vCount = static_cast<std::size_t>(quadCount) * 4u;
                std::size_t vOff = 0u;
                auto* v = static_cast<aero::AeroVertex*>(dev.MapVertices(vCount * sizeof(aero::AeroVertex), vOff));
                const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
                for (std::uint32_t q = 0u; q < quadCount; ++q) {
                    v[q * 4u + 0u] = aero::AeroVertex{4.0f, 4.0f, 0.0f, 0.0f, rgba, prim, 0u};
                    v[q * 4u + 1u] = aero::AeroVertex{28.0f, 4.0f, 1.0f, 0.0f, rgba, prim, 0u};
                    v[q * 4u + 2u] = aero::AeroVertex{28.0f, 28.0f, 1.0f, 1.0f, rgba, prim, 0u};
                    v[q * 4u + 3u] = aero::AeroVertex{4.0f, 28.0f, 0.0f, 1.0f, rgba, prim, 0u};
                }
                dev.UnmapVertices();

                aero::RenderBatchCommand cmd{};
                cmd.pipeline = aero::RenderPipelineKind::UberUi;
                cmd.vertexByteOffset = vOff;
                cmd.vertexCount = static_cast<std::uint32_t>(vCount);
                cmd.indexCount = quadCount * 6u;
                cmd.viewportWidth = 32.0f;
                cmd.viewportHeight = 32.0f;
                return cmd;
            };

            const std::uint32_t unendedSlots[4]{0u, 1u, 2u, 0u};
            for (std::uint32_t i = 0u; i < 4u; ++i) {
                const std::uint32_t s = unendedSlots[i];
                dev.BeginFrame(static_cast<std::uint64_t>(i + 1u), s);
                if (i > 0u) {
                    // Verify abandoned open pass reset RT layout to VK_IMAGE_LAYOUT_UNDEFINED (0)
                    M5_CHECK(dev.GetRenderTargetLayout(rtA) == 0u);
                }
                const aero::NativeCommandContext ctx{aero::BackendKind::Vulkan, nullptr, nullptr, s};
                dev.BeginOffscreenPass(ctx, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.1f, 1.0f}, true});
                dev.DrawBatch(ctx, emitSolidQuad(PackRgba(255u, 0u, 0u, 255u), 1u));
                // Intentionally omit EndOffscreenPass and EndFrame
            }

            // Frame 5 on slot 1 ends normally and must draw using Initialize()'s quadIb_ & fallbackWhiteTex_
            dev.BeginFrame(5u, 1u);
            M5_CHECK(dev.GetRenderTargetLayout(rtA) == 0u);
            const aero::NativeCommandContext ctx1{aero::BackendKind::Vulkan, nullptr, nullptr, 1u};
            dev.BeginOffscreenPass(ctx1, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 25.0f / 255.0f, 1.0f}, true});
            dev.DrawBatch(ctx1, emitSolidQuad(PackRgba(0u, 80u, 255u, 255u), 1u));
            dev.EndOffscreenPass(ctx1, rtA);
            dev.EndFrame();

            std::vector<std::uint8_t> px;
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtA, 32u, 32u, px));
            const std::size_t center = (16u * 32u + 16u) * 4u;
            M5_CHECK(px[center + 0u] < 10u);
            M5_CHECK(px[center + 1u] >= 70u && px[center + 1u] <= 90u);
            M5_CHECK(px[center + 2u] > 240u);
            M5_CHECK(px[center + 3u] > 240u);

            // Also verify clear=false after an abandoned un-ended pass safely transitions from UNDEFINED
            dev.BeginFrame(6u, 2u);
            const aero::NativeCommandContext ctx2{aero::BackendKind::Vulkan, nullptr, nullptr, 2u};
            dev.BeginOffscreenPass(ctx2, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, true});
            // Abandon mid-pass again
            dev.BeginFrame(7u, 0u);
            M5_CHECK(dev.GetRenderTargetLayout(rtA) == 0u);
            const aero::NativeCommandContext ctx0{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
            dev.BeginOffscreenPass(ctx0, rtA, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.0f, 1.0f}, false});
            dev.DrawBatch(ctx0, emitSolidQuad(PackRgba(255u, 255u, 0u, 255u), 1u));
            dev.EndOffscreenPass(ctx0, rtA);
            dev.EndFrame();
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rtA, 32u, 32u, px));
            M5_CHECK(px[center + 0u] > 240u && px[center + 1u] > 240u && px[center + 2u] < 10u);

            dev.DestroyRenderTarget(rtA);
            dev.WaitForGpuIdle();
            M5_CHECK(dev.PendingReleaseCount() == 0u);
            M5_CHECK(dev.DebugErrorAndWarningCount() == 0u);
            dev.Shutdown();
        }

        // 2. CreateTexture + UpdateTextureRegion & quadIb_ growth during un-ended frames
        {
            aero::VulkanRenderDevice dev;
            aero::VulkanRenderDeviceConfig cfg{};
            cfg.renderingPath = path;
            cfg.initialQuadCapacity = 32u;
            M5_CHECK(dev.Initialize(cfg));

            aero::RenderTargetDesc rtd{};
            rtd.width = 32u;
            rtd.height = 32u;
            rtd.format = aero::TextureFormat::RGBA8_UNORM;
            const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtd);
            M5_CHECK(rt.IsValid());

            auto emitQuad = [&](std::uint16_t prim, std::uint32_t rgba, std::uint32_t quadCount, aero::TextureHandle imgTex) -> aero::RenderBatchCommand {
                const std::size_t vCount = static_cast<std::size_t>(quadCount) * 4u;
                std::size_t vOff = 0u;
                auto* v = static_cast<aero::AeroVertex*>(dev.MapVertices(vCount * sizeof(aero::AeroVertex), vOff));
                for (std::uint32_t q = 0u; q < quadCount; ++q) {
                    v[q * 4u + 0u] = aero::AeroVertex{4.0f, 4.0f, 0.0f, 0.0f, rgba, prim, 0u};
                    v[q * 4u + 1u] = aero::AeroVertex{28.0f, 4.0f, 1.0f, 0.0f, rgba, prim, 0u};
                    v[q * 4u + 2u] = aero::AeroVertex{28.0f, 28.0f, 1.0f, 1.0f, rgba, prim, 0u};
                    v[q * 4u + 3u] = aero::AeroVertex{4.0f, 28.0f, 0.0f, 1.0f, rgba, prim, 0u};
                }
                dev.UnmapVertices();

                aero::RenderBatchCommand cmd{};
                cmd.pipeline = aero::RenderPipelineKind::UberUi;
                cmd.vertexByteOffset = vOff;
                cmd.vertexCount = static_cast<std::uint32_t>(vCount);
                cmd.indexCount = quadCount * 6u;
                cmd.imageTex = imgTex;
                cmd.viewportWidth = 32.0f;
                cmd.viewportHeight = 32.0f;
                return cmd;
            };

            // Warm-up Frame 0
            dev.BeginFrame(1u, 0u);
            const aero::NativeCommandContext ctx0{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
            dev.BeginOffscreenPass(ctx0, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.1f, 1.0f}, true});
            dev.EndOffscreenPass(ctx0, rt);
            dev.EndFrame();

            // Un-ended Frame 2: CreateTexture (initial blue) + UpdateTextureRegion (overwrite green) + quadIb_ growth (>= 2048 quads)
            dev.BeginFrame(2u, 1u);
            const aero::NativeCommandContext ctx1{aero::BackendKind::Vulkan, nullptr, nullptr, 1u};
            const std::array<std::uint32_t, 4> bluePx{
                PackRgba(0u, 0u, 255u, 255u), PackRgba(0u, 0u, 255u, 255u),
                PackRgba(0u, 0u, 255u, 255u), PackRgba(0u, 0u, 255u, 255u),
            };
            const std::array<std::uint32_t, 4> greenPx{
                PackRgba(0u, 255u, 0u, 255u), PackRgba(0u, 255u, 0u, 255u),
                PackRgba(0u, 255u, 0u, 255u), PackRgba(0u, 255u, 0u, 255u),
            };
            aero::TextureDesc td{};
            td.width = 2u;
            td.height = 2u;
            td.format = aero::TextureFormat::RGBA8_UNORM;
            const aero::TextureHandle texInitOnly = dev.CreateTexture(td, greenPx.data());
            const aero::TextureHandle texUpdated = dev.CreateTexture(td, bluePx.data());
            M5_CHECK(texInitOnly.IsValid() && texUpdated.IsValid());
            dev.UpdateTextureRegion(texUpdated, aero::RectU32{0u, 0u, 2u, 2u}, greenPx.data(), 8u);

            dev.BeginOffscreenPass(ctx1, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 0.1f, 1.0f}, true});
            dev.DrawBatch(ctx1, emitQuad(static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad), PackRgba(255u, 0u, 0u, 255u), 2048u, aero::TextureHandle::Invalid()));
            // Intentionally omit EndOffscreenPass and EndFrame

            // Normal Frame 3: verify texInitOnly, texUpdated, and grown quadIb_ all survived
            dev.BeginFrame(3u, 2u);
            const aero::NativeCommandContext ctx2{aero::BackendKind::Vulkan, nullptr, nullptr, 2u};
            const std::size_t center = (16u * 32u + 16u) * 4u;
            std::vector<std::uint8_t> px;

            // 2a. Verify texInitOnly
            dev.BeginOffscreenPass(ctx2, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 25.0f / 255.0f, 1.0f}, true});
            dev.DrawBatch(ctx2, emitQuad(static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad), 0xFFFFFFFFu, 1u, texInitOnly));
            dev.EndOffscreenPass(ctx2, rt);
            dev.EndFrame();
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rt, 32u, 32u, px));
            M5_CHECK(px[center + 0u] < 10u && px[center + 1u] > 240u && px[center + 2u] < 10u);

            // 2b. Verify texUpdated
            dev.BeginFrame(4u, 0u);
            dev.BeginOffscreenPass(ctx0, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 25.0f / 255.0f, 1.0f}, true});
            dev.DrawBatch(ctx0, emitQuad(static_cast<std::uint16_t>(aero::AeroPrimType::TexturedQuad), 0xFFFFFFFFu, 1u, texUpdated));
            dev.EndOffscreenPass(ctx0, rt);
            dev.EndFrame();
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rt, 32u, 32u, px));
            M5_CHECK(px[center + 0u] < 10u && px[center + 1u] > 240u && px[center + 2u] < 10u);

            // 2c. Verify grown quadIb_ renders SolidQuad (0,255,0,255) instead of blank clear
            dev.BeginFrame(5u, 1u);
            dev.BeginOffscreenPass(ctx1, rt, aero::ClearDesc{aero::Color{0.0f, 0.0f, 25.0f / 255.0f, 1.0f}, true});
            dev.DrawBatch(ctx1, emitQuad(static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad), PackRgba(0u, 255u, 0u, 255u), 1u, aero::TextureHandle::Invalid()));
            dev.EndOffscreenPass(ctx1, rt);
            dev.EndFrame();
            M5_CHECK(dev.ReadbackRenderTargetRgba8(rt, 32u, 32u, px));
            M5_CHECK(px[center + 0u] < 10u && px[center + 1u] > 240u && px[center + 2u] < 10u);

            dev.DestroyTexture(texUpdated);
            dev.DestroyTexture(texInitOnly);
            dev.DestroyRenderTarget(rt);
            dev.WaitForGpuIdle();
            M5_CHECK(dev.PendingReleaseCount() == 0u);
            M5_CHECK(dev.DebugErrorAndWarningCount() == 0u);
            dev.Shutdown();
        }
    }
    return true;
}

bool TestVulkanTexturesCustomShaderAndColorEncodings() {
    aero::VulkanRenderDevice dev;
    if (!dev.Initialize()) {
        return true;
    }

    // 1. Dual UNORM vs _SRGB views
    const std::array<std::uint8_t, 16> px2x2{
        200u, 100u, 50u, 255u,  200u, 100u, 50u, 255u,
        200u, 100u, 50u, 255u,  200u, 100u, 50u, 255u,
    };
    aero::TextureDesc tdSrgb{};
    tdSrgb.width = 2u;
    tdSrgb.height = 2u;
    tdSrgb.format = aero::TextureFormat::RGBA8_SRGB;
    const aero::TextureHandle srgbTex = dev.CreateTexture(tdSrgb, px2x2.data());
    M5_CHECK(srgbTex.IsValid());
    M5_CHECK(dev.GetNativeImage(srgbTex) != 0u);
    M5_CHECK(dev.GetNativeImageView(srgbTex, false) != 0u);
    M5_CHECK(dev.GetNativeImageView(srgbTex, true) != 0u);
    M5_CHECK(dev.GetNativeImageView(srgbTex, false) != dev.GetNativeImageView(srgbTex, true));

    // WrapExternalImage & WrapExternalTexture (non-owning)
    const aero::TextureHandle wrapped = dev.WrapExternalImage(
        dev.GetNativeImage(srgbTex),
        dev.GetNativeImageView(srgbTex, false),
        2u,
        2u,
        aero::TextureFormat::RGBA8_UNORM,
        5u, // VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        false);
    M5_CHECK(wrapped.IsValid());
    dev.DestroyTexture(wrapped);
    M5_CHECK(dev.GetNativeImage(srgbTex) != 0u);

    // 2. R8_UNORM mipmapped + UpdateTextureRegion
    std::array<std::uint8_t, 20> r8Mips{};
    r8Mips.fill(180u);
    aero::TextureDesc r8Td{};
    r8Td.width = 4u;
    r8Td.height = 4u;
    r8Td.mipLevels = 2u;
    r8Td.format = aero::TextureFormat::R8_UNORM;
    const aero::TextureHandle r8Tex = dev.CreateTexture(r8Td, r8Mips.data());
    M5_CHECK(r8Tex.IsValid());
    const std::array<std::uint8_t, 4> patch{255u, 255u, 255u, 255u};
    dev.UpdateTextureRegion(r8Tex, aero::RectU32{1u, 1u, 2u, 2u}, patch.data(), 2u);

    // 3. BC7_UNORM aligned pass & unaligned subrect rejection (if driver supports BC6/7)
    if (dev.Caps().SupportsTextureFormat(aero::TextureFormat::BC7_UNORM)) {
        std::array<std::uint8_t, 64> bc7Data{};
        aero::TextureDesc bc7Td{};
        bc7Td.width = 8u;
        bc7Td.height = 8u;
        bc7Td.format = aero::TextureFormat::BC7_UNORM;
        const aero::TextureHandle bc7Tex = dev.CreateTexture(bc7Td, bc7Data.data());
        M5_CHECK(bc7Tex.IsValid());
        std::array<std::uint8_t, 16> bc7Block{};
        dev.UpdateTextureRegion(bc7Tex, aero::RectU32{0u, 0u, 4u, 4u}, bc7Block.data(), 16u);
        dev.UpdateTextureRegion(bc7Tex, aero::RectU32{1u, 1u, 4u, 4u}, bc7Block.data(), 16u); // safely ignored
        dev.DestroyTexture(bc7Tex);
    }

    // 4. CustomShader (.ashader SPIR-V + malformed CRC rejection)
    const aero::ShaderBlobView spvVs = aero::GetBuiltinShaderBlob(
        aero::BuiltinShaderId::PlasmaBrush,
        aero::ShaderTargetFormat::Spirv,
        aero::ShaderStage::Vertex);
    const aero::ShaderBlobView spvPs = aero::GetBuiltinShaderBlob(
        aero::BuiltinShaderId::PlasmaBrush,
        aero::ShaderTargetFormat::Spirv,
        aero::ShaderStage::Pixel);
    M5_CHECK(spvVs.IsValid() && spvPs.IsValid());
    std::vector<std::uint8_t> ashd = BuildTestAshaderContainer(aero::ShaderTargetFormat::Spirv, spvVs, spvPs);

    aero::CustomShaderPackage csPkg{};
    csPkg.shaderKey = 0x1122334455667788ULL;
    csPkg.backend = aero::BackendKind::Vulkan;
    csPkg.pixelBytecode = ashd.data();
    csPkg.pixelBytecodeSize = ashd.size();
    csPkg.userParamBytes = 64u;
    csPkg.customTextureSlots = 2u;
    const aero::CustomShaderHandle csHandle = dev.RegisterCustomShader(csPkg);
    M5_CHECK(csHandle.IsValid());

    // Corrupt a payload byte -> CRC rejection
    ashd.back() ^= 0xFFu;
    M5_CHECK(!dev.RegisterCustomShader(csPkg).IsValid());

    // Exceed 128B userParamBytes -> rejection
    aero::CustomShaderPackage badParamPkg{};
    badParamPkg.backend = aero::BackendKind::Vulkan;
    badParamPkg.vertexBytecode = spvVs.data;
    badParamPkg.vertexBytecodeSize = spvVs.size;
    badParamPkg.pixelBytecode = spvPs.data;
    badParamPkg.pixelBytecodeSize = spvPs.size;
    badParamPkg.userParamBytes = 160u;
    M5_CHECK(!dev.RegisterCustomShader(badParamPkg).IsValid());

    // 5. All 4 OutputColorEncoding render targets + readback
    const std::array<std::pair<aero::OutputColorEncoding, aero::TextureFormat>, 4> encodings{{
        {aero::OutputColorEncoding::GammaSRGB, aero::TextureFormat::RGBA8_UNORM},
        {aero::OutputColorEncoding::LinearSRGB, aero::TextureFormat::RGBA8_UNORM},
        {aero::OutputColorEncoding::HdrScRgb, aero::TextureFormat::RGBA16F},
        {aero::OutputColorEncoding::HdrPq10, aero::TextureFormat::RGB10A2_UNORM},
    }};
    for (const auto& [enc, fmt] : encodings) {
        if (!dev.Caps().SupportsTextureFormat(fmt)) continue;
        aero::RenderTargetDesc rtd{};
        rtd.width = 64u;
        rtd.height = 64u;
        rtd.format = fmt;
        rtd.outputEncoding = enc;
        const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtd);
        M5_CHECK(rt.IsValid());

        dev.BeginFrame(1u, 0u);
        std::size_t vOff = 0u;
        auto* verts = static_cast<aero::AeroVertex*>(dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff));
        M5_CHECK(verts != nullptr);
        const std::uint16_t prim = static_cast<std::uint16_t>(aero::AeroPrimType::SolidQuad);
        verts[0] = aero::AeroVertex{4.0f, 4.0f, 0.0f, 0.0f, PackRgba(240, 120, 40, 255), prim, 0u};
        verts[1] = aero::AeroVertex{60.0f, 4.0f, 1.0f, 0.0f, PackRgba(240, 120, 40, 255), prim, 0u};
        verts[2] = aero::AeroVertex{60.0f, 60.0f, 1.0f, 1.0f, PackRgba(240, 120, 40, 255), prim, 0u};
        verts[3] = aero::AeroVertex{4.0f, 60.0f, 0.0f, 1.0f, PackRgba(240, 120, 40, 255), prim, 0u};
        dev.UnmapVertices();

        const aero::NativeCommandContext ctx{aero::BackendKind::Vulkan, nullptr, nullptr, 0u};
        dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.05f, 0.05f, 0.08f, 1.0f}, true});
        aero::RenderBatchCommand cmd{};
        cmd.pipeline = aero::RenderPipelineKind::CustomBrush;
        cmd.customShader = csHandle;
        cmd.vertexByteOffset = vOff;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.imageTex = srgbTex;
        cmd.auxTex = r8Tex;
        cmd.viewportWidth = 64.0f;
        cmd.viewportHeight = 64.0f;
        cmd.outputEncoding = enc;
        const float params[16]{
            24.0f, 24.0f, 0.75f, 4.0f, // u_ScaleTimeSeed
            0.95f, 0.45f, 0.20f, 1.0f, // u_BaseColorRgba
            64.0f, 64.0f, 1.0f,  0.0f, // u_ViewportAndMode (tileWrap=1, hasMask=0)
            0.0f,  0.0f,  1.0f,  1.0f, // u_PlasmaUvXform (uvOffset=0,0, uvScale=1,1)
        };
        std::memcpy(cmd.customUserParams.data(), params, sizeof(params));
        cmd.customUserParamBytes = static_cast<std::uint8_t>(sizeof(params));
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();

        std::vector<std::uint8_t> px;
        M5_CHECK(dev.ReadbackRenderTargetRgba8(rt, 64u, 64u, px));
        M5_CHECK(HasNonZeroPixels(px) && HasNonUniformPixels(px));
        dev.DestroyRenderTarget(rt);
    }

    dev.UnregisterCustomShader(csHandle);
    dev.DestroyTexture(r8Tex);
    dev.DestroyTexture(srgbTex);
    dev.WaitForGpuIdle();
    return true;
}

bool TestVulkanExternalCallbacksAndStateRestoration() {
    aero::VulkanRenderDevice hostDev;
    if (!hostDev.Initialize()) {
        return true;
    }

    namespace vk = aero::rhi::vk;
    auto pfnGipa = reinterpret_cast<vk::PFN_vkGetInstanceProcAddr>(hostDev.GetInstanceProcAddrPtr());
    auto vkInst = static_cast<vk::VkInstance>(hostDev.ActiveInstance());
    auto vkDev = static_cast<vk::VkDevice>(hostDev.ActiveDevice());
    M5_CHECK(pfnGipa != nullptr && vkInst != nullptr && vkDev != nullptr);

    auto loadDevProc = [&](const char* name) -> void* {
        auto pfnGdpa = reinterpret_cast<vk::PFN_vkGetDeviceProcAddr>(pfnGipa(vkInst, "vkGetDeviceProcAddr"));
        return pfnGdpa ? pfnGdpa(vkDev, name) : nullptr;
    };
    auto pfnCreateDsl = reinterpret_cast<vk::PFN_vkCreateDescriptorSetLayout>(loadDevProc("vkCreateDescriptorSetLayout"));
    auto pfnDestroyDsl = reinterpret_cast<vk::PFN_vkDestroyDescriptorSetLayout>(loadDevProc("vkDestroyDescriptorSetLayout"));
    auto pfnCreatePool = reinterpret_cast<vk::PFN_vkCreateDescriptorPool>(loadDevProc("vkCreateDescriptorPool"));
    auto pfnDestroyPool = reinterpret_cast<vk::PFN_vkDestroyDescriptorPool>(loadDevProc("vkDestroyDescriptorPool"));
    auto pfnAllocSets = reinterpret_cast<vk::PFN_vkAllocateDescriptorSets>(loadDevProc("vkAllocateDescriptorSets"));
    auto pfnCreateCmdPool = reinterpret_cast<vk::PFN_vkCreateCommandPool>(loadDevProc("vkCreateCommandPool"));
    auto pfnDestroyCmdPool = reinterpret_cast<vk::PFN_vkDestroyCommandPool>(loadDevProc("vkDestroyCommandPool"));
    auto pfnAllocCmdBufs = reinterpret_cast<vk::PFN_vkAllocateCommandBuffers>(loadDevProc("vkAllocateCommandBuffers"));
    auto pfnBeginCmdBuf = reinterpret_cast<vk::PFN_vkBeginCommandBuffer>(loadDevProc("vkBeginCommandBuffer"));
    auto pfnEndCmdBuf = reinterpret_cast<vk::PFN_vkEndCommandBuffer>(loadDevProc("vkEndCommandBuffer"));
    auto pfnQueueSubmit = reinterpret_cast<vk::PFN_vkQueueSubmit>(loadDevProc("vkQueueSubmit"));
    auto pfnQueueWaitIdle = reinterpret_cast<vk::PFN_vkQueueWaitIdle>(loadDevProc("vkQueueWaitIdle"));
    M5_CHECK(pfnCreateDsl && pfnDestroyDsl && pfnCreatePool && pfnDestroyPool && pfnAllocSets);
    M5_CHECK(pfnCreateCmdPool && pfnDestroyCmdPool && pfnAllocCmdBufs && pfnBeginCmdBuf && pfnEndCmdBuf && pfnQueueSubmit && pfnQueueWaitIdle);

    // Build an external VkDescriptorSetLayout matching bindings 0..5 + VkDescriptorPool + external VkCommandBuffer
    vk::VkDescriptorSetLayoutBinding bindings[6]{};
    bindings[0] = {0u, vk::VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, vk::VK_SHADER_STAGE_VERTEX_BIT | vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bindings[1] = {1u, vk::VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, vk::VK_SHADER_STAGE_VERTEX_BIT | vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bindings[2] = {2u, vk::VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u, vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bindings[3] = {3u, vk::VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1u, vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bindings[4] = {4u, vk::VK_DESCRIPTOR_TYPE_SAMPLER, 1u, vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bindings[5] = {5u, vk::VK_DESCRIPTOR_TYPE_SAMPLER, 1u, vk::VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};

    vk::VkDescriptorSetLayoutCreateInfo dslInfo{};
    dslInfo.sType = vk::VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslInfo.bindingCount = 6u;
    dslInfo.pBindings = bindings;
    vk::VkDescriptorSetLayout extDsl = vk::VK_NULL_HANDLE;
    M5_CHECK(pfnCreateDsl(vkDev, &dslInfo, nullptr, &extDsl) == vk::VK_SUCCESS && extDsl != vk::VK_NULL_HANDLE);

    vk::VkDescriptorPoolSize poolSizes[3]{
        {vk::VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32u},
        {vk::VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 32u},
        {vk::VK_DESCRIPTOR_TYPE_SAMPLER, 32u},
    };
    vk::VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = vk::VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 16u;
    poolInfo.poolSizeCount = 3u;
    poolInfo.pPoolSizes = poolSizes;
    vk::VkDescriptorPool extPool = vk::VK_NULL_HANDLE;
    M5_CHECK(pfnCreatePool(vkDev, &poolInfo, nullptr, &extPool) == vk::VK_SUCCESS && extPool != vk::VK_NULL_HANDLE);

    vk::VkCommandPoolCreateInfo cpInfo{};
    cpInfo.sType = vk::VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpInfo.flags = vk::VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpInfo.queueFamilyIndex = hostDev.GraphicsQueueFamilyIndex();
    vk::VkCommandPool extCmdPool = vk::VK_NULL_HANDLE;
    M5_CHECK(pfnCreateCmdPool(vkDev, &cpInfo, nullptr, &extCmdPool) == vk::VK_SUCCESS && extCmdPool != vk::VK_NULL_HANDLE);

    vk::VkCommandBufferAllocateInfo cbInfo{};
    cbInfo.sType = vk::VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbInfo.commandPool = extCmdPool;
    cbInfo.level = 0u;
    cbInfo.commandBufferCount = 1u;
    vk::VkCommandBuffer extCb = nullptr;
    M5_CHECK(pfnAllocCmdBufs(vkDev, &cbInfo, &extCb) == vk::VK_SUCCESS && extCb != nullptr);

    struct ExtState {
        vk::VkDevice dev = nullptr;
        vk::VkDescriptorPool pool = vk::VK_NULL_HANDLE;
        vk::VkDescriptorSetLayout dsl = vk::VK_NULL_HANDLE;
        vk::PFN_vkAllocateDescriptorSets pfnAlloc = nullptr;
        std::size_t allocs = 0u;
        std::size_t frees = 0u;
        std::size_t restores = 0u;
        void* lastCmdBuf = nullptr;
    } extState{};
    extState.dev = vkDev;
    extState.pool = extPool;
    extState.dsl = extDsl;
    extState.pfnAlloc = pfnAllocSets;

    aero::VulkanRenderDevice extDev;
    aero::VulkanRenderDeviceConfig cfg{};
    cfg.instance = hostDev.ActiveInstance();
    cfg.physicalDevice = hostDev.ActivePhysicalDevice();
    cfg.device = hostDev.ActiveDevice();
    cfg.graphicsQueue = hostDev.ActiveGraphicsQueue();
    cfg.graphicsQueueFamilyIndex = hostDev.GraphicsQueueFamilyIndex();
    cfg.saveAndRestoreState = true;
    cfg.externalDescriptors.userData = &extState;
    cfg.externalDescriptors.allocateDescriptorSet = [](void* ud, std::uint32_t, std::uint64_t& outSet) noexcept -> bool {
        auto* s = static_cast<ExtState*>(ud);
        vk::VkDescriptorSetAllocateInfo ai{};
        ai.sType = vk::VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = s->pool;
        ai.descriptorSetCount = 1u;
        ai.pSetLayouts = &s->dsl;
        vk::VkDescriptorSet set = vk::VK_NULL_HANDLE;
        if (s->pfnAlloc(s->dev, &ai, &set) != vk::VK_SUCCESS || set == vk::VK_NULL_HANDLE) {
            return false;
        }
        outSet = static_cast<std::uint64_t>(set);
        s->allocs += 1u;
        return true;
    };
    cfg.externalDescriptors.freeDescriptorSet = [](void* ud, std::uint64_t set) noexcept {
        auto* s = static_cast<ExtState*>(ud);
        if (set != 0u) {
            s->frees += 1u;
        }
    };
    cfg.hostStateCallbacks.userData = &extState;
    cfg.hostStateCallbacks.restoreHostState = [](void* ud, void* cmdBuf) noexcept {
        auto* s = static_cast<ExtState*>(ud);
        s->restores += 1u;
        s->lastCmdBuf = cmdBuf;
    };

    M5_CHECK(extDev.Initialize(cfg));
    M5_CHECK(extDev.ActiveDevice() == hostDev.ActiveDevice());

    aero::RenderTargetDesc rtd{};
    rtd.width = 64u;
    rtd.height = 64u;
    rtd.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = extDev.CreateRenderTarget(rtd);
    M5_CHECK(rt.IsValid());

    vk::VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = vk::VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = vk::VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    M5_CHECK(pfnBeginCmdBuf(extCb, &beginInfo) == vk::VK_SUCCESS);

    const aero::NativeCommandContext ctx{aero::BackendKind::Vulkan, extCb, nullptr, 0u};

    // Frame 1: draw 1 quad on external command buffer so external descriptor & state restore callbacks fire
    extDev.BeginFrame(1u, 0u);
    std::size_t vbByteOff = 0u;
    auto* verts = static_cast<aero::AeroVertex*>(extDev.MapVertices(4u * sizeof(aero::AeroVertex), vbByteOff));
    M5_CHECK(verts != nullptr);
    const std::uint32_t col = 0xFFFFFFFFu;
    verts[0] = {0.0f, 0.0f, 0.0f, 0.0f, col, 0u, 0u};
    verts[1] = {64.0f, 0.0f, 1.0f, 0.0f, col, 0u, 0u};
    verts[2] = {64.0f, 64.0f, 1.0f, 1.0f, col, 0u, 0u};
    verts[3] = {0.0f, 64.0f, 0.0f, 1.0f, col, 0u, 0u};
    extDev.UnmapVertices();

    extDev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.2f, 0.3f, 0.4f, 1.0f}, true});
    aero::RenderBatchCommand batch{};
    batch.pipeline = aero::RenderPipelineKind::UberUi;
    batch.vertexByteOffset = vbByteOff;
    batch.vertexCount = 4u;
    batch.indexCount = 6u;
    batch.scissorActive = true;
    batch.scissorRect = {0u, 0u, 64u, 64u};
    batch.viewportWidth = 64.0f;
    batch.viewportHeight = 64.0f;
    extDev.DrawBatch(ctx, batch);
    extDev.EndOffscreenPass(ctx, rt);
    extDev.EndFrame();

    M5_CHECK(pfnEndCmdBuf(extCb) == vk::VK_SUCCESS);
    vk::VkSubmitInfo submitInfo{};
    submitInfo.sType = vk::VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1u;
    submitInfo.pCommandBuffers = &extCb;
    auto vkQueue = static_cast<vk::VkQueue>(hostDev.ActiveGraphicsQueue());
    M5_CHECK(pfnQueueSubmit(vkQueue, 1u, &submitInfo, vk::VK_NULL_HANDLE) == vk::VK_SUCCESS);
    M5_CHECK(pfnQueueWaitIdle(vkQueue) == vk::VK_SUCCESS);

    // Advance >= 3 frames so deferred external descriptor release fires
    for (std::uint64_t f = 2u; f <= 5u; ++f) {
        extDev.BeginFrame(f, static_cast<std::uint32_t>(f % 3u));
        extDev.EndFrame();
    }

    M5_CHECK(extState.allocs >= 1u);
    M5_CHECK(extState.frees >= 1u);
    M5_CHECK(extState.restores >= 1u);
    M5_CHECK(extState.lastCmdBuf == extCb);
    M5_CHECK(extDev.StateRestoreCount() >= 1u);

    extDev.DestroyRenderTarget(rt);
    extDev.WaitForGpuIdle();
    extDev.Shutdown();
    pfnDestroyCmdPool(vkDev, extCmdPool, nullptr);
    pfnDestroyPool(vkDev, extPool, nullptr);
    pfnDestroyDsl(vkDev, extDsl, nullptr);
    hostDev.Shutdown();
    return true;
}

bool TestVulkanRenderContextHeadlessAndSwapchain() {
    M5_CHECK(aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::Vulkan));

    // 1. Headless VulkanRenderContext
    aero::DisplaySurfaceConfig hSurfCfg{};
    hSurfCfg.width = 240u;
    hSurfCfg.height = 180u;
    hSurfCfg.headless = true;
    std::string diag;
    auto hSurf = aero::DisplaySurfaceFactory::CreateDisplaySurface(hSurfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M5_CHECK(hSurf != nullptr);

    aero::RenderContextConfig vkCfg{};
    vkCfg.requestedBackend = aero::RequestedBackend::Vulkan;
    vkCfg.surface = hSurf.get();
    vkCfg.width = 240u;
    vkCfg.height = 180u;
    auto vkCtx = aero::RenderContextFactory::CreateRenderContext(vkCfg, &diag);
    if (!vkCtx) {
        std::cout << "[INFO] VulkanRenderContext unavailable (" << diag << "), skipping context test.\n";
        return true;
    }
    M5_CHECK(vkCtx->IsInitialized() && vkCtx->Kind() == aero::BackendKind::Vulkan);

    auto runFrame = [&](aero::IRenderContext* ctx, std::uint32_t w, std::uint32_t h) -> bool {
        auto view = aero::CreateView(aero::ViewConfig{ctx->SharedDevice(), nullptr, nullptr, w, h});
        M5_CHECK(view != nullptr);
        view->SetClearColor(aero::Color{0.1f, 0.14f, 0.22f, 1.0f}, true);
        aero::VisualWorld world(nullptr, view->ResourceStore());
        const auto root = world.CreateNode(aero::VisualKind::Box);
        world.SetRoot(root);
        world.SetSize(root, static_cast<float>(w), static_cast<float>(h));
        world.SetBoxStyle(root, PackRgba(24, 48, 84, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        const auto box = world.CreateNode(aero::VisualKind::Box);
        world.AddChild(root, box);
        world.SetSize(box, 64.0f, 48.0f);
        world.SetMargin(box, 16.0f, 16.0f, 0.0f, 0.0f);
        world.SetAlignment(box, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        world.SetBoxStyle(box, PackRgba(240, 100, 60, 255), 0u, 0.0f, 0.0f, 0.0f, 0.0f, 6.0f, 6.0f, 6.0f, 6.0f);

        const aero::RenderTargetHandle rt = ctx->AcquireNextFrame();
        M5_CHECK(rt.IsValid());
        view->AttachVisualWorld(&world);
        view->Update(0.016);
        const aero::NativeCommandContext cmdCtx{aero::BackendKind::Vulkan, nullptr, nullptr, ctx->FrameInFlightIndex()};
        view->RenderOffscreen(cmdCtx);
        view->RenderMainPass(cmdCtx, rt);
        ctx->Present(rt);

        std::vector<std::uint8_t> px;
        std::uint32_t rw = 0u, rh = 0u;
        M5_CHECK(ctx->CaptureBackbufferRgba8(px, rw, rh));
        M5_CHECK(rw == w && rh == h);
        M5_CHECK(HasNonZeroPixels(px) && HasNonUniformPixels(px));
        return true;
    };

    M5_CHECK(runFrame(vkCtx.get(), 240u, 180u));
    vkCtx->Resize(400u, 300u);
    M5_CHECK(runFrame(vkCtx.get(), 400u, 300u));
    vkCtx->Resize(160u, 120u);
    M5_CHECK(runFrame(vkCtx.get(), 160u, 120u));
    vkCtx->Shutdown();

    // 2. Windowed Win32 VK_KHR_win32_surface SwapChain + Resize test (if desktop surface succeeds)
    aero::DisplaySurfaceConfig wSurfCfg{};
    wSurfCfg.width = 240u;
    wSurfCfg.height = 180u;
    wSurfCfg.headless = false;
    wSurfCfg.allowHeadlessFallback = false;
    auto wSurf = aero::DisplaySurfaceFactory::CreateDisplaySurface(wSurfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    if (wSurf && wSurf->NativeHandle().IsWindowed()) {
        aero::RenderContextConfig wVkCfg{};
        wVkCfg.requestedBackend = aero::RequestedBackend::Vulkan;
        wVkCfg.surface = wSurf.get();
        wVkCfg.width = 240u;
        wVkCfg.height = 180u;
        auto wVkCtx = aero::RenderContextFactory::CreateRenderContext(wVkCfg, &diag);
        if (wVkCtx) {
            M5_CHECK(wVkCtx->IsInitialized() && wVkCtx->Kind() == aero::BackendKind::Vulkan);
            M5_CHECK(runFrame(wVkCtx.get(), wVkCtx->Width(), wVkCtx->Height()));
            wVkCtx->Resize(400u, 300u);
            M5_CHECK(runFrame(wVkCtx.get(), wVkCtx->Width(), wVkCtx->Height()));
            wVkCtx->Resize(160u, 120u);
            M5_CHECK(runFrame(wVkCtx.get(), wVkCtx->Width(), wVkCtx->Height()));
            wVkCtx->Shutdown();
        }
    }
    return true;
}

// ============================================================================
// WebGPU Spy ProcTable & Contract Verification
// ============================================================================

struct SpyWgpuState {
    std::uintptr_t nextHandle = 100u;
    std::vector<std::string> shaderSources;
    std::vector<std::uint64_t> bindGroupLayoutMinSizes;
    std::vector<std::uint32_t> vertexStepModes;
    std::vector<std::uint32_t> bindGroupDynamicOffsets;
    std::vector<std::uint32_t> createdTextureFormats;
    std::size_t buffersCreated = 0u;
    std::size_t buffersDestroyed = 0u;
    std::size_t buffersReleased = 0u;
    std::size_t bindGroupsReleased = 0u;
    std::size_t texturesCreated = 0u;
    std::size_t texturesDestroyed = 0u;
    std::size_t texturesReleased = 0u;
    std::size_t viewsCreated = 0u;
    std::size_t viewsReleased = 0u;
    std::size_t queueWriteBufferCalls = 0u;
    std::size_t queueWriteTextureCalls = 0u;
    std::size_t queueSubmitCalls = 0u;
    std::size_t copyTexToTexCalls = 0u;
    std::size_t drawIndexedCalls = 0u;
    std::size_t passBeginCalls = 0u;
    std::size_t passEndCalls = 0u;
    std::size_t encodersCreated = 0u;
    std::size_t encodersFinished = 0u;
    std::size_t encodersReleased = 0u;
    std::size_t commandBuffersReleased = 0u;
    std::size_t renderPassesReleased = 0u;
    bool commandEncoderOpen = false;
    std::vector<void*> buffersDestroyedWhileEncoderOpen;
    std::vector<void*> buffersReleasedWhileEncoderOpen;
    std::vector<void*> bindGroupsReleasedWhileEncoderOpen;
    std::vector<void*> boundVertexBuffers;
    std::vector<void*> boundBindGroups;
    std::vector<void*> bindGroupUniformBuffers;
    std::unordered_map<void*, std::vector<std::uint8_t>> bufferData;

    void* AllocHandle() noexcept {
        return reinterpret_cast<void*>(nextHandle++);
    }
};

SpyWgpuState& GetSpyWgpu() noexcept {
    static SpyWgpuState s;
    return s;
}

aero::WebGpuProcTable MakeSpyWebGpuProcTable() {
    GetSpyWgpu() = SpyWgpuState{};
    aero::WebGpuProcTable t{};

    t.CreateInstance = [](const void*) -> aero::AeroWGPUInstance {
        return GetSpyWgpu().AllocHandle();
    };
    t.InstanceProcessEvents = [](aero::AeroWGPUInstance) {};
    t.InstanceRelease = [](aero::AeroWGPUInstance) {};
    t.AdapterRequestDevice = [](aero::AeroWGPUAdapter, const void*, void (*cb)(std::uint32_t, aero::AeroWGPUDevice, const char*, void*), void* ud) {
        if (cb) cb(0u, GetSpyWgpu().AllocHandle(), nullptr, ud);
    };
    t.DeviceGetQueue = [](aero::AeroWGPUDevice) -> aero::AeroWGPUQueue {
        return GetSpyWgpu().AllocHandle();
    };
    t.DeviceTick = [](aero::AeroWGPUDevice) {};
    t.DeviceCreateBuffer = [](aero::AeroWGPUDevice, const aero::AeroWGPUBufferDescriptor* desc) -> aero::AeroWGPUBuffer {
        auto& s = GetSpyWgpu();
        s.buffersCreated += 1u;
        void* h = s.AllocHandle();
        if (desc) {
            s.bufferData[h].resize(static_cast<std::size_t>(desc->size), 0u);
        }
        return h;
    };
    t.DeviceCreateTexture = [](aero::AeroWGPUDevice, const aero::AeroWGPUTextureDescriptor* desc) -> aero::AeroWGPUTexture {
        auto& s = GetSpyWgpu();
        s.texturesCreated += 1u;
        if (desc) s.createdTextureFormats.push_back(desc->format);
        return s.AllocHandle();
    };
    t.DeviceCreateSampler = [](aero::AeroWGPUDevice, const aero::AeroWGPUSamplerDescriptor*) -> aero::AeroWGPUSampler {
        return GetSpyWgpu().AllocHandle();
    };
    t.DeviceCreateShaderModule = [](aero::AeroWGPUDevice, const aero::AeroWGPUShaderModuleDescriptor* desc) -> aero::AeroWGPUShaderModule {
        auto& s = GetSpyWgpu();
        if (desc && desc->nextInChain) {
            const auto* wgsl = reinterpret_cast<const aero::AeroWGPUShaderModuleWGSLDescriptor*>(desc->nextInChain);
            if (wgsl->code) {
                s.shaderSources.emplace_back(wgsl->code);
            }
        }
        return s.AllocHandle();
    };
    t.DeviceCreateBindGroupLayout = [](aero::AeroWGPUDevice, const aero::AeroWGPUBindGroupLayoutDescriptor* desc) -> aero::AeroWGPUBindGroupLayout {
        auto& s = GetSpyWgpu();
        if (desc && desc->entries) {
            for (std::size_t i = 0u; i < desc->entryCount; ++i) {
                if (desc->entries[i].buffer.type == aero::AeroWGPUBufferBindingType_Uniform) {
                    s.bindGroupLayoutMinSizes.push_back(desc->entries[i].buffer.minBindingSize);
                }
            }
        }
        return s.AllocHandle();
    };
    t.DeviceCreatePipelineLayout = [](aero::AeroWGPUDevice, const aero::AeroWGPUPipelineLayoutDescriptor*) -> aero::AeroWGPUPipelineLayout {
        return GetSpyWgpu().AllocHandle();
    };
    t.DeviceCreateBindGroup = [](aero::AeroWGPUDevice, const aero::AeroWGPUBindGroupDescriptor* desc) -> aero::AeroWGPUBindGroup {
        auto& s = GetSpyWgpu();
        if (desc && desc->entries && desc->entryCount > 0u) {
            s.bindGroupUniformBuffers.push_back(desc->entries[0].buffer);
        }
        return s.AllocHandle();
    };
    t.DeviceCreateRenderPipeline = [](aero::AeroWGPUDevice, const aero::AeroWGPURenderPipelineDescriptor* desc) -> aero::AeroWGPURenderPipeline {
        auto& s = GetSpyWgpu();
        if (desc && desc->vertex.bufferCount >= 2u && desc->vertex.buffers) {
            s.vertexStepModes.push_back(desc->vertex.buffers[1].stepMode);
        }
        return s.AllocHandle();
    };
    t.DeviceCreateCommandEncoder = [](aero::AeroWGPUDevice, const void*) -> aero::AeroWGPUCommandEncoder {
        auto& s = GetSpyWgpu();
        s.encodersCreated += 1u;
        s.commandEncoderOpen = true;
        return s.AllocHandle();
    };
    t.DeviceRelease = [](aero::AeroWGPUDevice) {};
    t.QueueWriteBuffer = [](aero::AeroWGPUQueue, aero::AeroWGPUBuffer buf, std::uint64_t offset, const void* data, std::size_t size) {
        auto& s = GetSpyWgpu();
        s.queueWriteBufferCalls += 1u;
        auto it = s.bufferData.find(buf);
        if (it != s.bufferData.end() && data && offset + size <= it->second.size()) {
            std::memcpy(it->second.data() + offset, data, size);
        }
    };
    t.QueueWriteTexture = [](aero::AeroWGPUQueue, const aero::AeroWGPUImageCopyTexture*, const void*, std::size_t, const aero::AeroWGPUTextureDataLayout*, const aero::AeroWGPUExtent3D*) {
        GetSpyWgpu().queueWriteTextureCalls += 1u;
    };
    t.QueueSubmit = [](aero::AeroWGPUQueue, std::size_t, const aero::AeroWGPUCommandBuffer*) {
        GetSpyWgpu().queueSubmitCalls += 1u;
    };
    t.QueueRelease = [](aero::AeroWGPUQueue) {};
    t.BufferDestroy = [](aero::AeroWGPUBuffer buf) {
        auto& s = GetSpyWgpu();
        s.buffersDestroyed += 1u;
        if (s.commandEncoderOpen && buf) {
            s.buffersDestroyedWhileEncoderOpen.push_back(buf);
        }
    };
    t.BufferRelease = [](aero::AeroWGPUBuffer buf) {
        auto& s = GetSpyWgpu();
        s.buffersReleased += 1u;
        if (s.commandEncoderOpen && buf) {
            s.buffersReleasedWhileEncoderOpen.push_back(buf);
        }
    };
    t.TextureCreateView = [](aero::AeroWGPUTexture, const aero::AeroWGPUTextureViewDescriptor*) -> aero::AeroWGPUTextureView {
        auto& s = GetSpyWgpu();
        s.viewsCreated += 1u;
        return s.AllocHandle();
    };
    t.TextureDestroy = [](aero::AeroWGPUTexture) {
        GetSpyWgpu().texturesDestroyed += 1u;
    };
    t.TextureRelease = [](aero::AeroWGPUTexture) {
        GetSpyWgpu().texturesReleased += 1u;
    };
    t.TextureViewRelease = [](aero::AeroWGPUTextureView) {
        GetSpyWgpu().viewsReleased += 1u;
    };
    t.SamplerRelease = [](aero::AeroWGPUSampler) {};
    t.ShaderModuleRelease = [](aero::AeroWGPUShaderModule) {};
    t.BindGroupLayoutRelease = [](aero::AeroWGPUBindGroupLayout) {};
    t.PipelineLayoutRelease = [](aero::AeroWGPUPipelineLayout) {};
    t.BindGroupRelease = [](aero::AeroWGPUBindGroup bg) {
        auto& s = GetSpyWgpu();
        s.bindGroupsReleased += 1u;
        if (s.commandEncoderOpen && bg) {
            s.bindGroupsReleasedWhileEncoderOpen.push_back(bg);
        }
    };
    t.RenderPipelineRelease = [](aero::AeroWGPURenderPipeline) {};
    t.CommandEncoderBeginRenderPass = [](aero::AeroWGPUCommandEncoder, const aero::AeroWGPURenderPassDescriptor*) -> aero::AeroWGPURenderPassEncoder {
        auto& s = GetSpyWgpu();
        s.passBeginCalls += 1u;
        return s.AllocHandle();
    };
    t.CommandEncoderCopyTextureToTexture = [](aero::AeroWGPUCommandEncoder, const aero::AeroWGPUImageCopyTexture*, const aero::AeroWGPUImageCopyTexture*, const aero::AeroWGPUExtent3D*) {
        GetSpyWgpu().copyTexToTexCalls += 1u;
    };
    t.CommandEncoderFinish = [](aero::AeroWGPUCommandEncoder, const void*) -> aero::AeroWGPUCommandBuffer {
        auto& s = GetSpyWgpu();
        s.encodersFinished += 1u;
        s.commandEncoderOpen = false;
        return s.AllocHandle();
    };
    t.CommandEncoderRelease = [](aero::AeroWGPUCommandEncoder) {
        GetSpyWgpu().encodersReleased += 1u;
    };
    t.RenderPassEncoderSetPipeline = [](aero::AeroWGPURenderPassEncoder, aero::AeroWGPURenderPipeline) {};
    t.RenderPassEncoderSetBindGroup = [](aero::AeroWGPUCommandBuffer, std::uint32_t, aero::AeroWGPUBindGroup bg, std::size_t cnt, const std::uint32_t* offs) {
        auto& s = GetSpyWgpu();
        s.boundBindGroups.push_back(bg);
        for (std::size_t i = 0u; i < cnt; ++i) {
            s.bindGroupDynamicOffsets.push_back(offs[i]);
        }
    };
    t.RenderPassEncoderSetVertexBuffer = [](aero::AeroWGPURenderPassEncoder, std::uint32_t, aero::AeroWGPUBuffer buf, std::uint64_t, std::uint64_t) {
        GetSpyWgpu().boundVertexBuffers.push_back(buf);
    };
    t.RenderPassEncoderSetIndexBuffer = [](aero::AeroWGPURenderPassEncoder, aero::AeroWGPUBuffer, std::uint32_t, std::uint64_t, std::uint64_t) {};
    t.RenderPassEncoderSetViewport = [](aero::AeroWGPURenderPassEncoder, float, float, float, float, float, float) {};
    t.RenderPassEncoderSetScissorRect = [](aero::AeroWGPURenderPassEncoder, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {};
    t.RenderPassEncoderDrawIndexed = [](aero::AeroWGPURenderPassEncoder, std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t, std::uint32_t) {
        GetSpyWgpu().drawIndexedCalls += 1u;
    };
    t.RenderPassEncoderEnd = [](aero::AeroWGPURenderPassEncoder) {
        GetSpyWgpu().passEndCalls += 1u;
    };
    t.RenderPassEncoderRelease = [](aero::AeroWGPURenderPassEncoder) {
        GetSpyWgpu().renderPassesReleased += 1u;
    };
    t.CommandBufferRelease = [](aero::AeroWGPUCommandBuffer) {
        GetSpyWgpu().commandBuffersReleased += 1u;
    };
    return t;
}

bool TestWebGpuSpyProcTableAndLifecycle() {
    aero::WebGpuRenderDevice dev(MakeSpyWebGpuProcTable());
    aero::WebGpuRenderDeviceConfig cfg{};
    cfg.initialQuadCapacity = 32u;
    cfg.uniformRingBytesPerSlot = 64u * 1024u;
    M5_CHECK(dev.Initialize(cfg));
    M5_CHECK(dev.IsInitialized());
    M5_CHECK(dev.Kind() == aero::BackendKind::WebGPU);
    M5_CHECK(dev.Caps().ndcYUp);
    M5_CHECK(dev.Caps().ndcZZeroToOne);
    M5_CHECK(dev.Caps().textureOriginTopLeft);
    M5_CHECK(!dev.Caps().requiresGrayscaleSdfText);
    M5_CHECK(dev.Caps().supportsCustomShaders);

    // 3 built-in WGSL shader pairs (6 modules)
    const auto& spy = GetSpyWgpu();
    M5_CHECK(spy.shaderSources.size() == 6u);
    bool sawBinding0 = false;
    bool sawEffectMin176 = false;
    for (const std::string& src : spy.shaderSources) {
        if (src.find("@group(0) @binding(0)") != std::string::npos) sawBinding0 = true;
    }
    for (std::uint64_t ms : spy.bindGroupLayoutMinSizes) {
        if (ms >= 176u) sawEffectMin176 = true;
    }
    M5_CHECK(sawBinding0);
    M5_CHECK(sawEffectMin176);

    // Textures & dual views + external non-owning wrap
    const std::array<std::uint8_t, 16> px{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    aero::TextureDesc srgbTd{};
    srgbTd.width = 2u;
    srgbTd.height = 2u;
    srgbTd.format = aero::TextureFormat::RGBA8_SRGB;
    const aero::TextureHandle texSrgb = dev.CreateTexture(srgbTd, px.data());
    M5_CHECK(texSrgb.IsValid());

    aero::TextureDesc r8Td{};
    r8Td.width = 2u;
    r8Td.height = 2u;
    r8Td.format = aero::TextureFormat::R8_UNORM;
    const std::array<std::uint8_t, 4> r8Px{64u, 128u, 192u, 255u};
    const aero::TextureHandle texR8 = dev.CreateTexture(r8Td, r8Px.data());
    M5_CHECK(texR8.IsValid());

    aero::NativeTextureHandle extN{};
    extN.backend = aero::BackendKind::WebGPU;
    extN.primary = reinterpret_cast<std::uintptr_t>(reinterpret_cast<void*>(0xBEEF01ULL));
    extN.width = 4u;
    extN.height = 4u;
    extN.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::TextureHandle extTex = dev.WrapExternalTexture(extN);
    M5_CHECK(extTex.IsValid());
    const std::size_t destroyedBefore = spy.texturesDestroyed;
    dev.DestroyTexture(extTex);
    M5_CHECK(spy.texturesDestroyed == destroyedBefore); // Non-owning!

    // CustomShader (.ashader WGSL + PlasmaBrush + rejections)
    const aero::ShaderBlobView wgslVs = aero::GetBuiltinShaderBlob(
        aero::BuiltinShaderId::PlasmaBrush,
        aero::ShaderTargetFormat::Wgsl,
        aero::ShaderStage::Vertex);
    const aero::ShaderBlobView wgslPs = aero::GetBuiltinShaderBlob(
        aero::BuiltinShaderId::PlasmaBrush,
        aero::ShaderTargetFormat::Wgsl,
        aero::ShaderStage::Pixel);
    M5_CHECK(wgslVs.IsValid() && wgslPs.IsValid());
    const std::vector<std::uint8_t> ashd = BuildTestAshaderContainer(aero::ShaderTargetFormat::Wgsl, wgslVs, wgslPs);
    aero::CustomShaderPackage csPkg{};
    csPkg.shaderKey = 0x1122334455667788ULL;
    csPkg.backend = aero::BackendKind::WebGPU;
    csPkg.pixelBytecode = ashd.data();
    csPkg.pixelBytecodeSize = ashd.size();
    csPkg.userParamBytes = 64u;
    csPkg.customTextureSlots = 2u;
    const aero::CustomShaderHandle csHandle = dev.RegisterCustomShader(csPkg);
    M5_CHECK(csHandle.IsValid());

    aero::CustomShaderPackage badParam = csPkg;
    badParam.userParamBytes = 256u;
    M5_CHECK(!dev.RegisterCustomShader(badParam).IsValid());
    aero::CustomShaderPackage badTex = csPkg;
    badTex.customTextureSlots = 4u;
    M5_CHECK(!dev.RegisterCustomShader(badTex).IsValid());

    // RenderTarget + two-stage pass + 6 frames wraparound + ring growth + Instance vs Vertex clipW
    aero::RenderTargetDesc rtd{};
    rtd.width = 128u;
    rtd.height = 96u;
    rtd.format = aero::TextureFormat::RGBA16F;
    const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtd);
    M5_CHECK(rt.IsValid());
    const aero::TextureHandle rtTex = dev.GetRenderTargetTexture(rt);
    M5_CHECK(rtTex.IsValid());
    const aero::RenderTargetHandle rtBackdrop = dev.CreateRenderTarget(rtd);
    M5_CHECK(rtBackdrop.IsValid());

    for (std::uint64_t f = 1u; f <= 6u; ++f) {
        const std::uint32_t slot = static_cast<std::uint32_t>(f % 3u);
        dev.BeginFrame(f, slot);

        // Large vertex mapping on frame 1 (>64KB initial floor) forces vertex ring buffer growth
        const std::size_t vBytes = (f == 1u) ? (96u * 1024u) : (4u * sizeof(aero::AeroVertex));
        std::size_t vOff = 0u;
        void* vp = dev.MapVertices(vBytes, vOff);
        M5_CHECK(vp != nullptr);
        std::memset(vp, 0, vBytes);
        dev.UnmapVertices();

        std::size_t cwOff = 0u;
        float* cwp = dev.MapClipW(4u, cwOff);
        M5_CHECK(cwp != nullptr);
        cwp[0] = cwp[1] = cwp[2] = cwp[3] = 1.0f;
        dev.UnmapClipW();

        const aero::NativeCommandContext ctx{aero::BackendKind::WebGPU, nullptr, nullptr, slot};
        dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.1f, 0.2f, 0.3f, 1.0f}, true});

        aero::RenderBatchCommand uberCmd{};
        uberCmd.pipeline = aero::RenderPipelineKind::UberUi;
        uberCmd.vertexByteOffset = vOff;
        uberCmd.vertexCount = 4u;
        uberCmd.indexCount = 6u;
        uberCmd.hasPerspective3D = false; // Instance stepMode
        uberCmd.uiAtlasTex = texR8;
        uberCmd.imageTex = texSrgb;
        uberCmd.outputEncoding = aero::OutputColorEncoding::LinearSRGB;
        uberCmd.viewportWidth = 128.0f;
        uberCmd.viewportHeight = 96.0f;
        dev.DrawBatch(ctx, uberCmd);

        aero::RenderBatchCommand fxCmd{};
        fxCmd.pipeline = aero::RenderPipelineKind::EffectPostProcess;
        fxCmd.vertexByteOffset = vOff;
        fxCmd.vertexCount = 4u;
        fxCmd.indexCount = 6u;
        fxCmd.clipWFloatOffset = cwOff;
        fxCmd.hasPerspective3D = true; // Vertex stepMode
        fxCmd.imageTex = rtTex;
        fxCmd.auxTex = texR8;
        fxCmd.viewportWidth = 128.0f;
        fxCmd.viewportHeight = 96.0f;
        dev.DrawBatch(ctx, fxCmd);

        aero::RenderBatchCommand csCmd{};
        csCmd.pipeline = aero::RenderPipelineKind::CustomBrush;
        csCmd.customShader = csHandle;
        csCmd.vertexByteOffset = vOff;
        csCmd.vertexCount = 4u;
        csCmd.indexCount = 6u;
        csCmd.imageTex = texSrgb;
        csCmd.auxTex = texR8;
        csCmd.viewportWidth = 128.0f;
        csCmd.viewportHeight = 96.0f;
        dev.DrawBatch(ctx, csCmd);

        dev.EndOffscreenPass(ctx, rt);
        dev.CopyBackdropRegion(ctx, rtTex, aero::RectU32{0u, 0u, 64u, 64u}, rtBackdrop);
        dev.EndFrame();
    }

    M5_CHECK(dev.RingGrowthCount() > 0u);
    M5_CHECK(dev.DrawBatchCount() == 18u);
    M5_CHECK(dev.PipelineCacheSize() >= 3u);
    M5_CHECK(dev.BindGroupCreateCount() > 0u);
    M5_CHECK(spy.queueSubmitCalls == 6u);
    M5_CHECK(spy.copyTexToTexCalls == 6u);

    // Check both Instance (1) and Vertex (0) stepMode were emitted on slot 1, and dynamic uniform offsets are 256B-aligned
    bool sawInstance = false;
    bool sawVertex = false;
    for (std::uint32_t sm : spy.vertexStepModes) {
        if (sm == aero::AeroWGPUVertexStepMode_Instance) sawInstance = true;
        if (sm == aero::AeroWGPUVertexStepMode_Vertex) sawVertex = true;
    }
    M5_CHECK(sawInstance && sawVertex);
    for (std::uint32_t off : spy.bindGroupDynamicOffsets) {
        M5_CHECK((off % 256u) == 0u);
    }

    dev.UnregisterCustomShader(csHandle);
    dev.DestroyRenderTarget(rtBackdrop);
    dev.DestroyRenderTarget(rt);
    dev.DestroyTexture(texR8);
    dev.DestroyTexture(texSrgb);
    dev.Shutdown();
    M5_CHECK(!dev.IsInitialized());
    return true;
}

bool TestWebGpuMidFrameResizeAndAdversarialEdges() {
    aero::WebGpuRenderDevice dev(MakeSpyWebGpuProcTable());
    aero::WebGpuRenderDeviceConfig cfg{};
    cfg.initialQuadCapacity = 32u;
    cfg.uniformRingBytesPerSlot = 256u * 1024u;
    M5_CHECK(dev.Initialize(cfg));

    const auto& spy = GetSpyWgpu();

    const std::array<std::uint8_t, 4> px{10u, 20u, 30u, 255u};
    aero::TextureDesc td{};
    td.width = 1u;
    td.height = 1u;
    td.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::TextureHandle tex8 = dev.CreateTexture(td, px.data());
    M5_CHECK(tex8.IsValid());

    aero::RenderTargetDesc rtd8{};
    rtd8.width = 64u;
    rtd8.height = 64u;
    rtd8.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt8 = dev.CreateRenderTarget(rtd8);
    M5_CHECK(rt8.IsValid());

    aero::RenderTargetDesc rtd16f{};
    rtd16f.width = 64u;
    rtd16f.height = 64u;
    rtd16f.format = aero::TextureFormat::RGBA16F;
    const aero::RenderTargetHandle rt16f = dev.CreateRenderTarget(rtd16f);
    M5_CHECK(rt16f.IsValid());

    // 1. RegisterCustomShader must reject bad magic (0xDEADBEEF), NUL-containing binary, raw GLSL, and Glsl330-only .ashader
    {
        const aero::ShaderBlobView wgslVs = aero::GetBuiltinShaderBlob(
            aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Wgsl, aero::ShaderStage::Vertex);
        const aero::ShaderBlobView wgslPs = aero::GetBuiltinShaderBlob(
            aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Wgsl, aero::ShaderStage::Pixel);
        M5_CHECK(wgslVs.IsValid() && wgslPs.IsValid());

        std::vector<std::uint8_t> badMagicAshd = BuildTestAshaderContainer(aero::ShaderTargetFormat::Wgsl, wgslVs, wgslPs);
        const std::uint32_t deadBeef = 0xDEADBEEFu;
        std::memcpy(badMagicAshd.data(), &deadBeef, sizeof(deadBeef));
        aero::CustomShaderPackage badMagicPkg{};
        badMagicPkg.shaderKey = 0x101u;
        badMagicPkg.backend = aero::BackendKind::WebGPU;
        badMagicPkg.pixelBytecode = badMagicAshd.data();
        badMagicPkg.pixelBytecodeSize = badMagicAshd.size();
        badMagicPkg.userParamBytes = 64u;
        badMagicPkg.customTextureSlots = 2u;
        M5_CHECK(!dev.RegisterCustomShader(badMagicPkg).IsValid());

        const std::array<std::uint8_t, 24> binBlob{1u, 2u, 0u, 3u, 4u, 5u};
        aero::CustomShaderPackage binPkg = badMagicPkg;
        binPkg.shaderKey = 0x102u;
        binPkg.pixelBytecode = binBlob.data();
        binPkg.pixelBytecodeSize = binBlob.size();
        M5_CHECK(!dev.RegisterCustomShader(binPkg).IsValid());

        const char glslText[] = "#version 330 core\nvoid CustomBrushMain() {}\n";
        aero::CustomShaderPackage rawGlslPkg = badMagicPkg;
        rawGlslPkg.shaderKey = 0x103u;
        rawGlslPkg.pixelBytecode = glslText;
        rawGlslPkg.pixelBytecodeSize = sizeof(glslText) - 1u;
        M5_CHECK(!dev.RegisterCustomShader(rawGlslPkg).IsValid());

        const aero::ShaderBlobView glslVs = aero::GetBuiltinShaderBlob(
            aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Vertex);
        const aero::ShaderBlobView glslPs = aero::GetBuiltinShaderBlob(
            aero::BuiltinShaderId::PlasmaBrush, aero::ShaderTargetFormat::Glsl330, aero::ShaderStage::Pixel);
        M5_CHECK(glslVs.IsValid() && glslPs.IsValid());
        const std::vector<std::uint8_t> glslAshd = BuildTestAshaderContainer(aero::ShaderTargetFormat::Glsl330, glslVs, glslPs);
        aero::CustomShaderPackage glslAshdPkg = badMagicPkg;
        glslAshdPkg.shaderKey = 0x104u;
        glslAshdPkg.pixelBytecode = glslAshd.data();
        glslAshdPkg.pixelBytecodeSize = glslAshd.size();
        M5_CHECK(!dev.RegisterCustomShader(glslAshdPkg).IsValid());
    }

    // 2. Same-frame post-DrawBatch mid-frame vertex (>64KB), clipW (>16KB), and UBO (>256KB) growth
    const aero::NativeCommandContext ctx{aero::BackendKind::WebGPU, nullptr, nullptr, 0u};
    dev.BeginFrame(1u, 0u);

    std::size_t vOff0 = 0u;
    void* vp0 = dev.MapVertices(4096u, vOff0);
    M5_CHECK(vp0 != nullptr && vOff0 == 0u);
    std::memset(vp0, 0xA5, 4096u);
    dev.UnmapVertices();

    std::size_t cwOff0 = 0u;
    float* cwp0 = dev.MapClipW(16u, cwOff0);
    M5_CHECK(cwp0 != nullptr && cwOff0 == 0u);
    for (std::size_t i = 0u; i < 16u; ++i) cwp0[i] = 1.25f;
    dev.UnmapClipW();

    dev.BeginOffscreenPass(ctx, rt16f, aero::ClearDesc{aero::Color{0, 0, 0, 1}, true});
    aero::RenderBatchCommand fxCmd{};
    fxCmd.pipeline = aero::RenderPipelineKind::EffectPostProcess;
    fxCmd.vertexByteOffset = vOff0;
    fxCmd.vertexCount = 4u;
    fxCmd.indexCount = 6u;
    fxCmd.clipWFloatOffset = cwOff0;
    fxCmd.hasPerspective3D = true;
    fxCmd.imageTex = tex8;
    fxCmd.auxTex = tex8;
    fxCmd.viewportWidth = 64.0f;
    fxCmd.viewportHeight = 64.0f;
    dev.DrawBatch(ctx, fxCmd);
    dev.EndOffscreenPass(ctx, rt16f);

    const aero::AeroWGPUBuffer vbBefore = dev.RingVertexBufferHandle(0u);
    const aero::AeroWGPUBuffer cwBefore = dev.RingClipWBufferHandle(0u);
    M5_CHECK(!spy.bindGroupUniformBuffers.empty());
    void* const uboBefore = spy.bindGroupUniformBuffers.back();
    M5_CHECK(spy.bufferData.find(uboBefore) != spy.bufferData.end());
    const std::vector<std::uint8_t> uboPrefixSnapshot(
        spy.bufferData.at(uboBefore).begin(),
        spy.bufferData.at(uboBefore).begin() + 512);

    // Grow vertex (>64KB) and clipW (>16KB) mid-frame AFTER DrawBatch #1
    std::size_t vOff1 = 0u;
    void* vp1 = dev.MapVertices(96u * 1024u, vOff1);
    M5_CHECK(vp1 != nullptr && vOff1 == 4096u);
    std::memset(vp1, 0x5A, 96u * 1024u);
    dev.UnmapVertices();

    std::size_t cwOff1 = 0u;
    float* cwp1 = dev.MapClipW(8192u, cwOff1);
    M5_CHECK(cwp1 != nullptr && cwOff1 == 16u);
    for (std::size_t i = 0u; i < 8192u; ++i) cwp1[i] = 2.5f;
    dev.UnmapClipW();

    const aero::AeroWGPUBuffer vbAfter = dev.RingVertexBufferHandle(0u);
    const aero::AeroWGPUBuffer cwAfter = dev.RingClipWBufferHandle(0u);
    M5_CHECK(vbAfter != nullptr && vbAfter != vbBefore);
    M5_CHECK(cwAfter != nullptr && cwAfter != cwBefore);

    // Old buffers must NOT be destroyed or released mid-frame while encoder is open
    M5_CHECK(spy.buffersDestroyedWhileEncoderOpen.empty());
    M5_CHECK(spy.buffersReleasedWhileEncoderOpen.empty());

    // New vertex & clipW buffers must retain [0..used) from earlier mappings in this frame
    {
        const auto& vbBytes = spy.bufferData.at(vbAfter);
        M5_CHECK(vbBytes.size() >= vOff1 + 96u * 1024u);
        for (std::size_t i = 0u; i < 4096u; ++i) {
            M5_CHECK(vbBytes[i] == 0xA5u);
        }
        for (std::size_t i = vOff1; i < vOff1 + 96u * 1024u; ++i) {
            M5_CHECK(vbBytes[i] == 0x5Au);
        }

        const auto& cwBytes = spy.bufferData.at(cwAfter);
        M5_CHECK(cwBytes.size() >= (cwOff1 + 8192u) * sizeof(float));
        for (std::size_t i = 0u; i < 16u; ++i) {
            float v = 0.0f;
            std::memcpy(&v, cwBytes.data() + i * sizeof(float), sizeof(float));
            M5_CHECK(v == 1.25f);
        }
        for (std::size_t i = cwOff1; i < cwOff1 + 8192u; ++i) {
            float v = 0.0f;
            std::memcpy(&v, cwBytes.data() + i * sizeof(float), sizeof(float));
            M5_CHECK(v == 2.5f);
        }
    }

    // Grow UBO (>256KB) mid-frame via 520 EffectPostProcess draws (each consumes 2x256B = 512B)
    dev.BeginOffscreenPass(ctx, rt16f, aero::ClearDesc{aero::Color{0, 0, 0, 1}, false});
    fxCmd.vertexByteOffset = vOff1;
    fxCmd.clipWFloatOffset = cwOff1;
    for (int i = 0; i < 520; ++i) {
        dev.DrawBatch(ctx, fxCmd);
    }
    dev.EndOffscreenPass(ctx, rt16f);

    void* const uboAfter = spy.bindGroupUniformBuffers.back();
    M5_CHECK(uboAfter != nullptr && uboAfter != uboBefore);
    M5_CHECK(spy.queueSubmitCalls == 0u);
    M5_CHECK(spy.buffersDestroyedWhileEncoderOpen.empty());
    M5_CHECK(spy.buffersReleasedWhileEncoderOpen.empty());
    M5_CHECK(spy.bindGroupsReleasedWhileEncoderOpen.empty());
    {
        const auto& uboBytes = spy.bufferData.at(uboAfter);
        M5_CHECK(uboBytes.size() > 256u * 1024u);
        M5_CHECK(std::memcmp(uboBytes.data(), uboPrefixSnapshot.data(), 512u) == 0);
    }

    dev.EndFrame();
    M5_CHECK(spy.queueSubmitCalls == 1u);

    // 3. CopyBackdropRegion format mismatch (RGBA8_UNORM -> RGBA16F) triggers mode-0 EffectPostProcess fallback
    dev.BeginFrame(2u, 1u);
    const std::size_t copyBefore = spy.copyTexToTexCalls;
    const std::size_t passBeginBefore = spy.passBeginCalls;
    const std::size_t passEndBefore = spy.passEndCalls;
    const std::size_t drawBefore = spy.drawIndexedCalls;
    dev.CopyBackdropRegion(ctx, dev.GetRenderTargetTexture(rt8), aero::RectU32{0u, 0u, 32u, 32u}, rt16f);
    M5_CHECK(spy.copyTexToTexCalls == copyBefore);
    M5_CHECK(spy.passBeginCalls == passBeginBefore + 1u);
    M5_CHECK(spy.passEndCalls == passEndBefore + 1u);
    M5_CHECK(spy.drawIndexedCalls == drawBefore + 1u);

    // Also verify CopyBackdropRegion mismatch inside an open offscreen pass suspends & resumes parent pass cleanly
    dev.BeginOffscreenPass(ctx, rt8, aero::ClearDesc{aero::Color{0, 0, 0, 1}, true});
    dev.CopyBackdropRegion(ctx, dev.GetRenderTargetTexture(rt8), aero::RectU32{0u, 0u, 32u, 32u}, rt16f);
    dev.EndOffscreenPass(ctx, rt8);
    M5_CHECK(spy.copyTexToTexCalls == copyBefore);
    M5_CHECK(spy.passBeginCalls == passBeginBefore + 4u); // +1 standalone, +1 parent, +1 fallback, +1 resume
    M5_CHECK(spy.passEndCalls == passEndBefore + 4u);
    M5_CHECK(spy.drawIndexedCalls == drawBefore + 2u);
    dev.EndFrame();

    // Rotate through slot 2, then wrap back to slot 0 and verify retired buffers + bind groups are released now
    dev.BeginFrame(3u, 2u);
    dev.EndFrame();

    const std::size_t destroyedBeforeWrap = spy.buffersDestroyed;
    const std::size_t releasedBeforeWrap = spy.buffersReleased;
    const std::size_t bgReleasedBeforeWrap = spy.bindGroupsReleased;
    dev.BeginFrame(4u, 0u);
    M5_CHECK(spy.buffersDestroyed >= destroyedBeforeWrap + 3u);
    M5_CHECK(spy.buffersReleased >= releasedBeforeWrap + 3u);
    M5_CHECK(spy.bindGroupsReleased > bgReleasedBeforeWrap);
    dev.EndFrame();

    dev.DestroyRenderTarget(rt16f);
    dev.DestroyRenderTarget(rt8);
    dev.DestroyTexture(tex8);
    dev.Shutdown();
    M5_CHECK(!dev.IsInitialized());
    return true;
}

bool TestWebGpuUnendedFrameRecovery() {
    aero::WebGpuRenderDevice dev(MakeSpyWebGpuProcTable());
    aero::WebGpuRenderDeviceConfig cfg{};
    cfg.initialQuadCapacity = 64u;
    M5_CHECK(dev.Initialize(cfg));
    auto& spy = GetSpyWgpu();

    aero::RenderTargetDesc rtd{};
    rtd.width = 64u;
    rtd.height = 64u;
    rtd.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rtA = dev.CreateRenderTarget(rtd);
    const aero::RenderTargetHandle rtB = dev.CreateRenderTarget(rtd);
    M5_CHECK(rtA.IsValid() && rtB.IsValid());

    const aero::NativeCommandContext ctx{aero::BackendKind::WebGPU, nullptr, nullptr, 0u};

    // Frame 1 (slot 0): open pass + draw, then intentionally omit EndOffscreenPass and EndFrame
    dev.BeginFrame(1u, 0u);
    std::size_t vOff = 0u;
    void* vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
    M5_CHECK(vp != nullptr);
    std::memset(vp, 0, 4u * sizeof(aero::AeroVertex));
    dev.UnmapVertices();

    std::size_t cwOff = 0u;
    float* cwp = dev.MapClipW(4u, cwOff);
    M5_CHECK(cwp != nullptr);
    cwp[0] = cwp[1] = cwp[2] = cwp[3] = 1.0f;
    dev.UnmapClipW();

    dev.BeginOffscreenPass(ctx, rtA, aero::ClearDesc{aero::Color{1, 0, 0, 1}, true});
    aero::RenderBatchCommand cmd{};
    cmd.pipeline = aero::RenderPipelineKind::EffectPostProcess;
    cmd.vertexByteOffset = vOff;
    cmd.vertexCount = 4u;
    cmd.indexCount = 6u;
    cmd.clipWFloatOffset = cwOff;
    cmd.viewportWidth = 64.0f;
    cmd.viewportHeight = 64.0f;
    dev.DrawBatch(ctx, cmd);

    M5_CHECK(spy.commandEncoderOpen);
    M5_CHECK(spy.encodersCreated == 1u);
    M5_CHECK(spy.passBeginCalls == 1u);
    M5_CHECK(spy.passEndCalls == 0u);
    M5_CHECK(spy.queueSubmitCalls == 0u);

    // Frame 2 (slot 1): BeginFrame must close lingering pass/stack and finish+release lingering encoder
    dev.BeginFrame(2u, 1u);
    M5_CHECK(spy.passEndCalls == 1u);
    M5_CHECK(spy.renderPassesReleased == 1u);
    M5_CHECK(spy.encodersFinished == 1u);
    M5_CHECK(spy.encodersReleased == 1u);
    M5_CHECK(spy.commandBuffersReleased == 1u);
    M5_CHECK(spy.queueSubmitCalls == 0u);
    M5_CHECK(spy.encodersCreated == 2u);
    M5_CHECK(spy.commandEncoderOpen);
    M5_CHECK(spy.buffersDestroyedWhileEncoderOpen.empty());
    M5_CHECK(spy.buffersReleasedWhileEncoderOpen.empty());

    // Normal pass + draw + EndFrame on slot 1
    vp = dev.MapVertices(4u * sizeof(aero::AeroVertex), vOff);
    M5_CHECK(vp != nullptr);
    std::memset(vp, 0, 4u * sizeof(aero::AeroVertex));
    dev.UnmapVertices();
    cwp = dev.MapClipW(4u, cwOff);
    M5_CHECK(cwp != nullptr);
    cwp[0] = cwp[1] = cwp[2] = cwp[3] = 1.0f;
    dev.UnmapClipW();

    dev.BeginOffscreenPass(ctx, rtB, aero::ClearDesc{aero::Color{0, 1, 0, 1}, true});
    cmd.vertexByteOffset = vOff;
    cmd.clipWFloatOffset = cwOff;
    dev.DrawBatch(ctx, cmd);
    dev.EndOffscreenPass(ctx, rtB);
    dev.EndFrame();

    M5_CHECK(spy.passBeginCalls == 2u);
    M5_CHECK(spy.passEndCalls == 2u);
    M5_CHECK(spy.renderPassesReleased == 2u);
    M5_CHECK(spy.drawIndexedCalls == 2u);
    M5_CHECK(spy.queueSubmitCalls == 1u);
    M5_CHECK(!spy.commandEncoderOpen);

    // Wrap around through slot 2 and back to slot 0 cleanly
    dev.BeginFrame(3u, 2u);
    dev.EndFrame();
    dev.BeginFrame(4u, 0u);
    dev.BeginOffscreenPass(ctx, rtA, aero::ClearDesc{aero::Color{0, 0, 1, 1}, true});
    dev.DrawBatch(ctx, cmd);
    dev.EndOffscreenPass(ctx, rtA);
    dev.EndFrame();
    M5_CHECK(spy.queueSubmitCalls == 3u);
    M5_CHECK(!spy.commandEncoderOpen);

    dev.DestroyRenderTarget(rtB);
    dev.DestroyRenderTarget(rtA);
    dev.Shutdown();
    M5_CHECK(!dev.IsInitialized());
    return true;
}

bool TestWebGpuAndMetalHostRegistrationContracts() {
    M5_CHECK(aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::WebGPU));

    aero::DisplaySurfaceConfig surfCfg{};
    surfCfg.width = 160u;
    surfCfg.height = 120u;
    surfCfg.headless = true;
    std::string diag;
    auto surf = aero::DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M5_CHECK(surf != nullptr);

    // On desktop without webgpu_dawn.dll / wgpu_native.dll, CreateRenderContext(WebGPU) fails cleanly with diagnostic
    aero::RenderContextConfig wgpuCfg{};
    wgpuCfg.requestedBackend = aero::RequestedBackend::WebGPU;
    wgpuCfg.surface = surf.get();
    wgpuCfg.width = 160u;
    wgpuCfg.height = 120u;
    std::string wgpuDiag;
    auto wgpuCtx = aero::RenderContextFactory::CreateRenderContext(wgpuCfg, &wgpuDiag);
    if (!wgpuCtx) {
        M5_CHECK(!wgpuDiag.empty());
    }

    // MetalRenderDevice pure C++17 /GR- header compilation + non-Apple unregistered guard
    aero::MetalRenderDeviceConfig mtlCfg{};
    mtlCfg.initialQuadCapacity = 64u;
#if defined(__APPLE__)
    M5_CHECK(aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::Metal));
    aero::MetalRenderDevice mtlDev;
    M5_CHECK(mtlDev.Initialize(mtlCfg));
    M5_CHECK(mtlDev.Kind() == aero::BackendKind::Metal);
    aero::RenderTargetDesc rtd{};
    rtd.width = 64u;
    rtd.height = 64u;
    rtd.format = aero::TextureFormat::BGRA8_UNORM;
    auto rt = mtlDev.CreateRenderTarget(rtd);
    M5_CHECK(rt.IsValid());
    mtlDev.BeginFrame(1u, 0u);
    const aero::NativeCommandContext ctx{aero::BackendKind::Metal, nullptr, nullptr, 0u};
    mtlDev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{aero::Color{0.2f, 0.5f, 0.8f, 1.0f}, true});
    mtlDev.EndOffscreenPass(ctx, rt);
    mtlDev.EndFrame();
    std::vector<std::uint8_t> mtlPx;
    M5_CHECK(mtlDev.ReadbackRenderTargetRgba8(rt, 64u, 64u, mtlPx));
    M5_CHECK(HasNonZeroPixels(mtlPx));
    mtlDev.DestroyRenderTarget(rt);
    mtlDev.Shutdown();
#else
    M5_CHECK(!aero::RenderContextFactory::IsBackendRegistered(aero::RequestedBackend::Metal));
    aero::RenderContextConfig mtlCtxCfg{};
    mtlCtxCfg.requestedBackend = aero::RequestedBackend::Metal;
    mtlCtxCfg.surface = surf.get();
    std::string mtlDiag;
    auto mtlCtx = aero::RenderContextFactory::CreateRenderContext(mtlCtxCfg, &mtlDiag);
    M5_CHECK(mtlCtx == nullptr && !mtlDiag.empty());
#endif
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

bool TestSamplesParityVulkanAndSoftware() {
    namespace fs = std::filesystem;
#if !defined(AERO_VIEWER_EXE)
    return true;
#else
    aero::VulkanRenderDevice probe;
    if (!probe.Initialize()) {
        return true;
    }
    probe.Shutdown();

    const fs::path viewer(AERO_VIEWER_EXE);
    const fs::path samplesDir(AERO_SAMPLES_DIR);
    if (!fs::exists(viewer) || !fs::exists(samplesDir)) {
        return true;
    }

    const fs::path tempDir = fs::path(AERO_TEST_TEMP_DIR) / "m5_parity";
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

        std::vector<std::uint8_t> swPx, vkPx;
        std::uint32_t w0 = 0u, h0 = 0u, w1 = 0u, h1 = 0u;
        M5_CHECK(renderSample("sw", swPx, w0, h0));
        M5_CHECK(renderSample("vk", vkPx, w1, h1));
        M5_CHECK(w0 == w1 && h0 == h1);

        const double maeSwVk = ComputeMaeRgb(swPx, vkPx);
        std::cout << "[PARITY] " << name << " MAE(SW,VK)=" << maeSwVk << "\n";
        M5_CHECK(maeSwVk < 25.0);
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
    const std::array<Case, 12> cases{{
        {"VulkanDualPathAndOrientationParity", &TestVulkanDualPathAndOrientationParity},
        {"VulkanRingWraparoundOverflowAndDeferredRelease", &TestVulkanRingWraparoundOverflowAndDeferredRelease},
        {"VulkanUnendedFrameRecoveryAndNonLifo", &TestVulkanUnendedFrameRecoveryAndNonLifo},
        {"VulkanPersistentUploadsAcrossUnendedFrames", &TestVulkanPersistentUploadsAcrossUnendedFrames},
        {"VulkanTexturesCustomShaderAndColorEncodings", &TestVulkanTexturesCustomShaderAndColorEncodings},
        {"VulkanExternalCallbacksAndStateRestoration", &TestVulkanExternalCallbacksAndStateRestoration},
        {"VulkanRenderContextHeadlessAndSwapchain", &TestVulkanRenderContextHeadlessAndSwapchain},
        {"WebGpuSpyProcTableAndLifecycle", &TestWebGpuSpyProcTableAndLifecycle},
        {"WebGpuMidFrameResizeAndAdversarialEdges", &TestWebGpuMidFrameResizeAndAdversarialEdges},
        {"WebGpuUnendedFrameRecovery", &TestWebGpuUnendedFrameRecovery},
        {"WebGpuAndMetalHostRegistrationContracts", &TestWebGpuAndMetalHostRegistrationContracts},
        {"SamplesParityVulkanAndSoftware", &TestSamplesParityVulkanAndSoftware},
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
    std::cout << "M5 Cross-Platform RHI tests: " << passed << "/" << cases.size() << " passed.\n";
    return (passed == static_cast<int>(cases.size())) ? 0 : 1;
}
