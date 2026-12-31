#include "aero/host/NativeWindowHost.hpp"
#include "aero/host/DisplaySurfaceFactory.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/host/Win32AudioEngine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualInputRouter.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#endif

namespace aero {

bool NativeWindowHost::DecodeSoundFileToPcm16(
    std::string_view filePath,
    std::uint32_t& outSampleRate,
    std::uint16_t& outChannels,
    std::vector<std::int16_t>& outSamples) {
    return Win32AudioEngine::DecodeSoundFileToPcm16(
        filePath, outSampleRate, outChannels, outSamples);
}

void NativeWindowHost::PlaySoundFile(std::string_view filePath, float volume) noexcept {
    if (filePath.empty() || IsHeadless()) {
        return;
    }
    if (displaySurface_) {
        displaySurface_->PlaySoundFile(filePath, volume);
    }
}

NativeWindowHost::NativeWindowHost() noexcept {
    desktopIme_.SetNativeSpotSyncCallback(&NativeWindowHost::OnDesktopImeSpotSyncTrampoline, this);
}

NativeWindowHost::~NativeWindowHost() {
    if (inputRouter_ && inputRouter_->PlatformHooks() == &ownedPlatformHooks_) {
        inputRouter_->SetPlatformHooks(nullptr);
    }
    Shutdown();
}

void NativeWindowHost::OnHostWakeTrampoline(void* userData) noexcept {
    if (auto* self = static_cast<NativeWindowHost*>(userData)) {
        self->WakeEventLoop();
    }
}

void NativeWindowHost::OnDesktopImeSpotSyncTrampoline(
    Rect caretRect,
    bool active,
    void* userData) noexcept {
    if (auto* self = static_cast<NativeWindowHost*>(userData)) {
        self->SyncNativeImeSpot(caretRect, active);
    }
}

KeyCode NativeWindowHost::TranslateWin32VirtualKey(std::uint32_t vk) noexcept {
    if (vk >= 0x41u && vk <= 0x5Au) {
        return static_cast<KeyCode>(
            static_cast<std::uint16_t>(KeyCode::A) + static_cast<std::uint16_t>(vk - 0x41u));
    }
    if (vk >= 0x30u && vk <= 0x39u) {
        return static_cast<KeyCode>(
            static_cast<std::uint16_t>(KeyCode::D0) + static_cast<std::uint16_t>(vk - 0x30u));
    }
    if (vk >= 0x70u && vk <= 0x7Bu) {
        return static_cast<KeyCode>(
            static_cast<std::uint16_t>(KeyCode::F1) + static_cast<std::uint16_t>(vk - 0x70u));
    }
    switch (vk) {
        case 0x09u: return KeyCode::Tab;
        case 0x0Du: return KeyCode::Enter;
        case 0x20u: return KeyCode::Space;
        case 0x1Bu: return KeyCode::Escape;
        case 0x08u: return KeyCode::Backspace;
        case 0x2Eu: return KeyCode::Delete;
        case 0x25u: return KeyCode::Left;
        case 0x27u: return KeyCode::Right;
        case 0x26u: return KeyCode::Up;
        case 0x28u: return KeyCode::Down;
        case 0x24u: return KeyCode::Home;
        case 0x23u: return KeyCode::End;
        case 0x21u: return KeyCode::PageUp;
        case 0x22u: return KeyCode::PageDown;
        default:    return KeyCode::None;
    }
}

std::string NativeWindowHost::GetClipboardText() const {
    if (displaySurface_ && !IsHeadless()) {
        const std::string s = displaySurface_->GetClipboardText();
        if (!s.empty()) {
            return s;
        }
    }
    std::lock_guard<std::mutex> lock(clipboardMutex_);
    return clipboardFallbackBuffer_;
}

void NativeWindowHost::SetClipboardText(std::string_view text) {
    {
        std::lock_guard<std::mutex> lock(clipboardMutex_);
        clipboardFallbackBuffer_.assign(text);
    }
    if (displaySurface_) {
        displaySurface_->SetClipboardText(text);
    }
}

void NativeWindowHost::InstallPlatformHooks(UIHostPlatformHooks& hooks) noexcept {
    if (!hooks.syncImeRect) {
        hooks.syncImeRect = [this](Rect caretRect, bool active) {
            SyncNativeImeSpot(caretRect, active);
        };
    }
    if (!hooks.getClipboardText) {
        hooks.getClipboardText = [this]() -> std::string {
            return GetClipboardText();
        };
    }
    if (!hooks.setClipboardText) {
        hooks.setClipboardText = [this](std::string_view text) {
            SetClipboardText(text);
        };
    }
    if (!hooks.requestWake) {
        hooks.requestWake = [this]() {
            WakeEventLoop();
        };
    }
    if (!hooks.closeWindow) {
        hooks.closeWindow = [this]() {
            RequestClose();
        };
    }
    if (!hooks.playSound) {
        hooks.playSound = [this](std::string_view filePath, float volume) {
            PlaySoundFile(filePath, volume);
        };
    }
}

void NativeWindowHost::WireInputRouterHooks() noexcept {
    if (!inputRouter_) {
        return;
    }
    if (UIHostPlatformHooks* existingHooks = inputRouter_->PlatformHooks()) {
        InstallPlatformHooks(*existingHooks);
    } else {
        InstallPlatformHooks(ownedPlatformHooks_);
        inputRouter_->SetPlatformHooks(&ownedPlatformHooks_);
    }
}

void NativeWindowHost::BindDesktopHost(
    DesktopEventHost* desktopHost,
    PagedRenderTree* renderTree,
    ZeroCopyGpuStream* gpuStream,
    VisualInputRouter* inputRouter) noexcept {
    if (desktopHost_) {
        desktopHost_->SetWakeCallback(nullptr, nullptr);
    }
    if (inputRouter_ && inputRouter_ != inputRouter && inputRouter_->PlatformHooks() == &ownedPlatformHooks_) {
        inputRouter_->SetPlatformHooks(nullptr);
    }
    desktopHost_ = desktopHost;
    webHost_ = nullptr;
    renderTree_ = renderTree ? renderTree : (desktopHost ? desktopHost->GetRenderTree() : nullptr);
    inputRouter_ = inputRouter ? inputRouter : (desktopHost ? desktopHost->InputRouter() : nullptr);

    if (gpuStream) {
        activeGpuStream_ = gpuStream;
    } else if (!activeGpuStream_) {
        ownedGpuStream_ = std::make_unique<ZeroCopyGpuStream>(ShaderBackend::DesktopGL33, 256u);
        activeGpuStream_ = ownedGpuStream_.get();
    }

    if (desktopHost_) {
        if (renderTree_ && !desktopHost_->GetRenderTree()) {
            desktopHost_->SetRenderTree(renderTree_);
        }
        if (inputRouter_ && !desktopHost_->InputRouter()) {
            desktopHost_->SetInputRouter(inputRouter_);
        }
        desktopHost_->SetDpiScale(dpiScale_);
        desktopHost_->SetWakeCallback(&NativeWindowHost::OnHostWakeTrampoline, this);
    }
    if (inputRouter_ && !inputRouter_->ImeHost()) {
        inputRouter_->SetImeHost(&desktopIme_);
    }
    WireInputRouterHooks();
}

void NativeWindowHost::BindWebCanvasHost(
    WebCanvasHost* webHost,
    PagedRenderTree* renderTree,
    ZeroCopyGpuStream* gpuStream,
    VisualInputRouter* inputRouter) noexcept {
    if (webHost_) {
        webHost_->SetWakeCallback(nullptr, nullptr);
    }
    if (inputRouter_ && inputRouter_ != inputRouter && inputRouter_->PlatformHooks() == &ownedPlatformHooks_) {
        inputRouter_->SetPlatformHooks(nullptr);
    }
    webHost_ = webHost;
    desktopHost_ = nullptr;
    renderTree_ = renderTree ? renderTree : (webHost ? webHost->GetRenderTree() : nullptr);
    inputRouter_ = inputRouter ? inputRouter : (webHost ? webHost->InputRouter() : nullptr);

    if (gpuStream) {
        activeGpuStream_ = gpuStream;
    } else if (!activeGpuStream_) {
        ownedGpuStream_ = std::make_unique<ZeroCopyGpuStream>(ShaderBackend::WebGL2, 256u);
        activeGpuStream_ = ownedGpuStream_.get();
    }

    if (webHost_) {
        if (renderTree_ && !webHost_->GetRenderTree()) {
            webHost_->SetRenderTree(renderTree_);
        }
        if (inputRouter_ && !webHost_->InputRouter()) {
            webHost_->SetInputRouter(inputRouter_);
        }
        webHost_->SetDpiScale(dpiScale_);
        webHost_->SetWakeCallback(&NativeWindowHost::OnHostWakeTrampoline, this);
        if (inputRouter_ && !inputRouter_->ImeHost()) {
            inputRouter_->SetImeHost(&webHost_->ImeAdapter());
        }
    }
    WireInputRouterHooks();
}

void NativeWindowHost::SetCustomGpuBackend(std::unique_ptr<IGpuDeviceBackend> customBackend) noexcept {
    gpuBackend_ = std::move(customBackend);
}

ITextInputMethodHost* NativeWindowHost::ActiveImeHost() noexcept {
    if (inputRouter_ && inputRouter_->ImeHost()) {
        return inputRouter_->ImeHost();
    }
    if (webHost_) {
        return &webHost_->ImeAdapter();
    }
    return &desktopIme_;
}

std::string_view NativeWindowHost::ModeName() const noexcept {
    switch (mode_) {
        case NativeWindowMode::LinuxX11OpenGL:   return "LinuxX11OpenGL";
        case NativeWindowMode::LinuxX11Software: return "LinuxX11Software";
        case NativeWindowMode::Win32WglOpenGL:   return "Win32WglOpenGL";
        case NativeWindowMode::Win32GdiSoftware: return "Win32GdiSoftware";
        case NativeWindowMode::Win32D3D11:       return "Win32D3D11";
        case NativeWindowMode::Win32D3D12:       return "Win32D3D12";
        case NativeWindowMode::Win32Vulkan:      return "Win32Vulkan";
        case NativeWindowMode::LinuxX11Vulkan:   return "LinuxX11Vulkan";
        case NativeWindowMode::CocoaMetal:       return "CocoaMetal";
        case NativeWindowMode::EmscriptenWebGL2: return "EmscriptenWebGL2";
        case NativeWindowMode::HeadlessSoftware: return "HeadlessSoftware";
        case NativeWindowMode::HeadlessOpenGL:   return "HeadlessOpenGL";
        case NativeWindowMode::HeadlessGpu:      return "HeadlessGpu";
        case NativeWindowMode::Uninitialized:
        default:                                 return "Uninitialized";
    }
}

std::string_view NativeWindowHost::ActiveBackendName() const noexcept {
    if (renderContext_) {
        return renderContext_->BackendName();
    }
    if (gpuBackend_) {
        return (gpuBackend_->Kind() == GpuBackendKind::Software) ? "sw" : "gl";
    }
    return "uninitialized";
}

bool NativeWindowHost::Initialize(const NativeWindowConfig& config) {
    ShutdownPlatformWindow();

    config_ = config;
    dpiScale_ = 1.0f;
    if (config.dpiScale > 0.0f && std::isfinite(config.dpiScale)) {
        dpiScale_ = std::clamp(config.dpiScale, 0.25f, 8.0f);
    }
    if (config.enableHighDpi) {
        logicalWidth_ = std::max<std::uint32_t>(1u, config.width);
        logicalHeight_ = std::max<std::uint32_t>(1u, config.height);
        width_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalWidth_ * dpiScale_)));
        height_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalHeight_ * dpiScale_)));
    } else {
        width_ = std::max<std::uint32_t>(1u, config.width);
        height_ = std::max<std::uint32_t>(1u, config.height);
        const float inv = 1.0f / std::max(0.25f, dpiScale_);
        logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ * inv)));
        logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * inv)));
    }
    clearColor_ = config.clearColor;
    closeRequested_.store(false, std::memory_order_release);
    wakeSignaled_.store(false, std::memory_order_release);
    needsInitialRender_ = true;
    hasLastFrameTimestamp_ = false;

    if (!activeGpuStream_) {
#if defined(__EMSCRIPTEN__)
        ownedGpuStream_ = std::make_unique<ZeroCopyGpuStream>(
            ShaderBackend::WebGL2,
            std::max<std::size_t>(16u, config.maxPagesInRing));
#else
        ownedGpuStream_ = std::make_unique<ZeroCopyGpuStream>(
            ShaderBackend::DesktopGL33,
            std::max<std::size_t>(16u, config.maxPagesInRing));
#endif
        activeGpuStream_ = ownedGpuStream_.get();
    }

    if (desktopHost_) {
        desktopHost_->SetDpiScale(dpiScale_);
        desktopHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
    }
    if (webHost_) {
        webHost_->SetDpiScale(dpiScale_);
        webHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
    }
    if (inputRouter_ && !inputRouter_->ImeHost()) {
        inputRouter_->SetImeHost(webHost_ ? static_cast<ITextInputMethodHost*>(&webHost_->ImeAdapter()) : &desktopIme_);
    }
    WireInputRouterHooks();
    (void)EffectiveResourceStore();

    if (!InitializePlatformWindowAndBackend(config)) {
        Shutdown();
        return false;
    }
    return true;
}

