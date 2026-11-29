#if defined(_WIN32)

#include "aero/host/DisplaySurfaceFactory.hpp"
#include "aero/host/Win32AudioEngine.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace aero {

namespace {

void EncodeCodePointToUtf8(std::uint32_t cp, char outBuf[4], std::size_t& outLen) noexcept {
    outLen = 0u;
    if (cp >= 0xD800u && cp <= 0xDFFFu) return;
    if (cp <= 0x7Fu) {
        outBuf[0] = static_cast<char>(cp);
        outLen = 1u;
    } else if (cp <= 0x7FFu) {
        outBuf[0] = static_cast<char>(0xC0u | ((cp >> 6u) & 0x1Fu));
        outBuf[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 2u;
    } else if (cp <= 0xFFFFu) {
        outBuf[0] = static_cast<char>(0xE0u | ((cp >> 12u) & 0x0Fu));
        outBuf[1] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
        outBuf[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 3u;
    } else if (cp <= 0x10FFFFu) {
        outBuf[0] = static_cast<char>(0xF0u | ((cp >> 18u) & 0x07u));
        outBuf[1] = static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu));
        outBuf[2] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
        outBuf[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 4u;
    }
}

[[nodiscard]] std::string ConvertUtf16SliceToUtf8(
    const wchar_t* wstr,
    std::size_t wlen,
    std::size_t* outCodePointCount = nullptr) {
    std::string out;
    if (outCodePointCount) *outCodePointCount = 0u;
    if (!wstr || wlen == 0u) return out;
    out.reserve(wlen * 3u);
    std::size_t cpTotal = 0u;
    for (std::size_t i = 0u; i < wlen; ++i) {
        const auto u16 = static_cast<std::uint16_t>(wstr[i]);
        if (u16 == 0u) break;
        std::uint32_t cp = u16;
        if (u16 >= 0xD800u && u16 <= 0xDBFFu) {
            if (i + 1u < wlen) {
                const auto low = static_cast<std::uint16_t>(wstr[i + 1u]);
                if (low >= 0xDC00u && low <= 0xDFFFu) {
                    cp = 0x10000u +
                        ((static_cast<std::uint32_t>(u16) - 0xD800u) << 10u) +
                        (static_cast<std::uint32_t>(low) - 0xDC00u);
                    ++i;
                } else {
                    continue;
                }
            } else {
                continue;
            }
        } else if (u16 >= 0xDC00u && u16 <= 0xDFFFu) {
            continue;
        }
        char utf8[4]{};
        std::size_t len = 0u;
        EncodeCodePointToUtf8(cp, utf8, len);
        if (len > 0u) {
            out.append(utf8, len);
            ++cpTotal;
        }
    }
    if (outCodePointCount) *outCodePointCount = cpTotal;
    return out;
}

[[nodiscard]] std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    (void)MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

void EnableWin32PerMonitorDpiV2() noexcept {
    static bool sAttempted = false;
    if (sAttempted) return;
    sAttempted = true;
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiCtxFn = BOOL (WINAPI*)(HANDLE);
        if (auto setCtx = reinterpret_cast<SetDpiCtxFn>(
                GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
            if (setCtx(reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-4))) != FALSE) return;
            if (setCtx(reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-3))) != FALSE) return;
        }
        using SetDpiAwareFn = BOOL (WINAPI*)();
        if (auto setAware = reinterpret_cast<SetDpiAwareFn>(
                GetProcAddress(user32, "SetProcessDPIAware"))) {
            (void)setAware();
        }
    }
}

[[nodiscard]] float QueryWin32SystemDpiScale() noexcept {
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using GetDpiSysFn = UINT (WINAPI*)();
        if (auto fn = reinterpret_cast<GetDpiSysFn>(GetProcAddress(user32, "GetDpiForSystem"))) {
            const UINT dpi = fn();
            if (dpi > 0u) return std::clamp(static_cast<float>(dpi) / 96.0f, 0.25f, 8.0f);
        }
    }
    if (HDC dc = GetDC(nullptr)) {
        const int dpiX = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
        if (dpiX > 0) return std::clamp(static_cast<float>(dpiX) / 96.0f, 0.25f, 8.0f);
    }
    return 1.0f;
}

[[nodiscard]] float QueryWin32WindowDpiScale(HWND hwnd) noexcept {
    if (hwnd) {
        if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
            using GetDpiWinFn = UINT (WINAPI*)(HWND);
            if (auto fn = reinterpret_cast<GetDpiWinFn>(GetProcAddress(user32, "GetDpiForWindow"))) {
                const UINT dpi = fn(hwnd);
                if (dpi > 0u) return std::clamp(static_cast<float>(dpi) / 96.0f, 0.25f, 8.0f);
            }
        }
    }
    return QueryWin32SystemDpiScale();
}

