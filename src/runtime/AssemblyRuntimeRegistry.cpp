#include "aero/runtime/AssemblyRuntimeRegistry.hpp"

#include "AeroNativeFfiHash.h"
#include "aero/asset/AeroPackageManifest.hpp"
#include "aero/core/ArbcCodec.hpp"
#include "aero/core/StringUtils.hpp"
#include "realscript/Version.h"
#include "realscript/bytecode/Bytecode.h"
#include "realscript/bytecode/Lz4Codec.h"
#include "realscript/diagnostics/Diagnostic.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unordered_set>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#  include <dlfcn.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#endif

namespace aero {

namespace {

#if defined(_WIN32)
constexpr const char* kSharedLibPrefix = "";
constexpr const char* kSharedLibExt = ".dll";
#elif defined(__APPLE__)
constexpr const char* kSharedLibPrefix = "lib";
constexpr const char* kSharedLibExt = ".dylib";
#else
constexpr const char* kSharedLibPrefix = "lib";
constexpr const char* kSharedLibExt = ".so";
#endif

[[nodiscard]] std::string FormatHex64(std::uint64_t v) {
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(v));
    return std::string(buf);
}

[[nodiscard]] std::filesystem::path CurrentExeDirectory() {
#if defined(_WIN32)
    std::wstring buf(1024u, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0u) return {};
        if (n < buf.size() - 1u) {
            buf.resize(n);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2u);
    }
#elif defined(__APPLE__)
    uint32_t sz = 0u;
    (void)_NSGetExecutablePath(nullptr, &sz);
    if (sz > 0u) {
        std::string p(sz, '\0');
        if (_NSGetExecutablePath(p.data(), &sz) == 0) {
            return std::filesystem::path(p.c_str()).parent_path();
        }
    }
    return {};
#elif !defined(__EMSCRIPTEN__)
    std::string buf(1024u, '\0');
    const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1u);
    if (n > 0) {
        buf.resize(static_cast<std::size_t>(n));
        return std::filesystem::path(buf).parent_path();
    }
    return {};
#else
    return {};
#endif
}

#if defined(_WIN32)
[[nodiscard]] bool TryFindPeAerorsSection(
    HMODULE mod,
    const std::uint8_t*& outPtr,
    std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!mod) {
        return false;
    }
    const auto baseAddr = reinterpret_cast<std::uintptr_t>(mod) & ~std::uintptr_t{3u};
    const auto* imgBase = reinterpret_cast<const std::uint8_t*>(baseAddr);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imgBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imgBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
    const WORD secCount = nt->FileHeader.NumberOfSections;
    for (WORD i = 0u; i < secCount; ++i) {
        if (std::memcmp(sections[i].Name, ".aerors", 7u) == 0 &&
            (sections[i].Name[7] == '\0' || sections[i].Name[7] == ' ')) {
            const std::size_t virtSize = sections[i].Misc.VirtualSize > 0u
                ? static_cast<std::size_t>(sections[i].Misc.VirtualSize)
                : static_cast<std::size_t>(sections[i].SizeOfRawData);
            if (virtSize < sizeof(AeroResourcePackHeader)) {
                continue;
            }
            const std::uint8_t* secStart = imgBase + sections[i].VirtualAddress;
            const std::size_t maxScan = std::min<std::size_t>(virtSize, 4096u);
            for (std::size_t off = 0u; off + sizeof(AeroResourcePackHeader) <= maxScan; off += 64u) {
                if (HasAeroResourcePackMagic(secStart + off, virtSize - off)) {
                    outPtr = secStart + off;
                    outSize = virtSize - off;
                    return true;
                }
            }
        }
    }
    return false;
}

[[nodiscard]] bool TryFindWin32RcDataArpk(
    HMODULE mod,
    const std::uint8_t*& outPtr,
    std::size_t& outSize) noexcept {
    outPtr = nullptr;
    outSize = 0u;
    if (!mod) {
        return false;
    }
    HRSRC hRes = FindResourceW(mod, L"AERO_ARPK", MAKEINTRESOURCEW(10));
    if (!hRes) {
        return false;
    }
    const DWORD sz = SizeofResource(mod, hRes);
    if (sz < sizeof(AeroResourcePackHeader)) {
        return false;
    }
    HGLOBAL hGlob = LoadResource(mod, hRes);
    if (!hGlob) {
        return false;
    }
    const void* raw = LockResource(hGlob);
    if (!raw || !HasAeroResourcePackMagic(raw, sz)) {
        return false;
    }
    outPtr = static_cast<const std::uint8_t*>(raw);
    outSize = static_cast<std::size_t>(sz);
    return true;
}
#endif

