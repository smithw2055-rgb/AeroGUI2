#include "aero/core/ArbcCodec.hpp"

#include <cstring>
#include <future>

#include <realscript/bytecode/Bytecode.h>
#include <realscript/diagnostics/Diagnostic.h>

namespace aero {
namespace {

void AppendU32Le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
}

void AppendU64Le(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int s = 0; s < 64; s += 8) {
        out.push_back(static_cast<std::uint8_t>((v >> s) & 0xFFULL));
    }
}

[[nodiscard]] std::size_t Align64(std::size_t v) noexcept {
    return (v + 63u) & ~std::size_t{63u};
}

} // namespace

std::vector<std::uint8_t> EncodeArbcBundle(
    const std::vector<rs_bc::Module>& modules) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(4096u);
    bytes.push_back('A');
    bytes.push_back('R');
    bytes.push_back('B');
    bytes.push_back('C');
    AppendU32Le(bytes, static_cast<std::uint32_t>(modules.size()));
    for (const auto& mod : modules) {
        const auto modBytes = rs_bc::encodeModule(mod);
        AppendU32Le(bytes, static_cast<std::uint32_t>(modBytes.size()));
        bytes.insert(bytes.end(), modBytes.begin(), modBytes.end());
    }
    return bytes;
}

std::vector<std::uint8_t> EncodeArbcWithResourcePack(
    const std::vector<rs_bc::Module>& modules,
    const std::uint8_t* arpkData,
    std::size_t arpkSize,
    const std::vector<std::string>& assemblyDependencies) {
    const std::vector<std::uint8_t> arbcBytes = EncodeArbcBundle(modules);
    if ((!arpkData || arpkSize == 0u) && assemblyDependencies.empty()) {
        return arbcBytes;
    }

    // ARB2 header layout (48 bytes):
    //   [0..4)   "ARB2"
    //   [4..8)   version = 1
    //   [8..12)  depCount
    //   [12..16) reserved = 0
    //   [16..24) arbcOffset
    //   [24..32) arbcSize
    //   [32..40) arpkOffset (64-byte aligned!)
    //   [40..48) arpkSize
    // Followed by depCount length-prefixed UTF-8 strings, ARBC payload, and 64B-aligned ARPK payload.
    std::vector<std::uint8_t> depBlob;
    for (const auto& dep : assemblyDependencies) {
        AppendU32Le(depBlob, static_cast<std::uint32_t>(dep.size()));
        depBlob.insert(depBlob.end(), dep.begin(), dep.end());
    }

    const std::size_t arbcOffset = 48u + depBlob.size();
    const std::size_t afterArbc = arbcOffset + arbcBytes.size();
    const std::size_t arpkOffset = (arpkData && arpkSize > 0u) ? Align64(afterArbc) : 0u;
    const std::size_t totalBytes = (arpkData && arpkSize > 0u) ? (arpkOffset + arpkSize) : afterArbc;

    std::vector<std::uint8_t> out;
    out.reserve(totalBytes);
    out.push_back('A');
    out.push_back('R');
    out.push_back('B');
    out.push_back('2');
    AppendU32Le(out, 1u);
    AppendU32Le(out, static_cast<std::uint32_t>(assemblyDependencies.size()));
    AppendU32Le(out, 0u);
    AppendU64Le(out, static_cast<std::uint64_t>(arbcOffset));
    AppendU64Le(out, static_cast<std::uint64_t>(arbcBytes.size()));
    AppendU64Le(out, static_cast<std::uint64_t>(arpkOffset));
    AppendU64Le(out, static_cast<std::uint64_t>((arpkData && arpkSize > 0u) ? arpkSize : 0u));

    out.insert(out.end(), depBlob.begin(), depBlob.end());
    out.insert(out.end(), arbcBytes.begin(), arbcBytes.end());
    if (arpkData && arpkSize > 0u) {
        out.resize(arpkOffset, 0u);
        out.insert(out.end(), arpkData, arpkData + arpkSize);
    }
    return out;
}

