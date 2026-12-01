// Reproducible .amob asset generator for Samples/MotionGameDemo.
// Produces:
//   - Samples/MotionGameDemo/Data/hero_knight.amob
//   - Samples/MotionGameDemo/Data/slime_boss.amob
//
// Each .amob asset contains a hierarchical vector rig, multi-state StateMachine
// (Blend1D + Cross-Fade + auto-exit), synchronous Timeline Events, and
// bone-synced 2D Hitbox / Hurtbox colliders.

#include "aero/motion/MotionBinaryCodec.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace aero::motion;

bool WriteFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::cerr << "Failed to open for writing: " << path.string() << "\n";
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return ofs.good();
}

std::uint32_t AddTrack(
    MotionDocumentBuilder& b,
    std::uint32_t nodeIdx,
    MotionPropTarget prop,
    const std::vector<std::pair<float, float>>& keys,
    MotionInterpKind interp = MotionInterpKind::CubicBezier) {
    const std::uint32_t kfStart = static_cast<std::uint32_t>(b.keyFrames.size());
    for (const auto& kv : keys) {
        MotionKeyFrameDef kf{};
        kf.timeSec = kv.first;
        kf.scalarValue = kv.second;
        kf.interpKind = interp;
        b.keyFrames.push_back(kf);
    }
    const std::uint32_t trkIdx = static_cast<std::uint32_t>(b.tracks.size());
    MotionTrackDef t{};
    t.targetNodeIdx = nodeIdx;
    t.propTarget = prop;
    t.valueKind = MotionTrackValueKind::Float;
    t.keyFramesRange = {kfStart, static_cast<std::uint32_t>(keys.size())};
    b.tracks.push_back(t);
    return trkIdx;
}