void NativeWindowHost::Shutdown() noexcept {
    if (desktopHost_) {
        desktopHost_->SetWakeCallback(nullptr, nullptr);
    }
    if (webHost_) {
        webHost_->SetWakeCallback(nullptr, nullptr);
    }
    ShutdownPlatformWindow();
}

void NativeWindowHost::ShutdownPlatformWindow() noexcept {
    if (renderContext_ && renderContext_->Device()) {
        IRenderDevice* dev = renderContext_->Device();
        if (fallbackUiAtlasTex_.IsValid()) {
            dev->DestroyTexture(fallbackUiAtlasTex_);
            fallbackUiAtlasTex_ = TextureHandle::Invalid();
        }
        if (fallbackWhiteTex_.IsValid()) {
            dev->DestroyTexture(fallbackWhiteTex_);
            fallbackWhiteTex_ = TextureHandle::Invalid();
        }
        for (auto& kv : fallbackImageSlots_) {
            if (kv.second.IsValid()) dev->DestroyTexture(kv.second);
        }
        fallbackImageSlots_.clear();
    }
    fallbackUiAtlasTex_ = TextureHandle::Invalid();
    fallbackWhiteTex_ = TextureHandle::Invalid();
    fallbackImageSlots_.clear();

    if (gpuBackend_) {
        gpuBackend_->Shutdown();
        gpuBackend_.reset();
    }
    if (renderContext_) {
        renderContext_->Shutdown();
        renderContext_.reset();
    }
    if (displaySurface_) {
        displaySurface_->Shutdown();
        displaySurface_.reset();
    }
#if defined(__EMSCRIPTEN__)
    rafScheduled_ = false;
    lastRafTimeMs_ = -1.0f;
#endif
    hasLastFrameTimestamp_ = false;
    mode_ = NativeWindowMode::Uninitialized;
}

