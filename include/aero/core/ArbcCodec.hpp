#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "aero/core/RsAliases.hpp"

namespace realscript::bytecode {
struct Module;
} // namespace realscript::bytecode

namespace aero {

inline constexpr std::uint32_t kArbcV2Magic = 0x32425241u; // "ARB2" little-endian

struct ArbcDecodedContainer {
    std::vector<rs_bc::Module> modules;
    const std::uint8_t* embeddedArpkData = nullptr; // 64B-aligned relative to input buffer
    std::size_t embeddedArpkSize = 0u;
    std::vector<std::string> assemblyDependencies;
};

[[nodiscard]] std::vector<std::uint8_t> EncodeArbcBundle(
    const std::vector<rs_bc::Module>& modules);

// Encodes an ARB2 single-file container carrying linked bytecode modules, an optional
// 64-byte-aligned embedded ARPK v1 resource pack, and required extension assembly names.
[[nodiscard]] std::vector<std::uint8_t> EncodeArbcWithResourcePack(
    const std::vector<rs_bc::Module>& modules,
    const std::uint8_t* arpkData,
    std::size_t arpkSize,
    const std::vector<std::string>& assemblyDependencies = {});

[[nodiscard]] bool DecodeArbcContainer(
    const std::uint8_t* data,
    std::size_t size,
    ArbcDecodedContainer& outContainer,
    bool allowSingleModuleFallback = false,
    std::string* outError = nullptr);

[[nodiscard]] bool DecodeArbcBundle(
    const std::uint8_t* data,
    std::size_t size,
    std::vector<rs_bc::Module>& outModules,
    bool allowSingleModuleFallback = false,
    std::string* outError = nullptr);

} // namespace aero
