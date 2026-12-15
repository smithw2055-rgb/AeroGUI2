#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <vector>

namespace aero::motion {

// ============================================================================
// C++17 Zero-Overhead ConstSpan<T> (Zero RTTI, Zero Allocation)
// ============================================================================

template <typename T>
class ConstSpan {
public:
    using value_type = T;
    using pointer = const T*;
    using const_pointer = const T*;
    using reference = const T&;
    using const_reference = const T&;
    using size_type = std::size_t;

    constexpr ConstSpan() noexcept = default;
    constexpr ConstSpan(const T* ptr, std::size_t count) noexcept
        : data_(ptr), size_(count) {}

    [[nodiscard]] constexpr const T* data() const noexcept { return data_; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0u; }
    [[nodiscard]] constexpr const T& operator[](std::size_t idx) const noexcept { return data_[idx]; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return data_; }
    [[nodiscard]] constexpr const T* end() const noexcept { return data_ + size_; }

    [[nodiscard]] constexpr ConstSpan<T> subspan(std::size_t offset, std::size_t count) const noexcept {
        if (offset >= size_) {
            return {};
        }
        const std::size_t avail = size_ - offset;
        return ConstSpan<T>(data_ + offset, count < avail ? count : avail);
    }

private:
    const T* data_ = nullptr;
    std::size_t size_ = 0u;
};

// ============================================================================
// Common Flat POD Primitives & Hashing
// ============================================================================

inline constexpr std::uint32_t kMotionInvalidIndex = 0xFFFFFFFFu;

[[nodiscard]] constexpr std::uint64_t HashMotionName64(std::string_view text) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (const char ch : text) {
        h ^= static_cast<std::uint64_t>(static_cast<std::uint8_t>(ch));
        h *= 1099511628211ULL;
    }
    return h;
}

[[nodiscard]] constexpr std::uint32_t MakeFourCC(char a, char b, char c, char d) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24u);
}

struct Range32 {
    std::uint32_t offset = 0u;
    std::uint32_t count = 0u;
};
static_assert(sizeof(Range32) == 8u && std::is_trivially_copyable_v<Range32>);

struct StrRef32 {
    std::uint32_t byteOffset = 0u;
    std::uint32_t byteLen = 0u;
    std::uint64_t nameHash64 = 0u;
};
static_assert(sizeof(StrRef32) == 16u && std::is_trivially_copyable_v<StrRef32>);

struct MotionMat2D {
    float m00 = 1.0f;
    float m01 = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float tx = 0.0f;
    float ty = 0.0f;
};
static_assert(sizeof(MotionMat2D) == 24u && std::is_trivially_copyable_v<MotionMat2D>);

// ============================================================================
// AMOB v1 Container Header & Section Directory (64-Byte Aligned Zero-Copy)
// ============================================================================

inline constexpr std::uint32_t kAmobMagic = MakeFourCC('A', 'M', 'O', 'B');
inline constexpr std::uint32_t kAmobVersion = 1u;
inline constexpr std::size_t kAmobAlignment = 64u;

enum AmobSectionFlags : std::uint32_t {
    AmobSectionFlag_Required = 0u,
    AmobSectionFlag_Optional = 1u << 0u, // Skippable Extension section
};

// Core Section Tags (M1 Frozen)
inline constexpr std::uint32_t kSecTagSTRP = MakeFourCC('S', 'T', 'R', 'P'); // UTF-8 String Pool
inline constexpr std::uint32_t kSecTagARTB = MakeFourCC('A', 'R', 'T', 'B'); // MotionArtboardDef
inline constexpr std::uint32_t kSecTagNODE = MakeFourCC('N', 'O', 'D', 'E'); // MotionNodeDef
inline constexpr std::uint32_t kSecTagPATH = MakeFourCC('P', 'A', 'T', 'H'); // MotionPathDef
inline constexpr std::uint32_t kSecTagPVTX = MakeFourCC('P', 'V', 'T', 'X'); // MotionPathVertexDef
inline constexpr std::uint32_t kSecTagPSKN = MakeFourCC('P', 'S', 'K', 'N'); // MotionSkinBoneDef
inline constexpr std::uint32_t kSecTagCLPR = MakeFourCC('C', 'L', 'P', 'R'); // MotionClipRefDef
inline constexpr std::uint32_t kSecTagPNT  = MakeFourCC('P', 'N', 'T', ' '); // MotionPaintDef
inline constexpr std::uint32_t kSecTagPSTP = MakeFourCC('P', 'S', 'T', 'P'); // MotionPaintStopDef
inline constexpr std::uint32_t kSecTagPTRM = MakeFourCC('P', 'T', 'R', 'M'); // MotionPaintTrimDef
inline constexpr std::uint32_t kSecTagCLIP = MakeFourCC('C', 'L', 'I', 'P'); // MotionClipDef
inline constexpr std::uint32_t kSecTagTRK  = MakeFourCC('T', 'R', 'K', ' '); // MotionTrackDef
inline constexpr std::uint32_t kSecTagKFRM = MakeFourCC('K', 'F', 'R', 'M'); // MotionKeyFrameDef
inline constexpr std::uint32_t kSecTagEVNT = MakeFourCC('E', 'V', 'N', 'T'); // MotionEventKeyDef
inline constexpr std::uint32_t kSecTagSM   = MakeFourCC('S', 'M', ' ', ' '); // MotionStateMachineDef
inline constexpr std::uint32_t kSecTagSMIN = MakeFourCC('S', 'M', 'I', 'N'); // MotionSmInputDef
inline constexpr std::uint32_t kSecTagSMLY = MakeFourCC('S', 'M', 'L', 'Y'); // MotionSmLayerDef
inline constexpr std::uint32_t kSecTagSMST = MakeFourCC('S', 'M', 'S', 'T'); // MotionSmStateDef
inline constexpr std::uint32_t kSecTagSMTR = MakeFourCC('S', 'M', 'T', 'R'); // MotionSmTransitionDef
inline constexpr std::uint32_t kSecTagSMCD = MakeFourCC('S', 'M', 'C', 'D'); // MotionSmConditionDef
inline constexpr std::uint32_t kSecTagSMBL = MakeFourCC('S', 'M', 'B', 'L'); // MotionSmBlendEntryDef
inline constexpr std::uint32_t kSecTagU32I = MakeFourCC('U', '3', '2', 'I'); // Flat uint32 index pool (renderOrder, children, etc.)

