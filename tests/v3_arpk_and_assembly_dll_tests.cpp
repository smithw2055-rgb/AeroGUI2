#define AERO_TEST_WITH_APP_HOST 1
#include "common/AeroTestHarness.hpp"

#include "AeroNativeFfiHash.h"
#include "aero/app/AppBootstrap.hpp"
#include "aero/asset/AeroResourcePack.hpp"
#include "aero/c_api.h"
#include "aero/compiler/AeroAssemblyAbi.h"
#include "aero/compiler/AeroCompilerV3.hpp"
#include "aero/core/ArbcCodec.hpp"
#if defined(AERO_HAS_MOTION_EXTENSION)
#include "aero/motion/MotionVisualExtension.hpp"
#endif
#include "aero/runtime/AssemblyRuntimeRegistry.hpp"
#include "aero/visual/NativeXmlDomBridge.hpp"
#include "aero/visual/XamlBinaryStream.hpp"
#include "realscript/Version.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;

int gFailures = 0;

void Require(bool cond, std::string_view msg) {
    if (!cond) {
        aero::test::ReportFailure(gFailures, msg);
    }
}

[[nodiscard]] int RunExecutableCli(
    const fs::path& exePath,
    const std::vector<std::string>& args,
    const fs::path& workingDir = {}) {
#if defined(_WIN32)
    std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
    for (const auto& a : args) {
        cmdLine += L" \"" + fs::path(a).wstring() + L"\"";
    }
    const std::wstring wCwd = workingDir.empty() ? std::wstring{} : workingDir.wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');
    if (!CreateProcessW(
            nullptr,
            mutableCmd.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            wCwd.empty() ? nullptr : wCwd.c_str(),
            &si,
            &pi)) {
        return -1;
    }
    WaitForSingleObject(pi.hProcess, 120000u);
    DWORD exitCode = 1u;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
#else
    std::ostringstream oss;
    if (!workingDir.empty()) {
        oss << "cd \"" << workingDir.string() << "\" && ";
    }
    oss << "\"" << exePath.string() << "\"";
    for (const auto& a : args) {
        oss << " \"" << a << "\"";
    }
    return std::system(oss.str().c_str());
#endif
}

[[nodiscard]] int RunCompilerCli(const std::vector<std::string>& args) {
    return RunExecutableCli(fs::path(AERO_COMPILER_EXE), args);
}

[[nodiscard]] std::string ExtractStringResult(
    const aero::AeroAppHost& host,
    const aero::UnifiedValue& val) {
    if (const auto* sv = std::get_if<aero::rs_rt::StringValue>(&val)) {
        return sv->str();
    }
    if (const auto* ref = std::get_if<aero::rs_rt::ObjectRef>(&val);
        ref && ref->valid() && ref->kind == aero::rs_rt::ObjectKind::String) {
        if (const auto opt = host.Domains().stringViewAcrossDomains(*ref)) {
            return std::string(opt->data(), opt->size());
        }
    }
    return {};
}

[[nodiscard]] std::size_t CountUniqueColors(const std::vector<std::uint8_t>& rgba) {
    std::unordered_set<std::uint32_t> unique;
    for (std::size_t i = 0u; i + 3u < rgba.size(); i += 4u) {
        const std::uint32_t c =
            static_cast<std::uint32_t>(rgba[i]) |
            (static_cast<std::uint32_t>(rgba[i + 1u]) << 8u) |
            (static_cast<std::uint32_t>(rgba[i + 2u]) << 16u) |
            (static_cast<std::uint32_t>(rgba[i + 3u]) << 24u);
        unique.insert(c);
    }
    return unique.size();
}

void TestZeroCopyBamlMount() {
    std::cout << "[Test 1] Zero-Copy ABML v1.1 Mount (0 B Resident Heap)...\n";
    std::ostringstream xml;
    xml << "<StackPanel xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' "
        << "xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml' Spacing='4'>";
    for (int i = 0; i < 400; ++i) {
        xml << "<Border x:Name='Item_" << i << "' Padding='8,4,8,4' Background='#FF1E293B'>"
            << "<TextBlock Text='Row " << i << "' Foreground='#FFF8FAFC' FontSize='14'/>"
            << "</Border>";
    }
    xml << "</StackPanel>";

    aero::AeroBamlModule src;
    Require(aero::CompileXmlToBaml(xml.str(), src), "CompileXmlToBaml failed");
    std::vector<std::uint8_t> wire;
    aero::SerializeBaml(src, wire, aero::BamlHeaderFlag_TrustedContainer);

    alignas(64) std::vector<std::uint8_t> alignedStorage(wire.size() + 64u, 0u);
    std::uintptr_t rawAddr = reinterpret_cast<std::uintptr_t>(alignedStorage.data());
    const std::size_t shift = (64u - (rawAddr & 63u)) & 63u;
    std::uint8_t* alignedPtr = alignedStorage.data() + shift;
    std::memcpy(alignedPtr, wire.data(), wire.size());

    const auto t0 = std::chrono::steady_clock::now();
    aero::AeroBamlModule zcMod;
    const bool ok = aero::MountZeroCopyBaml(alignedPtr, wire.size(), zcMod);
    const auto t1 = std::chrono::steady_clock::now();
    const double mountUs = std::chrono::duration<double, std::micro>(t1 - t0).count();

    std::cout << std::fixed << std::setprecision(2)
              << "  [BENCH] Zero-Copy ABML Mount (" << zcMod.Nodes().size() << " nodes, "
              << (wire.size() / 1024.0) << " KB): " << mountUs << " us, ResidentHeap="
              << zcMod.ResidentBytes() << " B\n";

    Require(ok, "MountZeroCopyBaml failed");
    Require(zcMod.IsZeroCopy(), "Expected IsZeroCopy() == true");
    Require(zcMod.ResidentBytes() == 0u, "Zero-copy ABML module must report 0 resident heap bytes");
    Require(zcMod.MappedBytes() == wire.size(), "MappedBytes mismatch");
    Require(zcMod.Nodes().size() == src.Nodes().size(), "Zero-copy node count mismatch");
    Require(zcMod.GetNameValId(1u) > 0, "WellKnownIds x:Name lookup failed on zero-copy module");
    Require(zcMod.GetString(static_cast<std::uint32_t>(zcMod.GetNameValId(1u))) == "Item_0",
        "Zero-copy x:Name string mismatch");
}

