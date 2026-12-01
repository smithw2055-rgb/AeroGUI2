#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "AeroNativeFfiHash.h"
#include "aero/asset/AeroPackageManifest.hpp"
#include "aero/asset/AeroResourcePack.hpp"
#include "aero/compiler/AeroAssemblyAbi.h"
#include "aero/compiler/AeroCompilerV3.hpp"
#include "aero/compiler/StdlibDllAbi.h"
#include "aero/compiler/StdlibDllLoader.hpp"
#include "aero/compiler/StdlibModulePack.hpp"
#include "aero/compiler/XamlSchemaDef.hpp"
#include "aero/compiler/XamlToRsEmitter.hpp"
#include "aero/core/ArbcCodec.hpp"
#include "aero/core/StringUtils.hpp"
#include "aero/runtime/AssemblyRuntimeRegistry.hpp"
#include "aero/visual/XamlBinaryStream.hpp"
#include "realscript/Version.h"
#include "realscript/bytecode/Bytecode.h"
#include "realscript/bytecode/Lz4Codec.h"
#include "realscript/compiler/Compilation.h"
#include "realscript/compiler/PrecompiledModule.h"
#include "realscript/compiler/StandardMacros.h"
#include "realscript/diagnostics/Diagnostic.h"
#include "realscript/optimization/Optimizer.h"