// Skippable Extension Section Tags (Phased Activation)
inline constexpr std::uint32_t kSecTagMESH = MakeFourCC('M', 'E', 'S', 'H'); // MotionMeshDef
inline constexpr std::uint32_t kSecTagMVTX = MakeFourCC('M', 'V', 'T', 'X'); // MotionMeshVertexDef
inline constexpr std::uint32_t kSecTagMIDX = MakeFourCC('M', 'I', 'D', 'X'); // uint16_t triangle index pool
inline constexpr std::uint32_t kSecTagSLOT = MakeFourCC('S', 'L', 'O', 'T'); // MotionSlotDef
inline constexpr std::uint32_t kSecTagCLDR = MakeFourCC('C', 'L', 'D', 'R'); // MotionColliderDef
inline constexpr std::uint32_t kSecTagCNST = MakeFourCC('C', 'N', 'S', 'T'); // MotionConstraintDef
inline constexpr std::uint32_t kSecTagPHYS = MakeFourCC('P', 'H', 'Y', 'S'); // MotionPhysicsDef
inline constexpr std::uint32_t kSecTagLSTN = MakeFourCC('L', 'S', 'T', 'N'); // MotionListenerDef
inline constexpr std::uint32_t kSecTagTEXT = MakeFourCC('T', 'E', 'X', 'T'); // Optional editable text records
inline constexpr std::uint32_t kSecTagTXTP = MakeFourCC('T', 'X', 'T', 'P'); // Optional text path references
inline constexpr std::uint32_t kSecTagVM   = MakeFourCC('V', 'M', ' ', ' '); // MotionViewModelDef
inline constexpr std::uint32_t kSecTagVMFD = MakeFourCC('V', 'M', 'F', 'D'); // MotionViewModelFieldDef
inline constexpr std::uint32_t kSecTagBIND = MakeFourCC('B', 'I', 'N', 'D'); // MotionBindingDef
inline constexpr std::uint32_t kSecTagSPRT = MakeFourCC('S', 'P', 'R', 'T'); // MotionSpriteFrameDef
inline constexpr std::uint32_t kSecTagCLPG = MakeFourCC('C', 'L', 'P', 'G'); // MotionClipGroupDef

struct alignas(8) AmobHeader {
    std::uint32_t magic = kAmobMagic;
    std::uint32_t version = kAmobVersion;
    std::uint32_t flags = 0u;
    std::uint32_t headerChecksum32 = 0u;
    std::uint64_t irLayoutHash64 = 0u;
    std::uint64_t schemaHash64 = 0u;
    std::uint32_t coreSectionCount = 0u;
    std::uint32_t extSectionCount = 0u;
    std::uint64_t sectionDirOffset = 64u;
    std::uint64_t payloadArenaOffset = 64u; // Strictly 64-byte aligned
    std::uint64_t totalByteSize = 64u;
};
static_assert(sizeof(AmobHeader) == 64u && std::is_trivially_copyable_v<AmobHeader>);

struct alignas(8) AmobSectionEntry {
    std::uint32_t tag = 0u;
    std::uint32_t flags = AmobSectionFlag_Required;
    std::uint64_t payloadOffset = 0u; // Strictly 64-byte aligned relative to start of AMOB
    std::uint32_t byteSize = 0u;
    std::uint32_t elementCount = 0u;
};
static_assert(sizeof(AmobSectionEntry) == 24u && std::is_trivially_copyable_v<AmobSectionEntry>);

// ============================================================================
// Core POD Definitions (All Trivially Copyable, Zero Pointers / Zero Heap)
// ============================================================================

enum class MotionNodeKind : std::uint8_t {
    Group = 0u,
    Bone = 1u,
    Shape = 2u,
    ImageMesh = 3u,
    Slot = 4u,
    Hitbox = 5u,
    Socket = 6u,
    NestedArtboard = 7u,
    UiTargetRef = 8u, // Symbolic reference to an external XAML VisualNode by x:Name
};