void TestPureSatelliteDllPeSectionDiscovery() {
    std::cout << "[Test 2] Pure-Data Satellite DLL (.aerors PE Section Direct Scan)...\n";
    aero::ClearAllBamlStreamsForTesting();
    aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
    aero::AeroResourceRegistry::Global().ClearAll();

    std::string loadErr;
    const auto sat = aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(
        fs::path(AERO_TEST_SATELLITE_DLL), &loadErr);
    Require(sat != nullptr, "LoadAssemblyDll failed on satellite DLL: " + loadErr);
    if (!sat) {
        return;
    }

#if defined(_WIN32)
    Require(sat->channel == aero::AssemblyDiscoveryChannel::PeSectionAerors,
        "Expected pure satellite DLL to be discovered via PeSectionAerors channel");
    Require(sat->header == nullptr,
        "Pure satellite DLL must not require exported aero_assembly_get_header");
#endif
    Require(sat->assemblyName == "Aero.Themes.Satellite",
        "Unexpected satellite assemblyName: " + sat->assemblyName);
    Require(sat->resourcePack != nullptr && sat->resourcePack->EntryCount() >= 1u,
        "Satellite DLL resourcePack missing entries");

    const std::string hostXaml = R"XML(
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        x:Class="SatTest.SatWindow" Width="400" Height="240">
    <Border x:Name="CardBorder" Padding="16">
        <TextBlock Text="Satellite Theme Ready" FontSize="18"/>
    </Border>
</Window>
)XML";

    const std::string hostRs = R"RS(
module SatTest;
import Aero.UI;

public partial class SatWindow : Window {
    public SatWindow() {
        InitializeComponent();
    }

    public bool ApplySatelliteTheme() {
        ResourceDictionary dict = XamlReader.LoadResourceDictionary(
            "pack://application:,,,/Aero.Themes.Satellite;component/Theme/NeonTheme.xaml");
        if (dict == null) { return false; }
        Brush accent = dict.Get("NeonSatelliteAccentBrush") as Brush;
        if (accent == null) { return false; }
        CardBorder.Background = accent;
        return true;
    }
}
)RS";

    aero::AeroV3CompileInput ci;
    ci.useStdlibDll = true;
    ci.stdlibDllPath = AERO_STDLIB_DLL_PATH;
    ci.includeStdlib = true;
    ci.optimizeBytecode = true;
    ci.xamlPath = "SatWindow.xaml";
    ci.xamlContent = hostXaml;
    ci.scriptSources.push_back(aero::SourceFile{"SatWindow.rs", hostRs});

    aero::AeroAppHostConfig cfg;
    cfg.viewportWidth = 400u;
    cfg.viewportHeight = 240u;
    cfg.headless = true;
    cfg.preferSoftwareRasterizer = true;

    aero::AeroAppHost host(cfg);
    Require(host.LoadAssemblyDll(fs::path(AERO_TEST_SATELLITE_DLL)),
        "host.LoadAssemblyDll(satellite) failed");
    std::string compErr;
    Require(host.CompileAndLoad(ci, &compErr), "SatWindow compile failed: " + compErr);
    host.StepFrame(0.016f, true);

    aero::UnifiedValue ret{};
    Require(host.InvokeScriptMethod(
                host.RootScriptObject(), "ApplySatelliteTheme", {}, &ret, aero::DomainKind::UiPresentation),
        "Invoke ApplySatelliteTheme failed");
    bool okTheme = false;
    (void)ret.tryGetBool(okTheme);
    Require(okTheme, "ApplySatelliteTheme returned false");
    Require(aero::GetTotalResidentBamlStreamBytes() == 0u,
        "Satellite .aerors ABML dictionary must execute with 0 B resident heap copy");
    Require(aero::GetTotalMappedBamlStreamBytes() > 0u,
        "Expected positive mapped .aerors BAML bytes");
}

