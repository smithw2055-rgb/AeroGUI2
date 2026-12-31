#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/host/HostDrivers.hpp"
#include "aero/host/IDisplaySurface.hpp"
#include "aero/host/IRenderContext.hpp"
#include "aero/render/GpuBackend.hpp"

namespace aero {

class IView;

enum class NativeWindowMode : std::uint8_t {
    Uninitialized = 0,
    LinuxX11OpenGL = 1,
    LinuxX11Software = 2,
    Win32WglOpenGL = 3,
    Win32GdiSoftware = 4,
    EmscriptenWebGL2 = 5,
    HeadlessSoftware = 6,
    HeadlessOpenGL = 7,
    HeadlessGpu = 8,
    Win32D3D11 = 9,
    Win32D3D12 = 10,
    Win32Vulkan = 11,
    LinuxX11Vulkan = 12,
    CocoaMetal = 13,
};

struct NativeWindowConfig {
    std::string title = "AeroGUI 2.0 Window";
    std::string canvasSelector = "#canvas";
    std::uint32_t width = 1280u;
    std::uint32_t height = 720u;
    Color clearColor{0.06f, 0.08f, 0.11f, 1.0f};
    bool preferHardwareGpu = true;
    bool allowHeadlessFallback = true;
    bool forceHeadless = false;
    bool enableHighDpi = false;
    float dpiScale = 0.0f;
    std::size_t maxPagesInRing = 32u;
    std::uint32_t defaultAtlasSize = 256u;
    float animationFrameIntervalMs = 16.0f;
    RequestedBackend requestedBackend = RequestedBackend::Auto;
    void* externalNativeDevice = nullptr;
    void* externalNativeContext = nullptr;
};

struct NativeWindowTelemetry {
    std::uint64_t eventLoopWakeCount = 0;
    std::uint64_t pipeOrEventWakeCount = 0;
    std::uint64_t osEventsTranslated = 0;
    std::uint64_t framesRendered = 0;
    std::uint64_t idleSleepEntries = 0;
    Rect lastSyncedImeCaretRect{0.0f, 0.0f, 0.0f, 0.0f};
    bool lastImeActive = false;
    GpuBackendFrameStats lastBackendFrame{};
};

// ============================================================================
// NativeWindowHost: Tri-Platform Native/Web Window & Event-Wait Bridge
// - Linux: Dynamic dlopen X11 + GLX/EGL + XPending/XNextEvent + poll() self-pipe 0% CPU wait
//          (gracefully degrades to SoftwareSurfaceBackend when no X11 display is present)
// - Windows (#ifdef _WIN32): Win32 HWND + WGL 3.3 Core + IMM32 IME + MsgWaitForMultipleObjects
// - WebAssembly (#ifdef __EMSCRIPTEN__): WebGL2 + HTML5 Canvas Input/IME + on-demand rAF state machine
// ============================================================================
class NativeWindowHost {
public:
    NativeWindowHost() noexcept;
    ~NativeWindowHost();

    NativeWindowHost(const NativeWindowHost&) = delete;
    NativeWindowHost& operator=(const NativeWindowHost&) = delete;

    // Bind host driver, render tree, GPU stream, and input router
    void BindDesktopHost(
        DesktopEventHost* desktopHost,
        PagedRenderTree* renderTree,
        ZeroCopyGpuStream* gpuStream = nullptr,
        VisualInputRouter* inputRouter = nullptr) noexcept;

    void BindWebCanvasHost(
        WebCanvasHost* webHost,
        PagedRenderTree* renderTree,
        ZeroCopyGpuStream* gpuStream = nullptr,
        VisualInputRouter* inputRouter = nullptr) noexcept;

    using ModalFrameCallback = void (*)(float dtSeconds, void* userData) noexcept;

    // Optional live-frame callback invoked during OS modal resize/move loops (e.g. Win32 WM_SIZE)
    void SetModalFrameCallback(ModalFrameCallback callback, void* userData) noexcept {
        modalFrameCallback_ = callback;
        modalFrameUserData_ = userData;
    }
    void DispatchModalLiveFrame(float dtSeconds = 0.0f) noexcept;

    // Optional injection of custom IGpuDeviceBackend (e.g. mock GL spy backend in unit tests)
    void SetCustomGpuBackend(std::unique_ptr<IGpuDeviceBackend> customBackend) noexcept;

    // Optional binding of dedicated UIResourceStore (falls back to desktopHost_/webHost_ store when unset)
    void SetResourceStore(std::shared_ptr<UIResourceStore> store) noexcept {
        resourceStore_ = std::move(store);
    }
    [[nodiscard]] std::shared_ptr<UIResourceStore> GetResourceStore() const noexcept {
        return EffectiveResourceStore();
    }