enum class MotionPathKind : std::uint8_t {
    Points = 0u,
    Rectangle = 1u,
    Ellipse = 2u,
    Polygon = 3u,
    Star = 4u,
};

enum class MotionPaintStyle : std::uint8_t {
    None = 0u,
    Solid = 1u,
    LinearGradient = 2u,
    RadialGradient = 3u,
    CustomShader = 4u,
};

enum class MotionLoopMode : std::uint8_t {
    OneShot = 0u,
    Loop = 1u,
    PingPong = 2u,
};

enum class MotionTrackValueKind : std::uint8_t {
    Float = 0u,
    ColorRgba = 1u,
    Uint32 = 2u,
    Bool = 3u,
    SpringFloat = 4u,
};

enum class MotionInterpKind : std::uint8_t {
    Linear = 0u,
    Hold = 1u,
    CubicBezier = 2u,
    WpfEasing = 3u,
    Spring = 4u,
};

enum class MotionSmInputKind : std::uint8_t {
    Number = 0u,
    Bool = 1u,
    Trigger = 2u,
};

enum class MotionSmStateKind : std::uint8_t {
    Entry = 0u,
    AnyState = 1u,
    Exit = 2u,
    Clip = 3u,
    Blend1D = 4u,
    BlendDirect = 5u,
    Joystick2D = 6u,
};

enum class MotionSmCondOp : std::uint8_t {
    Equal = 0u,
    NotEqual = 1u,
    LessOrEqual = 2u,
    GreaterOrEqual = 3u,
    Less = 4u,
    Greater = 5u,
    TriggerFired = 6u,
};

enum class MotionPropTarget : std::uint16_t {
    None = 0u,
    X = 1u,
    Y = 2u,
    RotationRad = 3u,
    ScaleX = 4u,
    ScaleY = 5u,
    SkewX = 6u,
    SkewY = 7u,
    Opacity = 8u,
    Width = 9u,
    Height = 10u,
    Hidden = 11u,
    BoneLength = 12u,
    FillColor = 13u,
    StrokeColor = 14u,
    StrokeWidth = 15u,
    PaintOpacity = 16u,
    TrimStart = 17u,
    TrimEnd = 18u,
    TrimOffset = 19u,
    CornerRadius = 20u,
    EffectRadius = 21u,
    EffectOpacity = 22u,
    CustomScalar0 = 23u,
    CustomScalar1 = 24u,
    CustomScalar2 = 25u,
    CustomScalar3 = 26u,
    BgColor = 27u,
    FgColor = 28u,
    BorderColor = 29u,
    Rot3DX = 30u,
    Rot3DY = 31u,
    Rot3DZ = 32u,
    Trans3DX = 33u,
    Trans3DY = 34u,
    Trans3DZ = 35u,
    StopColor = 36u,
    StopOffset = 37u,
    VertexX = 38u,
    VertexY = 39u,
    SlotAttachment = 40u,
    ConstraintStrength = 41u,
    DynamicExprRef = 42u, // Runtime-evaluated binding keyframe (e.g. {Binding ActualHeight})
};

struct MotionArtboardDef {
    StrRef32 name{};
    float width = 500.0f;
    float height = 500.0f;
    float originX = 0.0f;
    float originY = 0.0f;
    Range32 nodesRange{};
    Range32 renderOrderRange{}; // Indices into u32IndexPool (local node indices)
    Range32 bgPaintsRange{};
    Range32 clipsRange{};
    Range32 stateMachinesRange{};
    std::uint32_t defaultStateMachineIdx = kMotionInvalidIndex;
    std::uint32_t defaultClipIdx = kMotionInvalidIndex;
};
static_assert(std::is_trivially_copyable_v<MotionArtboardDef>);

struct MotionNodeDef {
    StrRef32 name{};
    MotionNodeKind kind = MotionNodeKind::Group;
    std::uint8_t hidden = 0u;
    std::uint8_t hasClipInAncestors = 0u;
    std::uint8_t blendMode = 0u;
    std::uint32_t parentNodeIdx = kMotionInvalidIndex;
    std::uint32_t targetArtboardIdx = kMotionInvalidIndex; // For NestedArtboard
    std::uint32_t sourceObjectId = 0u;                     // Original Rive/Editor object id
    float x = 0.0f;
    float y = 0.0f;
    float rotationRad = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float opacity = 1.0f;
    float boneLength = 0.0f;
    float featherPx = 0.0f;
    Range32 pathsRange{};
    Range32 paintsRange{};
    Range32 clipsRange{};
    Range32 childrenRange{}; // Indices into u32IndexPool
};
static_assert(std::is_trivially_copyable_v<MotionNodeDef>);

struct MotionPathVertexDef {
    float x = 0.0f;
    float y = 0.0f;
    float inX = 0.0f;
    float inY = 0.0f;
    float outX = 0.0f;
    float outY = 0.0f;
    std::uint32_t vertexFlags = 0u; // Bit 0 = cubicMirrored, Bit 1 = cubicAsymmetric, Bit 2 = cubicDetached, Bit 3 = hasSkinWeights
    std::uint32_t boneIndicesPacked = 0u;
    std::uint32_t boneWeightsPacked = 0u;
    std::uint32_t inBoneIndicesPacked = 0u;
    std::uint32_t inBoneWeightsPacked = 0u;
    std::uint32_t outBoneIndicesPacked = 0u;
    std::uint32_t outBoneWeightsPacked = 0u;
    std::uint32_t sourceObjectId = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPathVertexDef>);

