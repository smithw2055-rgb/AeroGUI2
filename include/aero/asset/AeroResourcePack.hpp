#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "aero/asset/MtsdfPathBaker.hpp"
#include "aero/foundation/IStreamProvider.hpp"

namespace aero {

// ============================================================================
// ARPK v1: 64-Byte-Aligned Zero-Copy Resource & ABML Binary Container
// ============================================================================

inline constexpr std::uint32_t kAeroResourcePackMagic = 0x4B505241u; // "ARPK" little-endian
inline constexpr std::uint32_t kAeroResourcePackVersion = 1u;
inline constexpr std::size_t kAeroResourcePayloadAlignment = 64u;

enum class AeroResKind : std::uint8_t {
    Unknown   = 0u,
    Baml      = 1u, // Precompiled ABML binary stream (uncompressed for zero-copy execution)
    RawBytes  = 2u, // UTF-8 text / JSON / config / generic binary payload
    Font      = 3u, // TrueType / OpenType font face (.ttf / .otf)
    Image     = 4u, // Encoded raster image (.png / .jpg / .webp / .bmp)
    Rive      = 5u, // Rive vector artboard (.riv)
    Audio     = 6u, // Audio clip (.wav)
    MtsdfPack = 7u, // Pre-baked AxbMtsdfPathEntry vector icon table
    Motion    = 8u, // Unified AeroMotion zero-copy binary (.amob)
};

enum class AeroResCompression : std::uint8_t {
    None = 0u, // Direct in-place zero-copy view
    Lz4  = 1u, // LZ4 block compression (decompressed on demand)
};

enum AeroResourcePackFlags : std::uint32_t {
    AeroResPackFlag_None             = 0u,
    AeroResPackFlag_HasBaml          = 1u << 0u,
    AeroResPackFlag_HasFonts         = 1u << 1u,
    AeroResPackFlag_HasMtsdf         = 1u << 2u,
    AeroResPackFlag_HasGenericXaml   = 1u << 3u, // Contains Themes/Generic.xaml
    AeroResPackFlag_HasSampleCatalog = 1u << 4u, // Contains __aero_samples/catalog.tsv
};

inline constexpr std::string_view kAeroSampleCatalogPackUri = "__aero_samples/catalog.tsv";

struct AeroSampleCatalogEntry final {
    std::string sampleId;      // e.g. "Gallery", "Buttons", "V3/01_CodeFirstCounter"
    std::string shortName;     // e.g. "Gallery", "Buttons", "01_CodeFirstCounter"
    std::string rootClassName; // e.g. "Gallery.MainWindow"
    std::uint32_t defaultWidth = 1000u;
    std::uint32_t defaultHeight = 640u;
    std::string windowTitle;   // e.g. "AeroGUI - Gallery"
    std::string moduleListCsv; // e.g. "Gallery" or "WpfQuickStart,Aero.Generated"
};

[[nodiscard]] std::string MakeSampleProgramArbcUri(std::string_view sampleId);

void EncodeSampleCatalogTsv(
    const std::vector<AeroSampleCatalogEntry>& entries,
    std::string& outTsv);

[[nodiscard]] bool DecodeSampleCatalogTsv(
    std::string_view tsvText,
    std::vector<AeroSampleCatalogEntry>& outEntries);

struct AeroResourcePackHeader {
    std::uint32_t magic = kAeroResourcePackMagic;
    std::uint32_t version = kAeroResourcePackVersion;
    std::uint32_t flags = 0u;
    std::uint32_t entryCount = 0u;
    std::uint32_t hashBucketCount = 0u; // Power-of-two (>= 2 * entryCount when entryCount > 0)
    std::uint32_t assemblyNameOffset = 0u;
    std::uint32_t assemblyNameLen = 0u;
    std::uint32_t hashTableOffset = 0u;
    std::uint32_t entriesOffset = 0u;
    std::uint32_t stringPoolOffset = 0u;
    std::uint32_t stringPoolSize = 0u;
    std::uint32_t headerChecksum32 = 0u;
    std::uint64_t payloadArenaOffset = 0u; // 64-byte aligned relative to header start
    std::uint64_t totalByteSize = 0u;
};
static_assert(sizeof(AeroResourcePackHeader) == 64u, "AeroResourcePackHeader must be 64 bytes");

struct AeroResourceEntry {
    std::uint64_t uriHash64 = 0u;        // HashCanonicalUri64 of normalized relative URI
    std::uint64_t payloadOffset = 0u;    // 64-byte aligned offset from pack start
    std::uint64_t payloadSize = 0u;      // Stored byte size
    std::uint64_t uncompressedSize = 0u; // Original uncompressed byte size
    std::uint32_t uriStrOffset = 0u;     // Offset into stringPool
    std::uint16_t uriStrLen = 0u;        // Byte length in stringPool
    std::uint8_t  kind = 0u;             // AeroResKind
    std::uint8_t  compression = 0u;      // AeroResCompression
};
static_assert(sizeof(AeroResourceEntry) == 40u, "AeroResourceEntry must be 40 bytes");

[[nodiscard]] inline bool HasAeroResourcePackMagic(const void* data, std::size_t size) noexcept {
    if (!data || size < sizeof(AeroResourcePackHeader)) {
        return false;
    }
    const auto* p = static_cast<const std::uint8_t*>(data);
    const std::uint32_t m =
        static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8u) |
        (static_cast<std::uint32_t>(p[2]) << 16u) |
        (static_cast<std::uint32_t>(p[3]) << 24u);
    return m == kAeroResourcePackMagic;
}