[[nodiscard]] bool PopulateFromHeader(
    const AeroAssemblyDllHeader* hdr,
    std::string_view resolvedPath,
    AssemblyDiscoveryChannel channel,
    LoadedAeroAssembly& outLoaded,
    std::string* outError) {
    if (!hdr) {
        if (outError) *outError = "AeroAssemblyDllHeader pointer is null";
        return false;
    }
    if (hdr->magic != AERO_ASSEMBLY_DLL_MAGIC) {
        if (outError) {
            *outError = "Invalid Assembly DLL magic in '" + std::string(resolvedPath) + "'";
        }
        return false;
    }
    if (hdr->abiVersion != AERO_ASSEMBLY_DLL_ABI_VERSION ||
        hdr->structSize < sizeof(AeroAssemblyDllHeader)) {
        if (outError) {
            *outError = "Incompatible Assembly DLL ABI version (expected " +
                        std::to_string(AERO_ASSEMBLY_DLL_ABI_VERSION) + ", got " +
                        std::to_string(hdr->abiVersion) + ") in '" + std::string(resolvedPath) + "'";
        }
        return false;
    }

    const bool hasCode =
        (hdr->flags & (AERO_ASM_FLAG_HAS_LAZY_BYTECODE | AERO_ASM_FLAG_HAS_ARBC_MODULES)) != 0u;
    if (hasCode) {
        if (hdr->realscriptSdkCompatVersion != realscript::kSdkCompatibilityVersion) {
            if (outError) {
                *outError = "Assembly DLL RealScript SDK compatibility mismatch in '" +
                            std::string(resolvedPath) + "'";
            }
            return false;
        }
        if (hdr->hostFfiSignatureHash64 != AERO_NATIVE_FFI_SIGNATURE_HASH64) {
            if (outError) {
                *outError = "Incompatible Aero.Native host FFI signature hash (expected " +
                            FormatHex64(AERO_NATIVE_FFI_SIGNATURE_HASH64) + ", got " +
                            FormatHex64(hdr->hostFfiSignatureHash64) + ") in '" +
                            std::string(resolvedPath) +
                            "' (rebuild both the Assembly DLL and host executable)";
            }
            return false;
        }
    }

    outLoaded.header = hdr;
    outLoaded.channel = channel;
    outLoaded.resolvedPath = std::string(resolvedPath);
    outLoaded.assemblyName = (hdr->assemblyName && hdr->assemblyName[0] != '\0')
        ? std::string(hdr->assemblyName)
        : std::filesystem::path(resolvedPath).stem().string();

    if ((hdr->flags & AERO_ASM_FLAG_HAS_ARBC_MODULES) != 0u &&
        hdr->bytecodeBytes != nullptr && hdr->bytecodeSize > 0u) {
        const std::uint64_t actualHash = realscript::bytecode::fastChecksum64(
            hdr->bytecodeBytes, static_cast<std::size_t>(hdr->bytecodeSize));
        if (actualHash != hdr->bytecodeChecksum) {
            if (outError) {
                *outError = "Assembly DLL ARBC bytecode checksum mismatch in '" +
                            std::string(resolvedPath) + "'";
            }
            return false;
        }
        std::string arbcErr;
        if (!DecodeArbcBundle(
                hdr->bytecodeBytes,
                static_cast<std::size_t>(hdr->bytecodeSize),
                outLoaded.extensionModules,
                /*allowSingleModuleFallback=*/true,
                &arbcErr)) {
            if (outError) *outError = "Assembly DLL ARBC decode failed: " + arbcErr;
            return false;
        }
    } else if ((hdr->flags & AERO_ASM_FLAG_HAS_LAZY_BYTECODE) != 0u &&
               hdr->bytecodeBytes != nullptr && hdr->bytecodeSize > 0u) {
        auto bundle = std::make_shared<rs_bc::LazyBytecodeBundle>();
        rs_diag::DiagnosticBag diag;
        if (!rs_bc::decodeLazyBytecodeBundleHeader(
                hdr->bytecodeBytes,
                static_cast<std::size_t>(hdr->bytecodeSize),
                *bundle,
                /*copyBlob=*/false,
                diag,
                /*skipChecksum=*/false) ||
            diag.hasErrors()) {
            if (outError) {
                *outError = "Assembly DLL RSLB v4 lazy bundle decode failed in '" +
                            std::string(resolvedPath) + "'";
            }
            return false;
        }
        outLoaded.lazyBytecodeBundle = std::move(bundle);
    }

    if ((hdr->flags & AERO_ASM_FLAG_HAS_RESOURCE_PACK) != 0u &&
        hdr->resourcePackBytes != nullptr && hdr->resourcePackSize > 0u) {
        const std::uint64_t actualResHash = realscript::bytecode::fastChecksum64(
            hdr->resourcePackBytes, static_cast<std::size_t>(hdr->resourcePackSize));
        if (actualResHash != hdr->resourcePackChecksum) {
            if (outError) {
                *outError = "Assembly DLL .aerors ARPK checksum mismatch in '" +
                            std::string(resolvedPath) + "'";
            }
            return false;
        }
        std::string packErr;
        auto packView = AeroResourcePackView::MountFromMemory(
            hdr->resourcePackBytes,
            static_cast<std::size_t>(hdr->resourcePackSize),
            nullptr,
            &packErr);
        if (!packView) {
            if (outError) *outError = "Assembly DLL .aerors mount failed: " + packErr;
            return false;
        }
        outLoaded.resourcePack = std::move(packView);
    }

    return true;
}