struct MotionSkinBoneDef {
    std::uint32_t boneNodeIdx = kMotionInvalidIndex;
    std::uint32_t pad0 = 0u;
    MotionMat2D invBindMulSkinBind{};
};
static_assert(std::is_trivially_copyable_v<MotionSkinBoneDef>);

struct MotionPathDef {
    MotionPathKind kind = MotionPathKind::Points;
    std::uint8_t closed = 1u;
    std::uint8_t linkedCorners = 1u;
    std::uint8_t pad0 = 0u;
    float width = 0.0f;
    float height = 0.0f;
    float originX = 0.5f;
    float originY = 0.5f;
    float radiusTL = 0.0f;
    float radiusTR = 0.0f;
    float radiusBR = 0.0f;
    float radiusBL = 0.0f;
    Range32 verticesRange{};
    Range32 skinBonesRange{};
    std::uint32_t sourceObjectId = 0u;
    std::uint32_t pad1 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPathDef>);

enum class MotionMaskMode : std::uint16_t { Geometric=0u, Alpha=1u, Luminance=2u };

struct MotionClipRefDef {
    std::uint32_t sourceNodeIdx = kMotionInvalidIndex;
    std::uint8_t enabled = 1u;
    std::uint8_t evenOdd = 0u;
    MotionMaskMode maskMode = MotionMaskMode::Geometric;
};
static_assert(std::is_trivially_copyable_v<MotionClipRefDef>);

struct MotionPaintStopDef {
    float position = 0.0f;
    std::uint32_t argb = 0xFFFFFFFFu;
    std::uint32_t sourceObjectId = 0u;
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPaintStopDef>);

struct MotionPaintTrimDef {
    float start = 0.0f;
    float end = 1.0f;
    float offset = 0.0f;
    std::uint32_t mode = 1u; // 1=Sequential, 2=Synced
    std::uint32_t sourceObjectId = 0u;
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPaintTrimDef>);

struct MotionPaintDef {
    MotionPaintStyle style = MotionPaintStyle::None;
    std::uint8_t enabled = 1u;
    std::uint8_t isStroke = 0u;
    std::uint8_t evenOdd = 0u;
    std::uint8_t transformAffectsStroke = 1u;
    std::uint8_t strokeCap = 0u;
    std::uint8_t strokeJoin = 0u;
    std::uint8_t blendMode = 0u;
    std::uint32_t solidArgb = 0xFFFFFFFFu;
    float strokeThickness = 1.0f;
    float gradX0 = 0.0f;
    float gradY0 = 0.0f;
    float gradX1 = 0.0f;
    float gradY1 = 0.0f;
    float opacity = 1.0f;
    float featherPx = 0.0f;
    Range32 stopsRange{};
    Range32 trimsRange{};
    StrRef32 customShaderUri{};
    std::uint32_t sourceObjectId = 0u;
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPaintDef>);

struct MotionClipDef {
    StrRef32 name{};
    float fps = 60.0f;
    float speed = 1.0f;
    float workStartSec = 0.0f;
    float workEndSec = 1.0f;
    float durationSec = 1.0f;
    MotionLoopMode loopMode = MotionLoopMode::OneShot;
    std::uint8_t autoReverse = 0u;
    std::uint16_t pad0 = 0u;
    Range32 tracksRange{};
    Range32 eventsRange{};
};
static_assert(std::is_trivially_copyable_v<MotionClipDef>);

struct MotionTrackDef {
    std::uint32_t targetNodeIdx = kMotionInvalidIndex;
    MotionPropTarget propTarget = MotionPropTarget::None;
    MotionTrackValueKind valueKind = MotionTrackValueKind::Float;
    std::uint8_t subIndex = 0u; // e.g. GradientStop index or Paint index
    std::uint32_t flags = 0u;   // Bit 0 = fillBehaviorStop
    float springStiffness = 320.0f;
    float springDamping = 28.0f;
    float springMass = 1.0f;
    Range32 keyFramesRange{};
    StrRef32 targetPathOverride{}; // Optional XAML target x:Name / property path fallback
};
static_assert(std::is_trivially_copyable_v<MotionTrackDef>);

struct MotionKeyFrameDef {
    float timeSec = 0.0f;
    float scalarValue = 0.0f;
    std::uint32_t rgbaOrU32 = 0u;
    MotionInterpKind interpKind = MotionInterpKind::Linear;
    std::uint8_t wpfEaseKind = 0u;
    std::uint8_t wpfEaseMode = 0u;
    std::uint8_t easeParamMask = 0u;
    float p0 = 0.42f; // Cubic x1 or WPF easeParam0
    float p1 = 0.00f; // Cubic y1 or WPF easeParam1
    float p2 = 0.58f; // Cubic x2
    float p3 = 1.00f; // Cubic y2
};
static_assert(std::is_trivially_copyable_v<MotionKeyFrameDef>);