[[nodiscard]] AeroResKind InferResourceKindFromExtension(std::string_view path) noexcept;

// Encodes/decodes a vector of pre-baked AxbMtsdfPathEntry icons for AeroResKind::MtsdfPack.
void EncodeMtsdfPackPayload(
    const std::vector<AxbMtsdfPathEntry>& entries,
    std::vector<std::uint8_t>& outBytes);

[[nodiscard]] bool DecodeMtsdfPackPayload(
    const std::uint8_t* data,
    std::size_t size,
    std::vector<AxbMtsdfPathEntry>& outEntries);

// Cross-platform read-only OS memory-mapped file (Win32 CreateFileMapping / POSIX mmap / fallback).
class MappedReadOnlyFile final {
public:
    MappedReadOnlyFile() = default;
    ~MappedReadOnlyFile();

    MappedReadOnlyFile(const MappedReadOnlyFile&) = delete;
    MappedReadOnlyFile& operator=(const MappedReadOnlyFile&) = delete;

    [[nodiscard]] static std::shared_ptr<MappedReadOnlyFile> Open(
        const std::filesystem::path& path,
        std::string* outError = nullptr);

    [[nodiscard]] const std::uint8_t* Data() const noexcept { return data_; }
    [[nodiscard]] std::size_t Size() const noexcept { return size_; }
    [[nodiscard]] bool IsOsMapped() const noexcept { return isOsMapped_; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0u;
    bool isOsMapped_ = false;
#if defined(_WIN32)
    void* fileHandle_ = nullptr;
    void* mappingHandle_ = nullptr;
#elif !defined(__EMSCRIPTEN__)
    int fd_ = -1;
#endif
    std::vector<std::uint8_t> fallbackBytes_;
};

// Offline builder producing a deterministic, payload-deduplicated, 64B-aligned ARPK v1 image.
class AeroResourcePackBuilder final {
public:
    void SetAssemblyName(std::string_view assemblyName);

    bool AddPayload(
        std::string_view primaryUri,
        const std::vector<std::string>& aliasUris,
        AeroResKind kind,
        const void* data,
        std::size_t size,
        bool allowLz4 = false);

    bool AddXamlAsBaml(
        std::string_view primaryUri,
        const std::vector<std::string>& aliasUris,
        std::string_view xmlText);