[[nodiscard]] bool HasAeroPackageFileMagicOnDisk(const std::filesystem::path& p) noexcept {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;
    std::uint8_t b[4]{};
    in.read(reinterpret_cast<char*>(b), 4);
    if (in.gcount() != 4) return false;
    const std::uint32_t m =
        static_cast<std::uint32_t>(b[0]) |
        (static_cast<std::uint32_t>(b[1]) << 8u) |
        (static_cast<std::uint32_t>(b[2]) << 16u) |
        (static_cast<std::uint32_t>(b[3]) << 24u);
    return m == AERO_PACKAGE_FILE_MAGIC;
}

[[nodiscard]] bool PopulateFromMappedAeroPkg(
    const std::filesystem::path& canonPath,
    std::string_view canonStr,
    LoadedAeroAssembly& outLoaded,
    std::string* outError) {
    std::string mapErr;
    auto mapped = MappedReadOnlyFile::Open(canonPath, &mapErr);
    if (!mapped || !mapped->Data() || mapped->Size() < sizeof(AeroPackageFileHeader)) {
        if (outError) {
            *outError = "Failed to map .aeropkg '" + std::string(canonStr) + "': " +
                        (mapErr.empty() ? "truncated package file" : mapErr);
        }
        return false;
    }

    const std::uint8_t* base = mapped->Data();
    const std::size_t fileSize = mapped->Size();
    AeroPackageFileHeader pkgHdr{};
    std::memcpy(&pkgHdr, base, sizeof(pkgHdr));

    if (pkgHdr.magic != AERO_PACKAGE_FILE_MAGIC) {
        if (outError) *outError = "Invalid .aeropkg magic in '" + std::string(canonStr) + "'";
        return false;
    }
    if (pkgHdr.abiVersion != AERO_PACKAGE_FILE_VERSION ||
        pkgHdr.headerSize < sizeof(AeroPackageFileHeader)) {
        if (outError) {
            *outError = "Incompatible .aeropkg version in '" + std::string(canonStr) + "'";
        }
        return false;
    }
    const std::uint64_t actualHdrHash = ComputeAeroPackageHeaderChecksum64(base);
    if (actualHdrHash != pkgHdr.headerChecksum64) {
        if (outError) {
            *outError = "Corrupted .aeropkg header checksum in '" + std::string(canonStr) + "'";
        }
        return false;
    }

    auto sliceOk = [&](std::uint64_t off, std::uint64_t sz, bool requireAlign64) noexcept {
        if (sz == 0u) return true;
        if (off > fileSize || sz > fileSize - off) return false;
        if (requireAlign64 && (off & 63u) != 0u) return false;
        return true;
    };
    if (!sliceOk(pkgHdr.assemblyNameOffset, pkgHdr.assemblyNameLen, false) ||
        !sliceOk(pkgHdr.dependencyCsvOffset, pkgHdr.dependencyCsvLen, false) ||
        !sliceOk(pkgHdr.moduleListCsvOffset, pkgHdr.moduleListCsvLen, false) ||
        !sliceOk(pkgHdr.xmlnsMapCsvOffset, pkgHdr.xmlnsMapCsvLen, false) ||
        !sliceOk(pkgHdr.frontendPackOffset, pkgHdr.frontendPackSize, true) ||
        !sliceOk(pkgHdr.bytecodeOffset, pkgHdr.bytecodeSize, true) ||
        !sliceOk(pkgHdr.resourcePackOffset, pkgHdr.resourcePackSize, true)) {
        if (outError) {
            *outError = "Out-of-bounds or unaligned payload slice in .aeropkg '" + std::string(canonStr) + "'";
        }
        return false;
    }

    auto readStr = [&](std::uint32_t off, std::uint32_t len) -> std::string {
        if (len == 0u) return {};
        return std::string(reinterpret_cast<const char*>(base + off), len);
    };
    outLoaded.mappedPackageFile = std::move(mapped);
    outLoaded.ownedAssemblyNameStr = readStr(pkgHdr.assemblyNameOffset, pkgHdr.assemblyNameLen);
    outLoaded.ownedDependencyCsvStr = readStr(pkgHdr.dependencyCsvOffset, pkgHdr.dependencyCsvLen);
    outLoaded.ownedModuleListCsvStr = readStr(pkgHdr.moduleListCsvOffset, pkgHdr.moduleListCsvLen);
    outLoaded.ownedXmlnsMapCsvStr = readStr(pkgHdr.xmlnsMapCsvOffset, pkgHdr.xmlnsMapCsvLen);

    AeroAssemblyDllHeader& synth = outLoaded.ownedHeaderStorage;
    synth = AeroAssemblyDllHeader{};
    synth.magic = AERO_ASSEMBLY_DLL_MAGIC;
    synth.abiVersion = AERO_ASSEMBLY_DLL_ABI_VERSION;
    synth.structSize = static_cast<std::uint32_t>(sizeof(AeroAssemblyDllHeader));
    synth.flags = pkgHdr.flags;
    synth.realscriptSdkCompatVersion = pkgHdr.realscriptSdkCompatVersion;
    synth.assemblyVersionMajor = pkgHdr.assemblyVersionMajor;
    synth.assemblyVersionMinor = pkgHdr.assemblyVersionMinor;
    synth.assemblyVersionPatch = pkgHdr.assemblyVersionPatch;
    synth.hostFfiSignatureHash64 = pkgHdr.hostFfiSignatureHash64;
    synth.assemblyName = outLoaded.ownedAssemblyNameStr.c_str();
    synth.dependencyAssembliesCsv = outLoaded.ownedDependencyCsvStr.c_str();
    synth.moduleListCsv = outLoaded.ownedModuleListCsvStr.c_str();
    synth.xamlXmlnsMapCsv = outLoaded.ownedXmlnsMapCsvStr.c_str();
    synth.frontendPackBytes = pkgHdr.frontendPackSize > 0u ? (base + pkgHdr.frontendPackOffset) : nullptr;
    synth.frontendPackSize = pkgHdr.frontendPackSize;
    synth.frontendPackChecksum = pkgHdr.frontendPackChecksum;
    synth.bytecodeBytes = pkgHdr.bytecodeSize > 0u ? (base + pkgHdr.bytecodeOffset) : nullptr;
    synth.bytecodeSize = pkgHdr.bytecodeSize;
    synth.bytecodeChecksum = pkgHdr.bytecodeChecksum;
    synth.resourcePackBytes = pkgHdr.resourcePackSize > 0u ? (base + pkgHdr.resourcePackOffset) : nullptr;
    synth.resourcePackSize = pkgHdr.resourcePackSize;
    synth.resourcePackChecksum = pkgHdr.resourcePackChecksum;

    return PopulateFromHeader(
        &synth, canonStr, AssemblyDiscoveryChannel::MappedAeroPkg, outLoaded, outError);
}

