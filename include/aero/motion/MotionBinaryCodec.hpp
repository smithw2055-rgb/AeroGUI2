#pragma once

#include "aero/motion/MotionDocumentView.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aero::motion {

struct MotionCustomExtensionChunk {
    std::uint32_t tag = 0u;
    std::uint32_t elementCount = 0u;
    std::vector<std::uint8_t> bytes;
};

// Builder used by RiveToMotionCompiler, .amproj offline compiler, LiveEdit, and tests
// to emit a 64-byte-aligned zero-copy AMOB binary blob.
class MotionDocumentBuilder final {
public:
    MotionDocumentBuilder() = default;

    [[nodiscard]] StrRef32 InternString(std::string_view text);

    // Core Tables
    std::vector<std::uint32_t> u32Indices;
    std::vector<MotionArtboardDef> artboards;
    std::vector<MotionNodeDef> nodes;
    std::vector<MotionPathDef> paths;
    std::vector<MotionPathVertexDef> pathVertices;
    std::vector<MotionSkinBoneDef> skinBones;
    std::vector<MotionClipRefDef> clipRefs;
    std::vector<MotionPaintDef> paints;
    std::vector<MotionPaintStopDef> paintStops;
    std::vector<MotionPaintTrimDef> paintTrims;
    std::vector<MotionClipDef> clips;
    std::vector<MotionTrackDef> tracks;
    std::vector<MotionKeyFrameDef> keyFrames;
    std::vector<MotionEventKeyDef> eventKeys;
    std::vector<MotionStateMachineDef> stateMachines;
    std::vector<MotionSmInputDef> smInputs;
    std::vector<MotionSmLayerDef> smLayers;
    std::vector<MotionSmStateDef> smStates;
    std::vector<MotionSmTransitionDef> smTransitions;
    std::vector<MotionSmConditionDef> smConditions;
    std::vector<MotionSmBlendEntryDef> smBlendEntries;

    // Extension Tables (emitted with AmobSectionFlag_Optional)
    std::vector<MotionMeshDef> meshes;
    std::vector<MotionMeshVertexDef> meshVertices;
    std::vector<std::uint16_t> meshIndices;
    std::vector<MotionSlotDef> slots;
    std::vector<MotionColliderDef> colliders;
    std::vector<MotionConstraintDef> constraints;
    std::vector<MotionPhysicsDef> physics;
    std::vector<MotionListenerDef> listeners;
    std::vector<MotionTextDef> texts;
    std::vector<MotionTextPathDef> textPaths;
    std::vector<MotionViewModelDef> viewModels;
    std::vector<MotionViewModelFieldDef> vmFields;
    std::vector<MotionBindingDef> bindings;
    std::vector<MotionSpriteFrameDef> spriteFrames;
    std::vector<MotionClipGroupDef> clipGroups;

    // Optional forward-compatibility / custom extension chunks
    std::vector<MotionCustomExtensionChunk> customExtensions;

    [[nodiscard]] std::uint64_t ComputeSchemaHash64() const noexcept;
    [[nodiscard]] bool BuildAmobBytes(std::vector<std::uint8_t>& outBytes, std::string* outError = nullptr) const;
    [[nodiscard]] bool BuildOwner(MotionDocumentOwner& outOwner, std::string* outError = nullptr) const;

private:
    std::vector<char> stringPool_;
    std::unordered_map<std::string, StrRef32> stringInternMap_;
};

// Zero-copy decode directly over a 64-byte-aligned memory range (e.g. mmap or ARPK zero-copy view).
// Performs zero heap allocations on the success path.
[[nodiscard]] bool DecodeAmobZeroCopy(
    const void* data,
    std::size_t byteSize,
    MotionDocumentView& outView,
    std::string* outError = nullptr);

// Decodes AMOB bytes into an owning 64-byte-aligned MotionDocumentOwner.
[[nodiscard]] bool DecodeAmobOwned(
    const void* data,
    std::size_t byteSize,
    MotionDocumentOwner& outOwner,
    std::string* outError = nullptr);

[[nodiscard]] bool DecodeAmobFromFile(
    const std::filesystem::path& filePath,
    MotionDocumentOwner& outOwner,
    std::string* outError = nullptr);

// Builds a hot-reload input slot remap table mapping old compiled slot indices -> new doc indices (-1 if removed).
void BuildSmInputSlotRemap(
    const MotionDocumentView& doc,
    std::uint32_t smIdx,
    ConstSpan<std::uint64_t> expectedNameHashes,
    std::vector<std::int16_t>& outRemap);

} // namespace aero::motion