void AdjustWin32WindowRectForDpi(
    RECT* rect,
    DWORD style,
    BOOL hasMenu,
    DWORD exStyle,
    float dpiScale) noexcept {
    if (!rect) return;
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using AdjustDpiFn = BOOL (WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
        if (auto fn = reinterpret_cast<AdjustDpiFn>(GetProcAddress(user32, "AdjustWindowRectExForDpi"))) {
            const UINT dpi = static_cast<UINT>(
                std::max<long>(24L, std::lround(std::clamp(dpiScale, 0.25f, 8.0f) * 96.0f)));
            if (fn(rect, style, hasMenu, exStyle, dpi)) return;
        }
    }
    (void)AdjustWindowRectEx(rect, style, hasMenu, exStyle);
}

void EnableWin32DarkTitleBar(HWND hwnd) noexcept {
    if (!hwnd) return;
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using DwmSetAttrFn = HRESULT (WINAPI*)(HWND, DWORD, const void*, DWORD);
        if (auto setAttr = reinterpret_cast<DwmSetAttrFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            const BOOL useDark = TRUE;
            if (FAILED(setAttr(hwnd, 20u, &useDark, sizeof(useDark)))) {
                (void)setAttr(hwnd, 19u, &useDark, sizeof(useDark));
            }
        }
        FreeLibrary(dwm);
    }
}

[[nodiscard]] KeyCode TranslateVk(std::uint32_t vk) noexcept {
    if (vk >= 0x41u && vk <= 0x5Au) {
        return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::A) + static_cast<std::uint16_t>(vk - 0x41u));
    }
    if (vk >= 0x30u && vk <= 0x39u) {
        return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::D0) + static_cast<std::uint16_t>(vk - 0x30u));
    }
    if (vk >= 0x70u && vk <= 0x7Bu) {
        return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::F1) + static_cast<std::uint16_t>(vk - 0x70u));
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

class Win32DisplaySurface final : public IDisplaySurface {
public:
    Win32DisplaySurface() = default;
    ~Win32DisplaySurface() override { Shutdown(); }

    bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) override {
        Shutdown();
        config_ = config;
        callbacks_ = callbacks;
        closeRequested_.store(false, std::memory_order_release);
        wakeSignaled_.store(false, std::memory_order_release);

        EnableWin32PerMonitorDpiV2();
        dpiScale_ = (config.dpiScale > 0.0f && std::isfinite(config.dpiScale))
            ? std::clamp(config.dpiScale, 0.25f, 8.0f)
            : (config.enableHighDpi ? QueryWin32SystemDpiScale() : 1.0f);

        UpdateDimensionsFromClient(config.width, config.height, config.enableHighDpi);
        wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        static bool sWinClassRegistered = false;
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        constexpr const wchar_t* kWndClassName = L"AeroGui3Win32SurfaceClass";
        if (!sWinClassRegistered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(WNDCLASSEXW);
            wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = &Win32DisplaySurface::StaticWndProc;
            wc.hInstance = hInst;
            wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
            wc.lpszClassName = kWndClassName;
            if (RegisterClassExW(&wc) != 0) {
                sWinClassRegistered = true;
            }
        }

        const std::wstring wideTitle = config.title.empty() ? std::wstring(L"AeroGUI 3.0") : Utf8ToWide(config.title);
        int outerW = 0, outerH = 0, posX = CW_USEDEFAULT, posY = CW_USEDEFAULT;
        const float initialBorderDpi = QueryWin32SystemDpiScale();
        ComputeClampedWindowBounds(width_, height_, initialBorderDpi, outerW, outerH, posX, posY, nullptr);

        HWND hwnd = CreateWindowExW(
            0,
            kWndClassName,
            wideTitle.c_str(),
            WS_OVERLAPPEDWINDOW,
            posX,
            posY,
            outerW,
            outerH,
            nullptr,
            nullptr,
            hInst,
            this);
        if (!hwnd) {
            diagnostics_ = "CreateWindowExW failed for Win32DisplaySurface.";
            Shutdown();
            return false;
        }

        hwnd_ = hwnd;
        windowShown_ = false;
        EnableWin32DarkTitleBar(hwnd);

        const float winBorderDpi = QueryWin32WindowDpiScale(hwnd);
        const std::uint32_t prevW = width_;
        const std::uint32_t prevH = height_;
        if (config.enableHighDpi && config.dpiScale <= 0.0f && std::fabs(winBorderDpi - dpiScale_) > 1e-3f) {
            dpiScale_ = winBorderDpi;
            width_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalWidth_ * dpiScale_)));
            height_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalHeight_ * dpiScale_)));
        }

        int adjW = 0, adjH = 0, adjX = 0, adjY = 0;
        ComputeClampedWindowBounds(width_, height_, winBorderDpi, adjW, adjH, adjX, adjY, hwnd);
        if (std::fabs(winBorderDpi - initialBorderDpi) > 1e-3f ||
            width_ != prevW || height_ != prevH || adjW != outerW || adjH != outerH) {
            SetWindowPos(
                hwnd,
                nullptr,
                adjX,
                adjY,
                adjW,
                adjH,
                (adjX == CW_USEDEFAULT ? SWP_NOMOVE : 0u) | SWP_NOZORDER | SWP_NOACTIVATE);
        }

        RECT clientRect{};
        if (GetClientRect(hwnd, &clientRect)) {
            const auto cw = static_cast<std::uint32_t>(std::max<LONG>(1L, clientRect.right - clientRect.left));
            const auto ch = static_cast<std::uint32_t>(std::max<LONG>(1L, clientRect.bottom - clientRect.top));
            if (cw != width_ || ch != height_) {
                HandleResizeInternal(cw, ch, false);
            }
        }

        hdc_ = GetDC(hwnd);
        if (!hdc_) {
            diagnostics_ = "GetDC failed for Win32DisplaySurface.";
            Shutdown();
            return false;
        }

        initialized_ = true;
        diagnostics_ = "Win32 HWND display surface initialized (ZERO SwapChain/GL deps).";
        return true;
    }

    void Shutdown() noexcept override {
        audio_.reset();
        if (immModule_) {
            FreeLibrary(immModule_);
            immModule_ = nullptr;
        }
        immGetContext_ = nullptr;
        immSetCompWindow_ = nullptr;
        immGetCompStringW_ = nullptr;
        immReleaseContext_ = nullptr;
        immProbed_ = false;
        pendingHighSurrogate_ = 0u;
        pressedMouseMask_ = 0u;
        windowShown_ = false;
        inSizeMove_ = false;
        if (hdc_ && hwnd_) {
            ReleaseDC(hwnd_, hdc_);
            hdc_ = nullptr;
        }
        if (hwnd_) {
            HWND h = hwnd_;
            hwnd_ = nullptr;
            KillTimer(h, 0xAE20u);
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            DestroyWindow(h);
        }
        if (wakeEvent_) {
            CloseHandle(wakeEvent_);
            wakeEvent_ = nullptr;
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    DisplaySurfaceKind Kind() const noexcept override { return DisplaySurfaceKind::Win32; }

    NativeSurfaceHandle NativeHandle() const noexcept override {
        NativeSurfaceHandle h{};
        h.kind = DisplaySurfaceKind::Win32;
        h.windowHandle = static_cast<void*>(hwnd_);
        h.deviceContextHandle = static_cast<void*>(hdc_);
        h.nativeWindowId = reinterpret_cast<std::uintptr_t>(hwnd_);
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

    void ShowWindowIfNeeded() noexcept override {
        if (hwnd_ && !windowShown_) {
            ShowWindow(hwnd_, SW_SHOW);
            UpdateWindow(hwnd_);
            windowShown_ = true;
        }
    }

    void SetTitle(std::string_view title) override {
        if (hwnd_) {
            const std::wstring w = title.empty() ? std::wstring(L"AeroGUI 3.0") : Utf8ToWide(title);
            SetWindowTextW(hwnd_, w.c_str());
        }
    }

    void Wake() noexcept override {
        if (!wakeSignaled_.exchange(true, std::memory_order_acq_rel) && wakeEvent_) {
            SetEvent(wakeEvent_);
        }
    }

    bool PumpEvents(
        std::int32_t maxWaitMs,
        bool canSleepIdle,
        bool* outSleptIdle) override {
        if (outSleptIdle) *outSleptIdle = false;
        if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
            wakeSignalCount_ += 1u;
        }

        auto pumpAll = [&]() -> bool {
            bool any = false;
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != FALSE) {
                any = true;
                if (msg.message == WM_QUIT) {
                    closeRequested_.store(true, std::memory_order_release);
                    if (callbacks_.onCloseRequested) callbacks_.onCloseRequested();
                } else {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            return any;
        };

        bool hadEvents = pumpAll();
        if (!hadEvents && canSleepIdle && maxWaitMs != 0 && !ShouldClose()) {
            idleSleepCount_ += 1u;
            if (outSleptIdle) *outSleptIdle = true;
            const DWORD timeoutDw = (maxWaitMs < 0) ? INFINITE : static_cast<DWORD>(maxWaitMs);
            HANDLE handles[1]{wakeEvent_};
            const DWORD cnt = wakeEvent_ ? 1u : 0u;
            const DWORD rc = MsgWaitForMultipleObjects(cnt, cnt ? handles : nullptr, FALSE, timeoutDw, QS_ALLINPUT);
            if (rc != WAIT_TIMEOUT) {
                if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
                    wakeSignalCount_ += 1u;
                }
                hadEvents = pumpAll();
            }
        }
        return hadEvents;
    }

    std::string GetClipboardText() const override {
        if (hwnd_ && OpenClipboard(hwnd_) != FALSE) {
            std::string result;
            HANDLE hData = GetClipboardData(CF_UNICODETEXT);
            if (hData) {
                if (const auto* wText = static_cast<const wchar_t*>(GlobalLock(hData))) {
                    const int needed = WideCharToMultiByte(CP_UTF8, 0, wText, -1, nullptr, 0, nullptr, nullptr);
                    if (needed > 1) {
                        result.resize(static_cast<std::size_t>(needed - 1));
                        (void)WideCharToMultiByte(CP_UTF8, 0, wText, -1, result.data(), needed, nullptr, nullptr);
                    }
                    GlobalUnlock(hData);
                }
            }
            (void)CloseClipboard();
            return result;
        }
        std::lock_guard<std::mutex> lock(clipboardMutex_);
        return clipboardFallback_;
    }

    void SetClipboardText(std::string_view text) override {
        {
            std::lock_guard<std::mutex> lock(clipboardMutex_);
            clipboardFallback_.assign(text);
        }
        if (hwnd_ && OpenClipboard(hwnd_) != FALSE) {
            (void)EmptyClipboard();
            int wideCount = 1;
            if (!text.empty()) {
                const int req = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
                if (req > 0) wideCount = req + 1;
            }
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wideCount) * sizeof(wchar_t));
            if (hMem) {
                if (auto* dst = static_cast<wchar_t*>(GlobalLock(hMem))) {
                    if (wideCount > 1) {
                        (void)MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), dst, wideCount - 1);
                    }
                    dst[wideCount - 1] = L'\0';
                    GlobalUnlock(hMem);
                    if (SetClipboardData(CF_UNICODETEXT, hMem) == nullptr) GlobalFree(hMem);
                } else {
                    GlobalFree(hMem);
                }
            }
            (void)CloseClipboard();
        }
    }

    void SyncImeCaretRect(Rect caretRect, bool active) noexcept override {
        if (!active || !hwnd_ || !EnsureImmLoaded()) return;
        using ImmGetCtxFn = HANDLE (WINAPI*)(HWND);
        using ImmSetCompWinFn = BOOL (WINAPI*)(HANDLE, LPCVOID);
        using ImmRelCtxFn = BOOL (WINAPI*)(HWND, HANDLE);
        auto immGet = reinterpret_cast<ImmGetCtxFn>(immGetContext_);
        auto immSet = reinterpret_cast<ImmSetCompWinFn>(immSetCompWindow_);
        auto immRel = reinterpret_cast<ImmRelCtxFn>(immReleaseContext_);
        if (HANDLE himc = immGet(hwnd_)) {
            struct Win32CompForm {
                DWORD dwStyle;
                POINT ptCurrentPos;
                RECT rcArea;
            };
            Win32CompForm cf{};
            cf.dwStyle = 0x0002u; // CFS_POINT
            cf.ptCurrentPos.x = static_cast<LONG>(std::lround(caretRect.x));
            cf.ptCurrentPos.y = static_cast<LONG>(std::lround(caretRect.y + caretRect.height));
            (void)immSet(himc, &cf);
            (void)immRel(hwnd_, himc);
        }
    }

    void PlaySoundFile(std::string_view filePath, float volume) noexcept override {
        if (filePath.empty()) return;
        if (!audio_) {
            audio_ = std::make_unique<Win32AudioEngine>();
        }
        audio_->Enqueue(filePath, volume);
    }

    void PresentSoftwareRgba8(
        std::uint32_t srcWidth,
        std::uint32_t srcHeight,
        const std::uint8_t* rgba8Pixels) noexcept override {
        if (!hdc_ || !rgba8Pixels || srcWidth == 0u || srcHeight == 0u) return;
        BITMAPV4HEADER bmi{};
        bmi.bV4Size = sizeof(BITMAPV4HEADER);
        bmi.bV4Width = static_cast<LONG>(srcWidth);
        bmi.bV4Height = -static_cast<LONG>(srcHeight);
        bmi.bV4Planes = 1;
        bmi.bV4BitCount = 32;
        bmi.bV4V4Compression = BI_BITFIELDS;
        bmi.bV4RedMask = 0x000000FFu;
        bmi.bV4GreenMask = 0x0000FF00u;
        bmi.bV4BlueMask = 0x00FF0000u;
        SetStretchBltMode(hdc_, COLORONCOLOR);
        StretchDIBits(
            hdc_,
            0, 0, static_cast<int>(width_), static_cast<int>(height_),
            0, 0, static_cast<int>(srcWidth), static_cast<int>(srcHeight),
            rgba8Pixels,
            reinterpret_cast<const BITMAPINFO*>(&bmi),
            DIB_RGB_COLORS,
            SRCCOPY);
    }

    std::uint64_t OsEventsTranslated() const noexcept override { return osEventsTranslated_; }
    std::uint64_t WakeSignalCount() const noexcept override { return wakeSignalCount_; }
    std::uint64_t IdleSleepCount() const noexcept override { return idleSleepCount_; }