bool NativeWindowHost::InitializePlatformWindowAndBackend(const NativeWindowConfig& config) {
    if (gpuBackend_) {
        GpuBackendConfig gpuCfg{};
        gpuCfg.maxPagesInRing = std::max<std::size_t>(16u, config.maxPagesInRing);
        gpuCfg.defaultAtlasSize = config.defaultAtlasSize;
        gpuCfg.initialViewportWidth = width_;
        gpuCfg.initialViewportHeight = height_;
        gpuCfg.preferHardwareGpu = config.preferHardwareGpu;
        if (!gpuBackend_->IsInitialized() && !gpuBackend_->Initialize(gpuCfg)) {
            diagnostics_ = "Custom GPU backend failed to initialize: " + std::string(gpuBackend_->LastDiagnostics());
            return false;
        }
        mode_ = (gpuBackend_->Kind() == GpuBackendKind::Software)
            ? NativeWindowMode::HeadlessSoftware
            : NativeWindowMode::HeadlessOpenGL;
        diagnostics_ = "Initialized with custom injected IGpuDeviceBackend.";
        return true;
    }

    DisplaySurfaceConfig surfCfg{};
    surfCfg.title = config.title;
    surfCfg.canvasSelector = config.canvasSelector;
    surfCfg.width = config.width;
    surfCfg.height = config.height;
    surfCfg.headless = config.forceHeadless;
    surfCfg.allowHeadlessFallback = config.allowHeadlessFallback;
    surfCfg.enableHighDpi = config.enableHighDpi;
    surfCfg.dpiScale = config.dpiScale;

    DisplaySurfaceCallbacks cbs{};
    cbs.onMouseMove = [this](float x, float y, std::uint8_t mods) { OnPlatformMouseMove(x, y, mods); };
    cbs.onMouseButton = [this](float x, float y, PointerButton btn, bool down, std::uint8_t mods) {
        OnPlatformMouseButton(x, y, btn, down, mods);
    };
    cbs.onMouseWheel = [this](float x, float y, float dx, float dy, std::uint8_t mods) {
        OnPlatformMouseWheel(x, y, dx, dy, mods);
    };
    cbs.onKey = [this](KeyCode kc, bool down, std::uint8_t mods) { OnPlatformKey(kc, down, mods); };
    cbs.onTextInput = [this](std::string_view utf8) { OnPlatformTextInput(utf8); };
    cbs.onCaptureLost = [this]() {
        if (inputRouter_) inputRouter_->CancelPointerInteraction();
        NotifyHostInputArrived();
    };
    cbs.onResize = [this](std::uint32_t nw, std::uint32_t nh) { OnPlatformResize(nw, nh); };
    cbs.onDpiChanged = [this](float d) { UpdateDpiScale(d); };
    cbs.onCloseRequested = [this]() { RequestClose(); };
    cbs.onPaintRequested = [this]() {
        needsInitialRender_ = true;
        if (desktopHost_) desktopHost_->NotifyDirtyLayout();
    };
    cbs.onModalLiveFrame = [this](float dt) { DispatchModalLiveFrame(dt); };
    cbs.queryImeHost = [this]() -> ITextInputMethodHost* { return ActiveImeHost(); };
    cbs.canSleepIdle = [this]() -> bool { return CanHostSleepIdle(); };

    displaySurface_ = DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, cbs, &diagnostics_);
    if (!displaySurface_) {
        return false;
    }

    width_ = displaySurface_->Width();
    height_ = displaySurface_->Height();
    logicalWidth_ = displaySurface_->LogicalWidth();
    logicalHeight_ = displaySurface_->LogicalHeight();
    dpiScale_ = displaySurface_->DpiScale();
    if (desktopHost_) {
        desktopHost_->SetDpiScale(dpiScale_);
        desktopHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
    }
    if (webHost_) {
        webHost_->SetDpiScale(dpiScale_);
        webHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
    }
    if (renderTree_) {
        renderTree_->SetRootDpiScale(dpiScale_);
    }

    RenderContextConfig ctxCfg{};
    ctxCfg.requestedBackend = config.requestedBackend;
    ctxCfg.surface = displaySurface_.get();
    ctxCfg.width = width_;
    ctxCfg.height = height_;
    ctxCfg.clearColor = clearColor_;
    ctxCfg.preferSoftwareOnAuto = !config.preferHardwareGpu ||
        (config.forceHeadless && config.requestedBackend == RequestedBackend::Auto);
    ctxCfg.allowSoftwareFallbackOnAuto = config.allowHeadlessFallback;
    ctxCfg.externalNativeDevice = config.externalNativeDevice;
    ctxCfg.externalNativeContext = config.externalNativeContext;

    std::string ctxDiag;
    renderContext_ = RenderContextFactory::CreateRenderContext(ctxCfg, &ctxDiag);
    if (!renderContext_) {
        diagnostics_ = ctxDiag.empty() ? "RenderContext initialization failed." : ctxDiag;
        displaySurface_->Shutdown();
        displaySurface_.reset();
        return false;
    }

    const DisplaySurfaceKind sKind = displaySurface_->Kind();
    const BackendKind rKind = renderContext_->Kind();
    if (sKind == DisplaySurfaceKind::Win32) {
        if (rKind == BackendKind::Software) {
            mode_ = NativeWindowMode::Win32GdiSoftware;
        } else if (rKind == BackendKind::D3D11) {
            mode_ = NativeWindowMode::Win32D3D11;
        } else if (rKind == BackendKind::D3D12) {
            mode_ = NativeWindowMode::Win32D3D12;
        } else if (rKind == BackendKind::Vulkan) {
            mode_ = NativeWindowMode::Win32Vulkan;
        } else {
            mode_ = NativeWindowMode::Win32WglOpenGL;
        }
        if (mode_ == NativeWindowMode::Win32GdiSoftware) {
            if (renderTree_) renderTree_->SetRootDpiScale(1.0f);
            renderContext_->Resize(logicalWidth_, logicalHeight_);
        }
    } else if (sKind == DisplaySurfaceKind::Cocoa) {
        mode_ = (rKind == BackendKind::Metal) ? NativeWindowMode::CocoaMetal : NativeWindowMode::HeadlessGpu;
    } else if (sKind == DisplaySurfaceKind::PosixX11) {
        if (rKind == BackendKind::Software) {
            mode_ = NativeWindowMode::LinuxX11Software;
        } else if (rKind == BackendKind::Vulkan) {
            mode_ = NativeWindowMode::LinuxX11Vulkan;
        } else {
            mode_ = NativeWindowMode::LinuxX11OpenGL;
        }
    } else if (sKind == DisplaySurfaceKind::Emscripten) {
        mode_ = NativeWindowMode::EmscriptenWebGL2;
    } else {
        if (rKind == BackendKind::Software) {
            mode_ = NativeWindowMode::HeadlessSoftware;
        } else if (rKind == BackendKind::OpenGL) {
            mode_ = NativeWindowMode::HeadlessOpenGL;
        } else {
            mode_ = NativeWindowMode::HeadlessGpu;
        }
    }
    diagnostics_ = ctxDiag;
    return true;
}