[[nodiscard]] void AppendPackagePathEnvDirs(std::vector<std::filesystem::path>& ioDirs) {
    std::string rawEnv;
#if defined(_MSC_VER)
    char* buf = nullptr;
    std::size_t len = 0u;
    if (_dupenv_s(&buf, &len, "AERO_PACKAGE_PATH") == 0 && buf != nullptr) {
        if (buf[0] != '\0') rawEnv = buf;
        std::free(buf);
    }
#else
    if (const char* envVal = std::getenv("AERO_PACKAGE_PATH"); envVal != nullptr && envVal[0] != '\0') {
        rawEnv = envVal;
    }
#endif
    if (rawEnv.empty()) return;
#if defined(_WIN32)
    constexpr char kSep = ';';
#else
    constexpr char kSep = ':';
#endif
    std::size_t pos = 0u;
    while (pos < rawEnv.size()) {
        const std::size_t sep = rawEnv.find(kSep, pos);
        const std::string_view tok = str::Trim(
            sep == std::string::npos ? std::string_view(rawEnv).substr(pos)
                                     : std::string_view(rawEnv).substr(pos, sep - pos));
        if (!tok.empty()) {
            ioDirs.emplace_back(tok);
        }
        if (sep == std::string::npos) break;
        pos = sep + 1u;
    }
}