struct MotionEventKeyDef {
    StrRef32 name{};
    float timeSec = 0.0f;
    std::int32_t eventId = 0;
    std::int32_t intArg = 0;
    float floatArg = 0.0f;
    StrRef32 stringArg{};
};
static_assert(std::is_trivially_copyable_v<MotionEventKeyDef>);

struct MotionSmInputDef {
    StrRef32 name{};
    MotionSmInputKind kind = MotionSmInputKind::Number;
    std::uint8_t pad0 = 0u;
    std::uint16_t pad1 = 0u;
    float defaultValue = 0.0f;
};
static_assert(std::is_trivially_copyable_v<MotionSmInputDef>);

struct MotionSmConditionDef {
    std::uint32_t inputIdx = 0u;
    MotionSmCondOp op = MotionSmCondOp::Equal;
    std::uint8_t pad0 = 0u;
    std::uint16_t pad1 = 0u;
    float threshold = 0.0f;
};
static_assert(std::is_trivially_copyable_v<MotionSmConditionDef>);

struct MotionSmTransitionDef {
    std::uint32_t toStateIdx = kMotionInvalidIndex;
    float durationSec = 0.0f;
    float exitTime = 0.0f;
    std::uint32_t flags = 0u; // Bit 0 = hasExitTime, Bit 1 = exitTimeRelative, Bit 2 = interruptible
    MotionInterpKind easeKind = MotionInterpKind::Linear;
    std::uint8_t wpfEaseKind = 0u;
    std::uint8_t wpfEaseMode = 0u;
    std::uint8_t pad0 = 0u;
    Range32 conditionsRange{};
};
static_assert(std::is_trivially_copyable_v<MotionSmTransitionDef>);

struct MotionSmBlendEntryDef {
    std::uint32_t clipIdx = kMotionInvalidIndex;
    std::uint32_t inputIdx = kMotionInvalidIndex; // For DirectBlend
    float thresholdX = 0.0f;                      // For Blend1D / Joystick2D X
    float thresholdY = 0.0f;                      // For Joystick2D Y
};
static_assert(std::is_trivially_copyable_v<MotionSmBlendEntryDef>);

struct MotionSmStateDef {
    StrRef32 name{};
    MotionSmStateKind kind = MotionSmStateKind::Clip;
    std::uint8_t pad0 = 0u;
    std::uint16_t pad1 = 0u;
    std::uint32_t clipIdx = kMotionInvalidIndex;
    std::uint32_t blendInputIdx = kMotionInvalidIndex;
    std::uint32_t blendInputYIdx = kMotionInvalidIndex;
    Range32 blendEntriesRange{};
    Range32 transitionsRange{};
};
static_assert(std::is_trivially_copyable_v<MotionSmStateDef>);

struct MotionSmLayerDef {
    StrRef32 name{};
    std::uint32_t entryStateIdx = 0u;
    std::uint32_t anyStateIdx = kMotionInvalidIndex;
    float defaultWeight = 1.0f;
    std::uint32_t flags = 0u; // Bit 0 = additive
    Range32 statesRange{};
};
static_assert(std::is_trivially_copyable_v<MotionSmLayerDef>);

struct MotionStateMachineDef {
    StrRef32 name{};
    Range32 inputsRange{};
    Range32 layersRange{};
};
static_assert(std::is_trivially_copyable_v<MotionStateMachineDef>);

// ============================================================================
// Extension POD Definitions (Skippable Optional Chunks, Phased Activation)
// ============================================================================

struct alignas(16) MotionMeshVertexDef {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    std::uint16_t boneIdx[4] = {0u, 0u, 0u, 0u};
    std::uint8_t boneWeight[4] = {255u, 0u, 0u, 0u};
    std::uint32_t pad0 = 0u;
};
static_assert(sizeof(MotionMeshVertexDef) == 32u && alignof(MotionMeshVertexDef) == 16u &&
              std::is_trivially_copyable_v<MotionMeshVertexDef>);

struct MotionMeshDef {
    StrRef32 imageAssetUri{};
    std::uint32_t ownerNodeIdx = kMotionInvalidIndex;
    std::uint32_t flags = 0u;
    Range32 verticesRange{};
    Range32 indicesRange{}; // uint16_t indices into MIDX
    Range32 skinBonesRange{};
};
static_assert(std::is_trivially_copyable_v<MotionMeshDef>);

struct MotionSlotDef {
    StrRef32 name{};
    std::uint32_t anchorNodeIdx = kMotionInvalidIndex;
    std::uint32_t defaultAttachmentIdx = kMotionInvalidIndex;
    std::uint32_t flags = 0u; // Bit 0 = followPositionOnly
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionSlotDef>);

enum class MotionColliderShape : std::uint8_t {
    Aabb = 0u,
    Obb = 1u,
    Circle = 2u,
    Capsule = 3u,
};

struct MotionColliderDef {
    StrRef32 name{};
    std::uint32_t boneNodeIdx = kMotionInvalidIndex;
    MotionColliderShape shape = MotionColliderShape::Obb;
    std::uint8_t role = 0u; // 0=Hitbox, 1=Hurtbox, 2=Trigger
    std::uint16_t layerMask = 1u;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float halfW = 16.0f;
    float halfH = 16.0f;
    float rotationRad = 0.0f;
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionColliderDef>);