void NativeWindowHost::RequestClose() noexcept {
    closeRequested_.store(true, std::memory_order_release);
    if (displaySurface_) {
        displaySurface_->RequestClose();
    }
    WakeEventLoop();
}

void NativeWindowHost::WakeEventLoop() noexcept {
    const bool alreadySignaled = wakeSignaled_.exchange(true, std::memory_order_acq_rel);
    if (!alreadySignaled && displaySurface_) {
        displaySurface_->Wake();
    }
#if defined(__EMSCRIPTEN__)
    ScheduleEmscriptenRafIfNeeded();
#endif
}

void NativeWindowHost::DrainWakeSignal() noexcept {
    if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
        telemetry_.pipeOrEventWakeCount += 1u;
    }
}

bool NativeWindowHost::WaitForEventsOrWake(std::int32_t timeoutMs) noexcept {
    if (timeoutMs == 0 || ShouldClose() || !displaySurface_) {
        return false;
    }
    bool slept = false;
    (void)displaySurface_->PumpEvents(timeoutMs, true, &slept);
    if (slept) telemetry_.idleSleepEntries += 1u;
    return true;
}

std::shared_ptr<UIResourceStore> NativeWindowHost::EffectiveResourceStore() const noexcept {
    std::shared_ptr<UIResourceStore> resolved = resourceStore_;
    if (!resolved && desktopHost_) resolved = desktopHost_->GetResourceStore();
    if (!resolved && webHost_) resolved = webHost_->GetResourceStore();
    if (renderTree_ && resolved && renderTree_->ResourceStore() != resolved.get()) {
        renderTree_->SetResourceStore(resolved.get());
    }
    return resolved;
}

