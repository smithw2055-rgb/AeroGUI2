#include "aero/motion/MotionBinaryCodec.hpp"

#include "realscript/bytecode/Lz4Codec.h"

#include <algorithm>
#include <cstring>
#include <fstream>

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

template <typename T>
bool BindTypedSection(
    const std::uint8_t* base,
    const AmobSectionEntry& entry,
    ConstSpan<T>& outSpan,
    std::string* outError) {
    const std::size_t expectedBytes = static_cast<std::size_t>(entry.elementCount) * sizeof(T);
    if (entry.byteSize != expectedBytes) {
        SetErr(outError, "AMOB section byteSize does not match elementCount * sizeof(T).");
        return false;
    }
    const auto addr = reinterpret_cast<std::uintptr_t>(base + entry.payloadOffset);
    if ((addr % alignof(T)) != 0u) {
        SetErr(outError, "AMOB section payload is not properly aligned for zero-copy view.");
        return false;
    }
    outSpan = ConstSpan<T>(reinterpret_cast<const T*>(base + entry.payloadOffset), entry.elementCount);
    return true;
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
    PushSectionIfNonEmpty(extSecs, kSecTagVM,   AmobSectionFlag_Optional, viewModels);
    PushSectionIfNonEmpty(extSecs, kSecTagVMFD, AmobSectionFlag_Optional, vmFields);
    PushSectionIfNonEmpty(extSecs, kSecTagBIND, AmobSectionFlag_Optional, bindings);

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

bool DecodeAmobZeroCopy(
    const void* data,
    std::size_t byteSize,
    MotionDocumentView& outView,
    std::string* outError) {
    outView = MotionDocumentView{};
    if (!data || byteSize < sizeof(AmobHeader)) {
        SetErr(outError, "AMOB buffer is null or smaller than 64-byte header.");
        return false;
    }
    const auto* base = static_cast<const std::uint8_t*>(data);
    if ((reinterpret_cast<std::uintptr_t>(base) % kAmobAlignment) != 0u) {
        SetErr(outError, "AMOB zero-copy base pointer must be 64-byte aligned.");
        return false;
    }

    AmobHeader hdr{};
    std::memcpy(&hdr, base, sizeof(hdr));
    if (hdr.magic != kAmobMagic) {
        SetErr(outError, "Invalid AMOB magic.");
        return false;
    }
    if (hdr.version != kAmobVersion) {
        SetErr(outError, "Unsupported AMOB version.");
        return false;
    }
    if (hdr.headerChecksum32 != ComputeAmobHeaderChecksum32(hdr)) {
        SetErr(outError, "AMOB header checksum mismatch.");
        return false;
    }
    if (hdr.irLayoutHash64 != ComputeMotionIrLayoutHash64()) {
        SetErr(outError, "AMOB irLayoutHash64 mismatch (ABI/struct layout drift).");
        return false;
    }
    if (hdr.totalByteSize > byteSize || hdr.totalByteSize < sizeof(AmobHeader)) {
        SetErr(outError, "AMOB totalByteSize out of bounds.");
        return false;
    }
    if ((hdr.payloadArenaOffset % kAmobAlignment) != 0u || hdr.payloadArenaOffset > hdr.totalByteSize) {
        SetErr(outError, "AMOB payloadArenaOffset is not 64-byte aligned or out of bounds.");
        return false;
    }

    const std::uint64_t totalSections =
        static_cast<std::uint64_t>(hdr.coreSectionCount) + static_cast<std::uint64_t>(hdr.extSectionCount);
    const std::uint64_t dirEnd = hdr.sectionDirOffset + totalSections * sizeof(AmobSectionEntry);
    if (hdr.sectionDirOffset < sizeof(AmobHeader) || dirEnd > hdr.payloadArenaOffset) {
        SetErr(outError, "AMOB section directory overlaps header or payload arena.");
        return false;
    }

    outView.irLayoutHash64 = hdr.irLayoutHash64;
    outView.schemaHash64 = hdr.schemaHash64;

    for (std::uint64_t i = 0u; i < totalSections; ++i) {
        AmobSectionEntry entry{};
        std::memcpy(
            &entry,
            base + hdr.sectionDirOffset + static_cast<std::size_t>(i) * sizeof(AmobSectionEntry),
            sizeof(entry));

        if ((entry.payloadOffset % kAmobAlignment) != 0u ||
            entry.payloadOffset < hdr.payloadArenaOffset ||
            entry.payloadOffset + static_cast<std::uint64_t>(entry.byteSize) > hdr.totalByteSize) {
            SetErr(outError, "AMOB section payload offset/size invalid or unaligned.");
            return false;
        }

        bool ok = true;
        switch (entry.tag) {
        case kSecTagSTRP: ok = BindTypedSection(base, entry, outView.stringPool, outError); break;
        case kSecTagU32I: ok = BindTypedSection(base, entry, outView.u32Indices, outError); break;
        case kSecTagARTB: ok = BindTypedSection(base, entry, outView.artboards, outError); break;
        case kSecTagNODE: ok = BindTypedSection(base, entry, outView.nodes, outError); break;
        case kSecTagPATH: ok = BindTypedSection(base, entry, outView.paths, outError); break;
        case kSecTagPVTX: ok = BindTypedSection(base, entry, outView.pathVertices, outError); break;
        case kSecTagPSKN: ok = BindTypedSection(base, entry, outView.skinBones, outError); break;
        case kSecTagCLPR: ok = BindTypedSection(base, entry, outView.clipRefs, outError); break;
        case kSecTagPNT:  ok = BindTypedSection(base, entry, outView.paints, outError); break;
        case kSecTagPSTP: ok = BindTypedSection(base, entry, outView.paintStops, outError); break;
        case kSecTagPTRM: ok = BindTypedSection(base, entry, outView.paintTrims, outError); break;
        case kSecTagCLIP: ok = BindTypedSection(base, entry, outView.clips, outError); break;
        case kSecTagTRK:  ok = BindTypedSection(base, entry, outView.tracks, outError); break;
        case kSecTagKFRM: ok = BindTypedSection(base, entry, outView.keyFrames, outError); break;
        case kSecTagEVNT: ok = BindTypedSection(base, entry, outView.eventKeys, outError); break;
        case kSecTagSM:   ok = BindTypedSection(base, entry, outView.stateMachines, outError); break;
        case kSecTagSMIN: ok = BindTypedSection(base, entry, outView.smInputs, outError); break;
        case kSecTagSMLY: ok = BindTypedSection(base, entry, outView.smLayers, outError); break;
        case kSecTagSMST: ok = BindTypedSection(base, entry, outView.smStates, outError); break;
        case kSecTagSMTR: ok = BindTypedSection(base, entry, outView.smTransitions, outError); break;
        case kSecTagSMCD: ok = BindTypedSection(base, entry, outView.smConditions, outError); break;
        case kSecTagSMBL: ok = BindTypedSection(base, entry, outView.smBlendEntries, outError); break;
        // Extension sections
        case kSecTagMESH: ok = BindTypedSection(base, entry, outView.meshes, outError); break;
        case kSecTagMVTX: ok = BindTypedSection(base, entry, outView.meshVertices, outError); break;
        case kSecTagMIDX: ok = BindTypedSection(base, entry, outView.meshIndices, outError); break;
        case kSecTagSLOT: ok = BindTypedSection(base, entry, outView.slots, outError); break;
        case kSecTagCLDR: ok = BindTypedSection(base, entry, outView.colliders, outError); break;
        case kSecTagCNST: ok = BindTypedSection(base, entry, outView.constraints, outError); break;
        case kSecTagPHYS: ok = BindTypedSection(base, entry, outView.physics, outError); break;
        case kSecTagLSTN: ok = BindTypedSection(base, entry, outView.listeners, outError); break;
        case kSecTagVM:   ok = BindTypedSection(base, entry, outView.viewModels, outError); break;
        case kSecTagVMFD: ok = BindTypedSection(base, entry, outView.vmFields, outError); break;
        case kSecTagBIND: ok = BindTypedSection(base, entry, outView.bindings, outError); break;
        default:
            if ((entry.flags & AmobSectionFlag_Optional) != 0u) {
                ++outView.skippedOptionalSections;
            } else {
                SetErr(outError, "Unknown required AMOB section tag encountered.");
                return false;
            }
            break;
        }
        if (!ok) {
            return false;
        }
    }

    if (outView.artboards.empty()) {
        SetErr(outError, "AMOB contains zero artboards.");
        return false;
    }
    return true;
}

bool DecodeAmobOwned(
    const void* data,
    std::size_t byteSize,
    MotionDocumentOwner& outOwner,
    std::string* outError) {
    outOwner.Reset();
    if (!data || byteSize < sizeof(AmobHeader)) {
        SetErr(outError, "AMOB buffer is null or too small.");
        return false;
    }

    std::vector<std::uint8_t> storage(byteSize + kAmobAlignment, 0u);
    const auto rawAddr = reinterpret_cast<std::uintptr_t>(storage.data());
    const std::size_t pad = (kAmobAlignment - (rawAddr % kAmobAlignment)) % kAmobAlignment;
    std::memcpy(storage.data() + pad, data, byteSize);

    MotionDocumentView view{};
    if (!DecodeAmobZeroCopy(storage.data() + pad, byteSize, view, outError)) {
        return false;
    }
    outOwner.AssignOwnedAlignedBuffer(std::move(storage), pad, byteSize, view);
    return true;
}

bool DecodeAmobFromFile(
    const std::filesystem::path& filePath,
    MotionDocumentOwner& outOwner,
    std::string* outError) {
    outOwner.Reset();
    std::ifstream ifs(filePath, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        SetErr(outError, "Failed to open AMOB file.");
        return false;
    }
    const std::streamoff endPos = ifs.tellg();
    if (endPos < static_cast<std::streamoff>(sizeof(AmobHeader))) {
        SetErr(outError, "AMOB file is smaller than header.");
        return false;
    }
    const auto byteSize = static_cast<std::size_t>(endPos);
    std::vector<std::uint8_t> storage(byteSize + kAmobAlignment, 0u);
    const auto rawAddr = reinterpret_cast<std::uintptr_t>(storage.data());
    const std::size_t pad = (kAmobAlignment - (rawAddr % kAmobAlignment)) % kAmobAlignment;

    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(storage.data() + pad), endPos)) {
        SetErr(outError, "Failed to read AMOB file payload.");
        return false;
    }

    MotionDocumentView view{};
    if (!DecodeAmobZeroCopy(storage.data() + pad, byteSize, view, outError)) {
        return false;
    }
    outOwner.AssignOwnedAlignedBuffer(std::move(storage), pad, byteSize, view);
    return true;
}

void BuildSmInputSlotRemap(
    const MotionDocumentView& doc,
    std::uint32_t smIdx,
    ConstSpan<std::uint64_t> expectedNameHashes,
    std::vector<std::int16_t>& outRemap) {
    outRemap.resize(expectedNameHashes.size(), -1);
    for (std::size_t i = 0u; i < expectedNameHashes.size(); ++i) {
        const std::int32_t idx = doc.FindSmInputIndexByHash(smIdx, expectedNameHashes[i]);
        outRemap[i] = (idx >= 0 && idx <= 32767) ? static_cast<std::int16_t>(idx) : static_cast<std::int16_t>(-1);
    }
}

} // namespace aero::motion