void TestExtensionControlsAssemblyDllCompileAndRuntime() {
    std::cout << "[Test 3] Full Extension Controls Assembly DLL (--ref-dll + Themes/Generic.xaml + Runtime ABML)...\n";
    aero::ClearAllBamlStreamsForTesting();
    aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
    aero::AeroResourceRegistry::Global().ClearAll();

    const std::string appXaml = R"XML(
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        xmlns:ext="clr-namespace:SampleBadgeControls;assembly=SampleBadgeControls"
        x:Class="ExtConsumer.ConsumerWindow"
        Width="640" Height="360" Background="#FF0B1120">
    <StackPanel Spacing="12" Margin="16">
        <ext:BadgeCard x:Name="CompiledBadge" BadgeTag="AOT_WIRED">
            <TextBlock Text="Compiled Extension Control" Foreground="#FFFFFFFF" FontSize="16"/>
        </ext:BadgeCard>
        <ContentControl x:Name="DynamicSlot"/>
    </StackPanel>
</Window>
)XML";

    const std::string appRs = R"RS(
module ExtConsumer;
import Aero.UI;
import SampleBadgeControls;

public partial class ConsumerWindow : Window {
    public ConsumerWindow() {
        InitializeComponent();
    }

    public string VerifyExtensionFeatures() {
        string ver = BadgeMetrics.FormatVersion(3, 2);
        UIElement dyn = XamlReader.Parse(
            "<BadgeCard xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' BadgeTag='RT_WIRED'>" +
            "<TextBlock Text='Runtime Factory Badge' Foreground='#FFFFFFFF'/></BadgeCard>");
        if (dyn == null) { return "DYN_NULL"; }
        BadgeCard bc = dyn as BadgeCard;
        if (bc == null) { return "CAST_FAIL"; }
        DynamicSlot.SetContent(bc);
        if (CompiledBadge == null || CompiledBadge.Background == null) {
            return "GENERIC_STYLE_MISSING";
        }
        return ver + ":" + CompiledBadge.BadgeTag + ":" + bc.BadgeTag;
    }
}
)RS";

    aero::AeroV3CompileInput ci;
    ci.useStdlibDll = true;
    ci.stdlibDllPath = AERO_STDLIB_DLL_PATH;
    ci.includeStdlib = true;
    ci.optimizeBytecode = true;
    ci.referencedAssemblyDllPaths.push_back(AERO_TEST_EXT_CONTROLS_DLL);
    ci.xamlPath = "ConsumerWindow.xaml";
    ci.xamlContent = appXaml;
    ci.scriptSources.push_back(aero::SourceFile{"ConsumerWindow.rs", appRs});

    aero::AeroAppHostConfig cfg;
    cfg.viewportWidth = 640u;
    cfg.viewportHeight = 360u;
    cfg.headless = true;
    cfg.preferSoftwareRasterizer = true;

    aero::AeroAppHost host(cfg);
    std::string err;
    const bool okConsumer = host.CompileAndLoad(ci, &err);
    Require(okConsumer, "ConsumerWindow CompileAndLoad failed: " + err);
    host.StepFrame(0.016f, true);

    aero::UnifiedValue ret{};
    Require(host.InvokeScriptMethod(
                host.RootScriptObject(), "VerifyExtensionFeatures", {}, &ret, aero::DomainKind::UiPresentation),
        "Invoke VerifyExtensionFeatures failed");
    const std::string summary = ExtractStringResult(host, ret);
    Require(summary == "EXT-V3.2:AOT_WIRED:RT_WIRED",
        "Unexpected VerifyExtensionFeatures result: '" + summary + "'");

    host.StepFrame(0.016f, true);
    std::vector<std::uint8_t> rgba;
    Require(host.RenderHeadlessRgba(640u, 360u, rgba) && CountUniqueColors(rgba) >= 8u,
        "Extension control headless render produced blank/insufficient colors");
}