bool NativeWindowHost::CanHostSleepIdle() const noexcept {
    if (needsInitialRender_) return false;
    if (inputRouter_ && inputRouter_->HasPendingEvents()) return false;
    if (desktopHost_) return desktopHost_->CanSleepIdle();
    if (webHost_) return webHost_->CanSleepIdle();
    return true;
}

void NativeWindowHost::NotifyHostInputArrived() noexcept {
    if (desktopHost_) {
        desktopHost_->NotifyDirtyObjects();
        desktopHost_->NotifyDirtyLayout();
    } else if (webHost_) {
        webHost_->RequestWakeFrame();
    } else {
        WakeEventLoop();
    }
}

void NativeWindowHost::OnPlatformMouseMove(float x, float y, std::uint8_t modifiers) noexcept {
    const float invDpi = 1.0f / std::max(0.25f, dpiScale_);
    lastPointerPos_ = Point{x * invDpi, y * invDpi};
    activeModifiers_ = modifiers;
    telemetry_.osEventsTranslated += 1u;
    if (inputRouter_) (void)inputRouter_->QueuePointerMove(lastPointerPos_, modifiers);
    if (desktopHost_) {
        desktopHost_->NotifyInputEvent();
    } else {
        NotifyHostInputArrived();
    }
}

void NativeWindowHost::OnPlatformMouseButton(
    float x,
    float y,
    PointerButton button,
    bool isDown,
    std::uint8_t modifiers) noexcept {
    const float invDpi = 1.0f / std::max(0.25f, dpiScale_);
    lastPointerPos_ = Point{x * invDpi, y * invDpi};
    activeModifiers_ = modifiers;
    telemetry_.osEventsTranslated += 1u;
    if (inputRouter_) (void)inputRouter_->QueuePointerButton(lastPointerPos_, button, isDown, modifiers);
    NotifyHostInputArrived();
}

void NativeWindowHost::OnPlatformMouseWheel(
    float x,
    float y,
    float scrollDeltaX,
    float scrollDeltaY,
    std::uint8_t modifiers) noexcept {
    const float invDpi = 1.0f / std::max(0.25f, dpiScale_);
    lastPointerPos_ = Point{x * invDpi, y * invDpi};
    activeModifiers_ = modifiers;
    telemetry_.osEventsTranslated += 1u;
    if (inputRouter_) (void)inputRouter_->QueueMouseWheel(lastPointerPos_, scrollDeltaX, scrollDeltaY, modifiers);
    NotifyHostInputArrived();
}

void NativeWindowHost::OnPlatformKey(KeyCode key, bool isDown, std::uint8_t modifiers) noexcept {
    activeModifiers_ = modifiers;
    telemetry_.osEventsTranslated += 1u;
    if (inputRouter_) (void)inputRouter_->QueueKey(key, isDown, modifiers);
    NotifyHostInputArrived();
}

void NativeWindowHost::OnPlatformTextInput(std::string_view utf8Text) noexcept {
    if (utf8Text.empty()) return;
    telemetry_.osEventsTranslated += 1u;
    if (inputRouter_) (void)inputRouter_->QueueTextInput(utf8Text);
    if (webHost_) {
        (void)EffectiveResourceStore();
        (void)webHost_->FontStream().InspectTextAndQueueMissingShards(utf8Text);
    }
    NotifyHostInputArrived();
}

void NativeWindowHost::DispatchModalLiveFrame(float dtSeconds) noexcept {
    if (inModalFrameDispatch_ || inTickAndPresent_ || ShouldClose() || !IsInitialized()) {
        return;
    }
    struct Guard {
        bool& f;
        explicit Guard(bool& v) noexcept : f(v) { f = true; }
        ~Guard() noexcept { f = false; }
    } g(inModalFrameDispatch_);
    if (modalFrameCallback_) {
        modalFrameCallback_(dtSeconds, modalFrameUserData_);
    } else {
        (void)TickAndPresentFrame(dtSeconds > 0.0f ? dtSeconds : 0.016f, true);
    }
}

void NativeWindowHost::OnPlatformResize(std::uint32_t newWidth, std::uint32_t newHeight) noexcept {
    if (newWidth == 0u || newHeight == 0u || (width_ == newWidth && height_ == newHeight)) {
        return;
    }
    width_ = newWidth;
    height_ = newHeight;
    const float inv = 1.0f / std::max(0.25f, dpiScale_);
    logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ * inv)));
    logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * inv)));
    telemetry_.osEventsTranslated += 1u;
    if (desktopHost_) {
        desktopHost_->SetDpiScale(dpiScale_);
        desktopHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
        desktopHost_->NotifyDirtyLayout();
    }
    if (webHost_) {
        webHost_->SetDpiScale(dpiScale_);
        webHost_->SetViewportSize(Size{static_cast<float>(width_), static_cast<float>(height_)});
    }
    if (renderContext_) {
        const bool swScaled = (mode_ == NativeWindowMode::Win32GdiSoftware);
        renderContext_->Resize(swScaled ? logicalWidth_ : width_, swScaled ? logicalHeight_ : height_);
    }
    if (boundView_) {
        boundView_->Resize(width_, height_, dpiScale_);
    }
    needsInitialRender_ = true;
}

