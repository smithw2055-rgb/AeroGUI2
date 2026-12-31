#pragma once

#include "aero/motion/MotionVertexAnimation.hpp"
#include "aero/motion/MotionDocumentView.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace aero::motion {

// ============================================================================
// Generational Instance Handle (Prevents Same-Frame Dangling Reuse)
// ============================================================================

struct MotionInstanceHandle {
    std::uint32_t index = kMotionInvalidIndex;
    std::uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return index != kMotionInvalidIndex && generation != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const MotionInstanceHandle& o) const noexcept {
        return index == o.index && generation == o.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const MotionInstanceHandle& o) const noexcept {
        return !(*this == o);
    }
};

// Three-state idle model for strict 0% CPU Idle preservation
enum class MotionIdleState : std::uint8_t {
    Sleeping = 0u,  // Completely static, 0 CPU ticks required
    EventIdle = 1u, // Static animation, armed for pointer Listener wakeup
    Active = 2u,    // Actively advancing clips, transitions, springs, or physics
};

struct MotionFiredEvent {
    MotionInstanceHandle source{};
    std::int32_t eventId = 0;
    std::int32_t intArg = 0;
    float floatArg = 0.0f;
    StrRef32 name{};
    StrRef32 stringArg{};
};

struct MotionLayerRuntimeState {
    std::uint32_t layerIdx = 0u;
    std::uint32_t currentStateIdx = 0u;
    std::uint32_t previousStateIdx = kMotionInvalidIndex;
    std::uint32_t activeTransitionIdx = kMotionInvalidIndex;
    float stateTimeSec = 0.0f;
    float previousStateTimeSec = 0.0f;
    float transitionElapsedSec = 0.0f;
    float transitionDurationSec = 0.0f;
    float blendAlpha = 1.0f; // 0->1 during cross-fade
    float layerWeight = 1.0f;
    bool stateFinished = false;
};

struct MotionPropertySample {
    std::uint32_t targetNodeIdx = kMotionInvalidIndex;
    MotionPropTarget prop = MotionPropTarget::None;
    MotionTrackValueKind kind = MotionTrackValueKind::Float;
    std::uint8_t subIndex = 0u;
    float scalarValue = 0.0f;
    std::uint32_t rgbaValue = 0u;
    float blendWeight = 1.0f;
    bool fillBehaviorStop = false;
};

// Vertex deltas are kept separate from rest path data and evaluated per instance.
struct MotionEvaluatedNodePose {
    float x = 0.0f;
    float y = 0.0f;
    float rotationRad = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float opacity = 1.0f;
    float width = 0.0f;
    float height = 0.0f;
    float trimStart = 0.0f;
    float trimEnd = 1.0f;
    float trimOffset = 0.0f;
    float customScalar0 = 0.0f;
    float customScalar1 = 1.0f;
    float strokeWidthOverride = 0.0f;
    std::uint32_t fillColorOverride = 0u;
    std::uint32_t strokeColorOverride = 0u;
    bool hasFillColorOverride = false;
    bool hasStrokeColorOverride = false;
    bool hasStrokeWidthOverride = false;
    bool hasWidthOverride = false;
    bool hasHeightOverride = false;
    bool hasTrimStartOverride = false;
    bool hasTrimEndOverride = false;
    bool hasTrimOffsetOverride = false;
    bool hasCustomScalar0Override = false;
    bool hasCustomScalar1Override = false;
    bool hidden = false;
    std::uint32_t slotAttachmentIdx = kMotionInvalidIndex;
    bool hasSlotAttachmentOverride = false;
    std::vector<MotionVertexDelta> vertexDeltas;
};

struct MotionWorldCollider {
    std::uint32_t colliderIdx = 0u;
    std::uint32_t boneNodeIdx = kMotionInvalidIndex;
    MotionColliderShape shape = MotionColliderShape::Obb;
    std::uint8_t role = 0u; // 0=Hitbox, 1=Hurtbox, 2=Trigger
    std::uint16_t layerMask = 1u;
    std::string_view name;
    float centerX = 0.0f;
    float centerY = 0.0f;
    float axisXX = 1.0f;
    float axisXY = 0.0f;
    float axisYX = 0.0f;
    float axisYY = 1.0f;
    float halfW = 0.0f;
    float halfH = 0.0f;
    float aabbMinX = 0.0f;
    float aabbMinY = 0.0f;
    float aabbMaxX = 0.0f;
    float aabbMaxY = 0.0f;
};

