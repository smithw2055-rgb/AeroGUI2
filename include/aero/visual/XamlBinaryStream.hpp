#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace aero {

// ============================================================================
// AeroBAML (ABML v1): Streaming XML -> Compact Binary XAML Instruction Stream
// ============================================================================

inline constexpr std::uint32_t kAeroBamlMagic = 0x4C4D4241u; // "ABML" little-endian
inline constexpr std::uint32_t kAeroBamlVersion = 1u;

// Special non-UI, non-NonVis node tag kinds
inline constexpr std::int16_t kBamlTagKind_Text = -100;
inline constexpr std::int16_t kBamlTagKind_Ws = -101;
inline constexpr std::int16_t kBamlTagKind_Unknown = 999;

// BamlNodeRecord::nodeFlags bitmask
enum BamlNodeFlags : std::uint32_t {
    BamlNodeFlag_None = 0u,
    BamlNodeFlag_IsPropertyElement = 1u << 0u,
    BamlNodeFlag_HasResourcesChild = 1u << 1u,
    BamlNodeFlag_HasDeferredTriggersChild = 1u << 2u,
    BamlNodeFlag_HasStyleSpec = 1u << 3u,
    BamlNodeFlag_IsResourcesPropElem = 1u << 4u,
    BamlNodeFlag_IsDeferredTriggersPropElem = 1u << 5u,
    BamlNodeFlag_HasTextAttr = 1u << 6u,
    BamlNodeFlag_HasDataAttr = 1u << 7u,
    BamlNodeFlag_HasContentAttr = 1u << 8u,
};

// BamlAttrRecord::extMode values
enum BamlAttrExtMode : std::int8_t {
    BamlExtMode_Name = -2,
    BamlExtMode_IgnoredOnElement = -1,
    BamlExtMode_Literal = 0,
    BamlExtMode_DynamicResource = 1,
    BamlExtMode_SimpleBinding = 2,
    BamlExtMode_StaticResource = 3,
    BamlExtMode_ComplexExtension = 4,
};

// BamlAttrRecord::attrFlags bitmask
enum BamlAttrFlags : std::uint16_t {
    BamlAttrFlag_None = 0u,
    BamlAttrFlag_IsDragDropProp = 1u << 0u,
    BamlAttrFlag_IsToolTipProp = 1u << 1u,
};

// BamlAttrRecord::litOp pre-decoded typed literal opcodes
enum BamlLitOp : std::uint8_t {
    BamlLitOp_Generic = 0u,
    BamlLitOp_Margin = 1u,                // float4Pool[auxId] -> Thickness
    BamlLitOp_Padding = 2u,               // float4Pool[auxId] -> Thickness
    BamlLitOp_BorderThickness = 3u,       // float4Pool[auxId] -> Thickness
    BamlLitOp_CornerRadius = 4u,          // float4Pool[auxId] -> CornerRadius
    BamlLitOp_Width = 5u,                 // immBits (float32)
    BamlLitOp_Height = 6u,                // immBits (float32)
    BamlLitOp_MinWidth = 7u,              // immBits (float32)
    BamlLitOp_MinHeight = 8u,             // immBits (float32)
    BamlLitOp_MaxWidth = 9u,              // immBits (float32)
    BamlLitOp_MaxHeight = 10u,            // immBits (float32)
    BamlLitOp_GridRow = 11u,              // immBits (int32)
    BamlLitOp_GridColumn = 12u,           // immBits (int32)
    BamlLitOp_GridRowSpan = 13u,          // immBits (int32)
    BamlLitOp_GridColumnSpan = 14u,       // immBits (int32)
    BamlLitOp_HorizontalAlignment = 15u,  // immBits (0=Stretch, 1=Left, 2=Center, 3=Right)
    BamlLitOp_VerticalAlignment = 16u,    // immBits (0=Stretch, 1=Top, 2=Center, 3=Bottom)
    BamlLitOp_Visibility = 17u,           // immBits (0=Visible, 1=Hidden, 2=Collapsed)
    BamlLitOp_Opacity = 18u,              // immBits (float32)
    BamlLitOp_IsHitTestVisible = 19u,     // immBits (0/1)
    BamlLitOp_Focusable = 20u,            // immBits (0/1)
    BamlLitOp_IsTabStop = 21u,            // immBits (0/1, Control only)
    BamlLitOp_IsEnabled = 22u,            // immBits (0/1)
    BamlLitOp_RenderTransformOrigin = 23u,// float4Pool[auxId] -> Point(f0, f1)
    BamlLitOp_Text = 24u,                 // auxId (unescaped clean string ID, TextBlock fast path)
    BamlLitOp_BackgroundColor = 25u,      // immBits (uint32 ARGB, non-Shape)
    BamlLitOp_BorderBrushColor = 26u,     // immBits (uint32 ARGB)
    BamlLitOp_ForegroundColor = 27u,      // immBits (uint32 ARGB, Control/TextBlock)
    BamlLitOp_FillColor = 28u,            // immBits (uint32 ARGB, Shape)
    BamlLitOp_StrokeColor = 29u,          // immBits (uint32 ARGB, Shape/TextBlock)
    BamlLitOp_FontSize = 30u,             // immBits (float32, Control/TextBlock)
    BamlLitOp_StrokeThickness = 31u,      // immBits (float32, Shape/TextBlock)
    BamlLitOp_CanvasLeft = 32u,           // immBits (float32)
    BamlLitOp_CanvasTop = 33u,            // immBits (float32)
    BamlLitOp_ZIndex = 34u,               // immBits (int32)
};