namespace {

[[nodiscard]] bool ReadFileText(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

[[nodiscard]] bool WriteFileBytes(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return out.good();
}

[[nodiscard]] std::string ReadEnvString(const char* name) {
    if (!name || name[0] == '\0') {
        return {};
    }
#ifdef _MSC_VER
    char* buf = nullptr;
    std::size_t len = 0u;
    std::string out;
    if (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr) {
        if (buf[0] != '\0') {
            out = buf;
        }
        std::free(buf);
    }
    return out;
#else
    if (const char* val = std::getenv(name); val != nullptr && val[0] != '\0') {
        return std::string(val);
    }
    return {};
#endif
}

[[nodiscard]] std::filesystem::path ResolveExecutableDir(const char* argv0) {
#if defined(_WIN32)
    wchar_t modulePath[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
    if (len > 0u && len < std::size(modulePath)) {
        return std::filesystem::path(modulePath).parent_path();
    }
#endif
    if (argv0 && argv0[0] != '\0') {
        std::error_code ec;
        const auto absPath = std::filesystem::absolute(std::filesystem::path(argv0), ec);
        if (!ec && absPath.has_parent_path()) {
            return absPath.parent_path();
        }
        const std::filesystem::path fallback(argv0);
        if (fallback.has_parent_path()) {
            return fallback.parent_path();
        }
    }
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

void PrintUsage() {
    std::printf(
        "aero-compiler v3.0 - AeroGUI XAML & RealScript AOT/Bytecode Compiler\n"
        "Usage: aero-compiler [options]\n"
        "  --xaml <file.xaml>        Input XAML file (repeatable; first or MainWindow is primary)\n"
        "  --rs <file.rs|file.cs>    Input RealScript / C#-compat script file (repeatable)\n"
        "  --out-rs <file.g.rs>      Write generated partial .g.rs code to file\n"
        "  --out-dir <dir>           Output directory for bytecode bundle & generated files\n"
        "  --aot-cpp <stem|dir>      Emit C++17 AOT header/source (<stem>.h / <stem>.cpp)\n"
        "  --aot-ns <ns>             C++ namespace for AOT output (default: aero::aot_generated)\n"
        "  --aot-full-tiers          Emit full multi-tier AOT templates/accounting (disable TrustedReleaseOnly)\n"
        "  --aot-trusted-release-only  Emit slim TrustedReleaseOnly C++17 AOT output (default)\n"
        "  --emit-stdlib-dll-cpp <f> Emit self-contained stdlib DLL C++ data unit\n"
        "  --emit-assembly-dll-cpp <f> Emit extension Assembly DLL C++ data unit (code + .aerors ARPK)\n"
        "  --emit-satellite-dll-cpp <f> Emit pure-data satellite resource DLL C++ unit (.aerors section only)\n"
        "  --emit-package <f.aeropkg> Emit 64B-aligned platform-neutral .aeropkg control package\n"
        "  --build-package <dir|json> Build .aeropkg control package from directory or aero-package.json\n"
        "  --manifest <file.json>    Read package metadata, inputs, and dependencies from aero-package.json\n"
        "  --version <maj.min.pat>   Explicit semantic version for Assembly DLL or .aeropkg\n"
        "  --package-dir <dir>       Add control package search directory (repeatable)\n"
        "  --emit-samples-dll-cpp <f> Emit unified multi-sample Assembly DLL C++ unit from --samples-root\n"
        "  --samples-root <dir>      Root Samples/ directory for --emit-samples-dll-cpp\n"
        "  --out-arpk-obj <f.obj>    Emit 64B-aligned Win32 COFF .aerors object file for large ARPK payloads\n"
        "  --stdlib-dll <path>       Explicit aerogui_stdlib DLL path for --emit-samples-dll-cpp / compilation\n"
        "  --resources <dir>         Resource directory packed into .aerors section for Assembly/Satellite DLL\n"
        "  --ref-dll <ext.dll|.aeropkg> Reference upstream Extension Assembly or .aeropkg (repeatable; alias --ref)\n"
        "  --O2                      Enable aggressive MIR optimization\n"
        "  --O0                      Disable MIR optimization (for --emit-stdlib-dll-cpp)\n"
        "  --no-stdlib               Do not auto-load Aero.Native / Aero.UI stdlib pack\n"
        "  --stdlib <dir>            Path to stdlib root directory\n"
        "  --stdlib-packages <list>  Select stdlib packages (auto|core|controls|runtimexaml|workbench|gamehud|all)\n"
        "  --sample-dir <dir>        Discover XAML/script/asset inputs from a sample directory\n"
        "  --compiled-xaml-catalog   Compile Data/Samples, Theme brushes, and Language dictionaries into catalog\n"
        "  --compile-baml <in.xaml>  Precompile single XAML file into binary ABML stream (with --out <f.abml>)\n"
        "  --pack-resources <dir>    Build 64B-aligned ARPK v1 resource pack (ABML + fonts/images/rive/audio)\n"
        "  --assembly-name <name>    Assembly identifier embedded into ARPK / Assembly DLL\n"
        "  --pack-baml               Embed precompiled ARPK resource pack into --out-arbc (ARB2 single-file mode)\n"
        "  --out <file>              Output file path for --compile-baml or --pack-resources\n"
        "  --out-arbc <file.arbc>    Write linked precompiled ARBC bytecode bundle\n"
        "  --cache-dir <dir>         Directory for persistent stdlib module cache\n"
        "  --no-cache                Disable persistent disk cache (overrides AERO_CACHE_DIR)\n"
        "  -h, --help                Show this help\n");
}

[[nodiscard]] bool ParseStdlibPackageCsv(std::string_view spec, std::uint32_t& outFlags) noexcept {
    if (spec.empty() || aero::str::EqualsIgnoreCase(spec, "auto")) {
        outFlags = aero::AeroStdlibPkg_Auto;
        return true;
    }
    std::uint32_t flags = 0u;
    std::size_t pos = 0u;
    while (pos < spec.size()) {
        const std::size_t comma = spec.find(',', pos);
        const std::string_view token = aero::str::Trim(
            comma == std::string_view::npos ? spec.substr(pos) : spec.substr(pos, comma - pos));
        if (!token.empty()) {
            if (aero::str::EqualsIgnoreCase(token, "core")) {
                flags |= aero::AeroStdlibPkg_Core;
            } else if (aero::str::EqualsIgnoreCase(token, "controls")) {
                flags |= aero::AeroStdlibPkg_Controls;
            } else if (aero::str::EqualsIgnoreCase(token, "runtimexaml") ||
                       aero::str::EqualsIgnoreCase(token, "runtime_xaml")) {
                flags |= aero::AeroStdlibPkg_RuntimeXaml;
            } else if (aero::str::EqualsIgnoreCase(token, "workbench")) {
                flags |= aero::AeroStdlibPkg_Workbench;
            } else if (aero::str::EqualsIgnoreCase(token, "gamehud") ||
                       aero::str::EqualsIgnoreCase(token, "game_hud")) {
                flags |= aero::AeroStdlibPkg_GameHud | aero::AeroStdlibPkg_Core;
            } else if (aero::str::EqualsIgnoreCase(token, "all")) {
                flags |= aero::AeroStdlibPkg_All;
            } else {
                return false;
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1u;
    }
    outFlags = flags;
    return true;
}

void DiscoverCompilerSampleDir(
    const std::filesystem::path& sampleDir,
    std::vector<std::string>& ioXamlFiles,
    std::vector<std::string>& ioScriptFiles,
    aero::AeroV3CompileInput& ioInput) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (sampleDir.empty() || !fs::is_directory(sampleDir, ec)) {
        return;
    }
    const fs::path root = sampleDir.lexically_normal();
    if (ioInput.resourceSearchRoot.empty()) {
        ioInput.resourceSearchRoot = root.generic_string();
    }
    auto toLower = [](std::string_view s) {
        std::string out(s);
        for (char& ch : out) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        return out;
    };
    auto addDir = [&](const fs::path& d) {
        std::error_code dEc;
        if (!fs::is_directory(d, dEc)) {
            return;
        }
        const std::string s = d.lexically_normal().generic_string();
        if (std::find(ioInput.resourceSearchPaths.begin(), ioInput.resourceSearchPaths.end(), s) ==
            ioInput.resourceSearchPaths.end()) {
            ioInput.resourceSearchPaths.push_back(s);
        }
    };
    addDir(root);
    addDir(root / "Data");
    addDir(root / "Data" / "Theme");
    addDir(root / "Data" / "Samples");
    fs::path probe = fs::absolute(root, ec);
    if (ec || probe.empty()) {
        probe = root;
    }
    for (int up = 0; up < 5 && !probe.empty(); ++up) {
        addDir(probe / "Theme" / "Data");
        addDir(probe / "Theme" / "Data" / "Theme");
        addDir(probe / "Samples" / "Theme" / "Data");
        addDir(probe / "Samples" / "Theme" / "Data" / "Theme");
        const fs::path parent = probe.parent_path();
        if (parent == probe) {
            break;
        }
        probe = parent;
    }

    for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        const fs::path p = entry.path().lexically_normal();
        const std::string ext = p.extension().string();
        const std::string fname = p.filename().string();
        const std::string lowerRel = toLower(p.lexically_relative(root).generic_string());
        if (aero::str::EqualsIgnoreCase(ext, ".xaml")) {
            if (aero::str::StartsWith(lowerRel, "data/samples/") ||
                aero::str::StartsWith(lowerRel, "samples/") ||
                aero::str::StartsWith(lowerRel, "data/theme/") ||
                aero::str::StartsWith(lowerRel, "theme/") ||
                aero::str::StartsWith(lowerRel, "data/pagepreviews/") ||
                aero::str::StartsWith(lowerRel, "pagepreviews/") ||
                aero::str::StartsWith(lowerRel, "data/controls/") ||
                aero::str::StartsWith(lowerRel, "controls/") ||
                aero::str::EqualsIgnoreCase(fname, "Resources.xaml") ||
                aero::str::StartsWith(toLower(fname), "language-")) {
                continue;
            }
            ioXamlFiles.push_back(p.generic_string());
        } else if ((aero::str::EqualsIgnoreCase(ext, ".rs") || aero::str::EqualsIgnoreCase(ext, ".cs")) &&
                   !aero::str::EndsWith(toLower(fname), ".g.rs")) {
            ioScriptFiles.push_back(p.generic_string());
        }
    }
    std::sort(ioXamlFiles.begin(), ioXamlFiles.end());
    std::sort(ioScriptFiles.begin(), ioScriptFiles.end());
}

[[nodiscard]] std::string RewriteAotHeaderInclude(
    std::string source,
    std::string_view headerFilename) {
    const std::string target = "#include \"realscript_aot_generated.h\"";
    const std::size_t pos = source.find(target);
    if (pos != std::string::npos) {
        source.replace(pos, target.size(), "#include \"" + std::string(headerFilename) + "\"");
    }
    return source;
}

void AppendWordArrayDefinition(
    std::ostringstream& out,
    const char* varName,
    const std::vector<std::uint8_t>& bytes) {
    const std::size_t wordCount = (bytes.size() + 7u) / 8u;
    out << "alignas(64) static const std::uint64_t " << varName << "["
        << (wordCount > 0u ? wordCount : 1u) << "] = {";
    if (wordCount == 0u) {
        out << "0ULL";
    } else {
        for (std::size_t w = 0u; w < wordCount; ++w) {
            if (w % 6u == 0u) {
                out << "\n    ";
            } else {
                out << " ";
            }
            std::uint64_t word = 0u;
            for (std::size_t b = 0u; b < 8u; ++b) {
                const std::size_t idx = w * 8u + b;
                if (idx < bytes.size()) {
                    word |= static_cast<std::uint64_t>(bytes[idx]) << (b * 8u);
                }
            }
            char hexBuf[32]{};
            std::snprintf(hexBuf, sizeof(hexBuf), "0x%016llxULL,",
                static_cast<unsigned long long>(word));
            out << hexBuf;
        }
        out << "\n";
    }
    out << "};\n\n";
}

void AppendSectionWordArrayDefinition(
    std::ostringstream& out,
    const char* declPrefix,
    const char* varName,
    const std::vector<std::uint8_t>& bytes) {
    const std::size_t wordCount = (bytes.size() + 7u) / 8u;
    out << declPrefix << " const std::uint64_t " << varName << "["
        << (wordCount > 0u ? wordCount : 1u) << "] = {";
    if (wordCount == 0u) {
        out << "0ULL";
    } else {
        for (std::size_t w = 0u; w < wordCount; ++w) {
            if (w % 6u == 0u) {
                out << "\n    ";
            } else {
                out << " ";
            }
            std::uint64_t word = 0u;
            for (std::size_t b = 0u; b < 8u; ++b) {
                const std::size_t idx = w * 8u + b;
                if (idx < bytes.size()) {
                    word |= static_cast<std::uint64_t>(bytes[idx]) << (b * 8u);
                }
            }
            char hexBuf[32]{};
            std::snprintf(hexBuf, sizeof(hexBuf), "0x%016llxULL,",
                static_cast<unsigned long long>(word));
            out << hexBuf;
        }
        out << "\n";
    }
    out << "};\n\n";
}

[[nodiscard]] std::string SanitizeIdentifier(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || (out.front() >= '0' && out.front() <= '9')) {
        out.insert(out.begin(), '_');
    }
    return out;
}

struct DiscoveredPackageClass final {
    std::string modName;
    std::string clsName;
    bool isPartial = false;
    bool isAbstract = false;
    bool isStatic = false;
    bool hasParameterizedCtorOnly = false;
    bool hasManualGetTypeName = false;
    bool hasManualSetProp = false;
    bool hasManualGetProp = false;
    bool hasStaticPackageInit = false;
    std::vector<aero::XamlSemanticPropInfo> ownPublicProps;
};

void ScanScriptForPackageClasses(
    std::string_view rawSource,
    const aero::XamlSemanticSchema& schema,
    std::vector<DiscoveredPackageClass>& outClasses,
    std::unordered_set<std::string>& ioModSet) {
    std::string curMod;
    DiscoveredPackageClass* activeCls = nullptr;
    int braceDepth = 0;
    int clsBraceDepth = -1;
    bool sawAnyCtor = false;
    bool sawZeroArgCtor = false;

    std::istringstream iss{std::string(rawSource)};
    std::string line;
    while (std::getline(iss, line)) {
        std::string_view t = aero::str::Trim(line);
        if (const std::size_t cmt = t.find("//"); cmt != std::string_view::npos) {
            t = aero::str::Trim(t.substr(0u, cmt));
        }
        if (t.empty()) continue;

        if (activeCls == nullptr && aero::str::StartsWith(t, "module ")) {
            const std::size_t semi = t.find(';');
            if (semi != std::string_view::npos) {
                curMod = std::string(aero::str::Trim(t.substr(7u, semi - 7u)));
                if (!curMod.empty()) ioModSet.insert(curMod);
            }
        }

        if (activeCls == nullptr && aero::str::StartsWith(t, "public ") &&
            t.find("class ") != std::string_view::npos) {
            const std::size_t clsKw = t.find("class ");
            const std::string_view mods = t.substr(0u, clsKw);
            std::string_view rest = aero::str::Trim(t.substr(clsKw + 6u));
            std::size_t nEnd = 0u;
            while (nEnd < rest.size() &&
                   (std::isalnum(static_cast<unsigned char>(rest[nEnd])) || rest[nEnd] == '_')) {
                ++nEnd;
            }
            if (nEnd > 0u && (nEnd >= rest.size() || rest[nEnd] != '<')) {
                DiscoveredPackageClass dc;
                dc.modName = curMod;
                dc.clsName = std::string(rest.substr(0u, nEnd));
                dc.isPartial = mods.find("partial ") != std::string_view::npos;
                dc.isAbstract = mods.find("abstract ") != std::string_view::npos;
                dc.isStatic = mods.find("static ") != std::string_view::npos;
                outClasses.push_back(std::move(dc));
                activeCls = &outClasses.back();
                clsBraceDepth = braceDepth + 1;
                sawAnyCtor = false;
                sawZeroArgCtor = false;
            }
        } else if (activeCls != nullptr) {
            if (t.find("GetTypeName(") != std::string_view::npos &&
                t.find("override ") != std::string_view::npos) {
                activeCls->hasManualGetTypeName = true;
            }
            if (t.find("SetPropertyValue(") != std::string_view::npos &&
                t.find("override ") != std::string_view::npos) {
                activeCls->hasManualSetProp = true;
            }
            if (t.find("GetPropertyValue(") != std::string_view::npos &&
                t.find("override ") != std::string_view::npos) {
                activeCls->hasManualGetProp = true;
            }
            if (t.find("__AeroPackageInit(") != std::string_view::npos &&
                t.find("public static void ") != std::string_view::npos) {
                activeCls->hasStaticPackageInit = true;
            }
            if (braceDepth == clsBraceDepth && aero::str::StartsWith(t, "public ")) {
                const std::string ctorPrefix = "public " + activeCls->clsName + "(";
                if (aero::str::StartsWith(t, ctorPrefix)) {
                    sawAnyCtor = true;
                    const std::size_t openP = ctorPrefix.size() - 1u;
                    const std::size_t closeP = t.find(')', openP + 1u);
                    if (closeP != std::string_view::npos) {
                        const std::string_view params = aero::str::Trim(t.substr(openP + 1u, closeP - openP - 1u));
                        if (params.empty() || params.find('=') != std::string_view::npos) {
                            sawZeroArgCtor = true;
                        }
                    }
                } else if (activeCls->isPartial &&
                           !aero::str::StartsWith(t, "public static ") &&
                           !aero::str::StartsWith(t, "public const ") &&
                           !aero::str::StartsWith(t, "public event ") &&
                           !aero::str::StartsWith(t, "public override ") &&
                           !aero::str::StartsWith(t, "public virtual ") &&
                           t.find('(') == std::string_view::npos) {
                    std::string_view mRest = aero::str::Trim(t.substr(7u));
                    const std::size_t sp = mRest.find(' ');
                    if (sp != std::string_view::npos) {
                        std::string_view nameRest = aero::str::Trim(mRest.substr(sp + 1u));
                        std::size_t mEnd = 0u;
                        while (mEnd < nameRest.size() &&
                               (std::isalnum(static_cast<unsigned char>(nameRest[mEnd])) || nameRest[mEnd] == '_')) {
                            ++mEnd;
                        }
                        if (mEnd > 0u) {
                            const std::string pName(nameRest.substr(0u, mEnd));
                            if (const auto* semProp = schema.FindProperty(activeCls->clsName, pName)) {
                                activeCls->ownPublicProps.push_back(*semProp);
                            }
                        }
                    }
                }
            }
        }

        for (char c : t) {
            if (c == '{') ++braceDepth;
            else if (c == '}') {
                --braceDepth;
                if (activeCls != nullptr && braceDepth < clsBraceDepth) {
                    if (sawAnyCtor && !sawZeroArgCtor) {
                        activeCls->hasParameterizedCtorOnly = true;
                    }
                    activeCls = nullptr;
                    clsBraceDepth = -1;
                }
            }
        }
    }
}

[[nodiscard]] bool IsReflectableDependencyType(
    std::string_view clsName,
    const aero::XamlSemanticSchema& schema) {
    const auto* ti = schema.FindType(clsName);
    if (!ti || ti->isEnum) return false;
    if (ti->isUIElement || ti->isControl) return true;
    std::unordered_set<std::string> visited;
    std::string cur = ti->baseTypeName;
    while (!cur.empty() && visited.insert(cur).second) {
        if (cur == "DependencyObject" || cur == "UIElement" || cur == "FrameworkElement" ||
            cur == "Control" || cur == "BehaviorBase" || cur == "TriggerAction" ||
            cur == "BehaviorTriggerBase") {
            return true;
        }
        const auto* bt = schema.FindType(cur);
        if (!bt) break;
        cur = bt->baseTypeName;
    }
    return false;
}

[[nodiscard]] std::string EmitPartialControlReflectionSource(
    const DiscoveredPackageClass& dc) {
    const bool needTypeName = !dc.hasManualGetTypeName;
    const bool needSet = !dc.hasManualSetProp && !dc.ownPublicProps.empty();
    const bool needGet = !dc.hasManualGetProp && !dc.ownPublicProps.empty();
    if (!needTypeName && !needSet && !needGet) {
        return {};
    }
    std::ostringstream rs;
    if (!dc.modName.empty()) {
        rs << "module " << dc.modName << ";\n";
    }
    rs << "import Aero.UI;\n\n";
    rs << "public partial class " << dc.clsName << " {\n";
    if (needTypeName) {
        rs << "    public override string GetTypeName() { return \"" << dc.clsName << "\"; }\n";
    }
    if (needSet) {
        rs << "    public override bool SetPropertyValue(string propName, DependencyObject value) {\n";
        for (const auto& p : dc.ownPublicProps) {
            if (!p.writable) continue;
            using PK = aero::XamlSemanticPropKind;
            if (p.kind == PK::String) {
                rs << "        if (propName == \"" << p.name << "\") { this." << p.name
                   << " = DependencyObject.UnboxString(value, this." << p.name << "); return true; }\n";
            } else if (p.kind == PK::Float) {
                rs << "        if (propName == \"" << p.name << "\") { this." << p.name
                   << " = DependencyObject.UnboxFloat(value, this." << p.name << "); return true; }\n";
            } else if (p.kind == PK::Int) {
                rs << "        if (propName == \"" << p.name << "\") { this." << p.name
                   << " = DependencyObject.UnboxInt(value, this." << p.name << "); return true; }\n";
            } else if (p.kind == PK::Bool) {
                rs << "        if (propName == \"" << p.name << "\") { this." << p.name
                   << " = DependencyObject.UnboxBool(value, this." << p.name << "); return true; }\n";
            } else if (p.kind == PK::Brush) {
                rs << "        if (propName == \"" << p.name << "\") {\n"
                   << "            if (value is Brush) { this." << p.name << " = value as Brush; return true; }\n"
                   << "            if (value is BoxedString) { this." << p.name
                   << " = new SolidColorBrush(DependencyObject.UnboxString(value, \"\")); return true; }\n"
                   << "        }\n";
            } else if (p.kind == PK::Thickness) {
                rs << "        if (propName == \"" << p.name << "\") {\n"
                   << "            if (value is Thickness) { this." << p.name << " = value as Thickness; return true; }\n"
                   << "            if (value is BoxedString) { this." << p.name
                   << " = Thickness.Parse(DependencyObject.UnboxString(value, \"\")); return true; }\n"
                   << "        }\n";
            } else if (p.kind == PK::CornerRadius) {
                rs << "        if (propName == \"" << p.name << "\") {\n"
                   << "            if (value is CornerRadius) { this." << p.name << " = value as CornerRadius; return true; }\n"
                   << "            if (value is BoxedString) { this." << p.name
                   << " = CornerRadius.Parse(DependencyObject.UnboxString(value, \"\")); return true; }\n"
                   << "        }\n";
            } else if (p.kind == PK::Enum && !p.typeName.empty()) {
                rs << "        if (propName == \"" << p.name << "\") { this." << p.name
                   << " = (" << p.typeName << ")DependencyObject.UnboxInt(value, (int)this." << p.name
                   << "); return true; }\n";
            }
        }
        rs << "        return base.SetPropertyValue(propName, value);\n"
           << "    }\n";
    }
    if (needGet) {
        rs << "    public override DependencyObject GetPropertyValue(string propName) {\n";
        for (const auto& p : dc.ownPublicProps) {
            if (!p.readable) continue;
            using PK = aero::XamlSemanticPropKind;
            if (p.kind == PK::String) {
                rs << "        if (propName == \"" << p.name << "\") { return DependencyObject.BoxString(this." << p.name << "); }\n";
            } else if (p.kind == PK::Float) {
                rs << "        if (propName == \"" << p.name << "\") { return DependencyObject.BoxFloat(this." << p.name << "); }\n";
            } else if (p.kind == PK::Int) {
                rs << "        if (propName == \"" << p.name << "\") { return DependencyObject.BoxInt(this." << p.name << "); }\n";
            } else if (p.kind == PK::Bool) {
                rs << "        if (propName == \"" << p.name << "\") { return DependencyObject.BoxBool(this." << p.name << "); }\n";
            } else if (p.kind == PK::Brush || p.kind == PK::Thickness || p.kind == PK::CornerRadius) {
                rs << "        if (propName == \"" << p.name << "\") { return this." << p.name << "; }\n";
            } else if (p.kind == PK::Enum) {
                rs << "        if (propName == \"" << p.name << "\") { return DependencyObject.BoxInt((int)this." << p.name << "); }\n";
            }
        }
        rs << "        return base.GetPropertyValue(propName);\n"
           << "    }\n";
    }
    rs << "}\n";
    return rs.str();
}

[[nodiscard]] int EmitControlPackageOrDll(
    std::string_view outCppPath,
    std::string_view outAeroPkgPath,
    std::string_view manifestPathRaw,
    std::string_view assemblyNameRaw,
    std::string_view explicitVersionStr,
    bool pureSatelliteMode,
    std::vector<std::string> xamlPaths,
    std::vector<std::string> rsPaths,
    std::string resourcesDir,
    std::vector<std::string> refDllPaths,
    const std::vector<std::string>& packageSearchDirs,
    std::string_view explicitStdlibDllPath,
    std::string_view explicitStdlibDir,
    bool enableO2) {
    for (const auto& pdir : packageSearchDirs) {
        if (!pdir.empty()) {
            aero::AssemblyRuntimeRegistry::Global().AddAssemblySearchDirectory(pdir);
        }
    }

    aero::AeroSemVer pkgVersion{1u, 0u, 0u};
    std::vector<aero::AeroPackageDependency> declaredDeps;
    std::string asmName(assemblyNameRaw);

    if (!manifestPathRaw.empty()) {
        aero::AeroPackageManifest manifest;
        std::string manErr;
        if (!aero::LoadAeroPackageManifest(std::filesystem::path(manifestPathRaw), manifest, &manErr)) {
            std::cerr << "aero-compiler: " << manErr << "\n";
            return 1;
        }
        if (asmName.empty() || asmName == std::filesystem::path(outAeroPkgPath).stem().string()) {
            asmName = manifest.name;
        }
        pkgVersion = manifest.version;
        declaredDeps = manifest.dependencies;

        std::vector<std::string> manRs, manXaml;
        std::string manResDir;
        aero::CollectAeroPackageManifestInputs(manifest, manRs, manXaml, manResDir);
        if (rsPaths.empty()) rsPaths = std::move(manRs);
        if (xamlPaths.empty()) xamlPaths = std::move(manXaml);
        if (resourcesDir.empty()) resourcesDir = std::move(manResDir);
    }
    if (!explicitVersionStr.empty()) {
        if (!aero::ParseAeroSemVer(explicitVersionStr, pkgVersion)) {
            std::cerr << "aero-compiler: invalid --version '" << explicitVersionStr << "'\n";
            return 1;
        }
    }
    if (asmName.empty()) {
        asmName = !outAeroPkgPath.empty()
            ? std::filesystem::path(outAeroPkgPath).stem().string()
            : std::filesystem::path(outCppPath).stem().string();
    }
    const std::string safeName = SanitizeIdentifier(asmName);

    std::vector<std::uint8_t> arpkBytes;
    bool hasGenericXaml = false;
    std::filesystem::path genericXamlDiskPath;
    if (!resourcesDir.empty()) {
        aero::AeroResourcePackBuilder packBuilder;
        packBuilder.SetAssemblyName(asmName);
        (void)packBuilder.PopulateFromDirectory(std::filesystem::path(resourcesDir), /*includeStaticAssets=*/true);
        if (!packBuilder.Empty()) {
            packBuilder.Build(arpkBytes);
            auto checkView = aero::AeroResourcePackView::MountFromMemory(arpkBytes.data(), arpkBytes.size());
            if (checkView && (checkView->Flags() & aero::AeroResPackFlag_HasGenericXaml) != 0u) {
                hasGenericXaml = true;
            }
        }
        std::error_code gEc;
        for (const char* relCand : {"Themes/Generic.xaml", "themes/generic.xaml", "Theme/Generic.xaml"}) {
            const auto gp = std::filesystem::path(resourcesDir) / relCand;
            if (std::filesystem::is_regular_file(gp, gEc)) {
                genericXamlDiskPath = gp.lexically_normal();
                hasGenericXaml = true;
                break;
            }
        }
    }

    if (pureSatelliteMode) {
        if (arpkBytes.empty()) {
            aero::AeroResourcePackBuilder emptyBuilder;
            emptyBuilder.SetAssemblyName(asmName);
            emptyBuilder.Build(arpkBytes);
        }
        if (!outAeroPkgPath.empty()) {
            aero::AeroPackageBinarySpec pSpec;
            pSpec.assemblyName = asmName;
            pSpec.version = pkgVersion;
            pSpec.flags = AERO_ASM_FLAG_HAS_RESOURCE_PACK | (hasGenericXaml ? AERO_ASM_FLAG_HAS_GENERIC_THEME : 0u);
            pSpec.realscriptSdkCompatVersion = realscript::kSdkCompatibilityVersion;
            pSpec.hostFfiSignatureHash64 = AERO_NATIVE_FFI_SIGNATURE_HASH64;
            pSpec.resourcePackBytes = arpkBytes.data();
            pSpec.resourcePackSize = arpkBytes.size();
            pSpec.resourcePackChecksum = realscript::bytecode::fastChecksum64(arpkBytes.data(), arpkBytes.size());
            std::vector<std::uint8_t> pkgBytes;
            aero::BuildAeroPackageBinary(pSpec, pkgBytes);
            if (!WriteFileBytes(std::filesystem::path(outAeroPkgPath), pkgBytes.data(), pkgBytes.size())) {
                std::cerr << "Failed to write satellite .aeropkg: " << outAeroPkgPath << "\n";
                return 1;
            }
        }
        if (!outCppPath.empty()) {
            std::ostringstream cpp;
            cpp << "// Auto-generated pure-satellite resource DLL unit (.aerors section only)\n"
                << "#include \"aero/compiler/AeroAssemblyAbi.h\"\n"
                << "#include <cstdint>\n\n";
            AppendSectionWordArrayDefinition(
                cpp, "extern \"C\" AERO_RODATA_RES_SECTION", "aero_satellite_arpk_words", arpkBytes);
            cpp << "#if defined(_MSC_VER)\n"
                << "#  pragma comment(linker, \"/INCLUDE:aero_satellite_arpk_words\")\n"
                << "#endif\n";
            const std::string cppText = cpp.str();
            std::string existing;
            if (!ReadFileText(std::filesystem::path(outCppPath), existing) || existing != cppText) {
                if (!WriteFileBytes(std::filesystem::path(outCppPath), cppText.data(), cppText.size())) {
                    std::cerr << "Failed to write satellite DLL C++ file: " << outCppPath << "\n";
                    return 1;
                }
            }
        }
        return 0;
    }

    std::vector<std::uint8_t> extFrontendBytes;
    std::vector<std::uint8_t> extArbcBytes;
    std::string moduleListCsv;
    std::string depCsv = aero::EncodePackageDependenciesCsv(declaredDeps);
    std::uint32_t asmFlags = 0u;
    if (enableO2) asmFlags |= AERO_ASM_FLAG_OPTIMIZED_O2;
    if (!arpkBytes.empty()) asmFlags |= AERO_ASM_FLAG_HAS_RESOURCE_PACK;
    if (hasGenericXaml) asmFlags |= AERO_ASM_FLAG_HAS_GENERIC_THEME;

    if (!xamlPaths.empty() || !rsPaths.empty() || hasGenericXaml) {
        asmFlags |= AERO_ASM_FLAG_REACTIVE_MACROS;
        std::unordered_set<std::string> stdlibModNames{
            "Aero.Native", "Aero.UI", "RealScript.Math", "RealScript.Collections", "RealScript.Core"
        };
        std::string stdlibDllErr;
        auto stdlibDll = aero::LoadStdlibDllFrontendOnly(explicitStdlibDllPath, &stdlibDllErr);
        std::vector<aero::SourceFile> stdlibSources;
        if (stdlibDll && stdlibDll->frontendPack) {
            for (const auto& mname : stdlibDll->frontendPack->moduleNames()) {
                stdlibModNames.insert(mname);
            }
        } else {
            stdlibSources = aero::LoadStdlibModulePack(explicitStdlibDir);
            if (stdlibSources.empty()) {
                std::cerr << "aero-compiler: failed to locate aerogui_stdlib DLL (" << stdlibDllErr
                          << ") or stdlib sources for package emission\n";
                return 1;
            }
            for (const auto& sf : stdlibSources) {
                std::istringstream iss(sf.content);
                std::string line;
                while (std::getline(iss, line)) {
                    const std::string_view t = aero::str::Trim(line);
                    if (aero::str::StartsWith(t, "module ")) {
                        const std::size_t semi = t.find(';');
                        if (semi != std::string_view::npos) {
                            stdlibModNames.insert(std::string(aero::str::Trim(t.substr(7u, semi - 7u))));
                        }
                        break;
                    }
                }
            }
        }

        // Merge manifest dependencies + explicit --ref-dll specs (and transitive closure)
        std::vector<std::string> allRefSpecs;
        std::unordered_set<std::string> seenDepNamesLower;
        for (const auto& md : declaredDeps) {
            if (md.name.empty()) continue;
            std::string low = md.name;
            for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            seenDepNamesLower.insert(low);
            allRefSpecs.push_back(md.name);
        }
        for (const auto& rp : refDllPaths) {
            if (!rp.empty()) allRefSpecs.push_back(rp);
        }

        std::vector<aero::rs_comp::PrecompiledModuleFrontend> refFrontendMods;
        std::unordered_set<std::string> visitedLoadedLower;
        std::function<void(const std::shared_ptr<const aero::LoadedAeroAssembly>&)> ingestLoadedRef =
            [&](const std::shared_ptr<const aero::LoadedAeroAssembly>& refAsm) {
                if (!refAsm) return;
                std::string low = refAsm->assemblyName;
                for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (!visitedLoadedLower.insert(low).second) return;

                if (refAsm->header && refAsm->header->dependencyAssembliesCsv &&
                    refAsm->header->dependencyAssembliesCsv[0] != '\0') {
                    std::vector<aero::AeroPackageDependency> subDeps;
                    aero::DecodePackageDependenciesCsv(refAsm->header->dependencyAssembliesCsv, subDeps);
                    for (const auto& sd : subDeps) {
                        if (auto subLoaded = aero::AssemblyRuntimeRegistry::Global().FindLoadedByName(sd.name)) {
                            ingestLoadedRef(subLoaded);
                        }
                    }
                }
                if (refAsm->header && (refAsm->header->flags & AERO_ASM_FLAG_HAS_FRONTEND_PACK) != 0u &&
                    refAsm->header->frontendPackBytes && refAsm->header->frontendPackSize > 0u) {
                    aero::rs_comp::PrecompiledFrontendPack rp;
                    if (aero::rs_comp::decodePrecompiledFrontendPack(
                            refAsm->header->frontendPackBytes,
                            static_cast<std::size_t>(refAsm->header->frontendPackSize),
                            rp, nullptr, false, false)) {
                        rp.materializeAllTypes();
                        for (std::size_t mi = 0u; mi < rp.modules.size(); ++mi) {
                            (void)rp.loadGenericTemplates(mi, rp.modules[mi].genericTemplateSources);
                        }
                        for (auto& m : rp.modules) {
                            stdlibModNames.insert(m.name);
                            refFrontendMods.push_back(std::move(m));
                        }
                    }
                }
            };

        for (const auto& refSpec : allRefSpecs) {
            std::string refErr;
            auto refAsm = aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(
                std::filesystem::path(refSpec), &refErr);
            if (!refAsm) {
                std::cerr << "aero-compiler: failed loading dependency '" << refSpec << "': " << refErr << "\n";
                return 1;
            }
            std::string low = refAsm->assemblyName;
            for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (seenDepNamesLower.insert(low).second) {
                if (!depCsv.empty()) depCsv.push_back(',');
                depCsv.append(refAsm->assemblyName);
            }
            ingestLoadedRef(refAsm);
        }

        // Build XamlSemanticSchema from core stdlib + referenced packages + raw package scripts
        auto semanticSchema = std::make_shared<aero::XamlSemanticSchema>();
        if (stdlibDll && stdlibDll->frontendPack) {
            auto coreCopy = *stdlibDll->frontendPack;
            coreCopy.materializeAllTypes();
            semanticSchema->IngestPrecompiledPack(coreCopy);
        } else {
            for (const auto& sf : stdlibSources) {
                semanticSchema->IngestRawScriptSource(sf.content);
            }
        }
        for (const auto& rm : refFrontendMods) {
            semanticSchema->IngestPrecompiledModule(rm);
        }

        std::unordered_set<std::string> availableMods = stdlibModNames;
        std::vector<aero::SourceFile> rawScripts;
        for (const auto& sp : rsPaths) {
            std::string txt;
            if (!ReadFileText(std::filesystem::path(sp), txt)) {
                std::cerr << "aero-compiler: failed reading script '" << sp << "'\n";
                return 1;
            }
            semanticSchema->IngestRawScriptSource(txt);
            std::istringstream iss(txt);
            std::string line;
            while (std::getline(iss, line)) {
                const std::string_view t = aero::str::Trim(line);
                if (aero::str::StartsWith(t, "module ")) {
                    const std::size_t semi = t.find(';');
                    if (semi != std::string_view::npos) {
                        availableMods.insert(std::string(aero::str::Trim(t.substr(7u, semi - 7u))));
                    }
                    break;
                }
            }
            rawScripts.push_back(aero::SourceFile{sp, std::move(txt)});
        }
        semanticSchema->FinalizeHierarchy();

        std::vector<aero::SourceFile> rawExtUnits;
        for (const auto& xp : xamlPaths) {
            std::string xml;
            if (!ReadFileText(std::filesystem::path(xp), xml)) {
                std::cerr << "aero-compiler: failed reading XAML '" << xp << "'\n";
                return 1;
            }
            aero::XamlEmitOptions xo;
            xo.xamlPath = xp;
            xo.resourceSearchRoot = resourcesDir;
            xo.semanticSchema = semanticSchema;
            const auto xr = aero::EmitXamlToRealScript(xml, xo);
            if (!xr.succeeded) {
                for (const auto& d : xr.diagnostics) std::cerr << d << "\n";
                return 1;
            }
            if (!xr.moduleName.empty()) availableMods.insert(xr.moduleName);
            rawExtUnits.push_back(aero::SourceFile{xr.generatedFilePath, xr.generatedRsCode});
        }

        std::vector<DiscoveredPackageClass> pkgClasses;
        std::unordered_set<std::string> extModSet;
        for (auto& rs : rawScripts) {
            ScanScriptForPackageClasses(rs.content, *semanticSchema, pkgClasses, extModSet);
            rs.content = aero::LowerCSharpCompatSyntax(rs.content, &availableMods);
            rawExtUnits.push_back(std::move(rs));
        }

        // Synthesize automatic GetTypeName / SetPropertyValue / GetPropertyValue for partial control classes
        std::unordered_set<std::string> synthesizedPartialNames;
        for (const auto& dc : pkgClasses) {
            if (!dc.isPartial || dc.isAbstract || dc.isStatic) continue;
            if (!IsReflectableDependencyType(dc.clsName, *semanticSchema)) continue;
            if (!synthesizedPartialNames.insert(dc.modName + "::" + dc.clsName).second) continue;
            std::string reflCode = EmitPartialControlReflectionSource(dc);
            if (!reflCode.empty()) {
                rawExtUnits.push_back(aero::SourceFile{
                    "__AeroPartialReflect_" + dc.clsName + ".g.rs",
                    aero::LowerCSharpCompatSyntax(reflCode, &availableMods)});
            }
        }

        const std::string initModName = "__AeroAssemblyInit_" + safeName;
        availableMods.insert(initModName);

        bool compiledGenericThemeOk = false;
        if (!genericXamlDiskPath.empty()) {
            std::string genericXml;
            if (ReadFileText(genericXamlDiskPath, genericXml) && !genericXml.empty()) {
                aero::XamlEmitOptions go;
                go.xamlPath = genericXamlDiskPath.generic_string();
                go.defaultModuleName = initModName;
                go.classNameOverride = "__AeroGenericThemeDict";
                go.forceStandaloneClass = true;
                go.resourceSearchRoot = resourcesDir;
                go.semanticSchema = semanticSchema;
                const auto gr = aero::EmitXamlToRealScript(genericXml, go);
                if (gr.succeeded && !gr.generatedRsCode.empty()) {
                    std::string injectedImports;
                    for (const auto& m : extModSet) {
                        if (!m.empty() && gr.generatedRsCode.find("import " + m + ";") == std::string::npos) {
                            injectedImports += "import " + m + ";\n";
                        }
                    }
                    std::string finalThemeRs = gr.generatedRsCode;
                    if (!injectedImports.empty()) {
                        const std::size_t impPos = finalThemeRs.find("import Aero.UI;\n");
                        if (impPos != std::string::npos) {
                            finalThemeRs.insert(impPos + 16u, injectedImports);
                        }
                    }
                    rawExtUnits.push_back(aero::SourceFile{
                        initModName + "_GenericTheme.g.rs",
                        std::move(finalThemeRs)});
                    compiledGenericThemeOk = true;
                }
            }
        }

        {
            std::ostringstream initRs;
            initRs << "module " << initModName << ";\n"
                   << "import Aero.UI;\n";
            for (const auto& m : extModSet) {
                if (!m.empty()) initRs << "import " << m << ";\n";
            }
            initRs << "\npublic static class " << initModName << " {\n"
                   << "    private static bool _done = false;\n"
                   << "    public static void RegisterAll() {\n"
                   << "        if (_done) { return; }\n"
                   << "        _done = true;\n";
            std::unordered_set<std::string> registeredCls;
            for (const auto& dc : pkgClasses) {
                if (dc.hasStaticPackageInit) {
                    initRs << "        " << dc.clsName << ".__AeroPackageInit();\n";
                }
                if (dc.isAbstract || dc.isStatic || dc.hasParameterizedCtorOnly) continue;
                if (!IsReflectableDependencyType(dc.clsName, *semanticSchema)) continue;
                if (!registeredCls.insert(dc.modName + "." + dc.clsName).second) continue;
                initRs << "        XamlElementFactoryRegistry.Register(\"" << dc.clsName
                       << "\", () => { return new " << dc.clsName << "(); });\n";
                if (!dc.modName.empty()) {
                    initRs << "        XamlElementFactoryRegistry.Register(\"" << dc.modName << "." << dc.clsName
                           << "\", () => { return new " << dc.clsName << "(); });\n";
                }
            }
            if (compiledGenericThemeOk) {
                initRs << "        ResourceDictionary gd = __AeroGenericThemeDict.Build();\n"
                       << "        if (gd != null) { ResourceDictionary.GlobalApplicationResources().Merge(gd); }\n";
            }
            initRs << "    }\n}\n";
            rawExtUnits.push_back(aero::SourceFile{initModName + ".g.rs", initRs.str()});
        }

        std::vector<aero::SourceFile> allUnits = stdlibSources;
        for (auto& u : rawExtUnits) {
            allUnits.push_back(std::move(u));
        }

        aero::rs_comp::CompilationOptions compOpts;
        compOpts.allowDefaultBuiltinPacks = true;
        compOpts.capturePrecompiledFrontend = true;
        compOpts.populateSnapshot = false;
        compOpts.collectSymbolOccurrences = false;
        compOpts.emitDebugInfo = false;
        compOpts.macroPlugins.push_back(aero::rs_comp::createStandardReactiveMacroPlugin());
        if (stdlibDll && stdlibDll->frontendPack) {
            if (refFrontendMods.empty()) {
                compOpts.precompiledModules = stdlibDll->frontendPack;
            } else {
                std::vector<aero::rs_comp::PrecompiledGenericTemplateSource> preloadGen;
                (void)stdlibDll->frontendPack->loadGenericTemplates(0u, preloadGen);
                auto merged = std::make_shared<aero::rs_comp::PrecompiledFrontendPack>(*stdlibDll->frontendPack);
                for (auto& rm : refFrontendMods) {
                    merged->contentHash ^= rm.publicFingerprint;
                    merged->modules.push_back(std::move(rm));
                }
                compOpts.precompiledModules = std::move(merged);
            }
        } else if (!refFrontendMods.empty()) {
            auto refPack = std::make_shared<aero::rs_comp::PrecompiledFrontendPack>();
            for (auto& rm : refFrontendMods) refPack->modules.push_back(std::move(rm));
            compOpts.precompiledModules = std::move(refPack);
        }

        const aero::rs_comp::Compilation compilation(allUnits, std::move(compOpts));
        aero::rs_comp::BuildResult buildRes = compilation.build(nullptr);
        for (const auto& d : buildRes.diagnostics.items()) {
            if (d.severity == aero::rs_diag::DiagnosticSeverity::Error) {
                std::cerr << d.sourceName << ": error " << d.code << ": " << d.message << "\n";
            }
        }
        if (buildRes.diagnostics.hasErrors() || !buildRes.precompiledFrontend) {
            std::cerr << "aero-compiler: extension Assembly compilation failed\n";
            return 1;
        }

        aero::StripAeroNativeMirBodies(buildRes.modules);
        if (enableO2) {
            aero::rs_opt::Options optOpts;
            optOpts.level = aero::rs_opt::Level::Aggressive;
            optOpts.maximumIterations = 3;
            optOpts.preserveDebugInfo = false;
            optOpts.enableInlining = (stdlibDll && stdlibDll->frontendPack);
            aero::rs_diag::DiagnosticBag optDiag;
            const aero::rs_opt::Optimizer optimizer;
            auto optRes = optimizer.optimize(std::move(buildRes.modules), optDiag, optOpts);
            if (optDiag.hasErrors()) {
                std::cerr << "aero-compiler: MIR O2 failed for extension Assembly\n";
                return 1;
            }
            buildRes.modules = std::move(optRes.modules);
        }

        aero::rs_comp::PrecompiledFrontendPack extOnlyFrontend;
        for (auto& fm : buildRes.precompiledFrontend->modules) {
            if (stdlibModNames.find(fm.name) == stdlibModNames.end()) {
                extOnlyFrontend.contentHash ^= fm.publicFingerprint;
                extOnlyFrontend.modules.push_back(std::move(fm));
            }
        }

        for (auto& mirMod : buildRes.modules) {
            mirMod.sourceFiles.clear();
            for (auto& fn : mirMod.functions) {
                fn.debugInfo.sourceName.clear();
                fn.debugInfo.sourceFileId = 0u;
                fn.debugInfo.declaration = {};
                fn.debugInfo.body = {};
                fn.debugInfo.sequencePoints.clear();
                fn.debugInfo.locals.clear();
            }
        }

        aero::rs_bc::Lowerer lowerer;
        std::vector<aero::rs_bc::Module> extBcMods;
        for (const auto& mirMod : buildRes.modules) {
            if (stdlibModNames.find(mirMod.name) != stdlibModNames.end()) {
                continue;
            }
            auto bcMod = lowerer.lower(mirMod);
            aero::rs_diag::DiagnosticBag bcDiag;
            if (!aero::rs_bc::verifyModule(bcMod, bcDiag) || bcDiag.hasErrors()) {
                for (const auto& d : bcDiag.items()) {
                    std::cerr << d.sourceName << ": " << d.code << ": " << d.message << "\n";
                }
                std::cerr << "aero-compiler: bytecode verify failed for extension module " << mirMod.name << "\n";
                return 1;
            }
            if (!moduleListCsv.empty()) moduleListCsv.push_back(',');
            moduleListCsv.append(bcMod.name);
            extBcMods.push_back(std::move(bcMod));
        }

        if (!extOnlyFrontend.modules.empty()) {
            extFrontendBytes = aero::rs_comp::encodePrecompiledFrontendPack(extOnlyFrontend);
            asmFlags |= AERO_ASM_FLAG_HAS_FRONTEND_PACK;
        }
        if (!extBcMods.empty()) {
            extArbcBytes = aero::EncodeArbcBundle(extBcMods);
            asmFlags |= AERO_ASM_FLAG_HAS_ARBC_MODULES;
        }
    }

    const std::uint64_t feChecksum = extFrontendBytes.empty()
        ? 0u
        : realscript::bytecode::fastChecksum64(extFrontendBytes.data(), extFrontendBytes.size());
    const std::uint64_t bcChecksum = extArbcBytes.empty()
        ? 0u
        : realscript::bytecode::fastChecksum64(extArbcBytes.data(), extArbcBytes.size());
    const std::uint64_t resChecksum = arpkBytes.empty()
        ? 0u
        : realscript::bytecode::fastChecksum64(arpkBytes.data(), arpkBytes.size());

    if (!outAeroPkgPath.empty()) {
        aero::AeroPackageBinarySpec pSpec;
        pSpec.assemblyName = asmName;
        pSpec.version = pkgVersion;
        pSpec.flags = asmFlags;
        pSpec.realscriptSdkCompatVersion = realscript::kSdkCompatibilityVersion;
        pSpec.hostFfiSignatureHash64 = AERO_NATIVE_FFI_SIGNATURE_HASH64;
        pSpec.dependencyAssembliesCsv = depCsv;
        pSpec.moduleListCsv = moduleListCsv;
        pSpec.frontendPackBytes = extFrontendBytes.empty() ? nullptr : extFrontendBytes.data();
        pSpec.frontendPackSize = extFrontendBytes.size();
        pSpec.frontendPackChecksum = feChecksum;
        pSpec.bytecodeBytes = extArbcBytes.empty() ? nullptr : extArbcBytes.data();
        pSpec.bytecodeSize = extArbcBytes.size();
        pSpec.bytecodeChecksum = bcChecksum;
        pSpec.resourcePackBytes = arpkBytes.empty() ? nullptr : arpkBytes.data();
        pSpec.resourcePackSize = arpkBytes.size();
        pSpec.resourcePackChecksum = resChecksum;

        std::vector<std::uint8_t> pkgBytes;
        aero::BuildAeroPackageBinary(pSpec, pkgBytes);
        std::string existingPkg;
        if (!ReadFileText(std::filesystem::path(outAeroPkgPath), existingPkg) ||
            existingPkg.size() != pkgBytes.size() ||
            std::memcmp(existingPkg.data(), pkgBytes.data(), pkgBytes.size()) != 0) {
            if (!WriteFileBytes(std::filesystem::path(outAeroPkgPath), pkgBytes.data(), pkgBytes.size())) {
                std::cerr << "Failed to write .aeropkg file: " << outAeroPkgPath << "\n";
                return 1;
            }
        }
        std::printf(
            "aero-compiler: built package '%s' v%u.%u.%u (%zu frontend B, %zu arbc B, %zu .aerors ARPK B -> %s)\n",
            asmName.c_str(),
            pkgVersion.major,
            pkgVersion.minor,
            pkgVersion.patch,
            extFrontendBytes.size(),
            extArbcBytes.size(),
            arpkBytes.size(),
            std::string(outAeroPkgPath).c_str());
    }

    if (outCppPath.empty()) {
        return 0;
    }

    std::ostringstream cpp;
    cpp << "// Auto-generated by aero-compiler --emit-assembly-dll-cpp. Do not edit manually.\n"
        << "#include \"AeroNativeFfiHash.h\"\n"
        << "#include \"aero/compiler/AeroAssemblyAbi.h\"\n"
        << "#include <cstdint>\n\n";
    if (!arpkBytes.empty()) {
        AppendSectionWordArrayDefinition(
            cpp, "extern \"C\" AERO_RODATA_RES_SECTION", "aero_assembly_arpk_words", arpkBytes);
    }
    cpp << "namespace {\n\n";
    if (!extFrontendBytes.empty()) {
        AppendWordArrayDefinition(cpp, "kExtFrontendWords", extFrontendBytes);
    }
    if (!extArbcBytes.empty()) {
        AppendWordArrayDefinition(cpp, "kExtBytecodeWords", extArbcBytes);
    }
    cpp << "const char kAssemblyName[] = \"" << asmName << "\";\n"
        << "const char kDepCsv[] = \"" << depCsv << "\";\n"
        << "const char kModCsv[] = \"" << moduleListCsv << "\";\n"
        << "const char kXmlnsCsv[] = \"\";\n\n"
        << "const AeroAssemblyDllHeader kAssemblyHeader = {\n"
        << "    AERO_ASSEMBLY_DLL_MAGIC,\n"
        << "    AERO_ASSEMBLY_DLL_ABI_VERSION,\n"
        << "    static_cast<std::uint32_t>(sizeof(AeroAssemblyDllHeader)),\n"
        << "    " << asmFlags << "u,\n"
        << "    " << realscript::kSdkCompatibilityVersion << "u,\n"
        << "    " << pkgVersion.major << "u, " << pkgVersion.minor << "u, " << pkgVersion.patch << "u,\n"
        << "    AERO_NATIVE_FFI_SIGNATURE_HASH64,\n"
        << "    kAssemblyName,\n"
        << "    kDepCsv,\n"
        << "    kModCsv,\n"
        << "    kXmlnsCsv,\n"
        << "    " << (extFrontendBytes.empty() ? "nullptr" : "reinterpret_cast<const std::uint8_t*>(kExtFrontendWords)") << ",\n"
        << "    " << extFrontendBytes.size() << "ULL,\n"
        << "    " << feChecksum << "ULL,\n"
        << "    " << (extArbcBytes.empty() ? "nullptr" : "reinterpret_cast<const std::uint8_t*>(kExtBytecodeWords)") << ",\n"
        << "    " << extArbcBytes.size() << "ULL,\n"
        << "    " << bcChecksum << "ULL,\n"
        << "    " << (arpkBytes.empty() ? "nullptr" : "reinterpret_cast<const std::uint8_t*>(aero_assembly_arpk_words)") << ",\n"
        << "    " << arpkBytes.size() << "ULL,\n"
        << "    " << resChecksum << "ULL\n"
        << "};\n\n"
        << "} // namespace\n\n"
        << "extern \"C\" AERO_ASSEMBLY_API const AeroAssemblyDllHeader* aero_assembly_get_header(void) {\n"
        << "    return &kAssemblyHeader;\n"
        << "}\n";

    const std::string cppText = cpp.str();
    std::string existing;
    if (ReadFileText(std::filesystem::path(outCppPath), existing) && existing == cppText) {
        return 0;
    }
    if (!WriteFileBytes(std::filesystem::path(outCppPath), cppText.data(), cppText.size())) {
        std::cerr << "Failed to write Assembly DLL C++ file: " << outCppPath << "\n";
        return 1;
    }
    std::printf(
        "aero-compiler: emitted Assembly DLL C++ '%s' (%zu frontend B, %zu arbc B, %zu .aerors ARPK B)\n",
        asmName.c_str(),
        extFrontendBytes.size(),
        extArbcBytes.size(),
        arpkBytes.size());
    return 0;
}

#if defined(_WIN32)
[[nodiscard]] bool WriteWin32CoffAerorsObj(
    const std::filesystem::path& objPath,
    const std::vector<std::uint8_t>& arpkBytes) {
    static_assert(sizeof(IMAGE_FILE_HEADER) == 20u, "COFF IMAGE_FILE_HEADER must be 20 bytes");
    static_assert(sizeof(IMAGE_SECTION_HEADER) == 40u, "COFF IMAGE_SECTION_HEADER must be 40 bytes");
    static_assert(sizeof(IMAGE_SYMBOL) == 18u, "COFF IMAGE_SYMBOL must be 18 bytes");

#if defined(_M_ARM64)
    constexpr WORD kMachine = IMAGE_FILE_MACHINE_ARM64;
    const std::string symName = "aero_assembly_arpk_bytes";
#elif defined(_M_X64) || defined(__x86_64__)
    constexpr WORD kMachine = IMAGE_FILE_MACHINE_AMD64;
    const std::string symName = "aero_assembly_arpk_bytes";
#else
    constexpr WORD kMachine = IMAGE_FILE_MACHINE_I386;
    const std::string symName = "_aero_assembly_arpk_bytes";
#endif

    const std::size_t rawOffset = 64u;
    const std::size_t alignedDataSize = (arpkBytes.size() + 63u) & ~std::size_t{63u};
    const std::size_t symTableOffset = rawOffset + alignedDataSize;

    IMAGE_FILE_HEADER fh{};
    fh.Machine = kMachine;
    fh.NumberOfSections = 1u;
    fh.TimeDateStamp = 0u;
    fh.PointerToSymbolTable = static_cast<DWORD>(symTableOffset);
    fh.NumberOfSymbols = 1u;
    fh.SizeOfOptionalHeader = 0u;
    fh.Characteristics = 0u;

    IMAGE_SECTION_HEADER sh{};
    std::memcpy(sh.Name, ".aerors", 7u);
    sh.Misc.VirtualSize = 0u;
    sh.VirtualAddress = 0u;
    sh.SizeOfRawData = static_cast<DWORD>(alignedDataSize);
    sh.PointerToRawData = static_cast<DWORD>(rawOffset);
    sh.Characteristics =
        IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_64BYTES | IMAGE_SCN_MEM_READ;

    IMAGE_SYMBOL sym{};
    sym.N.Name.Short = 0u;
    sym.N.Name.Long = 4u;
    sym.Value = 0u;
    sym.SectionNumber = 1;
    sym.Type = IMAGE_SYM_TYPE_NULL;
    sym.StorageClass = IMAGE_SYM_CLASS_EXTERNAL;
    sym.NumberOfAuxSymbols = 0u;

    const DWORD strTableBytes = static_cast<DWORD>(4u + symName.size() + 1u);

    std::error_code ec;
    if (objPath.has_parent_path()) {
        std::filesystem::create_directories(objPath.parent_path(), ec);
    }
    std::ofstream out(objPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::uint8_t zeroPad[64]{};
    out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char*>(&sh), sizeof(sh));
    out.write(reinterpret_cast<const char*>(zeroPad), 4);
    if (!arpkBytes.empty()) {
        out.write(reinterpret_cast<const char*>(arpkBytes.data()),
                  static_cast<std::streamsize>(arpkBytes.size()));
    }
    if (alignedDataSize > arpkBytes.size()) {
        out.write(reinterpret_cast<const char*>(zeroPad),
                  static_cast<std::streamsize>(alignedDataSize - arpkBytes.size()));
    }
    out.write(reinterpret_cast<const char*>(&sym), sizeof(sym));
    out.write(reinterpret_cast<const char*>(&strTableBytes), sizeof(strTableBytes));
    out.write(symName.c_str(), static_cast<std::streamsize>(symName.size() + 1u));
    return out.good();
}
#endif

[[nodiscard]] bool HasViewRootTagXml(std::string_view xamlText, std::size_t* outRootOpenPos = nullptr) noexcept {
    std::size_t pos = 0u;
    while (pos < xamlText.size()) {
        const std::size_t lt = xamlText.find('<', pos);
        if (lt == std::string_view::npos || lt + 1u >= xamlText.size()) {
            return false;
        }
        const char next = xamlText[lt + 1u];
        if (next == '?' || next == '!') {
            if (xamlText.compare(lt, 4u, "<!--") == 0) {
                const std::size_t endComment = xamlText.find("-->", lt + 4u);
                pos = (endComment == std::string_view::npos) ? xamlText.size() : (endComment + 3u);
            } else {
                const std::size_t gt = xamlText.find('>', lt + 2u);
                pos = (gt == std::string_view::npos) ? xamlText.size() : (gt + 1u);
            }
            continue;
        }
        if (outRootOpenPos) {
            *outRootOpenPos = lt;
        }
        std::size_t endTag = lt + 1u;
        while (endTag < xamlText.size() &&
               xamlText[endTag] != ' ' && xamlText[endTag] != '\t' &&
               xamlText[endTag] != '\r' && xamlText[endTag] != '\n' &&
               xamlText[endTag] != '>' && xamlText[endTag] != '/') {
            ++endTag;
        }
        std::string_view rootTag = xamlText.substr(lt + 1u, endTag - (lt + 1u));
        if (const std::size_t colon = rootTag.find(':'); colon != std::string_view::npos) {
            rootTag = rootTag.substr(colon + 1u);
        }
        return rootTag == "Window" || rootTag == "Page" || rootTag == "UserControl";
    }
    return false;
}

void ExtractRootWindowMetadata(
    std::string_view xamlText,
    std::uint32_t& ioWidth,
    std::uint32_t& ioHeight,
    std::string& ioTitle) {
    std::size_t openPos = 0u;
    (void)HasViewRootTagXml(xamlText, &openPos);
    const std::size_t gtPos = xamlText.find('>', openPos);
    if (gtPos == std::string_view::npos || gtPos <= openPos) {
        return;
    }
    const std::string_view header = xamlText.substr(openPos, gtPos - openPos);
    auto findAttr = [&](std::string_view attrName) -> std::string_view {
        std::size_t searchPos = 0u;
        while (searchPos < header.size()) {
            const std::size_t hit = header.find(attrName, searchPos);
            if (hit == std::string_view::npos) return {};
            const bool boundaryBefore = (hit == 0u) ||
                header[hit - 1u] == ' ' || header[hit - 1u] == '\t' ||
                header[hit - 1u] == '\r' || header[hit - 1u] == '\n';
            std::size_t eq = hit + attrName.size();
            while (eq < header.size() && (header[eq] == ' ' || header[eq] == '\t')) ++eq;
            if (boundaryBefore && eq < header.size() && header[eq] == '=') {
                std::size_t q1 = eq + 1u;
                while (q1 < header.size() && (header[q1] == ' ' || header[q1] == '\t')) ++q1;
                if (q1 < header.size() && (header[q1] == '"' || header[q1] == '\'')) {
                    const char qch = header[q1];
                    const std::size_t q2 = header.find(qch, q1 + 1u);
                    if (q2 != std::string_view::npos) {
                        return header.substr(q1 + 1u, q2 - (q1 + 1u));
                    }
                }
            }
            searchPos = hit + attrName.size();
        }
        return {};
    };
    const std::string_view wSv = findAttr("Width");
    if (!wSv.empty() && wSv.front() != '{') {
        const auto v = static_cast<std::uint32_t>(std::strtoul(std::string(wSv).c_str(), nullptr, 10));
        if (v >= 100u && v <= 8192u) ioWidth = v;
    }
    const std::string_view hSv = findAttr("Height");
    if (!hSv.empty() && hSv.front() != '{') {
        const auto v = static_cast<std::uint32_t>(std::strtoul(std::string(hSv).c_str(), nullptr, 10));
        if (v >= 100u && v <= 8192u) ioHeight = v;
    }
    const std::string_view tSv = findAttr("Title");
    if (!tSv.empty() && tSv.front() != '{') {
        ioTitle.assign(tSv);
    }
}

[[nodiscard]] bool DiscoverSingleSampleForPack(
    const std::filesystem::path& sampleDir,
    aero::AeroV3CompileInput& outInput,
    std::uint32_t& outDefaultWidth,
    std::uint32_t& outDefaultHeight,
    std::string& outWindowTitle) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (sampleDir.empty() || !fs::is_directory(sampleDir, ec)) {
        return false;
    }
    const fs::path sampleRoot = sampleDir.lexically_normal();
    auto toLower = [](std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return out;
    };
    auto hasSeg = [](std::string_view lowerRel, std::string_view seg) noexcept {
        if (aero::str::StartsWith(lowerRel, seg)) return true;
        std::string needle = "/";
        needle.append(seg);
        return lowerRel.find(needle) != std::string_view::npos;
    };

    struct ItemXaml {
        fs::path absPath;
        std::string normPath;
        std::string lowerRel;
        std::string filename;
        bool isResources = false;
        bool isApp = false;
        bool isLanguage = false;
        bool isDataSamples = false;
        bool isDataTheme = false;
        bool isDataPagePreviews = false;
        bool isDataControls = false;
        bool eligibleEntry = false;
        std::string content;
    };
    std::vector<ItemXaml> xamls;
    std::vector<fs::path> scripts;

    for (const auto& entry : fs::recursive_directory_iterator(sampleRoot, ec)) {
        if (ec || !entry.is_regular_file(ec)) continue;
        const fs::path p = entry.path().lexically_normal();
        const std::string ext = p.extension().string();
        const std::string fname = p.filename().string();
        if (aero::str::EqualsIgnoreCase(ext, ".xaml") || aero::str::EqualsIgnoreCase(ext, ".axaml")) {
            ItemXaml item{};
            item.absPath = p;
            item.normPath = p.generic_string();
            item.lowerRel = toLower(p.lexically_relative(sampleRoot).generic_string());
            item.filename = fname;
            item.isResources = aero::str::EqualsIgnoreCase(fname, "Resources.xaml");
            item.isApp = aero::str::EqualsIgnoreCase(fname, "App.xaml");
            item.isLanguage = aero::str::StartsWith(toLower(fname), "language-");
            item.isDataSamples = hasSeg(item.lowerRel, "data/samples/") || hasSeg(item.lowerRel, "samples/");
            item.isDataTheme = hasSeg(item.lowerRel, "data/theme/") || hasSeg(item.lowerRel, "theme/");
            item.isDataPagePreviews = hasSeg(item.lowerRel, "data/pagepreviews/") || hasSeg(item.lowerRel, "pagepreviews/");
            item.isDataControls = hasSeg(item.lowerRel, "data/controls/") || hasSeg(item.lowerRel, "controls/");
            item.eligibleEntry = !(item.isResources || item.isApp || item.isLanguage ||
                                   item.isDataSamples || item.isDataTheme ||
                                   item.isDataPagePreviews || item.isDataControls);
            xamls.push_back(std::move(item));
        } else if ((aero::str::EqualsIgnoreCase(ext, ".rs") || aero::str::EqualsIgnoreCase(ext, ".cs")) &&
                   !aero::str::EndsWith(toLower(fname), ".g.rs")) {
            scripts.push_back(p);
        }
    }

    if (xamls.empty() && scripts.empty()) {
        return false;
    }

    std::sort(xamls.begin(), xamls.end(), [](const ItemXaml& a, const ItemXaml& b) {
        return a.normPath < b.normPath;
    });
    std::sort(scripts.begin(), scripts.end(), [](const fs::path& a, const fs::path& b) {
        return a.generic_string() < b.generic_string();
    });

    for (auto& item : xamls) {
        if (item.eligibleEntry) {
            (void)ReadFileText(item.absPath, item.content);
        }
    }

    std::size_t entryIdx = xamls.size();
    for (std::size_t i = 0u; i < xamls.size(); ++i) {
        if (xamls[i].eligibleEntry && aero::str::EqualsIgnoreCase(xamls[i].filename, "MainWindow.xaml")) {
            entryIdx = i;
            break;
        }
    }
    if (entryIdx == xamls.size()) {
        for (std::size_t i = 0u; i < xamls.size(); ++i) {
            if (xamls[i].eligibleEntry && aero::str::EqualsIgnoreCase(xamls[i].filename, "MainPage.xaml")) {
                entryIdx = i;
                break;
            }
        }
    }
    if (entryIdx == xamls.size()) {
        for (std::size_t i = 0u; i < xamls.size(); ++i) {
            if (xamls[i].eligibleEntry && xamls[i].content.find("x:Class") != std::string::npos) {
                entryIdx = i;
                break;
            }
        }
    }
    if (entryIdx == xamls.size()) {
        for (std::size_t i = 0u; i < xamls.size(); ++i) {
            if (xamls[i].eligibleEntry && HasViewRootTagXml(xamls[i].content)) {
                entryIdx = i;
                break;
            }
        }
    }
    if (entryIdx == xamls.size()) {
        for (std::size_t i = 0u; i < xamls.size(); ++i) {
            if (xamls[i].eligibleEntry) {
                entryIdx = i;
                break;
            }
        }
    }

    outDefaultWidth = 1000u;
    outDefaultHeight = 640u;
    outWindowTitle = "AeroGUI - " + sampleRoot.filename().string();

    if (entryIdx < xamls.size()) {
        outInput.xamlPath = xamls[entryIdx].normPath;
        outInput.xamlContent = xamls[entryIdx].content;
        ExtractRootWindowMetadata(outInput.xamlContent, outDefaultWidth, outDefaultHeight, outWindowTitle);
        if (xamls[entryIdx].absPath.has_parent_path()) {
            outInput.resourceSearchRoot = xamls[entryIdx].absPath.parent_path().lexically_normal().generic_string();
        }
    } else {
        outInput.resourceSearchRoot = sampleRoot.generic_string();
    }

    for (std::size_t i = 0u; i < xamls.size(); ++i) {
        if (i == entryIdx) continue;
        const auto& item = xamls[i];
        if (item.isDataSamples || item.isDataTheme || item.isDataPagePreviews ||
            item.isResources || item.isLanguage) {
            continue;
        }
        std::string text = item.content;
        if (text.empty() && !ReadFileText(item.absPath, text)) continue;
        if (!text.empty()) {
            outInput.additionalXamlSources.push_back(aero::SourceFile{item.normPath, std::move(text)});
        }
    }

    for (const auto& sp : scripts) {
        std::string text;
        if (ReadFileText(sp, text)) {
            outInput.scriptSources.push_back(aero::SourceFile{sp.generic_string(), std::move(text)});
        }
    }

    auto addSearchDir = [&](const fs::path& d) {
        std::error_code dEc;
        if (!fs::is_directory(d, dEc)) return;
        const std::string s = d.lexically_normal().generic_string();
        if (std::find(outInput.resourceSearchPaths.begin(), outInput.resourceSearchPaths.end(), s) ==
            outInput.resourceSearchPaths.end()) {
            outInput.resourceSearchPaths.push_back(s);
        }
    };
    const fs::path dataDir = sampleRoot / "Data";
    const char* kSubs[] = {
        "", "Images", "Images/Items", "Fonts", "Sounds",
        "Samples", "Samples/Images", "Samples/Fonts", "Theme", "Theme/Fonts"
    };
    for (const fs::path& base : {sampleRoot, dataDir}) {
        for (const char* sub : kSubs) {
            addSearchDir(sub[0] == '\0' ? base : (base / sub));
        }
    }
    fs::path probe = sampleRoot.is_absolute() ? sampleRoot : fs::absolute(sampleRoot, ec);
    for (int up = 0; up < 5 && !probe.empty(); ++up) {
        addSearchDir(probe / "Theme" / "Data");
        addSearchDir(probe / "Theme" / "Data" / "Theme");
        addSearchDir(probe / "Theme" / "Data" / "Theme" / "Fonts");
        addSearchDir(probe / "Samples" / "Theme" / "Data");
        addSearchDir(probe / "Samples" / "Theme" / "Data" / "Theme");
        addSearchDir(probe / "Samples" / "Theme" / "Data" / "Theme" / "Fonts");
        const fs::path parent = probe.parent_path();
        if (parent == probe) break;
        probe = parent;
    }

    return !outInput.xamlContent.empty() || !outInput.scriptSources.empty();
}

[[nodiscard]] int EmitSamplesDllCppFile(
    std::string_view outCppPath,
    std::string_view outArpkObjPath,
    std::string_view samplesRootDir,
    std::string_view explicitAssemblyName,
    std::string_view explicitStdlibDllPath,
    std::string_view explicitStdlibDir,
    const std::vector<std::string>& packageSearchDirs,
    bool enableO2) {
    namespace fs = std::filesystem;
    for (const auto& pdir : packageSearchDirs) {
        if (!pdir.empty()) {
            aero::AssemblyRuntimeRegistry::Global().AddAssemblySearchDirectory(pdir);
        }
    }
    std::error_code ec;
    const fs::path rootDir = fs::path(samplesRootDir).lexically_normal();
    if (samplesRootDir.empty() || !fs::is_directory(rootDir, ec)) {
        std::cerr << "aero-compiler: --samples-root directory does not exist: " << samplesRootDir << "\n";
        return 1;
    }

    const std::string asmName = explicitAssemblyName.empty()
        ? std::string("Aero.Samples")
        : std::string(explicitAssemblyName);

    struct CandidateSampleDir {
        std::string sampleId;
        std::string shortName;
        fs::path dirPath;
    };
    std::vector<CandidateSampleDir> candidates;

    auto hasDirectProjectFiles = [](const fs::path& d) noexcept -> bool {
        std::error_code dEc;
        for (const fs::path& probe : {d, d / "Data"}) {
            if (!fs::is_directory(probe, dEc)) continue;
            for (const auto& item : fs::directory_iterator(probe, dEc)) {
                if (dEc || !item.is_regular_file(dEc)) continue;
                const std::string ext = item.path().extension().string();
                if (aero::str::EqualsIgnoreCase(ext, ".xaml") ||
                    aero::str::EqualsIgnoreCase(ext, ".axaml") ||
                    aero::str::EqualsIgnoreCase(ext, ".rs") ||
                    aero::str::EqualsIgnoreCase(ext, ".cs")) {
                    return true;
                }
            }
        }
        return false;
    };

    std::vector<fs::path> topDirs;
    for (const auto& entry : fs::directory_iterator(rootDir, ec)) {
        if (!ec && entry.is_directory(ec)) {
            topDirs.push_back(entry.path());
        }
    }
    std::sort(topDirs.begin(), topDirs.end());

    for (const fs::path& child : topDirs) {
        const std::string childName = child.filename().string();
        std::error_code pkgEc;
        if (aero::str::EqualsIgnoreCase(childName, "Packages") ||
            fs::is_regular_file(child / "aero-package.json", pkgEc)) {
            continue;
        }
        if (hasDirectProjectFiles(child)) {
            candidates.push_back(CandidateSampleDir{childName, childName, child});
        } else {
            std::vector<fs::path> subDirs;
            std::error_code subIterEc;
            for (const auto& sub : fs::directory_iterator(child, subIterEc)) {
                std::error_code subDirEc;
                std::error_code subPkgEc;
                if (!subIterEc && sub.is_directory(subDirEc) &&
                    !fs::is_regular_file(sub.path() / "aero-package.json", subPkgEc) &&
                    hasDirectProjectFiles(sub.path())) {
                    subDirs.push_back(sub.path());
                }
            }
            std::sort(subDirs.begin(), subDirs.end());
            for (const fs::path& sub : subDirs) {
                const std::string subName = sub.filename().string();
                candidates.push_back(CandidateSampleDir{childName + "/" + subName, subName, sub});
            }
        }
    }

    if (candidates.empty()) {
        std::cerr << "aero-compiler: no sample projects discovered under " << rootDir.generic_string() << "\n";
        return 1;
    }

    aero::AeroResourcePackBuilder packBuilder;
    packBuilder.SetAssemblyName(asmName);

    std::vector<aero::AeroSampleCatalogEntry> catalogEntries;
    catalogEntries.reserve(candidates.size());

    const aero::AeroCompilerV3 compiler;
    std::size_t totalBytecodeBytes = 0u;

    for (const auto& cand : candidates) {
        aero::AeroV3CompileInput ci;
        std::uint32_t defW = 1000u;
        std::uint32_t defH = 640u;
        std::string winTitle;
        if (!DiscoverSingleSampleForPack(cand.dirPath, ci, defW, defH, winTitle)) {
            continue;
        }
        ci.includeStdlib = true;
        ci.useStdlibDll = true;
        ci.stdlibDllPath = std::string(explicitStdlibDllPath);
        ci.stdlibRootDir = std::string(explicitStdlibDir);
        ci.packageSearchDirs = packageSearchDirs;
        ci.retainStdlibDllCache = true;
        ci.retainBytecodeModules = true;
        ci.skipRawBytecodeOutput = true;
        ci.allowDiskCache = false;
        ci.allowStdlibCache = false;
        ci.optimizeBytecode = enableO2;
        ci.emitAotCpp = false;

        const aero::AeroV3CompileResult res = compiler.Compile(ci);
        if (!res.succeeded || res.bytecodeModules.empty()) {
            std::cerr << "aero-compiler: failed to compile sample '" << cand.sampleId << "' for DLL:\n";
            for (const auto& d : res.diagnostics) {
                std::cerr << "  " << d << "\n";
            }
            return 1;
        }

        const std::vector<std::uint8_t> arbcBytes = aero::EncodeArbcBundle(res.bytecodeModules);
        totalBytecodeBytes += arbcBytes.size();
        const std::string arbcUri = aero::MakeSampleProgramArbcUri(cand.sampleId);
        (void)packBuilder.AddPayload(
            arbcUri, {}, aero::AeroResKind::RawBytes, arbcBytes.data(), arbcBytes.size(), true);

        (void)packBuilder.PopulateScopedDirectory(
            cand.dirPath,
            cand.sampleId,
            /*includeStaticAssets=*/true,
            16u * 1024u * 1024u,
            ci.xamlPath);

        std::string modCsv;
        for (const auto& bm : res.bytecodeModules) {
            if (!modCsv.empty()) modCsv.push_back(',');
            modCsv.append(bm.name);
        }

        aero::AeroSampleCatalogEntry cat{};
        cat.sampleId = cand.sampleId;
        cat.shortName = cand.shortName;
        cat.rootClassName = res.rootClassName;
        cat.defaultWidth = defW;
        cat.defaultHeight = defH;
        cat.windowTitle = std::move(winTitle);
        cat.moduleListCsv = std::move(modCsv);
        catalogEntries.push_back(std::move(cat));
    }

    if (catalogEntries.empty()) {
        std::cerr << "aero-compiler: zero samples compiled from " << rootDir.generic_string() << "\n";
        return 1;
    }

    std::string catalogTsv;
    aero::EncodeSampleCatalogTsv(catalogEntries, catalogTsv);
    (void)packBuilder.AddPayload(
        aero::kAeroSampleCatalogPackUri,
        {},
        aero::AeroResKind::RawBytes,
        catalogTsv.data(),
        catalogTsv.size(),
        false);

    std::vector<std::uint8_t> arpkBytes;
    packBuilder.Build(arpkBytes);

    const std::uint64_t resChecksum = arpkBytes.empty()
        ? 0u
        : realscript::bytecode::fastChecksum64(arpkBytes.data(), arpkBytes.size());
    const std::uint32_t asmFlags =
        AERO_ASM_FLAG_REACTIVE_MACROS |
        (enableO2 ? AERO_ASM_FLAG_OPTIMIZED_O2 : 0u) |
        AERO_ASM_FLAG_HAS_RESOURCE_PACK;

    bool useExternalCoffObj = false;
#if defined(_WIN32)
    if (!outArpkObjPath.empty()) {
        if (!WriteWin32CoffAerorsObj(fs::path(outArpkObjPath), arpkBytes)) {
            std::cerr << "aero-compiler: failed to write Win32 COFF .aerors object: " << outArpkObjPath << "\n";
            return 1;
        }
        useExternalCoffObj = true;
    }
#else
    (void)outArpkObjPath;
#endif

    std::ostringstream cpp;
    cpp << "// Auto-generated by aero-compiler --emit-samples-dll-cpp. Do not edit manually.\n"
        << "#include \"AeroNativeFfiHash.h\"\n"
        << "#include \"aero/compiler/AeroAssemblyAbi.h\"\n"
        << "#include <cstdint>\n\n";
    if (useExternalCoffObj) {
        cpp << "extern \"C\" const std::uint8_t aero_assembly_arpk_bytes[];\n\n";
    } else if (!arpkBytes.empty()) {
        AppendSectionWordArrayDefinition(
            cpp, "extern \"C\" AERO_RODATA_RES_SECTION", "aero_assembly_arpk_words", arpkBytes);
    }

    cpp << "namespace {\n\n"
        << "const char kAssemblyName[] = \"" << asmName << "\";\n"
        << "const char kDepCsv[] = \"Aero.Stdlib\";\n"
        << "const char kModCsv[] = \"\";\n"
        << "const char kXmlnsCsv[] = \"\";\n\n"
        << "const AeroAssemblyDllHeader kAssemblyHeader = {\n"
        << "    AERO_ASSEMBLY_DLL_MAGIC,\n"
        << "    AERO_ASSEMBLY_DLL_ABI_VERSION,\n"
        << "    static_cast<std::uint32_t>(sizeof(AeroAssemblyDllHeader)),\n"
        << "    " << asmFlags << "u,\n"
        << "    " << realscript::kSdkCompatibilityVersion << "u,\n"
        << "    1u, 0u, 0u,\n"
        << "    AERO_NATIVE_FFI_SIGNATURE_HASH64,\n"
        << "    kAssemblyName,\n"
        << "    kDepCsv,\n"
        << "    kModCsv,\n"
        << "    kXmlnsCsv,\n"
        << "    nullptr, 0ULL, 0ULL,\n"
        << "    nullptr, 0ULL, 0ULL,\n"
        << "    " << (useExternalCoffObj
                      ? "aero_assembly_arpk_bytes"
                      : (arpkBytes.empty()
                             ? "nullptr"
                             : "reinterpret_cast<const std::uint8_t*>(aero_assembly_arpk_words)")) << ",\n"
        << "    " << arpkBytes.size() << "ULL,\n"
        << "    " << resChecksum << "ULL\n"
        << "};\n\n"
        << "} // namespace\n\n"
        << "extern \"C\" AERO_ASSEMBLY_API const AeroAssemblyDllHeader* aero_assembly_get_header(void) {\n"
        << "    return &kAssemblyHeader;\n"
        << "}\n";

    const std::string cppText = cpp.str();
    std::string existing;
    if (!ReadFileText(fs::path(outCppPath), existing) || existing != cppText) {
        if (!WriteFileBytes(fs::path(outCppPath), cppText.data(), cppText.size())) {
            std::cerr << "aero-compiler: failed to write Samples DLL C++ file: " << outCppPath << "\n";
            return 1;
        }
    }

    std::printf(
        "aero-compiler: packed '%s' (%zu samples, %zu logical entries, %zu arbc B, %zu total .aerors ARPK B)\n",
        asmName.c_str(),
        catalogEntries.size(),
        packBuilder.EntryCount(),
        totalBytecodeBytes,
        arpkBytes.size());
    return 0;
}
[[nodiscard]] int EmitStdlibDllCppFile(
    std::string_view outCppPath,
    std::string_view explicitStdlibDir,
    bool enableO2) {
    const std::vector<aero::SourceFile> stdlibSources =
        aero::LoadStdlibModulePack(explicitStdlibDir);
    if (stdlibSources.empty()) {
        std::cerr << "aero-compiler: failed to locate stdlib Aero.Native / Aero.UI sources\n";
        return 1;
    }

    aero::rs_comp::CompilationOptions compOpts;
    compOpts.allowDefaultBuiltinPacks = true;
    compOpts.capturePrecompiledFrontend = true;
    compOpts.populateSnapshot = false;
    compOpts.collectSymbolOccurrences = false;
    compOpts.emitDebugInfo = false;
    compOpts.macroPlugins.push_back(aero::rs_comp::createStandardReactiveMacroPlugin());

    const aero::rs_comp::Compilation compilation(stdlibSources, std::move(compOpts));
    aero::rs_comp::BuildResult buildRes = compilation.build(nullptr);
    for (const auto& d : buildRes.diagnostics.items()) {
        const char* sev = d.severity == aero::rs_diag::DiagnosticSeverity::Error ? "error" : "warning";
        std::cerr << (d.sourceName.empty() ? std::string("<stdlib>") : d.sourceName)
                  << ": " << sev << " " << d.code << ": " << d.message << "\n";
    }
    if (buildRes.diagnostics.hasErrors() || !buildRes.precompiledFrontend) {
        std::cerr << "aero-compiler: stdlib compilation failed for DLL emission\n";
        return 1;
    }

    const auto hasModule = [&](std::string_view modName) {
        return buildRes.precompiledFrontend->findModule(modName) != nullptr;
    };
    if (!hasModule("RealScript.Math") || !hasModule("Aero.Native") || !hasModule("Aero.UI")) {
        std::cerr << "aero-compiler: stdlib pack missing required module (RealScript.Math, Aero.Native, or Aero.UI)\n";
        return 1;
    }

    // CRITICAL: strip Aero.Native dummy MIR bodies BEFORE O2 optimizer so calls keep native hooks intact.
    aero::StripAeroNativeMirBodies(buildRes.modules);

    if (enableO2) {
        aero::rs_opt::Options optOpts;
        optOpts.level = aero::rs_opt::Level::Aggressive;
        optOpts.maximumIterations = 4;
        optOpts.preserveDebugInfo = false;
        optOpts.enableInlining = true;
        optOpts.enableLicm = true;
        optOpts.enableStructFieldForwarding = true;
        optOpts.enableDevirtualization = true;

        aero::rs_diag::DiagnosticBag optDiag;
        const aero::rs_opt::Optimizer optimizer;
        auto optRes = optimizer.optimize(std::move(buildRes.modules), optDiag, optOpts);
        for (const auto& d : optDiag.items()) {
            const char* sev = d.severity == aero::rs_diag::DiagnosticSeverity::Error ? "error" : "warning";
            std::cerr << d.sourceName << ": " << sev << " " << d.code << ": " << d.message << "\n";
        }
        if (optDiag.hasErrors()) {
            std::cerr << "aero-compiler: MIR O2 optimization failed for stdlib DLL\n";
            return 1;
        }
        buildRes.modules = std::move(optRes.modules);
    }

    for (auto& mirMod : buildRes.modules) {
        mirMod.sourceFiles.clear();
        for (auto& fn : mirMod.functions) {
            fn.debugInfo.sourceName.clear();
            fn.debugInfo.sourceFileId = 0u;
            fn.debugInfo.declaration = {};
            fn.debugInfo.body = {};
            fn.debugInfo.sequencePoints.clear();
            fn.debugInfo.locals.clear();
        }
    }

    aero::rs_bc::Lowerer lowerer;
    std::vector<aero::rs_bc::Module> bcModules;
    bcModules.reserve(buildRes.modules.size());
    std::string moduleListCsv;
    for (const auto& mirMod : buildRes.modules) {
        auto bcMod = lowerer.lower(mirMod);
        aero::rs_diag::DiagnosticBag bcDiag;
        if (!aero::rs_bc::verifyModule(bcMod, bcDiag) || bcDiag.hasErrors()) {
            for (const auto& d : bcDiag.items()) {
                std::cerr << d.sourceName << ": " << d.code << ": " << d.message << "\n";
            }
            std::cerr << "aero-compiler: bytecode verification failed for stdlib module "
                      << mirMod.name << "\n";
            return 1;
        }
        if (!moduleListCsv.empty()) {
            moduleListCsv.push_back(',');
        }
        moduleListCsv.append(bcMod.name);
        bcModules.push_back(std::move(bcMod));
    }

    const std::vector<std::uint8_t> frontendBytes =
        aero::rs_comp::encodePrecompiledFrontendPack(*buildRes.precompiledFrontend);
    const std::vector<std::uint8_t> lazyBytes =
        aero::rs_bc::encodeLazyBytecodeBundle(bcModules, 24576u);

    const std::uint64_t stdlibHash = aero::ComputeStdlibPackHash(stdlibSources, true);
    const std::uint64_t frontendChecksum =
        aero::ComputeStdlibDllChecksum64(frontendBytes.data(), frontendBytes.size());
    const std::uint64_t lazyChecksum =
        aero::ComputeStdlibDllChecksum64(lazyBytes.data(), lazyBytes.size());
    const std::uint32_t flags =
        AERO_STDLIB_FLAG_REACTIVE_MACROS | (enableO2 ? AERO_STDLIB_FLAG_OPTIMIZED_O2 : 0u);

    std::ostringstream cpp;
    cpp << "// Auto-generated by aero-compiler --emit-stdlib-dll-cpp. Do not edit manually.\n"
        << "#include \"AeroNativeFfiHash.h\"\n"
        << "#include \"aero/compiler/AeroAssemblyAbi.h\"\n"
        << "#include \"aero/compiler/StdlibDllAbi.h\"\n"
        << "#include <cstdint>\n\n"
        << "namespace {\n\n";
    AppendWordArrayDefinition(cpp, "kFrontendPackWords", frontendBytes);
    AppendWordArrayDefinition(cpp, "kLazyBytecodeWords", lazyBytes);
    const std::uint32_t asmFlags =
        AERO_ASM_FLAG_REACTIVE_MACROS |
        (enableO2 ? AERO_ASM_FLAG_OPTIMIZED_O2 : 0u) |
        AERO_ASM_FLAG_HAS_FRONTEND_PACK |
        AERO_ASM_FLAG_HAS_LAZY_BYTECODE;
    cpp << "const char kModuleListCsv[] = \"" << moduleListCsv << "\";\n"
        << "const char kStdlibAssemblyName[] = \"Aero.Stdlib\";\n"
        << "const char kEmptyCsv[] = \"\";\n\n"
        << "const AeroStdlibDllHeader kStdlibHeader = {\n"
        << "    AERO_STDLIB_DLL_MAGIC,\n"
        << "    AERO_STDLIB_DLL_ABI_VERSION,\n"
        << "    static_cast<std::uint32_t>(sizeof(AeroStdlibDllHeader)),\n"
        << "    " << flags << "u,\n"
        << "    " << realscript::kVersionMajor << "u,\n"
        << "    " << realscript::kVersionMinor << "u,\n"
        << "    " << realscript::kVersionPatch << "u,\n"
        << "    " << realscript::kSdkCompatibilityVersion << "u,\n"
        << "    " << stdlibHash << "ULL,\n"
        << "    " << frontendChecksum << "ULL,\n"
        << "    " << lazyChecksum << "ULL,\n"
        << "    reinterpret_cast<const std::uint8_t*>(kFrontendPackWords),\n"
        << "    " << frontendBytes.size() << "ULL,\n"
        << "    reinterpret_cast<const std::uint8_t*>(kLazyBytecodeWords),\n"
        << "    " << lazyBytes.size() << "ULL,\n"
        << "    kModuleListCsv\n"
        << "};\n\n"
        << "const AeroAssemblyDllHeader kStdlibAssemblyHeader = {\n"
        << "    AERO_ASSEMBLY_DLL_MAGIC,\n"
        << "    AERO_ASSEMBLY_DLL_ABI_VERSION,\n"
        << "    static_cast<std::uint32_t>(sizeof(AeroAssemblyDllHeader)),\n"
        << "    " << asmFlags << "u,\n"
        << "    " << realscript::kSdkCompatibilityVersion << "u,\n"
        << "    " << realscript::kVersionMajor << "u,\n"
        << "    " << realscript::kVersionMinor << "u,\n"
        << "    " << realscript::kVersionPatch << "u,\n"
        << "    AERO_NATIVE_FFI_SIGNATURE_HASH64,\n"
        << "    kStdlibAssemblyName,\n"
        << "    kEmptyCsv,\n"
        << "    kModuleListCsv,\n"
        << "    kEmptyCsv,\n"
        << "    reinterpret_cast<const std::uint8_t*>(kFrontendPackWords),\n"
        << "    " << frontendBytes.size() << "ULL,\n"
        << "    " << frontendChecksum << "ULL,\n"
        << "    reinterpret_cast<const std::uint8_t*>(kLazyBytecodeWords),\n"
        << "    " << lazyBytes.size() << "ULL,\n"
        << "    " << lazyChecksum << "ULL,\n"
        << "    nullptr, 0ULL, 0ULL\n"
        << "};\n\n"
        << "} // namespace\n\n"
        << "extern \"C\" AERO_STDLIB_API const AeroStdlibDllHeader* aero_stdlib_get_header(void) {\n"
        << "    return &kStdlibHeader;\n"
        << "}\n\n"
        << "extern \"C\" AERO_ASSEMBLY_API const AeroAssemblyDllHeader* aero_assembly_get_header(void) {\n"
        << "    return &kStdlibAssemblyHeader;\n"
        << "}\n";

    const std::string cppText = cpp.str();
    const std::filesystem::path outPath(outCppPath);
    std::string existing;
    if (ReadFileText(outPath, existing) && existing == cppText) {
        std::printf(
            "aero-compiler: stdlib DLL C++ unchanged (%zu frontend B, %zu lazy bytecode B, opt=%s)\n",
            frontendBytes.size(),
            lazyBytes.size(),
            enableO2 ? "O2" : "O0");
        return 0;
    }

    if (!WriteFileBytes(outPath, cppText.data(), cppText.size())) {
        std::cerr << "Failed to write stdlib DLL C++ file: " << outCppPath << "\n";
        return 1;
    }
    std::printf(
        "aero-compiler: emitted stdlib DLL C++ (%zu modules, %zu frontend B, %zu lazy bytecode B, opt=%s)\n",
        bcModules.size(),
        frontendBytes.size(),
        lazyBytes.size(),
        enableO2 ? "O2" : "O0");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    aero::AeroV3CompileInput input;
    std::vector<std::string> xamlFilePaths;
    std::vector<std::string> scriptPaths;
    std::string outRsPath;
    std::string outDirPath;
    std::string outArbcPath;
    std::string compileBamlInPath;
    std::string packResourcesDir;
    std::string assemblyName;
    std::string genericOutPath;
    std::string aotCppPath;
    std::string emitStdlibDllCppPath;
    std::string emitAssemblyDllCppPath;
    std::string emitSatelliteDllCppPath;
    std::string emitPackagePath;
    std::string buildPackageTarget;
    std::string manifestFilePath;
    std::string explicitVersionStr;
    std::string emitSamplesDllCppPath;
    std::string samplesRootPath;
    std::string outArpkObjPath;
    std::string explicitStdlibDllPath;
    std::string assemblyResourcesDir;
    std::string sampleDirPath;
    std::string explicitCacheDir;
    bool compiledXamlCatalog = false;
    bool packBamlIntoArbc = false;
    bool noCache = false;
    bool optO0 = false;
    bool optO2 = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto needNext = [&](std::string_view opt) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for option " << opt << "\n";
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            PrintUsage();
            return 0;
        }
        if (arg == "--xaml") {
            const char* v = needNext(arg);
            if (!v) return 2;
            xamlFilePaths.emplace_back(v);
        } else if (arg == "--rs") {
            const char* v = needNext(arg);
            if (!v) return 2;
            scriptPaths.emplace_back(v);
        } else if (arg == "--out-rs") {
            const char* v = needNext(arg);
            if (!v) return 2;
            outRsPath = v;
        } else if (arg == "--out-dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            outDirPath = v;
        } else if (arg == "--aot-cpp") {
            const char* v = needNext(arg);
            if (!v) return 2;
            aotCppPath = v;
            input.emitAotCpp = true;
        } else if (arg == "--aot-ns") {
            const char* v = needNext(arg);
            if (!v) return 2;
            input.aotCppNamespace = v;
        } else if (arg == "--aot-full-tiers") {
            input.aotTrustedReleaseOnly = false;
        } else if (arg == "--aot-trusted-release-only") {
            input.aotTrustedReleaseOnly = true;
        } else if (arg == "--emit-stdlib-dll-cpp") {
            const char* v = needNext(arg);
            if (!v) return 2;
            emitStdlibDllCppPath = v;
        } else if (arg == "--emit-assembly-dll-cpp") {
            const char* v = needNext(arg);
            if (!v) return 2;
            emitAssemblyDllCppPath = v;
        } else if (arg == "--emit-satellite-dll-cpp") {
            const char* v = needNext(arg);
            if (!v) return 2;
            emitSatelliteDllCppPath = v;
        } else if (arg == "--emit-package") {
            const char* v = needNext(arg);
            if (!v) return 2;
            emitPackagePath = v;
        } else if (arg == "--build-package") {
            const char* v = needNext(arg);
            if (!v) return 2;
            buildPackageTarget = v;
        } else if (arg == "--manifest") {
            const char* v = needNext(arg);
            if (!v) return 2;
            manifestFilePath = v;
        } else if (arg == "--version") {
            const char* v = needNext(arg);
            if (!v) return 2;
            explicitVersionStr = v;
        } else if (arg == "--package-dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            input.packageSearchDirs.emplace_back(v);
        } else if (arg == "--emit-samples-dll-cpp") {
            const char* v = needNext(arg);
            if (!v) return 2;
            emitSamplesDllCppPath = v;
        } else if (arg == "--samples-root") {
            const char* v = needNext(arg);
            if (!v) return 2;
            samplesRootPath = v;
        } else if (arg == "--out-arpk-obj") {
            const char* v = needNext(arg);
            if (!v) return 2;
            outArpkObjPath = v;
        } else if (arg == "--stdlib-dll") {
            const char* v = needNext(arg);
            if (!v) return 2;
            explicitStdlibDllPath = v;
            input.stdlibDllPath = v;
            input.useStdlibDll = true;
        } else if (arg == "--resources") {
            const char* v = needNext(arg);
            if (!v) return 2;
            assemblyResourcesDir = v;
        } else if (arg == "--ref-dll" || arg == "--ref") {
            const char* v = needNext(arg);
            if (!v) return 2;
            input.referencedAssemblyDllPaths.emplace_back(v);
        } else if (arg == "--O2" || arg == "-O2") {
            optO2 = true;
            optO0 = false;
            input.optimizeBytecode = true;
        } else if (arg == "--O0" || arg == "-O0") {
            optO0 = true;
            optO2 = false;
            input.optimizeBytecode = false;
        } else if (arg == "--stdlib") {
            const char* v = needNext(arg);
            if (!v) return 2;
            input.stdlibRootDir = v;
        } else if (arg == "--stdlib-packages") {
            const char* v = needNext(arg);
            if (!v) return 2;
            if (!ParseStdlibPackageCsv(v, input.stdlibPackages)) {
                std::cerr << "Invalid --stdlib-packages value: " << v << "\n";
                return 2;
            }
        } else if (arg == "--sample-dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            sampleDirPath = v;
        } else if (arg == "--compiled-xaml-catalog") {
            compiledXamlCatalog = true;
        } else if (arg == "--compile-baml") {
            const char* v = needNext(arg);
            if (!v) return 2;
            compileBamlInPath = v;
        } else if (arg == "--pack-resources") {
            const char* v = needNext(arg);
            if (!v) return 2;
            packResourcesDir = v;
        } else if (arg == "--assembly-name") {
            const char* v = needNext(arg);
            if (!v) return 2;
            assemblyName = v;
        } else if (arg == "--pack-baml") {
            packBamlIntoArbc = true;
        } else if (arg == "--out") {
            const char* v = needNext(arg);
            if (!v) return 2;
            genericOutPath = v;
        } else if (arg == "--out-arbc") {
            const char* v = needNext(arg);
            if (!v) return 2;
            outArbcPath = v;
        } else if (arg == "--no-stdlib") {
            input.includeStdlib = false;
        } else if (arg == "--cache-dir") {
            const char* v = needNext(arg);
            if (!v) return 2;
            explicitCacheDir = v;
        } else if (arg == "--no-cache") {
            noCache = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            PrintUsage();
            return 2;
        }
    }

