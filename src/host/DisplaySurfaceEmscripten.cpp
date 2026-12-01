#if defined(__EMSCRIPTEN__)

#include "aero/host/DisplaySurfaceFactory.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

namespace aero {

namespace {

[[nodiscard]] std::uint8_t ExtractModifiers(
    EM_BOOL shiftKey,
    EM_BOOL ctrlKey,
    EM_BOOL altKey) noexcept {
    std::uint8_t mods = KeyMod_None;
    if (shiftKey) mods |= KeyMod_Shift;
    if (ctrlKey) mods |= KeyMod_Ctrl;
    if (altKey) mods |= KeyMod_Alt;
    return mods;
}

[[nodiscard]] PointerButton TranslateMouseButton(unsigned short button) noexcept {
    switch (button) {
        case 1: return PointerButton::Middle;
        case 2: return PointerButton::Right;
        case 0:
        default:
            return PointerButton::Left;
    }
}

[[nodiscard]] KeyCode TranslateDomKey(const EmscriptenKeyboardEvent* e) noexcept {
    if (!e) return KeyCode::None;
    const std::string_view code(e->code);
    const std::string_view key(e->key);

    if (code == "Tab" || key == "Tab") return KeyCode::Tab;
    if (code == "Enter" || code == "NumpadEnter" || key == "Enter") return KeyCode::Enter;
    if (code == "Space" || key == " ") return KeyCode::Space;
    if (code == "Escape" || key == "Escape") return KeyCode::Escape;
    if (code == "Backspace" || key == "Backspace") return KeyCode::Backspace;
    if (code == "Delete" || key == "Delete") return KeyCode::Delete;
    if (code == "ArrowLeft" || key == "ArrowLeft") return KeyCode::Left;
    if (code == "ArrowRight" || key == "ArrowRight") return KeyCode::Right;
    if (code == "ArrowUp" || key == "ArrowUp") return KeyCode::Up;
    if (code == "ArrowDown" || key == "ArrowDown") return KeyCode::Down;
    if (code == "Home" || key == "Home") return KeyCode::Home;
    if (code == "End" || key == "End") return KeyCode::End;
    if (code == "PageUp" || key == "PageUp") return KeyCode::PageUp;
    if (code == "PageDown" || key == "PageDown") return KeyCode::PageDown;

    if (code.size() == 4u && code.rfind("Key", 0u) == 0u) {
        const char ch = code[3];
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::A) + static_cast<std::uint16_t>(ch - 'A'));
        }
    }
    if (code.size() == 6u && code.rfind("Digit", 0u) == 0u) {
        const char ch = code[5];
        if (ch >= '0' && ch <= '9') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::D0) + static_cast<std::uint16_t>(ch - '0'));
        }
    }
    if (code.size() >= 2u && code[0] == 'F') {
        if (code.size() == 2u && code[1] >= '1' && code[1] <= '9') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::F1) + static_cast<std::uint16_t>(code[1] - '1'));
        }
        if (code == "F10") return KeyCode::F10;
        if (code == "F11") return KeyCode::F11;
        if (code == "F12") return KeyCode::F12;
    }

    if (key.size() == 1u) {
        const char ch = key[0];
        if (ch >= 'a' && ch <= 'z') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::A) + static_cast<std::uint16_t>(ch - 'a'));
        }
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::A) + static_cast<std::uint16_t>(ch - 'A'));
        }
        if (ch >= '0' && ch <= '9') {
            return static_cast<KeyCode>(static_cast<std::uint16_t>(KeyCode::D0) + static_cast<std::uint16_t>(ch - '0'));
        }
    }
    return KeyCode::None;
}

[[nodiscard]] bool IsPrintableUtf8Key(std::string_view key) noexcept {
    if (key.empty() || key.size() > 4u) {
        return false;
    }
    const auto b0 = static_cast<unsigned char>(key[0]);
    if (b0 < 0x20u || b0 == 0x7Fu) {
        return false;
    }
    if (key.size() == 1u) {
        return true;
    }
    // Single multi-byte UTF-8 codepoint (2..4 bytes); named DOM keys are multi-char ASCII (e.g. "Enter", "Shift")
    if ((b0 & 0xE0u) == 0xC0u) return key.size() == 2u;
    if ((b0 & 0xF0u) == 0xE0u) return key.size() == 3u;
    if ((b0 & 0xF8u) == 0xF0u) return key.size() == 4u;
    return false;
}

class EmscriptenDisplaySurface final : public IDisplaySurface {
public:
    EmscriptenDisplaySurface() = default;
    ~EmscriptenDisplaySurface() override { Shutdown(); }

    bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) override {
        Shutdown();
        callbacks_ = callbacks;
        title_ = config.title;
        canvasSelector_ = config.canvasSelector.empty() ? "#canvas" : config.canvasSelector;
        enableHighDpi_ = config.enableHighDpi;
        explicitDpiOverride_ = (config.dpiScale > 0.0f && std::isfinite(config.dpiScale))
            ? std::clamp(config.dpiScale, 0.25f, 8.0f)
            : 0.0f;

        if (explicitDpiOverride_ > 0.0f) {
            dpiScale_ = explicitDpiOverride_;
        } else if (enableHighDpi_) {
            const double dpr = emscripten_get_device_pixel_ratio();
            dpiScale_ = (std::isfinite(dpr) && dpr > 0.0)
                ? std::clamp(static_cast<float>(dpr), 0.25f, 8.0f)
                : 1.0f;
        } else {
            dpiScale_ = 1.0f;
        }

        double cssW = 0.0;
        double cssH = 0.0;
        const bool hasCssSize =
            (emscripten_get_element_css_size(canvasSelector_.c_str(), &cssW, &cssH) == EMSCRIPTEN_RESULT_SUCCESS) &&
            cssW >= 1.0 && cssH >= 1.0;

        if (config.width > 0u && config.height > 0u) {
            logicalWidth_ = config.width;
            logicalHeight_ = config.height;
        } else if (hasCssSize) {
            logicalWidth_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(cssW)));
            logicalHeight_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(cssH)));
        } else {
            logicalWidth_ = 1280u;
            logicalHeight_ = 720u;
        }

        width_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalWidth_ * dpiScale_)));
        height_ = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logicalHeight_ * dpiScale_)));

        const EMSCRIPTEN_RESULT setRes = emscripten_set_canvas_element_size(
            canvasSelector_.c_str(),
            static_cast<int>(width_),
            static_cast<int>(height_));
        if (setRes != EMSCRIPTEN_RESULT_SUCCESS) {
            diagnostics_ = "EmscriptenDisplaySurface: canvas element '" + canvasSelector_ + "' not found.";
            return false;
        }
        (void)emscripten_set_element_css_size(
            canvasSelector_.c_str(),
            static_cast<double>(logicalWidth_),
            static_cast<double>(logicalHeight_));

        if (!title_.empty()) {
            emscripten_set_window_title(title_.c_str());
        }

        closeRequested_.store(false, std::memory_order_release);
        wakeSignaled_.store(false, std::memory_order_release);

        RegisterCallbacks();
        initialized_ = true;
        diagnostics_ = "Emscripten HTML5 Canvas display surface initialized (" + canvasSelector_ + ").";
        return true;
    }

    void Shutdown() noexcept override {
        if (callbacksRegistered_) {
            UnregisterCallbacks();
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    DisplaySurfaceKind Kind() const noexcept override { return DisplaySurfaceKind::Emscripten; }

    NativeSurfaceHandle NativeHandle() const noexcept override {
        NativeSurfaceHandle h{};
        h.kind = DisplaySurfaceKind::Emscripten;
        h.canvasSelector = canvasSelector_.c_str();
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
        title_.assign(title);
        if (!title_.empty()) {
            emscripten_set_window_title(title_.c_str());
        }
    }

    void Wake() noexcept override {
        if (!wakeSignaled_.exchange(true, std::memory_order_acq_rel)) {
            wakeSignalCount_ += 1u;
        }
    }

    bool PumpEvents(
        std::int32_t,
        bool canSleepIdle,
        bool* outSleptIdle) override {
        // Browser event delivery is asynchronous via DOM callbacks; never block on main thread.
        if (outSleptIdle) {
            *outSleptIdle = false;
        }
        if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
            return true;
        }
        if (canSleepIdle) {
            idleSleepCount_ += 1u;
        }
        return false;
    }

    std::string GetClipboardText() const override { return clipboardText_; }
    void SetClipboardText(std::string_view text) override { clipboardText_.assign(text); }
    void SyncImeCaretRect(Rect, bool) noexcept override {}
    void PlaySoundFile(std::string_view, float) noexcept override {}
    void PresentSoftwareRgba8(std::uint32_t, std::uint32_t, const std::uint8_t*) noexcept override {}

    std::uint64_t OsEventsTranslated() const noexcept override { return osEventsTranslated_; }
    std::uint64_t WakeSignalCount() const noexcept override { return wakeSignalCount_; }
    std::uint64_t IdleSleepCount() const noexcept override { return idleSleepCount_; }

private:
    void RegisterCallbacks() noexcept {
        const char* sel = canvasSelector_.c_str();
        (void)emscripten_set_mousemove_callback(sel, this, EM_FALSE, &HandleMouseMove);
        (void)emscripten_set_mousedown_callback(sel, this, EM_FALSE, &HandleMouseDown);
        (void)emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &HandleMouseUp);
        (void)emscripten_set_wheel_callback(sel, this, EM_FALSE, &HandleWheel);
        (void)emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &HandleKeyDown);
        (void)emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &HandleKeyUp);
        (void)emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &HandleBlur);
        (void)emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, EM_FALSE, &HandleResize);
        callbacksRegistered_ = true;
    }

    void UnregisterCallbacks() noexcept {
        const char* sel = canvasSelector_.c_str();
        (void)emscripten_set_mousemove_callback(sel, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_mousedown_callback(sel, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_wheel_callback(sel, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr);
        (void)emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr);
        callbacksRegistered_ = false;
    }

    void ComputeCanvasPhysicalCoords(const EmscriptenMouseEvent* e, float& outX, float& outY) const noexcept {
        double cssW = 0.0;
        double cssH = 0.0;
        if (emscripten_get_element_css_size(canvasSelector_.c_str(), &cssW, &cssH) == EMSCRIPTEN_RESULT_SUCCESS &&
            cssW > 0.0 && cssH > 0.0) {
            const double scaleX = static_cast<double>(width_) / cssW;
            const double scaleY = static_cast<double>(height_) / cssH;
            outX = static_cast<float>(static_cast<double>(e->targetX) * scaleX);
            outY = static_cast<float>(static_cast<double>(e->targetY) * scaleY);
        } else {
            outX = static_cast<float>(e->targetX) * dpiScale_;
            outY = static_cast<float>(e->targetY) * dpiScale_;
        }
    }

    static EM_BOOL HandleMouseMove(int, const EmscriptenMouseEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e) return EM_FALSE;
        float px = 0.0f;
        float py = 0.0f;
        self->ComputeCanvasPhysicalCoords(e, px, py);
        self->lastPointerX_ = px;
        self->lastPointerY_ = py;
        self->osEventsTranslated_ += 1u;
        if (self->callbacks_.onMouseMove) {
            self->callbacks_.onMouseMove(px, py, ExtractModifiers(e->shiftKey, e->ctrlKey, e->altKey));
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleMouseDown(int, const EmscriptenMouseEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e) return EM_FALSE;
        float px = 0.0f;
        float py = 0.0f;
        self->ComputeCanvasPhysicalCoords(e, px, py);
        self->lastPointerX_ = px;
        self->lastPointerY_ = py;
        self->pointerDown_ = true;
        self->osEventsTranslated_ += 1u;
        if (self->callbacks_.onMouseButton) {
            self->callbacks_.onMouseButton(
                px, py, TranslateMouseButton(e->button), true,
                ExtractModifiers(e->shiftKey, e->ctrlKey, e->altKey));
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleMouseUp(int, const EmscriptenMouseEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e || !self->pointerDown_) return EM_FALSE;
        self->pointerDown_ = false;
        self->osEventsTranslated_ += 1u;
        if (self->callbacks_.onMouseButton) {
            self->callbacks_.onMouseButton(
                self->lastPointerX_, self->lastPointerY_,
                TranslateMouseButton(e->button), false,
                ExtractModifiers(e->shiftKey, e->ctrlKey, e->altKey));
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleWheel(int, const EmscriptenWheelEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e) return EM_FALSE;
        float px = 0.0f;
        float py = 0.0f;
        self->ComputeCanvasPhysicalCoords(&e->mouse, px, py);
        float mult = 1.0f;
        if (e->deltaMode == DOM_DELTA_LINE) mult = 40.0f;
        else if (e->deltaMode == DOM_DELTA_PAGE) mult = 320.0f;
        // Negate DOM deltaY so positive scroll delta means scroll up (matching Win32 WM_MOUSEWHEEL convention)
        const float dx = static_cast<float>(-e->deltaX) * mult;
        const float dy = static_cast<float>(-e->deltaY) * mult;
        self->osEventsTranslated_ += 1u;
        if (self->callbacks_.onMouseWheel) {
            self->callbacks_.onMouseWheel(
                px, py, dx, dy,
                ExtractModifiers(e->mouse.shiftKey, e->mouse.ctrlKey, e->mouse.altKey));
        }
        return EM_TRUE;
    }

    static EM_BOOL HandleKeyDown(int, const EmscriptenKeyboardEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e) return EM_FALSE;
        const std::uint8_t mods = ExtractModifiers(e->shiftKey, e->ctrlKey, e->altKey);
        const KeyCode kc = TranslateDomKey(e);
        self->osEventsTranslated_ += 1u;
        if (kc != KeyCode::None && self->callbacks_.onKey) {
            self->callbacks_.onKey(kc, true, mods);
        }
        if (!e->ctrlKey && !e->altKey && !e->metaKey && self->callbacks_.onTextInput) {
            const std::string_view keyStr(e->key);
            if (IsPrintableUtf8Key(keyStr)) {
                self->callbacks_.onTextInput(keyStr);
            }
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleKeyUp(int, const EmscriptenKeyboardEvent* e, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_ || !e) return EM_FALSE;
        const KeyCode kc = TranslateDomKey(e);
        if (kc != KeyCode::None) {
            self->osEventsTranslated_ += 1u;
            if (self->callbacks_.onKey) {
                self->callbacks_.onKey(kc, false, ExtractModifiers(e->shiftKey, e->ctrlKey, e->altKey));
            }
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleBlur(int, const EmscriptenFocusEvent*, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_) return EM_FALSE;
        self->pointerDown_ = false;
        if (self->callbacks_.onCaptureLost) {
            self->callbacks_.onCaptureLost();
        }
        return EM_FALSE;
    }

    static EM_BOOL HandleResize(int, const EmscriptenUiEvent*, void* ud) {
        auto* self = static_cast<EmscriptenDisplaySurface*>(ud);
        if (!self || !self->initialized_) return EM_FALSE;
        double cssW = 0.0;
        double cssH = 0.0;
        if (emscripten_get_element_css_size(self->canvasSelector_.c_str(), &cssW, &cssH) != EMSCRIPTEN_RESULT_SUCCESS ||
            cssW < 1.0 || cssH < 1.0) {
            return EM_FALSE;
        }
        float newDpi = self->dpiScale_;
        if (self->explicitDpiOverride_ <= 0.0f && self->enableHighDpi_) {
            const double dpr = emscripten_get_device_pixel_ratio();
            if (std::isfinite(dpr) && dpr > 0.0) {
                newDpi = std::clamp(static_cast<float>(dpr), 0.25f, 8.0f);
            }
        }
        const std::uint32_t newLogW = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(cssW)));
        const std::uint32_t newLogH = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(cssH)));
        const std::uint32_t newPhysW = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(newLogW * newDpi)));
        const std::uint32_t newPhysH = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(newLogH * newDpi)));

        const bool dpiChanged = std::fabs(newDpi - self->dpiScale_) > 1e-4f;
        const bool sizeChanged = (newPhysW != self->width_ || newPhysH != self->height_);
        if (!dpiChanged && !sizeChanged) {
            return EM_FALSE;
        }

        self->dpiScale_ = newDpi;
        self->logicalWidth_ = newLogW;
        self->logicalHeight_ = newLogH;
        self->width_ = newPhysW;
        self->height_ = newPhysH;
        (void)emscripten_set_canvas_element_size(
            self->canvasSelector_.c_str(),
            static_cast<int>(self->width_),
            static_cast<int>(self->height_));

        self->osEventsTranslated_ += 1u;
        if (dpiChanged && self->callbacks_.onDpiChanged) {
            self->callbacks_.onDpiChanged(self->dpiScale_);
        }
        if (sizeChanged && self->callbacks_.onResize) {
            self->callbacks_.onResize(self->width_, self->height_);
        }
        return EM_FALSE;
    }

    DisplaySurfaceCallbacks callbacks_{};
    std::string title_;
    std::string canvasSelector_ = "#canvas";
    std::string diagnostics_;
    std::string clipboardText_;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    std::uint32_t logicalWidth_ = 1280u;
    std::uint32_t logicalHeight_ = 720u;
    float dpiScale_ = 1.0f;
    float explicitDpiOverride_ = 0.0f;
    bool enableHighDpi_ = false;
    bool initialized_ = false;
    bool callbacksRegistered_ = false;
    bool pointerDown_ = false;
    float lastPointerX_ = 0.0f;
    float lastPointerY_ = 0.0f;
    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> wakeSignaled_{false};
    std::uint64_t osEventsTranslated_ = 0u;
    std::uint64_t wakeSignalCount_ = 0u;
    std::uint64_t idleSleepCount_ = 0u;
};

} // namespace

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreateEmscriptenSurface() {
    return std::make_unique<EmscriptenDisplaySurface>();
}

} // namespace aero

#endif
