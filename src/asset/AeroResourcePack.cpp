#include "aero/asset/AeroResourcePack.hpp"

#include "aero/asset/AssetUriResolver.hpp"
#include "aero/core/StringUtils.hpp"
#include "aero/visual/XamlBinaryStream.hpp"
#include "realscript/bytecode/Lz4Codec.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>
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
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace aero {

namespace {

inline constexpr std::uint32_t kMtsdfPackMagic = 0x46444D41u; // "AMDF"
inline constexpr std::uint32_t kMtsdfPackVersion = 1u;

[[nodiscard]] std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

[[nodiscard]] std::string CanonicalizePackRelUri(std::string_view raw) {
    std::string norm = NormalizeAssetUriPath(raw);
    while (!norm.empty() && (norm.front() == '/' || norm.front() == '\\')) {
        norm.erase(0u, 1u);
    }
    return norm;
}

[[nodiscard]] std::size_t AlignUp64(std::size_t v) noexcept {
    return (v + (kAeroResourcePayloadAlignment - 1u)) & ~(kAeroResourcePayloadAlignment - 1u);
}

[[nodiscard]] std::uint32_t ComputeHeaderChecksum32(const AeroResourcePackHeader& hdr) noexcept {
    AeroResourcePackHeader copy = hdr;
    copy.headerChecksum32 = 0u;
    const std::uint64_t h = realscript::bytecode::fastChecksum64(
        reinterpret_cast<const std::uint8_t*>(&copy), sizeof(copy), 0x4152504BULL);
    return static_cast<std::uint32_t>((h >> 32u) ^ (h & 0xFFFFFFFFULL));
}

[[nodiscard]] bool ReadBinaryFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return false;
    }
    const std::streamoff endPos = ifs.tellg();
    if (endPos < 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(endPos));
    if (endPos > 0) {
        ifs.seekg(0, std::ios::beg);
        if (!ifs.read(reinterpret_cast<char*>(out.data()), endPos)) {
            out.clear();
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ContainsXClassAttribute(std::string_view xml) noexcept {
    // Only inspect the root opening tag (first 4 KB) for x:Class="..." or x:Class='...'
    const std::size_t scanLimit = std::min<std::size_t>(xml.size(), 4096u);
    const std::string_view head = xml.substr(0u, scanLimit);
    return head.find("x:Class=") != std::string_view::npos ||
           head.find("x:Class =") != std::string_view::npos;
}

void AppendU16Le(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
}

void AppendU32Le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int s = 0; s < 32; s += 8) {
        out.push_back(static_cast<std::uint8_t>((v >> s) & 0xFFu));
    }
}

void AppendU64Le(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int s = 0; s < 64; s += 8) {
        out.push_back(static_cast<std::uint8_t>((v >> s) & 0xFFULL));
    }
}

void AppendF32Le(std::vector<std::uint8_t>& out, float f) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    AppendU32Le(out, bits);
}

} // namespace

AeroResKind InferResourceKindFromExtension(std::string_view path) noexcept {
    const std::size_t dot = path.rfind('.');
    if (dot == std::string_view::npos) {
        return AeroResKind::RawBytes;
    }
    const std::string_view ext = path.substr(dot);
    if (str::EqualsIgnoreCase(ext, ".xaml") ||
        str::EqualsIgnoreCase(ext, ".axaml") ||
        str::EqualsIgnoreCase(ext, ".abml")) {
        return AeroResKind::Baml;
    }
    if (str::EqualsIgnoreCase(ext, ".ttf") || str::EqualsIgnoreCase(ext, ".otf")) {
        return AeroResKind::Font;
    }
    if (str::EqualsIgnoreCase(ext, ".png") ||
        str::EqualsIgnoreCase(ext, ".jpg") ||
        str::EqualsIgnoreCase(ext, ".jpeg") ||
        str::EqualsIgnoreCase(ext, ".webp") ||
        str::EqualsIgnoreCase(ext, ".bmp")) {
        return AeroResKind::Image;
    }
    if (str::EqualsIgnoreCase(ext, ".riv")) {
        return AeroResKind::Rive;
    }
    if (str::EqualsIgnoreCase(ext, ".amob")) {
        return AeroResKind::Motion;
    }
    if (str::EqualsIgnoreCase(ext, ".wav") ||
        str::EqualsIgnoreCase(ext, ".mp3") ||
        str::EqualsIgnoreCase(ext, ".ogg") ||
        str::EqualsIgnoreCase(ext, ".flac")) {
        return AeroResKind::Audio;
    }
    return AeroResKind::RawBytes;
}

std::string MakeSampleProgramArbcUri(std::string_view sampleId) {
    std::string clean(str::Trim(sampleId));
    std::replace(clean.begin(), clean.end(), '\\', '/');
    while (!clean.empty() && clean.front() == '/') clean.erase(0u, 1u);
    while (!clean.empty() && clean.back() == '/') clean.pop_back();
    return "__aero_samples/" + clean + "/program.arbc";
}

void EncodeSampleCatalogTsv(
    const std::vector<AeroSampleCatalogEntry>& entries,
    std::string& outTsv) {
    outTsv.clear();
    auto sanitizeField = [](std::string_view sv) {
        std::string s(sv);
        for (char& c : s) {
            if (c == '\t' || c == '\r' || c == '\n') {
                c = ' ';
            }
        }
        return s;
    };
    for (const auto& e : entries) {
        outTsv.append(sanitizeField(e.sampleId));
        outTsv.push_back('\t');
        outTsv.append(sanitizeField(e.shortName));
        outTsv.push_back('\t');
        outTsv.append(sanitizeField(e.rootClassName));
        outTsv.push_back('\t');
        outTsv.append(std::to_string(e.defaultWidth));
        outTsv.push_back('\t');
        outTsv.append(std::to_string(e.defaultHeight));
        outTsv.push_back('\t');
        outTsv.append(sanitizeField(e.windowTitle));
        outTsv.push_back('\t');
        outTsv.append(sanitizeField(e.moduleListCsv));
        outTsv.push_back('\n');
    }
}

