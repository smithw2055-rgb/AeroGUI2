#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "aero/drawing/Geometry.hpp"
#include "aero/visual/VisualInputRouter.hpp"

namespace aero {

enum class DisplaySurfaceKind : std::uint8_t {
    Headless = 0,
    Win32 = 1,
    PosixX11 = 2,
    Emscripten = 3,
    Cocoa = 4,
};

struct NativeSurfaceHandle {
    DisplaySurfaceKind kind = DisplaySurfaceKind::Headless;
    void* windowHandle = nullptr;
    void* displayHandle = nullptr;
    void* deviceContextHandle = nullptr;
    std::uint64_t nativeWindowId = 0u;
    int screenIndex = 0;
    const char* canvasSelector = nullptr;

    [[nodiscard]] constexpr bool IsWindowed() const noexcept {
        return kind != DisplaySurfaceKind::Headless;
    }
};

struct DisplaySurfaceConfig {
    std::string title = "AeroGUI 3.0";
    std::string canvasSelector = "#canvas";
    std::uint32_t width = 1280u;
    std::uint32_t height = 720u;
    bool headless = false;
    bool allowHeadlessFallback = true;
    bool enableHighDpi = false;
    float dpiScale = 0.0f;
};

struct DisplaySurfaceCallbacks {
    std::function<void(float x, float y, std::uint8_t modifiers)> onMouseMove;
    std::function<void(float x, float y, PointerButton button, bool isDown, std::uint8_t modifiers)> onMouseButton;
    std::function<void(float x, float y, float deltaX, float deltaY, std::uint8_t modifiers)> onMouseWheel;
    std::function<void(KeyCode key, bool isDown, std::uint8_t modifiers)> onKey;
    std::function<void(std::string_view utf8Text)> onTextInput;
    std::function<void()> onCaptureLost;
    std::function<void(std::uint32_t width, std::uint32_t height)> onResize;
    std::function<void(float dpiScale)> onDpiChanged;
    std::function<void()> onCloseRequested;
    std::function<void()> onPaintRequested;
    std::function<void(float dtSeconds)> onModalLiveFrame;
    std::function<ITextInputMethodHost*()> queryImeHost;
    std::function<bool()> canSleepIdle;
};

// Pure platform display/window/event-loop abstraction.
// Zero SwapChain, OpenGL, WGL, GLX, EGL, D3D, or Vulkan GPU code belongs here.
class IDisplaySurface {
public:
    virtual ~IDisplaySurface() = default;

    virtual bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) = 0;
    virtual void Shutdown() noexcept = 0;

    [[nodiscard]] virtual bool IsInitialized() const noexcept = 0;
    [[nodiscard]] virtual DisplaySurfaceKind Kind() const noexcept = 0;
    [[nodiscard]] virtual NativeSurfaceHandle NativeHandle() const noexcept = 0;
    [[nodiscard]] virtual std::string_view LastDiagnostics() const noexcept = 0;

    [[nodiscard]] virtual std::uint32_t Width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Height() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t LogicalWidth() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t LogicalHeight() const noexcept = 0;
    [[nodiscard]] virtual float DpiScale() const noexcept = 0;

    [[nodiscard]] virtual bool ShouldClose() const noexcept = 0;
    virtual void RequestClose() noexcept = 0;
    virtual void ShowWindowIfNeeded() noexcept = 0;
    virtual void SetTitle(std::string_view title) = 0;

    // 0%-CPU event wait (MsgWaitForMultipleObjects / poll() self-pipe) and message pump
    virtual void Wake() noexcept = 0;
    virtual bool PumpEvents(
        std::int32_t maxWaitMs,
        bool canSleepIdle,
        bool* outSleptIdle = nullptr) = 0;

    // Clipboard, IME, Audio, and CPU Software surface presentation helpers
    [[nodiscard]] virtual std::string GetClipboardText() const = 0;
    virtual void SetClipboardText(std::string_view text) = 0;
    virtual void SyncImeCaretRect(Rect caretRect, bool active) noexcept = 0;
    virtual void PlaySoundFile(std::string_view filePath, float volume = 1.0f) noexcept = 0;
    virtual void PresentSoftwareRgba8(
        std::uint32_t srcWidth,
        std::uint32_t srcHeight,
        const std::uint8_t* rgba8Pixels) noexcept = 0;

    [[nodiscard]] virtual std::uint64_t OsEventsTranslated() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t WakeSignalCount() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t IdleSleepCount() const noexcept = 0;
};

} // namespace aero
