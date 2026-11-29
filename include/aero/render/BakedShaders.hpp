#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "aero/render/RenderDevice.hpp"

namespace aero {

inline constexpr std::uint32_t kAshaderMagic = 0x44485341u; // "ASHD"
inline constexpr std::uint32_t kAshaderFormatVersion = 1u;

inline constexpr std::uint64_t kBuiltinUberShaderKey = 0x4145524F55424552ULL;   // "AEROUBER"
inline constexpr std::uint64_t kBuiltinEffectShaderKey = 0x4145524F45464654ULL; // "AEROEFFT"
inline constexpr std::uint64_t kBuiltinPlasmaShaderKey = 0x4145524F504C4153ULL; // "AEROPLAS"

inline constexpr std::uint32_t kMaxCustomShaderUserParamBytes = 128u;
inline constexpr std::uint32_t kMaxCustomShaderTextureSlots = 2u;

enum class ShaderStage : std::uint8_t {
    Vertex = 0,
    Pixel = 1,
};

enum class ShaderTargetFormat : std::uint8_t {
    Dxbc = 0,
    Dxil = 1,
    Spirv = 2,
    Msl = 3,
    Glsl330 = 4,
    GlslEs300 = 5,
    Wgsl = 6,
};

enum class BuiltinShaderId : std::uint8_t {
    UberUi = 0,
    EffectPostProcess = 1,
    PlasmaBrush = 2,
};

struct ShaderBlobView {
    const void* data = nullptr;
    std::size_t size = 0u;
    ShaderTargetFormat format = ShaderTargetFormat::Glsl330;
    ShaderStage stage = ShaderStage::Pixel;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return data != nullptr && size > 0u;
    }
};

struct AshaderFileHeader {
    std::uint32_t magic = kAshaderMagic;
    std::uint32_t version = kAshaderFormatVersion;
    std::uint64_t shaderKey = 0u;
    std::uint32_t userParamBytes = 0u;
    std::uint32_t customTextureSlots = 0u;
    std::uint32_t entryPointBytes = 0u;
    std::uint32_t blobCount = 0u;
};

struct AshaderBlobEntry {
    std::uint8_t targetFormat = 0u;
    std::uint8_t stage = 0u;
    std::uint16_t reserved = 0u;
    std::uint32_t offset = 0u;
    std::uint32_t size = 0u;
    std::uint32_t crc32 = 0u;
};

static_assert(sizeof(AshaderFileHeader) == 32u, "AshaderFileHeader must be 32 bytes.");
static_assert(sizeof(AshaderBlobEntry) == 16u, "AshaderBlobEntry must be 16 bytes.");

[[nodiscard]] std::uint32_t ComputeAshaderCrc32(const void* data, std::size_t size) noexcept;

[[nodiscard]] ShaderTargetFormat DefaultShaderFormatForBackend(BackendKind backend) noexcept;

[[nodiscard]] ShaderBlobView GetBuiltinShaderBlob(
    BuiltinShaderId id,
    ShaderTargetFormat format,
    ShaderStage stage) noexcept;

[[nodiscard]] bool BuildBuiltinCustomShaderPackage(
    BuiltinShaderId id,
    BackendKind backend,
    CustomShaderPackage& outPkg) noexcept;

[[nodiscard]] bool ValidateCustomShaderPackage(
    const CustomShaderPackage& pkg,
    std::string* outError = nullptr) noexcept;

[[nodiscard]] bool ParseAshaderPackage(
    const void* data,
    std::size_t size,
    BackendKind targetBackend,
    CustomShaderPackage& outPkg,
    std::string* outEntryPointStorage = nullptr,
    std::string* outError = nullptr);

} // namespace aero