private:
    void UpdateDimensionsFromClient(std::uint32_t w, std::uint32_t h, bool enableHighDpi) noexcept {
        if (enableHighDpi) {
            logicalWidth_ = std::max<std::uint32_t>(1u, w);
            logicalHeight_ = std::max<std::uint32_t>(1u, h);
            width_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalWidth_ * dpiScale_)));
            height_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalHeight_ * dpiScale_)));
        } else {
            width_ = std::max<std::uint32_t>(1u, w);
            height_ = std::max<std::uint32_t>(1u, h);
            const float inv = 1.0f / std::max(0.25f, dpiScale_);
            logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ * inv)));
            logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * inv)));
        }
    }

    void HandleResizeInternal(std::uint32_t newW, std::uint32_t newH, bool invokeCb) {
        if (newW == 0u || newH == 0u) return;
        width_ = newW;
        height_ = newH;
        const float inv = 1.0f / std::max(0.25f, dpiScale_);
        logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(width_ * inv)));
        logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(height_ * inv)));
        osEventsTranslated_ += 1u;
        if (invokeCb && callbacks_.onResize) {
            callbacks_.onResize(width_, height_);
        }
    }

    void ComputeClampedWindowBounds(
        std::uint32_t clientW,
        std::uint32_t clientH,
        float scale,
        int& outW,
        int& outH,
        int& outX,
        int& outY,
        HWND refHwnd) const noexcept {
        RECT wr{0, 0, static_cast<LONG>(clientW), static_cast<LONG>(clientH)};
        AdjustWin32WindowRectForDpi(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0u, scale);
        outW = std::max(1, static_cast<int>(wr.right - wr.left));
        outH = std::max(1, static_cast<int>(wr.bottom - wr.top));
        outX = CW_USEDEFAULT;
        outY = CW_USEDEFAULT;
        RECT workArea{};
        bool hasWork = false;
        if (refHwnd) {
            if (HMONITOR hm = MonitorFromWindow(refHwnd, MONITOR_DEFAULTTONEAREST)) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(hm, &mi) && mi.rcWork.right > mi.rcWork.left && mi.rcWork.bottom > mi.rcWork.top) {
                    workArea = mi.rcWork;
                    hasWork = true;
                }
            }
        }
        if (!hasWork && SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0) &&
            workArea.right > workArea.left && workArea.bottom > workArea.top) {
            hasWork = true;
        }
        if (hasWork) {
            const int workW = static_cast<int>(workArea.right - workArea.left);
            const int workH = static_cast<int>(workArea.bottom - workArea.top);
            outW = std::min(outW, workW);
            outH = std::min(outH, workH);
            outX = static_cast<int>(workArea.left) + std::max(0, (workW - outW) / 2);
            outY = static_cast<int>(workArea.top) + std::max(0, (workH - outH) / 2);
        }
    }

    bool EnsureImmLoaded() noexcept {
        if (immProbed_) return immGetContext_ != nullptr && immGetCompStringW_ != nullptr && immReleaseContext_ != nullptr;
        immProbed_ = true;
        immModule_ = LoadLibraryA("imm32.dll");
        if (immModule_) {
            immGetContext_ = reinterpret_cast<void*>(GetProcAddress(immModule_, "ImmGetContext"));
            immSetCompWindow_ = reinterpret_cast<void*>(GetProcAddress(immModule_, "ImmSetCompositionWindow"));
            immGetCompStringW_ = reinterpret_cast<void*>(GetProcAddress(immModule_, "ImmGetCompositionStringW"));
            immReleaseContext_ = reinterpret_cast<void*>(GetProcAddress(immModule_, "ImmReleaseContext"));
        }
        return immGetContext_ != nullptr && immGetCompStringW_ != nullptr && immReleaseContext_ != nullptr;
    }

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        auto* self = reinterpret_cast<Win32DisplaySurface*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }

    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
        auto queryMods = []() noexcept -> std::uint8_t {
            std::uint8_t m = KeyMod_None;
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) m |= KeyMod_Shift;
            if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) m |= KeyMod_Ctrl;
            if ((GetKeyState(VK_MENU) & 0x8000) != 0) m |= KeyMod_Alt;
            return m;
        };

        switch (msg) {
            case WM_CLOSE:
                RequestClose();
                if (callbacks_.onCloseRequested) callbacks_.onCloseRequested();
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case 0x0231: // WM_ENTERSIZEMOVE
                inSizeMove_ = true;
                lastModalTick_ = std::chrono::steady_clock::now();
                SetTimer(hwnd, 0xAE20u, 16u, nullptr);
                return 0;
            case 0x0232: // WM_EXITSIZEMOVE
                KillTimer(hwnd, 0xAE20u);
                inSizeMove_ = false;
                if (callbacks_.onModalLiveFrame) callbacks_.onModalLiveFrame(0.016f);
                return 0;
            case WM_TIMER:
                if (wParam == 0xAE20u && inSizeMove_) {
                    const auto now = std::chrono::steady_clock::now();
                    const float dt = std::clamp(
                        std::chrono::duration<float>(now - lastModalTick_).count(), 0.001f, 0.05f);
                    lastModalTick_ = now;
                    const bool canSleep = callbacks_.canSleepIdle ? callbacks_.canSleepIdle() : true;
                    if (!canSleep && callbacks_.onModalLiveFrame) {
                        callbacks_.onModalLiveFrame(dt);
                    }
                    return 0;
                }
                break;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                (void)BeginPaint(hwnd, &ps);
                EndPaint(hwnd, &ps);
                if (callbacks_.onPaintRequested) callbacks_.onPaintRequested();
                if (inSizeMove_ && callbacks_.onModalLiveFrame) {
                    callbacks_.onModalLiveFrame(0.0f);
                } else {
                    Wake();
                }
                return 0;
            }
            case WM_SIZE: {
                const std::uint32_t nw = static_cast<std::uint32_t>(LOWORD(lParam));
                const std::uint32_t nh = static_cast<std::uint32_t>(HIWORD(lParam));
                if (nw > 0u && nh > 0u && wParam != SIZE_MINIMIZED) {
                    const bool changed = (width_ != nw || height_ != nh);
                    HandleResizeInternal(nw, nh, true);
                    if (changed && (inSizeMove_ || windowShown_) && callbacks_.onModalLiveFrame) {
                        callbacks_.onModalLiveFrame(0.0f);
                    }
                }
                return 0;
            }
            case 0x02E0: { // WM_DPICHANGED
                const UINT newDpiX = static_cast<UINT>(LOWORD(wParam));
                const float borderScale = (newDpiX > 0u)
                    ? std::clamp(static_cast<float>(newDpiX) / 96.0f, 0.25f, 8.0f)
                    : QueryWin32WindowDpiScale(hwnd);
                if (config_.enableHighDpi && config_.dpiScale <= 0.0f) {
                    dpiScale_ = borderScale;
                    if (callbacks_.onDpiChanged) callbacks_.onDpiChanged(borderScale);
                    if (const RECT* suggested = reinterpret_cast<const RECT*>(lParam)) {
                        SetWindowPos(
                            hwnd,
                            nullptr,
                            suggested->left,
                            suggested->top,
                            suggested->right - suggested->left,
                            suggested->bottom - suggested->top,
                            SWP_NOZORDER | SWP_NOACTIVATE);
                    }
                } else {
                    RECT wr{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
                    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
                    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
                    AdjustWin32WindowRectForDpi(&wr, style, FALSE, exStyle, borderScale);
                    SetWindowPos(
                        hwnd,
                        nullptr,
                        0,
                        0,
                        std::max(1, static_cast<int>(wr.right - wr.left)),
                        std::max(1, static_cast<int>(wr.bottom - wr.top)),
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
                return 0;
            }
            case WM_MOUSEMOVE:
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseMove) {
                    callbacks_.onMouseMove(
                        static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)),
                        queryMods());
                }
                return 0;
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP: {
                const bool down = (msg == WM_LBUTTONDOWN);
                if (down) {
                    if (pressedMouseMask_ == 0u) SetCapture(hwnd);
                    pressedMouseMask_ |= 0x01u;
                } else {
                    pressedMouseMask_ = static_cast<std::uint8_t>(pressedMouseMask_ & ~0x01u);
                    if (pressedMouseMask_ == 0u && GetCapture() == hwnd) ReleaseCapture();
                }
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseButton) {
                    callbacks_.onMouseButton(
                        static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)),
                        PointerButton::Left,
                        down,
                        queryMods());
                }
                return 0;
            }
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP: {
                const bool down = (msg == WM_RBUTTONDOWN);
                if (down) {
                    if (pressedMouseMask_ == 0u) SetCapture(hwnd);
                    pressedMouseMask_ |= 0x02u;
                } else {
                    pressedMouseMask_ = static_cast<std::uint8_t>(pressedMouseMask_ & ~0x02u);
                    if (pressedMouseMask_ == 0u && GetCapture() == hwnd) ReleaseCapture();
                }
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseButton) {
                    callbacks_.onMouseButton(
                        static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)),
                        PointerButton::Right,
                        down,
                        queryMods());
                }
                return 0;
            }
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP: {
                const bool down = (msg == WM_MBUTTONDOWN);
                if (down) {
                    if (pressedMouseMask_ == 0u) SetCapture(hwnd);
                    pressedMouseMask_ |= 0x04u;
                } else {
                    pressedMouseMask_ = static_cast<std::uint8_t>(pressedMouseMask_ & ~0x04u);
                    if (pressedMouseMask_ == 0u && GetCapture() == hwnd) ReleaseCapture();
                }
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseButton) {
                    callbacks_.onMouseButton(
                        static_cast<float>(GET_X_LPARAM(lParam)),
                        static_cast<float>(GET_Y_LPARAM(lParam)),
                        PointerButton::Middle,
                        down,
                        queryMods());
                }
                return 0;
            }
            case WM_CAPTURECHANGED:
                if (reinterpret_cast<HWND>(lParam) != hwnd && pressedMouseMask_ != 0u) {
                    pressedMouseMask_ = 0u;
                    if (callbacks_.onCaptureLost) callbacks_.onCaptureLost();
                }
                return 0;
            case WM_MOUSEWHEEL: {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f;
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseWheel) {
                    callbacks_.onMouseWheel(static_cast<float>(pt.x), static_cast<float>(pt.y), 0.0f, steps, queryMods());
                }
                return 0;
            }
            case WM_MOUSEHWHEEL: {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f;
                osEventsTranslated_ += 1u;
                if (callbacks_.onMouseWheel) {
                    callbacks_.onMouseWheel(static_cast<float>(pt.x), static_cast<float>(pt.y), -steps, 0.0f, queryMods());
                }
                return 0;
            }
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN: {
                const KeyCode kc = TranslateVk(static_cast<std::uint32_t>(wParam));
                const std::uint8_t mods = queryMods();
                const bool isAltF4 = (msg == WM_SYSKEYDOWN && wParam == VK_F4 && (mods & KeyMod_Alt) != 0u);
                if (kc != KeyCode::None) {
                    osEventsTranslated_ += 1u;
                    if (callbacks_.onKey) callbacks_.onKey(kc, true, mods);
                    if (!isAltF4) return 0;
                }
                break;
            }
            case WM_KEYUP:
            case WM_SYSKEYUP: {
                const KeyCode kc = TranslateVk(static_cast<std::uint32_t>(wParam));
                if (kc != KeyCode::None) {
                    osEventsTranslated_ += 1u;
                    if (callbacks_.onKey) callbacks_.onKey(kc, false, queryMods());
                    return 0;
                }
                break;
            }
            case WM_IME_STARTCOMPOSITION:
                if (callbacks_.queryImeHost) {
                    if (ITextInputMethodHost* ime = callbacks_.queryImeHost()) {
                        ime->OnCompositionStart();
                        osEventsTranslated_ += 1u;
                    }
                }
                return 0;
            case WM_IME_COMPOSITION:
                if (EnsureImmLoaded() && callbacks_.queryImeHost) {
                    using ImmGetCtxFn = HANDLE (WINAPI*)(HWND);
                    using ImmGetCompStrFn = LONG (WINAPI*)(HANDLE, DWORD, LPVOID, DWORD);
                    using ImmRelCtxFn = BOOL (WINAPI*)(HWND, HANDLE);
                    auto immGet = reinterpret_cast<ImmGetCtxFn>(immGetContext_);
                    auto immGetStr = reinterpret_cast<ImmGetCompStrFn>(immGetCompStringW_);
                    auto immRel = reinterpret_cast<ImmRelCtxFn>(immReleaseContext_);
                    if (HANDLE himc = immGet(hwnd)) {
                        ITextInputMethodHost* ime = callbacks_.queryImeHost();
                        bool handled = false;
                        if ((lParam & 0x0800L) != 0 && ime) {
                            const LONG byteLen = immGetStr(himc, 0x0800u, nullptr, 0u);
                            std::string utf8;
                            if (byteLen > 0) {
                                std::vector<wchar_t> wbuf(static_cast<std::size_t>(byteLen) / sizeof(wchar_t) + 1u, L'\0');
                                const LONG got = immGetStr(himc, 0x0800u, wbuf.data(), static_cast<DWORD>(byteLen));
                                if (got > 0) utf8 = ConvertUtf16SliceToUtf8(wbuf.data(), static_cast<std::size_t>(got) / sizeof(wchar_t));
                            }
                            ime->OnCompositionEnd(utf8);
                            handled = true;
                        }
                        if ((lParam & 0x0008L) != 0 && ime) {
                            const LONG byteLen = immGetStr(himc, 0x0008u, nullptr, 0u);
                            std::string utf8;
                            std::size_t cpCount = 0u;
                            if (byteLen > 0) {
                                std::vector<wchar_t> wbuf(static_cast<std::size_t>(byteLen) / sizeof(wchar_t) + 1u, L'\0');
                                const LONG got = immGetStr(himc, 0x0008u, wbuf.data(), static_cast<DWORD>(byteLen));
                                if (got > 0) utf8 = ConvertUtf16SliceToUtf8(wbuf.data(), static_cast<std::size_t>(got) / sizeof(wchar_t), &cpCount);
                            }
                            const LONG rawCursor = immGetStr(himc, 0x0080u, nullptr, 0u);
                            const auto caretCp = (rawCursor >= 0)
                                ? std::min<std::uint32_t>(static_cast<std::uint32_t>(rawCursor), static_cast<std::uint32_t>(cpCount))
                                : static_cast<std::uint32_t>(cpCount);
                            ime->OnCompositionUpdate(utf8, caretCp);
                            handled = true;
                        }
                        (void)immRel(hwnd, himc);
                        if (handled) {
                            osEventsTranslated_ += 1u;
                            const LPARAM remFlags = lParam & ~(0x0800L | 0x0008L);
                            return remFlags == 0 ? 0 : DefWindowProcW(hwnd, msg, wParam, remFlags);
                        }
                    }
                }
                break;
            case WM_IME_ENDCOMPOSITION:
                if (callbacks_.queryImeHost) {
                    if (ITextInputMethodHost* ime = callbacks_.queryImeHost()) {
                        ime->OnCompositionEnd("");
                        osEventsTranslated_ += 1u;
                    }
                }
                return 0;
            case WM_CHAR: {
                const auto u16 = static_cast<std::uint16_t>(wParam);
                if (u16 >= 0xD800u && u16 <= 0xDBFFu) {
                    pendingHighSurrogate_ = u16;
                    return 0;
                }
                if (u16 >= 0xDC00u && u16 <= 0xDFFFu) {
                    if (pendingHighSurrogate_ == 0u) return 0;
                    const std::uint32_t cp = 0x10000u +
                        ((static_cast<std::uint32_t>(pendingHighSurrogate_) - 0xD800u) << 10u) +
                        (static_cast<std::uint32_t>(u16) - 0xDC00u);
                    pendingHighSurrogate_ = 0u;
                    char utf8[4]{};
                    std::size_t len = 0u;
                    EncodeCodePointToUtf8(cp, utf8, len);
                    if (len > 0u) {
                        osEventsTranslated_ += 1u;
                        if (callbacks_.onTextInput) callbacks_.onTextInput(std::string_view(utf8, len));
                    }
                    return 0;
                }
                pendingHighSurrogate_ = 0u;
                if (u16 >= 0x20u && u16 != 0x7Fu) {
                    char utf8[4]{};
                    std::size_t len = 0u;
                    EncodeCodePointToUtf8(u16, utf8, len);
                    if (len > 0u) {
                        osEventsTranslated_ += 1u;
                        if (callbacks_.onTextInput) callbacks_.onTextInput(std::string_view(utf8, len));
                    }
                }
                return 0;
            }
            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    DisplaySurfaceConfig config_{};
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

    HWND hwnd_ = nullptr;
    HDC hdc_ = nullptr;
    HANDLE wakeEvent_ = nullptr;
    HMODULE immModule_ = nullptr;
    void* immGetContext_ = nullptr;
    void* immSetCompWindow_ = nullptr;
    void* immGetCompStringW_ = nullptr;
    void* immReleaseContext_ = nullptr;
    bool immProbed_ = false;
    std::uint16_t pendingHighSurrogate_ = 0u;
    std::uint8_t pressedMouseMask_ = 0u;
    bool windowShown_ = false;
    bool inSizeMove_ = false;
    std::chrono::steady_clock::time_point lastModalTick_{};
    std::unique_ptr<Win32AudioEngine> audio_;

    std::uint64_t osEventsTranslated_ = 0u;
    std::uint64_t wakeSignalCount_ = 0u;
    std::uint64_t idleSleepCount_ = 0u;
    mutable std::mutex clipboardMutex_;
    std::string clipboardFallback_;
};

} // namespace

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreateWin32Surface() {
    return std::make_unique<Win32DisplaySurface>();
}

} // namespace aero

#endif
