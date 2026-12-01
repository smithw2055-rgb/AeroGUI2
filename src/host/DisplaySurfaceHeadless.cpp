#include "aero/host/DisplaySurfaceFactory.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>

namespace aero {

namespace {

class HeadlessDisplaySurface final : public IDisplaySurface {
public:
    HeadlessDisplaySurface() = default;
    ~HeadlessDisplaySurface() override { Shutdown(); }

    bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) override {
        callbacks_ = callbacks;
        title_ = config.title;
        dpiScale_ = (config.dpiScale > 0.0f && std::isfinite(config.dpiScale))
            ? std::clamp(config.dpiScale, 0.25f, 8.0f)
            : 1.0f;
        if (config.enableHighDpi) {
            logicalWidth_ = std::max<std::uint32_t>(1u, config.width);
            logicalHeight_ = std::max<std::uint32_t>(1u, config.height);
            width_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalWidth_ * dpiScale_)));
            height_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalHeight_ * dpiScale_)));
        } else {
            width_ = std::max<std::uint32_t>(1u, config.width);
            height_ = std::max<std::uint32_t>(1u, config.height);
            logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ / dpiScale_)));
            logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ / dpiScale_)));
        }
        closeRequested_.store(false, std::memory_order_release);
        wakeSignaled_.store(false, std::memory_order_release);
        initialized_ = true;
        diagnostics_ = "Headless display surface initialized.";
        return true;
    }

    void Shutdown() noexcept override {
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    DisplaySurfaceKind Kind() const noexcept override { return DisplaySurfaceKind::Headless; }

    NativeSurfaceHandle NativeHandle() const noexcept override {
        NativeSurfaceHandle h{};
        h.kind = DisplaySurfaceKind::Headless;
        return h;
    }

    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }
    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t LogicalWidth() const noexcept override { return logicalWidth_; }
    std::uint32_t LogicalHeight() const noexcept override { return logicalHeight_; }
    float DpiScale() const noexcept override { return dpiScale_; }

    bool ShouldClose() const noexcept override {
        return closeRequested_.load(std::memory_order_acquire);
    }

    void RequestClose() noexcept override {
        closeRequested_.store(true, std::memory_order_release);
        Wake();
    }

    void ShowWindowIfNeeded() noexcept override {}
    void SetTitle(std::string_view title) override { title_.assign(title); }

    void Wake() noexcept override {
        if (!wakeSignaled_.exchange(true, std::memory_order_acq_rel)) {
            wakeSignalCount_ += 1u;
        }
    }

    bool PumpEvents(
        std::int32_t maxWaitMs,
        bool canSleepIdle,
        bool* outSleptIdle) override {
        if (outSleptIdle) {
            *outSleptIdle = false;
        }
        if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
            return true;
        }
        if (canSleepIdle && maxWaitMs > 0 && !ShouldClose()) {
            idleSleepCount_ += 1u;
            if (outSleptIdle) {
                *outSleptIdle = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<std::int32_t>(maxWaitMs, 16)));
        }
        return false;
    }

    std::string GetClipboardText() const override {
        std::lock_guard<std::mutex> lock(clipboardMutex_);
        return clipboardText_;
    }

    void SetClipboardText(std::string_view text) override {
        std::lock_guard<std::mutex> lock(clipboardMutex_);
        clipboardText_.assign(text);
    }

    void SyncImeCaretRect(Rect, bool) noexcept override {}
    void PlaySoundFile(std::string_view, float) noexcept override {}
    void PresentSoftwareRgba8(std::uint32_t, std::uint32_t, const std::uint8_t*) noexcept override {}

    std::uint64_t OsEventsTranslated() const noexcept override { return 0u; }
    std::uint64_t WakeSignalCount() const noexcept override { return wakeSignalCount_; }
    std::uint64_t IdleSleepCount() const noexcept override { return idleSleepCount_; }

private:
    DisplaySurfaceCallbacks callbacks_{};
    std::string title_;
    std::string diagnostics_;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    std::uint32_t logicalWidth_ = 1280u;
    std::uint32_t logicalHeight_ = 720u;
    float dpiScale_ = 1.0f;
    bool initialized_ = false;
    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> wakeSignaled_{false};
    std::uint64_t wakeSignalCount_ = 0u;
    std::uint64_t idleSleepCount_ = 0u;
    mutable std::mutex clipboardMutex_;
    std::string clipboardText_;
};

} // namespace

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreateHeadlessSurface() {
    return std::make_unique<HeadlessDisplaySurface>();
}

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreateDisplaySurface(
    const DisplaySurfaceConfig& config,
    const DisplaySurfaceCallbacks& callbacks,
    std::string* outDiagnostics) {
    if (!config.headless) {
#if defined(_WIN32)
        auto win = CreateWin32Surface();
        if (win && win->Initialize(config, callbacks)) {
            if (outDiagnostics) *outDiagnostics = std::string(win->LastDiagnostics());
            return win;
        }
        if (win && outDiagnostics) *outDiagnostics = std::string(win->LastDiagnostics());
#elif defined(__APPLE__) && !defined(__EMSCRIPTEN__)
        auto cocoa = CreateCocoaSurface();
        if (cocoa && cocoa->Initialize(config, callbacks)) {
            if (outDiagnostics) *outDiagnostics = std::string(cocoa->LastDiagnostics());
            return cocoa;
        }
        if (cocoa && outDiagnostics) *outDiagnostics = std::string(cocoa->LastDiagnostics());
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
        auto posix = CreatePosixSurface();
        if (posix && posix->Initialize(config, callbacks)) {
            if (outDiagnostics) *outDiagnostics = std::string(posix->LastDiagnostics());
            return posix;
        }
        if (posix && outDiagnostics) *outDiagnostics = std::string(posix->LastDiagnostics());
#elif defined(__EMSCRIPTEN__)
        auto em = CreateEmscriptenSurface();
        if (em && em->Initialize(config, callbacks)) {
            if (outDiagnostics) *outDiagnostics = std::string(em->LastDiagnostics());
            return em;
        }
        if (em && outDiagnostics) *outDiagnostics = std::string(em->LastDiagnostics());
#endif
        if (!config.allowHeadlessFallback) {
            return nullptr;
        }
    }

    auto headless = CreateHeadlessSurface();
    if (!headless->Initialize(config, callbacks)) {
        if (outDiagnostics) *outDiagnostics = std::string(headless->LastDiagnostics());
        return nullptr;
    }
    if (outDiagnostics) {
        *outDiagnostics = std::string(headless->LastDiagnostics());
    }
    return headless;
}

} // namespace aero
