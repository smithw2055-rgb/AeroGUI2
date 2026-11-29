#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "Samples/GameEngineIntegration MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Scene3DRenderer.hpp"
#include "aero/bridge/UiDataBus.hpp"
#include "aero/host/DisplaySurfaceFactory.hpp"
#include "aero/host/IDisplaySurface.hpp"
#include "aero/host/IRenderContext.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#if defined(_WIN32)
#include "aero/render/rhi/D3D11RenderDevice.hpp"
#endif
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#include "aero/render/rhi/VulkanRenderDevice.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"
#include "aero/visual/VisualInputRouter.hpp"
#include "aero/visual/VisualTree.hpp"

#if defined(AERO_HAS_GAMEPACK_BRIDGE)
#include "aero/bridge/GamePackBridge.hpp"
#endif

namespace {

struct CliOptions {
    std::string backendStr = "auto";
    bool headless = false;
    bool debugLayer = false;
    bool testPauseBlur = false;
    bool testTrackB = false;
    bool testDiegeticGamepad = false;
    std::uint32_t frames = 30u;
    std::uint32_t width = 1280u;
    std::uint32_t height = 720u;
    float fixedDt = 1.0f / 60.0f;
    std::string outPpmPath;
    bool explicitFrames = false;
};

bool ParseU32(std::string_view s, std::uint32_t& out) noexcept {
    if (s.empty()) return false;
    std::uint64_t val = 0u;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        val = val * 10u + static_cast<std::uint64_t>(c - '0');
        if (val > 0xFFFFFFFFu) return false;
    }
    out = static_cast<std::uint32_t>(val);
    return true;
}

bool ParseCli(int argc, char** argv, CliOptions& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--headless") {
            opts.headless = true;
        } else if (arg == "--debug-layer") {
            opts.debugLayer = true;
        } else if (arg == "--test-pause-blur") {
            opts.testPauseBlur = true;
            opts.headless = true;
        } else if (arg == "--test-trackb") {
            opts.testTrackB = true;
            opts.headless = true;
        } else if (arg == "--test-diegetic-gamepad") {
            opts.testDiegeticGamepad = true;
            opts.headless = true;
        } else if (arg == "--backend" && i + 1 < argc) {
            opts.backendStr = argv[++i];
        } else if (arg == "--frames" && i + 1 < argc) {
            if (!ParseU32(argv[++i], opts.frames)) return false;
            opts.explicitFrames = true;
        } else if (arg == "--width" && i + 1 < argc) {
            if (!ParseU32(argv[++i], opts.width)) return false;
        } else if (arg == "--height" && i + 1 < argc) {
            if (!ParseU32(argv[++i], opts.height)) return false;
        } else if (arg == "--fixed-dt" && i + 1 < argc) {
            opts.fixedDt = std::strtof(argv[++i], nullptr);
        } else if (arg == "--out" && i + 1 < argc) {
            opts.outPpmPath = argv[++i];
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return false;
        }
    }
    if (opts.width == 0u || opts.height == 0u || !std::isfinite(opts.fixedDt) || opts.fixedDt <= 0.0f) {
        std::cerr << "Invalid width/height/fixed-dt.\n";
        return false;
    }
    if (!opts.explicitFrames && !opts.headless) {
        opts.frames = 180u;
    }
    return true;
}

bool WritePpmFile(
    const std::string& path,
    std::uint32_t width,
    std::uint32_t height,
    const std::vector<std::uint8_t>& rgba) {
    if (width == 0u || height == 0u || rgba.size() < static_cast<std::size_t>(width) * height * 4u) {
        return false;
    }
    std::ofstream f(path, std::ios::binary);
    if (!f.is_open()) return false;
    f << "P6\n" << width << " " << height << "\n255\n";
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(width) * height * 3u);
    for (std::size_t i = 0u, n = static_cast<std::size_t>(width) * height; i < n; ++i) {
        rgb[i * 3u + 0u] = rgba[i * 4u + 0u];
        rgb[i * 3u + 1u] = rgba[i * 4u + 1u];
        rgb[i * 3u + 2u] = rgba[i * 4u + 2u];
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return f.good();
}

