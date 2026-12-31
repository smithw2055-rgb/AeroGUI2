#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/VectorEmitter.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/SoftwareRasterizer.hpp"
#include "aero/motion/MotionVisualExtension.hpp"
#include "aero/visual/VisualInputRouter.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"
#include "aero/visual/VisualTree.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int gFailures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

class RecordingSink final : public aero::motion::IMotionPropertySink {
public:
    void ApplySample(
        aero::motion::MotionInstanceHandle /*instance*/,
        const aero::motion::MotionPropertySample& sample) override {
        const std::uint64_t key =
            (static_cast<std::uint64_t>(sample.targetNodeIdx) << 32u) |
            static_cast<std::uint64_t>(sample.prop);
        scalars[key] = sample.scalarValue;
        colors[key] = sample.rgbaValue;
        ++sampleCount;
    }

    float ReadScalar(std::uint32_t nodeIdx, aero::motion::MotionPropTarget prop, float fallback = -999.0f) const {
        const std::uint64_t key = (static_cast<std::uint64_t>(nodeIdx) << 32u) | static_cast<std::uint64_t>(prop);
        const auto it = scalars.find(key);
        return (it != scalars.end()) ? it->second : fallback;
    }

    std::unordered_map<std::uint64_t, float> scalars;
    std::unordered_map<std::uint64_t, std::uint32_t> colors;
    std::size_t sampleCount = 0u;
};

std::shared_ptr<aero::motion::MotionDocumentOwner> BuildCombatTestDoc(float idleX = 10.0f, float attackX = 110.0f) {
    using namespace aero::motion;
    MotionDocumentBuilder b;

    MotionArtboardDef ab{};
    ab.name = b.InternString("CombatHero");
    ab.width = 400.0f;
    ab.height = 400.0f;
    ab.nodesRange = {0u, 1u};
    ab.clipsRange = {0u, 3u};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultStateMachineIdx = 0u;
    ab.defaultClipIdx = 0u;
    b.artboards.push_back(ab);

    MotionNodeDef hero{};
    hero.name = b.InternString("HeroRoot");
    hero.kind = MotionNodeKind::Bone;
    b.nodes.push_back(hero);

    // Clip 0: Idle (OneShot 0.2s, X = idleX)
    {
        MotionKeyFrameDef k0{}; k0.timeSec = 0.0f; k0.scalarValue = idleX;
        MotionKeyFrameDef k1{}; k1.timeSec = 0.2f; k1.scalarValue = idleX;
        const std::uint32_t kfStart = static_cast<std::uint32_t>(b.keyFrames.size());
        b.keyFrames.push_back(k0);
        b.keyFrames.push_back(k1);
        MotionTrackDef t{};
        t.targetNodeIdx = 0u;
        t.propTarget = MotionPropTarget::X;
        t.valueKind = MotionTrackValueKind::Float;
        t.keyFramesRange = {kfStart, 2u};
        const std::uint32_t trkStart = static_cast<std::uint32_t>(b.tracks.size());
        b.tracks.push_back(t);

        MotionClipDef c{};
        c.name = b.InternString("Idle");
        c.durationSec = 0.2f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trkStart, 1u};
        b.clips.push_back(c);
    }

    // Clip 1: Attack (OneShot 0.4s, X = attackX, fires Evt_HitStart at 0.1s)
    {
        MotionKeyFrameDef k0{}; k0.timeSec = 0.0f; k0.scalarValue = attackX;
        MotionKeyFrameDef k1{}; k1.timeSec = 0.4f; k1.scalarValue = attackX;
        const std::uint32_t kfStart = static_cast<std::uint32_t>(b.keyFrames.size());
        b.keyFrames.push_back(k0);
        b.keyFrames.push_back(k1);
        MotionTrackDef t{};
        t.targetNodeIdx = 0u;
        t.propTarget = MotionPropTarget::X;
        t.valueKind = MotionTrackValueKind::Float;
        t.keyFramesRange = {kfStart, 2u};
        const std::uint32_t trkStart = static_cast<std::uint32_t>(b.tracks.size());
        b.tracks.push_back(t);

        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_HitStart");
        ev.timeSec = 0.10f;
        ev.eventId = 101;
        ev.intArg = 42;
        const std::uint32_t evStart = static_cast<std::uint32_t>(b.eventKeys.size());
        b.eventKeys.push_back(ev);

        MotionClipDef c{};
        c.name = b.InternString("Attack");
        c.durationSec = 0.4f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trkStart, 1u};
        c.eventsRange = {evStart, 1u};
        b.clips.push_back(c);
    }

    // Clip 2: SpringPop (OneShot 0.2s, SpringFloat Y -> 50.0f)
    {
        MotionKeyFrameDef k0{}; k0.timeSec = 0.0f; k0.scalarValue = 0.0f;
        MotionKeyFrameDef k1{}; k1.timeSec = 0.2f; k1.scalarValue = 50.0f;
        const std::uint32_t kfStart = static_cast<std::uint32_t>(b.keyFrames.size());
        b.keyFrames.push_back(k0);
        b.keyFrames.push_back(k1);
        MotionTrackDef t{};
        t.targetNodeIdx = 0u;
        t.propTarget = MotionPropTarget::Y;
        t.valueKind = MotionTrackValueKind::SpringFloat;
        t.springStiffness = 380.0f;
        t.springDamping = 34.0f;
        t.springMass = 1.0f;
        t.keyFramesRange = {kfStart, 2u};
        const std::uint32_t trkStart = static_cast<std::uint32_t>(b.tracks.size());
        b.tracks.push_back(t);

        MotionClipDef c{};
        c.name = b.InternString("SpringPop");
        c.durationSec = 0.2f;
        c.loopMode = MotionLoopMode::OneShot;
        c.tracksRange = {trkStart, 1u};
        b.clips.push_back(c);
    }

    // Inputs: 0 = Trig_Attack, 1 = MoveSpeed (for Blend1D)
    MotionSmInputDef in0{};
    in0.name = b.InternString("Trig_Attack");
    in0.kind = MotionSmInputKind::Trigger;
    b.smInputs.push_back(in0);

    MotionSmInputDef in1{};
    in1.name = b.InternString("MoveSpeed");
    in1.kind = MotionSmInputKind::Number;
    in1.defaultValue = 0.0f;
    b.smInputs.push_back(in1);

    // Transition 0: Idle -> Attack (cross-fade 0.2s when Trig_Attack fired)
    MotionSmConditionDef cAtk{};
    cAtk.inputIdx = 0u;
    cAtk.op = MotionSmCondOp::TriggerFired;
    b.smConditions.push_back(cAtk);

    MotionSmTransitionDef trIdleToAtk{};
    trIdleToAtk.toStateIdx = 1u;
    trIdleToAtk.durationSec = 0.2f;
    trIdleToAtk.conditionsRange = {0u, 1u};
    b.smTransitions.push_back(trIdleToAtk);

    // Blend1D entries for State 2 (0.0 -> Clip 0 Idle, 1.0 -> Clip 1 Attack)
    b.smBlendEntries.push_back(MotionSmBlendEntryDef{0u, kMotionInvalidIndex, 0.0f, 0.0f});
    b.smBlendEntries.push_back(MotionSmBlendEntryDef{1u, kMotionInvalidIndex, 1.0f, 0.0f});

    // States: 0=Idle, 1=Attack, 2=LocomotionBlend1D
    MotionSmStateDef st0{};
    st0.name = b.InternString("Idle");
    st0.kind = MotionSmStateKind::Clip;
    st0.clipIdx = 0u;
    st0.transitionsRange = {0u, 1u};
    b.smStates.push_back(st0);

    MotionSmStateDef st1{};
    st1.name = b.InternString("Attack");
    st1.kind = MotionSmStateKind::Clip;
    st1.clipIdx = 1u;
    b.smStates.push_back(st1);

    MotionSmStateDef st2{};
    st2.name = b.InternString("BlendLocomotion");
    st2.kind = MotionSmStateKind::Blend1D;
    st2.blendInputIdx = 1u;
    st2.blendEntriesRange = {0u, 2u};
    b.smStates.push_back(st2);

    MotionSmLayerDef layer{};
    layer.name = b.InternString("BaseLayer");
    layer.entryStateIdx = 0u;
    layer.statesRange = {0u, 3u};
    b.smLayers.push_back(layer);

    MotionStateMachineDef sm{};
    sm.name = b.InternString("CombatSM");
    sm.inputsRange = {0u, 2u};
    sm.layersRange = {0u, 1u};
    b.stateMachines.push_back(sm);

    auto owner = std::make_shared<MotionDocumentOwner>();
    std::string err;
    Check(b.BuildOwner(*owner, &err), "BuildCombatTestDoc succeeded");
    return owner;
}

void TestStateMachineCrossFadeEventsAndIdle() {
    using namespace aero::motion;

    auto doc = BuildCombatTestDoc(10.0f, 110.0f);
    UnifiedMotionRuntime rt;
    int wakeCount = 0;
    rt.SetWakeHostCallback([&]() { ++wakeCount; });

    const MotionInstanceHandle inst = rt.CreateInstance(doc, 0u, 0u);
    Check(inst.IsValid() && rt.IsAlive(inst), "Created valid generational motion instance");
    Check(rt.HasActiveMotion() && wakeCount > 0, "Initial instance is active and wakes host");

    RecordingSink sink;
    // Advance past OneShot Idle (0.2s) -> should settle to Sleeping (0% CPU Idle)
    for (int i = 0; i < 20; ++i) {
        rt.StepDeterministic(1.0f / 60.0f, &sink);
    }
    Check(std::fabs(sink.ReadScalar(0u, MotionPropTarget::X) - 10.0f) < 1e-3f, "Idle X == 10.0");
    Check(!rt.HasActiveMotion() && rt.GetInstanceIdleState(inst) == MotionIdleState::Sleeping,
          "OneShot Idle settles cleanly to Sleeping (0% CPU Idle)");

    // Fire trigger -> should cross-fade over 0.2s from 10.0 to 110.0 and fire Evt_HitStart at 0.1s
    rt.ClearEvents();
    Check(rt.FireTriggerByNameHash(inst, HashMotionName64("Trig_Attack")), "Trigger Attack fired");
    Check(rt.HasActiveMotion(), "Trigger wakes runtime from Sleeping");

    // Step 0.10s (midpoint of 0.2s cross-fade -> alpha ~ 0.5 -> X ~ 60.0; event at 0.10s fires synchronously!)
    rt.StepDeterministic(0.10f, &sink);
    const float midX = sink.ReadScalar(0u, MotionPropTarget::X);
    Check(std::fabs(midX - 60.0f) < 1.5f, "Cross-fade midpoint X blends smoothly (~60.0)");
    Check(rt.EventCount() == 1u && rt.EventsData()[0].eventId == 101 && rt.EventsData()[0].intArg == 42,
          "Timeline Event Evt_HitStart fired synchronously on exact deterministic step");

    MotionLayerRuntimeState ls{};
    Check(rt.QueryLayerStates(inst, &ls, 1u) == 1u && ls.currentStateIdx == 1u && std::fabs(ls.blendAlpha - 0.5f) < 0.05f,
          "Layer introspection reports active state & cross-fade alpha");

    // Finish Attack -> reaches 110.0 and sleeps again
    rt.ClearEvents();
    for (int i = 0; i < 30; ++i) {
        rt.StepDeterministic(1.0f / 60.0f, &sink);
    }
    Check(std::fabs(sink.ReadScalar(0u, MotionPropTarget::X) - 110.0f) < 1e-3f, "Attack X settled at 110.0");
    Check(!rt.HasActiveMotion(), "OneShot Attack settles back to Sleeping");

    // Blend1D test (State 2 with MoveSpeed = 0.25 -> 10*(0.75) + 110*(0.25) = 35.0)
    Check(rt.SetInputByNameHash(inst, HashMotionName64("MoveSpeed"), 0.25f), "Set MoveSpeed = 0.25");
    Check(rt.TriggerLayerTransition(inst, 0u, 2u, 0.0f), "Jump to Blend1D state");
    rt.StepDeterministic(0.016f, &sink);
    Check(std::fabs(sink.ReadScalar(0u, MotionPropTarget::X) - 35.0f) < 1.0f, "Blend1D interpolates 0.25 -> 35.0");

    // Hot-swap document preserving MoveSpeed=0.25 & BlendLocomotion state
    auto doc2 = BuildCombatTestDoc(20.0f, 220.0f);
    Check(rt.SwapDocument(inst, doc2), "Atomic SwapDocument succeeded");
    rt.StepDeterministic(0.016f, &sink);
    Check(std::fabs(sink.ReadScalar(0u, MotionPropTarget::X) - 70.0f) < 1.0f,
          "SwapDocument preserved MoveSpeed=0.25 & active state (20*0.75 + 220*0.25 = 70)");

    // Deterministic Scrub does not corrupt live state
    RecordingSink scrubSink;
    Check(rt.EvaluateClipAt(inst, 0u, 0.05f, scrubSink, true), "EvaluateClipAt succeeded");
    Check(std::fabs(scrubSink.ReadScalar(0u, MotionPropTarget::X) - 20.0f) < 1e-3f, "Scrub read Clip 0 = 20.0");

    // Spring clip convergence & energy-snap to Sleeping
    const MotionInstanceHandle spInst = rt.CreateInstance(doc, 0u, kMotionInvalidIndex);
    Check(rt.PlayClip(spInst, 2u, 0.0f), "PlayClip SpringPop started");
    for (int i = 0; i < 240; ++i) {
        rt.StepDeterministic(1.0f / 60.0f, &sink);
    }
    Check(std::fabs(sink.ReadScalar(0u, MotionPropTarget::Y) - 50.0f) < 0.05f, "Spring converged to target 50.0");
    Check(rt.GetInstanceIdleState(spInst) == MotionIdleState::Sleeping,
          "Spring energy-snap guard settled instance to Sleeping");

    // Deferred destroy + generational handle safety
    rt.DestroyInstanceDeferred(inst);
    Check(!rt.IsAlive(inst), "Deferred-destroyed handle immediately reports not alive");
    rt.FlushDeferredDestroys();
    const MotionInstanceHandle reused = rt.CreateInstance(doc, 0u, 0u);
    Check(reused.index == inst.index && reused.generation != inst.generation,
          "Recycled slot bumped generation counter");
    Check(!rt.IsAlive(inst) && rt.IsAlive(reused), "Old handle cannot alias recycled instance");
}

