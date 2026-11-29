#if (defined(__linux__) || defined(__APPLE__)) && !defined(__EMSCRIPTEN__)

#include "aero/host/DisplaySurfaceFactory.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace aero {

namespace {

class PosixDisplaySurface final : public IDisplaySurface {
public:
    PosixDisplaySurface() = default;
    ~PosixDisplaySurface() override { Shutdown(); }

    bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) override {
        Shutdown();
        callbacks_ = callbacks;
        dpiScale_ = (config.dpiScale > 0.0f && std::isfinite(config.dpiScale))
            ? std::clamp(config.dpiScale, 0.25f, 8.0f)
            : 1.0f;
        width_ = std::max<std::uint32_t>(1u, config.width);
        height_ = std::max<std::uint32_t>(1u, config.height);
        logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ / dpiScale_)));
        logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * 1.0f / dpiScale_)));
        closeRequested_.store(false, std::memory_order_release);
        wakeSignaled_.store(false, std::memory_order_release);

        if (pipe(wakePipeFds_) == 0) {
            for (int fd : wakePipeFds_) {
                const int fl = fcntl(fd, F_GETFL, 0);
                if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
                const int cl = fcntl(fd, F_GETFD, 0);
                if (cl >= 0) (void)fcntl(fd, F_SETFD, cl | FD_CLOEXEC);
            }
        }

        // Dynamic X11 probe (ZERO compile-time libX11 link deps, ZERO GLX/EGL deps)
#if defined(__linux__)
        x11Lib_ = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!x11Lib_) x11Lib_ = dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
        if (x11Lib_) {
            using XOpenDisplayFn = void* (*)(const char*);
            using XDefaultScreenFn = int (*)(void*);
            using XRootWindowFn = unsigned long (*)(void*, int);
            using XCreateSimpleWindowFn = unsigned long (*)(void*, unsigned long, int, int, unsigned int, unsigned int, unsigned int, unsigned long, unsigned long);
            using XStoreNameFn = int (*)(void*, unsigned long, const char*);
            using XSelectInputFn = int (*)(void*, unsigned long, long);
            using XMapWindowFn = int (*)(void*, unsigned long);
            using XConnectionNumberFn = int (*)(void*);
            auto openDisplay = reinterpret_cast<XOpenDisplayFn>(dlsym(x11Lib_, "XOpenDisplay"));
            auto defScreen = reinterpret_cast<XDefaultScreenFn>(dlsym(x11Lib_, "XDefaultScreen"));
            auto rootWin = reinterpret_cast<XRootWindowFn>(dlsym(x11Lib_, "XRootWindow"));
            auto createWin = reinterpret_cast<XCreateSimpleWindowFn>(dlsym(x11Lib_, "XCreateSimpleWindow"));
            auto storeName = reinterpret_cast<XStoreNameFn>(dlsym(x11Lib_, "XStoreName"));
            auto selectInput = reinterpret_cast<XSelectInputFn>(dlsym(x11Lib_, "XSelectInput"));
            auto mapWin = reinterpret_cast<XMapWindowFn>(dlsym(x11Lib_, "XMapWindow"));
            auto connNum = reinterpret_cast<XConnectionNumberFn>(dlsym(x11Lib_, "XConnectionNumber"));
            if (openDisplay && defScreen && rootWin && createWin && mapWin) {
                display_ = openDisplay(nullptr);
                if (display_) {
                    screen_ = defScreen(display_);
                    const unsigned long root = rootWin(display_, screen_);
                    window_ = createWin(display_, root, 0, 0, width_, height_, 0, 0, 0);
                    if (window_ != 0ul) {
                        if (storeName && !config.title.empty()) (void)storeName(display_, window_, config.title.c_str());
                        if (selectInput) (void)selectInput(display_, window_, 0x20000L | 0x8000L | 0x004FL);
                        if (connNum) x11Fd_ = connNum(display_);
                        (void)mapWin(display_, window_);
                        initialized_ = true;
                        diagnostics_ = "POSIX X11 display surface initialized (poll self-pipe, ZERO GLX/EGL deps).";
                        return true;
                    }
                }
            }
        }
        Shutdown();
        diagnostics_ = "X11 display unavailable on POSIX host.";
        return false;
