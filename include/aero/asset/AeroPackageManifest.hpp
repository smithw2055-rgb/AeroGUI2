#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace aero {

struct AeroSemVer final {
    std::uint32_t major = 1u;
    std::uint32_t minor = 0u;
    std::uint32_t patch = 0u;
};

[[nodiscard]] bool ParseAeroSemVer(std::string_view text, AeroSemVer& outVer) noexcept;
[[nodiscard]] std::string FormatAeroSemVer(const AeroSemVer& ver);
[[nodiscard]] bool SatisfiesAeroSemVerConstraint(
    const AeroSemVer& actual,
    std::string_view constraint) noexcept;

struct AeroPackageDependency final {
    std::string name;
    std::string versionConstraint; // e.g. "^3.0.0", ">=1.2.0", "3.0.0", or empty ("*")
};

[[nodiscard]] std::string EncodePackageDependenciesCsv(
    const std::vector<AeroPackageDependency>& deps);
void DecodePackageDependenciesCsv(
    std::string_view csv,
    std::vector<AeroPackageDependency>& outDeps);

struct AeroPackageManifest final {
    std::string name;
    AeroSemVer version{1u, 0u, 0u};
    std::string description;
    std::vector<std::string> sources;
    std::vector<std::string> xamlSources;
    std::string resourceDir;
    std::vector<AeroPackageDependency> dependencies;
    std::filesystem::path packageRootDir;
    std::filesystem::path manifestFilePath;
};

[[nodiscard]] bool ParseAeroPackageManifestJson(
    std::string_view jsonText,
    const std::filesystem::path& packageRootDir,
    AeroPackageManifest& outManifest,
    std::string* outError = nullptr);

[[nodiscard]] bool LoadAeroPackageManifest(
    const std::filesystem::path& dirOrManifestFile,
    AeroPackageManifest& outManifest,
    std::string* outError = nullptr);

void CollectAeroPackageManifestInputs(
    const AeroPackageManifest& manifest,
    std::vector<std::string>& outScriptFiles,
    std::vector<std::string>& outXamlFiles,
    std::string& outResourceDir);

struct AeroPackageBinarySpec final {
    std::string assemblyName;
    AeroSemVer version{1u, 0u, 0u};
    std::uint32_t flags = 0u;
    std::uint32_t realscriptSdkCompatVersion = 0u;
    std::uint64_t hostFfiSignatureHash64 = 0u;
    std::string dependencyAssembliesCsv;
    std::string moduleListCsv;
    std::string xamlXmlnsMapCsv;
    const std::uint8_t* frontendPackBytes = nullptr;
    std::size_t frontendPackSize = 0u;
    std::uint64_t frontendPackChecksum = 0u;
    const std::uint8_t* bytecodeBytes = nullptr;
    std::size_t bytecodeSize = 0u;
    std::uint64_t bytecodeChecksum = 0u;
    const std::uint8_t* resourcePackBytes = nullptr;
    std::size_t resourcePackSize = 0u;
    std::uint64_t resourcePackChecksum = 0u;
};

[[nodiscard]] std::uint64_t ComputeAeroPackageHeaderChecksum64(
    const void* headerBytes192) noexcept;

void BuildAeroPackageBinary(
    const AeroPackageBinarySpec& spec,
    std::vector<std::uint8_t>& outBytes);

} // namespace aero