[[nodiscard]] bool VerifyAndLoadDependencies(
    AssemblyRuntimeRegistry& registry,
    const LoadedAeroAssembly& target,
    std::unordered_set<std::string>& loadingStack,
    std::string* outError) {
    if (!target.header || !target.header->dependencyAssembliesCsv ||
        target.header->dependencyAssembliesCsv[0] == '\0') {
        return true;
    }
    std::vector<AeroPackageDependency> deps;
    DecodePackageDependenciesCsv(target.header->dependencyAssembliesCsv, deps);
    for (const auto& dep : deps) {
        if (dep.name.empty() || str::EqualsIgnoreCase(dep.name, "Aero.Stdlib") ||
            str::EqualsIgnoreCase(dep.name, "aerogui_stdlib")) {
            continue;
        }
        std::string lowerDep = dep.name;
        for (char& c : lowerDep) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        if (loadingStack.count(lowerDep) > 0u) {
            if (outError) {
                *outError = "Circular package dependency detected involving '" + dep.name + "'";
            }
            return false;
        }
        auto loadedDep = registry.FindLoadedByName(dep.name);
        if (!loadedDep) {
            loadingStack.insert(lowerDep);
            loadedDep = registry.LoadAssemblyDll(std::filesystem::path(dep.name), outError);
            loadingStack.erase(lowerDep);
            if (!loadedDep) {
                if (outError && outError->empty()) {
                    *outError = "Missing required dependency package '" + dep.name +
                                "' for '" + target.assemblyName + "'";
                }
                return false;
            }
        }
        if (!dep.versionConstraint.empty() && loadedDep->header != nullptr) {
            const AeroSemVer actualVer{
                loadedDep->header->assemblyVersionMajor,
                loadedDep->header->assemblyVersionMinor,
                loadedDep->header->assemblyVersionPatch
            };
            if (!SatisfiesAeroSemVerConstraint(actualVer, dep.versionConstraint)) {
                if (outError) {
                    *outError = "Package '" + target.assemblyName + "' requires dependency '" +
                                dep.name + "' version '" + dep.versionConstraint +
                                "', but loaded version is " + FormatAeroSemVer(actualVer);
                }
                return false;
            }
        }
    }
    return true;
}

thread_local std::unordered_set<std::string> gDependencyLoadStack;

} // namespace

AssemblyRuntimeRegistry& AssemblyRuntimeRegistry::Global() noexcept {
    static AssemblyRuntimeRegistry sInstance;
    return sInstance;
}

std::uint64_t AssemblyRuntimeRegistry::ExpectedHostFfiSignatureHash64() noexcept {
    return AERO_NATIVE_FFI_SIGNATURE_HASH64;
}