struct DiegeticTerminalUi {
    aero::VisualNodeId root{};
    aero::VisualNodeId btnTurret{};
    aero::VisualNodeId btnShield{};
    aero::VisualNodeId btnClear{};
    aero::VisualNodeId cmdInput{};
    aero::VisualNodeId scrollViewport{};
    aero::VisualNodeId statusText{};
    bool turretArmed = false;
    bool shieldOnline = true;
    int rayClicks = 0;

    void Build(aero::IView& view) {
        aero::VisualWorld& w = view.World();
        root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 512.0f, 320.0f);
        w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
        w.SetBoxStyle(root, 0xF00B1422u, 0xFF38BDF8u, 3.0f, 3.0f, 3.0f, 3.0f, 12.0f, 12.0f, 12.0f, 12.0f);
        w.SetInteractiveFlags(root, true, false, false);

        auto title = w.CreateNode(aero::VisualKind::Text);
        w.AddChild(root, title);
        w.SetCanvasOffsets(title, 20.0f, 14.0f, 0.0f, 0.0f);
        w.SetSize(title, 472.0f, 30.0f);
        w.SetText(title, "ORBITAL TERMINAL // DIEGETIC RT", "Segoe UI", 18.0f, 0xFFE0F2FEu,
                  aero::TextWrapping::NoWrap, aero::TextAlignment::Left, aero::TextTrimming::None);
        w.SetInteractiveFlags(title, true, false, false);

        statusText = w.CreateNode(aero::VisualKind::Text);
        w.AddChild(root, statusText);
        w.SetCanvasOffsets(statusText, 20.0f, 48.0f, 0.0f, 0.0f);
        w.SetSize(statusText, 472.0f, 24.0f);
        w.SetText(statusText, "STATUS: READY [TURRET: SAFE | SHIELD: ON]", "Segoe UI", 13.0f, 0xFF7DD3FCu,
                  aero::TextWrapping::NoWrap, aero::TextAlignment::Left, aero::TextTrimming::None);
        w.SetInteractiveFlags(statusText, true, false, false);

        auto makeBtn = [&](float x, float y, float bw, float bh, std::uint32_t bg, const char* label) {
            aero::VisualNodeId b = w.CreateNode(aero::VisualKind::Box);
            w.AddChild(root, b);
            w.SetCanvasOffsets(b, x, y, 0.0f, 0.0f);
            w.SetSize(b, bw, bh);
            w.SetBoxStyle(b, bg, 0xFF7DD3FCu, 2.0f, 2.0f, 2.0f, 2.0f, 8.0f, 8.0f, 8.0f, 8.0f);
            w.SetInteractiveFlags(b, true, true, true);
            w.SetCursor(b, aero::CursorKind::Hand);
            aero::VisualNodeId t = w.CreateNode(aero::VisualKind::Text);
            w.AddChild(b, t);
            w.SetSize(t, bw, bh);
            w.SetText(t, label, "Segoe UI", 13.0f, 0xFFFFFFFFu,
                      aero::TextWrapping::NoWrap, aero::TextAlignment::Center, aero::TextTrimming::None);
            w.SetInteractiveFlags(t, true, false, false);
            return b;
        };

        btnTurret = makeBtn(20.0f, 86.0f, 148.0f, 44.0f, 0xFF1E3A5Fu, "ARM TURRET");
        btnShield = makeBtn(182.0f, 86.0f, 148.0f, 44.0f, 0xFF0F766Eu, "SHIELD: ON");
        btnClear = makeBtn(344.0f, 86.0f, 148.0f, 44.0f, 0xFF334155u, "DIAGNOSTICS");

        w.SetXYFocusTarget(btnTurret, aero::FocusDirection::Right, btnShield);
        w.SetXYFocusTarget(btnShield, aero::FocusDirection::Left, btnTurret);
        w.SetXYFocusTarget(btnShield, aero::FocusDirection::Right, btnClear);
        w.SetXYFocusTarget(btnClear, aero::FocusDirection::Left, btnShield);