void TestRealSamplesAmobExecution() {
    using namespace aero::motion;
    const std::filesystem::path samplesDir(AERO_SAMPLES_DIR);
    const std::vector<std::string> amobNames = {
        "background.amob", "logo.amob", "start.amob", "rewards.amob", "settings.amob",
        "leaves-tl.amob", "leaves-tr.amob", "leaves-bl.amob", "leaves-br.amob"
    };

    for (const std::string& name : amobNames) {
        const auto path = samplesDir / "Rive" / "Data" / name;
        MotionDocumentOwner owner;
        std::string err;
        const bool ok = DecodeAmobFromFile(path, owner, &err);
        Check(ok && owner.Valid(), ("Decoded precompiled sample " + name + " -> zero-copy AMOB").c_str());
        Check(!owner.View().artboards.empty() && !owner.View().nodes.empty(),
              ("Precompiled " + name + " contains valid artboard and nodes").c_str());

        // Verify precompiled .amob runs cleanly inside UnifiedMotionRuntime
        UnifiedMotionRuntime rt;
        const MotionInstanceHandle h = rt.CreateInstance(
            std::make_shared<MotionDocumentOwner>(std::move(owner)), 0u, kMotionInvalidIndex);
        Check(h.IsValid(), ("UnifiedMotionRuntime instantiated " + name).c_str());
        RecordingSink sink;
        rt.StepDeterministic(1.0f / 60.0f, &sink);
    }
}

} // namespace

void TestVectorEmitterDynamicMeshAndVisualWorldIntegration() {
    using namespace aero;
    using namespace aero::motion;

    // 1. Verify VectorEmitter hysteresis routing
    VectorRouteHysteresisState hys{};
    Check(VectorEmitter::SelectTier(true, false, false, true, &hys) == VectorRouteTier::Tier2GpuStencilOrMesh,
          "Deforming path routes to Tier2 GPU stencil when available");
    Check(VectorEmitter::SelectTier(false, false, false, true, &hys) == VectorRouteTier::Tier2GpuStencilOrMesh,
          "Hysteresis holds Tier2 during short static frames to avoid AA flicker");
    for (int i = 0; i < 20; ++i) {
        (void)VectorEmitter::SelectTier(false, false, false, true, &hys);
    }
    Check(VectorEmitter::SelectTier(false, false, false, true, &hys) == VectorRouteTier::Tier1CachedMaskOrMtsdf,
          "After hysteresis threshold static path freezes cleanly back to Tier1");
    Check(VectorEmitter::SelectTier(true, false, true, true, &hys) == VectorRouteTier::Tier1CachedMaskOrMtsdf,
          "Self-intersecting or deep-clip path falls back to Tier1 Mask");

    // 2. Verify DynamicMesh indexed side-channel bypasses 4KB 168-vert quad page limit (>200 verts in 1 batch)
    PagedRenderTree tree;
    std::vector<AeroVertex> verts(240u);
    std::vector<std::uint16_t> indices;
    for (std::size_t i = 0u; i < verts.size(); ++i) {
        verts[i].x = static_cast<float>(i % 16u) * 10.0f;
        verts[i].y = static_cast<float>(i / 16u) * 10.0f;
        verts[i].u = 0.5f;
        verts[i].v = 0.5f;
        verts[i].rgba = 0xFFFFFFFFu;
        verts[i].primType = static_cast<std::uint16_t>(AeroPrimType::DynamicMesh);
    }
    for (std::uint16_t t = 0u; t + 2u < 240u; t = static_cast<std::uint16_t>(t + 3u)) {
        indices.push_back(t);
        indices.push_back(static_cast<std::uint16_t>(t + 1u));
        indices.push_back(static_cast<std::uint16_t>(t + 2u));
    }
    VectorEmitter::EmitIndexedDynamicMesh(tree, verts.data(), verts.size(), indices.data(), indices.size(), 7u);
    RenderFramePacketBuildDesc desc{};
    desc.viewportWidth = 640u;
    desc.viewportHeight = 360u;
    const auto pkt = RenderFramePacketBuilder::Build(tree, desc, nullptr);
    Check(pkt && pkt->dynamicMeshIndices.size() == indices.size() && pkt->vertices.size() >= 240u,
          "Indexed DynamicMesh emitted >200 verts bypassing 168-vert 4KB page cap");
    bool foundMeshBatch = false;
    for (const auto& b : pkt->mainBatches) {
        if (b.isIndexedDynamicMesh && b.vertexCount == 240u && b.indexCount == indices.size() && b.imageSlotId == 7u) {
            foundMeshBatch = true;
            break;
        }
    }
    Check(foundMeshBatch, "RenderFramePacket contains single indexed DynamicMesh batch");

    // 3. Verify VisualWorld::MotionScene node auto-releases MotionInstance on DestroyNode
    VisualWorld world;
    const VisualNodeId nodeId = CreateMotionSceneNode(world);
    auto doc = BuildCombatTestDoc(10.0f, 110.0f);
    auto& rt = MotionRuntime(world);
    const MotionInstanceHandle mh = rt.CreateInstance(doc, 0u, 0u);
    if (VisualNode* vn = world.GetNode(nodeId)) {
        vn->extensionRole = kMotionRoleScene;
        vn->extensionInstanceIndex = mh.index;
        vn->extensionInstanceGen = mh.generation;
    }
    Check(rt.IsAlive(mh), "MotionInstance attached to MotionScene node is alive");
    world.DestroyNode(nodeId);
    Check(!rt.IsAlive(mh), "Destroying MotionScene VisualNode auto-destroys MotionInstance");
    rt.FlushDeferredDestroys();
    Check(rt.LiveInstanceCount() == 0u, "Deferred destroy reclaimed MotionInstance cleanly");
}

void TestMotionSceneRenderAndBoneSlotTracking() {
    using namespace aero;
    using namespace aero::motion;

    // Build an .amob scene with a Rect shape, a Custom cubic-Bezier polygon shape, and a Stroke + X animation
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.name = b.InternString("HeroStage");
    ab.width = 400.0f;
    ab.height = 300.0f;
    ab.nodesRange = {0u, 2u};
    ab.clipsRange = {0u, 1u};
    ab.defaultClipIdx = 0u;
    b.artboards.push_back(ab);

    // Node 0: animated parent bone/shape (rect)
    MotionPathDef rectPath{};
    rectPath.kind = MotionPathKind::Rectangle;
    rectPath.width = 80.0f;
    rectPath.height = 40.0f;
    rectPath.radiusTL = 8.0f;
    b.paths.push_back(rectPath);

    MotionPaintDef fillPaint{};
    fillPaint.style = MotionPaintStyle::Solid;
    fillPaint.solidArgb = 0xFF33AAFFu;
    fillPaint.isStroke = 0u;
    b.paints.push_back(fillPaint);

    MotionNodeDef rootNode{};
    rootNode.name = b.InternString("HeroRoot");
    rootNode.kind = MotionNodeKind::Shape;
    rootNode.x = 50.0f;
    rootNode.y = 60.0f;
    rootNode.pathsRange = {0u, 1u};
    rootNode.paintsRange = {0u, 1u};
    b.nodes.push_back(rootNode);

    // Node 1: child polygon shape with fill + thin stroke
    MotionPathVertexDef pv0{}; pv0.x = 0.0f;  pv0.y = 0.0f;
    MotionPathVertexDef pv1{}; pv1.x = 40.0f; pv1.y = 0.0f;
    MotionPathVertexDef pv2{}; pv2.x = 20.0f; pv2.y = 35.0f;
    b.pathVertices.push_back(pv0);
    b.pathVertices.push_back(pv1);
    b.pathVertices.push_back(pv2);

    MotionPathDef triPath{};
    triPath.kind = MotionPathKind::Points;
    triPath.closed = 1u;
    triPath.verticesRange = {0u, 3u};
    b.paths.push_back(triPath);

    MotionPaintDef triFill{};
    triFill.style = MotionPaintStyle::Solid;
    triFill.solidArgb = 0xFFFF6622u;
    triFill.isStroke = 0u;
    b.paints.push_back(triFill);

    MotionPaintDef thinStroke{};
    thinStroke.style = MotionPaintStyle::Solid;
    thinStroke.solidArgb = 0xFFFFFFFFu;
    thinStroke.isStroke = 1u;
    thinStroke.strokeThickness = 1.0f;
    b.paints.push_back(thinStroke);

    MotionNodeDef handNode{};
    handNode.name = b.InternString("Hand_R");
    handNode.kind = MotionNodeKind::Shape;
    handNode.parentNodeIdx = 0u;
    handNode.x = 25.0f;
    handNode.y = 10.0f;
    handNode.pathsRange = {1u, 1u};
    handNode.paintsRange = {1u, 2u};
    b.nodes.push_back(handNode);

    // Clip 0: animate HeroRoot.X from 50 -> 150 over 1.0s
    MotionKeyFrameDef k0{}; k0.timeSec = 0.0f; k0.scalarValue = 50.0f;
    MotionKeyFrameDef k1{}; k1.timeSec = 1.0f; k1.scalarValue = 150.0f;
    b.keyFrames.push_back(k0);
    b.keyFrames.push_back(k1);
    MotionTrackDef tr{};
    tr.targetNodeIdx = 0u;
    tr.propTarget = MotionPropTarget::X;
    tr.keyFramesRange = {0u, 2u};
    b.tracks.push_back(tr);
    MotionClipDef clip{};
    clip.name = b.InternString("Move");
    clip.durationSec = 1.0f;
    clip.loopMode = MotionLoopMode::Loop;
    clip.tracksRange = {0u, 1u};
    b.clips.push_back(clip);

    auto owner = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*owner), "BuildOwner for MotionScene render test");

    VisualWorld world;
    const VisualNodeId rootId = world.CreateNode(VisualKind::Box);
    world.SetRoot(rootId);
    const VisualNodeId mvId = CreateMotionSceneNode(world);
    world.AddChild(rootId, mvId);
    Check(SetMotionDocument(world, mvId, owner), "SetMotionDocument succeeds");
    Check(PlayMotionClip(world, mvId, 0u, 0.0f), "PlayMotionClip succeeds");

    float natW = 0.0f, natH = 0.0f;
    Check(GetMotionNaturalSize(world, mvId, natW, natH) && natW == 400.0f && natH == 300.0f,
          "GetMotionNaturalSize returns Artboard dimensions");

    world.UpdateLayout(400.0f, 300.0f);
    Check(MotionRuntime(world).StepDeterministic(0.5f), "MotionRuntime advances clip by 0.5s");

    float hx = 0.0f, hy = 0.0f, hrot = 0.0f, hsx = 1.0f, hsy = 1.0f;
    Check(GetMotionNodeTransform(world, mvId, "Hand_R", hx, hy, hrot, hsx, hsy),
          "GetMotionNodeTransform resolves child bone Hand_R");
    Check(std::fabs(hx - 125.0f) < 1.0f && std::fabs(hy - 70.0f) < 1.0f,
          "Hand_R inherits animated parent HeroRoot.X=100 + local 25 = 125");

    // Render in GPU Stencil mode and Software/DynamicMesh mode
    VisualRenderAdapter adapter;
    PagedRenderTree gpuTree;
    gpuTree.SetUseGpuVectorStencil(true);
    const std::size_t gpuNodes = adapter.BuildPagedRenderTree(world, nullptr, gpuTree);
    Check(gpuNodes >= 3u, "MotionScene emits render nodes in GPU Stencil mode");

    PagedRenderTree swTree;
    swTree.SetUseGpuVectorStencil(false);
    const std::size_t swNodes = adapter.BuildPagedRenderTree(world, nullptr, swTree);
    Check(swNodes >= 2u && !swTree.DynamicMeshDraws().empty(),
          "MotionScene emits render nodes and indexed DynamicMesh in SW mode");

    // Verify SetMotionSource loads a real precompiled .amob file onto a VisualKind::MotionScene node
    const std::filesystem::path amobFile =
        std::filesystem::path(AERO_SAMPLES_DIR) / "Rive" / "Data" / "logo.amob";
    if (std::filesystem::exists(amobFile)) {
        const VisualNodeId amobNode = CreateMotionSceneNode(world);
        world.AddChild(rootId, amobNode);
        Check(SetMotionSource(world, amobNode, amobFile.string()),
              "SetMotionSource decodes & attaches precompiled .amob file");
        world.UpdateLayout(400.0f, 300.0f);
        PagedRenderTree amobTree;
        amobTree.SetUseGpuVectorStencil(true);
        const std::size_t amobNodes = adapter.BuildPagedRenderTree(world, nullptr, amobTree);
        Check(amobNodes > 0u, "MotionScene renders precompiled .amob file into PagedRenderTree");
    }
}