bool DecodeSampleCatalogTsv(
    std::string_view tsvText,
    std::vector<AeroSampleCatalogEntry>& outEntries) {
    outEntries.clear();
    std::size_t linePos = 0u;
    while (linePos < tsvText.size()) {
        const std::size_t nl = tsvText.find('\n', linePos);
        std::string_view line = (nl == std::string_view::npos)
            ? tsvText.substr(linePos)
            : tsvText.substr(linePos, nl - linePos);
        linePos = (nl == std::string_view::npos) ? tsvText.size() : (nl + 1u);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1u);
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        std::vector<std::string_view> cols;
        cols.reserve(7u);
        std::size_t cpos = 0u;
        for (;;) {
            const std::size_t tab = line.find('\t', cpos);
            if (tab == std::string_view::npos) {
                cols.push_back(line.substr(cpos));
                break;
            }
            cols.push_back(line.substr(cpos, tab - cpos));
            cpos = tab + 1u;
        }
        if (cols.size() < 5u || cols[0].empty()) {
            continue;
        }
        AeroSampleCatalogEntry item{};
        item.sampleId = std::string(cols[0]);
        item.shortName = std::string(cols[1].empty() ? cols[0] : cols[1]);
        item.rootClassName = std::string(cols[2]);
        item.defaultWidth = static_cast<std::uint32_t>(
            std::strtoul(std::string(cols[3]).c_str(), nullptr, 10));
        item.defaultHeight = static_cast<std::uint32_t>(
            std::strtoul(std::string(cols[4]).c_str(), nullptr, 10));
        if (item.defaultWidth == 0u) item.defaultWidth = 1000u;
        if (item.defaultHeight == 0u) item.defaultHeight = 640u;
        if (cols.size() >= 6u) item.windowTitle = std::string(cols[5]);
        if (cols.size() >= 7u) item.moduleListCsv = std::string(cols[6]);
        outEntries.push_back(std::move(item));
    }
    return !outEntries.empty();
}

void EncodeMtsdfPackPayload(
    const std::vector<AxbMtsdfPathEntry>& entries,
    std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    outBytes.reserve(16u + entries.size() * 64u);
    AppendU32Le(outBytes, kMtsdfPackMagic);
    AppendU32Le(outBytes, kMtsdfPackVersion);
    AppendU32Le(outBytes, static_cast<std::uint32_t>(entries.size()));
    AppendU32Le(outBytes, 0u);

    for (const auto& e : entries) {
        AppendU64Le(outBytes, e.pathHash);
        AppendF32Le(outBytes, e.boundsX);
        AppendF32Le(outBytes, e.boundsY);
        AppendF32Le(outBytes, e.boundsW);
        AppendF32Le(outBytes, e.boundsH);
        AppendF32Le(outBytes, e.u0);
        AppendF32Le(outBytes, e.v0);
        AppendF32Le(outBytes, e.u1);
        AppendF32Le(outBytes, e.v1);
        AppendF32Le(outBytes, e.pxRange);
        AppendU16Le(outBytes, e.atlasWidth);
        AppendU16Le(outBytes, e.atlasHeight);
        AppendU16Le(outBytes, e.cellWidth);
        AppendU16Le(outBytes, e.cellHeight);
        const auto pixBytes = static_cast<std::uint32_t>(e.mtsdfRgbaPixels.size());
        AppendU32Le(outBytes, pixBytes);
        if (pixBytes > 0u) {
            outBytes.insert(outBytes.end(), e.mtsdfRgbaPixels.begin(), e.mtsdfRgbaPixels.end());
        }
    }
}

bool DecodeMtsdfPackPayload(
    const std::uint8_t* data,
    std::size_t size,
    std::vector<AxbMtsdfPathEntry>& outEntries) {
    outEntries.clear();
    if (!data || size < 16u) {
        return false;
    }
    std::size_t pos = 0u;
    auto readU16 = [&](std::uint16_t& v) -> bool {
        if (pos + 2u > size) return false;
        v = static_cast<std::uint16_t>(data[pos]) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[pos + 1u]) << 8u);
        pos += 2u;
        return true;
    };
    auto readU32 = [&](std::uint32_t& v) -> bool {
        if (pos + 4u > size) return false;
        v = static_cast<std::uint32_t>(data[pos]) |
            (static_cast<std::uint32_t>(data[pos + 1u]) << 8u) |
            (static_cast<std::uint32_t>(data[pos + 2u]) << 16u) |
            (static_cast<std::uint32_t>(data[pos + 3u]) << 24u);
        pos += 4u;
        return true;
    };
    auto readU64 = [&](std::uint64_t& v) -> bool {
        if (pos + 8u > size) return false;
        v = 0u;
        for (int s = 0; s < 64; s += 8) {
            v |= static_cast<std::uint64_t>(data[pos++]) << s;
        }
        return true;
    };
    auto readF32 = [&](float& f) -> bool {
        std::uint32_t bits = 0u;
        if (!readU32(bits)) return false;
        std::memcpy(&f, &bits, sizeof(f));
        return true;
    };

    std::uint32_t magic = 0u, ver = 0u, count = 0u, reserved = 0u;
    if (!readU32(magic) || !readU32(ver) || !readU32(count) || !readU32(reserved) ||
        magic != kMtsdfPackMagic || ver != kMtsdfPackVersion || count > 65536u) {
        return false;
    }
    outEntries.reserve(count);
    for (std::uint32_t i = 0u; i < count; ++i) {
        AxbMtsdfPathEntry e{};
        std::uint32_t pixBytes = 0u;
        if (!readU64(e.pathHash) ||
            !readF32(e.boundsX) || !readF32(e.boundsY) ||
            !readF32(e.boundsW) || !readF32(e.boundsH) ||
            !readF32(e.u0) || !readF32(e.v0) ||
            !readF32(e.u1) || !readF32(e.v1) ||
            !readF32(e.pxRange) ||
            !readU16(e.atlasWidth) || !readU16(e.atlasHeight) ||
            !readU16(e.cellWidth) || !readU16(e.cellHeight) ||
            !readU32(pixBytes) || pos + pixBytes > size) {
            outEntries.clear();
            return false;
        }
        if (pixBytes > 0u) {
            e.mtsdfRgbaPixels.assign(data + pos, data + pos + pixBytes);
            pos += pixBytes;
            e.ComputeRowBounds();
        }
        outEntries.push_back(std::move(e));
    }
    return true;
}

// ============================================================================
// MappedReadOnlyFile
// ============================================================================

MappedReadOnlyFile::~MappedReadOnlyFile() {
#if defined(_WIN32)
    if (isOsMapped_ && data_ != nullptr) {
        UnmapViewOfFile(data_);
    }
    if (mappingHandle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(mappingHandle_));
    }
    if (fileHandle_ != nullptr && fileHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(fileHandle_));
    }
#elif !defined(__EMSCRIPTEN__)
    if (isOsMapped_ && data_ != nullptr && size_ > 0u) {
        ::munmap(const_cast<std::uint8_t*>(data_), size_);
    }
    if (fd_ >= 0) {
        ::close(fd_);
    }
#endif
}