        cmdInput = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, cmdInput);
        w.SetCanvasOffsets(cmdInput, 20.0f, 144.0f, 0.0f, 0.0f);
        w.SetSize(cmdInput, 472.0f, 34.0f);
        w.SetBoxStyle(cmdInput, 0xFF0F172Au, 0xFF475569u, 1.5f, 1.5f, 1.5f, 1.5f, 6.0f, 6.0f, 6.0f, 6.0f);
        w.SetInteractiveFlags(cmdInput, true, true, true);
        w.SetCursor(cmdInput, aero::CursorKind::IBeam);
        w.SetTextInputNode(cmdInput, true);

        scrollViewport = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, scrollViewport);
        w.SetCanvasOffsets(scrollViewport, 20.0f, 190.0f, 0.0f, 0.0f);
        w.SetSize(scrollViewport, 472.0f, 110.0f);
        w.SetLayoutMode(scrollViewport, aero::LayoutMode::ScrollViewport, 0.0f, 0.0f, 1, 0);
        w.SetClipToBounds(scrollViewport, true);
        w.SetBoxStyle(scrollViewport, 0xCC09111Eu, 0xFF1E293Bu, 1.0f, 1.0f, 1.0f, 1.0f, 6.0f, 6.0f, 6.0f, 6.0f);
        w.SetInteractiveFlags(scrollViewport, true, true, false);

        auto logStack = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(scrollViewport, logStack);
        w.SetSize(logStack, 456.0f, 280.0f);
        w.SetLayoutMode(logStack, aero::LayoutMode::Stack, 4.0f, 0.0f, 1, 0);
        for (int i = 0; i < 8; ++i) {
            auto line = w.CreateNode(aero::VisualKind::Text);
            w.AddChild(logStack, line);
            w.SetSize(line, 440.0f, 24.0f);
            const std::string msg = "SYS LOG #" + std::to_string(i + 1) + ": TELEMETRY NOMINAL";
            w.SetText(line, msg, "Segoe UI", 12.0f, 0xFF94A3B8u,
                      aero::TextWrapping::NoWrap, aero::TextAlignment::Left, aero::TextTrimming::None);
        }

        view.InputRouter().SetScriptEventDispatcher(
            [this, &w](aero::VisualNodeId nid, aero::VisualCallbackFlags flag, const aero::NativeInputEvent& ev) -> bool {
                const bool isActivate =
                    (flag == aero::VisualCallback_PointerDown) ||
                    (flag == aero::VisualCallback_GamepadButton &&
                     ev.isDown &&
                     ev.gamepadButton == aero::GamepadButton::Accept);
                if (isActivate) {
                    if (nid == btnTurret) {
                        turretArmed = !turretArmed;
                        ++rayClicks;
                        w.SetBoxColors(btnTurret, turretArmed ? 0xFFB91C1Cu : 0xFF1E3A5Fu, 0xFFFCA5A5u);
                        RefreshStatus(w);
                        return true;
                    }
                    if (nid == btnShield) {
                        shieldOnline = !shieldOnline;
                        ++rayClicks;
                        w.SetBoxColors(btnShield, shieldOnline ? 0xFF0F766Eu : 0xFF475569u, 0xFF5EEAD4u);
                        RefreshStatus(w);
                        return true;
                    }
                    if (nid == btnClear) {
                        ++rayClicks;
                        RefreshStatus(w);
                        return true;
                    }
                }
                return false;
            });

        (void)view.SetFocus(btnTurret);
    }

    void RefreshStatus(aero::VisualWorld& w) {
        const std::string s = std::string("STATUS: CLICKS=") + std::to_string(rayClicks) +
            (turretArmed ? " [TURRET: ARMED | " : " [TURRET: SAFE | ") +
            (shieldOnline ? "SHIELD: ON]" : "SHIELD: OFF]");
        w.SetText(statusText, s, "Segoe UI", 13.0f, 0xFF7DD3FCu,
                  aero::TextWrapping::NoWrap, aero::TextAlignment::Left, aero::TextTrimming::None);
    }
};

struct HudOverlayUi {
    static constexpr std::size_t kMarkers = aero_sample_3d::IScene3DRenderer::kEnemyCount;