void NativeWindowHost::UpdateDpiScale(float newDpiScale) noexcept {
    if (!std::isfinite(newDpiScale) || newDpiScale <= 0.0f) return;
    const float clamped = std::clamp(newDpiScale, 0.25f, 8.0f);
    if (std::fabs(dpiScale_ - clamped) <= 1e-4f) return;
    dpiScale_ = clamped;
    const float inv = 1.0f / std::max(0.25f, dpiScale_);
    logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ * inv)));
    logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * inv)));
    if (desktopHost_) {
        desktopHost_->SetDpiScale(dpiScale_);
        desktopHost_->NotifyDirtyLayout();
    }
    if (webHost_) webHost_->SetDpiScale(dpiScale_);
    if (renderTree_) renderTree_->SetRootDpiScale(mode_ == NativeWindowMode::Win32GdiSoftware ? 1.0f : dpiScale_);
    if (boundView_) boundView_->Resize(width_, height_, dpiScale_);
    needsInitialRender_ = true;
}

void NativeWindowHost::SyncNativeImeSpot(Rect caretRect, bool active) noexcept {
    telemetry_.lastSyncedImeCaretRect = caretRect;
    telemetry_.lastImeActive = active;
    if (displaySurface_) {
        displaySurface_->SyncImeCaretRect(caretRect, active);
    }
}

void NativeWindowHost::SwapOrBlitPlatformSurface() noexcept {}