void TestMilestone2EventsCollidersAndMotionStage() {
    using namespace aero;
    using namespace aero::motion;

    // 1. Build Attacker .amob: animated SwordArm bone + OBB Hitbox (role=0) + Timeline Event at 0.15s
    auto attackerDoc = std::make_shared<MotionDocumentOwner>();
    {
        MotionDocumentBuilder b;
        MotionArtboardDef ab{};
        ab.name = b.InternString("Attacker");
        ab.width = 200.0f;
        ab.height = 200.0f;
        ab.nodesRange = {0u, 1u};
        ab.clipsRange = {0u, 1u};
        ab.defaultClipIdx = 0u;
        b.artboards.push_back(ab);

        MotionPathDef bladeRect{};
        bladeRect.kind = MotionPathKind::Rectangle;
        bladeRect.width = 40.0f;
        bladeRect.height = 16.0f;
        b.paths.push_back(bladeRect);

        MotionPaintDef bladePaint{};
        bladePaint.style = MotionPaintStyle::Solid;
        bladePaint.solidArgb = 0xFFFF4444u;
        b.paints.push_back(bladePaint);

        MotionNodeDef swordArm{};
        swordArm.name = b.InternString("SwordArm");
        swordArm.kind = MotionNodeKind::Shape;
        swordArm.x = 20.0f;
        swordArm.y = 100.0f;
        swordArm.pathsRange = {0u, 1u};
        swordArm.paintsRange = {0u, 1u};
        b.nodes.push_back(swordArm);

        MotionColliderDef hitbox{};
        hitbox.name = b.InternString("SwordHitbox");
        hitbox.boneNodeIdx = 0u;
        hitbox.shape = MotionColliderShape::Obb;
        hitbox.role = 0u; // Hitbox
        hitbox.layerMask = 0x0001u;
        hitbox.offsetX = 0.0f;
        hitbox.offsetY = 0.0f;
        hitbox.halfW = 24.0f;
        hitbox.halfH = 10.0f;
        hitbox.rotationRad = 0.25f;
        b.colliders.push_back(hitbox);

        // Clip 0: Slash moves SwordArm.X from 20 -> 140 over 0.4s and fires Evt_SlashImpact at 0.15s
        MotionKeyFrameDef k0{}; k0.timeSec = 0.0f; k0.scalarValue = 20.0f;
        MotionKeyFrameDef k1{}; k1.timeSec = 0.4f; k1.scalarValue = 140.0f;
        b.keyFrames.push_back(k0);
        b.keyFrames.push_back(k1);
        MotionTrackDef tr{};
        tr.targetNodeIdx = 0u;
        tr.propTarget = MotionPropTarget::X;
        tr.keyFramesRange = {0u, 2u};
        b.tracks.push_back(tr);

        MotionEventKeyDef ev{};
        ev.name = b.InternString("Evt_SlashImpact");
        ev.timeSec = 0.15f;
        ev.eventId = 77;
        ev.intArg = 150;
        ev.floatArg = 1.75f;
        ev.stringArg = b.InternString("crit_slash");
        b.eventKeys.push_back(ev);

        MotionClipDef clip{};
        clip.name = b.InternString("Slash");
        clip.durationSec = 0.4f;
        clip.loopMode = MotionLoopMode::OneShot;
        clip.tracksRange = {0u, 1u};
        clip.eventsRange = {0u, 1u};
        b.clips.push_back(clip);

        Check(b.BuildOwner(*attackerDoc), "BuildOwner for Milestone 2 Attacker doc");
    }

    // 2. Build Defender .amob: Body bone + Circle Hurtbox (role=1) + Capsule Trigger (role=2)
    auto defenderDoc = std::make_shared<MotionDocumentOwner>();
    {
        MotionDocumentBuilder b;
        MotionArtboardDef ab{};
        ab.name = b.InternString("Defender");
        ab.width = 200.0f;
        ab.height = 200.0f;
        ab.nodesRange = {0u, 1u};
        b.artboards.push_back(ab);

        MotionPathDef bodyCircle{};
        bodyCircle.kind = MotionPathKind::Ellipse;
        bodyCircle.width = 36.0f;
        bodyCircle.height = 36.0f;
        b.paths.push_back(bodyCircle);

        MotionPaintDef bodyPaint{};
        bodyPaint.style = MotionPaintStyle::Solid;
        bodyPaint.solidArgb = 0xFF4488FFu;
        b.paints.push_back(bodyPaint);

        MotionNodeDef body{};
        body.name = b.InternString("Body");
        body.kind = MotionNodeKind::Shape;
        body.x = 20.0f;
        body.y = 100.0f;
        body.pathsRange = {0u, 1u};
        body.paintsRange = {0u, 1u};
        b.nodes.push_back(body);

        MotionColliderDef hurtbox{};
        hurtbox.name = b.InternString("BodyHurtbox");
        hurtbox.boneNodeIdx = 0u;
        hurtbox.shape = MotionColliderShape::Circle;
        hurtbox.role = 1u; // Hurtbox
        hurtbox.layerMask = 0x0001u;
        hurtbox.halfW = 18.0f;
        hurtbox.halfH = 18.0f;
        b.colliders.push_back(hurtbox);

        MotionColliderDef aura{};
        aura.name = b.InternString("AuraTrigger");
        aura.boneNodeIdx = 0u;
        aura.shape = MotionColliderShape::Capsule;
        aura.role = 2u; // Trigger
        aura.layerMask = 0x0002u;
        aura.offsetY = 45.0f;
        aura.halfW = 10.0f;
        aura.halfH = 26.0f;
        b.colliders.push_back(aura);

        Check(b.BuildOwner(*defenderDoc), "BuildOwner for Milestone 2 Defender doc");
    }

    // 3. Assemble MotionStage with parallax background + Attacker + Defender
    VisualWorld world;
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const VisualNodeId stageId = CreateMotionStageNode(world);
    world.SetRoot(stageId);
    world.SetLayoutMode(stageId, LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);

    const VisualNodeId bgId = world.CreateNode(VisualKind::Box);
    world.AddChild(stageId, bgId);
    world.SetCanvasOffsets(bgId, 0.0f, 0.0f, kNan, kNan);
    world.SetSize(bgId, 800.0f, 600.0f);
    world.SetBoxColors(bgId, 0xFF1A2230u, 0u);
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    Check(ext != nullptr && ext->SetStageLayerParallax(world, bgId, 0.5f, 0.5f), "SetStageLayerParallax succeeds");
    const auto bgPar = ext->GetStageLayerParallax(bgId);
    Check(std::fabs(bgPar.first - 0.5f) < 1e-4f && std::fabs(bgPar.second - 0.5f) < 1e-4f,
          "GetStageLayerParallax returns (0.5, 0.5)");

    const VisualNodeId attackerId = CreateMotionSceneNode(world);
    world.AddChild(stageId, attackerId);
    world.SetCanvasOffsets(attackerId, 0.0f, 0.0f, kNan, kNan);
    world.SetSize(attackerId, 200.0f, 200.0f);
    Check(SetMotionDocument(world, attackerId, attackerDoc), "Attach Attacker MotionDocument");
    SetMotionStretch(world, attackerId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu); // 1:1 world units
    Check(PlayMotionClip(world, attackerId, 0u, 0.0f), "Start Attacker Slash clip");

    const VisualNodeId defenderId = CreateMotionSceneNode(world);
    world.AddChild(stageId, defenderId);
    world.SetCanvasOffsets(defenderId, 130.0f, 0.0f, kNan, kNan);
    world.SetSize(defenderId, 200.0f, 200.0f);
    Check(SetMotionDocument(world, defenderId, defenderDoc), "Attach Defender MotionDocument");
    SetMotionStretch(world, defenderId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu);

    // Register C++ synchronous event listener too
    std::vector<VisualMotionEvent> callbackEvents;
    SetMotionEventCallback(world, [&](const VisualMotionEvent& e) {
        callbackEvents.push_back(e);
    });

    // Initial layout with default camera (identity at viewport 800x600, camera=(400,300) centered)
    SetStageCamera(world, stageId, 400.0f, 300.0f, 1.0f, 0.0f);
    world.UpdateLayout(800.0f, 600.0f);

    // At t=0.0s, SwordArm is at x=20 while Defender Body is at world x=150 -> NO overlap
    std::vector<VisualMotionOverlapHit> hits;
    Check(QueryMotionOverlaps(world, stageId, 0x0001u, 0u, 1u, hits) == 0u,
          "No Hitbox/Hurtbox overlap at t=0.0s before slash reaches defender");

    // Step to t=0.20s -> Evt_SlashImpact (at 0.15s) fires synchronously on this exact step!
    Check(MotionRuntime(world).StepDeterministic(0.20f), "StepDeterministic 0.20s");
    const std::size_t pumped = PumpMotionEvents(world);
    Check(pumped == 1u && callbackEvents.size() == 1u,
          "PumpMotionEvents drained Evt_SlashImpact synchronously on firing frame");
    const std::size_t consumed = ext->BeginConsumeMotionEvents();
    Check(consumed == 1u, "BeginConsumeMotionEvents exposes 1 pending event for script");
    if (const VisualMotionEvent* ev = ext->GetConsumedMotionEvent(0u)) {
        Check(ev->nodeId == attackerId && ev->eventId == 77 && ev->name == "Evt_SlashImpact" &&
                  ev->intArg == 150 && std::fabs(ev->floatArg - 1.75f) < 1e-4f &&
                  ev->stringArg == "crit_slash",
              "Consumed VisualMotionEvent carries exact owner, id, name, int/float/string args");
    } else {
        Check(false, "GetConsumedMotionEvent(0) returned non-null");
    }
    Check(ext->BeginConsumeMotionEvents() == 0u, "Second BeginConsumeMotionEvents is empty (no double dispatch)");

    // Step another 0.15s (t=0.35s) -> SwordArm.X = 20 + 120*(0.35/0.40) = 125; halfW=24 reaches 149 vs Body center 150 r=18 -> HIT!
    Check(MotionRuntime(world).StepDeterministic(0.15f), "StepDeterministic to t=0.35s");
    const std::size_t hitCount = QueryMotionOverlaps(world, stageId, 0x0001u, 0u, 1u, hits);
    Check(hitCount == 1u, "Bone-synced OBB Hitbox overlaps Defender Circle Hurtbox at t=0.35s");
    if (hitCount == 1u) {
        Check(hits[0].nodeA == attackerId && hits[0].nodeB == defenderId &&
                  hits[0].nameA == "SwordHitbox" && hits[0].nameB == "BodyHurtbox" &&
                  hits[0].penetration > 0.0f,
              "Overlap hit reports exact nodes, collider names, and positive penetration");
    }
    const std::size_t cachedCount = ext->QueryMotionOverlapsCached(world, stageId, 0x0001u, 0u, 1u);
    Check(cachedCount == 1u && ext->GetCachedMotionOverlap(0u) != nullptr &&
              ext->GetCachedMotionOverlap(0u)->nameA == "SwordHitbox",
          "QueryMotionOverlapsCached matches FFI query contract");

    // Point-hit tests (Circle Hurtbox & Capsule Trigger)
    std::string ptCollider;
    Check(QueryMotionPointHit(world, defenderId, Point{150.0f, 100.0f}, 0x0001u, ptCollider) &&
              ptCollider == "BodyHurtbox",
          "QueryMotionPointHit hits Circle BodyHurtbox at defender world center");
    Check(QueryMotionPointHit(world, defenderId, Point{150.0f, 148.0f}, 0x0002u, ptCollider) &&
              ptCollider == "AuraTrigger",
          "QueryMotionPointHit hits Capsule AuraTrigger on layer 0x0002");
    Check(!QueryMotionPointHit(world, defenderId, Point{500.0f, 500.0f}, 0xFFFFu, ptCollider),
          "QueryMotionPointHit returns false for point outside colliders");

    // 4. Verify MotionStage Camera pan/zoom/rotation + ScreenToWorld / WorldToScreen + Parallax transform
    Check(SetStageCamera(world, stageId, 100.0f, 50.0f, 2.0f, 30.0f),
          "SetStageCamera(100, 50, zoom=2, rot=30deg) succeeds");
    world.UpdateLayout(800.0f, 600.0f);

    const Point camScreen = StageWorldToScreen(world, stageId, Point{100.0f, 50.0f});
    Check(std::fabs(camScreen.x - 400.0f) < 1e-2f && std::fabs(camScreen.y - 300.0f) < 1e-2f,
          "MotionStage camera target (100,50) maps exactly to stage viewport center (400,300)");

    const Point testWorld{225.0f, 115.0f};
    const Point testScreen = StageWorldToScreen(world, stageId, testWorld);
    const Point roundTripWorld = StageScreenToWorld(world, stageId, testScreen);
    Check(std::fabs(roundTripWorld.x - testWorld.x) < 1e-2f &&
              std::fabs(roundTripWorld.y - testWorld.y) < 1e-2f,
          "StageWorldToScreen -> StageScreenToWorld round-trip preserves coordinates under zoom+rotation");

    const VisualNode* bgNode = world.GetNode(bgId);
    const VisualNode* atkNode = world.GetNode(attackerId);
    Check(bgNode != nullptr && atkNode != nullptr &&
              std::fabs(bgNode->layout.worldTransform.tx - atkNode->layout.worldTransform.tx) > 10.0f,
          "Parallax layer (0.5, 0.5) receives distinct camera translation from gameplay layer (1.0, 1.0)");

    // Verify overlaps still work accurately under non-identity MotionStage camera (zoom=2, rot=30deg)!
    hits.clear();
    Check(QueryMotionOverlaps(world, stageId, 0x0001u, 0u, 1u, hits) == 1u,
          "Bone-synced OBB/Circle narrow-phase remains invariant under MotionStage zoom + rotation");

    // Verify VisualRenderAdapter renders the MotionStage + MotionScene actors cleanly
    VisualRenderAdapter adapter;
    PagedRenderTree stageTree;
    stageTree.SetUseGpuVectorStencil(true);
    const std::size_t renderedNodes = adapter.BuildPagedRenderTree(world, nullptr, stageTree);
    Check(renderedNodes >= 3u, "VisualRenderAdapter emits MotionStage background and MotionScene actors");
}