bool DecodeArbcContainer(
    const std::uint8_t* data,
    std::size_t size,
    ArbcDecodedContainer& outContainer,
    bool allowSingleModuleFallback,
    std::string* outError) {
    outContainer.modules.clear();
    outContainer.embeddedArpkData = nullptr;
    outContainer.embeddedArpkSize = 0u;
    outContainer.assemblyDependencies.clear();

    if (!data || size == 0u) {
        if (outError) {
            *outError = "DecodeArbcContainer: empty bytecode buffer";
        }
        return false;
    }

    if (size >= 48u && std::memcmp(data, "ARB2", 4u) == 0) {
        std::size_t pos = 4u;
        auto readU32 = [&](std::uint32_t& out) -> bool {
            if (pos + 4u > size) return false;
            out = static_cast<std::uint32_t>(data[pos]) |
                  (static_cast<std::uint32_t>(data[pos + 1u]) << 8u) |
                  (static_cast<std::uint32_t>(data[pos + 2u]) << 16u) |
                  (static_cast<std::uint32_t>(data[pos + 3u]) << 24u);
            pos += 4u;
            return true;
        };
        auto readU64 = [&](std::uint64_t& out) -> bool {
            if (pos + 8u > size) return false;
            out = 0u;
            for (int s = 0; s < 64; s += 8) {
                out |= static_cast<std::uint64_t>(data[pos++]) << s;
            }
            return true;
        };

        std::uint32_t ver = 0u, depCount = 0u, reserved = 0u;
        std::uint64_t arbcOffset = 0u, arbcSize = 0u, arpkOffset = 0u, arpkSize = 0u;
        if (!readU32(ver) || ver != 1u ||
            !readU32(depCount) || depCount > 256u ||
            !readU32(reserved) ||
            !readU64(arbcOffset) || !readU64(arbcSize) ||
            !readU64(arpkOffset) || !readU64(arpkSize)) {
            if (outError) *outError = "DecodeArbcContainer: invalid ARB2 header";
            return false;
        }
        for (std::uint32_t i = 0u; i < depCount; ++i) {
            std::uint32_t len = 0u;
            if (!readU32(len) || pos + len > arbcOffset || pos + len > size) {
                if (outError) *outError = "DecodeArbcContainer: invalid ARB2 dependency table";
                return false;
            }
            outContainer.assemblyDependencies.emplace_back(
                reinterpret_cast<const char*>(data + pos), len);
            pos += len;
        }
        if (arbcOffset + arbcSize > size || arbcSize == 0u) {
            if (outError) *outError = "DecodeArbcContainer: ARB2 bytecode section out of bounds";
            return false;
        }
        if (arpkSize > 0u) {
            if ((arpkOffset & 63u) != 0u || arpkOffset + arpkSize > size) {
                if (outError) *outError = "DecodeArbcContainer: ARB2 ARPK section misaligned or out of bounds";
                return false;
            }
            outContainer.embeddedArpkData = data + static_cast<std::size_t>(arpkOffset);
            outContainer.embeddedArpkSize = static_cast<std::size_t>(arpkSize);
        }
        return DecodeArbcBundle(
            data + static_cast<std::size_t>(arbcOffset),
            static_cast<std::size_t>(arbcSize),
            outContainer.modules,
            false,
            outError);
    }

    return DecodeArbcBundle(data, size, outContainer.modules, allowSingleModuleFallback, outError);
}

