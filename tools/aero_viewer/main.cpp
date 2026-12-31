#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "aero/app/AeroAppHost.hpp"
#if defined(AERO_HAS_MOTION_EXTENSION)
#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/MotionVisualExtension.hpp"
#endif
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "realscript/tooling/Json.h"
#include "aero/app/AppBootstrap.hpp"
#include "aero/app/StartupProfile.hpp"
#include "aero/core/StringUtils.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"

namespace {
#if defined(AERO_HAS_MOTION_EXTENSION)
#include "MotionBundle.inl"
#endif

void PrintUsage() {
    std::printf(
        "aero-viewer v3.0 - AeroGUI 3.0 Sample & Composition Viewer\n"
        "Usage:\n"
        "  aero-viewer [options] --dir <sample_dir>                     (Directory mode)\n"
        "  aero-viewer [options] --dll <aerogui_samples.dll> -s <Name>  (Precompiled DLL mode)\n"
        "  aero-viewer [options] [sample_dir|samples.dll|file.xaml|file.rs]\n"
        "  --motion-bundle <dir>  Validate and run a published motion bundle in public MotionView\n"
        "  --dir <sample_dir>      Load sample from directory (.xaml + .rs/.cs + loose assets)\n"
        "  --dll <samples.dll>     Load precompiled sample(s) directly from Assembly DLL (.aerors)\n"
        "  -s, --sample <Name>     Select sample in --dll (e.g. Gallery, Buttons, V3/01_CodeFirstCounter)\n"
        "  --list-samples          List all packaged samples inside --dll (default: aerogui_samples.dll)\n"
        "  --xaml <file.xaml>      Input XAML file (optional; repeatable via script inputs)\n"
        "  --rs <file.rs|file.cs>  Input RealScript / C#-compat file (repeatable)\n"
        "  --entry <ClassOrFn>     Optional entry class name or factory function\n"
        "  --headless              Run headlessly using SoftwareRasterizer\n"
        "  --frames <N>            Step N frames before exit/screenshot (headless default: 1)\n"
        "  --pointer <move|down|up,x,y>  Send one left-pointer action in logical DIPs (headless)\n"
        "  --probe <x,y>           Print AERO_PROBE x,y r,g,b,a from native framebuffer (headless, repeatable)\n"
        "  --motion-bool <view,input,0|1>  Set a public MotionView boolean input (headless)\n"
        "  --motion-number <view,input,value>  Set a public MotionView number input (headless)\n"
        "  --width <W>             Viewport width in DIPs (default: 800)\n"
        "  --height <H>            Viewport height in DIPs (default: 600)\n"
        "  --dpi-scale <S>         Override UI DPI scale factor (enables High-DPI scaling)\n"
        "  --no-dpi                Disable High-DPI scaling (1:1 physical pixels)\n"
        "  --out <screenshot.ppm>  Write rendered RGBA8 frame as binary PPM (P6)\n"
        "  --O2                    Enable MIR optimization (default: on; pass --O0 / --no-O2 to disable)\n"
        "  --O0, --no-O2           Disable MIR optimization\n"
        "  --jit, --stencil-jit    Enable StencilJIT native codegen (default: on; pass --no-jit to disable)\n"
        "  --no-jit                Disable StencilJIT native codegen\n"
        "  --no-tree-shake         Disable stdlib AST/MIR reachability pruning\n"
        "  --software              Use low-memory software presenter (alias for --backend sw)\n"
        "  --gpu                   Prefer hardware GPU presenter (alias for --backend auto)\n"
        "  --backend <name>        Select render backend: auto|d3d11|d3d12|vk|mtl|gl|webgl2|wgpu|sw\n"
        "  --fixed-dt <sec>        Fixed simulation/animation delta time in seconds (e.g. 0.016667)\n"
        "  --stdlib-dll <path>     Path to aerogui_stdlib DLL (default mode: DLL)\n"
        "  --pack <file.arpk>      Mount precompiled ARPK v1 resource pack (repeatable)\n"
        "  --assembly <ext.dll>    Load Extension Assembly / Satellite Resource DLL (repeatable)\n"
        "  --stdlib-source         Load stdlib from source files instead of aerogui_stdlib DLL\n"
        "  --stdlib <dir>          Path to stdlib root directory (implies --stdlib-source)\n"
        "  --cache-dir <dir>       Use custom disk bytecode/stdlib cache directory (source mode)\n"
        "  --no-cache              Disable disk cache\n"
        "  --profile-startup       Print startup, lazy-compile ratio, and working-set RSS metrics\n"
        "  -h, --help              Show this help\n");
}

using aero::app::QueryWorkingSetMb;
using aero::app::HasNonUniformRenderedPixels;

[[nodiscard]] std::string ResolveDefaultViewerCacheDir() {
    return aero::app::ResolveDefaultCacheDir();
}

[[nodiscard]] bool ReadFileText(const std::filesystem::path& path, std::string& out) {
    return aero::app::ReadUtf8TextFile(path, out);
}

[[nodiscard]] bool WritePpmFile(
    const std::filesystem::path& path,
    std::uint32_t width,
    std::uint32_t height,
    const std::vector<std::uint8_t>& rgba) {
    return aero::app::WriteRgba8PpmFile(path, width, height, rgba);
}

void AppendUniqueDir(std::vector<std::string>& list, const std::filesystem::path& dir) {
    if (dir.empty()) {
        return;
    }
    const std::string norm = dir.lexically_normal().generic_string();
    if (std::find(list.begin(), list.end(), norm) == list.end()) {
        list.push_back(norm);
    }
}

[[nodiscard]] bool LooksLikeStdlibDir(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p / "Aero.UI.Core" / "Core.rs", ec) ||
           std::filesystem::exists(p / "Aero.UI" / "Core.rs", ec);
}