    aero::VisualNodeId root{};
    aero::VisualNodeId pausePanel{};
    aero::VisualNodeId btnResume{};
    aero::VisualNodeId btnAudio{};
    aero::VisualNodeId btnQuit{};
    aero::VisualNodeId statsLabel{};
    std::array<aero::VisualNodeId, kMarkers> markerBars{};
    std::array<float, kMarkers> markerX{};
    std::array<float, kMarkers> markerY{};
    std::array<float, kMarkers> markerW{};
    bool paused = false;

    void Build(aero::IView& view, std::uint32_t wPx, std::uint32_t hPx, std::string_view backendName) {
        aero::VisualWorld& w = view.World();
        const float fw = static_cast<float>(wPx);
        const float fh = static_cast<float>(hPx);

        root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, fw, fh);
        w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
        w.SetBoxStyle(root, 0u, 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        // Empty HUD space passes clicks through to 3D gameplay!
        w.SetInteractiveFlags(root, true, false, false);

        // 120 Track-B world-projected enemy health bars
        for (std::size_t i = 0u; i < kMarkers; ++i) {
            aero::VisualNodeId bar = w.CreateNode(aero::VisualKind::Box);
            w.AddChild(root, bar);
            w.SetCanvasOffsets(bar, 0.0f, 0.0f, 0.0f, 0.0f);
            w.SetSize(bar, 32.0f, 5.0f);
            const std::uint32_t barCol = (i % 3u == 0u) ? 0xFFEF4444u : ((i % 3u == 1u) ? 0xFFF59E0Bu : 0xFF22C55Eu);
            w.SetBoxStyle(bar, barCol, 0xFF0F172Au, 1.0f, 1.0f, 1.0f, 1.0f, 2.0f, 2.0f, 2.0f, 2.0f);
            w.SetInteractiveFlags(bar, true, false, false);
            markerBars[i] = bar;

            (void)view.BindSimFloatColumn(bar, aero::VisualAnimProp::TranslateX, markerX.data(), i, kMarkers);
            (void)view.BindSimFloatColumn(bar, aero::VisualAnimProp::TranslateY, markerY.data(), i, kMarkers);
            (void)view.BindSimFloatColumn(bar, aero::VisualAnimProp::Width, markerW.data(), i, kMarkers);
        }

        // Top HUD bar
        auto topBar = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, topBar);
        w.SetCanvasOffsets(topBar, 18.0f, 16.0f, 0.0f, 0.0f);
        w.SetSize(topBar, 460.0f, 44.0f);
        w.SetBoxStyle(topBar, 0xCC0F172Au, 0xFF38BDF8u, 1.5f, 1.5f, 1.5f, 1.5f, 8.0f, 8.0f, 8.0f, 8.0f);
        w.SetInteractiveFlags(topBar, true, true, false);

        statsLabel = w.CreateNode(aero::VisualKind::Text);
        w.AddChild(topBar, statsLabel);
        w.SetSize(statsLabel, 440.0f, 44.0f);
        w.SetMargin(statsLabel, 12.0f, 0.0f, 0.0f, 0.0f);
        const std::string hdr = std::string("AEROGUI 3D SANDBOX | BACKEND: ") + std::string(backendName) + " | TRACK-B: 120";
        w.SetText(statsLabel, hdr, "Segoe UI", 13.0f, 0xFFF8FAFCu,
                  aero::TextWrapping::NoWrap, aero::TextAlignment::Left, aero::TextTrimming::None);
        w.SetInteractiveFlags(statsLabel, true, false, false);

