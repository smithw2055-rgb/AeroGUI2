#pragma once

#include <memory>
#include <string>

#include "aero/host/IDisplaySurface.hpp"

namespace aero {

class DisplaySurfaceFactory final {
public:
    DisplaySurfaceFactory() = delete;

    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreateDisplaySurface(
        const DisplaySurfaceConfig& config,
        const DisplaySurfaceCallbacks& callbacks,
        std::string* outDiagnostics = nullptr);

    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreateHeadlessSurface();
#if defined(_WIN32)
    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreateWin32Surface();
#endif
#if (defined(__linux__) || defined(__APPLE__)) && !defined(__EMSCRIPTEN__)
    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreatePosixSurface();
#endif
#if defined(__APPLE__) && !defined(__EMSCRIPTEN__)
    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreateCocoaSurface();
#endif
#if defined(__EMSCRIPTEN__)
    [[nodiscard]] static std::unique_ptr<IDisplaySurface> CreateEmscriptenSurface();
#endif
};

} // namespace aero