    bool Initialize(const NativeWindowConfig& config = NativeWindowConfig{});
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return mode_ != NativeWindowMode::Uninitialized; }
    [[nodiscard]] NativeWindowMode Mode() const noexcept { return mode_; }
    [[nodiscard]] std::string_view ModeName() const noexcept;
    [[nodiscard]] bool IsHeadless() const noexcept {
        return mode_ == NativeWindowMode::HeadlessSoftware ||
               mode_ == NativeWindowMode::HeadlessOpenGL ||
               mode_ == NativeWindowMode::HeadlessGpu;
    }
    [[nodiscard]] bool ShouldClose() const noexcept {
        return closeRequested_.load(std::memory_order_acquire);
    }
    void RequestClose() noexcept;

    // Thread-safe wake signal: wakes a blocked X11 poll() / Win32 MsgWaitForMultipleObjects / Web rAF
    void WakeEventLoop() noexcept;

    // Pump pending OS events without rendering; if CanSleepIdle() is true and maxWaitMs != 0,
    // blocks at 0% CPU until an OS input/window event or WakeEventLoop() arrives.
    bool PumpPlatformEvents(std::int32_t maxWaitMs = 0, bool* outSleptIdle = nullptr);

    // Pump pending OS events; if DesktopEventHost::CanSleepIdle() is true and maxWaitMs != 0,
    // blocks at 0% CPU until an OS input/window event or WakeEventLoop() arrives (maxWaitMs < 0 waits indefinitely).
    // Immediately runs TickUi + RecordGpuCommands + GPU/Software Present when dirty or woken.
    bool PumpEventsAndRender(float dtSeconds = 0.016f, std::int32_t maxWaitMs = 0);

    [[nodiscard]] bool NeedsPresent() const noexcept { return needsInitialRender_ || !CanHostSleepIdle(); }
    [[nodiscard]] bool NeedsInitialPresent() const noexcept { return needsInitialRender_; }

    // Run event-driven main loop until RequestClose() or maxFrames is reached (0 = unlimited).
    // On Emscripten, registers non-blocking on-demand rAF callbacks and returns immediately (0 ASYNCIFY).
    std::uint64_t RunEventLoop(std::uint64_t maxFrames = 0u);

    // Explicitly execute a single UI + GPU frame tick & swap/present
    GpuBackendFrameStats TickAndPresentFrame(
        float dtSeconds = 0.016f,
        bool forcePresent = false,
        std::uint32_t phaseMask = UiPhase_All);

    // Unified cross-platform input translation & injection entry points (used by OS window procedures,
    // HTML5 DOM listeners, and deterministic headless / CI integration tests)
    void OnPlatformMouseMove(float x, float y, std::uint8_t modifiers) noexcept;
    void OnPlatformMouseButton(
        float x,
        float y,
        PointerButton button,
        bool isDown,
        std::uint8_t modifiers) noexcept;
    void OnPlatformMouseWheel(
        float x,
        float y,
        float scrollDeltaX,
        float scrollDeltaY,
        std::uint8_t modifiers) noexcept;
    void OnPlatformKey(KeyCode key, bool isDown, std::uint8_t modifiers) noexcept;
    void OnPlatformTextInput(std::string_view utf8Text) noexcept;
    void OnPlatformResize(std::uint32_t newWidth, std::uint32_t newHeight) noexcept;

    [[nodiscard]] static KeyCode TranslateWin32VirtualKey(std::uint32_t vk) noexcept;
    [[nodiscard]] std::string GetClipboardText() const;
    void SetClipboardText(std::string_view text);
    void InstallPlatformHooks(UIHostPlatformHooks& hooks) noexcept;
    void PlaySoundFile(std::string_view filePath, float volume = 1.0f) noexcept;
    [[nodiscard]] static bool DecodeSoundFileToPcm16(
        std::string_view filePath,
        std::uint32_t& outSampleRate,
        std::uint16_t& outChannels,
        std::vector<std::int16_t>& outSamples);

    // Framebuffer readback & PPM/BMP screenshot export
    bool CaptureFramebufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const;
    [[nodiscard]] void* NativeColorSrv(std::uint32_t& outWidth, std::uint32_t& outHeight) const noexcept;
    bool SaveScreenshotPpm(std::string_view filePath) const;
    bool SaveScreenshotBmp(std::string_view filePath) const;

    [[nodiscard]] std::uint32_t Width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t Height() const noexcept { return height_; }
    [[nodiscard]] std::uint32_t LogicalWidth() const noexcept { return logicalWidth_; }
    [[nodiscard]] std::uint32_t LogicalHeight() const noexcept { return logicalHeight_; }
    [[nodiscard]] float DpiScale() const noexcept { return dpiScale_; }
    void UpdateDpiScale(float newDpiScale) noexcept;
    [[nodiscard]] Color ClearColor() const noexcept { return clearColor_; }
    void SetClearColor(Color color) noexcept { clearColor_ = color; }

