#include "aero/motion/MotionBinaryCodec.hpp"

#include "realscript/bytecode/Lz4Codec.h"

#include <cstring>

namespace aero::motion {
namespace {

[[nodiscard]] constexpr std::size_t AlignUp64(std::size_t v) noexcept {
    return (v + (kAmobAlignment - 1u)) & ~(kAmobAlignment - 1u);
}

[[nodiscard]] std::uint32_t ComputeAmobHeaderChecksum32(const AmobHeader& hdr) noexcept {
    AmobHeader copy = hdr;
    copy.headerChecksum32 = 0u;
    const std::uint64_t h = realscript::bytecode::fastChecksum64(
        reinterpret_cast<const std::uint8_t*>(&copy),
        sizeof(copy),
        0x414D4F42484452ULL);
    return static_cast<std::uint32_t>((h >> 32u) ^ (h & 0xFFFFFFFFULL));
}

void SetErr(std::string* outError, std::string_view msg) {
    if (outError) {
        outError->assign(msg.data(), msg.size());
    }
}

struct PendingSection {
    std::uint32_t tag = 0u;
    std::uint32_t flags = AmobSectionFlag_Required;
    const void* data = nullptr;
    std::uint32_t byteSize = 0u;
    std::uint32_t elementCount = 0u;
};

template <typename T>
void PushSectionIfNonEmpty(
    std::vector<PendingSection>& outSections,
    std::uint32_t tag,
    std::uint32_t flags,
    const std::vector<T>& vec) {
    if (vec.empty()) {
        return;
    }
    PendingSection sec{};
    sec.tag = tag;
    sec.flags = flags;
    sec.data = vec.data();
    sec.byteSize = static_cast<std::uint32_t>(vec.size() * sizeof(T));
    sec.elementCount = static_cast<std::uint32_t>(vec.size());
    outSections.push_back(sec);
}

} // namespace

StrRef32 MotionDocumentBuilder::InternString(std::string_view text) {
    if (text.empty()) {
        return StrRef32{};
    }
    std::string key(text);
    const auto it = stringInternMap_.find(key);
    if (it != stringInternMap_.end()) {
        return it->second;
    }
    StrRef32 ref{};
    ref.byteOffset = static_cast<std::uint32_t>(stringPool_.size());
    ref.byteLen = static_cast<std::uint32_t>(text.size());
    ref.nameHash64 = HashMotionName64(text);
    stringPool_.insert(stringPool_.end(), text.begin(), text.end());
    stringPool_.push_back('\0');
    stringInternMap_.emplace(std::move(key), ref);
    return ref;
}

std::uint64_t MotionDocumentBuilder::ComputeSchemaHash64() const noexcept {
    std::uint64_t h = 0x534348454D4131ULL; // "SCHEMA1"
    auto mix64 = [&](std::uint64_t v) noexcept {
        h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6u) + (h >> 2u);
    };
    for (const auto& ab : artboards) {
        mix64(ab.name.nameHash64);
    }
    for (const auto& sm : stateMachines) {
        mix64(sm.name.nameHash64);
        mix64(sm.inputsRange.count);
        mix64(sm.layersRange.count);
    }
    for (const auto& inp : smInputs) {
        mix64(inp.name.nameHash64);
        mix64(static_cast<std::uint64_t>(inp.kind));
    }
    for (const auto& ev : eventKeys) {
        mix64(ev.name.nameHash64);
        mix64(static_cast<std::uint64_t>(static_cast<std::uint32_t>(ev.eventId)));
    }
    for (const auto& sl : slots) {
        mix64(sl.name.nameHash64);
    }
    for (const auto& cl : colliders) {
        mix64(cl.name.nameHash64);
    }
    for (const auto& sf : spriteFrames) {
        mix64(sf.textureUri.nameHash64);
        mix64(sf.sliceName.nameHash64);
    }
    for (const auto& cg : clipGroups) {
        mix64(cg.groupName.nameHash64);
        mix64(cg.clipIdx);
    }
    return h;
}