    if (!compileBamlInPath.empty()) {
        std::string xmlText;
        if (!ReadFileText(std::filesystem::path(compileBamlInPath), xmlText)) {
            std::cerr << "Failed to read XAML input for --compile-baml: " << compileBamlInPath << "\n";
            return 1;
        }
        aero::AeroBamlModule bamlMod;
        if (!aero::CompileXmlToBaml(xmlText, bamlMod)) {
            std::cerr << "CompileXmlToBaml failed for: " << compileBamlInPath << "\n";
            return 1;
        }
        std::vector<std::uint8_t> abmlBytes;
        aero::SerializeBaml(bamlMod, abmlBytes, aero::BamlHeaderFlag_TrustedContainer);
        std::filesystem::path dstPath = genericOutPath.empty()
            ? std::filesystem::path(compileBamlInPath).replace_extension(".abml")
            : std::filesystem::path(genericOutPath);
        if (!WriteFileBytes(dstPath, abmlBytes.data(), abmlBytes.size())) {
            std::cerr << "Failed to write ABML output: " << dstPath.generic_string() << "\n";
            return 1;
        }
        std::printf(
            "aero-compiler: compiled ABML (%zu nodes, %zu attrs, %zu strings, %zu B -> %s)\n",
            bamlMod.Nodes().size(),
            bamlMod.Attrs().size(),
            bamlMod.StringCount(),
            abmlBytes.size(),
            dstPath.generic_string().c_str());
        return 0;
    }