enum class MotionConstraintKind : std::uint8_t {
    Translation = 0u,
    Rotation = 1u,
    Scale = 2u,
    Distance = 3u,
    IkTwoBone = 4u,
    FollowPath = 5u,
    LookAt = 6u,
};

struct MotionConstraintDef {
    MotionConstraintKind kind = MotionConstraintKind::Translation;
    std::uint8_t srcSpace = 0u;
    std::uint8_t dstSpace = 0u;
    std::uint8_t flags = 0u; // Bit 0=offset, Bit 1=copyX, Bit 2=copyY, Bit 3=invertBend
    std::uint32_t ownerNodeIdx = kMotionInvalidIndex;
    std::uint32_t targetNodeIdx = kMotionInvalidIndex;
    std::uint32_t auxNodeIdx = kMotionInvalidIndex;
    float strength = 1.0f;
    float copyFactorX = 1.0f;
    float copyFactorY = 1.0f;
    float minVal = 0.0f;
    float maxVal = 0.0f;
};
static_assert(std::is_trivially_copyable_v<MotionConstraintDef>);

struct MotionPhysicsDef {
    std::uint32_t targetNodeIdx = kMotionInvalidIndex;
    std::uint32_t flags = 0u;
    float inertia = 0.5f;
    float strength = 120.0f;
    float damping = 0.85f;
    float gravity = 0.0f;
    float wind = 0.0f;
    float energySnapEps = 0.001f;
    float maxSettleSec = 5.0f;
    std::uint32_t pad0 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionPhysicsDef>);

struct MotionTextDef {
    std::uint32_t ownerNodeIdx = kMotionInvalidIndex; // Document-global node
    std::uint32_t pad0 = 0u;
    StrRef32 text{};
    StrRef32 fontFamily{};
    float fontSize = 16.0f; // Artboard units; owner origin is the first baseline
    std::uint32_t argb = 0xFF000000u;
    std::uint16_t fontWeight = 400u;
    std::uint8_t anchor = 0u; // Start / Middle / End
    std::uint8_t italic = 0u;
    std::uint8_t origin = 0u; // First baseline / line top
    std::uint8_t reserved[3]{};
};
static_assert(std::is_trivially_copyable_v<MotionTextDef>);
static_assert(sizeof(MotionTextDef)==56u);

struct MotionTextPathDef {
    std::uint32_t ownerNodeIdx=kMotionInvalidIndex;
    std::uint32_t pathNodeIdx=kMotionInvalidIndex;
    std::uint32_t pathIndex=0u;
    float startOffset=0.0f;
    std::uint8_t offsetIsPercent=0u; // 0=artboard units, 1=normalized 0..1 fraction of path length
    std::uint8_t side=0u; // 0=authored guide, 1=reversed guide (offset starts at the original end).
    std::uint8_t reserved[2]{};
};
static_assert(std::is_trivially_copyable_v<MotionTextPathDef>);
static_assert(sizeof(MotionTextPathDef)==20u);
struct MotionListenerDef {
    StrRef32 name{};
    std::uint32_t targetNodeIdx = kMotionInvalidIndex;
    std::uint32_t stateMachineIdx = 0u;
    std::uint32_t inputIdx = kMotionInvalidIndex;
    std::uint8_t eventType = 0u; // 0=PointerEnter, 1=PointerExit, 2=PointerDown, 3=PointerUp, 4=PointerMove, 5=Click
    std::uint8_t actionType = 0u; // 0=SetNumber, 1=SetBool, 2=FireTrigger, 3=AlignTarget
    std::uint16_t pad0 = 0u;
    float value = 0.0f;
    std::uint32_t pad1 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionListenerDef>);

struct MotionViewModelFieldDef {
    StrRef32 name{};
    std::uint8_t fieldKind = 0u; // 0=Float, 1=Int, 2=Bool, 3=Color, 4=String, 5=Trigger, 6=Enum
    std::uint8_t pad0 = 0u;
    std::uint16_t pad1 = 0u;
    float defaultFloat = 0.0f;
    std::uint32_t defaultU32 = 0u;
    std::uint32_t pad2 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionViewModelFieldDef>);

struct MotionViewModelDef {
    StrRef32 name{};
    Range32 fieldsRange{};
};
static_assert(std::is_trivially_copyable_v<MotionViewModelDef>);

struct MotionBindingDef {
    std::uint32_t viewModelIdx = 0u;
    std::uint32_t fieldIdx = 0u;
    std::uint32_t targetNodeOrSmIdx = kMotionInvalidIndex;
    std::uint16_t targetPropOrInput = 0u;
    std::uint8_t targetDomain = 0u; // 0=NodeProp, 1=SmInput, 2=EcsColumn
    std::uint8_t flags = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionBindingDef>);

