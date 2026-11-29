#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "probe_host_backends.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <cstdio>
#include <cstring>
#include <string>

#include "aero/render/RenderDevice.hpp"

#if defined(AERO_PROBE_MODE_F12_RHI_GL)
#if !__has_include("aero/render/rhi/GlRenderDevice.hpp")
#error "MISSING_M3_HEADER: include/aero/render/rhi/GlRenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/GlRenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F14_HOST_SPLIT)
#if !__has_include("aero/host/IDisplaySurface.hpp") || !__has_include("aero/host/IRenderContext.hpp")
#error "MISSING_M3_HEADER: include/aero/host/IDisplaySurface.hpp or IRenderContext.hpp not yet implemented"
#else
#include "aero/host/IDisplaySurface.hpp"
#include "aero/host/IRenderContext.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F15_RHI_D3D11)
#if !__has_include("aero/render/rhi/D3D11RenderDevice.hpp")
#error "MISSING_M4_HEADER: include/aero/render/rhi/D3D11RenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/D3D11RenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F16_RHI_D3D12) || defined(AERO_PROBE_MODE_T4_D3D12_DEBUG_STRESS)
#if !__has_include("aero/render/rhi/D3D12RenderDevice.hpp")
#error "MISSING_M4_HEADER: include/aero/render/rhi/D3D12RenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F17_RHI_VK) || defined(AERO_PROBE_MODE_T4_VK_DUAL_PATH)
#if !__has_include("aero/render/rhi/VulkanRenderDevice.hpp")
#error "MISSING_M5_HEADER: include/aero/render/rhi/VulkanRenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/VulkanRenderDevice.hpp"
#endif
#endif

#if defined(AERO_PROBE_MODE_F18_RHI_METAL_WGPU)
#if defined(__APPLE__)
#if !__has_include("aero/render/rhi/MetalRenderDevice.hpp")
#error "MISSING_M5_HEADER: include/aero/render/rhi/MetalRenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/MetalRenderDevice.hpp"
#endif
#else
#if !__has_include("aero/render/rhi/WebGpuRenderDevice.hpp")
#error "MISSING_M5_HEADER: include/aero/render/rhi/WebGpuRenderDevice.hpp not yet implemented"
#else
#include "aero/render/rhi/WebGpuRenderDevice.hpp"
#endif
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

#if defined(AERO_PROBE_MODE_F14_HOST_SPLIT)
    if (cid == "T1-F14-01") {
        // Headers IDisplaySurface.hpp + IRenderContext.hpp compiled cleanly under /GR-
        return 0;
    }
#endif

    std::fprintf(stderr, "Host/backend case %s compiled, awaiting runtime RHI verification\n", cid.c_str());
    return 1;
}