    if (!packResourcesDir.empty()) {
        aero::AeroResourcePackBuilder builder;
        if (!assemblyName.empty()) {
            builder.SetAssemblyName(assemblyName);
        }
        const std::size_t added = builder.PopulateFromDirectory(std::filesystem::path(packResourcesDir));
        std::vector<std::uint8_t> arpkBytes;
        builder.Build(arpkBytes);
        const std::filesystem::path dstPath = genericOutPath.empty()
            ? (std::filesystem::path(packResourcesDir).filename().replace_extension(".arpk"))
            : std::filesystem::path(genericOutPath);
        if (!WriteFileBytes(dstPath, arpkBytes.data(), arpkBytes.size())) {
            std::cerr << "Failed to write ARPK output: " << dstPath.generic_string() << "\n";
            return 1;
        }
        std::printf(
            "aero-compiler: packed ARPK (%zu logical entries, %zu B -> %s)\n",
            added,
            arpkBytes.size(),
            dstPath.generic_string().c_str());
        return 0;
    }

    if (!emitSamplesDllCppPath.empty()) {
        const bool enableSamplesO2 = optO0 ? false : (optO2 ? true : true);
        return EmitSamplesDllCppFile(
            emitSamplesDllCppPath,
            outArpkObjPath,
            samplesRootPath,
            assemblyName,
            explicitStdlibDllPath,
            input.stdlibRootDir,
            input.packageSearchDirs,
            enableSamplesO2);
    }

