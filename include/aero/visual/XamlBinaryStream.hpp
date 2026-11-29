#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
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

struct AeroBamlModule {
    std::vector<BamlNodeRecord> nodes;
    std::vector<BamlAttrRecord> attrs;
    std::vector<BamlFloat4> float4Pool;
    std::vector<BamlBindingRecord> bindings;
    std::vector<std::uint32_t> stringOffsets; // size == stringCount + 1; ID 0 is ""
    std::vector<char> stringArena;

    // Pre-resolved well-known string IDs (0 if absent in this module)
    std::uint32_t strIdXKey = 0u;
    std::uint32_t strIdKey = 0u;
    std::uint32_t strIdXName = 0u;
    std::uint32_t strIdName = 0u;

    void Clear() noexcept;
    void ShrinkToFit();

    [[nodiscard]] bool Empty() const noexcept { return nodes.empty(); }

    [[nodiscard]] std::size_t StringCount() const noexcept {
        return stringOffsets.empty() ? 0u : (stringOffsets.size() - 1u);
    }

    [[nodiscard]] std::string_view GetString(std::uint32_t strId) const noexcept {
        if (strId == 0u || strId + 1u >= stringOffsets.size()) {
            return {};
        }
        const std::uint32_t beg = stringOffsets[strId];
        const std::uint32_t end = stringOffsets[strId + 1u];
        if (end <= beg || end > stringArena.size()) {
            return {};
        }
        return std::string_view(stringArena.data() + beg, end - beg);
    }

    // Exact resident heap payload size in bytes across all flat tables.
    [[nodiscard]] std::size_t ResidentBytes() const noexcept {
        return nodes.capacity() * sizeof(BamlNodeRecord) +
               attrs.capacity() * sizeof(BamlAttrRecord) +
               float4Pool.capacity() * sizeof(BamlFloat4) +
               bindings.capacity() * sizeof(BamlBindingRecord) +
               stringOffsets.capacity() * sizeof(std::uint32_t) +
               stringArena.capacity();
    }

    // Exact compact serialized byte size (excluding vector slack).
    [[nodiscard]] std::size_t CompactPayloadBytes() const noexcept {
        return sizeof(AeroBamlFileHeader) +
               nodes.size() * sizeof(BamlNodeRecord) +
               attrs.size() * sizeof(BamlAttrRecord) +
               float4Pool.size() * sizeof(BamlFloat4) +
               bindings.size() * sizeof(BamlBindingRecord) +
               stringOffsets.size() * sizeof(std::uint32_t) +
               stringArena.size();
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
    std::vector<std::uint8_t>& outBytes);

[[nodiscard]] bool DeserializeBaml(
    const std::uint8_t* data,
    std::size_t size,
    AeroBamlModule& outModule);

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