void TestMilestone4IkAimConstraintsAndSkinnedMesh() {
    using namespace aero;
    using namespace aero::motion;

    auto buildRig = [](bool invertBend) {
        MotionDocumentBuilder b;

        // 0: UpperArm (at 0,0, L1=100)
        {
            MotionNodeDef n{};
            n.name = b.InternString("UpperArm");
            n.kind = MotionNodeKind::Bone;
            n.x = 0.0f;
            n.y = 0.0f;
            n.boneLength = 100.0f;
            b.nodes.push_back(n);
        }
        // 1: Forearm (child of UpperArm at (100,0), L2=100)
        {
            MotionNodeDef n{};
            n.name = b.InternString("Forearm");
            n.kind = MotionNodeKind::Bone;
            n.parentNodeIdx = 0u;
            n.x = 100.0f;
            n.y = 0.0f;
            n.boneLength = 100.0f;
            b.nodes.push_back(n);
        }
        // 2: HandTip (child of Forearm at (100,0))
        {
            MotionNodeDef n{};
            n.name = b.InternString("HandTip");
            n.kind = MotionNodeKind::Socket;
            n.parentNodeIdx = 1u;
            n.x = 100.0f;
            n.y = 0.0f;
            b.nodes.push_back(n);
        }
        // 3: IkTarget (initial (100, 100))
        {
            MotionNodeDef n{};
            n.name = b.InternString("IkTarget");
            n.kind = MotionNodeKind::Bone;
            n.x = 100.0f;
            n.y = 100.0f;
            b.nodes.push_back(n);
        }
        // 4: HeadAim (unclamped LookAt -> IkTarget)
        {
            MotionNodeDef n{};
            n.name = b.InternString("HeadAim");
            n.kind = MotionNodeKind::Bone;
            n.x = 0.0f;
            n.y = 0.0f;
            b.nodes.push_back(n);
        }
        // 5: HeadAimClamped (clamped LookAt [-0.5, +0.5] -> IkTarget)
        {
            MotionNodeDef n{};
            n.name = b.InternString("HeadAimClamped");
            n.kind = MotionNodeKind::Bone;
            n.x = 0.0f;
            n.y = 0.0f;
            b.nodes.push_back(n);
        }
        // 6: LeashNode (Distance max=50 from UpperArm at (0,0))
        {
            MotionNodeDef n{};
            n.name = b.InternString("LeashNode");
            n.kind = MotionNodeKind::Bone;
            n.x = 200.0f;
            n.y = 0.0f;
            b.nodes.push_back(n);
        }
        // 7: SkinnedArmMesh (ImageMesh owner)
        {
            MotionNodeDef n{};
            n.name = b.InternString("SkinnedArmMesh");
            n.kind = MotionNodeKind::ImageMesh;
            b.nodes.push_back(n);
        }
        // 8: SkinnedRibbonShape (bone-deformed vector Shape path)
        {
            MotionPathVertexDef pv0{}; pv0.x = 0.0f;   pv0.y = -10.0f; pv0.vertexFlags = 8u; pv0.boneIndicesPacked = 0u; pv0.boneWeightsPacked = 255u;
            MotionPathVertexDef pv1{}; pv1.x = 200.0f; pv1.y = -10.0f; pv1.vertexFlags = 8u; pv1.boneIndicesPacked = 1u; pv1.boneWeightsPacked = 255u;
            MotionPathVertexDef pv2{}; pv2.x = 200.0f; pv2.y =  10.0f; pv2.vertexFlags = 8u; pv2.boneIndicesPacked = 1u; pv2.boneWeightsPacked = 255u;
            MotionPathVertexDef pv3{}; pv3.x = 0.0f;   pv3.y =  10.0f; pv3.vertexFlags = 8u; pv3.boneIndicesPacked = 0u; pv3.boneWeightsPacked = 255u;
            b.pathVertices.push_back(pv0);
            b.pathVertices.push_back(pv1);
            b.pathVertices.push_back(pv2);
            b.pathVertices.push_back(pv3);

            MotionPathDef sp{};
            sp.kind = MotionPathKind::Points;
            sp.closed = 1u;
            sp.verticesRange = {0u, 4u};
            sp.skinBonesRange = {0u, 2u};
            b.paths.push_back(sp);

            MotionPaintDef pt{};
            pt.style = MotionPaintStyle::Solid;
            pt.solidArgb = 0xFF38BDF8u;
            b.paints.push_back(pt);

            MotionNodeDef n{};
            n.name = b.InternString("SkinnedRibbonShape");
            n.kind = MotionNodeKind::Shape;
            n.pathsRange = {0u, 1u};
            n.paintsRange = {0u, 1u};
            b.nodes.push_back(n);
        }

        // Skin bones palette: 0=UpperArm (invBind=I), 1=Forearm (invBind=T(-100,0))
        {
            MotionSkinBoneDef sb0{};
            sb0.boneNodeIdx = 0u;
            b.skinBones.push_back(sb0);

            MotionSkinBoneDef sb1{};
            sb1.boneNodeIdx = 1u;
            sb1.invBindMulSkinBind.tx = -100.0f;
            sb1.invBindMulSkinBind.ty = 0.0f;
            b.skinBones.push_back(sb1);
        }

        // 4-vertex LBS SkinnedMesh
        {
            MotionMeshVertexDef v0{}; v0.x = 0.0f;   v0.y = 0.0f;  v0.u = 0.0f; v0.v = 0.0f; v0.boneIdx[0] = 0u; v0.boneWeight[0] = 255u;
            MotionMeshVertexDef v1{}; v1.x = 100.0f; v1.y = 0.0f;  v1.u = 0.5f; v1.v = 0.0f; v1.boneIdx[0] = 0u; v1.boneIdx[1] = 1u; v1.boneWeight[0] = 128u; v1.boneWeight[1] = 127u;
            MotionMeshVertexDef v2{}; v2.x = 200.0f; v2.y = 0.0f;  v2.u = 1.0f; v2.v = 0.0f; v2.boneIdx[0] = 1u; v2.boneWeight[0] = 255u;
            MotionMeshVertexDef v3{}; v3.x = 200.0f; v3.y = 20.0f; v3.u = 1.0f; v3.v = 1.0f; v3.boneIdx[0] = 1u; v3.boneWeight[0] = 255u;
            b.meshVertices.push_back(v0);
            b.meshVertices.push_back(v1);
            b.meshVertices.push_back(v2);
            b.meshVertices.push_back(v3);
            b.meshIndices = {0u, 1u, 3u, 1u, 2u, 3u};

            MotionMeshDef md{};
            md.ownerNodeIdx = 7u;
            md.verticesRange = {0u, 4u};
            md.indicesRange = {0u, 6u};
            md.skinBonesRange = {0u, 2u};
            b.meshes.push_back(md);
        }

        // Constraints: 2-Bone IK + LookAt + Clamped LookAt + Distance
        {
            MotionConstraintDef ik{};
            ik.kind = MotionConstraintKind::IkTwoBone;
            ik.ownerNodeIdx = 0u; // UpperArm
            ik.auxNodeIdx = 1u;   // Forearm
            ik.targetNodeIdx = 3u; // IkTarget
            ik.strength = 1.0f;
            ik.flags = invertBend ? 8u : 0u;
            b.constraints.push_back(ik);

            MotionConstraintDef aim{};
            aim.kind = MotionConstraintKind::LookAt;
            aim.ownerNodeIdx = 4u;
            aim.targetNodeIdx = 3u;
            aim.strength = 1.0f;
            b.constraints.push_back(aim);

            MotionConstraintDef aimClamped{};
            aimClamped.kind = MotionConstraintKind::LookAt;
            aimClamped.ownerNodeIdx = 5u;
            aimClamped.targetNodeIdx = 3u;
            aimClamped.strength = 1.0f;
            aimClamped.minVal = -0.5f;
            aimClamped.maxVal = 0.5f;
            b.constraints.push_back(aimClamped);

            MotionConstraintDef dist{};
            dist.kind = MotionConstraintKind::Distance;
            dist.ownerNodeIdx = 6u;
            dist.targetNodeIdx = 0u;
            dist.strength = 1.0f;
            dist.maxVal = 50.0f;
            b.constraints.push_back(dist);
        }

        MotionArtboardDef ab{};
        ab.name = b.InternString("IkSkinRig");
        ab.width = 400.0f;
        ab.height = 400.0f;
        ab.nodesRange = {0u, static_cast<std::uint32_t>(b.nodes.size())};
        b.artboards.push_back(ab);

        auto owner = std::make_shared<MotionDocumentOwner>();
        Check(b.BuildOwner(*owner), "BuildOwner for Milestone 4 IK & SkinnedMesh rig");
        return owner;
    };

    // 1. Test normal-bend 2-Bone IK, LookAt, Clamped LookAt, Distance, and LBS SkinnedMesh
    VisualWorld world;
    const VisualNodeId rootId = world.CreateNode(VisualKind::Box);
    world.SetRoot(rootId);
    const VisualNodeId rigId = CreateMotionSceneNode(world);
    world.AddChild(rootId, rigId);
    Check(SetMotionDocument(world, rigId, buildRig(false)), "Attach IK+SkinnedMesh MotionDocument");
    SetMotionStretch(world, rigId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu);
    world.UpdateLayout(400.0f, 400.0f);

    float tx = 0.0f, ty = 0.0f, trot = 0.0f, tsx = 1.0f, tsy = 1.0f;
    Check(GetMotionNodeTransform(world, rigId, "HandTip", tx, ty, trot, tsx, tsy),
          "Resolve HandTip world transform after initial 2-Bone IK solve");
    Check(std::fabs(tx - 100.0f) < 0.1f && std::fabs(ty - 100.0f) < 0.1f,
          "2-Bone IK places HandTip accurately at IkTarget (100, 100)");

    float ex = 0.0f, ey = 0.0f, erot = 0.0f;
    Check(GetMotionNodeTransform(world, rigId, "Forearm", ex, ey, erot, tsx, tsy),
          "Resolve Forearm elbow position");
    Check(std::fabs(ex - 100.0f) < 0.1f && std::fabs(ey - 0.0f) < 0.1f,
          "Normal-bend elbow sits at (100, 0)");

    // Verify Distance constraint pulled LeashNode from (200,0) -> (50,0)
    float lx = 0.0f, ly = 0.0f, lrot = 0.0f;
    Check(GetMotionNodeTransform(world, rigId, "LeashNode", lx, ly, lrot, tsx, tsy) &&
              std::fabs(lx - 50.0f) < 0.1f && std::fabs(ly) < 0.1f,
          "Distance constraint clamped LeashNode to maxVal=50");

    // Verify 4-bone LBS SkinnedMesh deformation at IK pose (Upper=0, Forearm=+90deg at (100,0))
    const VisualNode* rigVn = world.GetNode(rigId);
    const MotionInstanceHandle rigHandle{rigVn->extensionInstanceIndex, rigVn->extensionInstanceGen};
    std::vector<float> skinXY;
    Check(MotionRuntime(world).EvaluateSkinnedMeshVertices(rigHandle, 0u, skinXY) && skinXY.size() == 8u,
          "EvaluateSkinnedMeshVertices computed 4 deformed vertices");
    Check(std::fabs(skinXY[0] - 0.0f) < 0.1f && std::fabs(skinXY[1] - 0.0f) < 0.1f,
          "LBS v0 (100% UpperArm) stays at (0, 0)");
    Check(std::fabs(skinXY[2] - 100.0f) < 0.1f && std::fabs(skinXY[3] - 0.0f) < 0.1f,
          "LBS v1 (50/50 elbow joint) stays cleanly at (100, 0)");
    Check(std::fabs(skinXY[4] - 100.0f) < 0.1f && std::fabs(skinXY[5] - 100.0f) < 0.1f,
          "LBS v2 (100% Forearm tip) deforms cleanly to (100, 100)");
    Check(std::fabs(skinXY[6] - 80.0f) < 0.1f && std::fabs(skinXY[7] - 100.0f) < 0.1f,
          "LBS v3 (100% Forearm +20Y) rotates +90deg around elbow to (80, 100)");

    // Procedural target override -> moves IK target to (0, 140) and checks HandTip + LookAt + Clamped LookAt
    Check(SetMotionNodeTarget(world, rigId, "IkTarget", 0.0f, 140.0f),
          "SetMotionNodeTarget moves IkTarget to (0, 140)");
    Check(GetMotionNodeTransform(world, rigId, "HandTip", tx, ty, trot, tsx, tsy) &&
              std::fabs(tx - 0.0f) < 0.2f && std::fabs(ty - 140.0f) < 0.2f,
          "Procedural SetMotionNodeTarget drives 2-Bone IK HandTip to (0, 140)");

    float aimX = 0.0f, aimY = 0.0f, aimRot = 0.0f, clampedRot = 0.0f;
    Check(GetMotionNodeTransform(world, rigId, "HeadAim", aimX, aimY, aimRot, tsx, tsy) &&
              std::fabs(aimRot - 1.5707963f) < 1e-2f,
          "LookAt Aim constraint points HeadAim straight down (+pi/2 rad) toward (0, 140)");
    Check(GetMotionNodeTransform(world, rigId, "HeadAimClamped", aimX, aimY, clampedRot, tsx, tsy) &&
              std::fabs(clampedRot - 0.5f) < 1e-2f,
          "LookAt Aim constraint clamps HeadAimClamped cleanly to maxVal=+0.5 rad");

    // Out-of-reach clamping: IkTarget at (500, 0) -> HandTip extends cleanly to (200, 0)
    Check(SetMotionNodeTarget(world, rigId, "IkTarget", 500.0f, 0.0f), "Move IkTarget beyond max reach");
    Check(GetMotionNodeTransform(world, rigId, "HandTip", tx, ty, trot, tsx, tsy) &&
              std::fabs(tx - 200.0f) < 0.2f && std::fabs(ty) < 0.2f,
          "2-Bone IK clamps beyond-reach target cleanly at max extension (200, 0)");

    // Render both SkinnedMesh and SkinnedPath in VisualRenderAdapter (GPU Stencil & SW modes)
    VisualRenderAdapter adapter;
    PagedRenderTree treeGpu;
    treeGpu.SetUseGpuVectorStencil(true);
    const std::size_t nGpu = adapter.BuildPagedRenderTree(world, nullptr, treeGpu);
    Check(nGpu >= 2u && !treeGpu.DynamicMeshDraws().empty(),
          "VisualRenderAdapter emits SkinnedMesh DynamicMeshDraw and SkinnedPath in GPU Stencil mode");

    PagedRenderTree treeSw;
    treeSw.SetUseGpuVectorStencil(false);
    const std::size_t nSw = adapter.BuildPagedRenderTree(world, nullptr, treeSw);
    Check(nSw >= 2u && treeSw.DynamicMeshDraws().size() >= 2u,
          "VisualRenderAdapter emits both SkinnedMesh and SkinnedPath in SW mode");

    // 2. Test invertBend flag (elbow flips to (0, 100) while HandTip still hits (100, 100))
    const VisualNodeId invId = CreateMotionSceneNode(world);
    world.AddChild(rootId, invId);
    Check(SetMotionDocument(world, invId, buildRig(true)), "Attach invertBend IK rig");
    Check(GetMotionNodeTransform(world, invId, "HandTip", tx, ty, trot, tsx, tsy) &&
              std::fabs(tx - 100.0f) < 0.1f && std::fabs(ty - 100.0f) < 0.1f,
          "invertBend 2-Bone IK still hits IkTarget (100, 100)");
    Check(GetMotionNodeTransform(world, invId, "Forearm", ex, ey, erot, tsx, tsy) &&
              std::fabs(ex - 0.0f) < 0.1f && std::fabs(ey - 100.0f) < 0.1f,
          "invertBend flips Forearm elbow cleanly to opposite side (0, 100)");
}