std::shared_ptr<MappedReadOnlyFile> MappedReadOnlyFile::Open(
    const std::filesystem::path& path,
    std::string* outError) {
    auto mapped = std::make_shared<MappedReadOnlyFile>();
#if defined(_WIN32)
    const std::wstring wpath = path.wstring();
    HANDLE hFile = CreateFileW(
        wpath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        if (outError) {
            *outError = "MappedReadOnlyFile: cannot open '" + path.generic_string() + "'";
        }
        return nullptr;
    }
    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(hFile);
        if (outError) {
            *outError = "MappedReadOnlyFile: empty or unreadable '" + path.generic_string() + "'";
        }
        return nullptr;
    }
    HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0u, 0u, nullptr);
    if (!hMap) {
        CloseHandle(hFile);
        if (outError) {
            *outError = "MappedReadOnlyFile: CreateFileMappingW failed for '" + path.generic_string() + "'";
        }
        return nullptr;
    }
    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0u, 0u, 0u);
    if (!view) {
        CloseHandle(hMap);
        CloseHandle(hFile);
        if (outError) {
            *outError = "MappedReadOnlyFile: MapViewOfFile failed for '" + path.generic_string() + "'";
        }
        return nullptr;
    }
    mapped->fileHandle_ = hFile;
    mapped->mappingHandle_ = hMap;
    mapped->data_ = static_cast<const std::uint8_t*>(view);
    mapped->size_ = static_cast<std::size_t>(fileSize.QuadPart);
    mapped->isOsMapped_ = true;
    return mapped;
#elif !defined(__EMSCRIPTEN__)
    const std::string spath = path.generic_string();
    const int fd = ::open(spath.c_str(), O_RDONLY);
    if (fd < 0) {
        if (outError) {
            *outError = "MappedReadOnlyFile: cannot open '" + spath + "'";
        }
        return nullptr;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size <= 0) {
        ::close(fd);
        if (outError) {
            *outError = "MappedReadOnlyFile: empty or invalid '" + spath + "'";
        }
        return nullptr;
    }
    void* view = ::mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (view == MAP_FAILED) {
        ::close(fd);
        if (outError) {
            *outError = "MappedReadOnlyFile: mmap failed for '" + spath + "'";
        }
        return nullptr;
    }
    mapped->fd_ = fd;
    mapped->data_ = static_cast<const std::uint8_t*>(view);
    mapped->size_ = static_cast<std::size_t>(st.st_size);
    mapped->isOsMapped_ = true;
    return mapped;
#else
    if (!ReadBinaryFileBytes(path, mapped->fallbackBytes_) || mapped->fallbackBytes_.empty()) {
        if (outError) {
            *outError = "MappedReadOnlyFile: failed reading '" + path.generic_string() + "'";
        }
        return nullptr;
    }
    mapped->data_ = mapped->fallbackBytes_.data();
    mapped->size_ = mapped->fallbackBytes_.size();
    mapped->isOsMapped_ = false;
    return mapped;
#endif
}

// ============================================================================
// AeroResourcePackBuilder
// ============================================================================

void AeroResourcePackBuilder::SetAssemblyName(std::string_view assemblyName) {
    assemblyName_ = std::string(str::Trim(assemblyName));
}

bool AeroResourcePackBuilder::RegisterSingleUri(
    std::string_view rawUri,
    AeroResKind kind,
    std::size_t blobIndex) {
    const std::string norm = CanonicalizePackRelUri(rawUri);
    if (norm.empty()) {
        return false;
    }
    const std::uint64_t h = HashCanonicalUri64(norm);
    for (auto& existing : logicalEntries_) {
        if (existing.uriHash64 == h && str::EqualsIgnoreCase(existing.normalizedUri, norm)) {
            existing.kind = kind;
            existing.blobIndex = blobIndex;
            return true;
        }
    }
    LogicalEntry entry{};
    entry.normalizedUri = norm;
    entry.uriHash64 = h;
    entry.kind = kind;
    entry.blobIndex = blobIndex;
    logicalEntries_.push_back(std::move(entry));
    return true;
}

bool AeroResourcePackBuilder::AddPayload(
    std::string_view primaryUri,
    const std::vector<std::string>& aliasUris,
    AeroResKind kind,
    const void* data,
    std::size_t size,
    bool allowLz4) {
    if (!data || size == 0u) {
        return false;
    }
    const auto* rawBytes = static_cast<const std::uint8_t*>(data);
    const std::uint64_t rawHash = realscript::bytecode::fastChecksum64(rawBytes, size, static_cast<std::uint64_t>(kind));

    std::size_t blobIdx = blobs_.size();
    for (std::size_t i = 0u; i < blobs_.size(); ++i) {
        if (blobs_[i].kind == kind &&
            blobs_[i].uncompressedSize == size &&
            blobs_[i].rawHash64 == rawHash) {
            blobIdx = i;
            break;
        }
    }

    if (blobIdx == blobs_.size()) {
        UniqueBlob blob{};
        blob.kind = kind;
        blob.rawHash64 = rawHash;
        blob.uncompressedSize = size;
        // Never compress Baml or Fonts so they execute / map directly zero-copy in .aerors / mmap!
        if (allowLz4 && kind != AeroResKind::Baml && kind != AeroResKind::Font && size >= 1024u) {
            std::vector<std::uint8_t> compressed;
            if (realscript::bytecode::lz4CompressBlock(rawBytes, size, compressed) &&
                compressed.size() + 64u < size) {
                blob.compression = AeroResCompression::Lz4;
                blob.storedBytes = std::move(compressed);
            }
        }
        if (blob.storedBytes.empty()) {
            blob.compression = AeroResCompression::None;
            blob.storedBytes.assign(rawBytes, rawBytes + size);
        }
        blobs_.push_back(std::move(blob));
    }

    bool anyRegistered = RegisterSingleUri(primaryUri, kind, blobIdx);
    for (const auto& alias : aliasUris) {
        anyRegistered |= RegisterSingleUri(alias, kind, blobIdx);
    }
    return anyRegistered;
}

bool AeroResourcePackBuilder::AddXamlAsBaml(
    std::string_view primaryUri,
    const std::vector<std::string>& aliasUris,
    std::string_view xmlText) {
    AeroBamlModule baml;
    if (!CompileXmlToBaml(xmlText, baml)) {
        return false;
    }
    std::vector<std::uint8_t> abmlBytes;
    SerializeBaml(baml, abmlBytes, BamlHeaderFlag_TrustedContainer);
    return AddPayload(primaryUri, aliasUris, AeroResKind::Baml, abmlBytes.data(), abmlBytes.size(), false);
}

bool AeroResourcePackBuilder::AddMtsdfEntries(
    std::string_view primaryUri,
    const std::vector<AxbMtsdfPathEntry>& entries) {
    if (entries.empty()) {
        return false;
    }
    std::vector<std::uint8_t> payload;
    EncodeMtsdfPackPayload(entries, payload);
    return AddPayload(primaryUri, {}, AeroResKind::MtsdfPack, payload.data(), payload.size(), false);
}

std::size_t AeroResourcePackBuilder::PopulateFromDirectory(
    const std::filesystem::path& rootDir,
    bool includeStaticAssets,
    std::size_t maxStaticAssetBytes,
    const std::string& excludePrimaryXamlPath) {
    return PopulateScopedDirectory(
        rootDir, {}, includeStaticAssets, maxStaticAssetBytes, excludePrimaryXamlPath);
}