void TestSingleFileArb2GalleryZeroDiskXaml() {
    std::cout << "[Test 4] Single-File ARB2 (ARBC + Embedded ARPK) Gallery with ZERO Disk XAML/Assets...\n";
    aero::ClearAllBamlStreamsForTesting();
    aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
    aero::AeroResourceRegistry::Global().ClearAll();

    std::error_code ec;
    const fs::path isolatedDir = fs::temp_directory_path(ec) / "aero_isolated_arb2_gallery_test";
    fs::remove_all(isolatedDir, ec);
    fs::create_directories(isolatedDir, ec);

    const fs::path packedArbc = isolatedDir / "gallery_single_file.arbc";
    const fs::path galleryDir = fs::path(AERO_SAMPLES_DIR) / "Gallery";

    const auto tc0 = std::chrono::steady_clock::now();
    const int rc = RunCompilerCli({
        "--sample-dir", galleryDir.generic_string(),
        "--stdlib", AERO_STDLIB_DIR,
        "--pack-baml",
        "--O2",
        "--out-arbc", packedArbc.generic_string()
    });
    const auto tc1 = std::chrono::steady_clock::now();
    Require(rc == 0 && fs::is_regular_file(packedArbc, ec),
        "aero-compiler --pack-baml --out-arbc failed on Samples/Gallery");
    if (rc != 0) {
        fs::remove_all(isolatedDir, ec);
        return;
    }

    // Switch working directory to isolatedDir outside repository so zero loose .xaml/.ttf/.png files can be found!
    const fs::path savedCwd = fs::current_path(ec);
    fs::current_path(isolatedDir, ec);

    {
        aero::AeroAppHostConfig cfg;
        cfg.viewportWidth = 1280u;
        cfg.viewportHeight = 720u;
        cfg.headless = true;
        cfg.preferSoftwareRasterizer = true;

        const auto tl0 = std::chrono::steady_clock::now();
        aero::AeroAppHost host(cfg);
        const bool loaded = host.LoadProgramImageFile(packedArbc);
        const auto tl1 = std::chrono::steady_clock::now();
        Require(loaded, "Slim LoadProgramImageFile(gallery_single_file.arbc) failed: " + host.LastError());

        if (loaded) {
            host.StepFrame(0.016f, true);

            const aero::ObjectRef root = host.RootScriptObject();
            aero::UnifiedValue themeRet{};
            const std::vector<aero::UnifiedValue> themeArgs{
                aero::UnifiedValue{aero::rs_rt::StringValue{std::string_view("Dark")}},
                aero::UnifiedValue{aero::rs_rt::StringValue{std::string_view("Crimson")}}
            };
            Require(host.InvokeScriptMethod(root, "UpdateTheme", themeArgs, &themeRet, aero::DomainKind::UiPresentation),
                "Gallery UpdateTheme(Dark, Crimson) failed from embedded ARPK");

            for (const char* page : {"Button", "ComboBox", "Image"}) {
                aero::UnifiedValue pageRet{};
                const std::vector<aero::UnifiedValue> pageArgs{
                    aero::UnifiedValue{aero::rs_rt::StringValue{std::string_view(page)}}
                };
                const bool invOk = host.InvokeScriptMethod(
                    root, "SelectSampleByName", pageArgs, &pageRet, aero::DomainKind::UiPresentation);
                bool loadedPage = false;
                (void)pageRet.tryGetBool(loadedPage);
                Require(invOk && loadedPage,
                    std::string("Gallery SelectSampleByName('") + page + "') failed with zero disk XAML");
                host.StepFrame(0.016f, true);
            }

            std::vector<std::uint8_t> rgba;
            Require(host.RenderHeadlessRgba(1280u, 720u, rgba), "Gallery headless render failed");
            const std::size_t uniqueCols = CountUniqueColors(rgba);
            std::cout << std::fixed << std::setprecision(2)
                      << "  [BENCH] Gallery Single-File ARB2 Size: "
                      << (static_cast<double>(fs::file_size(packedArbc, ec)) / (1024.0 * 1024.0)) << " MB"
                      << " | Pack+Compile: " << std::chrono::duration<double, std::milli>(tc1 - tc0).count() << " ms"
                      << " | Cold Mount+Init: " << std::chrono::duration<double, std::milli>(tl1 - tl0).count() << " ms"
                      << " | UniqueColors: " << uniqueCols
                      << " | MappedBamlKB: " << (aero::GetTotalMappedBamlStreamBytes() / 1024.0) << "\n";
            Require(uniqueCols >= 150u,
                "Expected rich multi-color Gallery output from single-file ARB2, got " + std::to_string(uniqueCols));
            Require(aero::GetTotalMappedBamlStreamBytes() > 10000u,
                "ExpectedGallery themes and subpages to execute from zero-copy mapped ABML streams");
        }
    }

    fs::current_path(savedCwd, ec);
    fs::remove_all(isolatedDir, ec);
}

void TestHostFfiSignatureGuardAndCApi() {
    std::cout << "[Test 5] Automatic Aero.Native FFI Signature Guard & C99 API...\n";

    const std::uint8_t dummyBc[8] = {0};
    AeroAssemblyDllHeader badHdr{};
    badHdr.magic = AERO_ASSEMBLY_DLL_MAGIC;
    badHdr.abiVersion = AERO_ASSEMBLY_DLL_ABI_VERSION;
    badHdr.structSize = static_cast<std::uint32_t>(sizeof(AeroAssemblyDllHeader));
    badHdr.flags = AERO_ASM_FLAG_HAS_ARBC_MODULES;
    badHdr.realscriptSdkCompatVersion = realscript::kSdkCompatibilityVersion;
    badHdr.hostFfiSignatureHash64 = AERO_NATIVE_FFI_SIGNATURE_HASH64 ^ 0xDEADULL;
    badHdr.assemblyName = "StaleFfiTestAssembly";
    badHdr.bytecodeBytes = dummyBc;
    badHdr.bytecodeSize = sizeof(dummyBc);

    std::string ffiErr;
    const auto rejected = aero::AssemblyRuntimeRegistry::Global().RegisterStaticAssembly(&badHdr, &ffiErr);
    Require(rejected == nullptr && ffiErr.find("FFI signature hash") != std::string::npos,
        "Expected automatic FFI signature mismatch rejection, got: '" + ffiErr + "'");

    // Verify C99 API pack & assembly mounting
    aero::AeroResourcePackBuilder builder;
    builder.SetAssemblyName("CApiTestPack");
    Require(builder.AddXamlAsBaml(
                "Cards/Hello.xaml",
                {},
                "<Border xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Width='80' Height='40'/>"),
        "AddXamlAsBaml failed");
    std::vector<std::uint8_t> arpkBytes;
    builder.Build(arpkBytes);

    Require(aero_view_mount_resource_pack_memory(
                nullptr, arpkBytes.data(), arpkBytes.size(), "CApiTestPack", false) == AERO_RESULT_OK,
        "aero_view_mount_resource_pack_memory failed");
    Require(aero::AeroResourceRegistry::Global().AssetExists("/CApiTestPack;component/Cards/Hello.xaml"),
        "Mounted C API pack entry not found via ;component/ URI");
    Require(aero_view_load_assembly(nullptr, AERO_TEST_SATELLITE_DLL) == AERO_RESULT_OK,
        "aero_view_load_assembly failed on satellite DLL");
}