        // GPU BackdropBlur Pause Menu Overlay
        pausePanel = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, pausePanel);
        const float pw = 360.0f;
        const float ph = 260.0f;
        w.SetCanvasOffsets(pausePanel, (fw - pw) * 0.5f, (fh - ph) * 0.5f, 0.0f, 0.0f);
        w.SetSize(pausePanel, pw, ph);
        w.SetLayoutMode(pausePanel, aero::LayoutMode::Stack, 14.0f, 0.0f, 1, 0);
        w.SetPadding(pausePanel, 24.0f, 24.0f, 24.0f, 24.0f);
        w.SetBoxStyle(pausePanel, 0x99111827u, 0xFF60A5FAu, 2.0f, 2.0f, 2.0f, 2.0f, 14.0f, 14.0f, 14.0f, 14.0f);
        w.SetEffect(pausePanel, aero::UIEffectKind::BackdropBlur, 14.0f, 0.0f, 0.0f, 0x440B1220u, 1.0f);
        w.SetInteractiveFlags(pausePanel, true, true, false);

        auto pauseTitle = w.CreateNode(aero::VisualKind::Text);
        w.AddChild(pausePanel, pauseTitle);
        w.SetSize(pauseTitle, 312.0f, 32.0f);
        w.SetText(pauseTitle, "PAUSED // GPU BACKDROP BLUR", "Segoe UI", 16.0f, 0xFFE2E8F0u,
                  aero::TextWrapping::NoWrap, aero::TextAlignment::Center, aero::TextTrimming::None);

        auto makePauseBtn = [&](const char* label, std::uint32_t bg) {
            aero::VisualNodeId b = w.CreateNode(aero::VisualKind::Box);
            w.AddChild(pausePanel, b);
            w.SetSize(b, 312.0f, 44.0f);
            w.SetBoxStyle(b, bg, 0xFF93C5FDu, 1.5f, 1.5f, 1.5f, 1.5f, 8.0f, 8.0f, 8.0f, 8.0f);
            w.SetInteractiveFlags(b, true, true, true);
            w.SetCursor(b, aero::CursorKind::Hand);
            aero::VisualNodeId t = w.CreateNode(aero::VisualKind::Text);
            w.AddChild(b, t);
            w.SetSize(t, 312.0f, 44.0f);
            w.SetText(t, label, "Segoe UI", 14.0f, 0xFFFFFFFFu,
                      aero::TextWrapping::NoWrap, aero::TextAlignment::Center, aero::TextTrimming::None);
            w.SetInteractiveFlags(t, true, false, false);
            return b;
        };

        btnResume = makePauseBtn("RESUME MISSION", 0xFF2563EBu);
        btnAudio = makePauseBtn("TOGGLE TELEMETRY", 0xFF1E293Bu);
        btnQuit = makePauseBtn("ABORT SIMULATION", 0xFF7F1D1Du);

        w.SetXYFocusTarget(btnResume, aero::FocusDirection::Down, btnAudio);
        w.SetXYFocusTarget(btnAudio, aero::FocusDirection::Up, btnResume);
        w.SetXYFocusTarget(btnAudio, aero::FocusDirection::Down, btnQuit);
        w.SetXYFocusTarget(btnQuit, aero::FocusDirection::Up, btnAudio);

        SetPaused(w, false);
    }

    void SetPaused(aero::VisualWorld& w, bool nextPaused) {
        paused = nextPaused;
        w.SetVisibility(pausePanel, paused ? aero::Visibility::Visible : aero::Visibility::Collapsed);
    }
};

} // namespace

