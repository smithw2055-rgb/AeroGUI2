#include "aero/motion/MotionBinaryCodec.hpp"

#include "realscript/bytecode/Lz4Codec.h"

#include <cstring>
#include <fstream>

namespace aero::motion {
namespace {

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
        case kSecTagTEXT: ok = BindTypedSection(base, entry, outView.texts, outError); break;
        case kSecTagTXTP: ok = BindTypedSection(base, entry, outView.textPaths, outError); break;
        case kSecTagVM:   ok = BindTypedSection(base, entry, outView.viewModels, outError); break;
        case kSecTagVMFD: ok = BindTypedSection(base, entry, outView.vmFields, outError); break;
        case kSecTagBIND: ok = BindTypedSection(base, entry, outView.bindings, outError); break;
        case kSecTagSPRT: ok = BindTypedSection(base, entry, outView.spriteFrames, outError); break;
        case kSecTagCLPG: ok = BindTypedSection(base, entry, outView.clipGroups, outError); break;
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

    for (const auto& text:outView.texts) {
        const auto validString=[&](const StrRef32& r) {
            return r.byteLen==0u || (static_cast<std::size_t>(r.byteOffset)<=outView.stringPool.size() &&
                r.byteLen<=outView.stringPool.size()-r.byteOffset);
        };
        if (text.ownerNodeIdx>=outView.nodes.size() || outView.nodes[text.ownerNodeIdx].kind!=MotionNodeKind::Shape ||
            !(text.fontSize>=0.1f && text.fontSize<=4096.0f) || text.anchor>2u || text.italic>1u || text.origin>1u ||
            text.fontWeight<1u || text.fontWeight>1000u || !validString(text.text) || !validString(text.fontFamily)) {
            SetErr(outError,"AMOB editable text record has invalid owner or styling.");
            return false;
        }
    }

    for (const auto& path:outView.textPaths) {
        const bool validNode = path.ownerNodeIdx<outView.nodes.size() && path.pathNodeIdx<outView.nodes.size() &&
            path.ownerNodeIdx!=path.pathNodeIdx;
        const Range32 guideRange = validNode ? outView.nodes[path.pathNodeIdx].pathsRange : Range32{};
        const bool validPath = validNode && guideRange.offset<=outView.paths.size() &&
            guideRange.count<=outView.paths.size()-guideRange.offset && path.pathIndex<guideRange.count;
        if (!validPath ||
            !(path.startOffset>=-1000000.0f && path.startOffset<=1000000.0f) || path.offsetIsPercent>1u || path.side>1u) {
            SetErr(outError,"AMOB text path has invalid node, path, offset, or side.");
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