// Property write-back sink decoupled from VisualWorld vs MotionScene
class IMotionPropertySink {
public:
    virtual ~IMotionPropertySink() = default;
    virtual void ApplySample(
        MotionInstanceHandle instance,
        const MotionPropertySample& sample) = 0;
};

// ============================================================================
// UnifiedMotionRuntime — Multi-Layer SM + Cross-Fade + Blend1D + Spring + 0% Idle
// ============================================================================

class UnifiedMotionRuntime final {
public:
    UnifiedMotionRuntime() = default;
    ~UnifiedMotionRuntime() = default;

    void SetWakeHostCallback(std::function<void()> cb) { wakeHostCallback_ = std::move(cb); }

    // Generational pool lifecycle (deferred recycle at EndFrame)
    [[nodiscard]] MotionInstanceHandle CreateInstance(
        std::shared_ptr<const MotionDocumentOwner> doc,
        std::uint32_t artboardIdx = 0u,
        std::uint32_t stateMachineIdx = kMotionInvalidIndex);

    void DestroyInstanceDeferred(MotionInstanceHandle handle);
    void FlushDeferredDestroys() noexcept;

    [[nodiscard]] bool IsAlive(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] const MotionDocumentView* GetDocumentView(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] std::uint32_t GetArtboardIndex(MotionInstanceHandle handle) const noexcept;
    // A borrowed child handle remains valid until its parent is destroyed or its document is replaced.
    // The pointer transport keeps 32-bit keys: ordinary node indices are low,
    // and a nested placement path is carried as an opaque, non-reused key.
    [[nodiscard]] bool CanDispatchPointerListeners(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] std::uint32_t RegisterNestedPointerTarget(MotionInstanceHandle root,
        ConstSpan<std::uint32_t> placements, std::uint32_t leaf);
    std::uint32_t DispatchPointerTarget(MotionInstanceHandle root, std::uint32_t target, std::uint8_t eventType);

    struct NestedArtboardInstance {
        UnifiedMotionRuntime* runtime = nullptr;
        MotionInstanceHandle handle{};
    };
    [[nodiscard]] NestedArtboardInstance GetNestedArtboardInstance(
        MotionInstanceHandle parent, std::uint32_t placementLocalIdx) const noexcept;

    [[nodiscard]] std::uint32_t GetStateMachineIndex(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] ConstSpan<MotionMat2D> GetEvaluatedWorldMatrices(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] ConstSpan<MotionEvaluatedNodePose> GetEvaluatedNodes(MotionInstanceHandle handle) const noexcept;
    [[nodiscard]] bool GetNodeIndexByName(
        MotionInstanceHandle handle,
        std::string_view nodeName,
        std::uint32_t& outLocalIdx) const noexcept;
    [[nodiscard]] bool GetEvaluatedWorldTransform(
        MotionInstanceHandle handle,
        std::uint32_t localNodeIdx,
        float& outX,
        float& outY,
        float& outRotRad,
        float& outSx,
        float& outSy) const noexcept;

    bool SetPaused(MotionInstanceHandle handle, bool paused);
    bool SetSpeed(MotionInstanceHandle handle, float speed);
    bool SetInputFloatByName(MotionInstanceHandle handle, std::string_view name, float value);
    bool SetInputBoolByName(MotionInstanceHandle handle, std::string_view name, bool value);
    bool FireTriggerByName(MotionInstanceHandle handle, std::string_view name);