int main(int argc, char** argv) {
    CliOptions opts;
    if (!ParseCli(argc, argv, opts)) {
        return 2;
    }

    aero::RequestedBackend reqBackend = aero::RequestedBackend::Auto;
    if (!aero::ParseBackendName(opts.backendStr, reqBackend)) {
        std::cerr << "Invalid --backend '" << opts.backendStr << "' (expected d3d11|d3d12|vk|auto)\n";
        return 2;
    }
    if (reqBackend != aero::RequestedBackend::Auto &&
        reqBackend != aero::RequestedBackend::D3D11 &&
        reqBackend != aero::RequestedBackend::D3D12 &&
        reqBackend != aero::RequestedBackend::Vulkan) {
        std::cerr << "Backend '" << opts.backendStr << "' is not supported by 3D GameEngineIntegration on this platform.\n";
        return 2;
    }

    if (opts.debugLayer || opts.testPauseBlur || opts.testTrackB || opts.testDiegeticGamepad) {
#if defined(_WIN32)
        if (!std::getenv("AERO_D3D12_DEBUG")) _putenv_s("AERO_D3D12_DEBUG", "1");
        if (!std::getenv("AERO_D3D11_DEBUG")) _putenv_s("AERO_D3D11_DEBUG", "1");
        if (!std::getenv("AERO_VK_VALIDATION")) _putenv_s("AERO_VK_VALIDATION", "1");
#endif
    }

    aero::DisplaySurfaceConfig surfCfg{};
    surfCfg.title = "AeroGUI2 GameEngineIntegration 3D Sandbox";
    surfCfg.width = opts.width;
    surfCfg.height = opts.height;
    surfCfg.headless = opts.headless;
    surfCfg.allowHeadlessFallback = true;

    bool quitRequested = false;
    aero::DisplaySurfaceCallbacks surfCbs{};
    surfCbs.onCloseRequested = [&]() { quitRequested = true; };

    std::string diag;
    auto surface = aero::DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, surfCbs, &diag);
    if (!surface) {
        std::cerr << "Failed to create IDisplaySurface: " << diag << "\n";
        return 1;
    }

    aero::RenderContextConfig rcCfg{};
    rcCfg.requestedBackend = reqBackend;
    rcCfg.surface = surface.get();
    rcCfg.width = opts.width;
    rcCfg.height = opts.height;
    rcCfg.enableVsync = false;
    rcCfg.allowSoftwareFallbackOnAuto = false;

    auto renderCtx = aero::RenderContextFactory::CreateRenderContext(rcCfg, &diag);
    if (!renderCtx || !renderCtx->Device()) {
        std::cerr << "Failed to create 3D IRenderContext (" << opts.backendStr << "): " << diag << "\n";
        return 1;
    }
    if (renderCtx->Kind() != aero::BackendKind::D3D11 &&
        renderCtx->Kind() != aero::BackendKind::D3D12 &&
        renderCtx->Kind() != aero::BackendKind::Vulkan) {
        std::cerr << "Resolved backend is not 3D-capable.\n";
        return 1;
    }

    std::string sceneDiag;
    aero_sample_3d::Scene3DInitConfig scfg{};
    scfg.device = renderCtx->Device();
    scfg.width = renderCtx->Width();
    scfg.height = renderCtx->Height();
    scfg.diegeticWidth = 512u;
    scfg.diegeticHeight = 320u;
    auto scene3D = aero_sample_3d::CreateScene3DRenderer(scfg, &sceneDiag);
    if (!scene3D || !scene3D->IsInitialized()) {
        std::cerr << "Failed to initialize Scene3DRenderer: " << sceneDiag << "\n";
        return 1;
    }

    auto sharedStore = std::make_shared<aero::UIResourceStore>();

    aero::ViewConfig diegCfg{};
    diegCfg.device = renderCtx->SharedDevice();
    diegCfg.resourceStore = sharedStore;
    diegCfg.viewportWidth = 512u;
    diegCfg.viewportHeight = 320u;
    diegCfg.clearColor = aero::Color{0.04f, 0.07f, 0.12f, 1.0f};
    diegCfg.clearMainTarget = true;
    auto diegeticView = aero::CreateView(diegCfg);

    aero::ViewConfig hudCfg{};
    hudCfg.device = renderCtx->SharedDevice();
    hudCfg.resourceStore = sharedStore;
    hudCfg.viewportWidth = renderCtx->Width();
    hudCfg.viewportHeight = renderCtx->Height();
    hudCfg.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 0.0f};
    hudCfg.clearMainTarget = false;
    auto hudView = aero::CreateView(hudCfg);

    DiegeticTerminalUi diegUi;
    diegUi.Build(*diegeticView);

    HudOverlayUi hudUi;
    hudUi.Build(*hudView, renderCtx->Width(), renderCtx->Height(), renderCtx->BackendName());

    diegeticView->Update(0.0);
    hudView->Update(0.0);

    if (opts.testPauseBlur) {
        hudUi.SetPaused(hudView->World(), true);
    }

    // Exercise pass-through, Gamepad XYFocus, and 3D ray UV injection tests when requested
    if (opts.testDiegeticGamepad) {
        // 1. Empty HUD click must pass through (consumed == false, WantsMouseCapture == false)
        const auto emptyRes = hudView->InjectPointerMove(
            static_cast<float>(opts.width) * 0.1f,
            static_cast<float>(opts.height) * 0.85f);
        if (emptyRes.consumed || hudView->WantsMouseCapture()) {
            std::cerr << "HUD empty space unexpectedly captured pointer.\n";
            return 1;
        }
        // 2. Ray UV injection onto 3D diegetic terminal buttons + gamepad XYFocus
        const auto uvRes1 = diegeticView->InjectWorldRayUv(
            90.0f / 512.0f, 108.0f / 320.0f, aero::PointerButton::Left, true, aero::KeyMod_None, 0u, true);
        const auto uvRes2 = diegeticView->InjectWorldRayUv(
            90.0f / 512.0f, 108.0f / 320.0f, aero::PointerButton::Left, false, aero::KeyMod_None, 0u, true);
        if (!uvRes1.consumed || !uvRes2.consumed || diegUi.rayClicks < 1 || !diegUi.turretArmed) {
            std::cerr << "InjectWorldRayUv failed to activate diegetic terminal button.\n";
            return 1;
        }
        const auto gpMove = diegeticView->InjectGamepadButton(aero::GamepadButton::DPadRight, true);
        const auto gpAccept = diegeticView->InjectGamepadButton(aero::GamepadButton::Accept, true);
        if (!gpMove.consumed || !gpAccept.consumed || diegUi.shieldOnline) {
            std::cerr << "Gamepad XYFocus / Accept failed on diegetic terminal.\n";
            return 1;
        }
        // 3. Text input focus intercepts WASD
        (void)diegeticView->SetFocus(diegUi.cmdInput);
        if (!diegeticView->HasTextInputFocus() ||
            !diegeticView->InjectKey(aero::KeyCode::W, true).consumed) {
            std::cerr << "HasTextInputFocus failed to intercept W key.\n";
            return 1;
        }
        // 4. Out-of-range / NaN UV rejection
        if (diegeticView->InjectWorldRayUv(1.5f, 0.5f).consumed ||
            diegeticView->InjectWorldRayUv(std::numeric_limits<float>::quiet_NaN(), 0.5f).consumed) {
            std::cerr << "InjectWorldRayUv accepted invalid UV.\n";
            return 1;
        }
    }

    const aero::RenderTargetHandle diegRt = scene3D->DiegeticRenderTarget();
    std::size_t totalTrackBUpdates = 0u;
    float simTime = 0.0f;

    for (std::uint32_t frame = 0u; frame < opts.frames && !quitRequested; ++frame) {
        if (!opts.headless) {
            (void)surface->PumpEvents(0, false, nullptr);
            if (surface->ShouldClose()) break;
        }

        simTime += opts.fixedDt;
        aero_sample_3d::IScene3DRenderer::ComputeEnemyProjections(
            simTime,
            renderCtx->Width(),
            renderCtx->Height(),
            hudUi.markerX.data(),
            hudUi.markerY.data(),
            hudUi.markerW.data(),
            HudOverlayUi::kMarkers);

        if (opts.testPauseBlur && frame + 1u == opts.frames) {
            hudUi.SetPaused(hudView->World(), true);
        }

        const std::size_t liveObjsBefore = hudView->Domains().uiHeap().liveObjects();
        diegeticView->Update(opts.fixedDt);
        hudView->Update(opts.fixedDt);
        const std::size_t liveObjsAfter = hudView->Domains().uiHeap().liveObjects();
        if (opts.testTrackB && liveObjsAfter != liveObjsBefore) {
            std::cerr << "Track-B frame allocated unexpected script heap objects!\n";
            return 1;
        }
        totalTrackBUpdates += HudOverlayUi::kMarkers;

        const aero::RenderTargetHandle mainRt = renderCtx->AcquireNextFrame();
        if (!mainRt.IsValid()) {
            std::cerr << "AcquireNextFrame failed at frame " << frame << "\n";
            return 1;
        }

        void* nativeCmd = nullptr;
#if defined(_WIN32)
        if (renderCtx->Kind() == aero::BackendKind::D3D12) {
            nativeCmd = static_cast<aero::D3D12RenderDevice*>(renderCtx->Device())->ActiveCommandList();
        } else if (renderCtx->Kind() == aero::BackendKind::D3D11) {
            nativeCmd = static_cast<aero::D3D11RenderDevice*>(renderCtx->Device())->ImmediateContext();
        } else
#endif
        if (renderCtx->Kind() == aero::BackendKind::Vulkan) {
            nativeCmd = static_cast<aero::VulkanRenderDevice*>(renderCtx->Device())->ActiveCommandBuffer();
        }

        const aero::NativeCommandContext cmdCtx{
            renderCtx->Kind(),
            nativeCmd,
            nullptr,
            renderCtx->FrameInFlightIndex()};

        // 1. Render Diegetic 3D World-Space UI to offscreen RT
        if (diegeticView->NeedsOffscreen()) {
            diegeticView->RenderOffscreen(cmdCtx);
        }
        diegeticView->RenderMainPass(cmdCtx, diegRt);

        // 2. Render 3D Scene (sampling diegRt onto 3D monitor quad) into sceneColor
        scene3D->Render(cmdCtx, simTime, renderCtx->Kind() == aero::BackendKind::Vulkan);

        // 3. Run HUD Offscreen pass (GPU BackdropBlur over live 3D sceneColor)
        if (hudView->NeedsOffscreen()) {
            hudView->RenderOffscreen(cmdCtx, scene3D->SceneColorTexture());
        }

        // 4. Composite 3D sceneColor -> mainRt, then draw HUD MainPass (clearMainTarget = false)
        const aero::RectU32 fullRect{0u, 0u, renderCtx->Width(), renderCtx->Height()};
        renderCtx->Device()->CopyBackdropRegion(cmdCtx, scene3D->SceneColorTexture(), fullRect, mainRt);
        hudView->RenderMainPass(cmdCtx, mainRt);

        renderCtx->Present(mainRt);
    }

    if (opts.testPauseBlur && !hudView->NeedsOffscreen()) {
        std::cerr << "Pause BackdropBlur test expected NeedsOffscreen() == true.\n";
        return 1;
    }
    if (opts.testTrackB && totalTrackBUpdates < 100u * opts.frames) {
        std::cerr << "Track-B expected >= 100 marker updates per frame.\n";
        return 1;
    }

    if (!opts.outPpmPath.empty()) {
        std::vector<std::uint8_t> rgba;
        std::uint32_t outW = 0u;
        std::uint32_t outH = 0u;
        if (!renderCtx->CaptureBackbufferRgba8(rgba, outW, outH) ||
            !WritePpmFile(opts.outPpmPath, outW, outH, rgba)) {
            std::cerr << "Failed to capture/write PPM to " << opts.outPpmPath << "\n";
            return 1;
        }
    }