void AssemblyRuntimeRegistry::AddAssemblySearchDirectory(std::string_view dir) {
    if (dir.empty()) {
        return;
    }
    const std::string norm = std::filesystem::path(dir).lexically_normal().generic_string();
    std::lock_guard<std::mutex> lock(mutex_);
    if (std::find(searchDirs_.begin(), searchDirs_.end(), norm) == searchDirs_.end()) {
        searchDirs_.push_back(norm);
    }
}

std::filesystem::path AssemblyRuntimeRegistry::ResolveAssemblyPath(std::string_view nameOrPath) const {
    if (nameOrPath.empty()) {
        return {};
    }
    std::error_code ec;
    const std::filesystem::path raw(nameOrPath);
    if (std::filesystem::is_regular_file(raw, ec)) {
        return raw;
    }

    std::vector<std::string> stemAliases;
    const std::string rawStr(nameOrPath);
    stemAliases.push_back(rawStr);
    auto toLowerAscii = [](std::string_view sv) {
        std::string s(sv);
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    const std::string lowerRaw = toLowerAscii(rawStr);
    if (str::StartsWith(lowerRaw, "aero.ui.") && rawStr.size() > 8u) {
        std::string snake = "aerogui_" + lowerRaw.substr(8u);
        std::replace(snake.begin(), snake.end(), '.', '_');
        stemAliases.push_back(std::move(snake));
    } else if (str::StartsWith(lowerRaw, "aero.") && rawStr.size() > 5u) {
        std::string snake = "aerogui_" + lowerRaw.substr(5u);
        std::replace(snake.begin(), snake.end(), '.', '_');
        stemAliases.push_back(std::move(snake));
    }

    std::vector<std::string> candidateNames;
    for (const auto& alias : stemAliases) {
        candidateNames.push_back(alias);
        if (!str::EndsWith(alias, ".aeropkg")) {
            candidateNames.push_back(alias + ".aeropkg");
        }
        if (!str::EndsWith(alias, kSharedLibExt)) {
            candidateNames.push_back(alias + kSharedLibExt);
            if (kSharedLibPrefix[0] != '\0') {
                candidateNames.push_back(std::string(kSharedLibPrefix) + alias + kSharedLibExt);
            }
        }
    }

    std::vector<std::filesystem::path> dirs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& d : searchDirs_) {
            dirs.emplace_back(d);
        }
    }
    AppendPackagePathEnvDirs(dirs);
    const std::filesystem::path exeDir = CurrentExeDirectory();
    if (!exeDir.empty()) {
        dirs.push_back(exeDir);
        dirs.push_back(exeDir / "packages");
    }
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (!ec && !cwd.empty()) {
        dirs.push_back(cwd);
        dirs.push_back(cwd / "packages");
    }
#if defined(AERO_BUILD_PACKAGES_DIR)
    dirs.emplace_back(AERO_BUILD_PACKAGES_DIR);
#endif

    for (const auto& dir : dirs) {
        for (const auto& candName : candidateNames) {
            const std::filesystem::path p = dir / candName;
            if (std::filesystem::is_regular_file(p, ec)) {
                return p;
            }
            const std::filesystem::path nested = dir / rawStr / candName;
            if (std::filesystem::is_regular_file(nested, ec)) {
                return nested;
            }
        }
    }
    return {};
}