bool BuildHeroKnight(const std::filesystem::path& outPath) {
    MotionDocumentBuilder b;

    // ------------------------------------------------------------------
    // Paths & Paints
    // ------------------------------------------------------------------
    auto addRect = [&](float w, float h, float r) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paths.size());
        MotionPathDef p{};
        p.kind = MotionPathKind::Rectangle;
        p.width = w;
        p.height = h;
        p.originX = 0.5f;
        p.originY = 0.5f;
        p.radiusTL = p.radiusTR = p.radiusBR = p.radiusBL = r;
        b.paths.push_back(p);
        return idx;
    };
    auto addEllipse = [&](float w, float h) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paths.size());
        MotionPathDef p{};
        p.kind = MotionPathKind::Ellipse;
        p.width = w;
        p.height = h;
        p.originX = 0.5f;
        p.originY = 0.5f;
        b.paths.push_back(p);
        return idx;
    };
    auto addPoly = [&](const std::vector<std::pair<float, float>>& pts) -> std::uint32_t {
        const auto vStart = static_cast<std::uint32_t>(b.pathVertices.size());
        for (const auto& pt : pts) {
            MotionPathVertexDef v{};
            v.x = pt.first;
            v.y = pt.second;
            b.pathVertices.push_back(v);
        }
        const auto idx = static_cast<std::uint32_t>(b.paths.size());
        MotionPathDef p{};
        p.kind = MotionPathKind::Points;
        p.closed = 1u;
        p.verticesRange = {vStart, static_cast<std::uint32_t>(pts.size())};
        b.paths.push_back(p);
        return idx;
    };
    auto addSolid = [&](std::uint32_t argb, bool isStroke = false, float strokeW = 0.0f) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paints.size());
        MotionPaintDef pt{};
        pt.style = MotionPaintStyle::Solid;
        pt.solidArgb = argb;
        pt.isStroke = isStroke ? 1u : 0u;
        pt.strokeThickness = strokeW;
        b.paints.push_back(pt);
        return idx;
    };

    const std::uint32_t pShadow = addEllipse(72.0f, 16.0f);
    const std::uint32_t ptShadow = addSolid(0x66040914u);

    const std::uint32_t pCape = addPoly({{0.0f, -6.0f}, {-44.0f, 16.0f}, {-36.0f, 46.0f}, {4.0f, 24.0f}});
    const std::uint32_t ptCapeFill = addSolid(0xFF2563EBu);
    (void)addSolid(0xFF60A5FAu, true, 2.0f);

    const std::uint32_t pTorso = addRect(40.0f, 52.0f, 11.0f);
    const std::uint32_t ptTorsoFill = addSolid(0xFF1E293Bu);
    (void)addSolid(0xFF38BDF8u, true, 2.5f);

    const std::uint32_t pChestCore = addEllipse(14.0f, 14.0f);
    const std::uint32_t ptChestCore = addSolid(0xFF22D3EEu);

    const std::uint32_t pHead = addRect(36.0f, 32.0f, 11.0f);
    const std::uint32_t ptHeadFill = addSolid(0xFFE2E8F0u);
    (void)addSolid(0xFF0F172Au, true, 2.0f);

    const std::uint32_t pVisor = addRect(20.0f, 9.0f, 4.5f);
    const std::uint32_t ptVisor = addSolid(0xFF22D3EEu);

    const std::uint32_t pBlade = addPoly({
        {-6.0f, -6.0f},
        {56.0f, -4.0f},
        {74.0f, 0.0f},
        {56.0f, 5.0f},
        {-6.0f, 6.0f},
    });
    const std::uint32_t ptBladeFill = addSolid(0xFF38BDF8u);
    (void)addSolid(0xFFE0F2FEu, true, 2.2f);

    const std::uint32_t pHilt = addRect(12.0f, 22.0f, 3.0f);
    const std::uint32_t ptHilt = addSolid(0xFFF59E0Bu);

    // ------------------------------------------------------------------
    // Node Hierarchy (10 nodes)
    // ------------------------------------------------------------------
    // 0: HeroRoot
    {
        MotionNodeDef n{};
        n.name = b.InternString("HeroRoot");
        n.kind = MotionNodeKind::Bone;
        n.x = 120.0f;
        n.y = 148.0f;
        b.nodes.push_back(n);
    }
    // 1: Shadow
    {
        MotionNodeDef n{};
        n.name = b.InternString("Shadow");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 0u;
        n.y = 48.0f;
        n.pathsRange = {pShadow, 1u};
        n.paintsRange = {ptShadow, 1u};
        b.nodes.push_back(n);
    }
    // 2: Cape
    {
        MotionNodeDef n{};
        n.name = b.InternString("Cape");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 0u;
        n.x = -12.0f;
        n.y = -18.0f;
        n.pathsRange = {pCape, 1u};
        n.paintsRange = {ptCapeFill, 2u};
        b.nodes.push_back(n);
    }
    // 3: Torso
    {
        MotionNodeDef n{};
        n.name = b.InternString("Torso");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 0u;
        n.x = 0.0f;
        n.y = -6.0f;
        n.pathsRange = {pTorso, 1u};
        n.paintsRange = {ptTorsoFill, 2u};
        b.nodes.push_back(n);
    }
    // 4: ChestCore
    {
        MotionNodeDef n{};
        n.name = b.InternString("ChestCore");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 3u;
        n.x = 5.0f;
        n.y = -4.0f;
        n.pathsRange = {pChestCore, 1u};
        n.paintsRange = {ptChestCore, 1u};
        b.nodes.push_back(n);
    }
    // 5: Head
    {
        MotionNodeDef n{};
        n.name = b.InternString("Head");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 3u;
        n.x = 0.0f;
        n.y = -40.0f;
        n.pathsRange = {pHead, 1u};
        n.paintsRange = {ptHeadFill, 2u};
        b.nodes.push_back(n);
    }
    // 6: Visor
    {
        MotionNodeDef n{};
        n.name = b.InternString("Visor");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 5u;
        n.x = 7.0f;
        n.y = -2.0f;
        n.pathsRange = {pVisor, 1u};
        n.paintsRange = {ptVisor, 1u};
        b.nodes.push_back(n);
    }
    // 7: SwordArm (bone pivoted at shoulder)
    {
        MotionNodeDef n{};
        n.name = b.InternString("SwordArm");
        n.kind = MotionNodeKind::Bone;
        n.parentNodeIdx = 3u;
        n.x = 16.0f;
        n.y = -6.0f;
        n.rotationRad = -0.35f;
        b.nodes.push_back(n);
    }
    // 8: CyberBlade
    {
        MotionNodeDef n{};
        n.name = b.InternString("CyberBlade");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 7u;
        n.x = 12.0f;
        n.y = 0.0f;
        n.pathsRange = {pBlade, 1u};
        n.paintsRange = {ptBladeFill, 2u};
        b.nodes.push_back(n);
    }
    // 9: Hilt + Hand_R socket (attached to SwordArm)
    {
        MotionNodeDef n{};
        n.name = b.InternString("Hand_R");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 7u;
        n.x = 6.0f;
        n.y = 0.0f;
        n.pathsRange = {pHilt, 1u};
        n.paintsRange = {ptHilt, 1u};
        b.nodes.push_back(n);
    }

    // ------------------------------------------------------------------
    // Bone-Synced 2D Colliders
    // ------------------------------------------------------------------
    // SwordHitbox: OBB attached to SwordArm (role=0 Hitbox, layerMask=0x0001)
    {
        MotionColliderDef c{};
        c.name = b.InternString("SwordHitbox");
        c.boneNodeIdx = 7u;
        c.shape = MotionColliderShape::Obb;
        c.role = 0u;
        c.layerMask = 0x0001u;
        c.offsetX = 48.0f;
        c.offsetY = 0.0f;
        c.halfW = 38.0f;
        c.halfH = 14.0f;
        b.colliders.push_back(c);
    }
    // HeroHurtbox: Circle attached to Torso (role=1 Hurtbox, layerMask=0x0002)
    {
        MotionColliderDef c{};
        c.name = b.InternString("HeroHurtbox");
        c.boneNodeIdx = 3u;
        c.shape = MotionColliderShape::Circle;
        c.role = 1u;
        c.layerMask = 0x0002u;
        c.halfW = 24.0f;
        c.halfH = 26.0f;
        b.colliders.push_back(c);
    }

    // ------------------------------------------------------------------
    // Clips (0=Idle, 1=Run, 2=Slash, 3=Dash)
    // ------------------------------------------------------------------
    // Clip 0: Idle (Loop 1.2s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 3u, MotionPropTarget::Y, {{0.0f, -6.0f}, {0.6f, -11.0f}, {1.2f, -6.0f}});
        AddTrack(b, 2u, MotionPropTarget::RotationRad, {{0.0f, 0.05f}, {0.6f, 0.16f}, {1.2f, 0.05f}});
        AddTrack(b, 7u, MotionPropTarget::RotationRad, {{0.0f, -0.35f}, {0.6f, -0.22f}, {1.2f, -0.35f}});
        AddTrack(b, 7u, MotionPropTarget::X, {{0.0f, 16.0f}, {1.2f, 16.0f}});
        AddTrack(b, 8u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {1.2f, 1.0f}});
        MotionClipDef c{};
        c.name = b.InternString("Idle");
        c.durationSec = 1.2f;
        c.loopMode = MotionLoopMode::Loop;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        b.clips.push_back(c);
    }

    // Clip 1: Run (Loop 0.44s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 3u, MotionPropTarget::Y, {{0.0f, -6.0f}, {0.11f, -16.0f}, {0.22f, -6.0f}, {0.33f, -16.0f}, {0.44f, -6.0f}});
        AddTrack(b, 3u, MotionPropTarget::RotationRad, {{0.0f, 0.16f}, {0.22f, 0.22f}, {0.44f, 0.16f}});
        AddTrack(b, 2u, MotionPropTarget::RotationRad, {{0.0f, 0.42f}, {0.22f, 0.62f}, {0.44f, 0.42f}});
        AddTrack(b, 7u, MotionPropTarget::RotationRad, {{0.0f, -0.58f}, {0.22f, -0.40f}, {0.44f, -0.58f}});
        AddTrack(b, 7u, MotionPropTarget::X, {{0.0f, 16.0f}, {0.44f, 16.0f}});
        AddTrack(b, 8u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.44f, 1.0f}});
        MotionClipDef c{};
        c.name = b.InternString("Run");
        c.durationSec = 0.44f;
        c.loopMode = MotionLoopMode::Loop;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        b.clips.push_back(c);
    }

    // Clip 2: Slash (OneShot 0.36s, fires Evt_SlashImpact at 0.12s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 3u, MotionPropTarget::X, {{0.0f, 0.0f}, {0.07f, -8.0f}, {0.15f, 16.0f}, {0.36f, 0.0f}});
        AddTrack(b, 3u, MotionPropTarget::RotationRad, {{0.0f, 0.0f}, {0.07f, -0.18f}, {0.15f, 0.28f}, {0.36f, 0.0f}});
        AddTrack(b, 7u, MotionPropTarget::RotationRad, {{0.0f, -0.35f}, {0.07f, -1.45f}, {0.15f, 0.85f}, {0.36f, -0.35f}});
        AddTrack(b, 7u, MotionPropTarget::X, {{0.0f, 16.0f}, {0.07f, 10.0f}, {0.15f, 34.0f}, {0.36f, 16.0f}});
        AddTrack(b, 8u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.08f, 1.15f}, {0.15f, 1.55f}, {0.36f, 1.0f}});

        const std::uint32_t evStart = static_cast<std::uint32_t>(b.eventKeys.size());
        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_SlashImpact");
        ev.timeSec = 0.12f;
        ev.eventId = 101;
        ev.intArg = 25;
        ev.floatArg = 1.0f;
        ev.stringArg = b.InternString("cyber_slash");
        b.eventKeys.push_back(ev);

        MotionClipDef c{};
        c.name = b.InternString("Slash");
        c.durationSec = 0.36f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        c.eventsRange = {evStart, 1u};
        b.clips.push_back(c);
    }

    // Clip 3: Dash (OneShot 0.28s, fires Evt_DashBurst at 0.02s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 3u, MotionPropTarget::RotationRad, {{0.0f, 0.0f}, {0.06f, 0.40f}, {0.22f, 0.32f}, {0.28f, 0.0f}});
        AddTrack(b, 3u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.08f, 1.24f}, {0.28f, 1.0f}});
        AddTrack(b, 3u, MotionPropTarget::ScaleY, {{0.0f, 1.0f}, {0.08f, 0.80f}, {0.28f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.08f, 1.50f}, {0.28f, 1.0f}});

        const std::uint32_t evStart = static_cast<std::uint32_t>(b.eventKeys.size());
        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_DashBurst");
        ev.timeSec = 0.02f;
        ev.eventId = 102;
        ev.intArg = 1;
        ev.floatArg = 2.0f;
        ev.stringArg = b.InternString("afterburner");
        b.eventKeys.push_back(ev);

        MotionClipDef c{};
        c.name = b.InternString("Dash");
        c.durationSec = 0.28f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        c.eventsRange = {evStart, 1u};
        b.clips.push_back(c);
    }

    // ------------------------------------------------------------------
    // StateMachine: HeroSM
    //   Inputs: 0=MoveSpeed (Number), 1=Trig_Slash (Trigger), 2=Trig_Dash (Trigger)
    //   States: 0=Locomotion (Blend1D), 1=Slash, 2=Dash
    // ------------------------------------------------------------------
    {
        MotionSmInputDef i0{}; i0.name = b.InternString("MoveSpeed"); i0.kind = MotionSmInputKind::Number; i0.defaultValue = 0.0f;
        MotionSmInputDef i1{}; i1.name = b.InternString("Trig_Slash"); i1.kind = MotionSmInputKind::Trigger;
        MotionSmInputDef i2{}; i2.name = b.InternString("Trig_Dash"); i2.kind = MotionSmInputKind::Trigger;
        b.smInputs.push_back(i0);
        b.smInputs.push_back(i1);
        b.smInputs.push_back(i2);
    }

    // Conditions
    {
        MotionSmConditionDef c0{}; c0.inputIdx = 1u; c0.op = MotionSmCondOp::TriggerFired;
        MotionSmConditionDef c1{}; c1.inputIdx = 2u; c1.op = MotionSmCondOp::TriggerFired;
        b.smConditions.push_back(c0); // 0: Trig_Slash
        b.smConditions.push_back(c1); // 1: Trig_Dash
    }

    // Transitions for State 0 (Locomotion -> Slash / Dash)
    {
        MotionSmTransitionDef t0{}; t0.toStateIdx = 1u; t0.durationSec = 0.04f; t0.conditionsRange = {0u, 1u};
        MotionSmTransitionDef t1{}; t1.toStateIdx = 2u; t1.durationSec = 0.04f; t1.conditionsRange = {1u, 1u};
        b.smTransitions.push_back(t0);
        b.smTransitions.push_back(t1);
    }
    // Transition for State 1 (Slash -> Locomotion on exit)
    {
        MotionSmTransitionDef t2{}; t2.toStateIdx = 0u; t2.durationSec = 0.08f; t2.exitTime = 0.95f; t2.flags = 1u;
        b.smTransitions.push_back(t2);
    }
    // Transition for State 2 (Dash -> Locomotion on exit)
    {
        MotionSmTransitionDef t3{}; t3.toStateIdx = 0u; t3.durationSec = 0.08f; t3.exitTime = 0.95f; t3.flags = 1u;
        b.smTransitions.push_back(t3);
    }

    // Blend1D entries for Locomotion (0.0 -> Idle, 1.0 -> Run)
    b.smBlendEntries.push_back(MotionSmBlendEntryDef{0u, kMotionInvalidIndex, 0.0f, 0.0f});
    b.smBlendEntries.push_back(MotionSmBlendEntryDef{1u, kMotionInvalidIndex, 1.0f, 0.0f});

    // States
    {
        MotionSmStateDef s0{};
        s0.name = b.InternString("Locomotion");
        s0.kind = MotionSmStateKind::Blend1D;
        s0.blendInputIdx = 0u;
        s0.blendEntriesRange = {0u, 2u};
        s0.transitionsRange = {0u, 2u};
        b.smStates.push_back(s0);

        MotionSmStateDef s1{};
        s1.name = b.InternString("Slash");
        s1.kind = MotionSmStateKind::Clip;
        s1.clipIdx = 2u;
        s1.transitionsRange = {2u, 1u};
        b.smStates.push_back(s1);

        MotionSmStateDef s2{};
        s2.name = b.InternString("Dash");
        s2.kind = MotionSmStateKind::Clip;
        s2.clipIdx = 3u;
        s2.transitionsRange = {3u, 1u};
        b.smStates.push_back(s2);
    }

    {
        MotionSmLayerDef layer{};
        layer.name = b.InternString("BaseLayer");
        layer.entryStateIdx = 0u;
        layer.statesRange = {0u, 3u};
        b.smLayers.push_back(layer);

        MotionStateMachineDef sm{};
        sm.name = b.InternString("HeroSM");
        sm.inputsRange = {0u, 3u};
        sm.layersRange = {0u, 1u};
        b.stateMachines.push_back(sm);
    }

    MotionArtboardDef ab{};
    ab.name = b.InternString("HeroKnight");
    ab.width = 240.0f;
    ab.height = 240.0f;
    ab.nodesRange = {0u, static_cast<std::uint32_t>(b.nodes.size())};
    ab.clipsRange = {0u, static_cast<std::uint32_t>(b.clips.size())};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultClipIdx = 0u;
    ab.defaultStateMachineIdx = 0u;
    b.artboards.push_back(ab);

    std::vector<std::uint8_t> bytes;
    std::string err;
    if (!b.BuildAmobBytes(bytes, &err)) {
        std::cerr << "Hero BuildBytes failed: " << err << "\n";
        return false;
    }
    return WriteFile(outPath, bytes);
}