// Pre-order flat instruction record (32 bytes, trivially copyable).
// First child of `nodeIdx` (when childCount > 0) is `nodeIdx + 1`.
// Next sibling of `nodeIdx` is `subtreeEnd`.
struct BamlNodeRecord {
    std::uint32_t subtreeEnd = 0u;
    std::uint32_t childCount = 0u;
    std::uint32_t firstAttr = 0u;
    std::uint16_t attrCount = 0u;
    std::int16_t  tagKind = kBamlTagKind_Unknown;
    std::uint32_t nodeFlags = 0u;
    std::uint32_t rawNameId = 0u;
    std::uint32_t localNameId = 0u;
    std::uint32_t textId = 0u;
};
static_assert(sizeof(BamlNodeRecord) == 32u, "BamlNodeRecord must be 32 bytes");

// Pre-decoded attribute instruction record (28 bytes, trivially copyable).
struct BamlAttrRecord {
    std::uint32_t nameId = 0u;
    std::uint32_t valId = 0u;
    std::uint32_t propNameId = 0u;
    std::uint32_t localKeyId = 0u;
    std::uint32_t auxId = 0u;
    std::uint32_t immBits = 0u;
    std::int8_t   extMode = 0;
    std::uint8_t  litOp = 0u;
    std::uint16_t attrFlags = 0u;
};
static_assert(sizeof(BamlAttrRecord) == 28u, "BamlAttrRecord must be 28 bytes");

struct BamlFloat4 {
    float v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(BamlFloat4) == 16u, "BamlFloat4 must be 16 bytes");

enum BamlBindingFlags : std::uint16_t {
    BamlBindFlag_None = 0u,
    BamlBindFlag_HasExplicitMode = 1u << 0u,
    BamlBindFlag_HasFallback = 1u << 1u,
    BamlBindFlag_HasTargetNull = 1u << 2u,
    BamlBindFlag_HasExplicitSource = 1u << 3u,
};

// Pre-parsed {Binding} / {TemplateBinding} instruction operand (40 bytes, trivially copyable).
struct BamlBindingRecord {
    std::uint32_t pathId = 0u;
    std::uint32_t elementNameId = 0u;
    std::uint32_t converterKeyId = 0u;
    std::uint32_t converterParamId = 0u;
    std::uint32_t stringFormatId = 0u;
    std::uint32_t relativeSourceModeId = 0u;
    std::uint32_t ancestorTypeId = 0u;
    std::uint32_t fallbackStrId = 0u;
    std::uint32_t targetNullStrId = 0u;
    std::uint16_t explicitSourceStrId = 0u; // 0 if none; full 32-bit stored if <=65535 or fallback
    std::uint8_t  mode = 0u;                // 0=OneWay, 1=TwoWay, 2=OneTime, 3=OneWayToSource
    std::uint8_t  bindFlags = 0u;
};
static_assert(sizeof(BamlBindingRecord) == 40u, "BamlBindingRecord must be 40 bytes");

// Wire header flags for serialized ABML binary blobs.
enum BamlHeaderFlags : std::uint32_t {
    BamlHeaderFlag_None             = 0u,
    BamlHeaderFlag_HasWellKnownIds  = 1u << 0u, // 16-byte AeroBamlWellKnownIds immediately follows header
    BamlHeaderFlag_TrustedContainer = 1u << 1u, // Embedded in pre-verified ARPK / .aerors container
};

// Wire header for serialized ABML v1 binary blobs (40 bytes).
struct AeroBamlFileHeader {
    std::uint32_t magic = kAeroBamlMagic;
    std::uint32_t version = kAeroBamlVersion;
    std::uint32_t flags = 0u;
    std::uint32_t nodeCount = 0u;
    std::uint32_t attrCount = 0u;
    std::uint32_t float4Count = 0u;
    std::uint32_t bindingCount = 0u;
    std::uint32_t stringCount = 0u;
    std::uint32_t stringArenaBytes = 0u;
    std::uint32_t checksum32 = 0u;
};
static_assert(sizeof(AeroBamlFileHeader) == 40u, "AeroBamlFileHeader must be 40 bytes");

