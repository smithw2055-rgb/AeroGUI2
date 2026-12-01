#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aero/compiler/AeroCompilerV3.hpp"

namespace aero {

class XamlSemanticSchema;

struct ExternalXamlDep final {
    std::string resolvedPath;
    std::uint64_t contentHash = 0u;
};

struct XamlEmitOptions final {
    std::string xamlPath = "MainView.xaml";
    std::string defaultModuleName;
    std::string classNameOverride;
    bool forceStandaloneClass = false;
    ExternalXamlResolverFn externalXamlResolver{};
    std::string resourceSearchRoot;
    std::vector<std::string> resourceSearchPaths;
    bool pruneUnreferencedExternalStyles = false;
    std::vector<std::string> usageHintTexts;
    std::shared_ptr<const XamlSemanticSchema> semanticSchema;
};

struct XamlEmitResult final {
    bool succeeded = false;
    std::string generatedFilePath;
    std::string generatedRsCode;
    std::string moduleName;
    std::string rootClassName;
    std::string dataType;
    std::vector<ExternalXamlDep> externalDependencies;
    std::vector<std::string> diagnostics;
};

/// Parses a XAML document (plus any merged external ResourceDictionaries)
/// and emits deterministic, strongly-typed RealScript `.g.rs` code targeting `Aero.UI`.
[[nodiscard]] XamlEmitResult EmitXamlToRealScript(
    std::string_view xamlContent,
    const XamlEmitOptions& options = {});

} // namespace aero