    bool AddMtsdfEntries(
        std::string_view primaryUri,
        const std::vector<AxbMtsdfPathEntry>& entries);

    // Discovers non-x:Class XAML resources (Data/Samples, Theme/*, Language-*, Resources.xaml)
    // and optional static assets (.ttf, .otf, .png, .jpg, .webp, .riv, .wav, .mp3, .mp4 <= maxAssetBytes)
    // from a sample or extension directory.
    std::size_t PopulateFromDirectory(
        const std::filesystem::path& rootDir,
        bool includeStaticAssets = true,
        std::size_t maxStaticAssetBytes = 16u * 1024u * 1024u,
        const std::string& excludePrimaryXamlPath = {});

    // Same as PopulateFromDirectory, but prefixes sample-local URIs with `<scopePrefix>/` so
    // multiple samples can coexist inside one unified Assembly .aerors pack without URI collisions.
    std::size_t PopulateScopedDirectory(
        const std::filesystem::path& rootDir,
        std::string_view scopePrefix,
        bool includeStaticAssets = true,
        std::size_t maxStaticAssetBytes = 16u * 1024u * 1024u,
        const std::string& excludePrimaryXamlPath = {});

    [[nodiscard]] std::size_t EntryCount() const noexcept { return logicalEntries_.size(); }
    [[nodiscard]] bool Empty() const noexcept { return logicalEntries_.empty(); }

    void Build(std::vector<std::uint8_t>& outBytes) const;

private:
    struct UniqueBlob {
        AeroResKind kind = AeroResKind::Unknown;
        AeroResCompression compression = AeroResCompression::None;
        std::uint64_t rawHash64 = 0u;
        std::size_t uncompressedSize = 0u;
        std::vector<std::uint8_t> storedBytes;
    };

    struct LogicalEntry {
        std::string normalizedUri;
        std::uint64_t uriHash64 = 0u;
        AeroResKind kind = AeroResKind::Unknown;
        std::size_t blobIndex = 0u;
    };

    bool RegisterSingleUri(
        std::string_view rawUri,
        AeroResKind kind,
        std::size_t blobIndex);

    std::string assemblyName_;
    std::vector<UniqueBlob> blobs_;
    std::vector<LogicalEntry> logicalEntries_;
};

// Zero-copy read-only view over a mounted ARPK v1 binary image (.aerors, mmap, or ARB2 slice).
class AeroResourcePackView final : public std::enable_shared_from_this<AeroResourcePackView> {
public:
    [[nodiscard]] static std::shared_ptr<AeroResourcePackView> MountFromMemory(
        const std::uint8_t* data,
        std::size_t size,
        std::shared_ptr<const void> backingPin = nullptr,
        std::string* outError = nullptr);

    [[nodiscard]] static std::shared_ptr<AeroResourcePackView> MountFromFile(
        const std::filesystem::path& path,
        std::string* outError = nullptr);

    [[nodiscard]] std::string_view AssemblyName() const noexcept { return assemblyNameView_; }
    [[nodiscard]] std::uint32_t Flags() const noexcept { return header_.flags; }
    [[nodiscard]] std::uint32_t EntryCount() const noexcept { return header_.entryCount; }
    [[nodiscard]] std::size_t TotalByteSize() const noexcept { return size_; }
    [[nodiscard]] const AeroResourceEntry* EntriesData() const noexcept { return entries_; }
    [[nodiscard]] std::string_view EntryUri(const AeroResourceEntry& entry) const noexcept;

    // O(1) open-addressed lookup (case-insensitive normalized path; auto-probes .xaml <-> .abml).
    [[nodiscard]] const AeroResourceEntry* FindEntry(std::string_view subPath) const noexcept;

    [[nodiscard]] bool TryGetZeroCopyPayload(
        const AeroResourceEntry& entry,
        const std::uint8_t*& outPtr,
        std::size_t& outSize) const noexcept;