// Optional 16-byte pre-resolved attribute ID block (when BamlHeaderFlag_HasWellKnownIds is set).
struct AeroBamlWellKnownIds {
    std::uint32_t strIdXKey = 0u;
    std::uint32_t strIdKey = 0u;
    std::uint32_t strIdXName = 0u;
    std::uint32_t strIdName = 0u;
};
static_assert(sizeof(AeroBamlWellKnownIds) == 16u, "AeroBamlWellKnownIds must be 16 bytes");

// Lightweight non-owning slice for branchless zero-copy or owned table reads.
template <typename T>
struct BamlSpan {
    const T* ptr = nullptr;
    std::size_t count = 0u;

    [[nodiscard]] constexpr const T* data() const noexcept { return ptr; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return count; }
    [[nodiscard]] constexpr bool empty() const noexcept { return count == 0u; }
    [[nodiscard]] constexpr const T& operator[](std::size_t idx) const noexcept { return ptr[idx]; }
    [[nodiscard]] constexpr const T& front() const noexcept { return ptr[0]; }
    [[nodiscard]] constexpr const T& back() const noexcept { return ptr[count - 1u]; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return ptr; }
    [[nodiscard]] constexpr const T* end() const noexcept { return ptr + count; }
};

struct AeroBamlModule {
    // Owned backing tables (empty with capacity == 0 when mounted via MountZeroCopyBaml).
    std::vector<BamlNodeRecord> nodes;
    std::vector<BamlAttrRecord> attrs;
    std::vector<BamlFloat4> float4Pool;
    std::vector<BamlBindingRecord> bindings;
    std::vector<std::uint32_t> stringOffsets; // size == stringCount + 1; ID 0 is ""
    std::vector<char> stringArena;

    // Unified read views (always valid: point either to owned vectors or directly into .rodata / mmap).
    BamlSpan<BamlNodeRecord> nodesView{};
    BamlSpan<BamlAttrRecord> attrsView{};
    BamlSpan<BamlFloat4> float4View{};
    BamlSpan<BamlBindingRecord> bindingsView{};
    BamlSpan<std::uint32_t> stringOffsetsView{};
    BamlSpan<char> stringArenaView{};

    bool isZeroCopy = false;
    std::size_t mappedBytes = 0u;
    std::shared_ptr<const void> backingPin;

    // Pre-resolved well-known string IDs (0 if absent in this module)
    std::uint32_t strIdXKey = 0u;
    std::uint32_t strIdKey = 0u;
    std::uint32_t strIdXName = 0u;
    std::uint32_t strIdName = 0u;

    void Clear() noexcept;
    void ShrinkToFit();
    void SyncViewsFromOwned() noexcept {
        isZeroCopy = false;
        mappedBytes = 0u;
        backingPin.reset();
        nodesView = BamlSpan<BamlNodeRecord>{nodes.data(), nodes.size()};
        attrsView = BamlSpan<BamlAttrRecord>{attrs.data(), attrs.size()};
        float4View = BamlSpan<BamlFloat4>{float4Pool.data(), float4Pool.size()};
        bindingsView = BamlSpan<BamlBindingRecord>{bindings.data(), bindings.size()};
        stringOffsetsView = BamlSpan<std::uint32_t>{stringOffsets.data(), stringOffsets.size()};
        stringArenaView = BamlSpan<char>{stringArena.data(), stringArena.size()};
    }

    [[nodiscard]] constexpr const BamlSpan<BamlNodeRecord>& Nodes() const noexcept { return nodesView; }
    [[nodiscard]] constexpr const BamlSpan<BamlAttrRecord>& Attrs() const noexcept { return attrsView; }
    [[nodiscard]] constexpr const BamlSpan<BamlFloat4>& Float4s() const noexcept { return float4View; }
    [[nodiscard]] constexpr const BamlSpan<BamlBindingRecord>& Bindings() const noexcept { return bindingsView; }
    [[nodiscard]] constexpr const BamlSpan<std::uint32_t>& StringOffsets() const noexcept { return stringOffsetsView; }
    [[nodiscard]] constexpr const BamlSpan<char>& StringArena() const noexcept { return stringArenaView; }

    [[nodiscard]] constexpr bool IsZeroCopy() const noexcept { return isZeroCopy; }
    [[nodiscard]] constexpr std::size_t MappedBytes() const noexcept { return mappedBytes; }
    [[nodiscard]] bool Empty() const noexcept { return nodesView.empty(); }