[[nodiscard]] std::string ResolveDefaultStdlibDir(const char* argv0) {
#ifdef AERO_STDLIB_DIR
    {
        const std::filesystem::path p(AERO_STDLIB_DIR);
        if (LooksLikeStdlibDir(p)) {
            return p.lexically_normal().generic_string();
        }
    }
#endif
    std::vector<std::filesystem::path> probes{
        std::filesystem::current_path() / "stdlib",
        std::filesystem::current_path().parent_path() / "stdlib",
        std::filesystem::current_path().parent_path().parent_path() / "stdlib",
    };
    if (argv0 && argv0[0] != '\0') {
        const std::filesystem::path exeDir = std::filesystem::path(argv0).parent_path();
        if (!exeDir.empty()) {
            probes.push_back(exeDir / "stdlib");
            probes.push_back(exeDir.parent_path() / "stdlib");
            probes.push_back(exeDir.parent_path().parent_path() / "stdlib");
        }
    }
    for (const auto& candidate : probes) {
        if (LooksLikeStdlibDir(candidate)) {
            return candidate.lexically_normal().generic_string();
        }
    }
    return {};
}

[[nodiscard]] std::string ResolveDefaultSamplesDllPath(const char* argv0) {
#if defined(_WIN32)
    constexpr const char* kFileName = "aerogui_samples.dll";
#elif defined(__APPLE__)
    constexpr const char* kFileName = "libaerogui_samples.dylib";
#else
    constexpr const char* kFileName = "libaerogui_samples.so";
#endif
    std::vector<std::filesystem::path> probes;
    if (argv0 && argv0[0] != '\0') {
        std::error_code ec;
        const std::filesystem::path absExe = std::filesystem::absolute(std::filesystem::path(argv0), ec);
        const std::filesystem::path exeDir = (!ec && absExe.has_parent_path())
            ? absExe.parent_path()
            : std::filesystem::path(argv0).parent_path();
        if (!exeDir.empty()) {
            probes.push_back(exeDir / kFileName);
            probes.push_back(exeDir.parent_path() / kFileName);
        }
    }
    probes.push_back(std::filesystem::current_path() / kFileName);
    probes.push_back(std::filesystem::current_path() / "build" / "Release" / kFileName);
    probes.push_back(std::filesystem::current_path() / "build" / "Debug" / kFileName);
    probes.push_back(std::filesystem::current_path() / "build" / kFileName);

    std::error_code ec;
    for (const auto& cand : probes) {
        if (std::filesystem::is_regular_file(cand, ec)) {
            return cand.lexically_normal().generic_string();
        }
    }
    return kFileName;
}