void TestUnifiedSamplesDllAndViewerDualModes() {
    std::cout << "[Test 6] Unified aerogui_samples.dll (All 28 Samples) & aero-viewer (--dir vs --dll)...\n";

    std::error_code ec;
    const fs::path isolatedDir = fs::temp_directory_path(ec) / "aero_samples_dll_zero_disk_test";
    fs::remove_all(isolatedDir, ec);
    fs::create_directories(isolatedDir, ec);

    const fs::path srcSamplesDll(AERO_SAMPLES_DLL_PATH);
    const fs::path srcStdlibDll(AERO_STDLIB_DLL_PATH);
    const fs::path dstSamplesDll = isolatedDir / srcSamplesDll.filename();
    const fs::path dstStdlibDll = isolatedDir / srcStdlibDll.filename();

    Require(fs::copy_file(srcSamplesDll, dstSamplesDll, fs::copy_options::overwrite_existing, ec),
        "Failed to copy aerogui_samples.dll to isolated temp dir");
    Require(fs::copy_file(srcStdlibDll, dstStdlibDll, fs::copy_options::overwrite_existing, ec),
        "Failed to copy aerogui_stdlib.dll to isolated temp dir");

    std::vector<aero::AeroSampleCatalogEntry> catalog;
    std::string catErr;
    Require(aero::AeroAppHost::ListSamplesInAssemblyDll(dstSamplesDll, catalog, &catErr),
        "ListSamplesInAssemblyDll failed: " + catErr);
    Require(catalog.size() == 29u,
        "Expected 29 packaged samples (24 top-level incl. MotionGameDemo + 5 V3) in aerogui_samples.dll, got " +
            std::to_string(catalog.size()));

    const fs::path savedCwd = fs::current_path(ec);
    fs::current_path(isolatedDir, ec);

    const auto tSweep0 = std::chrono::steady_clock::now();
    std::size_t passedSamples = 0u;
    for (const auto& entry : catalog) {
        aero::AeroAppHostConfig cfg;
        cfg.viewportWidth = 320u;
        cfg.viewportHeight = 200u;
        cfg.headless = true;
        cfg.preferSoftwareRasterizer = true;

        aero::AeroAppHost host(cfg);
        const bool okLoad = host.LoadSampleFromAssemblyDll(
            dstSamplesDll, entry.sampleId, dstStdlibDll.generic_string());
        Require(okLoad,
            "LoadSampleFromAssemblyDll('" + entry.sampleId + "') failed: " + host.LastError());
        if (!okLoad) {
            continue;
        }
        host.StepFrame(0.016f, true);
        if (entry.sampleId == "Gallery") {
            const aero::ObjectRef root = host.RootScriptObject();
            aero::UnifiedValue ret{};
            const std::vector<aero::UnifiedValue> args{
                aero::UnifiedValue{aero::rs_rt::StringValue{std::string_view("Image")}}
            };
            Require(host.InvokeScriptMethod(root, "SelectSampleByName", args, &ret, aero::DomainKind::UiPresentation),
                "Gallery SelectSampleByName('Image') failed in aerogui_samples.dll mode");
            host.StepFrame(0.016f, true);
        }
        std::vector<std::uint8_t> rgba;
        const bool okRender = host.RenderHeadlessRgba(320u, 200u, rgba);
        const std::size_t cols = CountUniqueColors(rgba);
        Require(okRender && cols >= 3u,
            "Headless render from aerogui_samples.dll blank for '" + entry.sampleId +
                "' (uniqueColors=" + std::to_string(cols) + ")");
        if (okRender && cols >= 3u) {
            ++passedSamples;
        }
    }
    const auto tSweep1 = std::chrono::steady_clock::now();
    std::cout << std::fixed << std::setprecision(2)
              << "  [BENCH] aerogui_samples.dll Size: "
              << (static_cast<double>(fs::file_size(dstSamplesDll, ec)) / (1024.0 * 1024.0)) << " MB"
              << " | Loaded & Rendered " << passedSamples << "/" << catalog.size()
              << " samples with zero loose files in "
              << std::chrono::duration<double, std::milli>(tSweep1 - tSweep0).count() << " ms\n";

    fs::current_path(savedCwd, ec);

    // Verify aero-viewer CLI in BOTH --dir mode and --dll mode (plus --list-samples)
    const fs::path viewerExe(AERO_VIEWER_EXE);
    const fs::path outDirPpm = isolatedDir / "viewer_dir_gallery.ppm";
    const fs::path outDllPpm = isolatedDir / "viewer_dll_gallery.ppm";

    const int rcList = RunExecutableCli(
        viewerExe, {"--dll", dstSamplesDll.string(), "--list-samples"}, isolatedDir);
    Require(rcList == 0, "aero-viewer --dll --list-samples exited with non-zero code " + std::to_string(rcList));

    const int rcDll = RunExecutableCli(
        viewerExe,
        {"--dll", dstSamplesDll.string(),
         "--stdlib-dll", dstStdlibDll.string(),
         "--sample", "Gallery",
         "--headless", "--frames", "2", "--width", "640", "--height", "400",
         "--out", outDllPpm.string()},
        isolatedDir);
    Require(rcDll == 0 && fs::is_regular_file(outDllPpm, ec) && fs::file_size(outDllPpm, ec) > 100000u,
        "aero-viewer --dll aerogui_samples.dll --sample Gallery failed (rc=" + std::to_string(rcDll) + ")");

    const fs::path galleryDir = fs::path(AERO_SAMPLES_DIR) / "Gallery";
    const int rcDir = RunExecutableCli(
        viewerExe,
        {"--dir", galleryDir.string(),
         "--stdlib-dll", srcStdlibDll.string(),
         "--headless", "--frames", "2", "--width", "640", "--height", "400",
         "--out", outDirPpm.string()});
    Require(rcDir == 0 && fs::is_regular_file(outDirPpm, ec) && fs::file_size(outDirPpm, ec) > 100000u,
        "aero-viewer --dir Samples/Gallery failed (rc=" + std::to_string(rcDir) + ")");

    fs::remove_all(isolatedDir, ec);
}

