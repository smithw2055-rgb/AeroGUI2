#include "aero/render/BakedShaders.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace aero {

namespace {

struct BakedBlobRecord {
    BuiltinShaderId shaderId;
    ShaderTargetFormat format;
    ShaderStage stage;
    const std::uint8_t* data;
    std::size_t size;
};

#include "BakedShadersData.inc"

} // namespace

std::uint32_t ComputeAshaderCrc32(const void* data, std::size_t size) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (!bytes && size > 0u) {
        return 0u;
    }
    for (std::size_t i = 0u; i < size; ++i) {
        crc ^= bytes[i];
        for (int b = 0; b < 8; ++b) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

ShaderTargetFormat DefaultShaderFormatForBackend(BackendKind backend) noexcept {
    switch (backend) {
        case BackendKind::D3D11:
            return ShaderTargetFormat::Dxbc;
        case BackendKind::D3D12:
            return ShaderTargetFormat::Dxil;
        case BackendKind::Vulkan:
            return ShaderTargetFormat::Spirv;
        case BackendKind::Metal:
            return ShaderTargetFormat::Msl;
        case BackendKind::WebGL2:
            return ShaderTargetFormat::GlslEs300;
        case BackendKind::WebGPU:
            return ShaderTargetFormat::Wgsl;
        case BackendKind::OpenGL:
        case BackendKind::Software:
        case BackendKind::CustomEngine:
        default:
            return ShaderTargetFormat::Glsl330;
    }
}

ShaderBlobView GetBuiltinShaderBlob(
    BuiltinShaderId id,
    ShaderTargetFormat format,
    ShaderStage stage) noexcept {
    for (const BakedBlobRecord& rec : kBakedBuiltinBlobs) {
        if (rec.shaderId == id && rec.format == format && rec.stage == stage) {
            return ShaderBlobView{rec.data, rec.size, rec.format, rec.stage};
        }
    }
    return ShaderBlobView{};
}

bool BuildBuiltinCustomShaderPackage(
    BuiltinShaderId id,
    BackendKind backend,
    CustomShaderPackage& outPkg) noexcept {
    outPkg = CustomShaderPackage{};
    const ShaderTargetFormat fmt = DefaultShaderFormatForBackend(backend);
    const ShaderBlobView vs = GetBuiltinShaderBlob(id, fmt, ShaderStage::Vertex);
    const ShaderBlobView ps = GetBuiltinShaderBlob(id, fmt, ShaderStage::Pixel);
    if (!vs.IsValid() || !ps.IsValid()) {
        return false;
    }
    outPkg.backend = backend;
    outPkg.vertexBytecode = vs.data;
    outPkg.vertexBytecodeSize = vs.size;
    outPkg.pixelBytecode = ps.data;
    outPkg.pixelBytecodeSize = ps.size;
    switch (id) {
        case BuiltinShaderId::UberUi:
            outPkg.shaderKey = kBuiltinUberShaderKey;
            outPkg.entryPoint = "PSMain";
            outPkg.userParamBytes = 0u;
            outPkg.customTextureSlots = 0u;
            break;
        case BuiltinShaderId::EffectPostProcess:
            outPkg.shaderKey = kBuiltinEffectShaderKey;
            outPkg.entryPoint = "PSMain";
            outPkg.userParamBytes = 0u;
            outPkg.customTextureSlots = 0u;
            break;
        case BuiltinShaderId::PlasmaBrush:
            outPkg.shaderKey = kBuiltinPlasmaShaderKey;
            outPkg.entryPoint = "CustomBrushMain";
            outPkg.userParamBytes = 64u;
            outPkg.customTextureSlots = 2u;
            break;
    }
    return true;
}

bool ValidateCustomShaderPackage(
    const CustomShaderPackage& pkg,
    std::string* outError) noexcept {
    if (pkg.userParamBytes > kMaxCustomShaderUserParamBytes) {
        if (outError) {
            *outError = "CustomShaderPackage userParamBytes exceeds 128-byte b1 limit.";
        }
        return false;
    }
    if (pkg.customTextureSlots > kMaxCustomShaderTextureSlots) {
        if (outError) {
            *outError = "CustomShaderPackage customTextureSlots exceeds max 2 custom textures (t0/t1).";
        }
        return false;
    }
    if (pkg.nativePipelineOrShader == nullptr) {
        if (pkg.pixelBytecode == nullptr || pkg.pixelBytecodeSize == 0u) {
            const bool validSwStub = (pkg.backend == BackendKind::Software &&
                                      pkg.shaderKey != 0u &&
                                      pkg.pixelBytecode == nullptr &&
                                      pkg.pixelBytecodeSize == 0u);
            if (!validSwStub) {
                if (outError) {
                    *outError = "CustomShaderPackage has null nativePipelineOrShader and empty pixelBytecode.";
                }
                return false;
            }
        } else if (pkg.vertexBytecode == nullptr && pkg.pixelBytecodeSize >= 4u) {
            // If raw .ashader container bytes were passed directly into pixelBytecode, validate container integrity.
            std::uint32_t magic = 0u;
            std::memcpy(&magic, pkg.pixelBytecode, 4u);
            if (magic == kAshaderMagic) {
                CustomShaderPackage parsed{};
                if (!ParseAshaderPackage(pkg.pixelBytecode, pkg.pixelBytecodeSize, pkg.backend, parsed, nullptr, outError)) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool ParseAshaderPackage(
    const void* data,
    std::size_t size,
    BackendKind targetBackend,
    CustomShaderPackage& outPkg,
    std::string* outEntryPointStorage,
    std::string* outError) {
    outPkg = CustomShaderPackage{};
    if (!data || size < sizeof(AshaderFileHeader)) {
        if (outError) {
            *outError = "Truncated .ashader header.";
        }
        return false;
    }
    AshaderFileHeader hdr{};
    std::memcpy(&hdr, data, sizeof(AshaderFileHeader));
    if (hdr.magic != kAshaderMagic) {
        if (outError) {
            *outError = "Invalid .ashader magic bytes (expected 'ASHD').";
        }
        return false;
    }
    if (hdr.version != kAshaderFormatVersion) {
        if (outError) {
            *outError = "Unsupported .ashader version.";
        }
        return false;
    }
    if (hdr.userParamBytes > kMaxCustomShaderUserParamBytes) {
        if (outError) {
            *outError = ".ashader userParamBytes exceeds 128-byte limit.";
        }
        return false;
    }
    if (hdr.customTextureSlots > kMaxCustomShaderTextureSlots) {
        if (outError) {
            *outError = ".ashader customTextureSlots exceeds max 2 slots.";
        }
        return false;
    }
    if (hdr.entryPointBytes > 256u || hdr.blobCount == 0u || hdr.blobCount > 64u) {
        if (outError) {
            *outError = "Invalid .ashader entryPointBytes or blobCount.";
        }
        return false;
    }

    const std::size_t entryPadded = (static_cast<std::size_t>(hdr.entryPointBytes) + 3u) & ~std::size_t{3u};
    const std::size_t tableOffset = sizeof(AshaderFileHeader) + entryPadded;
    const std::size_t tableBytes = static_cast<std::size_t>(hdr.blobCount) * sizeof(AshaderBlobEntry);
    if (tableOffset > size || tableBytes > size - tableOffset) {
        if (outError) {
            *outError = "Truncated .ashader blob table.";
        }
        return false;
    }

    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (outEntryPointStorage != nullptr) {
        outEntryPointStorage->assign(
            reinterpret_cast<const char*>(bytes + sizeof(AshaderFileHeader)),
            hdr.entryPointBytes);
    }

    const ShaderTargetFormat wantedFmt = DefaultShaderFormatForBackend(targetBackend);
    const ShaderTargetFormat fallbackFmt = ShaderTargetFormat::Glsl330;

    const AshaderBlobEntry* vsEntry = nullptr;
    const AshaderBlobEntry* psEntry = nullptr;
    const AshaderBlobEntry* fbVsEntry = nullptr;
    const AshaderBlobEntry* fbPsEntry = nullptr;

    std::vector<AshaderBlobEntry> entries(hdr.blobCount);
    std::memcpy(entries.data(), bytes + tableOffset, tableBytes);

    for (const AshaderBlobEntry& e : entries) {
        if (static_cast<std::size_t>(e.offset) > size ||
            static_cast<std::size_t>(e.size) > size - static_cast<std::size_t>(e.offset) ||
            e.offset < tableOffset + tableBytes ||
            e.size == 0u) {
            if (outError) {
                *outError = "Truncated or out-of-bounds .ashader blob payload.";
            }
            return false;
        }
        const std::uint32_t actualCrc = ComputeAshaderCrc32(bytes + e.offset, e.size);
        if (actualCrc != e.crc32) {
            if (outError) {
                *outError = "Corrupted .ashader blob CRC32 mismatch.";
            }
            return false;
        }
        const auto fmt = static_cast<ShaderTargetFormat>(e.targetFormat);
        const auto st = static_cast<ShaderStage>(e.stage);
        if (fmt == wantedFmt) {
            if (st == ShaderStage::Vertex) vsEntry = &e;
            else if (st == ShaderStage::Pixel) psEntry = &e;
        } else if (fmt == fallbackFmt) {
            if (st == ShaderStage::Vertex) fbVsEntry = &e;
            else if (st == ShaderStage::Pixel) fbPsEntry = &e;
        }
    }

    const AshaderBlobEntry* chosenVs = vsEntry ? vsEntry : fbVsEntry;
    const AshaderBlobEntry* chosenPs = psEntry ? psEntry : fbPsEntry;
    if (!chosenPs) {
        if (outError) {
            *outError = ".ashader package contains no usable pixel shader blob for target backend.";
        }
        return false;
    }

    outPkg.shaderKey = hdr.shaderKey;
    outPkg.backend = targetBackend;
    outPkg.vertexBytecode = chosenVs ? (bytes + chosenVs->offset) : nullptr;
    outPkg.vertexBytecodeSize = chosenVs ? chosenVs->size : 0u;
    outPkg.pixelBytecode = bytes + chosenPs->offset;
    outPkg.pixelBytecodeSize = chosenPs->size;
    outPkg.entryPoint = (outEntryPointStorage && !outEntryPointStorage->empty())
        ? outEntryPointStorage->c_str()
        : "CustomBrushMain";
    outPkg.userParamBytes = hdr.userParamBytes;
    outPkg.customTextureSlots = hdr.customTextureSlots;
    return true;
}

} // namespace aero