GpuBackendFrameStats NativeWindowHost::TickAndPresentFrame(
    float dtSeconds,
    bool forcePresent,
    std::uint32_t phaseMask) {
    GpuBackendFrameStats frameStats{};
    if (inTickAndPresent_ || !IsInitialized()) {
        return frameStats;
    }
    struct Guard {
        bool& f;
        explicit Guard(bool& v) noexcept : f(v) { f = true; }
        ~Guard() noexcept { f = false; }
    } g(inTickAndPresent_);
    (void)EffectiveResourceStore();

    if (displaySurface_) {
        displaySurface_->ShowWindowIfNeeded();
    }

    // Legacy injected IGpuDeviceBackend path (used by mock GL unit tests)
    if (gpuBackend_ && activeGpuStream_) {
        const bool swScaled = (mode_ == NativeWindowMode::Win32GdiSoftware);
        const std::uint32_t pw = swScaled ? std::max<std::uint32_t>(1u, logicalWidth_) : width_;
        const std::uint32_t ph = swScaled ? std::max<std::uint32_t>(1u, logicalHeight_) : height_;
        if (desktopHost_) {
            if (phaseMask != UiPhase_None) desktopHost_->TickUi(dtSeconds, phaseMask);
            if (renderTree_) {
                if (forcePresent && renderTree_->PageCount() > 0u) renderTree_->MarkAllPagesDirty();
                const auto sub = desktopHost_->RecordGpuCommands(*renderTree_, *activeGpuStream_);
                if (forcePresent || needsInitialRender_ || sub.dirtyPagesUploaded > 0u || sub.drawCallCount > 0u) {
                    frameStats = gpuBackend_->PresentStream(*renderTree_, *activeGpuStream_, pw, ph, clearColor_);
                    needsInitialRender_ = false;
                    telemetry_.framesRendered += 1u;
                    telemetry_.lastBackendFrame = frameStats;
                }
            }
        } else if (renderTree_) {
            if (inputRouter_ && inputRouter_->HasPendingEvents()) (void)inputRouter_->FlushQueuedEvents();
            frameStats = gpuBackend_->SubmitAndPresent(*renderTree_, *activeGpuStream_, pw, ph, clearColor_);
            needsInitialRender_ = false;
            telemetry_.framesRendered += 1u;
            telemetry_.lastBackendFrame = frameStats;
        }
        return frameStats;
    }

    if (!renderContext_ || !renderContext_->Device()) {
        return frameStats;
    }

    if (boundView_) {
        const RenderTargetHandle frameRt = renderContext_->AcquireNextFrame();
        boundView_->SetClearColor(clearColor_, true);
        if (phaseMask != UiPhase_None || forcePresent) {
            if (forcePresent) boundView_->ForceSync();
            boundView_->Update(dtSeconds);
        }
        NativeCommandContext cmdCtx{renderContext_->Kind(), nullptr, nullptr};
        if (boundView_->NeedsOffscreen()) {
            boundView_->RenderOffscreen(cmdCtx, TextureHandle::Invalid());
        }
        boundView_->RenderMainPass(cmdCtx, frameRt);
        renderContext_->Present(frameRt);
        frameStats.succeeded = true;
        needsInitialRender_ = false;
        telemetry_.framesRendered += 1u;
        telemetry_.lastBackendFrame = frameStats;
    } else if (renderTree_) {
        if (desktopHost_ && phaseMask != UiPhase_None) {
            if (forcePresent && desktopHost_->CanSleepIdle()) desktopHost_->NotifyDirtyLayout();
            desktopHost_->TickUi(dtSeconds, phaseMask);
        } else if (inputRouter_ && inputRouter_->HasPendingEvents()) {
            (void)inputRouter_->FlushQueuedEvents();
        }
        const bool swScaled = (mode_ == NativeWindowMode::Win32GdiSoftware);
        const std::uint32_t pw = swScaled ? std::max<std::uint32_t>(1u, logicalWidth_) : width_;
        const std::uint32_t ph = swScaled ? std::max<std::uint32_t>(1u, logicalHeight_) : height_;
        RenderFramePacketBuildDesc desc{};
        desc.frameSequence = ++fallbackFrameSeq_;
        desc.viewportWidth = pw;
        desc.viewportHeight = ph;
        desc.dpiScale = swScaled ? 1.0f : dpiScale_;
        desc.clearColor = clearColor_;
        AtlasSyncTracker tracker{};
        const auto pkt = RenderFramePacketBuilder::Build(*renderTree_, desc, &tracker);
        if (pkt) {
            IRenderDevice* dev = renderContext_->Device();
            const RenderTargetHandle frameRt = renderContext_->AcquireNextFrame();
            NativeCommandContext cmdCtx{renderContext_->Kind(), nullptr, nullptr};
            for (const AtlasDeltaUpload& up : pkt->atlasUploads) {
                const void* px = (up.sharedFullPixels && !up.sharedFullPixels->empty())
                    ? static_cast<const void*>(up.sharedFullPixels->data())
                    : (!up.inlinePixels.empty() ? static_cast<const void*>(up.inlinePixels.data()) : nullptr);
                if (!px || up.region.width == 0u || up.region.height == 0u) continue;
                if (up.target == AtlasUploadTarget::UnifiedUiAtlas) {
                    if (!fallbackUiAtlasTex_.IsValid()) {
                        TextureDesc td{};
                        td.width = up.fullWidth > 0u ? up.fullWidth : 1024u;
                        td.height = up.fullHeight > 0u ? up.fullHeight : 1024u;
                        td.format = up.format;
                        fallbackUiAtlasTex_ = dev->CreateTexture(td, up.isFullReplace ? px : nullptr);
                    } else {
                        dev->UpdateTextureRegion(fallbackUiAtlasTex_, up.region, px, up.region.width * 4u);
                    }
                } else {
                    auto it = fallbackImageSlots_.find(up.slotId);
                    if (it != fallbackImageSlots_.end() && it->second.IsValid()) dev->DestroyTexture(it->second);
                    TextureDesc td{};
                    td.width = up.fullWidth;
                    td.height = up.fullHeight;
                    td.format = up.format;
                    fallbackImageSlots_[up.slotId] = dev->CreateTexture(td, px);
                }
            }
            if (!fallbackWhiteTex_.IsValid()) {
                TextureDesc td{};
                td.width = 1u;
                td.height = 1u;
                td.format = TextureFormat::RGBA8_UNORM;
                constexpr std::uint8_t kW[4]{255u, 255u, 255u, 255u};
                fallbackWhiteTex_ = dev->CreateTexture(td, kW);
            }
            std::size_t vBase = 0u;
            if (!pkt->vertices.empty()) {
                if (void* p = dev->MapVertices(pkt->vertices.size() * sizeof(AeroVertex), vBase)) {
                    std::memcpy(p, pkt->vertices.data(), pkt->vertices.size() * sizeof(AeroVertex));
                }
                dev->UnmapVertices();
            }
            dev->BeginOffscreenPass(cmdCtx, frameRt, ClearDesc{clearColor_, true});
            for (const RenderBatchRecord& b : pkt->mainBatches) {
                if (b.vertexCount == 0u) continue;
                RenderBatchCommand cmd{};
                cmd.pipeline = b.pipeline;
                cmd.vertexByteOffset = vBase + static_cast<std::size_t>(b.firstVertex) * sizeof(AeroVertex);
                cmd.vertexCount = b.vertexCount;
                cmd.indexCount = (b.vertexCount / 4u) * 6u;
                cmd.uiAtlasTex = fallbackUiAtlasTex_;
                auto it = fallbackImageSlots_.find(b.imageSlotId);
                cmd.imageTex = (it != fallbackImageSlots_.end() && it->second.IsValid()) ? it->second : fallbackWhiteTex_;
                cmd.auxTex = cmd.imageTex;
                cmd.blendMode = b.blendMode;
                cmd.scissorActive = b.scissorActive;
                cmd.scissorRect = b.scissorRectPx;
                cmd.viewportWidth = static_cast<float>(pw);
                cmd.viewportHeight = static_cast<float>(ph);
                cmd.dpiScale = desc.dpiScale;
                dev->DrawBatch(cmdCtx, cmd);
            }
            dev->EndOffscreenPass(cmdCtx, frameRt);
            renderContext_->Present(frameRt);
            frameStats.succeeded = true;
            frameStats.drawCallsIssued = pkt->mainBatches.size();
            needsInitialRender_ = false;
            telemetry_.framesRendered += 1u;
            telemetry_.lastBackendFrame = frameStats;
        }
    }

    if (inputRouter_) {
        if (inputRouter_->HasFocusedTextInput()) {
            const Rect caret = inputRouter_->FocusedTextCaretRect();
            if (!(caret == telemetry_.lastSyncedImeCaretRect) || !telemetry_.lastImeActive) {
                if (ITextInputMethodHost* ime = ActiveImeHost()) ime->FocusTextInput(inputRouter_->FocusedNode(), caret);
                SyncNativeImeSpot(caret, true);
            }
        } else if (telemetry_.lastImeActive) {
            SyncNativeImeSpot(Rect{}, false);
        }
    }
    return frameStats;
}

bool NativeWindowHost::PumpPlatformEvents(std::int32_t maxWaitMs, bool* outSleptIdle) {
    if (outSleptIdle) *outSleptIdle = false;
    if (!IsInitialized() || !displaySurface_) return false;
    telemetry_.eventLoopWakeCount += 1u;
    DrainWakeSignal();
    const bool idle = CanHostSleepIdle();
    (void)displaySurface_->PumpEvents(maxWaitMs, idle, outSleptIdle);
    if (outSleptIdle && *outSleptIdle) {
        telemetry_.idleSleepEntries += 1u;
    }
    if (displaySurface_->ShouldClose()) {
        closeRequested_.store(true, std::memory_order_release);
    }
    return !ShouldClose();
}