    // Procedural runtime node overrides (drives 2-Bone IK / LookAt / Aim / dials / rigs live)
    bool SetNodePositionOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx, float x, float y);
    bool SetNodePositionOverrideByName(MotionInstanceHandle handle, std::string_view nodeName, float x, float y);
    bool SetNodeRotationOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx, float rotRad);
    bool SetNodeRotationOverrideByName(MotionInstanceHandle handle, std::string_view nodeName, float rotRad);
    bool SetNodeScaleOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx, float sx, float sy);
    bool SetNodeScaleOverrideByName(MotionInstanceHandle handle, std::string_view nodeName, float sx, float sy);
    bool SetNodeOpacityOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx, float opacity);
    bool SetNodeOpacityOverrideByName(MotionInstanceHandle handle, std::string_view nodeName, float opacity);
    bool ClearNodePositionOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx);
    bool ClearNodePositionOverrideByName(MotionInstanceHandle handle, std::string_view nodeName);
    bool ClearNodeRotationOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx);
    bool ClearNodeRotationOverrideByName(MotionInstanceHandle handle, std::string_view nodeName);
    bool ClearNodeScaleOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx);
    bool ClearNodeScaleOverrideByName(MotionInstanceHandle handle, std::string_view nodeName);
    bool ClearNodeOpacityOverride(MotionInstanceHandle handle, std::uint32_t localNodeIdx);
    bool ClearNodeOpacityOverrideByName(MotionInstanceHandle handle, std::string_view nodeName);
    bool ClearNodeOverrides(MotionInstanceHandle handle, std::uint32_t localNodeIdx);
    bool ClearNodeOverridesByName(MotionInstanceHandle handle, std::string_view nodeName);

    // Artboard-space bone hierarchy world matrices & 4-bone Linear Blend Skinning (LBS)
    void ComputeArtboardNodeWorldMatrices(
        MotionInstanceHandle handle,
        std::vector<MotionMat2D>& outWorldMats) const;
    static void ComputeArtboardNodeWorldMatrices(
        const MotionDocumentView& doc,
        std::uint32_t artboardIdx,
        ConstSpan<MotionEvaluatedNodePose> optionalPoses,
        std::vector<MotionMat2D>& outWorldMats);
    static void EvaluateNestedArtboardPose(
        const MotionDocumentView& doc,
        std::uint32_t artboardIdx,
        std::uint8_t driverKind,
        std::uint32_t driverAnimId,
        float timeOrNormT,
        float speed,
        bool playing,
        std::vector<MotionEvaluatedNodePose>& outPoses,
        std::vector<MotionMat2D>& outWorldMats);
    [[nodiscard]] float GetElapsedTimeSec(MotionInstanceHandle handle) const noexcept;
    bool EvaluateSkinnedMeshVertices(
        MotionInstanceHandle handle,
        std::uint32_t meshIdx,
        std::vector<float>& outXYPairs) const;

    // Atomic zero-copy document swap (used by optional LiveEdit library; preserves matching Layer/State/Inputs)
    bool SwapDocument(
        MotionInstanceHandle handle,
        std::shared_ptr<const MotionDocumentOwner> newDoc);

    // State Machine Inputs (zero-alloc indexed API + convenience name lookup)
    bool SetInputFloat(MotionInstanceHandle handle, std::uint32_t inputIdx, float value);
    bool SetInputBool(MotionInstanceHandle handle, std::uint32_t inputIdx, bool value);
    bool FireTrigger(MotionInstanceHandle handle, std::uint32_t inputIdx);
    bool SetInputByNameHash(MotionInstanceHandle handle, std::uint64_t nameHash64, float value);
    bool FireTriggerByNameHash(MotionInstanceHandle handle, std::uint64_t nameHash64);
    [[nodiscard]] float GetInputFloat(MotionInstanceHandle handle, std::uint32_t inputIdx, float fallback = 0.0f) const noexcept;

    // Direct clip playback / deterministic scrub (does not corrupt live SM state)
    bool PlayClip(MotionInstanceHandle handle, std::uint32_t clipIdx, float startTimeSec = 0.0f);
    bool EvaluateClipAt(
        MotionInstanceHandle handle,
        std::uint32_t clipIdx,
        float timeSec,
        IMotionPropertySink& sink,
        bool suppressEvents = true);

    // Force debug transition on a layer (for VSM preview & state machine debugging)
    bool TriggerLayerTransition(
        MotionInstanceHandle handle,
        std::uint32_t layerIdx,
        std::uint32_t targetStateIdx,
        float overrideBlendSec = -1.0f);

    // Deterministic fixed-step evaluation (Sim layer: SM transitions + Events + Property samples)
    bool StepDeterministic(float fixedDtSec, IMotionPropertySink* sink = nullptr);

    // Event buffer consumption (zero-alloc ring read)
    [[nodiscard]] std::size_t EventCount() const noexcept { return firedEvents_.size(); }
    [[nodiscard]] const MotionFiredEvent* EventsData() const noexcept { return firedEvents_.data(); }
    [[nodiscard]] std::string_view ResolveEventString(MotionInstanceHandle source, const StrRef32& ref) const noexcept;
    void ClearEvents() noexcept { firedEvents_.clear(); }

    // Bone-synced 2D collider evaluation & exact narrow-phase overlap (OBB SAT / Circle / Capsule / AABB)
    void CollectWorldColliders(
        MotionInstanceHandle handle,
        float m00, float m01, float m10, float m11, float tx, float ty,
        std::vector<MotionWorldCollider>& outColliders) const;
    [[nodiscard]] static bool TestColliderOverlap(
        const MotionWorldCollider& a,
        const MotionWorldCollider& b,
        float& outContactX,
        float& outContactY,
        float& outPenetration) noexcept;
    [[nodiscard]] static bool TestPointInCollider(
        const MotionWorldCollider& c,
        float px,
        float py) noexcept;
    [[nodiscard]] bool HitTestArtboardPoint(
        MotionInstanceHandle handle,
        float artboardX,
        float artboardY) const;

    // Introspection for editor / debug overlay
    [[nodiscard]] std::size_t QueryLayerStates(
        MotionInstanceHandle handle,
        MotionLayerRuntimeState* outBuf,
        std::size_t maxCount) const noexcept;

    // 0% CPU Idle query (true iff any live instance is in MotionIdleState::Active)
    [[nodiscard]] bool HasActiveMotion() const noexcept;
    [[nodiscard]] MotionIdleState GetInstanceIdleState(MotionInstanceHandle handle) const noexcept;
    std::uint32_t DispatchPointerListeners(MotionInstanceHandle handle, std::uint32_t localNodeIdx, std::uint8_t eventType);
    void NotifyPointerEventWake(MotionInstanceHandle handle) noexcept;

    [[nodiscard]] std::size_t LiveInstanceCount() const noexcept { return liveCount_; }

    // Standalone curve evaluation helper (shared with curve preview / tests)
    [[nodiscard]] static float EvaluateCubicBezier01(float t, float x1, float y1, float x2, float y2) noexcept;
    [[nodiscard]] static std::uint32_t LerpColorRgba(std::uint32_t a, std::uint32_t b, float t) noexcept;