std::size_t AeroResourcePackBuilder::PopulateScopedDirectory(
    const std::filesystem::path& rootDir,
    std::string_view scopePrefix,
    bool includeStaticAssets,
    std::size_t maxStaticAssetBytes,
    const std::string& excludePrimaryXamlPath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (rootDir.empty() || !fs::is_directory(rootDir, ec)) {
        return 0u;
    }

    std::string cleanScope(str::Trim(scopePrefix));
    std::replace(cleanScope.begin(), cleanScope.end(), '\\', '/');
    while (!cleanScope.empty() && cleanScope.front() == '/') cleanScope.erase(0u, 1u);
    while (!cleanScope.empty() && cleanScope.back() == '/') cleanScope.pop_back();
    const std::string pfx = cleanScope.empty() ? std::string{} : (cleanScope + "/");

    const fs::path normRoot = rootDir.lexically_normal();
    const std::string normExclude = excludePrimaryXamlPath.empty()
        ? std::string{}
        : fs::path(excludePrimaryXamlPath).lexically_normal().generic_string();

    const std::size_t beforeCount = logicalEntries_.size();
    bool hasDataSamples = false;
    bool referencesNoesisThemes = false;

    auto makeAliasesForRelPath = [&pfx](const std::string& relGeneric, const std::string& fname) {
        std::vector<std::string> aliases;
        const std::string lowerRel = ToLowerAscii(relGeneric);
        auto addSubdirStrippedAliases = [&](const std::string& baseRel) {
            const std::string lb = ToLowerAscii(baseRel);
            if (str::StartsWith(lb, "samples/")) {
                const std::string afterSamples = baseRel.substr(8u);
                aliases.push_back(pfx + afterSamples);
                const std::string las = ToLowerAscii(afterSamples);
                if (str::StartsWith(las, "images/") || str::StartsWith(las, "fonts/")) {
                    const std::size_t sl = afterSamples.find('/');
                    if (sl != std::string::npos && sl + 1u < afterSamples.size()) {
                        aliases.push_back(pfx + afterSamples.substr(sl + 1u));
                    }
                }
            }
            if (str::StartsWith(lb, "images/items/")) {
                aliases.push_back(pfx + baseRel.substr(7u));
                aliases.push_back(pfx + baseRel.substr(13u));
            } else if (str::StartsWith(lb, "images/") ||
                       str::StartsWith(lb, "sounds/") ||
                       str::StartsWith(lb, "fonts/")) {
                const std::size_t sl = baseRel.find('/');
                if (sl != std::string::npos && sl + 1u < baseRel.size()) {
                    aliases.push_back(pfx + baseRel.substr(sl + 1u));
                }
            }
        };

        if (str::StartsWith(lowerRel, "data/")) {
            const std::string strippedData = relGeneric.substr(5u);
            aliases.push_back(pfx + strippedData);
            addSubdirStrippedAliases(strippedData);
        } else {
            aliases.push_back(pfx + "Data/" + relGeneric);
            addSubdirStrippedAliases(relGeneric);
        }
        if (fname != relGeneric) {
            aliases.push_back(pfx + fname);
        }
        return aliases;
    };

    std::vector<fs::path> discoveredFiles;
    for (const auto& entry : fs::recursive_directory_iterator(normRoot, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        discoveredFiles.push_back(entry.path().lexically_normal());
    }
    std::sort(discoveredFiles.begin(), discoveredFiles.end());

    for (const fs::path& p : discoveredFiles) {
        const std::string absGeneric = p.generic_string();
        if (!normExclude.empty() && str::EqualsIgnoreCase(absGeneric, normExclude)) {
            continue;
        }
        const std::string ext = p.extension().string();
        const std::string fname = p.filename().string();
        const std::string relGeneric = p.lexically_relative(normRoot).generic_string();
        const std::string lowerRel = ToLowerAscii(relGeneric);
        const std::string lowerName = ToLowerAscii(fname);
        const std::string primaryUri = pfx + relGeneric;

        if (str::StartsWith(lowerRel, "data/samples/") || str::StartsWith(lowerRel, "samples/")) {
            hasDataSamples = true;
        }

        if (str::EqualsIgnoreCase(ext, ".rs") || str::EqualsIgnoreCase(ext, ".cs")) {
            std::vector<std::uint8_t> rsBytes;
            if (ReadBinaryFileBytes(p, rsBytes) && !rsBytes.empty()) {
                const std::string_view sv(reinterpret_cast<const char*>(rsBytes.data()), rsBytes.size());
                if (sv.find("NoesisTheme.") != std::string_view::npos) {
                    referencesNoesisThemes = true;
                }
            }
            continue;
        }

        if (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml")) {
            std::vector<std::uint8_t> rawBytes;
            if (!ReadBinaryFileBytes(p, rawBytes) || rawBytes.empty()) {
                continue;
            }
            const std::string_view xmlSv(reinterpret_cast<const char*>(rawBytes.data()), rawBytes.size());
            if (xmlSv.find("NoesisTheme.") != std::string_view::npos) {
                referencesNoesisThemes = true;
            }
            if (ContainsXClassAttribute(xmlSv)) {
                continue;
            }
            std::vector<std::string> aliases = makeAliasesForRelPath(relGeneric, fname);
            if (str::StartsWith(lowerName, "noesistheme.")) {
                aliases.push_back("Theme/" + fname);
                aliases.push_back("Data/Theme/" + fname);
                aliases.push_back(fname);
                if (!pfx.empty()) {
                    aliases.push_back(pfx + "Theme/" + fname);
                    aliases.push_back(pfx + "Data/Theme/" + fname);
                }
            }
            (void)AddXamlAsBaml(primaryUri, aliases, xmlSv);
            continue;
        }

        if (str::EqualsIgnoreCase(ext, ".abml")) {
            std::vector<std::uint8_t> abmlBytes;
            if (ReadBinaryFileBytes(p, abmlBytes) && HasAeroBamlMagic(abmlBytes.data(), abmlBytes.size())) {
                const std::vector<std::string> aliases = makeAliasesForRelPath(relGeneric, fname);
                (void)AddPayload(primaryUri, aliases, AeroResKind::Baml, abmlBytes.data(), abmlBytes.size(), false);
            }
            continue;
        }

        if (!includeStaticAssets) {
            continue;
        }

        const AeroResKind assetKind = InferResourceKindFromExtension(fname);
        const bool isMediaRaw = str::EqualsIgnoreCase(ext, ".mp4") || str::EqualsIgnoreCase(ext, ".webm");
        if (assetKind == AeroResKind::Font ||
            assetKind == AeroResKind::Image ||
            assetKind == AeroResKind::Rive ||
            assetKind == AeroResKind::Motion ||
            assetKind == AeroResKind::Audio ||
            isMediaRaw) {
            std::error_code szEc;
            const auto fsz = fs::file_size(p, szEc);
            if (szEc || fsz == 0u || fsz > maxStaticAssetBytes) {
                continue;
            }
            std::vector<std::uint8_t> assetBytes;
            if (ReadBinaryFileBytes(p, assetBytes) && !assetBytes.empty()) {
                const std::vector<std::string> aliases = makeAliasesForRelPath(relGeneric, fname);
                (void)AddPayload(primaryUri, aliases, assetKind, assetBytes.data(), assetBytes.size(), false);
            }
        }
    }

    // Automatically bundle shared Theme/NoesisTheme.* dictionaries & fonts when referenced (e.g. Gallery / Theme)
    if (hasDataSamples || referencesNoesisThemes) {
        fs::path probe = normRoot.is_absolute() ? normRoot : fs::absolute(normRoot, ec);
        if (ec || probe.empty()) {
            probe = normRoot;
        }
        auto scanSharedThemeDir = [&](const fs::path& themeDir) {
            std::error_code dirEc;
            if (!fs::is_directory(themeDir, dirEc)) {
                return;
            }
            std::vector<fs::path> themeFiles;
            for (const auto& te : fs::recursive_directory_iterator(themeDir, dirEc)) {
                if (!dirEc && te.is_regular_file(dirEc)) {
                    themeFiles.push_back(te.path().lexically_normal());
                }
            }
            std::sort(themeFiles.begin(), themeFiles.end());
            for (const fs::path& tp : themeFiles) {
                const std::string ext = tp.extension().string();
                const std::string fname = tp.filename().string();
                const std::string relInTheme = tp.lexically_relative(themeDir).generic_string();
                std::vector<std::string> aliases{
                    "Theme/" + relInTheme,
                    "Data/Theme/" + relInTheme,
                    relInTheme,
                    fname,
                };
                if (str::EqualsIgnoreCase(ext, ".xaml")) {
                    std::vector<std::uint8_t> rawBytes;
                    if (ReadBinaryFileBytes(tp, rawBytes) && !rawBytes.empty()) {
                        const std::string_view xmlSv(reinterpret_cast<const char*>(rawBytes.data()), rawBytes.size());
                        if (!ContainsXClassAttribute(xmlSv)) {
                            (void)AddXamlAsBaml("Theme/" + relInTheme, aliases, xmlSv);
                        }
                    }
                } else if (includeStaticAssets) {
                    const AeroResKind kind = InferResourceKindFromExtension(fname);
                    if (kind == AeroResKind::Font || kind == AeroResKind::Image) {
                        std::vector<std::uint8_t> assetBytes;
                        if (ReadBinaryFileBytes(tp, assetBytes) &&
                            !assetBytes.empty() && assetBytes.size() <= maxStaticAssetBytes) {
                            (void)AddPayload("Theme/" + relInTheme, aliases, kind, assetBytes.data(), assetBytes.size(), false);
                        }
                    }
                }
            }
        };

        for (int up = 0; up < 5 && !probe.empty(); ++up) {
            scanSharedThemeDir(probe / "Theme" / "Data" / "Theme");
            scanSharedThemeDir(probe / "Samples" / "Theme" / "Data" / "Theme");
            const fs::path parent = probe.parent_path();
            if (parent == probe) {
                break;
            }
            probe = parent;
        }
    }

    return logicalEntries_.size() - beforeCount;
}

void AeroResourcePackBuilder::Build(std::vector<std::uint8_t>& outBytes) const {
    outBytes.clear();

    const auto entryCount = static_cast<std::uint32_t>(logicalEntries_.size());
    std::uint32_t bucketCount = 0u;
    if (entryCount > 0u) {
        bucketCount = 8u;
        while (bucketCount < entryCount * 2u) {
            bucketCount <<= 1u;
        }
    }

    std::vector<char> stringPool;
    stringPool.reserve(assemblyName_.size() + logicalEntries_.size() * 32u + 8u);
    const std::uint32_t asmOffset = static_cast<std::uint32_t>(stringPool.size());
    const std::uint32_t asmLen = static_cast<std::uint32_t>(assemblyName_.size());
    if (!assemblyName_.empty()) {
        stringPool.insert(stringPool.end(), assemblyName_.begin(), assemblyName_.end());
    }

    std::uint32_t packFlags = AeroResPackFlag_None;
    std::vector<AeroResourceEntry> wireEntries(entryCount);
    std::vector<std::uint32_t> buckets(bucketCount, 0u);

    std::vector<std::uint64_t> blobOffsets(blobs_.size(), 0u);
    const std::size_t hashTableOffset = sizeof(AeroResourcePackHeader);
    const std::size_t entriesOffset = hashTableOffset + static_cast<std::size_t>(bucketCount) * sizeof(std::uint32_t);
    const std::size_t stringPoolOffset = entriesOffset + static_cast<std::size_t>(entryCount) * sizeof(AeroResourceEntry);

    for (std::uint32_t i = 0u; i < entryCount; ++i) {
        const LogicalEntry& le = logicalEntries_[i];
        const UniqueBlob& blob = blobs_[le.blobIndex];
        AeroResourceEntry& we = wireEntries[i];
        we.uriHash64 = le.uriHash64;
        we.payloadSize = blob.storedBytes.size();
        we.uncompressedSize = blob.uncompressedSize;
        we.uriStrOffset = static_cast<std::uint32_t>(stringPool.size());
        we.uriStrLen = static_cast<std::uint16_t>(std::min<std::size_t>(65535u, le.normalizedUri.size()));
        we.kind = static_cast<std::uint8_t>(le.kind);
        we.compression = static_cast<std::uint8_t>(blob.compression);

        stringPool.insert(
            stringPool.end(),
            le.normalizedUri.data(),
            le.normalizedUri.data() + we.uriStrLen);

        if (le.kind == AeroResKind::Baml) packFlags |= AeroResPackFlag_HasBaml;
        else if (le.kind == AeroResKind::Font) packFlags |= AeroResPackFlag_HasFonts;
        else if (le.kind == AeroResKind::MtsdfPack) packFlags |= AeroResPackFlag_HasMtsdf;

        if (str::EqualsIgnoreCase(le.normalizedUri, "Themes/Generic.xaml") ||
            str::EqualsIgnoreCase(le.normalizedUri, "Themes/Generic.abml")) {
            packFlags |= AeroResPackFlag_HasGenericXaml;
        } else if (str::EqualsIgnoreCase(le.normalizedUri, kAeroSampleCatalogPackUri)) {
            packFlags |= AeroResPackFlag_HasSampleCatalog;
        }

        if (bucketCount > 0u) {
            const std::uint32_t mask = bucketCount - 1u;
            std::uint32_t slot = static_cast<std::uint32_t>(le.uriHash64) & mask;
            while (buckets[slot] != 0u) {
                slot = (slot + 1u) & mask;
            }
            buckets[slot] = i + 1u;
        }
    }

    const std::size_t payloadArenaOffset = AlignUp64(stringPoolOffset + stringPool.size());
    std::size_t cursor = payloadArenaOffset;
    for (std::size_t bi = 0u; bi < blobs_.size(); ++bi) {
        cursor = AlignUp64(cursor);
        blobOffsets[bi] = static_cast<std::uint64_t>(cursor);
        cursor += blobs_[bi].storedBytes.size();
    }
    const std::size_t totalBytes = AlignUp64(cursor);

    for (std::uint32_t i = 0u; i < entryCount; ++i) {
        wireEntries[i].payloadOffset = blobOffsets[logicalEntries_[i].blobIndex];
    }

    AeroResourcePackHeader hdr{};
    hdr.magic = kAeroResourcePackMagic;
    hdr.version = kAeroResourcePackVersion;
    hdr.flags = packFlags;
    hdr.entryCount = entryCount;
    hdr.hashBucketCount = bucketCount;
    hdr.assemblyNameOffset = asmOffset;
    hdr.assemblyNameLen = asmLen;
    hdr.hashTableOffset = static_cast<std::uint32_t>(hashTableOffset);
    hdr.entriesOffset = static_cast<std::uint32_t>(entriesOffset);
    hdr.stringPoolOffset = static_cast<std::uint32_t>(stringPoolOffset);
    hdr.stringPoolSize = static_cast<std::uint32_t>(stringPool.size());
    hdr.payloadArenaOffset = static_cast<std::uint64_t>(payloadArenaOffset);
    hdr.totalByteSize = static_cast<std::uint64_t>(totalBytes);
    hdr.headerChecksum32 = ComputeHeaderChecksum32(hdr);

    outBytes.assign(totalBytes, 0u);
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    if (!buckets.empty()) {
        std::memcpy(outBytes.data() + hashTableOffset, buckets.data(), buckets.size() * sizeof(std::uint32_t));
    }
    if (!wireEntries.empty()) {
        std::memcpy(outBytes.data() + entriesOffset, wireEntries.data(), wireEntries.size() * sizeof(AeroResourceEntry));
    }
    if (!stringPool.empty()) {
        std::memcpy(outBytes.data() + stringPoolOffset, stringPool.data(), stringPool.size());
    }
    for (std::size_t bi = 0u; bi < blobs_.size(); ++bi) {
        if (!blobs_[bi].storedBytes.empty()) {
            std::memcpy(
                outBytes.data() + static_cast<std::size_t>(blobOffsets[bi]),
                blobs_[bi].storedBytes.data(),
                blobs_[bi].storedBytes.size());
        }
    }
}

// ============================================================================
// AeroResourcePackView
// ============================================================================

std::shared_ptr<AeroResourcePackView> AeroResourcePackView::MountFromMemory(
    const std::uint8_t* data,
    std::size_t size,
    std::shared_ptr<const void> backingPin,
    std::string* outError) {
    if (!data || size < sizeof(AeroResourcePackHeader)) {
        if (outError) *outError = "AeroResourcePackView: buffer smaller than header";
        return nullptr;
    }
    if ((reinterpret_cast<std::uintptr_t>(data) & 3u) != 0u) {
        if (outError) *outError = "AeroResourcePackView: unaligned ARPK base address";
        return nullptr;
    }

    AeroResourcePackHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kAeroResourcePackMagic || hdr.version != kAeroResourcePackVersion) {
        if (outError) *outError = "AeroResourcePackView: invalid ARPK magic or version";
        return nullptr;
    }
    if (ComputeHeaderChecksum32(hdr) != hdr.headerChecksum32) {
        if (outError) *outError = "AeroResourcePackView: ARPK header checksum mismatch";
        return nullptr;
    }
    if (hdr.totalByteSize > size) {
        if (outError) *outError = "AeroResourcePackView: truncated ARPK image";
        return nullptr;
    }
    if (hdr.hashBucketCount != 0u && (hdr.hashBucketCount & (hdr.hashBucketCount - 1u)) != 0u) {
        if (outError) *outError = "AeroResourcePackView: hashBucketCount must be power of two";
        return nullptr;
    }

    const std::uint64_t hashEnd =
        static_cast<std::uint64_t>(hdr.hashTableOffset) +
        static_cast<std::uint64_t>(hdr.hashBucketCount) * sizeof(std::uint32_t);
    const std::uint64_t entriesEnd =
        static_cast<std::uint64_t>(hdr.entriesOffset) +
        static_cast<std::uint64_t>(hdr.entryCount) * sizeof(AeroResourceEntry);
    const std::uint64_t strEnd =
        static_cast<std::uint64_t>(hdr.stringPoolOffset) +
        static_cast<std::uint64_t>(hdr.stringPoolSize);

    if ((hdr.hashTableOffset & 3u) != 0u || (hdr.entriesOffset & 7u) != 0u ||
        hashEnd > hdr.totalByteSize || entriesEnd > hdr.totalByteSize || strEnd > hdr.totalByteSize ||
        static_cast<std::uint64_t>(hdr.assemblyNameOffset) + hdr.assemblyNameLen > hdr.stringPoolSize) {
        if (outError) *outError = "AeroResourcePackView: out-of-bounds ARPK directory section";
        return nullptr;
    }

    auto view = std::shared_ptr<AeroResourcePackView>(new AeroResourcePackView());
    view->base_ = data;
    view->size_ = static_cast<std::size_t>(hdr.totalByteSize);
    view->header_ = hdr;
    view->hashBuckets_ = hdr.hashBucketCount > 0u
        ? reinterpret_cast<const std::uint32_t*>(data + hdr.hashTableOffset)
        : nullptr;
    view->entries_ = hdr.entryCount > 0u
        ? reinterpret_cast<const AeroResourceEntry*>(data + hdr.entriesOffset)
        : nullptr;
    view->stringPool_ = reinterpret_cast<const char*>(data + hdr.stringPoolOffset);
    if (hdr.assemblyNameLen > 0u) {
        view->assemblyNameView_ = std::string_view(
            view->stringPool_ + hdr.assemblyNameOffset, hdr.assemblyNameLen);
    }
    view->backingPin_ = std::move(backingPin);
    return view;
}

