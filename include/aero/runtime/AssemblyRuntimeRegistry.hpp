#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "aero/asset/AeroResourcePack.hpp"
#include "aero/compiler/AeroAssemblyAbi.h"
#include "aero/core/RsAliases.hpp"

namespace realscript::bytecode {
struct Module;
struct LazyBytecodeBundle;
} // namespace realscript::bytecode

namespace aero {

enum class AssemblyDiscoveryChannel : std::uint8_t {
    ExportedHeader     = 0u, // aero_assembly_get_header() C ABI symbol
    PeSectionAerors    = 1u, // Zero-symbol Win32 PE ".aerors" read-only section scan
    Win32RcData        = 2u, // Win32 RT_RCDATA resource ("AERO_ARPK")
    StaticRegistration = 3u, // Linked-in AeroAssemblyDllHeader* (AOT / static / WASM)
    MappedAeroPkg      = 4u, // 64B-aligned platform-neutral .aeropkg mmap container
};

struct LoadedAeroAssembly final {
    std::string assemblyName;
    std::string resolvedPath;
    AssemblyDiscoveryChannel channel = AssemblyDiscoveryChannel::ExportedHeader;
    const AeroAssemblyDllHeader* header = nullptr;
    AeroAssemblyDllHeader ownedHeaderStorage{};
    std::string ownedAssemblyNameStr;
    std::string ownedDependencyCsvStr;
    std::string ownedModuleListCsvStr;
    std::string ownedXmlnsMapCsvStr;
    std::shared_ptr<MappedReadOnlyFile> mappedPackageFile;
    std::shared_ptr<AeroResourcePackView> resourcePack;
    std::shared_ptr<rs_bc::LazyBytecodeBundle> lazyBytecodeBundle;
    std::vector<rs_bc::Module> extensionModules;
    double loadMs = 0.0;
};

// Runtime zero-RTTI (/GR-) loader & registry for AeroGUI Extension Assemblies and Satellite Resource DLLs.
class AssemblyRuntimeRegistry final {
public:
    [[nodiscard]] static AssemblyRuntimeRegistry& Global() noexcept;

    [[nodiscard]] static std::uint64_t ExpectedHostFfiSignatureHash64() noexcept;

    void AddAssemblySearchDirectory(std::string_view dir);
    [[nodiscard]] std::filesystem::path ResolveAssemblyPath(std::string_view nameOrPath) const;

    // Loads an extension or satellite Assembly DLL (caching OS handle for process lifetime so
    // zero-copy .aerors ABML / font / image and RSLB .rodata views remain valid).
    [[nodiscard]] std::shared_ptr<const LoadedAeroAssembly> LoadAssemblyDll(
        const std::filesystem::path& pathOrName,
        std::string* outError = nullptr);

    // Mounts a statically linked AeroAssemblyDllHeader (e.g. AOT / single-exe / Emscripten).
    [[nodiscard]] std::shared_ptr<const LoadedAeroAssembly> RegisterStaticAssembly(
        const AeroAssemblyDllHeader* header,
        std::string* outError = nullptr);

    [[nodiscard]] std::shared_ptr<const LoadedAeroAssembly> FindLoadedByName(
        std::string_view assemblyName) const;

    [[nodiscard]] std::vector<std::shared_ptr<const LoadedAeroAssembly>> SnapshotLoadedAssemblies() const;

    // Appends bytecode modules from all loaded extension assemblies (excluding modules already in ioModules).
    void AppendLoadedExtensionModules(std::vector<rs_bc::Module>& ioModules) const;

    // Returns true if any currently loaded extension assembly/package provides `moduleName`.
    [[nodiscard]] bool HasLoadedExtensionModule(std::string_view moduleName) const noexcept;

    void ClearCacheForTesting() noexcept;

private:
    mutable std::mutex mutex_;
    std::vector<std::string> searchDirs_;
    std::vector<std::shared_ptr<const LoadedAeroAssembly>> loadedList_;
    std::vector<void*> retainedOsHandles_;
};

} // namespace aero