std::shared_ptr<const LoadedAeroAssembly> AssemblyRuntimeRegistry::LoadAssemblyDll(
    const std::filesystem::path& pathOrName,
    std::string* outError) {
    const auto t0 = std::chrono::steady_clock::now();
    {
        std::error_code directFileEc;
        if (!std::filesystem::is_regular_file(pathOrName, directFileEc)) {
            if (auto alreadyLoaded = FindLoadedByName(pathOrName.generic_string())) {
                return alreadyLoaded;
            }
        }
    }
    const std::filesystem::path resolved = ResolveAssemblyPath(pathOrName.generic_string());
    if (resolved.empty()) {
        if (outError) {
            *outError = "Unable to locate Assembly or .aeropkg: " + pathOrName.generic_string();
        }
        return nullptr;
    }

    std::error_code canonEc;
    std::filesystem::path canonPath = std::filesystem::weakly_canonical(resolved, canonEc);
    if (canonEc || canonPath.empty()) {
        canonPath = resolved.lexically_normal();
    }
    const std::string canonStr = canonPath.generic_string();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& existing : loadedList_) {
            if (str::EqualsIgnoreCase(existing->resolvedPath, canonStr)) {
                return existing;
            }
        }
    }

    auto loaded = std::make_shared<LoadedAeroAssembly>();
    void* osHandle = nullptr;
    const bool isAeroPkg =
        str::EqualsIgnoreCase(canonPath.extension().string(), ".aeropkg") ||
        HasAeroPackageFileMagicOnDisk(canonPath);

    if (isAeroPkg) {
        if (!PopulateFromMappedAeroPkg(canonPath, canonStr, *loaded, outError)) {
            return nullptr;
        }
    } else {
#ifdef __EMSCRIPTEN__
        if (outError) {
            *outError = "Dynamic native shared library loading is not supported on Emscripten (use .aeropkg or RegisterStaticAssembly)";
        }
        return nullptr;
#elif defined(_WIN32)
        const std::wstring wpath = canonPath.wstring();
        HMODULE mod = LoadLibraryW(wpath.c_str());
        if (!mod) {
            if (outError) {
                *outError = "LoadLibraryW failed for '" + canonStr +
                            "' (Win32 error " + std::to_string(GetLastError()) + ")";
            }
            return nullptr;
        }

        const FARPROC sym = GetProcAddress(mod, "aero_assembly_get_header");
        if (sym != nullptr) {
            const auto getHdr = reinterpret_cast<AeroAssemblyGetHeaderFn>(sym);
            if (!PopulateFromHeader(
                    getHdr(), canonStr, AssemblyDiscoveryChannel::ExportedHeader, *loaded, outError)) {
                FreeLibrary(mod);
                return nullptr;
            }
        } else {
            // Channel B: Pure-data Satellite Resource DLL (PE .aerors section or Win32 RT_RCDATA)
            const std::uint8_t* arpkPtr = nullptr;
            std::size_t arpkSize = 0u;
            AssemblyDiscoveryChannel channel = AssemblyDiscoveryChannel::PeSectionAerors;
            if (!TryFindPeAerorsSection(mod, arpkPtr, arpkSize)) {
                channel = AssemblyDiscoveryChannel::Win32RcData;
                if (!TryFindWin32RcDataArpk(mod, arpkPtr, arpkSize)) {
                    FreeLibrary(mod);
                    if (outError) {
                        *outError = "DLL '" + canonStr +
                                    "' exports neither 'aero_assembly_get_header' nor a valid '.aerors' / RT_RCDATA ARPK resource section";
                    }
                    return nullptr;
                }
            }
            std::string packErr;
            auto packView = AeroResourcePackView::MountFromMemory(arpkPtr, arpkSize, nullptr, &packErr);
            if (!packView) {
                FreeLibrary(mod);
                if (outError) {
                    *outError = "Satellite DLL '" + canonStr + "' invalid ARPK resource section: " + packErr;
                }
                return nullptr;
            }
            loaded->channel = channel;
            loaded->resolvedPath = canonStr;
            loaded->assemblyName = !packView->AssemblyName().empty()
                ? std::string(packView->AssemblyName())
                : canonPath.stem().string();
            loaded->resourcePack = std::move(packView);
        }
        osHandle = static_cast<void*>(mod);
#else
        void* mod = dlopen(canonStr.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!mod) {
            const char* dlErr = dlerror();
            if (outError) {
                *outError = "dlopen failed for '" + canonStr + "': " + (dlErr ? dlErr : "unknown");
            }
            return nullptr;
        }
        void* sym = dlsym(mod, "aero_assembly_get_header");
        if (!sym) {
            dlclose(mod);
            if (outError) {
                *outError = "dlsym('aero_assembly_get_header') not found in '" + canonStr + "'";
            }
            return nullptr;
        }
        const auto getHdr = reinterpret_cast<AeroAssemblyGetHeaderFn>(sym);
        if (!PopulateFromHeader(
                getHdr(), canonStr, AssemblyDiscoveryChannel::ExportedHeader, *loaded, outError)) {
            dlclose(mod);
            return nullptr;
        }
        osHandle = mod;
#endif
    }

    std::string selfLower = loaded->assemblyName;
    for (char& c : selfLower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    const bool insertedSelf = gDependencyLoadStack.insert(selfLower).second;
    const bool depsOk = VerifyAndLoadDependencies(*this, *loaded, gDependencyLoadStack, outError);
    if (insertedSelf) {
        gDependencyLoadStack.erase(selfLower);
    }
    if (!depsOk) {
#if defined(_WIN32)
        if (osHandle) FreeLibrary(static_cast<HMODULE>(osHandle));
#elif !defined(__EMSCRIPTEN__)
        if (osHandle) dlclose(osHandle);
#endif
        return nullptr;
    }

    const auto t1 = std::chrono::steady_clock::now();
    loaded->loadMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (loaded->resourcePack) {
        AeroResourceRegistry::Global().MountPack(
            loaded->resourcePack,
            loaded->assemblyName,
            /*isAppPrimaryPack=*/false,
            loaded.get());
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& existing : loadedList_) {
            if (str::EqualsIgnoreCase(existing->resolvedPath, canonStr)) {
                return existing;
            }
        }
        if (osHandle != nullptr) {
            retainedOsHandles_.push_back(osHandle);
        }
        loadedList_.push_back(loaded);
    }
    return loaded;
}