bool MotionDocumentBuilder::BuildAmobBytes(std::vector<std::uint8_t>& outBytes, std::string* outError) const {
    outBytes.clear();
    if (artboards.empty()) {
        SetErr(outError, "AMOB requires at least one MotionArtboardDef.");
        return false;
    }

    std::vector<PendingSection> coreSecs;
    std::vector<PendingSection> extSecs;

    // Core sections
    PushSectionIfNonEmpty(coreSecs, kSecTagSTRP, AmobSectionFlag_Required, stringPool_);
    PushSectionIfNonEmpty(coreSecs, kSecTagU32I, AmobSectionFlag_Required, u32Indices);
    PushSectionIfNonEmpty(coreSecs, kSecTagARTB, AmobSectionFlag_Required, artboards);
    PushSectionIfNonEmpty(coreSecs, kSecTagNODE, AmobSectionFlag_Required, nodes);
    PushSectionIfNonEmpty(coreSecs, kSecTagPATH, AmobSectionFlag_Required, paths);
    PushSectionIfNonEmpty(coreSecs, kSecTagPVTX, AmobSectionFlag_Required, pathVertices);
    PushSectionIfNonEmpty(coreSecs, kSecTagPSKN, AmobSectionFlag_Required, skinBones);
    PushSectionIfNonEmpty(coreSecs, kSecTagCLPR, AmobSectionFlag_Required, clipRefs);
    PushSectionIfNonEmpty(coreSecs, kSecTagPNT,  AmobSectionFlag_Required, paints);
    PushSectionIfNonEmpty(coreSecs, kSecTagPSTP, AmobSectionFlag_Required, paintStops);
    PushSectionIfNonEmpty(coreSecs, kSecTagPTRM, AmobSectionFlag_Required, paintTrims);
    PushSectionIfNonEmpty(coreSecs, kSecTagCLIP, AmobSectionFlag_Required, clips);
    PushSectionIfNonEmpty(coreSecs, kSecTagTRK,  AmobSectionFlag_Required, tracks);
    PushSectionIfNonEmpty(coreSecs, kSecTagKFRM, AmobSectionFlag_Required, keyFrames);
    PushSectionIfNonEmpty(coreSecs, kSecTagEVNT, AmobSectionFlag_Required, eventKeys);
    PushSectionIfNonEmpty(coreSecs, kSecTagSM,   AmobSectionFlag_Required, stateMachines);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMIN, AmobSectionFlag_Required, smInputs);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMLY, AmobSectionFlag_Required, smLayers);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMST, AmobSectionFlag_Required, smStates);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMTR, AmobSectionFlag_Required, smTransitions);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMCD, AmobSectionFlag_Required, smConditions);
    PushSectionIfNonEmpty(coreSecs, kSecTagSMBL, AmobSectionFlag_Required, smBlendEntries);

    // Optional Extension sections
    PushSectionIfNonEmpty(extSecs, kSecTagMESH, AmobSectionFlag_Optional, meshes);
    PushSectionIfNonEmpty(extSecs, kSecTagMVTX, AmobSectionFlag_Optional, meshVertices);
    PushSectionIfNonEmpty(extSecs, kSecTagMIDX, AmobSectionFlag_Optional, meshIndices);
    PushSectionIfNonEmpty(extSecs, kSecTagSLOT, AmobSectionFlag_Optional, slots);
    PushSectionIfNonEmpty(extSecs, kSecTagCLDR, AmobSectionFlag_Optional, colliders);
    PushSectionIfNonEmpty(extSecs, kSecTagCNST, AmobSectionFlag_Optional, constraints);
    PushSectionIfNonEmpty(extSecs, kSecTagPHYS, AmobSectionFlag_Optional, physics);
    PushSectionIfNonEmpty(extSecs, kSecTagLSTN, AmobSectionFlag_Optional, listeners);
    PushSectionIfNonEmpty(extSecs, kSecTagTEXT, AmobSectionFlag_Optional, texts);
    PushSectionIfNonEmpty(extSecs, kSecTagTXTP, AmobSectionFlag_Optional, textPaths);
    PushSectionIfNonEmpty(extSecs, kSecTagVM,   AmobSectionFlag_Optional, viewModels);
    PushSectionIfNonEmpty(extSecs, kSecTagVMFD, AmobSectionFlag_Optional, vmFields);
    PushSectionIfNonEmpty(extSecs, kSecTagBIND, AmobSectionFlag_Optional, bindings);
    PushSectionIfNonEmpty(extSecs, kSecTagSPRT, AmobSectionFlag_Optional, spriteFrames);
    PushSectionIfNonEmpty(extSecs, kSecTagCLPG, AmobSectionFlag_Optional, clipGroups);

    for (const auto& custom : customExtensions) {
        if (custom.bytes.empty()) {
            continue;
        }
        PendingSection sec{};
        sec.tag = custom.tag;
        sec.flags = AmobSectionFlag_Optional;
        sec.data = custom.bytes.data();
        sec.byteSize = static_cast<std::uint32_t>(custom.bytes.size());
        sec.elementCount = custom.elementCount;
        extSecs.push_back(sec);
    }

    const std::size_t totalSections = coreSecs.size() + extSecs.size();
    const std::size_t sectionDirOffset = sizeof(AmobHeader);
    const std::size_t sectionDirBytes = totalSections * sizeof(AmobSectionEntry);
    const std::size_t payloadArenaOffset = AlignUp64(sectionDirOffset + sectionDirBytes);

    std::vector<AmobSectionEntry> dir;
    dir.reserve(totalSections);

    std::size_t cursor = payloadArenaOffset;
    auto registerSecs = [&](const std::vector<PendingSection>& secs) {
        for (const auto& s : secs) {
            cursor = AlignUp64(cursor);
            AmobSectionEntry e{};
            e.tag = s.tag;
            e.flags = s.flags;
            e.payloadOffset = static_cast<std::uint64_t>(cursor);
            e.byteSize = s.byteSize;
            e.elementCount = s.elementCount;
            dir.push_back(e);
            cursor += static_cast<std::size_t>(s.byteSize);
        }
    };
    registerSecs(coreSecs);
    registerSecs(extSecs);

    const std::size_t totalByteSize = AlignUp64(cursor);
    outBytes.assign(totalByteSize, 0u);

    AmobHeader hdr{};
    hdr.magic = kAmobMagic;
    hdr.version = kAmobVersion;
    hdr.flags = 0u;
    hdr.irLayoutHash64 = ComputeMotionIrLayoutHash64();
    hdr.schemaHash64 = ComputeSchemaHash64();
    hdr.coreSectionCount = static_cast<std::uint32_t>(coreSecs.size());
    hdr.extSectionCount = static_cast<std::uint32_t>(extSecs.size());
    hdr.sectionDirOffset = static_cast<std::uint64_t>(sectionDirOffset);
    hdr.payloadArenaOffset = static_cast<std::uint64_t>(payloadArenaOffset);
    hdr.totalByteSize = static_cast<std::uint64_t>(totalByteSize);
    hdr.headerChecksum32 = ComputeAmobHeaderChecksum32(hdr);

    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
    if (!dir.empty()) {
        std::memcpy(outBytes.data() + sectionDirOffset, dir.data(), sectionDirBytes);
    }

    std::size_t dirIdx = 0u;
    auto writeSecs = [&](const std::vector<PendingSection>& secs) {
        for (const auto& s : secs) {
            const auto& e = dir[dirIdx++];
            std::memcpy(outBytes.data() + e.payloadOffset, s.data, s.byteSize);
        }
    };
    writeSecs(coreSecs);
    writeSecs(extSecs);
    return true;
}

bool MotionDocumentBuilder::BuildOwner(MotionDocumentOwner& outOwner, std::string* outError) const {
    std::vector<std::uint8_t> bytes;
    if (!BuildAmobBytes(bytes, outError)) {
        return false;
    }
    return DecodeAmobOwned(bytes.data(), bytes.size(), outOwner, outError);
}

} // namespace aero::motion
