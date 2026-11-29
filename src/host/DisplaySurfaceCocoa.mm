#if defined(__APPLE__) && !defined(__EMSCRIPTEN__)

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include "aero/host/DisplaySurfaceFactory.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>

@interface AeroCocoaWindowDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) std::atomic<bool>* closeRequestedPtr;
@property (nonatomic, assign) aero::DisplaySurfaceCallbacks* callbacksPtr;
@end

@implementation AeroCocoaWindowDelegate
- (BOOL)windowShouldClose:(NSWindow*)sender {
    (void)sender;
    if (self.closeRequestedPtr) {
        self.closeRequestedPtr->store(true, std::memory_order_release);
    }
    if (self.callbacksPtr && self.callbacksPtr->onCloseRequested) {
        self.callbacksPtr->onCloseRequested();
    }
    return YES;
}
- (void)windowDidResize:(NSNotification*)notification {
    NSWindow* win = (NSWindow*)[notification object];
    if (!win || !win.contentView) return;
    NSRect backing = [win.contentView convertRectToBacking:win.contentView.bounds];
    if (self.callbacksPtr && self.callbacksPtr->onResize) {
        self.callbacksPtr->onResize(
            static_cast<std::uint32_t>(std::max(1.0, backing.size.width)),
            static_cast<std::uint32_t>(std::max(1.0, backing.size.height)));
    }
}
@end

namespace aero {

namespace {

class CocoaDisplaySurface final : public IDisplaySurface {
public:
    CocoaDisplaySurface() = default;
    ~CocoaDisplaySurface() override { Shutdown(); }

    bool Initialize(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks) override {
        Shutdown();
        callbacks_ = callbacks;
        dpiScale_ = (config.dpiScale > 0.0f && std::isfinite(config.dpiScale))
            ? std::clamp(config.dpiScale, 0.25f, 8.0f)
            : 1.0f;
        logicalWidth_ = std::max<std::uint32_t>(1u, config.width);
        logicalHeight_ = std::max<std::uint32_t>(1u, config.height);
        width_ = logicalWidth_;
        height_ = logicalHeight_;
        closeRequested_.store(false, std::memory_order_release);
        wakeSignaled_.store(false, std::memory_order_release);

        @autoreleasepool {
            [NSApplication sharedApplication];
            NSRect rect = NSMakeRect(0, 0, logicalWidth_, logicalHeight_);
            NSWindowStyleMask style = NSWindowStyleMaskTitled |
                                      NSWindowStyleMaskClosable |
                                      NSWindowStyleMaskMiniaturizable |
                                      NSWindowStyleMaskResizable;
            window_ = [[NSWindow alloc] initWithContentRect:rect
                                                  styleMask:style
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
            if (!window_) {
                diagnostics_ = "CocoaDisplaySurface failed to create NSWindow.";
                return false;
            }
            if (!config.title.empty()) {
                [window_ setTitle:[NSString stringWithUTF8String:config.title.c_str()]];
            }
            view_ = [[NSView alloc] initWithFrame:rect];
            metalLayer_ = [CAMetalLayer layer];
            metalLayer_.contentsScale = dpiScale_;
            metalLayer_.drawableSize = CGSizeMake(width_, height_);
            [view_ setWantsLayer:YES];
            [view_ setLayer:metalLayer_];
            [window_ setContentView:view_];

            delegate_ = [[AeroCocoaWindowDelegate alloc] init];
            delegate_.closeRequestedPtr = &closeRequested_;
            delegate_.callbacksPtr = &callbacks_;
            [window_ setDelegate:delegate_];
        }

        initialized_ = true;
        diagnostics_ = "Cocoa NSWindow + CAMetalLayer display surface initialized.";
        return true;
    }

    void Shutdown() noexcept override {
        @autoreleasepool {
            if (window_) {
                [window_ setDelegate:nil];
                [window_ close];
                window_ = nil;
            }
            delegate_ = nil;
            view_ = nil;
            metalLayer_ = nil;
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    DisplaySurfaceKind Kind() const noexcept override { return DisplaySurfaceKind::Cocoa; }

    NativeSurfaceHandle NativeHandle() const noexcept override {
        NativeSurfaceHandle h{};
        h.kind = DisplaySurfaceKind::Cocoa;
        h.windowHandle = (__bridge void*)view_;
        h.displayHandle = (__bridge void*)metalLayer_;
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
        @autoreleasepool {
            if (window_ && ![window_ isVisible]) {
                [window_ makeKeyAndOrderFront:nil];
            }
        }
    }

    void SetTitle(std::string_view title) override {
        @autoreleasepool {
            if (window_ && !title.empty()) {
                const std::string t(title);
                [window_ setTitle:[NSString stringWithUTF8String:t.c_str()]];
            }
        }
    }

    void Wake() noexcept override {
        if (!wakeSignaled_.exchange(true, std::memory_order_acq_rel)) {
            wakeSignalCount_ += 1u;
        }
    }

    bool PumpEvents(std::int32_t maxWaitMs, bool canSleepIdle, bool* outSleptIdle) override {
        if (outSleptIdle) *outSleptIdle = false;
        if (wakeSignaled_.exchange(false, std::memory_order_acq_rel)) {
            return true;
        }
        bool hadEvents = false;
        @autoreleasepool {
            NSDate* until = (canSleepIdle && maxWaitMs > 0)
                ? [NSDate dateWithTimeIntervalSinceNow:static_cast<double>(maxWaitMs) / 1000.0]
                : [NSDate distantPast];
            if (canSleepIdle && maxWaitMs > 0) {
                idleSleepCount_ += 1u;
                if (outSleptIdle) *outSleptIdle = true;
            }
            while (NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                    untilDate:until
                                                       inMode:NSDefaultRunLoopMode
                                                      dequeue:YES]) {
                [NSApp sendEvent:ev];
                osEventsTranslated_ += 1u;
                hadEvents = true;
                until = [NSDate distantPast];
            }
        }
        return hadEvents;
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

    std::uint64_t OsEventsTranslated() const noexcept override { return osEventsTranslated_; }
    std::uint64_t WakeSignalCount() const noexcept override { return wakeSignalCount_; }
    std::uint64_t IdleSleepCount() const noexcept override { return idleSleepCount_; }

private:
    DisplaySurfaceCallbacks callbacks_{};
    NSWindow* window_ = nil;
    NSView* view_ = nil;
    CAMetalLayer* metalLayer_ = nil;
    AeroCocoaWindowDelegate* delegate_ = nil;
    std::string diagnostics_;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    std::uint32_t logicalWidth_ = 1280u;
    std::uint32_t logicalHeight_ = 720u;
    float dpiScale_ = 1.0f;
    bool initialized_ = false;
    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> wakeSignaled_{false};
    std::uint64_t osEventsTranslated_ = 0u;
    std::uint64_t wakeSignalCount_ = 0u;
    std::uint64_t idleSleepCount_ = 0u;
    mutable std::mutex clipboardMutex_;
    std::string clipboardText_;
};

} // namespace

std::unique_ptr<IDisplaySurface> DisplaySurfaceFactory::CreateCocoaSurface() {
    return std::make_unique<CocoaDisplaySurface>();
}

} // namespace aero

#endif