std::shared_ptr<AeroResourcePackView> AeroResourcePackView::MountFromFile(
    const std::filesystem::path& path,
    std::string* outError) {
    auto mapped = MappedReadOnlyFile::Open(path, outError);
    if (!mapped) {
        return nullptr;
    }
    const std::uint8_t* ptr = mapped->Data();
    const std::size_t sz = mapped->Size();
    return MountFromMemory(ptr, sz, std::move(mapped), outError);
}

std::string_view AeroResourcePackView::EntryUri(const AeroResourceEntry& entry) const noexcept {
    if (!stringPool_ || static_cast<std::uint64_t>(entry.uriStrOffset) + entry.uriStrLen > header_.stringPoolSize) {
        return {};
    }
    return std::string_view(stringPool_ + entry.uriStrOffset, entry.uriStrLen);
}

const AeroResourceEntry* AeroResourcePackView::FindExactNormalized(std::string_view normSubPath) const noexcept {
    if (!hashBuckets_ || !entries_ || header_.hashBucketCount == 0u || normSubPath.empty()) {
        return nullptr;
    }
    const std::uint64_t h = HashCanonicalUri64(normSubPath);
    const std::uint32_t mask = header_.hashBucketCount - 1u;
    std::uint32_t slot = static_cast<std::uint32_t>(h) & mask;
    for (std::uint32_t step = 0u; step < header_.hashBucketCount; ++step) {
        const std::uint32_t idxPlusOne = hashBuckets_[slot];
        if (idxPlusOne == 0u) {
            return nullptr;
        }
        const std::uint32_t idx = idxPlusOne - 1u;
        if (idx < header_.entryCount) {
            const AeroResourceEntry& cand = entries_[idx];
            if (cand.uriHash64 == h && str::EqualsIgnoreCase(EntryUri(cand), normSubPath)) {
                return &cand;
            }
        }
        slot = (slot + 1u) & mask;
    }
    return nullptr;
}

