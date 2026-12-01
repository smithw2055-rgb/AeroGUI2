#pragma once

#include "aero/motion/MotionDocumentView.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace aero::motion {

enum class MotionDiagSeverity : std::uint8_t {
    Info = 0u,
    Warning = 1u,
    Error = 2u,
};

struct MotionImportDiagnostic {
    MotionDiagSeverity severity = MotionDiagSeverity::Warning;
    std::uint32_t objectIndex = 0u;
    std::uint32_t typeKey = 0u;
    std::string message;
};

struct RiveCompileResult {
    bool ok = false;
    std::uint32_t artboardCount = 0u;
    std::uint32_t clipCount = 0u;
    std::uint32_t stateMachineCount = 0u;
    std::uint32_t unknownTypeKeyCount = 0u;
    std::vector<MotionImportDiagnostic> diagnostics;
};

// Compiles a .riv v7 binary buffer into a 64-byte-aligned zero-copy MotionDocumentOwner.
// Unknown / newer Rive TypeKeys are safely skipped with structured diagnostics rather than failing.
[[nodiscard]] RiveCompileResult CompileRiveBytesToMotion(
    const std::uint8_t* data,
    std::size_t byteSize,
    MotionDocumentOwner& outOwner);

[[nodiscard]] RiveCompileResult CompileRiveBytesToAmob(
    const std::uint8_t* data,
    std::size_t byteSize,
    std::vector<std::uint8_t>& outAmobBytes);

[[nodiscard]] RiveCompileResult CompileRiveFileToMotion(
    const std::filesystem::path& rivPath,
    MotionDocumentOwner& outOwner);

} // namespace aero::motion