void TestZeroCppAeroPkgManifestAndTransitiveSemVer() {
    std::cout << "[Test 7] Zero-C++ .aeropkg Build (aero-package.json + partial Reflection + Precompiled Generic.xaml + Transitive SemVer)...\n";
    aero::ClearAllBamlStreamsForTesting();
    aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
    aero::AeroResourceRegistry::Global().ClearAll();

    std::error_code ec;
    const fs::path rootDir = fs::path(AERO_TEST_TEMP_DIR) / "third_party_aeropkg_suite";
    fs::remove_all(rootDir, ec);
    const fs::path pkgADir = rootDir / "src" / "Acme.Primitives";
    const fs::path pkgBDir = rootDir / "src" / "Acme.Cards";
    const fs::path pkgOutDir = rootDir / "packages";
    fs::create_directories(pkgADir / "src", ec);
    fs::create_directories(pkgADir / "Resources" / "Themes", ec);
    fs::create_directories(pkgBDir / "src", ec);
    fs::create_directories(pkgBDir / "Resources" / "Themes", ec);
    fs::create_directories(pkgOutDir, ec);

    // Package A: Acme.Primitives v1.2.0 — uses [ContentProperty("Body")] and `partial` without manual GetTypeName/SetPropertyValue!
    (void)aero::test::WriteFileText(pkgADir / "aero-package.json", R"JSON({
  "name": "Acme.Primitives",
  "version": "1.2.0",
  "description": "Reference 3rd-party primitive control package",
  "sources": ["src/*.rs"],
  "resources": "Resources"
})JSON");
    (void)aero::test::WriteFileText(pkgADir / "src" / "MetricPill.rs", R"RS(
module Acme.Primitives;
import Aero.UI;

[ContentProperty("Body")]
public partial class MetricPill : Control {
    public string MetricLabel { get; set; } = "FPS";
    public object Body { get; set; } = null;

    public MetricPill() {
    }
}
)RS");
    (void)aero::test::WriteFileText(pkgADir / "Resources" / "Themes" / "Generic.xaml", R"XML(
<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                    xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
                    xmlns:local="clr-namespace:Acme.Primitives;assembly=Acme.Primitives">
    <Style TargetType="MetricPill">
        <Setter Property="Background" Value="#FF0E7490"/>
        <Setter Property="Padding" Value="10,4,10,4"/>
        <Setter Property="Template">
            <Setter.Value>
                <ControlTemplate TargetType="MetricPill">
                    <Border Background="{TemplateBinding Background}"
                            Padding="{TemplateBinding Padding}"
                            CornerRadius="6">
                        <ContentPresenter Content="{TemplateBinding Body}"/>
                    </Border>
                </ControlTemplate>
            </Setter.Value>
        </Setter>
    </Style>
</ResourceDictionary>
)XML");

    // Package B: Acme.Cards v2.0.0 — depends on Acme.Primitives@^1.1.0
    (void)aero::test::WriteFileText(pkgBDir / "aero-package.json", R"JSON({
  "name": "Acme.Cards",
  "version": "2.0.0",
  "description": "Composite cards depending on Acme.Primitives",
  "sources": ["src/*.rs"],
  "resources": "Resources",
  "dependencies": {
    "Acme.Primitives": "^1.1.0"
  }
})JSON");
    (void)aero::test::WriteFileText(pkgBDir / "src" / "DashboardCard.rs", R"RS(
module Acme.Cards;
import Aero.UI;
import Acme.Primitives;

public partial class DashboardCard : ContentControl {
    public string CardTitle { get; set; } = "Untitled";

    public DashboardCard() {
    }

    public static MetricPill CreateDefaultPill(string label) {
        var p = new MetricPill();
        p.MetricLabel = label;
        return p;
    }
}
)RS");
    (void)aero::test::WriteFileText(pkgBDir / "Resources" / "Themes" / "Generic.xaml", R"XML(
<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                    xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
                    xmlns:local="clr-namespace:Acme.Cards;assembly=Acme.Cards">
    <Style TargetType="DashboardCard">
        <Setter Property="Background" Value="#FF1E293B"/>
        <Setter Property="Padding" Value="12"/>
        <Setter Property="Template">
            <Setter.Value>
                <ControlTemplate TargetType="DashboardCard">
                    <Border Background="{TemplateBinding Background}" Padding="{TemplateBinding Padding}" CornerRadius="8">
                        <ContentPresenter Content="{TemplateBinding Content}"/>
                    </Border>
                </ControlTemplate>
            </Setter.Value>
        </Setter>
    </Style>
</ResourceDictionary>
)XML");

    const fs::path pkgAFile = pkgOutDir / "Acme.Primitives.aeropkg";
    const fs::path pkgBFile = pkgOutDir / "Acme.Cards.aeropkg";

    const int rcA = RunCompilerCli({
        "--build-package", pkgADir.generic_string(),
        "--emit-package", pkgAFile.generic_string(),
        "--stdlib-dll", AERO_STDLIB_DLL_PATH,
        "--stdlib", AERO_STDLIB_DIR
    });
    Require(rcA == 0 && fs::is_regular_file(pkgAFile, ec),
        "aero-compiler --build-package failed for Acme.Primitives.aeropkg");

    const int rcB = RunCompilerCli({
        "--build-package", pkgBDir.generic_string(),
        "--emit-package", pkgBFile.generic_string(),
        "--stdlib-dll", AERO_STDLIB_DLL_PATH,
        "--stdlib", AERO_STDLIB_DIR,
        "--package-dir", pkgOutDir.generic_string()
    });
    Require(rcB == 0 && fs::is_regular_file(pkgBFile, ec),
        "aero-compiler --build-package failed for Acme.Cards.aeropkg");

    if (rcA == 0 && rcB == 0) {
        // Verify APKG binary magic & 64-byte section alignment
        auto mappedPkgB = aero::MappedReadOnlyFile::Open(pkgBFile);
        Require(mappedPkgB != nullptr && mappedPkgB->Size() >= sizeof(AeroPackageFileHeader),
            "Failed to mmap Acme.Cards.aeropkg");
        if (mappedPkgB) {
            const auto* hdr = reinterpret_cast<const AeroPackageFileHeader*>(mappedPkgB->Data());
            Require(hdr->magic == AERO_PACKAGE_FILE_MAGIC && hdr->abiVersion == AERO_PACKAGE_FILE_VERSION,
                "Invalid APKG header magic/version");
            Require((hdr->frontendPackOffset % 64u) == 0u &&
                    (hdr->bytecodeOffset % 64u) == 0u &&
                    (hdr->resourcePackOffset % 64u) == 0u,
                "APKG payload offsets must be 64-byte aligned");
        }

        aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
        aero::AssemblyRuntimeRegistry::Global().AddAssemblySearchDirectory(pkgOutDir.generic_string());

        aero::AeroV3CompileInput ci;
        ci.useStdlibDll = true;
        ci.stdlibDllPath = AERO_STDLIB_DLL_PATH;
        ci.includeStdlib = true;
        ci.packageSearchDirs.push_back(pkgOutDir.generic_string());
        ci.xamlPath = "ThirdPartyApp.xaml";
        ci.xamlContent = R"XML(
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        xmlns:cards="clr-namespace:Acme.Cards;assembly=Acme.Cards"
        xmlns:prim="clr-namespace:Acme.Primitives;assembly=Acme.Primitives"
        x:Class="ThirdPartyConsumer.MainWin"
        Width="480" Height="280" Background="#FF090D16">
    <Window.Resources>
        <Style x:Key="CustomLabelPill" TargetType="MetricPill">
            <Setter Property="MetricLabel" Value="STYLE_REFLECTED"/>
        </Style>
    </Window.Resources>
    <cards:DashboardCard x:Name="MainCard" CardTitle="Live Telemetry">
        <StackPanel Spacing="6">
            <prim:MetricPill x:Name="InnerPill" Style="{StaticResource CustomLabelPill}">
                <TextBlock Text="Styled Override" Foreground="#FFFFFFFF"/>
            </prim:MetricPill>
            <prim:MetricPill x:Name="ThemedPill">
                <TextBlock Text="120 FPS" Foreground="#FFFFFFFF"/>
            </prim:MetricPill>
        </StackPanel>
    </cards:DashboardCard>
</Window>
)XML";
        ci.scriptSources.push_back(aero::SourceFile{"ThirdPartyApp.rs", R"RS(
module ThirdPartyConsumer;
import Aero.UI;
import Acme.Cards;
import Acme.Primitives;

public partial class MainWin : Window {
    public MainWin() {
        InitializeComponent();
    }

    public string InspectState() {
        var extra = DashboardCard.CreateDefaultPill("API_OK");
        bool hasGenericBg = MainCard != null && MainCard.Background != null && ThemedPill != null && ThemedPill.Background != null;
        return MainCard.CardTitle + "|" + InnerPill.MetricLabel + "|" + extra.MetricLabel + "|" + (hasGenericBg ? "THEME_OK" : "NO_THEME");
    }
}
)RS"});

        aero::AeroAppHostConfig cfg;
        cfg.viewportWidth = 480u;
        cfg.viewportHeight = 280u;
        cfg.headless = true;
        cfg.preferSoftwareRasterizer = true;

        aero::AeroAppHost host(cfg);
        std::string err;
        const bool okThirdParty = host.CompileAndLoad(ci, &err);
        Require(okThirdParty, "ThirdPartyConsumer CompileAndLoad failed: " + err);
        host.StepFrame(0.016f, true);

        aero::UnifiedValue ret{};
        Require(host.InvokeScriptMethod(host.RootScriptObject(), "InspectState", {}, &ret, aero::DomainKind::UiPresentation),
            "Invoke InspectState failed");
        const std::string stateStr = ExtractStringResult(host, ret);
        Require(stateStr == "Live Telemetry|STYLE_REFLECTED|API_OK|THEME_OK",
            "Unexpected third-party .aeropkg state: '" + stateStr + "'");

        // Verify SemVer constraint rejection: build incompatible Acme.Primitives v2.0.0 in separate dir
        const fs::path badPkgDir = rootDir / "bad_packages";
        fs::create_directories(badPkgDir, ec);
        fs::copy_file(pkgBFile, badPkgDir / "Acme.Cards.aeropkg", fs::copy_options::overwrite_existing, ec);
        const int rcBadA = RunCompilerCli({
            "--build-package", pkgADir.generic_string(),
            "--version", "2.0.0",
            "--emit-package", (badPkgDir / "Acme.Primitives.aeropkg").generic_string(),
            "--stdlib-dll", AERO_STDLIB_DLL_PATH,
            "--stdlib", AERO_STDLIB_DIR
        });
        Require(rcBadA == 0, "Failed building Acme.Primitives v2.0.0 for SemVer mismatch test");
        aero::AssemblyRuntimeRegistry::Global().ClearCacheForTesting();
        (void)aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(badPkgDir / "Acme.Primitives.aeropkg", &err);
        std::string semverErr;
        const auto badLoad = aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(badPkgDir / "Acme.Cards.aeropkg", &semverErr);
        Require(badLoad == nullptr && semverErr.find("^1.1.0") != std::string::npos,
            "Expected SemVer mismatch rejection when loading Acme.Cards against Acme.Primitives 2.0.0, got: " + semverErr);
    }

    fs::remove_all(rootDir, ec);
}