const AeroResourceEntry* AeroResourcePackView::FindEntry(std::string_view subPath) const noexcept {
    const std::string norm = CanonicalizePackRelUri(subPath);
    if (norm.empty()) {
        return nullptr;
    }
    if (const auto* hit = FindExactNormalized(norm)) {
        return hit;
    }
    // Transparent .xaml <-> .abml cross-extension lookup
    const std::size_t dot = norm.rfind('.');
    if (dot != std::string::npos) {
        const std::string_view ext = std::string_view(norm).substr(dot);
        if (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml")) {
            const std::string alt = norm.substr(0u, dot) + ".abml";
            if (const auto* hit = FindExactNormalized(alt)) {
                return hit;
            }
        } else if (str::EqualsIgnoreCase(ext, ".abml")) {
            const std::string alt = norm.substr(0u, dot) + ".xaml";
            if (const auto* hit = FindExactNormalized(alt)) {
                return hit;
            }
        }
    }
    return nullptr;
}

bool AeroResourcePackView::TryGetZeroCopyPayload(
    const AeroResourceEntry& entry,
    const std::uint8_t*& outPtr,
    std::size_t& outSize) const noexcept {
    if (!base_ ||
        entry.compression != static_cast<std::uint8_t>(AeroResCompression::None) ||
        entry.payloadOffset + entry.payloadSize > size_) {
        outPtr = nullptr;
        outSize = 0u;
        return false;
    }
    outPtr = base_ + static_cast<std::size_t>(entry.payloadOffset);
    outSize = static_cast<std::size_t>(entry.payloadSize);
    return true;
}

