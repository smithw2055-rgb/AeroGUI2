#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

#include "aero/app/AeroAppHost.hpp"
#include "aero/host/IRenderContext.hpp"
#if defined(AERO_HAS_MOTION_EXTENSION)
#include "aero/motion/MotionVisualExtension.hpp"
#endif

namespace {

std::unique_ptr<aero::AeroAppHost> gHost;
std::string gLastError;
std::string gStatusJson;
std::string gCanvasSelector = "#canvas";
bool gForceNextRender = false;

std::string EscapeJsonString(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8u);
    for (char c : input) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20u) {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
std::uint8_t* aero_wasm_alloc(std::uint32_t size) {
    if (size == 0u) {
        return nullptr;
    }
    return static_cast<std::uint8_t*>(std::malloc(size));
}

EMSCRIPTEN_KEEPALIVE
void aero_wasm_free(std::uint8_t* ptr) {
    std::free(ptr);
}

EMSCRIPTEN_KEEPALIVE
void aero_wasm_unload() {
    if (gHost) {
        gHost->Shutdown();
        gHost.reset();
    }
    gForceNextRender = false;
}

EMSCRIPTEN_KEEPALIVE
int aero_wasm_load_sample(
    const std::uint8_t* arbcData,
    std::uint32_t arbcSize,
    std::uint32_t logicalWidth,
    std::uint32_t logicalHeight,
    float dpiScale,
    const char* canvasSelector) {
    aero_wasm_unload();
    gLastError.clear();
#if defined(AERO_HAS_MOTION_EXTENSION)
    aero::motion::RegisterMotionExtension();
#endif

    if (!arbcData || arbcSize == 0u) {
        gLastError = "aero_wasm_load_sample: empty ARBC payload.";
        return 0;
    }

    const std::uint32_t w = std::max<std::uint32_t>(1u, logicalWidth);
    const std::uint32_t h = std::max<std::uint32_t>(1u, logicalHeight);
    const float dpr = (std::isfinite(dpiScale) && dpiScale > 0.0f)
        ? std::clamp(dpiScale, 0.25f, 4.0f)
        : 1.0f;
    gCanvasSelector = (canvasSelector && canvasSelector[0] != '\0') ? canvasSelector : "#canvas";

    aero::AeroAppHostConfig cfg{};
    cfg.viewportWidth = w;
    cfg.viewportHeight = h;
    cfg.headless = false;
    cfg.preferSoftwareRasterizer = false;
    cfg.enableHighDpi = (dpr > 1.01f);
    cfg.dpiScale = dpr;
    cfg.windowTitle = "AeroGUI WebGL2 Sample Runner";
    cfg.canvasSelector = gCanvasSelector;
    cfg.requestedBackend = aero::RequestedBackend::WebGL2;

    auto host = std::make_unique<aero::AeroAppHost>(cfg);
    if (!host->InitializeRuntime()) {
        gLastError = host->LastError().empty()
            ? "AeroAppHost::InitializeRuntime failed."
            : host->LastError();
        return 0;
    }

    if (!host->LoadProgramImageBytes(arbcData, static_cast<std::size_t>(arbcSize))) {
        gLastError = host->LastError().empty()
            ? "AeroAppHost::LoadProgramImageBytes failed."
            : host->LastError();
        host->Shutdown();
        return 0;
    }

    host->StepFrame(0.0f, true);
    gHost = std::move(host);
    gForceNextRender = false;
    return 1;
}

EMSCRIPTEN_KEEPALIVE
int aero_wasm_mount_pack(
    const std::uint8_t* arpkData,
    std::uint32_t arpkSize,
    const char* assemblyAlias,
    int isPrimary) {
    if (!gHost || !arpkData || arpkSize == 0u) {
        gLastError = "aero_wasm_mount_pack: host not initialized or empty ARPK payload.";
        return 0;
    }
    const std::string_view alias = (assemblyAlias && assemblyAlias[0] != '\0')
        ? std::string_view(assemblyAlias)
        : std::string_view{};
    if (!gHost->MountResourcePackMemory(arpkData, static_cast<std::size_t>(arpkSize), alias, isPrimary != 0)) {
        gLastError = gHost->LastError();
        return 0;
    }
    gForceNextRender = true;
    return 1;
}

EMSCRIPTEN_KEEPALIVE
int aero_wasm_step_frame(float dtSeconds, int forceRender) {
    if (!gHost || gHost->IsCloseRequested()) {
        return 0;
    }
    const bool force = (forceRender != 0) || gForceNextRender;
    const bool needsWork = force ||
        gHost->World().HasAnyDirty() ||
        gHost->AnimEngine().HasActiveAnimations() ||
        gHost->InputRouter().HasPendingEvents() ||
        gHost->WindowHost().NeedsPresent() ||
        !gHost->DesktopHost().CanSleepIdle();

    if (!needsWork) {
        gHost->ServiceIdleUiGc();
        return 0;
    }

    const float dt = std::isfinite(dtSeconds)
        ? std::clamp(dtSeconds, 0.0f, 0.1f)
        : 0.016f;
    gForceNextRender = false;
    gHost->StepFrame(dt, force);
    return 1;
}

EMSCRIPTEN_KEEPALIVE
void aero_wasm_resize(std::uint32_t logicalWidth, std::uint32_t logicalHeight, float dpiScale) {
    if (!gHost) {
        return;
    }
    const std::uint32_t logW = std::max<std::uint32_t>(1u, logicalWidth);
    const std::uint32_t logH = std::max<std::uint32_t>(1u, logicalHeight);
    const float dpr = (std::isfinite(dpiScale) && dpiScale > 0.0f)
        ? std::clamp(dpiScale, 0.25f, 4.0f)
        : 1.0f;
    const std::uint32_t physW = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logW * dpr)));
    const std::uint32_t physH = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(logH * dpr)));

    (void)emscripten_set_canvas_element_size(
        gCanvasSelector.c_str(),
        static_cast<int>(physW),
        static_cast<int>(physH));
    (void)emscripten_set_element_css_size(
        gCanvasSelector.c_str(),
        static_cast<double>(logW),
        static_cast<double>(logH));

    gHost->WindowHost().UpdateDpiScale(dpr);
    gHost->WindowHost().OnPlatformResize(physW, physH);
    gForceNextRender = true;
}

