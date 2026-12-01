#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/RiveToMotionCompiler.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/VectorEmitter.hpp"
#include "aero/visual/UnifiedMotionRuntime.hpp"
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

int main() {
    TestStateMachineCrossFadeEventsAndIdle();
    TestRealSamplesRiveCompilation();
    TestVectorEmitterDynamicMeshAndVisualWorldIntegration();
    if (gFailures != 0) {
        std::cerr << "unified_motion_runtime_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "unified_motion_runtime_tests PASSED\n";
    return 0;
}