    if (!buildPackageTarget.empty()) {
        if (manifestFilePath.empty()) {
            manifestFilePath = buildPackageTarget;
        }
        if (emitPackagePath.empty()) {
            if (!genericOutPath.empty()) {
                emitPackagePath = genericOutPath;
            } else {
                aero::AeroPackageManifest tmpMan;
                if (aero::LoadAeroPackageManifest(std::filesystem::path(buildPackageTarget), tmpMan)) {
                    emitPackagePath = (tmpMan.packageRootDir / (tmpMan.name + ".aeropkg")).generic_string();
                } else {
                    emitPackagePath = (std::filesystem::path(buildPackageTarget).stem().string() + ".aeropkg");
                }
            }
        }
    }

    if (!emitAssemblyDllCppPath.empty() || !emitSatelliteDllCppPath.empty() || !emitPackagePath.empty()) {
        const bool isSat = !emitSatelliteDllCppPath.empty();
        const std::string& targetCpp = isSat ? emitSatelliteDllCppPath : emitAssemblyDllCppPath;
        const bool enableAsmO2 = optO0 ? false : (optO2 ? true : true);
        return EmitControlPackageOrDll(
            targetCpp,
            emitPackagePath,
            manifestFilePath,
            assemblyName,
            explicitVersionStr,
            isSat,
            xamlFilePaths,
            scriptPaths,
            assemblyResourcesDir,
            input.referencedAssemblyDllPaths,
            input.packageSearchDirs,
            explicitStdlibDllPath,
            input.stdlibRootDir,
            enableAsmO2);
    }