void TestSpriteSlotAttachmentAndClipGroups() {
    using namespace aero::motion;
    MotionDocumentBuilder b;

    MotionArtboardDef ab{};
    ab.name = b.InternString("SpriteHero");
    ab.width = 256.0f;
    ab.height = 256.0f;
    ab.nodesRange = {0u, 1u};
    ab.clipsRange = {0u, 1u};
    ab.defaultClipIdx = 0u;
    b.artboards.push_back(ab);

    MotionNodeDef slotNode{};
    slotNode.name = b.InternString("BodySprite");
    slotNode.kind = MotionNodeKind::Slot;
    b.nodes.push_back(slotNode);

    MotionSlotDef sl{};
    sl.name = b.InternString("BodySlot");
    sl.anchorNodeIdx = 0u;
    sl.defaultAttachmentIdx = 0u;
    b.slots.push_back(sl);

    MotionSpriteFrameDef f0{};
    f0.textureUri = b.InternString("textures/CyberAtlas.png");
    f0.sliceName = b.InternString("Atk_01");
    f0.ownerNodeIdx = 0u;
    b.spriteFrames.push_back(f0);

    MotionSpriteFrameDef f1{};
    f1.textureUri = b.InternString("textures/CyberAtlas.png");
    f1.sliceName = b.InternString("Atk_02");
    f1.ownerNodeIdx = 0u;
    b.spriteFrames.push_back(f1);

    MotionKeyFrameDef kf0{};
    kf0.timeSec = 0.0f;
    kf0.scalarValue = 0.0f;
    kf0.interpKind = MotionInterpKind::Hold;
    b.keyFrames.push_back(kf0);

    MotionKeyFrameDef kf1{};
    kf1.timeSec = 0.1f;
    kf1.scalarValue = 1.0f;
    kf1.interpKind = MotionInterpKind::Hold;
    b.keyFrames.push_back(kf1);

    MotionTrackDef trk{};
    trk.targetNodeIdx = 0u;
    trk.propTarget = MotionPropTarget::SlotAttachment;
    trk.valueKind = MotionTrackValueKind::Float;
    trk.keyFramesRange = {0u, 2u};
    b.tracks.push_back(trk);

    MotionClipDef clip{};
    clip.name = b.InternString("Slash_01");
    clip.fps = 10.0f;
    clip.durationSec = 0.2f;
    clip.loopMode = MotionLoopMode::Loop;
    clip.tracksRange = {0u, 1u};
    b.clips.push_back(clip);

    MotionClipGroupDef cg{};
    cg.clipIdx = 0u;
    cg.groupName = b.InternString("Combat/Sword");
    b.clipGroups.push_back(cg);

    auto owner = std::make_shared<MotionDocumentOwner>();
    std::string err;
    Check(b.BuildOwner(*owner, &err), "SpriteSlot BuildOwner succeeded");
    Check(owner->View().ResolveClipGroup(0u) == "Combat/Sword", "ResolveClipGroup returns Combat/Sword");

    UnifiedMotionRuntime rt;
    const auto h = rt.CreateInstance(owner, 0u, kMotionInvalidIndex);
    Check(h.IsValid(), "SpriteSlot runtime instance created");
    auto poses = rt.GetEvaluatedNodes(h);
    Check(poses.size() == 1u && poses[0].slotAttachmentIdx == 0u, "Initial slotAttachmentIdx is 0 from MotionSlotDef");

    (void)rt.StepDeterministic(0.12f, nullptr);
    poses = rt.GetEvaluatedNodes(h);
    Check(poses.size() == 1u && poses[0].slotAttachmentIdx == 1u && poses[0].hasSlotAttachmentOverride,
          "Hold SlotAttachment advances to frame index 1 at t=0.12s");
}

static void TestPackedMotionImageMesh() {
    using namespace aero;
    using namespace aero::motion;
    UIResourceStore store;
    auto& atlas=store.Images();
    atlas.ConfigureAtlas(256u,64u,64u);
    const auto image=[](std::uint8_t r,std::uint8_t g,std::uint8_t b) {
        DecodedImage out{};
        out.width=out.height=16u;
        out.rgbaPixels.reserve(16u*16u*4u);
        for (std::size_t i=0;i<16u*16u;++i)
            out.rgbaPixels.insert(out.rgbaPixels.end(),{r,g,b,255u});
        return out;
    };
    // Occupy an earlier part of the page with a conspicuous wrong color.
    const auto* decoy=atlas.RegisterDecodedImage("Images/mesh-decoy.png",image(240,20,10));
    const auto* texture=atlas.RegisterDecodedImage("Images/mesh-target.png",image(16,194,80));
    Check(decoy && texture && decoy->textureId==0u && texture->textureId==0u &&
          (decoy->u0!=texture->u0 || decoy->v0!=texture->v0), "ImageMesh fixture packs two colors in slot zero");
    if (!texture) return;
    const ImageAtlasEntry uv=*texture;

    MotionDocumentBuilder b;
    MotionArtboardDef a{};
    a.width=a.height=64.0f;
    a.name=b.InternString("Decoy");
    a.nodesRange={0u,1u};
    a.renderOrderRange={0u,1u};
    b.artboards.push_back(a);
    a.name=b.InternString("Target");
    a.nodesRange={1u,1u};
    a.renderOrderRange={1u,1u};
    b.artboards.push_back(a);
    b.u32Indices={0u,1u};
    MotionNodeDef n{};
    n.kind=MotionNodeKind::ImageMesh;
    n.name=b.InternString("Same local owner");
    b.nodes={n,n};
    MotionMeshVertexDef v{};
    v.x=8; v.y=8; b.meshVertices.push_back(v);
    v.x=56; v.u=1; b.meshVertices.push_back(v);
    v.y=56; v.v=1; b.meshVertices.push_back(v);
    v.x=8; v.u=0; b.meshVertices.push_back(v);
    b.meshIndices={0u,1u,2u,0u,2u,3u};
    MotionMeshDef mesh{};
    mesh.verticesRange={0u,4u};
    mesh.indicesRange={0u,6u};
    mesh.ownerNodeIdx=0u;
    mesh.imageAssetUri=b.InternString("Images/mesh-decoy.png");
    b.meshes.push_back(mesh);
    mesh.ownerNodeIdx=1u;
    mesh.imageAssetUri=b.InternString("Images/mesh-target.png");
    b.meshes.push_back(mesh);
    const auto doc=std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build two-artboard packed mesh document");
    if (!doc->Valid()) return;

    VisualWorld world;
    const auto node=CreateMotionSceneNode(world);
    world.SetRoot(node);
    world.SetSize(node,64.0f,64.0f);
    Check(SetMotionDocument(world,node,doc,"Target"), "Attach only target artboard");
    world.UpdateLayout(64.0f,64.0f);
    VisualRenderAdapter adapter;
    PagedRenderTree tree;
    (void)adapter.BuildPagedRenderTree(world,nullptr,tree,&store);
    const auto& draws=tree.DynamicMeshDraws();
    Check(draws.size()==1u, "Target artboard must not emit decoy mesh sharing local owner index zero");
    if (draws.size()!=1u || draws[0].vertices.size()!=4u) return;
    const auto& draw=draws[0];
    const auto close=[](float a,float c){return std::fabs(a-c)<.0001f;};
    Check(draw.imageSlotId==0u && (draw.vertices[0].flags&AeroVertexFlag_SamplesSharedImageAtlas)!=0u &&
          close(draw.vertices[0].u,uv.u0) && close(draw.vertices[0].v,uv.v0) &&
          close(draw.vertices[2].u,uv.u1) && close(draw.vertices[2].v,uv.v1),
          "Packed slot-zero mesh remaps source UVs and marks shared atlas sampling");
    std::vector<std::uint8_t> rgba;
    SoftwareRasterizer::RasterizeTreeToRgba8(tree,64u,64u,rgba,Color{0,0,0,0});
    const auto i=4u*(31u*64u+21u);
    Check(rgba.size()>i+3u && rgba[i]<30u && rgba[i+1u]>170u && rgba[i+2u]>65u && rgba[i+2u]<95u &&
          rgba[i+3u]==255u,"Software MotionView samples target atlas pixels, not vertex tint or decoy");
}