bool DecodeArbcBundle(
    const std::uint8_t* data,
    std::size_t size,
    std::vector<rs_bc::Module>& outModules,
    bool allowSingleModuleFallback,
    std::string* outError) {
    outModules.clear();
    if (!data || size == 0u) {
        if (outError) {
            *outError = "DecodeArbcBundle: empty bytecode buffer";
        }
        return false;
    }

    if (size >= 48u && std::memcmp(data, "ARB2", 4u) == 0) {
        ArbcDecodedContainer container;
        if (!DecodeArbcContainer(data, size, container, allowSingleModuleFallback, outError)) {
            return false;
        }
        outModules = std::move(container.modules);
        return true;
    }

    if (size >= 8u && std::memcmp(data, "ARBC", 4u) == 0) {
        std::size_t pos = 4u;
        auto readU32 = [&](std::uint32_t& out) -> bool {
            if (pos + 4u > size) {
                return false;
            }
            out = static_cast<std::uint32_t>(data[pos]) |
                  (static_cast<std::uint32_t>(data[pos + 1u]) << 8u) |
                  (static_cast<std::uint32_t>(data[pos + 2u]) << 16u) |
                  (static_cast<std::uint32_t>(data[pos + 3u]) << 24u);
            pos += 4u;
            return true;
        };

        std::uint32_t modCount = 0u;
        if (!readU32(modCount) || modCount > 1024u || (allowSingleModuleFallback && modCount == 0u)) {
            if (outError) {
                *outError = "DecodeArbcBundle: invalid ARBC module count";
            }
            return false;
        }

        struct ModuleSlice final {
            std::size_t offset = 0u;
            std::size_t length = 0u;
        };
        std::vector<ModuleSlice> slices;
        slices.reserve(modCount);
        for (std::uint32_t i = 0u; i < modCount; ++i) {
            std::uint32_t modSize = 0u;
            if (!readU32(modSize) || pos + modSize > size) {
                if (outError) {
                    *outError = "DecodeArbcBundle: truncated ARBC module payload";
                }
                return false;
            }
            slices.push_back(ModuleSlice{pos, modSize});
            pos += modSize;
        }
        if (pos != size) {
            if (outError) {
                *outError = "DecodeArbcBundle: trailing bytes after ARBC payload";
            }
            return false;
        }

        outModules.resize(modCount);
#if !defined(__EMSCRIPTEN__)
        if (modCount >= 2u && size >= 131072u) {
            std::vector<std::future<bool>> futures;
            futures.reserve(modCount);
            for (std::uint32_t i = 0u; i < modCount; ++i) {
                const ModuleSlice sl = slices[i];
                futures.push_back(std::async(std::launch::async, [&, i, sl]() -> bool {
                    rs_diag::DiagnosticBag diag;
                    return rs_bc::decodeModule(data + sl.offset, sl.length, outModules[i], diag) && !diag.hasErrors();
                }));
            }
            bool allOk = true;
            for (auto& fut : futures) {
                if (!fut.get()) {
                    allOk = false;
                }
            }
            if (!allOk) {
                outModules.clear();
                if (outError) {
                    *outError = "DecodeArbcBundle: failed decoding ARBC module";
                }
                return false;
            }
            return true;
        }
#endif

        for (std::uint32_t i = 0u; i < modCount; ++i) {
            const ModuleSlice sl = slices[i];
            rs_diag::DiagnosticBag diag;
            if (!rs_bc::decodeModule(data + sl.offset, sl.length, outModules[i], diag) || diag.hasErrors()) {
                outModules.clear();
                if (outError) {
                    *outError = "DecodeArbcBundle: failed decoding ARBC module";
                }
                return false;
            }
        }
        return true;
    }

    if (!allowSingleModuleFallback) {
        if (outError) {
            *outError = "DecodeArbcBundle: missing ARBC header";
        }
        return false;
    }

    rs_diag::DiagnosticBag diag;
    rs_bc::Module singleMod;
    if (!rs_bc::decodeModule(data, size, singleMod, diag) || diag.hasErrors()) {
        if (outError) {
            *outError = "DecodeArbcBundle: failed decoding single bytecode module";
        }
        return false;
    }
    outModules.push_back(std::move(singleMod));
    return true;
}

} // namespace aero
