#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "probe_gamepack_bridge.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

// NOTE: NEVER #include "realscript/game/ResourceHandle.h" directly under /GR-
// (ResourceHandle.h uses std::dynamic_pointer_cast which triggers MSVC C2280 with /GR-).

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/VisualTree.hpp"
#include "realscript/AbiGovernance.h"
#if !defined(AERO_PROBE_MODE_F21_UIDATABUS)
#include "realscript/game/GameProductization.h"
#include "realscript/game/GameplayScripting.h"
#include "realscript/hot_reload/HotReload.h"
#endif

#if defined(AERO_PROBE_MODE_F21_BRIDGE) || defined(AERO_PROBE_MODE_F21_MODHOST) || \
    defined(AERO_PROBE_MODE_F21_UIDATABUS)
#if !__has_include("aero/bridge/GamePackBridge.hpp")
#error "MISSING_M6_HEADER: include/aero/bridge/GamePackBridge.hpp not yet implemented"
#else
#include "aero/bridge/GamePackBridge.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F21_UIDATABUS)
#if !__has_include("aero/bridge/UiDataBus.hpp")
#error "MISSING_M6_HEADER: include/aero/bridge/UiDataBus.hpp not yet implemented"
#else
#include "aero/bridge/UiDataBus.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F21_MODHOST)
#if !__has_include("realscript/plugin/ModHost.h")
#error "MISSING_SDK_HEADER: realscript/plugin/ModHost.h not present"
#else
#include "realscript/plugin/ModHost.h"
#endif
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

#if defined(AERO_PROBE_MODE_F21_EXISTING_DUAL_DOMAIN)
    aero::ExecutionDomainContext ctx;
    const auto manifest = realscript::currentAbiContractManifest();
    realscript::game::GameplayHost host(60u);
    const std::uint64_t h0 = host.stableHash();
    aero::VisualWorld world(&ctx.nativeHandles(), nullptr, &ctx.uiHeap());
    const std::uint64_t h1 = host.stableHash();
    if (!manifest.hasValidDigest() || h0 != h1) {
        std::fprintf(stderr, "Dual-domain / ABI sanity check failed\n");
        return 1;
    }
    std::printf("Existing dual-domain + RealScript::GameRuntime /GR- link OK (AbiDigest valid)\n");
    return 0;
#else
    std::fprintf(stderr, "GamePackBridge case %s awaits M6 bridge implementation\n", cid.c_str());
    return 1;
#endif
}
