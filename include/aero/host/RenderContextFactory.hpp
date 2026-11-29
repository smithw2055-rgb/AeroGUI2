#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "aero/host/IRenderContext.hpp"

namespace aero {

class RenderContextFactory final {
public:
    using BackendFactoryFn = std::function<std::unique_ptr<IRenderContext>()>;

    RenderContextFactory() = delete;

    // Register or override a backend factory (used by M3 GL/WebGL2/SW and extensible for M4/M5 backends)
    static void RegisterBackend(RequestedBackend backend, BackendFactoryFn factory);
    [[nodiscard]] static bool IsBackendRegistered(RequestedBackend backend);
    [[nodiscard]] static std::vector<RequestedBackend> AutoProbeOrder(bool preferSoftware = false);

    // Resolves `--backend auto` via platform probe order, or strictly constructs the requested backend.
    // Explicit unregistered or uninitializable backends fail clearly (returns nullptr + diagnostic).
    [[nodiscard]] static std::unique_ptr<IRenderContext> CreateRenderContext(
        const RenderContextConfig& config,
        std::string* outDiagnostics = nullptr);
};

} // namespace aero
