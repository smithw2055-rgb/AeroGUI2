#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "probe_visual_input.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "aero/visual/VisualInputRouter.hpp"
#include "aero/visual/VisualTree.hpp"

#if !__has_include("aero/visual/IView.hpp")
#error "MISSING_M3_HEADER: include/aero/visual/IView.hpp not yet implemented"
#else
#include "aero/visual/IView.hpp"
#endif

#if defined(AERO_PROBE_MODE_F19_INPUT_ROUTER)
static_assert(sizeof(aero::NativeInputEvent) <= 64, "NativeInputEvent must remain <= 64 bytes");
#endif

static std::string GetCaseArg(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--case") == 0) {
            return argv[i + 1];
        }
    }
    return {};
}

int main(int argc, char** argv) {
    const std::string cid = GetCaseArg(argc, argv);
    if (cid.empty()) {
        std::fprintf(stderr, "Missing --case <ID>\n");
        return 2;
    }

#if defined(AERO_PROBE_MODE_F13_IVIEW)
    if (cid == "T1-F13-01") {
        // Compile-time check: IView.hpp compiled under /GR- without HWND/GL/SwapChain
        return 0;
    }
    std::fprintf(stderr, "F13 runtime case %s awaits full IView runtime linkage\n", cid.c_str());
    return 1;
#elif defined(AERO_PROBE_MODE_F19_INPUT_ROUTER)
    // Verify upgraded VisualInputRouter symbols (M6):
    // InputDispatchResult, WantsMouseCapture(), HasTextInputFocus(), GamepadButton, pointerId
    aero::VisualInputRouter router;
    const bool capture = router.WantsMouseCapture();
    const bool textFocus = router.HasTextInputFocus();
    const aero::GamepadButton btn = aero::GamepadButton::Accept;
    aero::NativeInputEvent ev{};
    ev.pointerId = 1u;
    (void)capture;
    (void)textFocus;
    (void)btn;
    (void)ev;
    if (cid == "T2-F19-05") {
        return 0;
    }
    std::fprintf(stderr, "F19 case %s compiled, awaiting full M6 test dispatch implementation\n", cid.c_str());
    return 1;
#else
    std::fprintf(stderr, "Unknown probe mode for probe_visual_input.cpp\n");
    return 2;
#endif
}