EMSCRIPTEN_KEEPALIVE
const char* aero_wasm_last_error() {
    return gLastError.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* aero_wasm_status_json() {
    if (!gHost) {
        gStatusJson = "{\"loaded\":false,\"lastError\":\"" + EscapeJsonString(gLastError) + "\"}";
        return gStatusJson.c_str();
    }
    const auto& win = gHost->WindowHost();
    const auto& tel = win.Telemetry();
    const bool idle = gHost->DesktopHost().CanSleepIdle() &&
                      !gHost->AnimEngine().HasActiveAnimations() &&
                      !gHost->World().HasAnyDirty() &&
                      !gHost->InputRouter().HasPendingEvents();
    char buf[768];
    std::snprintf(
        buf,
        sizeof(buf),
        "{\"loaded\":true,\"backend\":\"%s\",\"mode\":\"%s\",\"framesRendered\":%llu,"
        "\"visualNodes\":%zu,\"renderNodes\":%zu,\"width\":%u,\"height\":%u,"
        "\"logicalWidth\":%u,\"logicalHeight\":%u,\"dpiScale\":%.3f,"
        "\"osEvents\":%llu,\"idle\":%s,\"lastError\":\"%s\"}",
        EscapeJsonString(gHost->ActiveBackendName()).c_str(),
        EscapeJsonString(win.ModeName()).c_str(),
        static_cast<unsigned long long>(tel.framesRendered),
        gHost->World().LiveNodeCount(),
        gHost->RenderTree().NodeCount(),
        win.Width(),
        win.Height(),
        win.LogicalWidth(),
        win.LogicalHeight(),
        static_cast<double>(win.DpiScale()),
        static_cast<unsigned long long>(tel.osEventsTranslated),
        idle ? "true" : "false",
        EscapeJsonString(gLastError.empty() ? std::string_view(gHost->LastError()) : std::string_view(gLastError)).c_str());
    gStatusJson = buf;
    return gStatusJson.c_str();
}

} // extern "C"

int main() {
    // Lifecycle is driven explicitly by JS via aero_wasm_load_sample / aero_wasm_step_frame.
    return 0;
}