bool BuildSlimeBoss(const std::filesystem::path& outPath) {
    MotionDocumentBuilder b;

    auto addRect = [&](float w, float h, float r) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paths.size());
        MotionPathDef p{};
        p.kind = MotionPathKind::Rectangle;
        p.width = w;
        p.height = h;
        p.originX = 0.5f;
        p.originY = 0.5f;
        p.radiusTL = p.radiusTR = p.radiusBR = p.radiusBL = r;
        b.paths.push_back(p);
        return idx;
    };
    auto addEllipse = [&](float w, float h) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paths.size());
        MotionPathDef p{};
        p.kind = MotionPathKind::Ellipse;
        p.width = w;
        p.height = h;
        p.originX = 0.5f;
        p.originY = 0.5f;
        b.paths.push_back(p);
        return idx;
    };
    auto addSolid = [&](std::uint32_t argb, bool isStroke = false, float strokeW = 0.0f) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(b.paints.size());
        MotionPaintDef pt{};
        pt.style = MotionPaintStyle::Solid;
        pt.solidArgb = argb;
        pt.isStroke = isStroke ? 1u : 0u;
        pt.strokeThickness = strokeW;
        b.paints.push_back(pt);
        return idx;
    };

    const std::uint32_t pShadow = addEllipse(96.0f, 18.0f);
    const std::uint32_t ptShadow = addSolid(0x66040914u);

    const std::uint32_t pBody = addRect(94.0f, 76.0f, 36.0f);
    const std::uint32_t ptBodyFill = addSolid(0xFFE11D48u);
    (void)addSolid(0xFFFDA4AFu, true, 3.0f);

    const std::uint32_t pCore = addEllipse(44.0f, 34.0f);
    const std::uint32_t ptCore = addSolid(0xFFF97316u);

    const std::uint32_t pEye = addEllipse(14.0f, 18.0f);
    const std::uint32_t ptEye = addSolid(0xFFFEF08Au);

    // 0: BossRoot
    {
        MotionNodeDef n{};
        n.name = b.InternString("BossRoot");
        n.kind = MotionNodeKind::Bone;
        n.x = 120.0f;
        n.y = 152.0f;
        b.nodes.push_back(n);
    }
    // 1: Shadow
    {
        MotionNodeDef n{};
        n.name = b.InternString("BossShadow");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 0u;
        n.y = 44.0f;
        n.pathsRange = {pShadow, 1u};
        n.paintsRange = {ptShadow, 1u};
        b.nodes.push_back(n);
    }
    // 2: OuterJelly
    {
        MotionNodeDef n{};
        n.name = b.InternString("OuterJelly");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 0u;
        n.y = 2.0f;
        n.pathsRange = {pBody, 1u};
        n.paintsRange = {ptBodyFill, 2u};
        b.nodes.push_back(n);
    }
    // 3: InnerCore
    {
        MotionNodeDef n{};
        n.name = b.InternString("InnerCore");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 2u;
        n.y = 4.0f;
        n.pathsRange = {pCore, 1u};
        n.paintsRange = {ptCore, 1u};
        b.nodes.push_back(n);
    }
    // 4: EyeLeft
    {
        MotionNodeDef n{};
        n.name = b.InternString("EyeLeft");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 2u;
        n.x = -18.0f;
        n.y = -10.0f;
        n.pathsRange = {pEye, 1u};
        n.paintsRange = {ptEye, 1u};
        b.nodes.push_back(n);
    }
    // 5: EyeRight
    {
        MotionNodeDef n{};
        n.name = b.InternString("EyeRight");
        n.kind = MotionNodeKind::Shape;
        n.parentNodeIdx = 2u;
        n.x = 14.0f;
        n.y = -10.0f;
        n.pathsRange = {pEye, 1u};
        n.paintsRange = {ptEye, 1u};
        b.nodes.push_back(n);
    }
    // 6: CrownSlot (for MotionSlot HP badge)
    {
        MotionNodeDef n{};
        n.name = b.InternString("CrownSlot");
        n.kind = MotionNodeKind::Bone;
        n.parentNodeIdx = 2u;
        n.x = 0.0f;
        n.y = -52.0f;
        b.nodes.push_back(n);
    }

    // Bone-Synced Colliders
    {
        MotionColliderDef c{};
        c.name = b.InternString("BossHurtbox");
        c.boneNodeIdx = 2u;
        c.shape = MotionColliderShape::Circle;
        c.role = 1u; // Hurtbox
        c.layerMask = 0x0001u;
        c.halfW = 46.0f;
        c.halfH = 40.0f;
        b.colliders.push_back(c);
    }
    {
        MotionColliderDef c{};
        c.name = b.InternString("BossContactHitbox");
        c.boneNodeIdx = 2u;
        c.shape = MotionColliderShape::Circle;
        c.role = 0u; // Hitbox
        c.layerMask = 0x0002u;
        c.halfW = 32.0f;
        c.halfH = 28.0f;
        b.colliders.push_back(c);
    }

    // Clip 0: IdleBounce (Loop 0.90s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 2u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.25f, 1.14f}, {0.55f, 0.92f}, {0.90f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::ScaleY, {{0.0f, 1.0f}, {0.25f, 0.86f}, {0.55f, 1.12f}, {0.90f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::Y, {{0.0f, 2.0f}, {0.25f, 10.0f}, {0.55f, -10.0f}, {0.90f, 2.0f}});
        MotionClipDef c{};
        c.name = b.InternString("IdleBounce");
        c.durationSec = 0.90f;
        c.loopMode = MotionLoopMode::Loop;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        b.clips.push_back(c);
    }

    // Clip 1: Hurt (OneShot 0.30s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 2u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.08f, 0.72f}, {0.20f, 1.18f}, {0.30f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::ScaleY, {{0.0f, 1.0f}, {0.08f, 1.30f}, {0.20f, 0.88f}, {0.30f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::X, {{0.0f, 0.0f}, {0.08f, 20.0f}, {0.30f, 0.0f}});

        const std::uint32_t evStart = static_cast<std::uint32_t>(b.eventKeys.size());
        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_BossHurtDone");
        ev.timeSec = 0.25f;
        ev.eventId = 201;
        ev.stringArg = b.InternString("recovered");
        b.eventKeys.push_back(ev);

        MotionClipDef c{};
        c.name = b.InternString("Hurt");
        c.durationSec = 0.30f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        c.eventsRange = {evStart, 1u};
        b.clips.push_back(c);
    }

    // Clip 2: EnragePulse (OneShot 0.50s)
    {
        const std::uint32_t trStart = static_cast<std::uint32_t>(b.tracks.size());
        AddTrack(b, 2u, MotionPropTarget::ScaleX, {{0.0f, 1.0f}, {0.22f, 1.32f}, {0.50f, 1.0f}});
        AddTrack(b, 2u, MotionPropTarget::ScaleY, {{0.0f, 1.0f}, {0.22f, 1.32f}, {0.50f, 1.0f}});

        const std::uint32_t evStart = static_cast<std::uint32_t>(b.eventKeys.size());
        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_BossShockwave");
        ev.timeSec = 0.22f;
        ev.eventId = 202;
        ev.intArg = 12;
        ev.stringArg = b.InternString("shockwave");
        b.eventKeys.push_back(ev);

        MotionClipDef c{};
        c.name = b.InternString("EnragePulse");
        c.durationSec = 0.50f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trStart, static_cast<std::uint32_t>(b.tracks.size()) - trStart};
        c.eventsRange = {evStart, 1u};
        b.clips.push_back(c);
    }

    // StateMachine: BossSM
    {
        MotionSmInputDef i0{}; i0.name = b.InternString("Trig_Hurt"); i0.kind = MotionSmInputKind::Trigger;
        MotionSmInputDef i1{}; i1.name = b.InternString("Trig_Pulse"); i1.kind = MotionSmInputKind::Trigger;
        b.smInputs.push_back(i0);
        b.smInputs.push_back(i1);
    }
    {
        MotionSmConditionDef c0{}; c0.inputIdx = 0u; c0.op = MotionSmCondOp::TriggerFired;
        MotionSmConditionDef c1{}; c1.inputIdx = 1u; c1.op = MotionSmCondOp::TriggerFired;
        b.smConditions.push_back(c0);
        b.smConditions.push_back(c1);
    }

    // Transitions
    {
        MotionSmTransitionDef t0{}; t0.toStateIdx = 1u; t0.durationSec = 0.03f; t0.conditionsRange = {0u, 1u};
        MotionSmTransitionDef t1{}; t1.toStateIdx = 2u; t1.durationSec = 0.05f; t1.conditionsRange = {1u, 1u};
        MotionSmTransitionDef t2{}; t2.toStateIdx = 0u; t2.durationSec = 0.08f; t2.exitTime = 0.95f; t2.flags = 1u;
        MotionSmTransitionDef t3{}; t3.toStateIdx = 0u; t3.durationSec = 0.08f; t3.exitTime = 0.95f; t3.flags = 1u;
        b.smTransitions.push_back(t0);
        b.smTransitions.push_back(t1);
        b.smTransitions.push_back(t2);
        b.smTransitions.push_back(t3);
    }

    {
        MotionSmStateDef s0{}; s0.name = b.InternString("IdleBounce"); s0.kind = MotionSmStateKind::Clip; s0.clipIdx = 0u; s0.transitionsRange = {0u, 2u};
        MotionSmStateDef s1{}; s1.name = b.InternString("Hurt"); s1.kind = MotionSmStateKind::Clip; s1.clipIdx = 1u; s1.transitionsRange = {2u, 1u};
        MotionSmStateDef s2{}; s2.name = b.InternString("EnragePulse"); s2.kind = MotionSmStateKind::Clip; s2.clipIdx = 2u; s2.transitionsRange = {3u, 1u};
        b.smStates.push_back(s0);
        b.smStates.push_back(s1);
        b.smStates.push_back(s2);
    }

    {
        MotionSmLayerDef layer{};
        layer.name = b.InternString("BaseLayer");
        layer.entryStateIdx = 0u;
        layer.statesRange = {0u, 3u};
        b.smLayers.push_back(layer);

        MotionStateMachineDef sm{};
        sm.name = b.InternString("BossSM");
        sm.inputsRange = {0u, 2u};
        sm.layersRange = {0u, 1u};
        b.stateMachines.push_back(sm);
    }

    MotionArtboardDef ab{};
    ab.name = b.InternString("SlimeBoss");
    ab.width = 240.0f;
    ab.height = 240.0f;
    ab.nodesRange = {0u, static_cast<std::uint32_t>(b.nodes.size())};
    ab.clipsRange = {0u, static_cast<std::uint32_t>(b.clips.size())};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultClipIdx = 0u;
    ab.defaultStateMachineIdx = 0u;
    b.artboards.push_back(ab);

    std::vector<std::uint8_t> bytes;
    std::string err;
    if (!b.BuildAmobBytes(bytes, &err)) {
        std::cerr << "Boss BuildBytes failed: " << err << "\n";
        return false;
    }
    return WriteFile(outPath, bytes);
}

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path outDir = (argc > 1)
        ? std::filesystem::path(argv[1])
        : std::filesystem::path("Samples/MotionGameDemo/Data");
    const bool okHero = BuildHeroKnight(outDir / "hero_knight.amob");
    const bool okBoss = BuildSlimeBoss(outDir / "slime_boss.amob");
    if (!okHero || !okBoss) {
        return 1;
    }
    std::cout << "Generated hero_knight.amob and slime_boss.amob in " << outDir.string() << "\n";
    return 0;
}