void TestStandaloneAeroStudioAndOfficialPackages() {
    std::cout << "[Test 8] Official .aeropkg Packages (Toolkit / CustomControls)...\n";
    std::error_code ec;
#if defined(AERO_PACKAGES_BIN_DIR)
    const fs::path pkgBinDir(AERO_PACKAGES_BIN_DIR);
    for (const char* pkgName : {"Aero.UI.Motion.aeropkg", "Aero.UI.Toolkit.aeropkg", "Aero.Samples.CustomControls.aeropkg"}) {
        const fs::path p = pkgBinDir / pkgName;
        Require(fs::is_regular_file(p, ec) && fs::file_size(p, ec) > 256u,
            std::string("Missing built .aeropkg package: ") + p.generic_string());
    }
#endif
}

} // namespace

int main() {
#if defined(AERO_HAS_MOTION_EXTENSION)
    aero::motion::RegisterMotionExtension();
#endif
    TestZeroCopyBamlMount();
    TestPureSatelliteDllPeSectionDiscovery();
    TestExtensionControlsAssemblyDllCompileAndRuntime();
    TestSingleFileArb2GalleryZeroDiskXaml();
    TestHostFfiSignatureGuardAndCApi();
    TestUnifiedSamplesDllAndViewerDualModes();
    TestZeroCppAeroPkgManifestAndTransitiveSemVer();
    TestStandaloneAeroStudioAndOfficialPackages();

    if (gFailures != 0) {
        std::cerr << "[FAIL] v3_arpk_and_assembly_dll_tests failed with " << gFailures << " error(s).\n";
        return 1;
    }
    std::cout << "[PASS] All v3_arpk_and_assembly_dll_tests passed!\n";
    return 0;
}