int PrintSamplesCatalog(const std::filesystem::path& dllPath) {
    std::vector<aero::AeroSampleCatalogEntry> samples;
    std::string err;
    if (!aero::AeroAppHost::ListSamplesInAssemblyDll(dllPath, samples, &err)) {
        std::cerr << err << "\n";
        return 1;
    }
    std::printf(
        "Packaged samples in '%s' (%zu total):\n"
        "  %-28s %-36s %-11s %s\n",
        dllPath.generic_string().c_str(),
        samples.size(),
        "SAMPLE ID",
        "ROOT CLASS",
        "DEFAULT DIP",
        "MODULES");
    for (const auto& s : samples) {
        char dimBuf[32]{};
        std::snprintf(dimBuf, sizeof(dimBuf), "%ux%u", s.defaultWidth, s.defaultHeight);
        std::printf(
            "  %-28s %-36s %-11s %s\n",
            s.sampleId.c_str(),
            s.rootClassName.empty() ? "(code-first)" : s.rootClassName.c_str(),
            dimBuf,
            s.moduleListCsv.c_str());
    }
    std::printf(
        "\nRun a sample via DLL mode:\n  aero-viewer --dll \"%s\" --sample %s --gpu\n",
        dllPath.generic_string().c_str(),
        samples.empty() ? "Gallery" : samples.front().sampleId.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const auto tProcStart = std::chrono::steady_clock::now();
#if defined(AERO_HAS_MOTION_EXTENSION)
    aero::motion::RegisterMotionExtension();
#endif

    std::string sampleDir;
    std::string motionBundlePath;
    std::string samplesDllPath;
    std::string sampleNameInDll;
    bool listSamplesOnly = false;
    std::string xamlPath;
    std::vector<std::string> scriptPaths;
    std::string entryName;
    bool headless = false;
    enum class ProbeKind { Move, Down, Up, Pixel, MotionBool, MotionNumber };
    struct ProbeAction { ProbeKind kind; std::uint32_t x=0u,y=0u; std::string view,input; float value=0.f; };
    std::vector<ProbeAction> probeActions;
    std::uint64_t frames = 0u;
    bool framesSet = false;
    std::uint32_t width = 800u;
    std::uint32_t height = 600u;
    bool noDpiFlag = false;
    float dpiScaleOverride = 0.0f;
    std::string outPpmPath;
    bool optimizeO2 = true;
    bool enableStencilJit = true;
    bool disableTreeShake = false;
    bool preferSoftware = false;
    bool softwareFlagSet = false;
    aero::RequestedBackend requestedBackend = aero::RequestedBackend::Auto;
    bool backendFlagSet = false;
    float fixedDtSeconds = 0.0f;
#ifdef __EMSCRIPTEN__
    bool useStdlibDll = false;
#else
    bool useStdlibDll = true;
#endif
    bool stdlibDllFlagSet = false;
    std::string stdlibDllPath;
    std::vector<std::string> resourcePackPaths;
    std::vector<std::string> assemblyDllPaths;
    std::string stdlibDir;
    std::string cacheDir;
    bool allowCache = true;
    bool profileStartup = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto needNext = [&](std::string_view opt) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing argument for " << opt << "\n";
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            PrintUsage();
            return 0;
        }
        if (arg == "--dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            sampleDir = v;
        } else if (arg == "--dll" || arg == "--samples-dll") {
            const char* v = needNext(arg);
            if (!v) return 2;
            samplesDllPath = v;
        } else if (arg == "--sample" || arg == "-s") {
            const char* v = needNext(arg);
            if (!v) return 2;
            sampleNameInDll = v;
        } else if (arg == "--list-samples") {
            listSamplesOnly = true;
        } else if (arg == "--xaml") {
            const char* v = needNext(arg);
            if (!v) return 2;
            xamlPath = v;
        } else if (arg == "--rs") {
            const char* v = needNext(arg);
            if (!v) return 2;
            scriptPaths.emplace_back(v);
        } else if (arg == "--entry") {
            const char* v = needNext(arg);
            if (!v) return 2;
            entryName = v;
        } else if (arg=="--motion-bool" || arg=="--motion-number") {
            const char* text=needNext(arg);
            if (!text) return 2;
            const std::string_view command(text);
            const auto a=command.find(',');
            const auto b=a==std::string_view::npos?a:command.find(',',a+1u);
            if (a==0u || b==std::string_view::npos || b==a+1u || b+1u>=command.size()) {
                std::cerr<<"Expected "<<arg<<" view,input,value.\n"; return 2;
            }
            ProbeAction action{};
            action.kind=arg=="--motion-bool"?ProbeKind::MotionBool:ProbeKind::MotionNumber;
            action.view=command.substr(0u,a);
            action.input=command.substr(a+1u,b-a-1u);
            const std::string value(command.substr(b+1u));
            char* end=nullptr;
            action.value=std::strtof(value.c_str(),&end);
            if (!end || *end!='\0' || !std::isfinite(action.value) ||
                (action.kind==ProbeKind::MotionBool && value!="0" && value!="1")) {
                std::cerr<<"Invalid "<<arg<<" value.\n"; return 2;
            }
            probeActions.push_back(std::move(action));
        } else if (arg == "--pointer" || arg == "--probe") {
            const char* text=needNext(arg);
            if (!text) return 2;
            std::string_view coords(text);
            auto kind=ProbeKind::Pixel;
            if (arg=="--pointer") {
                const auto comma=coords.find(',');
                const auto action=coords.substr(0u,comma);
                if (comma==std::string_view::npos || (action!="move" && action!="down" && action!="up")) {
                    std::cerr<<"Expected --pointer move|down|up,x,y.\n";
                    return 2;
                }
                kind=action=="move"?ProbeKind::Move:action=="down"?ProbeKind::Down:ProbeKind::Up;
                coords.remove_prefix(comma+1u);
            }
            const auto number=[](std::string_view input,std::uint32_t& value) {
                if (input.empty() || input.size()>9u) return false;
                value=0u;
                for (const char c:input) {
                    if (c<'0' || c>'9') return false;
                    value=value*10u+static_cast<std::uint32_t>(c-'0');
                }
                return true;
            };
            const auto comma=coords.find(',');
            std::uint32_t x=0u,y=0u;
            if (comma==std::string_view::npos || !number(coords.substr(0u,comma),x) || !number(coords.substr(comma+1u),y)) {
                std::cerr<<"Expected nonnegative integer x,y.\n";
                return 2;
            }
            probeActions.push_back({kind,x,y,{},{},0.f});
        } else if (arg=="--motion-bundle") {
            const char* value=needNext(arg);
            if (!value || !*value || !motionBundlePath.empty()) return 2;
            motionBundlePath=value;
        } else if (arg == "--headless") {
            headless = true;
        } else if (arg == "--frames") {
            const char* v = needNext(arg);
            if (!v) return 2;
            frames = static_cast<std::uint64_t>(std::strtoull(v, nullptr, 10));
            framesSet = true;
        } else if (arg == "--width") {
            const char* v = needNext(arg);
            if (!v) return 2;
            width = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (arg == "--height") {
            const char* v = needNext(arg);
            if (!v) return 2;
            height = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (arg == "--dpi-scale") {
            const char* v = needNext(arg);
            if (!v) return 2;
            dpiScaleOverride = static_cast<float>(std::strtod(v, nullptr));
            if (dpiScaleOverride <= 0.0f) {
                std::cerr << "Invalid --dpi-scale value: " << v << "\n";
                return 2;
            }
            noDpiFlag = false;
        } else if (arg == "--no-dpi") {
            noDpiFlag = true;
            dpiScaleOverride = 0.0f;
        } else if (arg == "--out") {
            const char* v = needNext(arg);
            if (!v) return 2;
            outPpmPath = v;
        } else if (arg == "--O2" || arg == "-O2") {
            optimizeO2 = true;
        } else if (arg == "--O0" || arg == "-O0" || arg == "--no-O2") {
            optimizeO2 = false;
        } else if (arg == "--jit" || arg == "--stencil-jit") {
            enableStencilJit = true;
        } else if (arg == "--no-jit" || arg == "--no-stencil-jit") {
            enableStencilJit = false;
        } else if (arg == "--no-tree-shake") {
            disableTreeShake = true;
        } else if (arg == "--software") {
            preferSoftware = true;
            softwareFlagSet = true;
            requestedBackend = aero::RequestedBackend::Software;
            backendFlagSet = true;
        } else if (arg == "--gpu") {
            preferSoftware = false;
            softwareFlagSet = true;
            requestedBackend = aero::RequestedBackend::Auto;
            backendFlagSet = true;
        } else if (arg == "--backend" || arg.rfind("--backend=", 0u) == 0u) {
            const char* v = (arg == "--backend") ? needNext(arg) : (argv[i] + 10);
            if (!v || *v == '\0') return 2;
            if (!aero::ParseBackendName(v, requestedBackend)) {
                std::cerr << "Invalid --backend value '" << v
                          << "' (expected auto|d3d11|d3d12|vk|mtl|gl|webgl2|wgpu|sw)\n";
                return 2;
            }
            backendFlagSet = true;
            preferSoftware = (requestedBackend == aero::RequestedBackend::Software);
            softwareFlagSet = true;
        } else if (arg == "--fixed-dt" || arg.rfind("--fixed-dt=", 0u) == 0u) {
            const char* v = (arg == "--fixed-dt") ? needNext(arg) : (argv[i] + 11);
            if (!v || *v == '\0') {
                std::cerr << "Invalid --fixed-dt value: " << (v ? v : "") << "\n";
                return 2;
            }
            char* endPtr = nullptr;
            const double parsed = std::strtod(v, &endPtr);
            if (endPtr == v || *endPtr != '\0' || !std::isfinite(parsed) || parsed <= 0.0) {
                std::cerr << "Invalid --fixed-dt value: " << v << "\n";
                return 2;
            }
            fixedDtSeconds = static_cast<float>(parsed);
            if (!(fixedDtSeconds > 0.0f) || !std::isfinite(fixedDtSeconds)) {
                std::cerr << "Invalid --fixed-dt value: " << v << "\n";
                return 2;
            }
        } else if (arg == "--stdlib-dll") {
            const char* v = needNext(arg);
            if (!v) return 2;
            stdlibDllPath = v;
            useStdlibDll = true;
            stdlibDllFlagSet = true;
        } else if (arg == "--pack") {
            const char* v = needNext(arg);
            if (!v) return 2;
            resourcePackPaths.emplace_back(v);
        } else if (arg == "--assembly") {
            const char* v = needNext(arg);
            if (!v) return 2;
            assemblyDllPaths.emplace_back(v);
        } else if (arg == "--stdlib-source") {
            useStdlibDll = false;
        } else if (arg == "--stdlib") {
            const char* v = needNext(arg);
            if (!v) return 2;
            stdlibDir = v;
            if (!stdlibDllFlagSet) {
                useStdlibDll = false;
            }
        } else if (arg == "--cache-dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            cacheDir = v;
            allowCache = true;
        } else if (arg == "--no-cache") {
            allowCache = false;
            cacheDir.clear();
        } else if (arg == "--profile-startup") {
            profileStartup = true;
        } else if (!arg.empty() && arg.front() != '-') {
            const std::filesystem::path posPath(arg);
            std::error_code posEc;
            const std::string ext = posPath.extension().string();
            const bool isSharedLibExt =
                aero::str::EqualsIgnoreCase(ext, ".dll") ||
                aero::str::EqualsIgnoreCase(ext, ".so") ||
                aero::str::EqualsIgnoreCase(ext, ".dylib");
            if (isSharedLibExt && samplesDllPath.empty()) {
                samplesDllPath = std::string(arg);
            } else if (!samplesDllPath.empty() && sampleNameInDll.empty() &&
                       !std::filesystem::exists(posPath, posEc)) {
                sampleNameInDll = std::string(arg);
            } else if (std::filesystem::is_directory(posPath, posEc)) {
                if (!samplesDllPath.empty() && sampleNameInDll.empty()) {
                    sampleNameInDll = std::string(arg);
                } else {
                    sampleDir = std::string(arg);
                }
            } else if (aero::str::EqualsIgnoreCase(ext, ".xaml") ||
                       aero::str::EqualsIgnoreCase(ext, ".axaml")) {
                xamlPath = std::string(arg);
            } else if (aero::str::EqualsIgnoreCase(ext, ".rs") ||
                       aero::str::EqualsIgnoreCase(ext, ".cs")) {
                scriptPaths.emplace_back(arg);
            } else if (!samplesDllPath.empty() && sampleNameInDll.empty()) {
                sampleNameInDll = std::string(arg);
            } else {
                std::cerr << "Unknown positional argument: " << arg << "\n";
                PrintUsage();
                return 2;
            }
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            PrintUsage();
            return 2;
        }
    }

    if (profileStartup) aero::app::BeginStartupProfile(tProcStart);

#if defined(AERO_HAS_MOTION_EXTENSION)
    PublishedMotionBundle motionBundle;
    if (!motionBundlePath.empty()) {
        if (listSamplesOnly || !sampleDir.empty() || !samplesDllPath.empty() || !xamlPath.empty() || !scriptPaths.empty() ||
            !entryName.empty() || !resourcePackPaths.empty() || !assemblyDllPaths.empty()) {
            std::cerr<<"--motion-bundle cannot be mixed with another source or external resource pack.\n";return 2;
        }
        std::string problem;
        if (!ValidatePublishedMotionBundle(std::filesystem::u8path(motionBundlePath),motionBundle,problem)) {
            std::cerr<<"Motion bundle validation failed: "<<problem<<"\n";return 1;
        }
    }
#else
    if (!motionBundlePath.empty()) {
        std::cerr << "--motion-bundle requires AeroGUI built with AERO_BUILD_MOTION_EXTENSION=ON.\n";
        return 1;
    }
#endif
    if (samplesDllPath.empty() && (listSamplesOnly || (!sampleNameInDll.empty() && sampleDir.empty()))) {
        samplesDllPath = ResolveDefaultSamplesDllPath(argc > 0 ? argv[0] : nullptr);
    }

    if (listSamplesOnly) {
        return PrintSamplesCatalog(std::filesystem::path(samplesDllPath));
    }

    const bool useSamplesDllMode = !samplesDllPath.empty();
    if (!useSamplesDllMode && motionBundlePath.empty() && sampleDir.empty() && xamlPath.empty() && scriptPaths.empty()) {
        PrintUsage();
        return 0;
    }

    if (requestedBackend != aero::RequestedBackend::Auto &&
        !aero::RenderContextFactory::IsBackendRegistered(requestedBackend)) {
        std::cerr << "Requested backend '" << aero::BackendCliName(requestedBackend)
                  << "' is not available or registered in this build.\n";
        return 1;
    }

    if (useSamplesDllMode && sampleNameInDll.empty() && entryName.empty()) {
        std::vector<aero::AeroSampleCatalogEntry> catalogProbe;
        if (aero::AeroAppHost::ListSamplesInAssemblyDll(
                std::filesystem::path(samplesDllPath), catalogProbe, nullptr) &&
            catalogProbe.size() > 1u) {
            return PrintSamplesCatalog(std::filesystem::path(samplesDllPath));
        }
    }

    aero::AeroAppHostConfig hostCfg;
    hostCfg.viewportWidth = width;
    hostCfg.viewportHeight = height;
    hostCfg.headless = headless;
    hostCfg.enableHighDpi = !headless && !noDpiFlag;
    hostCfg.dpiScale = noDpiFlag ? 0.0f : dpiScaleOverride;
    if (softwareFlagSet) {
        hostCfg.preferSoftwareRasterizer = preferSoftware;
    }
    if (backendFlagSet) {
        hostCfg.requestedBackend = requestedBackend;
    }
    hostCfg.fixedDtSeconds = fixedDtSeconds;
    hostCfg.optimizeBytecode = optimizeO2;
    hostCfg.enableStencilJit = enableStencilJit;
    if (!entryName.empty()) {
        hostCfg.entryClassName = entryName;
        hostCfg.entryFunctionName = entryName;
    }

    std::unique_ptr<aero::AeroAppHost> hostPtr;
    if (useSamplesDllMode) {
        hostPtr = std::make_unique<aero::AeroAppHost>(hostCfg);
        for (const auto& pp : resourcePackPaths) {
            if (!hostPtr->MountResourcePackFile(std::filesystem::path(pp))) {
                std::cerr << hostPtr->LastError() << "\n";
                return 1;
            }
        }
        for (const auto& ap : assemblyDllPaths) {
            if (!hostPtr->LoadAssemblyDll(std::filesystem::path(ap))) {
                std::cerr << hostPtr->LastError() << "\n";
                return 1;
            }
        }
        if (!hostPtr->LoadSampleFromAssemblyDll(
                std::filesystem::path(samplesDllPath),
                sampleNameInDll,
                stdlibDllPath,
                entryName)) {
            std::cerr << hostPtr->LastError() << "\n";
            return 1;
        }
    } else {
#ifndef AERO_HAS_COMPILER_V3
        std::cerr << "aero-viewer was built without AERO_HAS_COMPILER_V3 compiler support (use --dll <samples.dll>).\n";
        return 1;
#else
        aero::AeroV3CompileInput compileInput;

        if (!sampleDir.empty()) {
            if (!aero::DiscoverSampleProject(std::filesystem::path(sampleDir), compileInput, hostCfg)) {
                std::cerr << "Failed to discover sample project: " << sampleDir << "\n";
                return 1;
            }
        }

#if defined(AERO_HAS_MOTION_EXTENSION)
        if (!motionBundlePath.empty()) {
            compileInput.resourceSearchRoot=motionBundle.root.generic_u8string();
            compileInput.xamlPath=(motionBundle.root/"PublishedMotionWindow.xaml").generic_u8string();
            compileInput.xamlContent=
                "<Window xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\" "
                "xmlns:x=\"http://schemas.microsoft.com/winfx/2006/xaml\" "
                "xmlns:motion=\"clr-namespace:Aero.UI.Motion;assembly=Aero.UI.Motion\" "
                "x:Class=\"PublishedMotion.MainWindow\" "
                "Background=\"#FF111827\" Width=\""+std::to_string(width)+"\" Height=\""+std::to_string(height)+"\">"
                "<motion:MotionView x:Name=\"Animation\" Source=\""+MotionBundleXml(motionBundle.entry)+"\" Width=\""+
                std::to_string(width)+"\" Height=\""+std::to_string(height)+"\"/></Window>";
            aero::SourceFile script{};
            script.path=(motionBundle.root/"PublishedMotionWindow.rs").generic_u8string();
            script.content="module PublishedMotion; import Aero.UI; import Aero.UI.Motion; public partial class MainWindow : Window { "
                "public MainWindow() { this.InitializeComponent(); } }";
            compileInput.scriptSources.push_back(std::move(script));
        }
#endif
        compileInput.includeStdlib = true;
        compileInput.useStdlibDll = useStdlibDll;
        compileInput.stdlibDllPath = stdlibDllPath;
        compileInput.referencedAssemblyDllPaths = assemblyDllPaths;
        compileInput.retainStdlibDllCache = false;
        compileInput.treeShakeStdlib = useStdlibDll ? false : !disableTreeShake;
        compileInput.optimizeBytecode = optimizeO2;
        compileInput.emitAotCpp = false;
        compileInput.compilerSession = nullptr;
        if (useStdlibDll) {
            compileInput.allowDiskCache = allowCache;
            compileInput.allowStdlibCache = false;
            if (allowCache) {
                if (cacheDir.empty()) {
                    cacheDir = ResolveDefaultViewerCacheDir();
                }
                compileInput.cacheDir = cacheDir;
            } else {
                compileInput.cacheDir.clear();
            }
            compileInput.stdlibRootDir.clear();
        } else {
            compileInput.allowDiskCache = allowCache;
            compileInput.allowStdlibCache = false;
            if (allowCache) {
                if (cacheDir.empty()) {
                    cacheDir = ResolveDefaultViewerCacheDir();
                }
                compileInput.cacheDir = cacheDir;
            } else {
                compileInput.cacheDir.clear();
            }
            if (!stdlibDir.empty()) {
                compileInput.stdlibRootDir = stdlibDir;
            } else if (compileInput.stdlibRootDir.empty()) {
                compileInput.stdlibRootDir = ResolveDefaultStdlibDir(argc > 0 ? argv[0] : nullptr);
            }
        }

        if (!xamlPath.empty()) {
            const std::filesystem::path xp = std::filesystem::path(xamlPath).lexically_normal();
            compileInput.xamlPath = xp.generic_string();
            if (!ReadFileText(xp, compileInput.xamlContent)) {
                std::cerr << "Failed to read XAML file: " << xamlPath << "\n";
                return 1;
            }
            compileInput.additionalXamlSources.erase(
                std::remove_if(
                    compileInput.additionalXamlSources.begin(),
                    compileInput.additionalXamlSources.end(),
                    [&](const aero::SourceFile& sf) {
                        return aero::str::EqualsIgnoreCase(
                            std::filesystem::path(sf.path).lexically_normal().generic_string(),
                            compileInput.xamlPath);
                    }),
                compileInput.additionalXamlSources.end());

            if (xp.has_parent_path()) {
                const std::filesystem::path xpDir = xp.parent_path();
                if (compileInput.resourceSearchRoot.empty()) {
                    compileInput.resourceSearchRoot = xpDir.generic_string();
                }
                AppendUniqueDir(compileInput.resourceSearchPaths, xpDir);
                AppendUniqueDir(hostCfg.assetSearchDirs, xpDir);
            }
        }

        for (const auto& sp : scriptPaths) {
            const std::filesystem::path spPath = std::filesystem::path(sp).lexically_normal();
            const std::string norm = spPath.generic_string();
            const bool alreadyAdded = std::any_of(
                compileInput.scriptSources.begin(),
                compileInput.scriptSources.end(),
                [&](const aero::SourceFile& sf) {
                    return aero::str::EqualsIgnoreCase(
                        std::filesystem::path(sf.path).lexically_normal().generic_string(),
                        norm);
                });
            if (alreadyAdded) {
                continue;
            }
            std::string text;
            if (!ReadFileText(spPath, text)) {
                std::cerr << "Failed to read script file: " << sp << "\n";
                return 1;
            }
            aero::SourceFile sf;
            sf.path = norm;
            sf.content = std::move(text);
            compileInput.scriptSources.push_back(std::move(sf));
        }

        hostCfg.viewportWidth = width;
        hostCfg.viewportHeight = height;
        hostCfg.headless = headless;
        hostCfg.enableHighDpi = !headless && !noDpiFlag;
        hostCfg.dpiScale = noDpiFlag ? 0.0f : dpiScaleOverride;
        if (softwareFlagSet) {
            hostCfg.preferSoftwareRasterizer = preferSoftware;
        }
        if (backendFlagSet) {
            hostCfg.requestedBackend = requestedBackend;
        }
        hostCfg.fixedDtSeconds = fixedDtSeconds;
        hostCfg.optimizeBytecode = optimizeO2;
        hostCfg.enableStencilJit = enableStencilJit;
        if (!entryName.empty()) {
            hostCfg.entryClassName = entryName;
            hostCfg.entryFunctionName = entryName;
        }
#if defined(AERO_HAS_MOTION_EXTENSION)
        if (!motionBundlePath.empty()) {
            AppendUniqueDir(hostCfg.assetSearchDirs, motionBundle.root);
        } else if (!compileInput.resourceSearchRoot.empty()) {
            AppendUniqueDir(hostCfg.assetSearchDirs, std::filesystem::path(compileInput.resourceSearchRoot));
        }
#else
        if (!compileInput.resourceSearchRoot.empty()) {
            AppendUniqueDir(hostCfg.assetSearchDirs, std::filesystem::path(compileInput.resourceSearchRoot));
        }
#endif

        hostPtr = std::make_unique<aero::AeroAppHost>(hostCfg);
        for (const auto& pp : resourcePackPaths) {
            if (!hostPtr->MountResourcePackFile(std::filesystem::path(pp))) {
                std::cerr << hostPtr->LastError() << "\n";
                return 1;
            }
        }
        for (const auto& ap : assemblyDllPaths) {
            if (!hostPtr->LoadAssemblyDll(std::filesystem::path(ap))) {
                std::cerr << hostPtr->LastError() << "\n";
                return 1;
            }
        }

#if defined(AERO_HAS_MOTION_EXTENSION)
        if (!motionBundlePath.empty()) {
            if (!hostPtr->InitializeRuntime()) {std::cerr<<hostPtr->LastError()<<"\n";return 1;}
            for (const auto& item:motionBundle.assets) {
                if (item.second.kind=="image") {
                    if (!hostPtr->ResourceStore()->Images().LoadOrGet(item.first)) {
                        std::cerr<<"Motion bundle image decode failed: "<<item.first<<"\n";
                        return 1;
                    }
                    continue;
                }
                if (item.second.kind!="font") continue;
                auto& atlas=hostPtr->ResourceStore()->Fonts();
                const auto load=[&](std::string_view alias) {
                    std::string problem;
                    if (atlas.LoadTrueTypeFontFromFile(item.second.full.generic_u8string(),alias,false,&problem)) return true;
                    std::cerr<<"Motion bundle font load failed: "<<item.first<<": "<<problem<<"\n";
                    return false;
                };
                if (item.second.families.empty()) { if (!load({})) return 1; }
                else for (const auto& alias:item.second.families) if (!load(alias)) return 1;
            }
        }
#endif
        std::string compileErr;
        if (!hostPtr->CompileAndLoad(compileInput, &compileErr)) {
            std::cerr << compileErr << "\n";
            return 1;
        }
        compileInput = {};
#endif
    }

    aero::AeroAppHost& host = *hostPtr;

    auto printStartupProfile = [&](double firstFrameMs) {
        aero::app::EndStartupProfile();
        if (!profileStartup) {
            return;
        }
        const auto& dm = host.LastDllLoadMetrics();
        const char* modeLabel = "source";
        bool programCacheHit = false;
        double dllMs = 0.0;
        double compMs = 0.0;
        double lnkMs = 0.0;
        if (dm.usedSampleDll) {
            modeLabel = "samples-dll";
            dllMs = dm.sampleDllLoadMs + dm.stdlibDllLoadMs;
            compMs = 0.0;
            lnkMs = dm.linkMs;
        } else {
#ifdef AERO_HAS_COMPILER_V3
            const auto* cr = host.LastCompileResult();
            modeLabel = (cr && cr->usedStdlibDll) ? "dll" : "source";
            programCacheHit = cr && cr->usedProgramCache;
            dllMs = cr ? cr->stdlibDllLoadMs : 0.0;
            compMs = cr ? cr->compileFrontendAndMirMs : 0.0;
            lnkMs = cr ? cr->linkMs : 0.0;
#endif
        }
        const auto tNow = std::chrono::steady_clock::now();
        const double totalMs = std::chrono::duration<double, std::milli>(tNow - tProcStart).count();
        const auto prog = host.Program();
        const std::size_t compiledLazy = prog ? prog->compiledLazyFunctionCount() : 0u;
        const std::size_t totalLazy = prog ? prog->totalLazyFunctionCount() : 0u;
        const double ratioPct = totalLazy > 0u
            ? (100.0 * static_cast<double>(compiledLazy) / static_cast<double>(totalLazy))
            : 0.0;
        const double rssMb = QueryWorkingSetMb();
        const std::string_view activeBackend = host.ActiveBackendName();
        std::printf(
            "[PROFILE] mode=%s backend=%.*s dll_load_ms=%.2f compile_ms=%.2f link_ms=%.2f first_frame_ms=%.2f total_ms=%.2f lazy_compiled=%zu/%zu (%.1f%%) rss_mb=%.2f program_cache_hit=%d\n",
            modeLabel,
            static_cast<int>(activeBackend.size()),
            activeBackend.data(),
            dllMs,
            compMs,
            lnkMs,
            firstFrameMs,
            totalMs,
            compiledLazy,
            totalLazy,
            ratioPct,
            rssMb, programCacheHit ? 1 : 0);
        std::fflush(stdout);
    };

    const float stepDt = (fixedDtSeconds > 0.0f) ? fixedDtSeconds : (1.0f / 60.0f);
    if (!probeActions.empty() && !headless) {
        std::cerr<<"--pointer, --probe, --motion-bool, and --motion-number require --headless.\n";
        return 2;
    }
    const auto captureNative=[&](std::vector<std::uint8_t>& rgba) {
        auto& window=host.WindowHost();
        std::uint32_t capW=0u,capH=0u;
        if (!window.IsInitialized()) return false;
        (void)window.TickAndPresentFrame(0.0f,true,aero::UiPhase_RenderRecord);
        return window.CaptureFramebufferRgba8(rgba,capW,capH) &&
            capW==width && capH==height && rgba.size()==static_cast<std::size_t>(width)*height*4u;
    };

    if (headless) {
        const std::uint64_t stepCount = framesSet ? std::max<std::uint64_t>(1u, frames) : 1u;
        double firstFrameMs = 0.0;
        const auto tLoop0 = std::chrono::steady_clock::now();
        for (std::uint64_t f = 0u; f < stepCount; ++f) {
            const auto tf0 = std::chrono::steady_clock::now();
            host.StepFrame(stepDt, f + 1u == stepCount);
            if (f == 0u) {
                const auto tf1 = std::chrono::steady_clock::now();
                firstFrameMs = std::chrono::duration<double, std::milli>(tf1 - tf0).count();
            }
        }
        const double stepLoopMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tLoop0).count();

        std::vector<std::uint8_t> rgba;
        aero::startup::Mark("frame_steps");
        if (!probeActions.empty()) {
            const auto backend=host.ActiveBackendName();
            const char* strict=requestedBackend==aero::RequestedBackend::D3D11?"d3d11":
                requestedBackend==aero::RequestedBackend::OpenGL?"gl":
                requestedBackend==aero::RequestedBackend::Software?"sw":nullptr;
            if (!strict || backend!=strict) {
                std::cerr<<"Native probes need an explicit sw, d3d11 or gl backend without fallback; active="<<backend<<"\n";
                return 1;
            }
            for (const auto& action:probeActions) {
                if (action.kind==ProbeKind::MotionBool || action.kind==ProbeKind::MotionNumber) {
#if defined(AERO_HAS_MOTION_EXTENSION)
                    const auto view=host.FindVisualByOwnerName(action.view);
                    const bool ok=view.IsValid() && (action.kind==ProbeKind::MotionBool ?
                        aero::motion::SetMotionBool(host.World(),view,action.input,action.value!=0.f) :
                        aero::motion::SetMotionNumber(host.World(),view,action.input,action.value));
                    if (!ok) {std::cerr<<"Could not set MotionView input "<<action.view<<'.'<<action.input<<".\n";return 1;}
                    host.StepFrame(stepDt,true);
                    continue;
#else
                    std::cerr<<"Motion probes require AeroGUI built with AERO_BUILD_MOTION_EXTENSION=ON.\n";
                    return 1;
#endif
                }
                if (action.x>=width || action.y>=height) {
                    std::cerr<<"Probe action is outside the viewport.\n";
                    return 2;
                }
                if (action.kind==ProbeKind::Pixel) {
                    if (!captureNative(rgba)) {std::cerr<<"Native framebuffer readback failed.\n";return 1;}
                    const auto i=4u*(static_cast<std::size_t>(action.y)*width+action.x);
                    std::printf("AERO_PROBE %u,%u %u,%u,%u,%u\n",action.x,action.y,
                        unsigned(rgba[i]),unsigned(rgba[i+1u]),unsigned(rgba[i+2u]),unsigned(rgba[i+3u]));
                } else {
                    const float x=static_cast<float>(action.x),y=static_cast<float>(action.y);
                    if (action.kind==ProbeKind::Move) host.InjectPointerMove(x,y);
                    else host.InjectPointerButton(x,y,aero::PointerButton::Left,action.kind==ProbeKind::Down);
                    host.StepFrame(stepDt,true);
                }
            }
        }
        if (probeActions.empty() ? !host.RenderHeadlessRgba(width,height,rgba) : !captureNative(rgba)) {
            std::cerr << "RenderHeadlessRgba failed.\n";
            return 1;
        }
        aero::startup::Mark("raster");
        if (!HasNonUniformRenderedPixels(rgba)) {
            std::cerr << "Headless render assertion failed: output image is blank or uniform.\n";
            return 1;
        }
        if (!outPpmPath.empty() && !WritePpmFile(outPpmPath, width, height, rgba)) {
            std::cerr << "Failed to write PPM output: " << outPpmPath << "\n";
            return 1;
        }
        printStartupProfile(firstFrameMs);
        if (profileStartup) {
            const double avgMs = stepLoopMs / static_cast<double>(std::max<std::uint64_t>(1u, stepCount));
            const double fps = avgMs > 0.0001 ? (1000.0 / avgMs) : 0.0;
            const auto& stats = host.GpuStream().LastStats();
            std::size_t drawCalls = stats.drawCallCount;
            if (drawCalls == 0u && host.View() != nullptr) {
                if (const auto pkt = host.View()->LatestPacket()) {
                    drawCalls = pkt->mainBatches.size() + pkt->offscreenBatches.size();
                }
            }
            std::printf(
                "[PROFILE_RUN] frames=%llu loop_ms=%.2f avg_frame_ms=%.2f fps=%.1f draw_calls=%zu end_rss_mb=%.2f\n",
                static_cast<unsigned long long>(stepCount),
                stepLoopMs,
                avgMs,
                fps,
                drawCalls,
                QueryWorkingSetMb());
            std::fflush(stdout);
        }
        const std::string_view ab = host.ActiveBackendName();
        std::printf(
            "aero-viewer headless OK (backend=%.*s, %ux%u, %llu frames, %zu nodes)\n",
            static_cast<int>(ab.size()),
            ab.data(),
            width,
            height,
            static_cast<unsigned long long>(stepCount),
            host.World().LiveNodeCount());
        return 0;
    }

    const auto tf0 = std::chrono::steady_clock::now();
    host.StepFrame(stepDt, true);
    const auto tf1 = std::chrono::steady_clock::now();
    printStartupProfile(std::chrono::duration<double, std::milli>(tf1 - tf0).count());

    const std::string_view ab = host.ActiveBackendName();
    std::printf(
        "aero-viewer window ready (backend=%.*s, %ux%u DIP, %ux%u px, %.2fx DPI).\n",
        static_cast<int>(ab.size()),
        ab.data(),
        host.WindowHost().LogicalWidth(),
        host.WindowHost().LogicalHeight(),
        host.WindowHost().Width(),
        host.WindowHost().Height(),
        static_cast<double>(host.WindowHost().DpiScale()));
    const auto tWinLoop0 = std::chrono::steady_clock::now();
    const std::uint64_t rendered = host.RunWindowedLoop(framesSet ? frames : 0u);
    const double winLoopMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tWinLoop0).count();
    if (profileStartup) {
        const double avgMs = winLoopMs / static_cast<double>(std::max<std::uint64_t>(1u, rendered));
        const double fps = (rendered > 0u && avgMs > 0.0001) ? (1000.0 / avgMs) : 0.0;
        const auto& stats = host.GpuStream().LastStats();
        std::size_t drawCalls = stats.drawCallCount;
        if (drawCalls == 0u && host.View() != nullptr) {
            if (const auto pkt = host.View()->LatestPacket()) {
                drawCalls = pkt->mainBatches.size() + pkt->offscreenBatches.size();
            }
        }
        std::printf(
            "[PROFILE_RUN] frames=%llu loop_ms=%.2f avg_frame_ms=%.2f fps=%.1f draw_calls=%zu end_rss_mb=%.2f\n",
            static_cast<unsigned long long>(rendered),
            winLoopMs,
            avgMs,
            fps,
            drawCalls,
            QueryWorkingSetMb());
        std::fflush(stdout);
    }
    if (!outPpmPath.empty()) {
        if (!host.SaveScreenshotPpm(outPpmPath, 0u, 0u)) {
            std::cerr << "Failed to write PPM screenshot: " << outPpmPath << "\n";
            return 1;
        }
    }
    std::printf("aero-viewer exited cleanly after %llu frames.\n", static_cast<unsigned long long>(rendered));
    return 0;
}