    [[nodiscard]] std::size_t StringCount() const noexcept {
        return stringOffsetsView.empty() ? 0u : (stringOffsetsView.size() - 1u);
    }

    [[nodiscard]] std::string_view GetString(std::uint32_t strId) const noexcept {
        const std::uint32_t* offs = isZeroCopy ? stringOffsetsView.data() : stringOffsets.data();
        const std::size_t offsSize = isZeroCopy ? stringOffsetsView.size() : stringOffsets.size();
        const char* arena = isZeroCopy ? stringArenaView.data() : stringArena.data();
        const std::size_t arenaSize = isZeroCopy ? stringArenaView.size() : stringArena.size();
        if (strId == 0u || strId + 1u >= offsSize) {
            return {};
        }
        const std::uint32_t beg = offs[strId];
        const std::uint32_t end = offs[strId + 1u];
        if (end <= beg || end > arenaSize) {
            return {};
        }
        return std::string_view(arena + beg, end - beg);
    }

    // Exact resident heap payload size in bytes across all flat tables (0 for zero-copy .rodata / mmap views).
    [[nodiscard]] std::size_t ResidentBytes() const noexcept {
        if (isZeroCopy) {
            return 0u;
        }
        return nodes.capacity() * sizeof(BamlNodeRecord) +
               attrs.capacity() * sizeof(BamlAttrRecord) +
               float4Pool.capacity() * sizeof(BamlFloat4) +
               bindings.capacity() * sizeof(BamlBindingRecord) +
               stringOffsets.capacity() * sizeof(std::uint32_t) +
               stringArena.capacity();
    }

    // Exact compact serialized byte size (including 16-byte pre-resolved WellKnownIds header extension).
    [[nodiscard]] std::size_t CompactPayloadBytes(bool includeWellKnownIds = true) const noexcept {
        return sizeof(AeroBamlFileHeader) +
               (includeWellKnownIds ? sizeof(AeroBamlWellKnownIds) : 0u) +
               nodesView.size() * sizeof(BamlNodeRecord) +
               attrsView.size() * sizeof(BamlAttrRecord) +
               float4View.size() * sizeof(BamlFloat4) +
               bindingsView.size() * sizeof(BamlBindingRecord) +
               stringOffsetsView.size() * sizeof(std::uint32_t) +
               stringArenaView.size();
    }

    [[nodiscard]] std::int32_t FindAttrValId(std::uint32_t nodeIdx, std::string_view attrName) const noexcept;
    [[nodiscard]] std::int32_t GetKeyValId(std::uint32_t nodeIdx) const noexcept;
    [[nodiscard]] std::int32_t GetNameValId(std::uint32_t nodeIdx) const noexcept;
};

// Streaming single-pass XML pull parser -> compact AeroBamlModule instruction stream.
// Uses only O(depth) open-element stack; allocates zero intermediate XML DOM nodes.
[[nodiscard]] bool CompileXmlToBaml(
    std::string_view xmlText,
    AeroBamlModule& outModule);

// Slices a subtree [rootNodeIdx .. nodes[rootNodeIdx].subtreeEnd) into a minimal,
// self-contained AeroBamlModule (remapping only referenced strings, float4s, and bindings)
// so large transient streams can be released immediately while keeping templates tiny.
[[nodiscard]] bool ExtractBamlSubtree(
    const AeroBamlModule& srcModule,
    std::uint32_t rootNodeIdx,
    AeroBamlModule& outSubtreeModule);

// Binary ABML v1 wire format serialization / deserialization (zero XML parsing).
void SerializeBaml(
    const AeroBamlModule& module,
    std::vector<std::uint8_t>& outBytes,
    std::uint32_t extraFlags = 0u);

[[nodiscard]] bool DeserializeBaml(
    const std::uint8_t* data,
    std::size_t size,
    AeroBamlModule& outModule);

// Mounts a 4-byte-aligned ABML binary image in-place with zero table allocations or copies
// (ResidentBytes() == 0). Ideal for DLL .aerors sections and OS memory-mapped ARPK / ABML files.
[[nodiscard]] bool MountZeroCopyBaml(
    const std::uint8_t* data,
    std::size_t size,
    AeroBamlModule& outModule,
    std::shared_ptr<const void> backingPin = nullptr,
    bool forceChecksumVerify = false);

[[nodiscard]] inline bool HasAeroBamlMagic(const void* data, std::size_t size) noexcept {
    if (data == nullptr || size < sizeof(AeroBamlFileHeader)) {
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::uint32_t magic =
        static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8u) |
        (static_cast<std::uint32_t>(bytes[2]) << 16u) |
        (static_cast<std::uint32_t>(bytes[3]) << 24u);
    return magic == kAeroBamlMagic;
}

} // namespace aero
