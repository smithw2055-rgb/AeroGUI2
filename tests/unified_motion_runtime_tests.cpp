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
    const VisualNodeId rigId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(rootId, rigId);
    Check(world.SetMotionDocument(rigId, buildRig(false)), "Attach IK+SkinnedMesh MotionDocument");
    world.SetMotionStretch(rigId, Stretch::None, StretchDirection::Both, 0xFFFFFFFFu);
    world.UpdateLayout(400.0f, 400.0f);

    float tx = 0.0f, ty = 0.0f, trot = 0.0f, tsx = 1.0f, tsy = 1.0f;
    Check(world.GetMotionNodeTransform(rigId, "HandTip", tx, ty, trot, tsx, tsy),
          "Resolve HandTip world transform after initial 2-Bone IK solve");
    Check(std::fabs(tx - 100.0f) < 0.1f && std::fabs(ty - 100.0f) < 0.1f,
          "2-Bone IK places HandTip accurately at IkTarget (100, 100)");

    float ex = 0.0f, ey = 0.0f, erot = 0.0f;
    Check(world.GetMotionNodeTransform(rigId, "Forearm", ex, ey, erot, tsx, tsy),
          "Resolve Forearm elbow position");
    Check(std::fabs(ex - 100.0f) < 0.1f && std::fabs(ey - 0.0f) < 0.1f,
          "Normal-bend elbow sits at (100, 0)");

    // Verify Distance constraint pulled LeashNode from (200,0) -> (50,0)
    float lx = 0.0f, ly = 0.0f, lrot = 0.0f;
    Check(world.GetMotionNodeTransform(rigId, "LeashNode", lx, ly, lrot, tsx, tsy) &&
              std::fabs(lx - 50.0f) < 0.1f && std::fabs(ly) < 0.1f,
          "Distance constraint clamped LeashNode to maxVal=50");

    // Verify 4-bone LBS SkinnedMesh deformation at IK pose (Upper=0, Forearm=+90deg at (100,0))
    const VisualNode* rigVn = world.GetNode(rigId);
    const MotionInstanceHandle rigHandle{rigVn->motionInstanceIndex, rigVn->motionInstanceGen};
    std::vector<float> skinXY;
    Check(world.MotionRuntime().EvaluateSkinnedMeshVertices(rigHandle, 0u, skinXY) && skinXY.size() == 8u,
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
    Check(world.SetMotionNodeTarget(rigId, "IkTarget", 0.0f, 140.0f),
          "VisualWorld::SetMotionNodeTarget moves IkTarget to (0, 140)");
    Check(world.GetMotionNodeTransform(rigId, "HandTip", tx, ty, trot, tsx, tsy) &&
              std::fabs(tx - 0.0f) < 0.2f && std::fabs(ty - 140.0f) < 0.2f,
          "Procedural SetMotionNodeTarget drives 2-Bone IK HandTip to (0, 140)");

    float aimX = 0.0f, aimY = 0.0f, aimRot = 0.0f, clampedRot = 0.0f;
    Check(world.GetMotionNodeTransform(rigId, "HeadAim", aimX, aimY, aimRot, tsx, tsy) &&
              std::fabs(aimRot - 1.5707963f) < 1e-2f,
          "LookAt Aim constraint points HeadAim straight down (+pi/2 rad) toward (0, 140)");
    Check(world.GetMotionNodeTransform(rigId, "HeadAimClamped", aimX, aimY, clampedRot, tsx, tsy) &&
              std::fabs(clampedRot - 0.5f) < 1e-2f,
          "LookAt Aim constraint clamps HeadAimClamped cleanly to maxVal=+0.5 rad");

    // Out-of-reach clamping: IkTarget at (500, 0) -> HandTip extends cleanly to (200, 0)
    Check(world.SetMotionNodeTarget(rigId, "IkTarget", 500.0f, 0.0f), "Move IkTarget beyond max reach");
    Check(world.GetMotionNodeTransform(rigId, "HandTip", tx, ty, trot, tsx, tsy) &&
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
    const VisualNodeId invId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(rootId, invId);
    Check(world.SetMotionDocument(invId, buildRig(true)), "Attach invertBend IK rig");
    Check(world.GetMotionNodeTransform(invId, "HandTip", tx, ty, trot, tsx, tsy) &&
              std::fabs(tx - 100.0f) < 0.1f && std::fabs(ty - 100.0f) < 0.1f,
          "invertBend 2-Bone IK still hits IkTarget (100, 100)");
    Check(world.GetMotionNodeTransform(invId, "Forearm", ex, ey, erot, tsx, tsy) &&
              std::fabs(ex - 0.0f) < 0.1f && std::fabs(ey - 100.0f) < 0.1f,
          "invertBend flips Forearm elbow cleanly to opposite side (0, 100)");
}

void TestMilestone4RiveCompilerIkSkinAndListeners() {
    using namespace aero::motion;

    // Build a valid Rive v7 binary stream exercising IKConstraint (81), DistanceConstraint (82),
    // Image(100)+Mesh(109)+MeshVertex(108)+Skin(43)+Tendon(44)+Weight(45),
    // BlendState1D(73)+BlendAnimation1D(75), and StateMachineListener(114)+Actions(115/118).
    std::vector<std::uint8_t> riv;
    auto writeVarUint = [&](std::uint64_t v) {
        do {
            std::uint8_t b = static_cast<std::uint8_t>(v & 0x7Fu);
            v >>= 7u;
            if (v != 0u) b |= 0x80u;
            riv.push_back(b);
        } while (v != 0u);
    };
    auto writeF32 = [&](float f) {
        std::uint8_t buf[4]{};
        std::memcpy(buf, &f, 4u);
        riv.insert(riv.end(), buf, buf + 4u);
    };
    auto writePropU = [&](std::uint32_t pk, std::uint64_t v) { writeVarUint(pk); writeVarUint(v); };
    auto writePropF = [&](std::uint32_t pk, float f) { writeVarUint(pk); writeF32(f); };
    auto writePropS = [&](std::uint32_t pk, const std::string& s) {
        writeVarUint(pk);
        writeVarUint(s.size());
        riv.insert(riv.end(), s.begin(), s.end());
    };
    auto beginObj = [&](std::uint32_t tk) { writeVarUint(tk); };
    auto endObj = [&]() { writeVarUint(0u); };

    // Header: "RIVE", major=7, minor=0, fileId=1, empty TOC (0)
    riv.insert(riv.end(), {'R', 'I', 'V', 'E'});
    writeVarUint(7u);
    writeVarUint(0u);
    writeVarUint(1u);
    writeVarUint(0u); // empty TOC -> relies on CoreRivPropTypes()

    // 0: Artboard (tk=1)
    beginObj(1u); writePropS(4u, "RiveIkSkinAb"); writePropF(7u, 400.0f); writePropF(8u, 400.0f); endObj();
    // 1: RootBone UpperArm (tk=41, parent=0, x=0, y=0, boneLen=100)
    beginObj(41u); writePropS(4u, "UpperArm"); writePropU(5u, 0u); writePropF(90u, 0.0f); writePropF(91u, 0.0f); writePropF(89u, 100.0f); endObj();
    // 2: Bone Forearm (tk=40, parent=1 -> inherits x=100, boneLen=100)
    beginObj(40u); writePropS(4u, "Forearm"); writePropU(5u, 1u); writePropF(89u, 100.0f); endObj();
    // 3: Node HandTip (tk=2, parent=2, x=100, y=0)
    beginObj(2u); writePropS(4u, "HandTip"); writePropU(5u, 2u); writePropF(13u, 100.0f); writePropF(14u, 0.0f); endObj();
    // 4: Node IkTarget (tk=2, parent=0, x=100, y=100)
    beginObj(2u); writePropS(4u, "IkTarget"); writePropU(5u, 0u); writePropF(13u, 100.0f); writePropF(14u, 100.0f); endObj();
    // 5: IKConstraint (tk=81, parent=2 Forearm, target=4 IkTarget, strength=1.0, invert=0, parentBoneCount=1)
    beginObj(81u); writePropU(5u, 2u); writePropU(173u, 4u); writePropF(172u, 1.0f); writePropU(174u, 0u); writePropU(175u, 1u); endObj();
    // 6: Node LeashNode (tk=2, parent=0, x=200, y=0)
    beginObj(2u); writePropS(4u, "LeashNode"); writePropU(5u, 0u); writePropF(13u, 200.0f); writePropF(14u, 0.0f); endObj();
    // 7: DistanceConstraint (tk=82, parent=6 LeashNode, target=1 UpperArm, dist=50, mode=0 Closer)
    beginObj(82u); writePropU(5u, 6u); writePropU(173u, 1u); writePropF(172u, 1.0f); writePropF(177u, 50.0f); writePropU(178u, 0u); endObj();
    // 8: Image (tk=100, parent=0)
    beginObj(100u); writePropS(4u, "arm_skin.png"); writePropU(5u, 0u); endObj();
    // 9: Mesh (tk=109, parent=8, triangleIndexBytes={0,1,3,1,2,3})
    {
        std::string triBytes;
        const std::uint8_t idxSeq[6]{0u, 1u, 3u, 1u, 2u, 3u};
        triBytes.assign(reinterpret_cast<const char*>(idxSeq), 6u);
        beginObj(109u); writePropU(5u, 8u); writePropS(223u, triBytes); endObj();
    }
    // 10: Skin (tk=43, parent=9, identity skinBind)
    beginObj(43u); writePropU(5u, 9u); writePropF(104u, 1.0f); writePropF(107u, 1.0f); endObj();
    // 11: Tendon 1 -> UpperArm (obj 1, bind=I)
    beginObj(44u); writePropU(5u, 10u); writePropU(95u, 1u); writePropF(96u, 1.0f); writePropF(99u, 1.0f); endObj();
    // 12: Tendon 2 -> Forearm (obj 2, bind=T(100,0) -> invBind=T(-100,0))
    beginObj(44u); writePropU(5u, 10u); writePropU(95u, 2u); writePropF(96u, 1.0f); writePropF(99u, 1.0f); writePropF(100u, 100.0f); writePropF(101u, 0.0f); endObj();
    // 13..20: 4 MeshVertices (tk=108) each with a Weight child (tk=45) (1-based tendon indices 1 & 2)
    // 13/14: v0 (0,0) 100% Tendon 1
    beginObj(108u); writePropU(5u, 9u); writePropF(24u, 0.0f); writePropF(25u, 0.0f); writePropF(215u, 0.0f); writePropF(216u, 0.0f); endObj();
    beginObj(45u); writePropU(5u, 13u); writePropU(102u, 255u); writePropU(103u, 1u); endObj();
    // 15/16: v1 (100,0) 50% Tendon 1 + 50% Tendon 2
    beginObj(108u); writePropU(5u, 9u); writePropF(24u, 100.0f); writePropF(25u, 0.0f); writePropF(215u, 0.5f); writePropF(216u, 0.0f); endObj();
    beginObj(45u); writePropU(5u, 15u); writePropU(102u, 128u | (127u << 8u)); writePropU(103u, 1u | (2u << 8u)); endObj();
    // 17/18: v2 (200,0) 100% Tendon 2
    beginObj(108u); writePropU(5u, 9u); writePropF(24u, 200.0f); writePropF(25u, 0.0f); writePropF(215u, 1.0f); writePropF(216u, 0.0f); endObj();
    beginObj(45u); writePropU(5u, 17u); writePropU(102u, 255u); writePropU(103u, 2u); endObj();
    // 19/20: v3 (200,20) 100% Tendon 2
    beginObj(108u); writePropU(5u, 9u); writePropF(24u, 200.0f); writePropF(25u, 20.0f); writePropF(215u, 1.0f); writePropF(216u, 1.0f); endObj();
    beginObj(45u); writePropU(5u, 19u); writePropU(102u, 255u); writePropU(103u, 2u); endObj();

    // Animations: Clip 0 (Idle) and Clip 1 (Run)
    beginObj(31u); writePropS(55u, "Idle"); writePropU(56u, 60u); writePropU(57u, 60u); writePropU(59u, 1u); endObj();
    beginObj(31u); writePropS(55u, "Run"); writePropU(56u, 60u); writePropU(57u, 60u); writePropU(59u, 1u); endObj();

    // StateMachine (tk=53) with Number input, Trigger input, BlendState1D + 2x BlendAnimation1D, and Listener + 2 Actions
    beginObj(53u); writePropS(55u, "MainSM"); endObj();
    beginObj(56u); writePropS(138u, "Speed"); writePropF(140u, 0.5f); endObj();
    beginObj(58u); writePropS(138u, "ClickTrig"); endObj();
    beginObj(57u); writePropS(4u, "BaseLayer"); endObj();
    beginObj(73u); writePropU(167u, 0u); endObj(); // BlendState1D using input 0
    beginObj(75u); writePropU(165u, 0u); writePropF(166u, 0.0f); endObj(); // BlendAnim1D -> Clip 0 @ 0.0
    beginObj(75u); writePropU(165u, 1u); writePropF(166u, 1.0f); endObj(); // BlendAnim1D -> Clip 1 @ 1.0
    beginObj(114u); writePropS(4u, "HoverArm"); writePropU(224u, 8u); writePropU(225u, 0u); endObj();
    beginObj(115u); writePropU(227u, 1u); endObj(); // ListenerTriggerChange -> input 1
    beginObj(118u); writePropU(227u, 0u); writePropF(229u, 1.0f); endObj(); // ListenerNumberChange -> input 0 = 1.0

    MotionDocumentOwner compiledOwner;
    const RiveCompileResult cr = CompileRiveBytesToMotion(riv.data(), riv.size(), compiledOwner);
    Check(cr.ok && compiledOwner.Valid() && cr.unknownTypeKeyCount == 0u,
          "Synthetic Rive v7 (IK + Distance + SkinnedMesh + Blend1D + Listeners) compiled with 0 unknown TypeKeys");

    const MotionDocumentView& v = compiledOwner.View();
    Check(v.constraints.size() == 2u &&
              v.constraints[0].kind == MotionConstraintKind::IkTwoBone &&
              v.constraints[1].kind == MotionConstraintKind::Distance,
          "Compiled Rive IKConstraint & DistanceConstraint into AMOB CNST section");
    Check(v.meshes.size() == 1u && v.meshVertices.size() == 4u &&
              v.meshIndices.size() == 6u && v.skinBones.size() == 3u,
          "Compiled Rive Image+Mesh+Skin+Tendon+Weight into AMOB MESH/MVTX/MIDX/PSKN");
    Check(v.smBlendEntries.size() == 2u && v.listeners.size() == 2u &&
              v.listeners[0].actionType == 2u && v.listeners[1].actionType == 0u,
          "Compiled Rive BlendState1D entries and StateMachineListener actions");

    // Instantiate compiled .riv directly in UnifiedMotionRuntime and verify IK + Distance + LBS SkinnedMesh!
    UnifiedMotionRuntime rt;
    auto sharedOwner = std::make_shared<MotionDocumentOwner>(std::move(compiledOwner));
    const MotionInstanceHandle h = rt.CreateInstance(sharedOwner, 0u, 0u);
    Check(h.IsValid(), "Instantiated compiled Rive IK+Skin document in UnifiedMotionRuntime");

    float hx = 0.0f, hy = 0.0f, hrot = 0.0f, hsx = 1.0f, hsy = 1.0f;
    Check(rt.GetEvaluatedWorldTransform(h, 3u, hx, hy, hrot, hsx, hsy) &&
              std::fabs(hx - 100.0f) < 0.1f && std::fabs(hy - 100.0f) < 0.1f,
          "Compiled Rive IKConstraint drives HandTip accurately to (100, 100)");

    float lx = 0.0f, ly = 0.0f;
    Check(rt.GetEvaluatedWorldTransform(h, 6u, lx, ly, hrot, hsx, hsy) &&
              std::fabs(lx - 50.0f) < 0.1f && std::fabs(ly) < 0.1f,
          "Compiled Rive DistanceConstraint clamps LeashNode to distance 50");

    std::vector<float> skinXY;
    Check(rt.EvaluateSkinnedMeshVertices(h, 0u, skinXY) && skinXY.size() == 8u,
          "Evaluated LBS SkinnedMesh vertices compiled directly from Rive Mesh/Skin/Tendon/Weight");
    Check(std::fabs(skinXY[0] - 0.0f) < 0.1f && std::fabs(skinXY[1] - 0.0f) < 0.1f &&
              std::fabs(skinXY[4] - 100.0f) < 0.1f && std::fabs(skinXY[5] - 100.0f) < 0.1f &&
              std::fabs(skinXY[6] - 80.0f) < 0.1f && std::fabs(skinXY[7] - 100.0f) < 0.1f,
          "Rive Skin/Tendon invBindMulSkinBind produces exact 90-degree bent LBS mesh vertices");
}

int main() {
    TestStateMachineCrossFadeEventsAndIdle();
    TestRealSamplesRiveCompilation();
    TestVectorEmitterDynamicMeshAndVisualWorldIntegration();
    TestMotionSceneRenderAndBoneSlotTracking();
    TestMilestone2EventsCollidersAndMotionStage();
    TestMilestone4IkAimConstraintsAndSkinnedMesh();
    TestMilestone4RiveCompilerIkSkinAndListeners();
    if (gFailures != 0) {
        std::cerr << "unified_motion_runtime_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "unified_motion_runtime_tests PASSED\n";
    return 0;
}