bool AeroResourcePackView::ExtractPayload(
    const AeroResourceEntry& entry,
    std::vector<std::uint8_t>& outBytes) const {
    outBytes.clear();
    if (!base_ || entry.payloadOffset + entry.payloadSize > size_) {
        return false;
    }
    const std::uint8_t* src = base_ + static_cast<std::size_t>(entry.payloadOffset);
    const auto storedSz = static_cast<std::size_t>(entry.payloadSize);
    if (entry.compression == static_cast<std::uint8_t>(AeroResCompression::None)) {
        outBytes.assign(src, src + storedSz);
        return true;
    }
    if (entry.compression == static_cast<std::uint8_t>(AeroResCompression::Lz4)) {
        return realscript::bytecode::lz4DecompressBlock(
            src, storedSz, static_cast<std::size_t>(entry.uncompressedSize), outBytes);
    }
    return false;
}

// ============================================================================
// AeroResourceRegistry & PackAwareStreamProvider
// ============================================================================

AeroResourceRegistry& AeroResourceRegistry::Global() noexcept {
    static AeroResourceRegistry sGlobal;
    return sGlobal;
}

void AeroResourceRegistry::MountPack(
    std::shared_ptr<AeroResourcePackView> pack,
    std::string_view explicitAssemblyAlias,
    bool isAppPrimaryPack,
    const void* ownerTag) {
    if (!pack) {
        return;
    }
    std::string asmName = !explicitAssemblyAlias.empty()
        ? ToLowerAscii(str::Trim(explicitAssemblyAlias))
        : ToLowerAscii(pack->AssemblyName());

    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& existing : mounted_) {
        if (existing.pack.get() == pack.get() && existing.lowerAssemblyName == asmName) {
            existing.isAppPrimary = isAppPrimaryPack;
            existing.ownerTag = ownerTag;
            return;
        }
    }
    MountedEntry entry{};
    entry.lowerAssemblyName = std::move(asmName);
    entry.isAppPrimary = isAppPrimaryPack;
    entry.ownerTag = ownerTag;
    entry.pack = std::move(pack);
    mounted_.push_back(std::move(entry));
}

void AeroResourceRegistry::UnmountByOwner(const void* ownerTag) noexcept {
    if (!ownerTag) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    mounted_.erase(
        std::remove_if(
            mounted_.begin(),
            mounted_.end(),
            [ownerTag](const MountedEntry& e) { return e.ownerTag == ownerTag; }),
        mounted_.end());
}

void AeroResourceRegistry::ClearAppPrimaryPacks() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    mounted_.erase(
        std::remove_if(
            mounted_.begin(),
            mounted_.end(),
            [](const MountedEntry& e) { return e.isAppPrimary; }),
        mounted_.end());
}

void AeroResourceRegistry::ClearAll() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    mounted_.clear();
    activeScopePrefix_.clear();
}

void AeroResourceRegistry::SetActiveScopePrefix(std::string_view scopePrefix) {
    std::string clean(str::Trim(scopePrefix));
    std::replace(clean.begin(), clean.end(), '\\', '/');
    while (!clean.empty() && clean.front() == '/') clean.erase(0u, 1u);
    while (!clean.empty() && clean.back() == '/') clean.pop_back();
    std::lock_guard<std::mutex> lock(mutex_);
    activeScopePrefix_ = std::move(clean);
}

std::string AeroResourceRegistry::ActiveScopePrefix() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeScopePrefix_;
}

std::size_t AeroResourceRegistry::MountedPackCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return mounted_.size();
}