static void TestThinMotionViewCoverage() {
    using namespace aero;
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef board{};
    board.width=board.height=64.f;
    board.nodesRange=board.renderOrderRange={0u,1u};
    b.artboards.push_back(board);
    b.u32Indices.push_back(0u);
    MotionNodeDef tick{};
    tick.kind=MotionNodeKind::Shape;
    tick.x=32.f; tick.y=32.25f;
    tick.pathsRange=tick.paintsRange={0u,1u};
    b.nodes.push_back(tick);
    MotionPathDef rect{};
    rect.kind=MotionPathKind::Rectangle;
    rect.width=20.f; rect.height=.7f;
    b.paths.push_back(rect);
    MotionPaintDef paint{};
    paint.style=MotionPaintStyle::Solid; paint.solidArgb=0xff4ab6d4u;
    b.paints.push_back(paint);
    auto doc=std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc),"Build fractional MotionView tick");
    if (!doc->Valid()) return;
    UIResourceStore store;
    VisualWorld world;
    const auto node=CreateMotionSceneNode(world);
    world.SetRoot(node);
    world.SetSize(node,64.f,64.f);
    Check(SetMotionDocument(world,node,doc),"Attach fractional MotionView tick");
    world.UpdateLayout(64.f,64.f);
    VisualRenderAdapter adapter;
    PagedRenderTree tree;
    tree.SetUseGpuVectorStencil(true);
    const auto render=[&]() {
        (void)adapter.BuildPagedRenderTree(world,nullptr,tree,&store);
        std::vector<std::uint8_t> rgba;
        SoftwareRasterizer::RasterizeTreeToRgba8(tree,64u,64u,rgba,Color{0,0,0,0});
        return rgba;
    };
    const auto first=render();
    const auto count=store.PathMaskCount();
    const auto again=render();
    const std::size_t i=4u*(32u*64u+32u)+3u;
    Check(count==1u && first.size()>i && first[i]>=150u && first[i]<=165u,
          "Subpixel MotionView tick retains fractional coverage rather than a binary stencil edge");
    Check(again==first && store.PathMaskCount()==count,"Repeat MotionView render reuses a stable coverage tile");
}

static void TestMotionFillCoverage() {
    using namespace aero;
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef board{};
    board.width=board.height=64.f;
    board.nodesRange=board.renderOrderRange={0u,1u};
    b.artboards.push_back(board);
    b.u32Indices.push_back(0u);
    MotionNodeDef pane{};
    pane.kind=MotionNodeKind::Shape;
    pane.pathsRange={0u,2u};
    pane.paintsRange={0u,1u};
    b.nodes.push_back(pane);
    const auto addRect=[&](float l,float t,float r,float bottom) {
        MotionPathDef path{};
        path.closed=1u;
        path.verticesRange={static_cast<std::uint32_t>(b.pathVertices.size()),4u};
        b.paths.push_back(path);
        for (const Point p : {Point{l,t},Point{r,t},Point{r,bottom},Point{l,bottom}}) {
            MotionPathVertexDef v{};
            v.x=p.x; v.y=p.y;
            b.pathVertices.push_back(v);
        }
    };
    addRect(8.4f,8.f,56.f,56.f);
    addRect(24.f,24.f,40.f,40.f); // Same winding: hole only under even/odd.
    MotionPaintDef paint{};
    paint.style=MotionPaintStyle::LinearGradient;
    paint.evenOdd=1u;
    paint.gradX0=8.4f; paint.gradX1=56.f;
    paint.stopsRange={0u,2u};
    b.paints.push_back(paint);
    b.paintStops={{0.f,0x80ff2000u},{1.f,0x800020ffu}};

    auto doc=std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc),"Build translucent gradient with a hole");
    if (!doc->Valid()) return;
    UIResourceStore store;
    VisualWorld world;
    const auto node=CreateMotionSceneNode(world);
    world.SetRoot(node);
    world.SetSize(node,64.f,64.f);
    Check(SetMotionDocument(world,node,doc),"Attach gradient coverage test");
    world.UpdateLayout(64.f,64.f);
    VisualRenderAdapter adapter;
    PagedRenderTree tree;
    tree.SetUseGpuVectorStencil(true);
    (void)adapter.BuildPagedRenderTree(world,nullptr,tree,&store);
    std::vector<std::uint8_t> rgba;
    SoftwareRasterizer::RasterizeTreeToRgba8(tree,64u,64u,rgba,Color{0,0,0,0});
    if (rgba.size()<64u*64u*4u) {
        Check(false,"Gradient frame is missing");
        return;
    }
    const auto pixel=[&](unsigned x,unsigned y,unsigned c){return rgba[4u*(64u*y+x)+c];};
    Check(store.PathMaskCount()==1u && pixel(8,15,3)>=75u && pixel(8,15,3)<=79u &&
          pixel(16,15,3)>=120u && pixel(16,15,3)<=136u,
          "Gradient alpha and partial geometric coverage multiply once");
    Check(pixel(16,15,0)>pixel(16,15,2) && pixel(48,15,2)>pixel(48,15,0),
          "Gradient remains attached to the actual painted contour");
    Check(pixel(32,32,3)==0u && pixel(7,15,3)==0u,
          "Even/odd hole and pixels outside the shape stay transparent");
}

static void TestLargeSlantedMotionEdge() {
    using namespace aero;
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef board{};
    board.width=64.f; board.height=420.f;
    board.nodesRange=board.renderOrderRange={0u,1u};
    b.artboards.push_back(board);
    b.u32Indices.push_back(0u);
    MotionNodeDef pane{};
    pane.kind=MotionNodeKind::Shape;
    pane.pathsRange={0u,1u};
    pane.paintsRange={0u,1u};
    b.nodes.push_back(pane);
    const auto addSlantedPane=[&]() {
        MotionPathDef path{};
        path.closed=1u;
        path.verticesRange={static_cast<std::uint32_t>(b.pathVertices.size()),4u};
        b.paths.push_back(path);
        for (const Point p : {Point{8.f,8.f},Point{56.f,8.f},Point{56.f,408.f},Point{12.f,408.f}}) {
            MotionPathVertexDef v{};
            v.x=p.x; v.y=p.y;
            b.pathVertices.push_back(v);
        }
    };
    addSlantedPane();
    MotionPaintDef paint{};
    paint.style=MotionPaintStyle::LinearGradient;
    paint.evenOdd=0u;
    paint.gradX0=8.4f; paint.gradX1=56.f;
    paint.stopsRange={0u,2u};
    b.paints.push_back(paint);
    b.paintStops={{0.f,0x80ff2000u},{1.f,0x800020ffu}};

    auto doc=std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc),"Build translucent gradient with a hole");
    if (!doc->Valid()) return;
    UIResourceStore store;
    VisualWorld world;
    const auto node=CreateMotionSceneNode(world);
    world.SetRoot(node);
    world.SetSize(node,64.f,420.f);
    Check(SetMotionDocument(world,node,doc),"Attach gradient coverage test");
    world.UpdateLayout(64.f,420.f);
    VisualRenderAdapter adapter;
    PagedRenderTree tree;
    tree.SetUseGpuVectorStencil(true);
    (void)adapter.BuildPagedRenderTree(world,nullptr,tree,&store);
    std::vector<std::uint8_t> rgba;
    SoftwareRasterizer::RasterizeTreeToRgba8(tree,64u,420u,rgba,Color{0,0,0,0});
    if (rgba.size()<64u*420u*4u) {
        Check(false,"Gradient frame is missing");
        return;
    }
    const auto pixel=[&](unsigned x,unsigned y,unsigned c){return rgba[4u*(64u*y+x)+c];};
    // At this slope the old 2x grid repeated one alpha for dozens of rows,
    // and its size cap could skip coverage entirely.
    Check(store.PathMaskCount()==1u && pixel(8,18,3)>pixel(8,38,3) &&
          pixel(8,38,3)>pixel(8,58,3) && pixel(8,58,3)>pixel(8,78,3) &&
          pixel(8,78,3)>=35u && pixel(8,78,3)<=40u &&
          pixel(7,38,3)==0u && pixel(12,380,3)>=126u,
          "Tall gradient pane preserves continuous fractional coverage along its slanted edge");
}

static void TestStateMachineVertexDeltaDoesNotAccumulate() {
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.width = ab.height = 100.0f;
    ab.nodesRange = {0u, 1u};
    ab.renderOrderRange = {0u, 1u};
    ab.clipsRange = {0u, 2u};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultStateMachineIdx = 0u;
    b.artboards.push_back(ab);
    b.u32Indices.push_back(0u);

    MotionNodeDef nd{};
    nd.kind = MotionNodeKind::Shape;
    nd.pathsRange = {0u, 1u};
    b.nodes.push_back(nd);

    MotionPathDef path{};
    path.kind = MotionPathKind::Points;
    path.closed = 1u;
    path.verticesRange = {0u, 3u};
    b.paths.push_back(path);
    MotionPathVertexDef v{};
    v.x = 10.0f; v.y = 10.0f; b.pathVertices.push_back(v);
    v.x = 50.0f; v.y = 10.0f; b.pathVertices.push_back(v);
    v.x = 30.0f; v.y = 50.0f; b.pathVertices.push_back(v);

    // Clip 0: constant +10 vertex X delta on (path=0, vertex=0, part=0)
    MotionClipDef c0{};
    c0.name = b.InternString("Deform");
    c0.durationSec = 1.0f;
    c0.loopMode = MotionLoopMode::Loop;
    c0.tracksRange = {0u, 1u};
    b.clips.push_back(c0);

    MotionTrackDef trk{};
    trk.targetNodeIdx = 0u;
    trk.propTarget = MotionPropTarget::VertexX;
    trk.valueKind = MotionTrackValueKind::Float;
    trk.flags = PackVertexAnimationAddress(0u, 0u, 0u);
    trk.keyFramesRange = {0u, 2u};
    b.tracks.push_back(trk);

    MotionKeyFrameDef kf{};
    kf.timeSec = 0.0f; kf.scalarValue = 10.0f; b.keyFrames.push_back(kf);
    kf.timeSec = 1.0f; kf.scalarValue = 10.0f; b.keyFrames.push_back(kf);

    // Clip 1: rest state with no vertex tracks
    MotionClipDef c1{};
    c1.name = b.InternString("Rest");
    c1.durationSec = 1.0f;
    c1.loopMode = MotionLoopMode::Loop;
    b.clips.push_back(c1);

    MotionStateMachineDef sm{};
    sm.name = b.InternString("SM");
    sm.inputsRange = {0u, 1u};
    sm.layersRange = {0u, 1u};
    b.stateMachines.push_back(sm);

    MotionSmInputDef inp{};
    inp.name = b.InternString("rest");
    inp.kind = MotionSmInputKind::Bool;
    b.smInputs.push_back(inp);

    MotionSmLayerDef layer{};
    layer.name = b.InternString("Base");
    layer.statesRange = {0u, 2u};
    layer.entryStateIdx = 0u;
    b.smLayers.push_back(layer);

    MotionSmStateDef st0{};
    st0.name = b.InternString("DeformState");
    st0.kind = MotionSmStateKind::Clip;
    st0.clipIdx = 0u;
    st0.transitionsRange = {0u, 1u};
    b.smStates.push_back(st0);

    MotionSmStateDef st1{};
    st1.name = b.InternString("RestState");
    st1.kind = MotionSmStateKind::Clip;
    st1.clipIdx = 1u;
    b.smStates.push_back(st1);

    MotionSmTransitionDef tr{};
    tr.toStateIdx = 1u;
    tr.durationSec = 0.0f;
    tr.conditionsRange = {0u, 1u};
    b.smTransitions.push_back(tr);

    MotionSmConditionDef cond{};
    cond.inputIdx = 0u;
    cond.op = MotionSmCondOp::Equal;
    cond.threshold = 1.0f;
    b.smConditions.push_back(cond);

    auto doc = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build state-machine vertex animation fixture");
    if (!doc->Valid()) return;

    UnifiedMotionRuntime rt;
    const auto h = rt.CreateInstance(doc, 0u, 0u);
    Check(h.IsValid(), "Create vertex animation instance");
    for (int i = 0; i < 6; ++i) {
        (void)rt.StepDeterministic(0.1f);
    }
    auto nodes = rt.GetEvaluatedNodes(h);
    Check(nodes.size() == 1u && nodes[0].vertexDeltas.size() == 1u &&
          std::fabs(nodes[0].vertexDeltas[0].value - 10.0f) < 1e-3f,
          "State-machine vertex delta must stay at +10 across frames instead of accumulating");

    Check(rt.SetInputBoolByName(h, "rest", true), "Switch vertex animation state machine to Rest");
    (void)rt.StepDeterministic(0.1f);
    (void)rt.StepDeterministic(0.1f);
    nodes = rt.GetEvaluatedNodes(h);
    Check(nodes.size() == 1u && nodes[0].vertexDeltas.empty(),
          "Transitioning to a state without vertex tracks clears previous vertex deltas");
}