// Unified 2D Sprite-Sheet Frame Reference (resolves texture + .png.import slice)
struct MotionSpriteFrameDef {
    StrRef32 textureUri{};
    StrRef32 sliceName{};
    std::uint32_t ownerNodeIdx = kMotionInvalidIndex;
    float pivotX = 0.5f;
    float pivotY = 0.5f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    std::uint8_t flipFlags = 0u; // Bit 0 = flipX, Bit 1 = flipY
    std::uint8_t pad0 = 0u;
    std::uint16_t pad1 = 0u;
};
static_assert(std::is_trivially_copyable_v<MotionSpriteFrameDef>);

// Action Group metadata per MotionClipDef (optional forward-compatible section)
struct MotionClipGroupDef {
    std::uint32_t clipIdx = 0u;
    std::uint32_t flags = 0u;
    StrRef32 groupName{};
};
static_assert(std::is_trivially_copyable_v<MotionClipGroupDef>);

// ============================================================================
// Deterministic Compile-Time ABI / Layout Hash (Prevents Zero-Copy Drift)
// ============================================================================

[[nodiscard]] constexpr std::uint64_t ComputeMotionIrLayoutHash64() noexcept {
    std::uint64_t h = 0x414D4F425631ULL; // "AMOBV1"
    auto mix = [&](std::size_t sz, std::size_t al) noexcept {
        h ^= static_cast<std::uint64_t>(sz) + 0x9E3779B97F4A7C15ULL + (h << 6u) + (h >> 2u);
        h ^= static_cast<std::uint64_t>(al) + 0x9E3779B97F4A7C15ULL + (h << 6u) + (h >> 2u);
    };
    mix(sizeof(AmobHeader), alignof(AmobHeader));
    mix(sizeof(AmobSectionEntry), alignof(AmobSectionEntry));
    mix(sizeof(MotionArtboardDef), alignof(MotionArtboardDef));
    mix(sizeof(MotionNodeDef), alignof(MotionNodeDef));
    mix(sizeof(MotionPathDef), alignof(MotionPathDef));
    mix(sizeof(MotionPathVertexDef), alignof(MotionPathVertexDef));
    mix(sizeof(MotionSkinBoneDef), alignof(MotionSkinBoneDef));
    mix(sizeof(MotionClipRefDef), alignof(MotionClipRefDef));
    mix(sizeof(MotionPaintDef), alignof(MotionPaintDef));
    mix(sizeof(MotionPaintStopDef), alignof(MotionPaintStopDef));
    mix(sizeof(MotionPaintTrimDef), alignof(MotionPaintTrimDef));
    mix(sizeof(MotionClipDef), alignof(MotionClipDef));
    mix(sizeof(MotionTrackDef), alignof(MotionTrackDef));
    mix(sizeof(MotionKeyFrameDef), alignof(MotionKeyFrameDef));
    mix(sizeof(MotionEventKeyDef), alignof(MotionEventKeyDef));
    mix(sizeof(MotionStateMachineDef), alignof(MotionStateMachineDef));
    mix(sizeof(MotionSmInputDef), alignof(MotionSmInputDef));
    mix(sizeof(MotionSmLayerDef), alignof(MotionSmLayerDef));
    mix(sizeof(MotionSmStateDef), alignof(MotionSmStateDef));
    mix(sizeof(MotionSmTransitionDef), alignof(MotionSmTransitionDef));
    mix(sizeof(MotionSmConditionDef), alignof(MotionSmConditionDef));
    mix(sizeof(MotionSmBlendEntryDef), alignof(MotionSmBlendEntryDef));
    mix(sizeof(MotionMeshDef), alignof(MotionMeshDef));
    mix(sizeof(MotionMeshVertexDef), alignof(MotionMeshVertexDef));
    mix(sizeof(MotionSlotDef), alignof(MotionSlotDef));
    mix(sizeof(MotionColliderDef), alignof(MotionColliderDef));
    mix(sizeof(MotionConstraintDef), alignof(MotionConstraintDef));
    mix(sizeof(MotionPhysicsDef), alignof(MotionPhysicsDef));
    mix(sizeof(MotionListenerDef), alignof(MotionListenerDef));
    mix(sizeof(MotionViewModelDef), alignof(MotionViewModelDef));
    mix(sizeof(MotionViewModelFieldDef), alignof(MotionViewModelFieldDef));
    mix(sizeof(MotionBindingDef), alignof(MotionBindingDef));
    return h;
}

// ============================================================================
// Read-Only Zero-Copy Document View & Aligned Owner
// ============================================================================

struct MotionDocumentView {
    std::uint64_t irLayoutHash64 = 0u;
    std::uint64_t schemaHash64 = 0u;
    std::uint32_t skippedOptionalSections = 0u;

    // Core Sections
    ConstSpan<char> stringPool;
    ConstSpan<std::uint32_t> u32Indices;
    ConstSpan<MotionArtboardDef> artboards;
    ConstSpan<MotionNodeDef> nodes;
    ConstSpan<MotionPathDef> paths;
    ConstSpan<MotionPathVertexDef> pathVertices;
    ConstSpan<MotionSkinBoneDef> skinBones;
    ConstSpan<MotionClipRefDef> clipRefs;
    ConstSpan<MotionPaintDef> paints;
    ConstSpan<MotionPaintStopDef> paintStops;
    ConstSpan<MotionPaintTrimDef> paintTrims;
    ConstSpan<MotionClipDef> clips;
    ConstSpan<MotionTrackDef> tracks;
    ConstSpan<MotionKeyFrameDef> keyFrames;
    ConstSpan<MotionEventKeyDef> eventKeys;
    ConstSpan<MotionStateMachineDef> stateMachines;
    ConstSpan<MotionSmInputDef> smInputs;
    ConstSpan<MotionSmLayerDef> smLayers;
    ConstSpan<MotionSmStateDef> smStates;
    ConstSpan<MotionSmTransitionDef> smTransitions;
    ConstSpan<MotionSmConditionDef> smConditions;
    ConstSpan<MotionSmBlendEntryDef> smBlendEntries;