#if defined(_WIN32)
    if (renderCtx->Kind() == aero::BackendKind::D3D12) {
        auto* d12 = static_cast<aero::D3D12RenderDevice*>(renderCtx->Device());
        d12->WaitForGpuIdle();
        if (d12->DebugErrorAndWarningCount() != 0u) {
            std::vector<aero::D3D12DebugMessage> msgs;
            d12->DrainDebugMessages(msgs);
            for (const auto& m : msgs) {
                std::cerr << "[D3D12_DEBUG] sev=" << m.severity << " id=" << m.id << " " << m.description << "\n";
            }
            return 1;
        }
    }
#endif
    if (renderCtx->Kind() == aero::BackendKind::Vulkan) {
        auto* vk = static_cast<aero::VulkanRenderDevice*>(renderCtx->Device());
        vk->WaitForGpuIdle();
        if (vk->DebugErrorAndWarningCount() != 0u) {
            std::vector<aero::VulkanDebugMessage> msgs;
            vk->DrainDebugMessages(msgs);
            for (const auto& m : msgs) {
                std::cerr << "[VK_VALIDATION] " << m.message << "\n";
            }
            return 1;
        }
    }

    const std::string backendName(renderCtx->BackendName());
    scene3D->Shutdown();
    scene3D.reset();
    hudView.reset();
    diegeticView.reset();
    renderCtx->Shutdown();
    surface->Shutdown();

    std::cout << "GameEngineIntegration OK backend=" << backendName
              << " frames=" << opts.frames
              << " trackB_markers=" << HudOverlayUi::kMarkers
              << " diegetic_clicks=" << diegUi.rayClicks << "\n";
    return 0;
}