const AeroResourceEntry* AeroResourceRegistry::FindAcrossMountedLocked(
    std::string_view rawUri,
    std::string_view baseDir,
    std::shared_ptr<AeroResourcePackView>& outPack,
    std::string* outCanonicalKey) const {
    outPack.reset();
    if (mounted_.empty()) {
        return nullptr;
    }
    const ParsedAssetUri parsedWithBase = ParseAssetUri(rawUri, baseDir);
    const ParsedAssetUri parsedDirect = baseDir.empty() ? parsedWithBase : ParseAssetUri(rawUri);
    const bool hasScope = !activeScopePrefix_.empty();
    ParsedAssetUri scopedWithBase{};
    ParsedAssetUri scopedDirect{};
    if (hasScope && !parsedDirect.hasExplicitAssembly) {
        const std::string lowerScopeSlash = ToLowerAscii(activeScopePrefix_) + "/";
        if (!baseDir.empty() && !str::StartsWith(ToLowerAscii(parsedWithBase.subPath), lowerScopeSlash)) {
            scopedWithBase = ParseAssetUri(parsedWithBase.subPath, activeScopePrefix_);
        }
        if (!str::StartsWith(ToLowerAscii(parsedDirect.subPath), lowerScopeSlash)) {
            scopedDirect = ParseAssetUri(parsedDirect.subPath, activeScopePrefix_);
        }
    }

    auto matchInPack = [&](const MountedEntry& m, const ParsedAssetUri& p) -> const AeroResourceEntry* {
        if (p.subPath.empty() || !m.pack) {
            return nullptr;
        }
        if (const AeroResourceEntry* hit = m.pack->FindEntry(p.subPath)) {
            outPack = m.pack;
            if (outCanonicalKey) {
                const std::string_view entryUri = m.pack->EntryUri(*hit);
                *outCanonicalKey = m.lowerAssemblyName + "|" + std::string(entryUri.empty() ? p.subPath : entryUri);
            }
            return hit;
        }
        return nullptr;
    };

    if (parsedDirect.hasExplicitAssembly) {
        for (std::size_t i = mounted_.size(); i > 0u; --i) {
            const MountedEntry& m = mounted_[i - 1u];
            if (m.lowerAssemblyName == parsedDirect.assemblyName) {
                if (const auto* hit = matchInPack(m, parsedDirect)) {
                    return hit;
                }
            }
        }
        // Fallback: allow app primary pack to satisfy well-known /Aero.GUI.Extensions;component/... (and legacy /Noesis.GUI.Extensions;component/...) overrides
        for (std::size_t i = mounted_.size(); i > 0u; --i) {
            if (mounted_[i - 1u].isAppPrimary) {
                if (const auto* hit = matchInPack(mounted_[i - 1u], parsedDirect)) {
                    return hit;
                }
            }
        }
        return nullptr;
    }

    auto probeEntry = [&](const MountedEntry& m) -> const AeroResourceEntry* {
        if (hasScope) {
            if (!scopedWithBase.subPath.empty()) {
                if (const auto* hit = matchInPack(m, scopedWithBase)) {
                    return hit;
                }
            }
            if (!scopedDirect.subPath.empty()) {
                if (const auto* hit = matchInPack(m, scopedDirect)) {
                    return hit;
                }
            }
        }
        if (!baseDir.empty()) {
            if (const auto* hit = matchInPack(m, parsedWithBase)) {
                return hit;
            }
        }
        return matchInPack(m, parsedDirect);
    };

    // 1. Search app primary packs first (newest first)
    for (std::size_t i = mounted_.size(); i > 0u; --i) {
        const MountedEntry& m = mounted_[i - 1u];
        if (!m.isAppPrimary) {
            continue;
        }
        if (const auto* hit = probeEntry(m)) {
            return hit;
        }
    }

    // 2. Search mounted extension assemblies in reverse mount order (allows theme/DLC packs to layer cleanly)
    for (std::size_t i = mounted_.size(); i > 0u; --i) {
        const MountedEntry& m = mounted_[i - 1u];
        if (m.isAppPrimary) {
            continue;
        }
        if (const auto* hit = probeEntry(m)) {
            return hit;
        }
    }
    return nullptr;
}

bool AeroResourceRegistry::ResolveBamlBytes(
    std::string_view rawUri,
    std::string_view baseDir,
    const std::uint8_t*& outZeroCopyPtr,
    std::size_t& outSize,
    std::shared_ptr<const void>& outPin,
    std::vector<std::uint8_t>& outDecompressedFallback,
    std::string& outCanonicalKey) const {
    outZeroCopyPtr = nullptr;
    outSize = 0u;
    outPin.reset();
    outDecompressedFallback.clear();
    outCanonicalKey.clear();

    std::shared_ptr<AeroResourcePackView> pack;
    const AeroResourceEntry* entry = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entry = FindAcrossMountedLocked(rawUri, baseDir, pack, &outCanonicalKey);
    }
    if (!entry || !pack) {
        return false;
    }
    if (pack->TryGetZeroCopyPayload(*entry, outZeroCopyPtr, outSize)) {
        outPin = pack;
        return true;
    }
    if (pack->ExtractPayload(*entry, outDecompressedFallback) && !outDecompressedFallback.empty()) {
        outSize = outDecompressedFallback.size();
        return true;
    }
    return false;
}

std::unique_ptr<IReadStream> AeroResourceRegistry::OpenAssetStream(
    std::string_view rawUri,
    std::string_view baseDir) const {
    std::shared_ptr<AeroResourcePackView> pack;
    const AeroResourceEntry* entry = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entry = FindAcrossMountedLocked(rawUri, baseDir, pack, nullptr);
    }
    if (!entry || !pack) {
        return nullptr;
    }
    const std::uint8_t* zcPtr = nullptr;
    std::size_t zcSize = 0u;
    if (pack->TryGetZeroCopyPayload(*entry, zcPtr, zcSize)) {
        return std::make_unique<MemoryViewReadStream>(zcPtr, zcSize, pack);
    }
    std::vector<std::uint8_t> decoded;
    if (pack->ExtractPayload(*entry, decoded)) {
        return std::make_unique<MemoryViewReadStream>(std::move(decoded));
    }
    return nullptr;
}

bool AeroResourceRegistry::AssetExists(
    std::string_view rawUri,
    std::string_view baseDir) const noexcept {
    std::shared_ptr<AeroResourcePackView> pack;
    std::lock_guard<std::mutex> lock(mutex_);
    return FindAcrossMountedLocked(rawUri, baseDir, pack, nullptr) != nullptr;
}

PackAwareStreamProvider::PackAwareStreamProvider(
    const AeroResourceRegistry* registry,
    IStreamProvider* fallback) noexcept
    : registry_(registry ? registry : &AeroResourceRegistry::Global())
    , fallback_(fallback) {}

bool PackAwareStreamProvider::Exists(std::string_view uri) const noexcept {
    if (registry_ && registry_->AssetExists(uri)) {
        return true;
    }
    return fallback_ ? fallback_->Exists(uri) : false;
}

std::unique_ptr<IReadStream> PackAwareStreamProvider::OpenRead(std::string_view uri) const {
    if (registry_) {
        if (auto s = registry_->OpenAssetStream(uri)) {
            return s;
        }
    }
    return fallback_ ? fallback_->OpenRead(uri) : nullptr;
}

bool PackAwareStreamProvider::ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const {
    if (registry_) {
        if (auto s = registry_->OpenAssetStream(uri)) {
            const std::uint8_t* view = s->TryDataView();
            const std::size_t sz = s->Size();
            if (view != nullptr) {
                outBytes.assign(view, view + sz);
                return true;
            }
        }
    }
    return fallback_ ? fallback_->ReadAll(uri, outBytes) : false;
}

} // namespace aero