static void TestClippedShapeRendersWithoutGpuStencil() {
    using namespace aero;
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.width = ab.height = 64.0f;
    ab.nodesRange = {0u, 2u};
    ab.renderOrderRange = {0u, 1u};
    b.artboards.push_back(ab);
    b.u32Indices = {1u};

    MotionNodeDef clipNode{};
    clipNode.kind = MotionNodeKind::Shape;
    clipNode.pathsRange = {0u, 1u};
    b.nodes.push_back(clipNode);

    MotionNodeDef target{};
    target.kind = MotionNodeKind::Shape;
    target.pathsRange = {1u, 1u};
    target.paintsRange = {0u, 1u};
    target.clipsRange = {0u, 1u};
    b.nodes.push_back(target);

    MotionPathDef rect{};
    rect.kind = MotionPathKind::Rectangle;
    rect.width = 40.0f; rect.height = 40.0f;
    b.paths.push_back(rect);
    b.paths.push_back(rect);

    MotionClipRefDef clipRef{};
    clipRef.sourceNodeIdx = 0u;
    clipRef.enabled = 1u;
    clipRef.maskMode = MotionMaskMode::Geometric;
    b.clipRefs.push_back(clipRef);

    MotionPaintDef paint{};
    paint.style = MotionPaintStyle::Solid;
    paint.solidArgb = 0xFF20C060u;
    b.paints.push_back(paint);

    auto doc = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build clipped shape stencil-less fallback fixture");
    if (!doc->Valid()) return;

    UIResourceStore store;
    VisualWorld world;
    const auto node = CreateMotionSceneNode(world);
    world.SetRoot(node);
    world.SetSize(node, 64.0f, 64.0f);
    Check(SetMotionDocument(world, node, doc), "Attach clipped shape document");
    world.UpdateLayout(64.0f, 64.0f);

    VisualRenderAdapter adapter;
    PagedRenderTree tree;
    tree.SetUseGpuVectorStencil(false);
    (void)adapter.BuildPagedRenderTree(world, nullptr, tree, &store);
    Check(!tree.DynamicMeshDraws().empty(),
          "Clipped shape still emits fallback geometry when GPU vector stencil is disabled");
}

static void TestRemappedNestedArtboardWithActiveGrandchild() {
    using namespace aero::motion;
    MotionDocumentBuilder b;
    // Artboard 0 (Root) -> NestedArtboard(1, remapped) -> Artboard 1 -> NestedArtboard(2, simple clip) -> Artboard 2
    MotionArtboardDef ab0{};
    ab0.name = b.InternString("Root");
    ab0.width = ab0.height = 100.0f;
    ab0.nodesRange = {0u, 2u};
    ab0.renderOrderRange = {0u, 1u};
    b.artboards.push_back(ab0);

    MotionArtboardDef ab1{};
    ab1.name = b.InternString("RemappedChild");
    ab1.width = ab1.height = 100.0f;
    ab1.nodesRange = {2u, 2u};
    ab1.renderOrderRange = {2u, 1u};
    ab1.clipsRange = {0u, 1u};
    ab1.defaultClipIdx = 0u;
    b.artboards.push_back(ab1);

    MotionArtboardDef ab2{};
    ab2.name = b.InternString("PlayingGrandchild");
    ab2.width = ab2.height = 100.0f;
    ab2.nodesRange = {4u, 1u};
    ab2.renderOrderRange = {3u, 1u};
    ab2.clipsRange = {1u, 1u};
    ab2.defaultClipIdx = 1u;
    b.artboards.push_back(ab2);

    // u32Indices: [0]=0 (ab0 renderOrder), [1]=1 (n0 children), [2]=2 (ab1 renderOrder), [3]=4 (ab2 renderOrder), [4]=3 (n2 children)
    b.u32Indices = {0u, 1u, 2u, 4u, 3u};

    MotionNodeDef n0{};
    n0.kind = MotionNodeKind::NestedArtboard;
    n0.targetArtboardIdx = 1u;
    n0.childrenRange = {1u, 1u};
    b.nodes.push_back(n0);

    MotionNodeDef n0Driver{};
    n0Driver.kind = MotionNodeKind::Group;
    n0Driver.parentNodeIdx = 0u;
    n0Driver.blendMode = 3u; // Remapped clip
    n0Driver.targetArtboardIdx = 0u; // Local clip 0 of ab1
    n0Driver.x = 0.5f;
    b.nodes.push_back(n0Driver);

    MotionNodeDef n2{};
    n2.kind = MotionNodeKind::NestedArtboard;
    n2.targetArtboardIdx = 2u;
    n2.childrenRange = {4u, 1u};
    b.nodes.push_back(n2);

    MotionNodeDef n2Driver{};
    n2Driver.kind = MotionNodeKind::Group;
    n2Driver.parentNodeIdx = 2u;
    n2Driver.blendMode = 2u; // Simple playing clip
    n2Driver.targetArtboardIdx = 0u; // Local clip 0 of ab2
    n2Driver.x = 1.0f;
    n2Driver.opacity = 1.0f;
    b.nodes.push_back(n2Driver);

    MotionNodeDef n4{};
    n4.kind = MotionNodeKind::Shape;
    b.nodes.push_back(n4);

    MotionClipDef childClip{};
    childClip.name = b.InternString("RemapClip");
    childClip.durationSec = 1.0f;
    childClip.loopMode = MotionLoopMode::OneShot;
    b.clips.push_back(childClip);

    MotionClipDef grandClip{};
    grandClip.name = b.InternString("GrandLoop");
    grandClip.durationSec = 1.0f;
    grandClip.loopMode = MotionLoopMode::Loop;
    grandClip.tracksRange = {0u, 1u};
    b.clips.push_back(grandClip);

    MotionTrackDef trk{};
    trk.targetNodeIdx = 4u;
    trk.propTarget = MotionPropTarget::X;
    trk.valueKind = MotionTrackValueKind::Float;
    trk.keyFramesRange = {0u, 2u};
    b.tracks.push_back(trk);

    MotionKeyFrameDef kf{};
    kf.timeSec = 0.0f; kf.scalarValue = 0.0f; b.keyFrames.push_back(kf);
    kf.timeSec = 1.0f; kf.scalarValue = 100.0f; b.keyFrames.push_back(kf);

    auto doc = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build remapped child + active grandchild fixture");
    if (!doc->Valid()) return;

    UnifiedMotionRuntime rt;
    const auto h = rt.CreateInstance(doc, 0u, kMotionInvalidIndex);
    Check(h.IsValid(), "Create root instance for nested test");
    (void)rt.StepDeterministic(0.0f);
    Check(rt.HasActiveMotion(), "Active grandchild inside remapped child keeps runtime awake");
    (void)rt.StepDeterministic(0.5f);
    const auto child = rt.GetNestedArtboardInstance(h, 0u);
    const auto grand = child.runtime ? child.runtime->GetNestedArtboardInstance(child.handle, 0u)
                                     : UnifiedMotionRuntime::NestedArtboardInstance{};
    const auto grandNodes = grand.runtime ? grand.runtime->GetEvaluatedNodes(grand.handle)
                                          : ConstSpan<MotionEvaluatedNodePose>{};
    Check(grandNodes.size() == 1u && std::fabs(grandNodes[0].x - 50.0f) < 1.0f,
          "Playing grandchild inside remapped child advances with parent stepDt");
}

static void TestInputRouterSanitizesDestroyedMotionNode() {
    using namespace aero;
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.width = ab.height = 64.0f;
    ab.nodesRange = {0u, 1u};
    ab.renderOrderRange = {0u, 1u};
    ab.stateMachinesRange = {0u, 1u};
    ab.defaultStateMachineIdx = 0u;
    b.artboards.push_back(ab);
    b.u32Indices = {0u};

    MotionNodeDef nd{};
    nd.kind = MotionNodeKind::Shape;
    nd.x = 32.0f; nd.y = 32.0f;
    nd.pathsRange = {0u, 1u};
    nd.paintsRange = {0u, 1u};
    b.nodes.push_back(nd);

    MotionPathDef rect{};
    rect.kind = MotionPathKind::Rectangle;
    rect.width = 40.0f; rect.height = 40.0f;
    b.paths.push_back(rect);

    MotionPaintDef paint{};
    paint.style = MotionPaintStyle::Solid;
    paint.solidArgb = 0xFF4080FFu;
    b.paints.push_back(paint);

    MotionStateMachineDef sm{};
    sm.name = b.InternString("SM");
    sm.inputsRange = {0u, 1u};
    b.stateMachines.push_back(sm);

    MotionSmInputDef inp{};
    inp.name = b.InternString("pressed");
    inp.kind = MotionSmInputKind::Bool;
    b.smInputs.push_back(inp);

    MotionListenerDef lstn{};
    lstn.targetNodeIdx = 0u;
    lstn.stateMachineIdx = 0u;
    lstn.inputIdx = 0u;
    lstn.eventType = 2u; // PointerDown
    lstn.actionType = 1u; // SetBool
    lstn.value = 1.0f;
    b.listeners.push_back(lstn);

    auto doc = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build router motion destroy fixture");
    if (!doc->Valid()) return;

    VisualWorld world;
    const auto root = world.CreateNode(VisualKind::Box);
    const auto motionNode = CreateMotionSceneNode(world);
    world.SetRoot(root);
    world.AddChild(root, motionNode);
    world.SetSize(root, 64.0f, 64.0f);
    world.SetSize(motionNode, 64.0f, 64.0f);
    Check(SetMotionDocument(world, motionNode, doc), "Attach motion scene to router test");
    world.UpdateLayout(64.0f, 64.0f);

    VisualInputRouter router(&world);
    (void)router.DispatchPointerDown(Point{32.0f, 32.0f}, PointerButton::Left, 0u, 1u);
    world.DestroyNode(motionNode);
    world.UpdateLayout(64.0f, 64.0f);
    // Releasing non-left or moving after node destruction should cleanly sanitize and deactivate slot
    (void)router.DispatchPointerUp(Point{32.0f, 32.0f}, PointerButton::Right, 0u, 1u);
    Check(!router.HoveredNode(1u).IsValid(), "Destroyed motion node leaves no stale hover/press state");
}

static void TestTextPathDecoderRejectsCorruptPathsRange() {
    using namespace aero::motion;
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.width = ab.height = 64.0f;
    ab.nodesRange = {0u, 2u};
    b.artboards.push_back(ab);

    MotionNodeDef textNode{};
    textNode.kind = MotionNodeKind::Shape;
    b.nodes.push_back(textNode);

    MotionNodeDef guideNode{};
    guideNode.kind = MotionNodeKind::Shape;
    guideNode.pathsRange = {99u, 1u}; // Out of bounds of paths (empty)
    b.nodes.push_back(guideNode);

    MotionTextPathDef tp{};
    tp.ownerNodeIdx = 0u;
    tp.pathNodeIdx = 1u;
    tp.pathIndex = 0u;
    b.textPaths.push_back(tp);

    std::vector<std::uint8_t> bytes;
    Check(b.BuildAmobBytes(bytes), "Serialize corrupt textPath fixture");
    MotionDocumentView view{};
    std::string err;
    Check(!DecodeAmobZeroCopy(bytes.data(), bytes.size(), view, &err),
          "DecodeAmobZeroCopy rejects textPath whose guide pathsRange exceeds paths section");
}