    [[nodiscard]] IGpuDeviceBackend* GpuBackend() const noexcept { return gpuBackend_.get(); }
    [[nodiscard]] ZeroCopyGpuStream* GpuStream() noexcept { return activeGpuStream_; }
    [[nodiscard]] IDisplaySurface* DisplaySurface() const noexcept { return displaySurface_.get(); }
    [[nodiscard]] IRenderContext* RenderContext() const noexcept { return renderContext_.get(); }
    void BindView(IView* view) noexcept { boundView_ = view; }
    [[nodiscard]] std::string_view ActiveBackendName() const noexcept;
    [[nodiscard]] DesktopImeAdapter& DesktopIme() noexcept { return desktopIme_; }
    [[nodiscard]] const DesktopImeAdapter& DesktopIme() const noexcept { return desktopIme_; }
    [[nodiscard]] ITextInputMethodHost* ActiveImeHost() noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] const NativeWindowTelemetry& Telemetry() const noexcept { return telemetry_; }

private:
    static void OnHostWakeTrampoline(void* userData) noexcept;
    static void OnDesktopImeSpotSyncTrampoline(Rect caretRect, bool active, void* userData) noexcept;

    bool InitializePlatformWindowAndBackend(const NativeWindowConfig& config);
    void ShutdownPlatformWindow() noexcept;
    void SwapOrBlitPlatformSurface() noexcept;
    void DrainWakeSignal() noexcept;
    bool WaitForEventsOrWake(std::int32_t timeoutMs) noexcept;
    void SyncNativeImeSpot(Rect caretRect, bool active) noexcept;
    void WireInputRouterHooks() noexcept;
    [[nodiscard]] bool CanHostSleepIdle() const noexcept;
    void NotifyHostInputArrived() noexcept;
    [[nodiscard]] std::shared_ptr<UIResourceStore> EffectiveResourceStore() const noexcept;

#if defined(__EMSCRIPTEN__)
    void ScheduleEmscriptenRafIfNeeded() noexcept;
#endif

    DesktopEventHost* desktopHost_ = nullptr;
    WebCanvasHost* webHost_ = nullptr;
    std::shared_ptr<UIResourceStore> resourceStore_{};
    PagedRenderTree* renderTree_ = nullptr;
    VisualInputRouter* inputRouter_ = nullptr;
    std::unique_ptr<ZeroCopyGpuStream> ownedGpuStream_;
    ZeroCopyGpuStream* activeGpuStream_ = nullptr;
    std::unique_ptr<IGpuDeviceBackend> gpuBackend_;
    std::unique_ptr<IDisplaySurface> displaySurface_;
    std::unique_ptr<IRenderContext> renderContext_;
    IView* boundView_ = nullptr;
    TextureHandle fallbackUiAtlasTex_{};
    TextureHandle fallbackWhiteTex_{};
    std::unordered_map<std::uint32_t, TextureHandle> fallbackImageSlots_;
    std::uint64_t fallbackAtlasFontRev_ = 0u;
    std::uint64_t fallbackAtlasMtsdfRev_ = 0u;
    std::uint32_t fallbackAtlasGradRev_ = 0u;
    std::uint64_t fallbackFrameSeq_ = 0u;

    DesktopImeAdapter desktopIme_{};
    NativeWindowConfig config_{};
    NativeWindowMode mode_ = NativeWindowMode::Uninitialized;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    std::uint32_t logicalWidth_ = 1280u;
    std::uint32_t logicalHeight_ = 720u;
    float dpiScale_ = 1.0f;
    Color clearColor_{0.06f, 0.08f, 0.11f, 1.0f};
    Point lastPointerPos_{0.0f, 0.0f};
    std::uint8_t activeModifiers_ = KeyMod_None;

    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> wakeSignaled_{false};
    bool needsInitialRender_ = true;
    bool inModalFrameDispatch_ = false;
    bool inTickAndPresent_ = false;
    ModalFrameCallback modalFrameCallback_ = nullptr;
    void* modalFrameUserData_ = nullptr;
    std::chrono::steady_clock::time_point lastFrameTimestamp_{};
    bool hasLastFrameTimestamp_ = false;

#if defined(__EMSCRIPTEN__)
    bool rafScheduled_ = false;
    float lastRafTimeMs_ = -1.0f;
#endif

    std::string diagnostics_;
    NativeWindowTelemetry telemetry_{};
    mutable std::mutex clipboardMutex_;
    std::string clipboardFallbackBuffer_;
    UIHostPlatformHooks ownedPlatformHooks_{};
};

} // namespace aero