    [[nodiscard]] bool ExtractPayload(
        const AeroResourceEntry& entry,
        std::vector<std::uint8_t>& outBytes) const;

    [[nodiscard]] std::shared_ptr<const void> BackingPin() const noexcept { return backingPin_; }

private:
    [[nodiscard]] const AeroResourceEntry* FindExactNormalized(std::string_view normSubPath) const noexcept;

    const std::uint8_t* base_ = nullptr;
    std::size_t size_ = 0u;
    AeroResourcePackHeader header_{};
    const std::uint32_t* hashBuckets_ = nullptr;
    const AeroResourceEntry* entries_ = nullptr;
    const char* stringPool_ = nullptr;
    std::string_view assemblyNameView_;
    std::shared_ptr<const void> backingPin_;
};

// Thread-safe runtime mount table routing local & /<Assembly>;component/ URIs across
// app-level ARPKs and extension Assembly .aerors resource packs.
class AeroResourceRegistry final {
public:
    [[nodiscard]] static AeroResourceRegistry& Global() noexcept;

    void MountPack(
        std::shared_ptr<AeroResourcePackView> pack,
        std::string_view explicitAssemblyAlias = {},
        bool isAppPrimaryPack = false,
        const void* ownerTag = nullptr);

    void UnmountByOwner(const void* ownerTag) noexcept;
    void ClearAppPrimaryPacks() noexcept;
    void ClearAll() noexcept;

    void SetActiveScopePrefix(std::string_view scopePrefix);
    [[nodiscard]] std::string ActiveScopePrefix() const;

    [[nodiscard]] std::size_t MountedPackCount() const noexcept;

    // Resolves a BAML (or raw) resource across mounted packs, returning either a direct
    // zero-copy pointer + pin or decompressed bytes.
    [[nodiscard]] bool ResolveBamlBytes(
        std::string_view rawUri,
        std::string_view baseDir,
        const std::uint8_t*& outZeroCopyPtr,
        std::size_t& outSize,
        std::shared_ptr<const void>& outPin,
        std::vector<std::uint8_t>& outDecompressedFallback,
        std::string& outCanonicalKey) const;

    [[nodiscard]] std::unique_ptr<IReadStream> OpenAssetStream(
        std::string_view rawUri,
        std::string_view baseDir = {}) const;

    [[nodiscard]] bool AssetExists(
        std::string_view rawUri,
        std::string_view baseDir = {}) const noexcept;

private:
    struct MountedEntry {
        std::string lowerAssemblyName;
        bool isAppPrimary = false;
        const void* ownerTag = nullptr;
        std::shared_ptr<AeroResourcePackView> pack;
    };

    [[nodiscard]] const AeroResourceEntry* FindAcrossMountedLocked(
        std::string_view rawUri,
        std::string_view baseDir,
        std::shared_ptr<AeroResourcePackView>& outPack,
        std::string* outCanonicalKey = nullptr) const;

    mutable std::mutex mutex_;
    std::vector<MountedEntry> mounted_;
    std::string activeScopePrefix_;
};

// Composite IStreamProvider serving mounted ARPK / Assembly .aerors assets zero-copy first,
// then delegating to a fallback filesystem stream provider.
class PackAwareStreamProvider final : public IStreamProvider {
public:
    explicit PackAwareStreamProvider(
        const AeroResourceRegistry* registry = nullptr,
        IStreamProvider* fallback = nullptr) noexcept;

    void SetFallbackProvider(IStreamProvider* fallback) noexcept { fallback_ = fallback; }
    [[nodiscard]] IStreamProvider* FallbackProvider() const noexcept { return fallback_; }

    [[nodiscard]] bool Exists(std::string_view uri) const noexcept override;
    [[nodiscard]] std::unique_ptr<IReadStream> OpenRead(std::string_view uri) const override;
    bool ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const override;

private:
    const AeroResourceRegistry* registry_ = nullptr;
    IStreamProvider* fallback_ = nullptr;
};

} // namespace aero