    if (!emitStdlibDllCppPath.empty()) {
        const bool enableStdlibO2 = optO0 ? false : (optO2 ? true : true);
        return EmitStdlibDllCppFile(emitStdlibDllCppPath, input.stdlibRootDir, enableStdlibO2);
    }

    if (!sampleDirPath.empty()) {
        DiscoverCompilerSampleDir(sampleDirPath, xamlFilePaths, scriptPaths, input);
        if (compiledXamlCatalog) {
            aero::CollectCatalogXamlEntries(sampleDirPath, input.catalogXamlSources);
        }
    }

    if (xamlFilePaths.empty() && scriptPaths.empty()) {
        PrintUsage();
        return 0;
    }

    if (noCache) {
        input.allowDiskCache = false;
        input.cacheDir.clear();
    } else if (!explicitCacheDir.empty()) {
        input.cacheDir = explicitCacheDir;
    } else {
        const std::string envCache = ReadEnvString("AERO_CACHE_DIR");
        if (!envCache.empty()) {
            input.cacheDir = envCache;
        } else {
            const std::filesystem::path exeDir = ResolveExecutableDir(argc > 0 ? argv[0] : nullptr);
            if (!exeDir.empty()) {
                input.cacheDir = (exeDir / "aero_stdlib_cache").lexically_normal().generic_string();
            }
        }
    }

