#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/RiveToMotionCompiler.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/VectorEmitter.hpp"
#include "aero/visual/UnifiedMotionRuntime.hpp"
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

void TestRealSamplesRiveCompilation() {
    using namespace aero::motion;
    const std::filesystem::path samplesDir(AERO_SAMPLES_DIR);
    const std::vector<std::string> rivNames = {
        "background.riv", "logo.riv", "start.riv", "rewards.riv", "settings.riv",
        "leaves-tl.riv", "leaves-tr.riv", "leaves-bl.riv", "leaves-br.riv"
    };

    for (const std::string& name : rivNames) {
        const auto path = samplesDir / "Rive" / "Data" / name;
        MotionDocumentOwner owner;
        const RiveCompileResult res = CompileRiveFileToMotion(path, owner);
        Check(res.ok && owner.Valid(), ("Compiled real sample " + name + " -> zero-copy AMOB").c_str());
        Check(res.artboardCount >= 1u && owner.View().nodes.size() >= 1u,
              ("Compiled " + name + " contains valid artboard and nodes").c_str());

        // Verify compiled .riv runs cleanly inside UnifiedMotionRuntime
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
    const VisualNodeId nodeId = world.CreateNode(VisualKind::MotionScene);
    auto doc = BuildCombatTestDoc(10.0f, 110.0f);
    const MotionInstanceHandle mh = world.MotionRuntime().CreateInstance(doc, 0u, 0u);
    if (VisualNode* vn = world.GetNode(nodeId)) {
        vn->motionInstanceIndex = mh.index;
        vn->motionInstanceGen = mh.generation;
    }
    Check(world.MotionRuntime().IsAlive(mh), "MotionInstance attached to VisualKind::MotionScene node is alive");
    world.DestroyNode(nodeId);
    Check(!world.MotionRuntime().IsAlive(mh), "Destroying MotionScene VisualNode auto-destroys MotionInstance");
    world.MotionRuntime().FlushDeferredDestroys();
    Check(world.MotionRuntime().LiveInstanceCount() == 0u, "Deferred destroy reclaimed MotionInstance cleanly");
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
    const VisualNodeId mvId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(rootId, mvId);
    Check(world.SetMotionDocument(mvId, owner), "VisualWorld::SetMotionDocument succeeds");
    Check(world.PlayMotionClip(mvId, 0u, 0.0f), "VisualWorld::PlayMotionClip succeeds");

    float natW = 0.0f, natH = 0.0f;
    Check(world.GetMotionNaturalSize(mvId, natW, natH) && natW == 400.0f && natH == 300.0f,
          "VisualWorld::GetMotionNaturalSize returns Artboard dimensions");

    world.UpdateLayout(400.0f, 300.0f);
    Check(world.MotionRuntime().StepDeterministic(0.5f), "MotionRuntime advances clip by 0.5s");

    float hx = 0.0f, hy = 0.0f, hrot = 0.0f, hsx = 1.0f, hsy = 1.0f;
    Check(world.GetMotionNodeTransform(mvId, "Hand_R", hx, hy, hrot, hsx, hsy),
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

    // Verify SetMotionSource loads a real .riv file onto a VisualKind::MotionScene node
    const std::filesystem::path rivFile =
        std::filesystem::path(AERO_SAMPLES_DIR) / "Rive" / "Data" / "logo.riv";
    if (std::filesystem::exists(rivFile)) {
        const VisualNodeId rivNode = world.CreateNode(VisualKind::MotionScene);
        world.AddChild(rootId, rivNode);
        Check(world.SetMotionSource(rivNode, rivFile.string()),
              "VisualWorld::SetMotionSource compiles & attaches real .riv file");
        world.UpdateLayout(400.0f, 300.0f);
        PagedRenderTree rivTree;
        rivTree.SetUseGpuVectorStencil(true);
        const std::size_t rivNodes = adapter.BuildPagedRenderTree(world, nullptr, rivTree);
        Check(rivNodes > 0u, "VisualKind::MotionScene renders real .riv file into PagedRenderTree");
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
    const VisualNodeId stageId = world.CreateNode(VisualKind::MotionStage);
    world.SetRoot(stageId);
    world.SetLayoutMode(stageId, LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);

    const VisualNodeId bgId = world.CreateNode(VisualKind::Box);
    world.AddChild(stageId, bgId);
    world.SetCanvasOffsets(bgId, 0.0f, 0.0f, kNan, kNan);
    world.SetSize(bgId, 800.0f, 600.0f);
    world.SetBoxColors(bgId, 0xFF1A2230u, 0u);
    Check(world.SetStageLayerParallax(bgId, 0.5f, 0.5f), "SetStageLayerParallax succeeds");
    const auto bgPar = world.GetStageLayerParallax(bgId);
    Check(std::fabs(bgPar.first - 0.5f) < 1e-4f && std::fabs(bgPar.second - 0.5f) < 1e-4f,
          "GetStageLayerParallax returns (0.5, 0.5)");

    const VisualNodeId attackerId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(stageId, attackerId);
    world.SetCanvasOffsets(attackerId, 0.0f, 0.0f, kNan, kNan);
    world.SetSize(attackerId, 200.0f, 200.0f);
    Check(world.SetMotionDocument(attackerId, attackerDoc), "Attach Attacker MotionDocument");
    world.SetMotionStretch(attackerId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu); // 1:1 world units
    Check(world.PlayMotionClip(attackerId, 0u, 0.0f), "Start Attacker Slash clip");

    const VisualNodeId defenderId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(stageId, defenderId);
    world.SetCanvasOffsets(defenderId, 130.0f, 0.0f, kNan, kNan);
    world.SetSize(defenderId, 200.0f, 200.0f);
    Check(world.SetMotionDocument(defenderId, defenderDoc), "Attach Defender MotionDocument");
    world.SetMotionStretch(defenderId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu);

    // Register C++ synchronous event listener too
    std::vector<VisualMotionEvent> callbackEvents;
    world.SetMotionEventCallback([&](const VisualMotionEvent& e) {
        callbackEvents.push_back(e);
    });

    // Initial layout with default camera (identity at viewport 800x600, camera=(400,300) centered)
    world.SetStageCamera(stageId, 400.0f, 300.0f, 1.0f, 0.0f);
    world.UpdateLayout(800.0f, 600.0f);

    // At t=0.0s, SwordArm is at x=20 while Defender Body is at world x=150 -> NO overlap
    std::vector<VisualMotionOverlapHit> hits;
    Check(world.QueryMotionOverlaps(stageId, 0x0001u, 0u, 1u, hits) == 0u,
          "No Hitbox/Hurtbox overlap at t=0.0s before slash reaches defender");

    // Step to t=0.20s -> Evt_SlashImpact (at 0.15s) fires synchronously on this exact step!
    Check(world.MotionRuntime().StepDeterministic(0.20f), "StepDeterministic 0.20s");
    const std::size_t pumped = world.PumpMotionEvents();
    Check(pumped == 1u && callbackEvents.size() == 1u,
          "PumpMotionEvents drained Evt_SlashImpact synchronously on firing frame");
    const std::size_t consumed = world.BeginConsumeMotionEvents();
    Check(consumed == 1u, "BeginConsumeMotionEvents exposes 1 pending event for script");
    if (const VisualMotionEvent* ev = world.GetConsumedMotionEvent(0u)) {
        Check(ev->nodeId == attackerId && ev->eventId == 77 && ev->name == "Evt_SlashImpact" &&
                  ev->intArg == 150 && std::fabs(ev->floatArg - 1.75f) < 1e-4f &&
                  ev->stringArg == "crit_slash",
              "Consumed VisualMotionEvent carries exact owner, id, name, int/float/string args");
    } else {
        Check(false, "GetConsumedMotionEvent(0) returned non-null");
    }
    Check(world.BeginConsumeMotionEvents() == 0u, "Second BeginConsumeMotionEvents is empty (no double dispatch)");

    // Step another 0.15s (t=0.35s) -> SwordArm.X = 20 + 120*(0.35/0.40) = 125; halfW=24 reaches 149 vs Body center 150 r=18 -> HIT!
    Check(world.MotionRuntime().StepDeterministic(0.15f), "StepDeterministic to t=0.35s");
    const std::size_t hitCount = world.QueryMotionOverlaps(stageId, 0x0001u, 0u, 1u, hits);
    Check(hitCount == 1u, "Bone-synced OBB Hitbox overlaps Defender Circle Hurtbox at t=0.35s");
    if (hitCount == 1u) {
        Check(hits[0].nodeA == attackerId && hits[0].nodeB == defenderId &&
                  hits[0].nameA == "SwordHitbox" && hits[0].nameB == "BodyHurtbox" &&
                  hits[0].penetration > 0.0f,
              "Overlap hit reports exact nodes, collider names, and positive penetration");
    }
    const std::size_t cachedCount = world.QueryMotionOverlapsCached(stageId, 0x0001u, 0u, 1u);
    Check(cachedCount == 1u && world.GetCachedMotionOverlap(0u) != nullptr &&
              world.GetCachedMotionOverlap(0u)->nameA == "SwordHitbox",
          "QueryMotionOverlapsCached matches FFI query contract");

    // Point-hit tests (Circle Hurtbox & Capsule Trigger)
    std::string ptCollider;
    Check(world.QueryMotionPointHit(defenderId, Point{150.0f, 100.0f}, 0x0001u, ptCollider) &&
              ptCollider == "BodyHurtbox",
          "QueryMotionPointHit hits Circle BodyHurtbox at defender world center");
    Check(world.QueryMotionPointHit(defenderId, Point{150.0f, 148.0f}, 0x0002u, ptCollider) &&
              ptCollider == "AuraTrigger",
          "QueryMotionPointHit hits Capsule AuraTrigger on layer 0x0002");
    Check(!world.QueryMotionPointHit(defenderId, Point{500.0f, 500.0f}, 0xFFFFu, ptCollider),
          "QueryMotionPointHit returns false for point outside colliders");

    // 4. Verify MotionStage Camera pan/zoom/rotation + ScreenToWorld / WorldToScreen + Parallax transform
    Check(world.SetStageCamera(stageId, 100.0f, 50.0f, 2.0f, 30.0f),
          "SetStageCamera(100, 50, zoom=2, rot=30deg) succeeds");
    world.UpdateLayout(800.0f, 600.0f);

    const Point camScreen = world.StageWorldToScreen(stageId, Point{100.0f, 50.0f});
    Check(std::fabs(camScreen.x - 400.0f) < 1e-2f && std::fabs(camScreen.y - 300.0f) < 1e-2f,
          "MotionStage camera target (100,50) maps exactly to stage viewport center (400,300)");

    const Point testWorld{225.0f, 115.0f};
    const Point testScreen = world.StageWorldToScreen(stageId, testWorld);
    const Point roundTripWorld = world.StageScreenToWorld(stageId, testScreen);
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
    Check(world.QueryMotionOverlaps(stageId, 0x0001u, 0u, 1u, hits) == 1u,
          "Bone-synced OBB/Circle narrow-phase remains invariant under MotionStage zoom + rotation");

    // Verify VisualRenderAdapter renders the MotionStage + MotionScene actors cleanly
    VisualRenderAdapter adapter;
    PagedRenderTree stageTree;
    stageTree.SetUseGpuVectorStencil(true);
    const std::size_t renderedNodes = adapter.BuildPagedRenderTree(world, nullptr, stageTree);
    Check(renderedNodes >= 3u, "VisualRenderAdapter emits MotionStage background and MotionScene actors");
}

int main() {
    TestStateMachineCrossFadeEventsAndIdle();
    TestRealSamplesRiveCompilation();
    TestVectorEmitterDynamicMeshAndVisualWorldIntegration();
    TestMotionSceneRenderAndBoneSlotTracking();
    TestMilestone2EventsCollidersAndMotionStage();
    if (gFailures != 0) {
        std::cerr << "unified_motion_runtime_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "unified_motion_runtime_tests PASSED\n";
    return 0;
}