private:
    struct SpringTrackState {
        std::uint32_t trackGlobalIdx = 0u;
        float position = 0.0f;
        float velocity = 0.0f;
        float settledElapsedSec = 0.0f;
        std::uint8_t lowEnergyFrames = 0u;
        bool initialized = false;
        bool settled = false;
    };

    struct NestedArtboardSlot {
        std::uint32_t placement = kMotionInvalidIndex;
        std::uint32_t artboard = kMotionInvalidIndex;
        std::uint32_t driverNode = kMotionInvalidIndex;
        std::uint32_t machine = kMotionInvalidIndex;
        std::uint32_t clip = kMotionInvalidIndex;
        bool driverPlaying = true;
        bool remapped = false;
        std::unique_ptr<UnifiedMotionRuntime> runtime;
        MotionInstanceHandle handle{};
    };

    struct NestedPointerTarget {
        std::array<std::uint32_t,5u> placements{};
        std::uint32_t leaf = kMotionInvalidIndex;
        std::uint32_t token = kMotionInvalidIndex;
        std::uint8_t depth = 0u;
    };

    struct InstanceSlot {
        std::uint32_t generation = 1u;
        bool alive = false;
        bool pendingDestroy = false;

        std::shared_ptr<const MotionDocumentOwner> doc;
        std::uint32_t artboardIdx = 0u;
        std::uint32_t stateMachineIdx = kMotionInvalidIndex;
        std::uint32_t activeClipIdx = kMotionInvalidIndex;
        float standaloneClipTimeSec = 0.0f;
        float elapsedTimeSec = 0.0f;
        bool standaloneClipFinished = false;

        MotionIdleState idleState = MotionIdleState::Sleeping;
        bool inputsDirty = false;
        bool hasListeners = false;
        bool paused = false;
        float speed = 1.0f;

        std::vector<float> inputValues;
        std::vector<std::uint8_t> triggerPending;
        std::vector<MotionLayerRuntimeState> layers;
        std::vector<SpringTrackState> springStates;
        std::vector<MotionEvaluatedNodePose> animatedNodes;
        std::vector<MotionEvaluatedNodePose> evaluatedNodes;
        std::vector<MotionMat2D> evaluatedWorldMats;
        std::vector<float> evalWeightAccum;
        struct NodePosOverride {
            float x = 0.0f;
            float y = 0.0f;
            float rotationRad = 0.0f;
            float scaleX = 1.0f;
            float scaleY = 1.0f;
            float opacity = 1.0f;
            bool active = false;
            bool hasRotation = false;
            bool hasScale = false;
            bool hasOpacity = false;
        };
        std::uint8_t nestedDepth = 0u;
        std::array<std::uint32_t, 5u> nestedAncestors{};
        std::vector<NestedArtboardSlot> nestedArtboards;
        std::vector<NestedPointerTarget> nestedPointerTargets;
        std::vector<NodePosOverride> nodePosOverrides;
    };

    void DiscoverNestedArtboards(InstanceSlot& parent);
    bool StepNestedArtboards(InstanceSlot& parent, float stepDt);
    [[nodiscard]] bool HasActiveNestedArtboards(const InstanceSlot& parent) const noexcept;
    void ResetEvaluatedNodesToRestPose(InstanceSlot& slot);
    void ApplySamplesToAnimatedNodes(
        InstanceSlot& slot,
        const std::vector<MotionPropertySample>& samples,
        bool resetToRestFirst);
    void ApplySamplesToEvaluatedNodes(InstanceSlot& slot, const std::vector<MotionPropertySample>& samples);
    void ApplyNodeOverridesAndSolveConstraints(InstanceSlot& slot);

    [[nodiscard]] InstanceSlot* ResolveSlot(MotionInstanceHandle h) noexcept;
    [[nodiscard]] const InstanceSlot* ResolveSlot(MotionInstanceHandle h) const noexcept;
    void InitStateMachineRuntime(InstanceSlot& slot);
    void WakeHost() noexcept;

    void EvaluateClipSamples(
        InstanceSlot& slot,
        const MotionDocumentView& doc,
        std::uint32_t clipIdx,
        float timeSec,
        float prevTimeSec,
        float weight,
        float dtSec,
        bool emitEvents,
        std::vector<MotionPropertySample>& outAccum);

    void EvaluateStateSamples(
        InstanceSlot& slot,
        const MotionDocumentView& doc,
        const MotionSmStateDef& st,
        float timeSec,
        float prevTimeSec,
        float weight,
        float dtSec,
        bool emitEvents,
        std::vector<MotionPropertySample>& outAccum);

    [[nodiscard]] bool CheckTransitionConditions(
        const InstanceSlot& slot,
        const MotionDocumentView& doc,
        const MotionSmTransitionDef& tr,
        float stateTimeSec,
        float stateNormTime,
        bool stateFinished) const noexcept;

    std::vector<InstanceSlot> slots_;
    std::vector<std::uint32_t> freeList_;
    std::vector<MotionInstanceHandle> pendingDestroys_;
    std::vector<MotionFiredEvent> firedEvents_;
    std::vector<MotionPropertySample> scratchSamples_;
    std::vector<MotionPropertySample> layerScratchSamples_;
    std::size_t liveCount_ = 0u;
    std::function<void()> wakeHostCallback_;
};

} // namespace aero::motion