    if (!xamlFilePaths.empty()) {
        std::size_t primaryIdx = 0u;
        for (std::size_t i = 0u; i < xamlFilePaths.size(); ++i) {
            const std::string fname = std::filesystem::path(xamlFilePaths[i]).filename().string();
            if (aero::str::EqualsIgnoreCase(fname, "MainWindow.xaml")) {
                primaryIdx = i;
                break;
            }
        }
        for (std::size_t i = 0u; i < xamlFilePaths.size(); ++i) {
            const std::filesystem::path xp(xamlFilePaths[i]);
            std::string content;
            if (!ReadFileText(xp, content)) {
                std::cerr << "Failed to read XAML file: " << xamlFilePaths[i] << "\n";
                return 1;
            }
            const std::string normPath = xp.lexically_normal().generic_string();
            if (i == primaryIdx) {
                input.xamlPath = normPath;
                if (input.resourceSearchRoot.empty() && xp.has_parent_path()) {
                    input.resourceSearchRoot = xp.parent_path().lexically_normal().generic_string();
                }
                input.xamlContent = std::move(content);
            } else {
                input.additionalXamlSources.push_back(aero::SourceFile{normPath, std::move(content)});
            }
        }
    }

    for (const auto& sp : scriptPaths) {
        std::string text;
        if (!ReadFileText(sp, text)) {
            std::cerr << "Failed to read script file: " << sp << "\n";
            return 1;
        }
        aero::SourceFile sf;
        sf.path = std::filesystem::path(sp).lexically_normal().generic_string();
        sf.content = std::move(text);
        input.scriptSources.push_back(std::move(sf));
    }