std::shared_ptr<const LoadedAeroAssembly> AssemblyRuntimeRegistry::RegisterStaticAssembly(
    const AeroAssemblyDllHeader* header,
    std::string* outError) {
    auto loaded = std::make_shared<LoadedAeroAssembly>();
    const char* nameHint = (header && header->assemblyName) ? header->assemblyName : "<static>";
    if (!PopulateFromHeader(
            header, nameHint, AssemblyDiscoveryChannel::StaticRegistration, *loaded, outError)) {
        return nullptr;
    }
    if (loaded->resourcePack) {
        AeroResourceRegistry::Global().MountPack(
            loaded->resourcePack,
            loaded->assemblyName,
            /*isAppPrimaryPack=*/false,
            loaded.get());
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& existing : loadedList_) {
        if (existing->header == header) {
            return existing;
        }
    }
    loadedList_.push_back(loaded);
    return loaded;
}

std::shared_ptr<const LoadedAeroAssembly> AssemblyRuntimeRegistry::FindLoadedByName(
    std::string_view assemblyName) const {
    if (assemblyName.empty()) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = loadedList_.size(); i > 0u; --i) {
        if (str::EqualsIgnoreCase(loadedList_[i - 1u]->assemblyName, assemblyName)) {
            return loadedList_[i - 1u];
        }
    }
    return nullptr;
}

std::vector<std::shared_ptr<const LoadedAeroAssembly>> AssemblyRuntimeRegistry::SnapshotLoadedAssemblies() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loadedList_;
}

void AssemblyRuntimeRegistry::AppendLoadedExtensionModules(
    std::vector<rs_bc::Module>& ioModules) const {
    std::unordered_set<std::string> presentNames;
    for (const auto& m : ioModules) {
        presentNames.insert(m.name);
    }
    std::vector<rs_bc::Module> toPrepend;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& asmEntry : loadedList_) {
            for (const auto& extMod : asmEntry->extensionModules) {
                if (presentNames.insert(extMod.name).second) {
                    toPrepend.push_back(extMod);
                }
            }
        }
    }
    if (!toPrepend.empty()) {
        ioModules.insert(ioModules.begin(),
            std::make_move_iterator(toPrepend.begin()), std::make_move_iterator(toPrepend.end()));
    }
}

bool AssemblyRuntimeRegistry::HasLoadedExtensionModule(std::string_view moduleName) const noexcept {
    if (moduleName.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& asmEntry : loadedList_) {
        for (const auto& extMod : asmEntry->extensionModules) {
            if (extMod.name == moduleName) {
                return true;
            }
        }
    }
    return false;
}

void AssemblyRuntimeRegistry::ClearCacheForTesting() noexcept {
    std::vector<const void*> tags;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& e : loadedList_) {
            tags.push_back(e.get());
        }
        loadedList_.clear();
    }
    for (const void* t : tags) {
        AeroResourceRegistry::Global().UnmountByOwner(t);
    }
}

} // namespace aero