    // Skippable Extension Sections
    ConstSpan<MotionMeshDef> meshes;
    ConstSpan<MotionMeshVertexDef> meshVertices;
    ConstSpan<std::uint16_t> meshIndices;
    ConstSpan<MotionSlotDef> slots;
    ConstSpan<MotionColliderDef> colliders;
    ConstSpan<MotionConstraintDef> constraints;
    ConstSpan<MotionPhysicsDef> physics;
    ConstSpan<MotionListenerDef> listeners;
    ConstSpan<MotionTextDef> texts;
    ConstSpan<MotionTextPathDef> textPaths;
    ConstSpan<MotionViewModelDef> viewModels;
    ConstSpan<MotionViewModelFieldDef> vmFields;
    ConstSpan<MotionBindingDef> bindings;
    ConstSpan<MotionSpriteFrameDef> spriteFrames;
    ConstSpan<MotionClipGroupDef> clipGroups;

    [[nodiscard]] std::string_view ResolveClipGroup(std::uint32_t clipIdx) const noexcept {
        for (const auto& cg : clipGroups) {
            if (cg.clipIdx == clipIdx) {
                return ResolveString(cg.groupName);
            }
        }
        return {};
    }

    [[nodiscard]] bool Valid() const noexcept {
        return irLayoutHash64 == ComputeMotionIrLayoutHash64() && !artboards.empty();
    }

    [[nodiscard]] std::string_view ResolveString(const StrRef32& ref) const noexcept {
        if (ref.byteLen == 0u ||
            static_cast<std::size_t>(ref.byteOffset) + static_cast<std::size_t>(ref.byteLen) > stringPool.size()) {
            return {};
        }
        return std::string_view(stringPool.data() + ref.byteOffset, ref.byteLen);
    }

    [[nodiscard]] std::int32_t FindSmInputIndexByHash(
        std::uint32_t smIdx,
        std::uint64_t nameHash64) const noexcept {
        if (smIdx >= stateMachines.size()) {
            return -1;
        }
        const Range32 r = stateMachines[smIdx].inputsRange;
        const auto inputs = smInputs.subspan(r.offset, r.count);
        for (std::size_t i = 0u; i < inputs.size(); ++i) {
            if (inputs[i].name.nameHash64 == nameHash64) {
                return static_cast<std::int32_t>(i);
            }
        }
        return -1;
    }
};

// Owns either a 64-byte aligned in-memory AMOB arena or wraps an external mmap view.
class MotionDocumentOwner final {
public:
    MotionDocumentOwner() = default;
    ~MotionDocumentOwner() = default;

    MotionDocumentOwner(const MotionDocumentOwner&) = delete;
    MotionDocumentOwner& operator=(const MotionDocumentOwner&) = delete;

    MotionDocumentOwner(MotionDocumentOwner&& other) noexcept = default;
    MotionDocumentOwner& operator=(MotionDocumentOwner&& other) noexcept = default;

    [[nodiscard]] bool Valid() const noexcept { return view_.Valid(); }
    [[nodiscard]] const MotionDocumentView& View() const noexcept { return view_; }
    [[nodiscard]] const std::uint8_t* RawBytes() const noexcept { return dataPtr_; }
    [[nodiscard]] std::size_t RawByteSize() const noexcept { return dataSize_; }
    [[nodiscard]] bool IsExternalMapped() const noexcept { return ownedBuffer_.empty() && dataPtr_ != nullptr; }

    void Reset() noexcept {
        ownedBuffer_.clear();
        dataPtr_ = nullptr;
        dataSize_ = 0u;
        view_ = MotionDocumentView{};
    }

    // Internal setup called by MotionBinaryCodec / RiveToMotionCompiler
    void AssignExternalView(const std::uint8_t* base, std::size_t size, const MotionDocumentView& view) noexcept {
        ownedBuffer_.clear();
        dataPtr_ = base;
        dataSize_ = size;
        view_ = view;
    }

    void AssignOwnedAlignedBuffer(
        std::vector<std::uint8_t>&& rawStorage,
        std::size_t alignedStartOffset,
        std::size_t payloadSize,
        const MotionDocumentView& view) noexcept {
        ownedBuffer_ = std::move(rawStorage);
        dataPtr_ = ownedBuffer_.data() + alignedStartOffset;
        dataSize_ = payloadSize;
        view_ = view;
    }

private:
    std::vector<std::uint8_t> ownedBuffer_;
    const std::uint8_t* dataPtr_ = nullptr;
    std::size_t dataSize_ = 0u;
    MotionDocumentView view_{};
};

} // namespace aero::motion