    input.compilerSession = nullptr;

    const aero::AeroCompilerV3 compiler;
    const aero::AeroV3CompileResult result = compiler.Compile(input);

    for (const auto& diag : result.diagnostics) {
        std::cerr << diag << "\n";
    }

    if (!result.succeeded) {
        return 1;
    }

    if (!outRsPath.empty() && !result.generatedPartialRsCode.empty()) {
        if (!WriteFileBytes(outRsPath, result.generatedPartialRsCode.data(), result.generatedPartialRsCode.size())) {
            std::cerr << "Failed to write generated .g.rs: " << outRsPath << "\n";
            return 1;
        }
    }

    if (!outDirPath.empty()) {
        const std::filesystem::path outDir(outDirPath);
        if (!result.generatedPartialRsCode.empty()) {
            const auto rsName = std::filesystem::path(result.generatedPartialRsPath).filename();
            (void)WriteFileBytes(
                outDir / rsName,
                result.generatedPartialRsCode.data(),
                result.generatedPartialRsCode.size());
        }
        if (!result.programImageBytes.empty()) {
            const std::string stem = !result.rootClassName.empty()
                ? result.rootClassName
                : std::string("program");
            (void)WriteFileBytes(
                outDir / (stem + ".rsb"),
                result.programImageBytes.data(),
                result.programImageBytes.size());
        }
    }

    if (!outArbcPath.empty() && !result.programImageBytes.empty()) {
        std::vector<std::uint8_t> finalArbcBytes;
        std::vector<std::string> depAsmNames = result.referencedAssemblyNames;
        if (depAsmNames.empty()) {
            for (const auto& refPath : input.referencedAssemblyDllPaths) {
                if (const auto loaded = aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(std::filesystem::path(refPath))) {
                    depAsmNames.push_back(loaded->assemblyName);
                }
            }
        }
        if (packBamlIntoArbc || !depAsmNames.empty()) {
            std::vector<std::uint8_t> arpkBytes;
            if (packBamlIntoArbc) {
                aero::AeroResourcePackBuilder packBuilder;
                if (!assemblyName.empty()) {
                    packBuilder.SetAssemblyName(assemblyName);
                }
                const std::filesystem::path packRoot = !sampleDirPath.empty()
                    ? std::filesystem::path(sampleDirPath)
                    : (!input.resourceSearchRoot.empty()
                           ? std::filesystem::path(input.resourceSearchRoot)
                           : std::filesystem::path{});
                if (!packRoot.empty()) {
                    (void)packBuilder.PopulateFromDirectory(packRoot, /*includeStaticAssets=*/true, 4u * 1024u * 1024u, input.xamlPath);
                }
                if (!packBuilder.Empty()) {
                    packBuilder.Build(arpkBytes);
                }
            }
            if (!arpkBytes.empty() || !depAsmNames.empty()) {
                finalArbcBytes = aero::EncodeArbcWithResourcePack(
                    result.bytecodeModules,
                    arpkBytes.empty() ? nullptr : arpkBytes.data(),
                    arpkBytes.size(),
                    depAsmNames);
            }
        }
        const auto& outPayload = finalArbcBytes.empty() ? result.programImageBytes : finalArbcBytes;
        if (!WriteFileBytes(outArbcPath, outPayload.data(), outPayload.size())) {
            std::cerr << "Failed to write ARBC bytecode bundle: " << outArbcPath << "\n";
            return 1;
        }
    }

    if (input.emitAotCpp) {
        std::filesystem::path baseStem(aotCppPath);
        std::error_code ec;
        if (std::filesystem::is_directory(baseStem, ec)) {
            baseStem /= "aero_aot_generated";
        } else if (!outDirPath.empty() && !baseStem.has_parent_path()) {
            baseStem = std::filesystem::path(outDirPath) / baseStem;
        }
        const std::string ext = baseStem.extension().string();
        if (ext == ".cpp" || ext == ".h" || ext == ".hpp") {
            baseStem.replace_extension();
        }
        const std::filesystem::path headerPath = baseStem.string() + ".h";
        const std::filesystem::path sourcePath = baseStem.string() + ".cpp";
        const std::string headerFilename = headerPath.filename().generic_string();
        const std::string cppText = RewriteAotHeaderInclude(
            result.aotCpp.scriptAotSource, headerFilename);

        if (!WriteFileBytes(headerPath, result.aotCpp.scriptAotHeader.data(), result.aotCpp.scriptAotHeader.size()) ||
            !WriteFileBytes(sourcePath, cppText.data(), cppText.size())) {
            std::cerr << "Failed to write AOT C++ outputs at " << baseStem.string() << "\n";
            return 1;
        }
    }

    std::printf("aero-compiler: succeeded (%zu bytecode modules, %zu bytes)\n",
        result.bytecodeModules.size(), result.programImageBytes.size());
    return 0;
}