static void TestMotionExtensionFixesAndNodeOverrides() {
    using namespace aero;
    using namespace aero::motion;

    // 1. Build a minimal 1-node artboard with known rest pose
    MotionDocumentBuilder b;
    MotionArtboardDef ab{};
    ab.name = b.InternString("OverrideBoard");
    ab.width = 200.0f;
    ab.height = 200.0f;
    ab.nodesRange = {0u, 1u};
    b.artboards.push_back(ab);

    MotionNodeDef nd{};
    nd.name = b.InternString("Dial");
    nd.kind = MotionNodeKind::Group;
    nd.x = 10.0f;
    nd.y = 20.0f;
    nd.rotationRad = 0.0f;
    nd.scaleX = 1.0f;
    nd.scaleY = 1.0f;
    nd.opacity = 1.0f;
    b.nodes.push_back(nd);

    auto doc = std::make_shared<MotionDocumentOwner>();
    Check(b.BuildOwner(*doc), "Build OverrideBoard doc");

    VisualWorld world;
    const VisualNodeId mvId = CreateMotionSceneNode(world);
    Check(SetMotionDocument(world, mvId, doc), "SetMotionDocument on OverrideBoard");

    // NaN / Inf rejection
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    Check(!SetMotionNodeTarget(world, mvId, "Dial", nanVal, 5.0f), "SetMotionNodeTarget rejects NaN");
    Check(!SetMotionNodeRotation(world, mvId, "Dial", infVal), "SetMotionNodeRotation rejects Inf");
    Check(!SetMotionNodeScale(world, mvId, "Dial", 1.0f, nanVal), "SetMotionNodeScale rejects NaN");
    Check(!SetMotionNodeOpacity(world, mvId, "Dial", nanVal), "SetMotionNodeOpacity rejects NaN");

    // Set all 4 overrides independently
    Check(SetMotionNodeTarget(world, mvId, "Dial", 50.0f, 60.0f), "SetMotionNodeTarget succeeds");
    Check(SetMotionNodeRotation(world, mvId, "Dial", 90.0f), "SetMotionNodeRotation succeeds");
    Check(SetMotionNodeScale(world, mvId, "Dial", 2.0f, 3.0f), "SetMotionNodeScale succeeds");
    Check(SetMotionNodeOpacity(world, mvId, "Dial", 0.25f), "SetMotionNodeOpacity succeeds");

    float x = 0.0f, y = 0.0f, rot = 0.0f, sx = 0.0f, sy = 0.0f;
    Check(GetMotionNodeTransform(world, mvId, "Dial", x, y, rot, sx, sy), "GetMotionNodeTransform succeeds");
    Check(std::fabs(x - 50.0f) < 1e-3f && std::fabs(y - 60.0f) < 1e-3f, "Position override applied");
    Check(std::fabs(rot - 1.5707963f) < 1e-3f, "Rotation override applied");
    Check(std::fabs(sx - 2.0f) < 1e-3f && std::fabs(sy - 3.0f) < 1e-3f, "Scale override applied");
    const auto* rt = MotionRuntimeIfCreated(world);
    const VisualNode* mvNode = world.GetNode(mvId);
    Check(rt && mvNode, "Runtime and node valid");
    const MotionInstanceHandle mh{mvNode->extensionInstanceIndex, mvNode->extensionInstanceGen};
    Check(std::fabs(rt->GetEvaluatedNodes(mh)[0].opacity - 0.25f) < 1e-3f, "Opacity override applied");

    // ClearMotionNodeTarget must ONLY clear position, preserving rotation/scale/opacity
    Check(ClearMotionNodeTarget(world, mvId, "Dial"), "ClearMotionNodeTarget succeeds");
    Check(GetMotionNodeTransform(world, mvId, "Dial", x, y, rot, sx, sy), "GetMotionNodeTransform after ClearTarget");
    Check(std::fabs(x - 10.0f) < 1e-3f && std::fabs(y - 20.0f) < 1e-3f, "Position restored to rest pose");
    Check(std::fabs(rot - 1.5707963f) < 1e-3f, "Rotation preserved after ClearMotionNodeTarget");
    Check(std::fabs(sx - 2.0f) < 1e-3f && std::fabs(sy - 3.0f) < 1e-3f, "Scale preserved after ClearMotionNodeTarget");
    Check(std::fabs(rt->GetEvaluatedNodes(mh)[0].opacity - 0.25f) < 1e-3f, "Opacity preserved after ClearMotionNodeTarget");

    // Clear rotation & scale independently
    Check(ClearMotionNodeRotation(world, mvId, "Dial"), "ClearMotionNodeRotation succeeds");
    Check(GetMotionNodeTransform(world, mvId, "Dial", x, y, rot, sx, sy), "GetMotionNodeTransform after ClearRotation");
    Check(std::fabs(rot) < 1e-3f && std::fabs(sx - 2.0f) < 1e-3f, "Rotation restored while scale preserved");

    Check(ClearMotionNodeScale(world, mvId, "Dial"), "ClearMotionNodeScale succeeds");
    Check(ClearMotionNodeOpacity(world, mvId, "Dial"), "ClearMotionNodeOpacity succeeds");
    Check(GetMotionNodeTransform(world, mvId, "Dial", x, y, rot, sx, sy), "GetMotionNodeTransform after ClearScale/Opacity");
    Check(std::fabs(sx - 1.0f) < 1e-3f && std::fabs(sy - 1.0f) < 1e-3f, "Scale restored to rest pose");
    Check(std::fabs(rt->GetEvaluatedNodes(mh)[0].opacity - 1.0f) < 1e-3f, "Opacity restored to rest pose");

    // ClearMotionNodeOverrides clears all 4 at once
    Check(SetMotionNodeTarget(world, mvId, "Dial", 77.0f, 88.0f), "Re-set target");
    Check(SetMotionNodeRotation(world, mvId, "Dial", 45.0f), "Re-set rotation");
    Check(SetMotionNodeScale(world, mvId, "Dial", 1.5f, 1.5f), "Re-set scale");
    Check(SetMotionNodeOpacity(world, mvId, "Dial", 0.5f), "Re-set opacity");
    Check(ClearMotionNodeOverrides(world, mvId, "Dial"), "ClearMotionNodeOverrides succeeds");
    Check(GetMotionNodeTransform(world, mvId, "Dial", x, y, rot, sx, sy), "GetMotionNodeTransform after ClearOverrides");
    Check(std::fabs(x - 10.0f) < 1e-3f && std::fabs(y - 20.0f) < 1e-3f &&
          std::fabs(rot) < 1e-3f && std::fabs(sx - 1.0f) < 1e-3f && std::fabs(sy - 1.0f) < 1e-3f &&
          std::fabs(rt->GetEvaluatedNodes(mh)[0].opacity - 1.0f) < 1e-3f,
          "ClearMotionNodeOverrides restores all channels");

    // 2. Step(world, 0.0f) must still process active dirty motion
    MotionVisualExtension* ext = GetMotionExtension(world);
    Check(ext != nullptr, "MotionVisualExtension present");
    Check(SetMotionNodeRotation(world, mvId, "Dial", 30.0f), "Dirty motion via rotation override");
    bool reqSync = false;
    Check(ext->Step(world, 0.0f, reqSync), "MotionVisualExtension::Step(0.0f) processes active dirty motion");

    // 3. Multi-extension isolation: same numeric extensionRole (1u) with different ownerTag
    struct DummyExtension final : public IVisualExtension {
        bool sawIntactOnDestroy = false;
        [[nodiscard]] std::string_view ExtensionId() const noexcept override { return "test.dummy"; }
        void OnNodeDestroyed(VisualWorld&, VisualNode& node) noexcept override {
            if (node.extensionOwnerTag == OwnerTag() &&
                node.extensionRole == kMotionRoleScene &&
                node.extensionInstanceIndex == 42u &&
                node.extensionInstanceGen == 7u) {
                sawIntactOnDestroy = true;
            }
        }
    };
    auto* dummyExt = static_cast<DummyExtension*>(world.AddExtension(std::make_unique<DummyExtension>()));
    Check(dummyExt != nullptr && dummyExt->OwnerTag() != ext->OwnerTag(), "Distinct extension OwnerTag assigned");
    const VisualNodeId dummyNodeId = world.CreateNode(VisualKind::Box);
    if (VisualNode* dn = world.GetNode(dummyNodeId)) {
        dn->extensionOwnerTag = dummyExt->OwnerTag();
        dn->extensionRole = kMotionRoleScene; // Same numeric value as MotionScene!
        dn->extensionInstanceIndex = 42u;
        dn->extensionInstanceGen = 7u;
        Check(!ext->HandlesMeasure(world, *dn), "MotionVisualExtension ignores foreign extension node in HandlesMeasure");
        Check(!ext->HandlesRender(world, *dn), "MotionVisualExtension ignores foreign extension node in HandlesRender");
        Check(!ext->HandlesHitTest(world, *dn), "MotionVisualExtension ignores foreign extension node in HandlesHitTest");
    }
    world.DestroyNode(dummyNodeId);
    Check(dummyExt->sawIntactOnDestroy,
          "MotionVisualExtension::OnNodeDestroyed does not clobber foreign extension fields before sibling runs");

    // 4. Stale VisualNodeId generation safety
    const VisualNodeId staleId = CreateMotionSceneNode(world);
    Check(SetMotionStretch(world, staleId, Stretch::Fill, StretchDirection::DownOnly, 0xFF112233u), "SetMotionStretch on staleId");
    Check(SetStageLayerParallax(world, staleId, 0.25f, 0.5f), "SetStageLayerParallax on staleId");
    world.DestroyNode(staleId);
    const VisualNodeId reusedId = CreateMotionSceneNode(world);
    Check(reusedId.index == staleId.index && reusedId.generation != staleId.generation, "Slot reused with new generation");
    Check(SetMotionStretch(world, reusedId, Stretch::None, StretchDirection::UpOnly, 0xFF445566u), "SetMotionStretch on reusedId");
    Check(SetStageLayerParallax(world, reusedId, 0.75f, 0.9f), "SetStageLayerParallax on reusedId");
    Check(GetMotionBinding(world, staleId) == nullptr, "GetMotionBinding rejects stale generation");
    const auto staleParallax = ext->GetStageLayerParallax(staleId);
    Check(std::fabs(staleParallax.first - 1.0f) < 1e-4f && std::fabs(staleParallax.second - 1.0f) < 1e-4f,
          "GetStageLayerParallax rejects stale generation");

    // 5. Lazy EnsureMotionExtension receives wake callback forwarded by VisualWorld
    UnregisterMotionExtension();
    {
        VisualWorld lazyWorld;
        int wakeHits = 0;
        lazyWorld.SetExtensionWakeCallback(
            [](void* ud) noexcept {
                if (auto* cnt = static_cast<int*>(ud)) {
                    ++(*cnt);
                }
            },
            &wakeHits);
        const VisualNodeId lazyMv = CreateMotionSceneNode(lazyWorld);
        Check(SetMotionDocument(lazyWorld, lazyMv, doc), "Lazy SetMotionDocument succeeds");
        const int beforeHits = wakeHits;
        Check(SetMotionNodeTarget(lazyWorld, lazyMv, "Dial", 12.0f, 34.0f), "Lazy override triggers wake");
        Check(wakeHits > beforeHits, "Lazy EnsureMotionExtension inherits VisualWorld wake callback");
    }
    RegisterMotionExtension();
}

int main() {
    aero::motion::RegisterMotionExtension();
    TestMotionExtensionFixesAndNodeOverrides();
    TestStateMachineVertexDeltaDoesNotAccumulate();
    TestClippedShapeRendersWithoutGpuStencil();
    TestRemappedNestedArtboardWithActiveGrandchild();
    TestInputRouterSanitizesDestroyedMotionNode();
    TestTextPathDecoderRejectsCorruptPathsRange();
    TestThinMotionViewCoverage();
    TestMotionFillCoverage();
    TestLargeSlantedMotionEdge();
    TestPackedMotionImageMesh();
    TestStateMachineCrossFadeEventsAndIdle();
    TestRealSamplesAmobExecution();
    TestVectorEmitterDynamicMeshAndVisualWorldIntegration();
    TestMotionSceneRenderAndBoneSlotTracking();
    TestMilestone2EventsCollidersAndMotionStage();
    TestMilestone4IkAimConstraintsAndSkinnedMesh();
    TestSpriteSlotAttachmentAndClipGroups();
    if (gFailures != 0) {
        std::cerr << "unified_motion_runtime_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "unified_motion_runtime_tests PASSED\n";
    return 0;
}