bool NativeWindowHost::PumpEventsAndRender(float dtSeconds, std::int32_t maxWaitMs) {
    if (!IsInitialized()) return false;
    const auto iterationStart = std::chrono::steady_clock::now();
    bool sleptIdleThisIteration = false;
    if (!PumpPlatformEvents(maxWaitMs, &sleptIdleThisIteration)) return false;

    if (!CanHostSleepIdle()) {
        const auto now = std::chrono::steady_clock::now();
        float effectiveDt = 0.016f;
        if (!hasLastFrameTimestamp_) {
            effectiveDt = (dtSeconds > 0.0f) ? std::clamp(dtSeconds, 0.0005f, 0.1f) : 0.016f;
            hasLastFrameTimestamp_ = true;
        } else {
            effectiveDt = std::clamp(std::chrono::duration<float>(now - lastFrameTimestamp_).count(), 0.0005f, 0.1f);
        }
        lastFrameTimestamp_ = now;
        (void)TickAndPresentFrame(effectiveDt, needsInitialRender_);

        if (!sleptIdleThisIteration && maxWaitMs > 0 && !ShouldClose() && !CanHostSleepIdle()) {
            const auto afterFrame = std::chrono::steady_clock::now();
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(afterFrame - iterationStart).count();
            if (elapsedMs < static_cast<long long>(maxWaitMs)) {
                (void)WaitForEventsOrWake(static_cast<std::int32_t>(maxWaitMs - elapsedMs));
            }
        }
    } else {
        hasLastFrameTimestamp_ = false;
    }
    return !ShouldClose();
}

#if defined(__EMSCRIPTEN__)
void NativeWindowHost::ScheduleEmscriptenRafIfNeeded() noexcept {
    if (rafScheduled_ || ShouldClose() || mode_ != NativeWindowMode::EmscriptenWebGL2) return;
    rafScheduled_ = true;
    (void)emscripten_request_animation_frame(
        [](double timeMs, void* ud) -> EM_BOOL {
            auto* self = static_cast<NativeWindowHost*>(ud);
            self->rafScheduled_ = false;
            if (self->ShouldClose()) return EM_FALSE;
            const float nowMs = static_cast<float>(timeMs);
            float dt = 0.016f;
            if (self->lastRafTimeMs_ >= 0.0f && nowMs > self->lastRafTimeMs_) {
                dt = std::clamp((nowMs - self->lastRafTimeMs_) * 0.001f, 0.0005f, 0.1f);
            }
            self->lastRafTimeMs_ = nowMs;
            self->DrainWakeSignal();
            (void)self->TickAndPresentFrame(dt, self->needsInitialRender_);
            if (!self->CanHostSleepIdle() && !self->ShouldClose()) {
                self->rafScheduled_ = true;
                return EM_TRUE;
            }
            self->telemetry_.idleSleepEntries += 1u;
            return EM_FALSE;
        },
        this);
}
#endif

std::uint64_t NativeWindowHost::RunEventLoop(std::uint64_t maxFrames) {
    if (!IsInitialized()) return 0u;
#if defined(__EMSCRIPTEN__)
    if (mode_ == NativeWindowMode::EmscriptenWebGL2) {
        ScheduleEmscriptenRafIfNeeded();
        return telemetry_.framesRendered;
    }
#endif
    const std::uint64_t startFrames = telemetry_.framesRendered;
    const float frameDtSec = config_.animationFrameIntervalMs * 0.001f;
    while (!ShouldClose()) {
        if (maxFrames > 0u && (telemetry_.framesRendered - startFrames) >= maxFrames) break;
        const std::uint64_t before = telemetry_.framesRendered;
        const std::int32_t waitMs = CanHostSleepIdle()
            ? (maxFrames > 0u ? 0 : -1)
            : static_cast<std::int32_t>(std::max(1.0f, config_.animationFrameIntervalMs));
        if (!PumpEventsAndRender(frameDtSec, waitMs)) break;
        if (maxFrames > 0u && !ShouldClose() && telemetry_.framesRendered == before) {
            (void)TickAndPresentFrame(frameDtSec, true);
        }
    }
    return telemetry_.framesRendered - startFrames;
}

bool NativeWindowHost::CaptureFramebufferRgba8(
    std::vector<std::uint8_t>& outRgba8,
    std::uint32_t& outWidth,
    std::uint32_t& outHeight) const {
    if (renderContext_) {
        return renderContext_->CaptureBackbufferRgba8(outRgba8, outWidth, outHeight);
    }
    if (gpuBackend_) {
        return gpuBackend_->ReadbackFramebufferRgba8(outRgba8, outWidth, outHeight);
    }
    return false;
}

void* NativeWindowHost::NativeColorSrv(std::uint32_t& outWidth, std::uint32_t& outHeight) const noexcept {
    if (renderContext_) {
        return renderContext_->NativeColorSrv(outWidth, outHeight);
    }
    outWidth = 0u;
    outHeight = 0u;
    return nullptr;
}

bool NativeWindowHost::SaveScreenshotPpm(std::string_view filePath) const {
    std::vector<std::uint8_t> rgba;
    std::uint32_t w = 0u, h = 0u;
    if (!CaptureFramebufferRgba8(rgba, w, h)) return false;
    return WriteRgba8ToPpm(filePath, w, h, rgba.data());
}

bool NativeWindowHost::SaveScreenshotBmp(std::string_view filePath) const {
    std::vector<std::uint8_t> rgba;
    std::uint32_t w = 0u, h = 0u;
    if (!CaptureFramebufferRgba8(rgba, w, h)) return false;
    return WriteRgba8ToBmp(filePath, w, h, rgba.data());
}

} // namespace aero
