#include "aero/asset/AeroResourcePack.hpp"
#include "aero/motion/MotionBinaryCodec.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

void TestAmobZeroCopyRoundTripAndExtensions() {
    using namespace aero::motion;

    MotionDocumentBuilder b;

    MotionArtboardDef ab{};
    ab.name = b.InternString("HeroArtboard");
    ab.width = 640.0f;
    ab.height = 360.0f;
    ab.nodesRange = {0u, 2u};
    ab.clipsRange = {0u, 1u};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultStateMachineIdx = 0u;
    ab.defaultClipIdx = 0u;
    b.artboards.push_back(ab);

    MotionNodeDef root{};
    root.name = b.InternString("RootBone");
    root.kind = MotionNodeKind::Bone;
    root.boneLength = 80.0f;
    b.nodes.push_back(root);

    MotionNodeDef sword{};
    sword.name = b.InternString("SwordHitbox");
    sword.kind = MotionNodeKind::Hitbox;
    sword.parentNodeIdx = 0u;
    b.nodes.push_back(sword);

    MotionKeyFrameDef kf0{};
    kf0.timeSec = 0.0f;
    kf0.scalarValue = 0.0f;
    kf0.interpKind = MotionInterpKind::CubicBezier;
    b.keyFrames.push_back(kf0);

    MotionKeyFrameDef kf1{};
    kf1.timeSec = 0.5f;
    kf1.scalarValue = 1.57f;
    kf1.interpKind = MotionInterpKind::Spring;
    b.keyFrames.push_back(kf1);

    MotionTrackDef trk{};
    trk.targetNodeIdx = 0u;
    trk.propTarget = MotionPropTarget::RotationRad;
    trk.valueKind = MotionTrackValueKind::Float;
    trk.keyFramesRange = {0u, 2u};
    b.tracks.push_back(trk);

    MotionEventKeyDef ev{};
    ev.name = b.InternString("Evt_HitStart");
    ev.timeSec = 0.25f;
    ev.eventId = 101;
    ev.stringArg = b.InternString("slash_heavy");
    b.eventKeys.push_back(ev);

    MotionClipDef clip{};
    clip.name = b.InternString("AttackSlash");
    clip.fps = 60.0f;
    clip.durationSec = 0.5f;
    clip.loopMode = MotionLoopMode::OneShot;
    clip.tracksRange = {0u, 1u};
    clip.eventsRange = {0u, 1u};
    b.clips.push_back(clip);

    MotionSmInputDef inSpeed{};
    inSpeed.name = b.InternString("MoveSpeed");
    inSpeed.kind = MotionSmInputKind::Number;
    inSpeed.defaultValue = 0.0f;
    b.smInputs.push_back(inSpeed);

    MotionSmInputDef inAttack{};
    inAttack.name = b.InternString("Trig_Attack");
    inAttack.kind = MotionSmInputKind::Trigger;
    b.smInputs.push_back(inAttack);

    MotionSmStateDef stIdle{};
    stIdle.name = b.InternString("Idle");
    stIdle.kind = MotionSmStateKind::Clip;
    stIdle.clipIdx = 0u;
    b.smStates.push_back(stIdle);

    MotionSmLayerDef layer{};
    layer.name = b.InternString("BaseLayer");
    layer.entryStateIdx = 0u;
    layer.statesRange = {0u, 1u};
    b.smLayers.push_back(layer);

    MotionStateMachineDef sm{};
    sm.name = b.InternString("CombatSM");
    sm.inputsRange = {0u, 2u};
    sm.layersRange = {0u, 1u};
    b.stateMachines.push_back(sm);

    // Extension: 16B-aligned Mesh vertices + uint16 indices + Collider + Unknown optional chunk
    MotionMeshVertexDef mv{};
    mv.x = 12.0f;
    mv.y = 34.0f;
    mv.u = 0.5f;
    mv.v = 0.25f;
    mv.boneIdx[0] = 0u;
    mv.boneWeight[0] = 255u;
    b.meshVertices.push_back(mv);
    b.meshIndices.push_back(0u);
    b.meshIndices.push_back(0u);
    b.meshIndices.push_back(0u);

    MotionMeshDef mesh{};
    mesh.imageAssetUri = b.InternString("Assets/hero.png");
    mesh.ownerNodeIdx = 0u;
    mesh.verticesRange = {0u, 1u};
    mesh.indicesRange = {0u, 3u};
    b.meshes.push_back(mesh);

    MotionColliderDef col{};
    col.name = b.InternString("Hitbox_Sword");
    col.boneNodeIdx = 1u;
    col.shape = MotionColliderShape::Obb;
    col.halfW = 40.0f;
    col.halfH = 12.0f;
    b.colliders.push_back(col);

    MotionSpriteFrameDef sf0{};
    sf0.textureUri = b.InternString("textures/CyberAtlas.png");
    sf0.sliceName = b.InternString("Knight_Atk_01");
    sf0.ownerNodeIdx = 0u;
    sf0.pivotX = 0.5f;
    sf0.pivotY = 0.0f;
    b.spriteFrames.push_back(sf0);

    MotionClipGroupDef cg0{};
    cg0.clipIdx = 0u;
    cg0.groupName = b.InternString("Combat/Sword");
    b.clipGroups.push_back(cg0);

    MotionCustomExtensionChunk futureChunk{};
    futureChunk.tag = MakeFourCC('F', 'U', 'T', 'R');
    futureChunk.elementCount = 4u;
    futureChunk.bytes = {1u, 2u, 3u, 4u};
    b.customExtensions.push_back(futureChunk);

    std::vector<std::uint8_t> rawBytes;
    std::string err;
    Check(b.BuildAmobBytes(rawBytes, &err), "BuildAmobBytes succeeded");
    Check((rawBytes.size() % kAmobAlignment) == 0u, "AMOB total byte size is 64-byte aligned");

    MotionDocumentOwner owner;
    Check(DecodeAmobOwned(rawBytes.data(), rawBytes.size(), owner, &err), "DecodeAmobOwned succeeded");
    Check(owner.Valid(), "Decoded owner is valid");

    const MotionDocumentView& v = owner.View();
    Check(v.skippedOptionalSections == 1u, "Unknown optional extension section skipped cleanly");
    Check(v.artboards.size() == 1u, "Artboard count matches");
    Check(v.ResolveString(v.artboards[0].name) == "HeroArtboard", "Artboard name resolved zero-copy");
    Check(v.nodes.size() == 2u, "Node count matches");
    Check(v.ResolveString(v.eventKeys[0].stringArg) == "slash_heavy", "Event arg string matches");
    Check(v.meshes.size() == 1u && v.meshVertices.size() == 1u && v.meshIndices.size() == 3u, "Extension mesh round-trip");
    Check(v.colliders.size() == 1u && std::fabs(v.colliders[0].halfW - 40.0f) < 1e-5f, "Extension collider round-trip");
    Check(v.spriteFrames.size() == 1u && v.ResolveString(v.spriteFrames[0].sliceName) == "Knight_Atk_01", "SpriteFrame extension round-trip");
    Check(v.clipGroups.size() == 1u && v.ResolveClipGroup(0u) == "Combat/Sword", "ClipGroup extension round-trip");

    // Verify true zero-copy pointer sits directly inside owner.RawBytes()
    const auto baseAddr = reinterpret_cast<std::uintptr_t>(owner.RawBytes());
    const auto abAddr = reinterpret_cast<std::uintptr_t>(v.artboards.data());
    const auto mvAddr = reinterpret_cast<std::uintptr_t>(v.meshVertices.data());
    Check((baseAddr % 64u) == 0u, "Owner base pointer is 64-byte aligned");
    Check(abAddr > baseAddr && abAddr < baseAddr + owner.RawByteSize(), "Artboard span points zero-copy into buffer");
    Check((mvAddr % 16u) == 0u, "Mesh vertices span is 16-byte aligned");

    // Verify hot-reload slot remap when expected order differs or has deleted input
    const std::uint64_t expectedHashes[3] = {
        HashMotionName64("Trig_Attack"),
        HashMotionName64("DeletedInput"),
        HashMotionName64("MoveSpeed"),
    };
    std::vector<std::int16_t> remap;
    BuildSmInputSlotRemap(v, 0u, ConstSpan<std::uint64_t>(expectedHashes, 3u), remap);
    Check(remap.size() == 3u && remap[0] == 1 && remap[1] == -1 && remap[2] == 0, "Slot remap resolves reordered & deleted inputs");

    // Verify irLayoutHash64 mismatch & checksum corruption rejection
    std::vector<std::uint8_t> corrupt = rawBytes;
    AmobHeader hdr{};
    std::memcpy(&hdr, corrupt.data(), sizeof(hdr));
    hdr.irLayoutHash64 ^= 0x1ULL;
    std::memcpy(corrupt.data(), &hdr, sizeof(hdr));
    MotionDocumentOwner badOwner;
    Check(!DecodeAmobOwned(corrupt.data(), corrupt.size(), badOwner, &err), "Corrupted checksum/layout hash rejected");

    // Verify AeroResKind::Motion extension inference
    Check(aero::InferResourceKindFromExtension("Assets/Hero.amob") == aero::AeroResKind::Motion,
          "InferResourceKindFromExtension recognizes .amob as AeroResKind::Motion");
}

} // namespace

int main() {
    TestAmobZeroCopyRoundTripAndExtensions();
    if (gFailures != 0) {
        std::cerr << "motion_document_and_amob_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "motion_document_and_amob_tests PASSED\n";
    return 0;
}