#else
        diagnostics_ = "Posix windowing surface unavailable; use Headless fallback.";
        return false;
#endif
    }

    void Shutdown() noexcept override {
        if (x11Lib_) {
            if (display_) {
                using XDestroyWinFn = int (*)(void*, unsigned long);
                using XCloseDispFn = int (*)(void*);
                if (window_ != 0ul) {
                    if (auto fn = reinterpret_cast<XDestroyWinFn>(dlsym(x11Lib_, "XDestroyWindow"))) {
                        (void)fn(display_, window_);
                    }
                    window_ = 0ul;
                }
                if (auto fn = reinterpret_cast<XCloseDispFn>(dlsym(x11Lib_, "XCloseDisplay"))) {
                    (void)fn(display_);
                }
                display_ = nullptr;
            }
            dlclose(x11Lib_);
            x11Lib_ = nullptr;
        }
        x11Fd_ = -1;
        for (int& fd : wakePipeFds_) {
            if (fd >= 0) {
                (void)close(fd);
                fd = -1;
            }
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    DisplaySurfaceKind Kind() const noexcept override { return DisplaySurfaceKind::PosixX11; }

    NativeSurfaceHandle NativeHandle() const noexcept override {
        NativeSurfaceHandle h{};
        h.kind = DisplaySurfaceKind::PosixX11;
        h.displayHandle = display_;
        h.nativeWindowId = window_;
        h.screenIndex = screen_;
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
    void SetTitle(std::string_view title) override {
        if (x11Lib_ && display_ && window_ != 0ul && !title.empty()) {
            using XStoreNameFn = int (*)(void*, unsigned long, const char*);
            if (auto fn = reinterpret_cast<XStoreNameFn>(dlsym(x11Lib_, "XStoreName"))) {
                const std::string t(title);
                (void)fn(display_, window_, t.c_str());
            }
        }
    }

    void Wake() noexcept override {
        if (!wakeSignaled_.exchange(true, std::memory_order_acq_rel) && wakePipeFds_[1] >= 0) {
            const std::uint8_t b = 1u;
            const auto wr = write(wakePipeFds_[1], &b, 1u);
            (void)wr;
        }
    }

    bool PumpEvents(std::int32_t maxWaitMs, bool canSleepIdle, bool* outSleptIdle) override {
        if (outSleptIdle) *outSleptIdle = false;
        if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
            wakeSignalCount_ += 1u;
        }
        if (wakePipeFds_[0] >= 0) {
            std::uint8_t buf[64]{};
            while (read(wakePipeFds_[0], buf, sizeof(buf)) > 0) {}
        }
        if (canSleepIdle && maxWaitMs != 0 && !ShouldClose()) {
            idleSleepCount_ += 1u;
            if (outSleptIdle) *outSleptIdle = true;
            struct pollfd fds[2]{};
            nfds_t nfds = 0;
            if (wakePipeFds_[0] >= 0) {
                fds[nfds].fd = wakePipeFds_[0];
                fds[nfds].events = POLLIN;
                ++nfds;
            }
            if (x11Fd_ >= 0) {
                fds[nfds].fd = x11Fd_;
                fds[nfds].events = POLLIN;
                ++nfds;
            }
            if (nfds > 0) {
                (void)poll(fds, nfds, maxWaitMs);
            }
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
    std::string diagnostics_;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    std::uint32_t logicalWidth_ = 1280u;
    std::uint32_t logicalHeight_ = 720u;
    float dpiScale_ = 1.0f;
    bool initialized_ = false;
    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> wakeSignaled_{false};
    int wakePipeFds_[2]{-1, -1};
    void* x11Lib_ = nullptr;
    void* display_ = nullptr;
    unsigned long window_ = 0ul;
    int screen_ = 0;
    int x11Fd_ = -1;
    std::uint64_t wakeSignalCount_ = 0u;
    std::uint64_t idleSleepCount_ = 0u;
    mutable std::mutex clipboardMutex_;
    std::string clipboardText_;
};

} // namespace

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreatePosixSurface() {
    return std::make_unique<PosixDisplaySurface>();
}

} // namespace aero

#endif
