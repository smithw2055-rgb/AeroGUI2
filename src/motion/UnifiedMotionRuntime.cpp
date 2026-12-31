#include "aero/motion/UnifiedMotionRuntime.hpp"
#include "aero/motion/MotionHostBinding.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_map>

namespace aero::motion {
namespace {

constexpr float kSpringPosEps = 0.0005f;
constexpr float kSpringVelEps = 0.005f;
constexpr std::uint8_t kSpringSnapFrames = 8u;
constexpr float kSpringMaxSettleSec = 5.0f;

[[nodiscard]] float MapClipTime(const MotionClipDef& clip, float rawTimeSec, bool& outFinished) noexcept {
    outFinished = false;
    const float dur = std::max(1e-4f, clip.durationSec);
    if (clip.loopMode == MotionLoopMode::Loop) {
        float t = std::fmod(rawTimeSec, dur);
        if (t < 0.0f) t += dur;
        return clip.workStartSec + t;
    }
    if (clip.loopMode == MotionLoopMode::PingPong) {
        const float period = dur * 2.0f;
        float t = std::fmod(rawTimeSec, period);
        if (t < 0.0f) t += period;
        if (t > dur) t = period - t;
        return clip.workStartSec + t;
    }
    if (rawTimeSec >= dur) {
        outFinished = true;
        return clip.workStartSec + dur;
    }
    return clip.workStartSec + std::max(0.0f, rawTimeSec);
}

[[nodiscard]] bool EvalCond(const MotionSmConditionDef& c, float val, bool trigFired) noexcept {
    switch (c.op) {
    case MotionSmCondOp::TriggerFired:   return trigFired;
    case MotionSmCondOp::Equal:          return std::fabs(val - c.threshold) <= 1e-4f;
    case MotionSmCondOp::NotEqual:       return std::fabs(val - c.threshold) > 1e-4f;
    case MotionSmCondOp::LessOrEqual:    return val <= c.threshold + 1e-4f;
    case MotionSmCondOp::GreaterOrEqual: return val >= c.threshold - 1e-4f;
    case MotionSmCondOp::Less:           return val < c.threshold - 1e-4f;
    case MotionSmCondOp::Greater:        return val > c.threshold + 1e-4f;
    }
    return false;
}

void AddVertexDelta(MotionEvaluatedNodePose& pose, MotionPropTarget prop, std::uint32_t address, float value) {
    for (auto& channel : pose.vertexDeltas) {
        if (channel.address == address && channel.prop == prop) {
            channel.value += value;
            return;
        }
    }
    pose.vertexDeltas.push_back({address, prop, value});
}

void BlendOrAppendSample(std::vector<MotionPropertySample>& accum, const MotionPropertySample& s) {
    for (auto& existing : accum) {
        if (existing.targetNodeIdx == s.targetNodeIdx &&
            existing.prop == s.prop &&
            existing.subIndex == s.subIndex &&
            existing.kind == s.kind &&
            (!(IsVertexAnimationChannel(s.prop, s.rgbaValue) ||
               IsVertexAnimationChannel(existing.prop, existing.rgbaValue)) || existing.rgbaValue == s.rgbaValue)) {
            const float totalW = existing.blendWeight + s.blendWeight;
            if (totalW <= 1e-6f) {
                return;
            }
            const float alpha = s.blendWeight / totalW;
            if (s.kind == MotionTrackValueKind::ColorRgba) {
                existing.rgbaValue = UnifiedMotionRuntime::LerpColorRgba(existing.rgbaValue, s.rgbaValue, alpha);
            } else {
                existing.scalarValue = existing.scalarValue + (s.scalarValue - existing.scalarValue) * alpha;
            }
            existing.blendWeight = std::min(1.0f, totalW);
            return;
        }
    }
    accum.push_back(s);
}

} // namespace

float UnifiedMotionRuntime::EvaluateCubicBezier01(float t, float x1, float y1, float x2, float y2) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    if (t <= 0.0f || t >= 1.0f) {
        return t;
    }
    x1 = std::clamp(x1, 0.0f, 1.0f);
    x2 = std::clamp(x2, 0.0f, 1.0f);
    const float ax = 3.0f * x1 - 3.0f * x2 + 1.0f;
    const float bx = 3.0f * x2 - 6.0f * x1;
    const float cx = 3.0f * x1;

    float u = t;
    for (int iter = 0; iter < 6; ++iter) {
        const float x = ((ax * u + bx) * u + cx) * u - t;
        const float dx = (3.0f * ax * u + 2.0f * bx) * u + cx;
        if (std::fabs(x) < 1e-5f || std::fabs(dx) < 1e-6f) {
            break;
        }
        u = std::clamp(u - x / dx, 0.0f, 1.0f);
    }
    const float ay = 3.0f * y1 - 3.0f * y2 + 1.0f;
    const float by = 3.0f * y2 - 6.0f * y1;
    const float cy = 3.0f * y1;
    return ((ay * u + by) * u + cy) * u;
}

std::uint32_t UnifiedMotionRuntime::LerpColorRgba(std::uint32_t a, std::uint32_t b, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    auto lerpChan = [&](unsigned shift) -> std::uint32_t {
        const float ca = static_cast<float>((a >> shift) & 0xFFu);
        const float cb = static_cast<float>((b >> shift) & 0xFFu);
        const float v = std::clamp(ca + (cb - ca) * t + 0.5f, 0.0f, 255.0f);
        return static_cast<std::uint32_t>(v) << shift;
    };
    return lerpChan(0u) | lerpChan(8u) | lerpChan(16u) | lerpChan(24u);
}

void UnifiedMotionRuntime::WakeHost() noexcept {
    if (wakeHostCallback_) {
        wakeHostCallback_();
    }
}

UnifiedMotionRuntime::InstanceSlot* UnifiedMotionRuntime::ResolveSlot(MotionInstanceHandle h) noexcept {
    if (!h.IsValid() || h.index >= slots_.size()) {
        return nullptr;
    }
    InstanceSlot& s = slots_[h.index];
    if (!s.alive || s.pendingDestroy || s.generation != h.generation) {
        return nullptr;
    }
    return &s;
}

const UnifiedMotionRuntime::InstanceSlot* UnifiedMotionRuntime::ResolveSlot(MotionInstanceHandle h) const noexcept {
    if (!h.IsValid() || h.index >= slots_.size()) {
        return nullptr;
    }
    const InstanceSlot& s = slots_[h.index];
    if (!s.alive || s.pendingDestroy || s.generation != h.generation) {
        return nullptr;
    }
    return &s;
}

void UnifiedMotionRuntime::InitStateMachineRuntime(InstanceSlot& slot) {
    slot.inputValues.clear();
    slot.triggerPending.clear();
    slot.layers.clear();
    slot.springStates.clear();
    slot.hasListeners = false;

    if (!slot.doc || !slot.doc->Valid()) {
        slot.idleState = MotionIdleState::Sleeping;
        return;
    }
    const MotionDocumentView& v = slot.doc->View();
    if (slot.artboardIdx >= v.artboards.size()) {
        slot.artboardIdx = 0u;
    }
    const MotionArtboardDef& ab = v.artboards[slot.artboardIdx];
    slot.hasListeners = !v.listeners.empty();

    if (slot.stateMachineIdx == kMotionInvalidIndex) {
        slot.stateMachineIdx = ab.defaultStateMachineIdx;
    }
    if (slot.stateMachineIdx < v.stateMachines.size()) {
        const MotionStateMachineDef& sm = v.stateMachines[slot.stateMachineIdx];
        const auto inputs = v.smInputs.subspan(sm.inputsRange.offset, sm.inputsRange.count);
        slot.inputValues.resize(inputs.size(), 0.0f);
        slot.triggerPending.resize(inputs.size(), 0u);
        for (std::size_t i = 0u; i < inputs.size(); ++i) {
            slot.inputValues[i] = inputs[i].defaultValue;
        }

        const auto layers = v.smLayers.subspan(sm.layersRange.offset, sm.layersRange.count);
        slot.layers.resize(layers.size());
        for (std::size_t li = 0u; li < layers.size(); ++li) {
            MotionLayerRuntimeState& ls = slot.layers[li];
            ls.layerIdx = static_cast<std::uint32_t>(li);
            ls.currentStateIdx = layers[li].entryStateIdx;
            ls.previousStateIdx = kMotionInvalidIndex;
            ls.activeTransitionIdx = kMotionInvalidIndex;
            ls.layerWeight = layers[li].defaultWeight;
            ls.blendAlpha = 1.0f;

            // Auto-advance from Entry state if it has an unconditional outgoing transition
            const auto states = v.smStates.subspan(layers[li].statesRange.offset, layers[li].statesRange.count);
            if (ls.currentStateIdx < states.size() && states[ls.currentStateIdx].kind == MotionSmStateKind::Entry) {
                const auto trans = v.smTransitions.subspan(
                    states[ls.currentStateIdx].transitionsRange.offset,
                    states[ls.currentStateIdx].transitionsRange.count);
                for (std::size_t ti = 0u; ti < trans.size(); ++ti) {
                    if (trans[ti].conditionsRange.count == 0u && trans[ti].toStateIdx < states.size()) {
                        ls.currentStateIdx = trans[ti].toStateIdx;
                        break;
                    }
                }
            }
        }
        slot.idleState = MotionIdleState::Active;
    } else if (ab.defaultClipIdx < v.clips.size()) {
        slot.activeClipIdx = ab.defaultClipIdx;
        slot.standaloneClipTimeSec = 0.0f;
        slot.standaloneClipFinished = false;
        slot.idleState = MotionIdleState::Active;
    } else {
        slot.idleState = slot.hasListeners ? MotionIdleState::EventIdle : MotionIdleState::Sleeping;
    }
    slot.inputsDirty = true;
}

MotionInstanceHandle UnifiedMotionRuntime::CreateInstance(
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::uint32_t artboardIdx,
    std::uint32_t stateMachineIdx) {
    if (!doc || !doc->Valid()) {
        return MotionInstanceHandle{};
    }

    std::uint32_t idx = 0u;
    if (!freeList_.empty()) {
        idx = freeList_.back();
        freeList_.pop_back();
    } else {
        idx = static_cast<std::uint32_t>(slots_.size());
        slots_.emplace_back();
    }

    InstanceSlot& slot = slots_[idx];
    if (slot.generation == 0u) {
        slot.generation = 1u;
    }
    slot.alive = true;
    slot.pendingDestroy = false;
    slot.doc = std::move(doc);
    slot.artboardIdx = artboardIdx;
    slot.stateMachineIdx = stateMachineIdx;
    slot.activeClipIdx = kMotionInvalidIndex;
    slot.standaloneClipTimeSec = 0.0f;
    slot.elapsedTimeSec = 0.0f;
    slot.standaloneClipFinished = false;
    slot.paused = false;
    slot.speed = 1.0f;

    InitStateMachineRuntime(slot);
    slot.nodePosOverrides.clear();
    ResetEvaluatedNodesToRestPose(slot);
    if (slot.doc && slot.doc->Valid() && slot.stateMachineIdx < slot.doc->View().stateMachines.size()) {
        const MotionDocumentView& doc = slot.doc->View();
        const MotionStateMachineDef& sm = doc.stateMachines[slot.stateMachineIdx];
        const auto layers = doc.smLayers.subspan(sm.layersRange.offset, sm.layersRange.count);
        for (std::size_t li = 0u; li < layers.size() && li < slot.layers.size(); ++li) {
            const auto states = doc.smStates.subspan(layers[li].statesRange.offset, layers[li].statesRange.count);
            const MotionLayerRuntimeState& ls = slot.layers[li];
            if (ls.currentStateIdx < states.size()) {
                layerScratchSamples_.clear();
                EvaluateStateSamples(
                    slot, doc, states[ls.currentStateIdx],
                    0.0f, -1.0f, ls.layerWeight, 0.0f, false, layerScratchSamples_);
                ApplySamplesToAnimatedNodes(slot, layerScratchSamples_, false);
            }
        }
        slot.evaluatedNodes = slot.animatedNodes;
    }
    ApplyNodeOverridesAndSolveConstraints(slot);
    DiscoverNestedArtboards(slot);
    if (!slot.nestedArtboards.empty()) WakeHost();
    ++liveCount_;
    if (slot.idleState == MotionIdleState::Active) {
        WakeHost();
    }
    return MotionInstanceHandle{idx, slot.generation};
}

void UnifiedMotionRuntime::DestroyInstanceDeferred(MotionInstanceHandle handle) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot) {
        return;
    }
    slot->pendingDestroy = true;
    slot->idleState = MotionIdleState::Sleeping;
    pendingDestroys_.push_back(handle);
}

void UnifiedMotionRuntime::FlushDeferredDestroys() noexcept {
    for (const MotionInstanceHandle h : pendingDestroys_) {
        if (h.index >= slots_.size()) {
            continue;
        }
        InstanceSlot& slot = slots_[h.index];
        if (!slot.alive || slot.generation != h.generation) {
            continue;
        }
        slot.alive = false;
        slot.pendingDestroy = false;
        slot.nestedArtboards.clear();
        slot.nestedPointerTargets.clear();
        slot.nestedDepth=0u;
        slot.doc.reset();
        slot.inputValues.clear();
        slot.triggerPending.clear();
        slot.layers.clear();
        slot.springStates.clear();
        slot.animatedNodes.clear();
        slot.evaluatedNodes.clear();
        slot.evaluatedWorldMats.clear();
        slot.evalWeightAccum.clear();
        slot.nodePosOverrides.clear();
        ++slot.generation;
        if (slot.generation == 0u) {
            slot.generation = 1u;
        }
        freeList_.push_back(h.index);
        if (liveCount_ > 0u) {
            --liveCount_;
        }
    }
    pendingDestroys_.clear();
}

bool UnifiedMotionRuntime::IsAlive(MotionInstanceHandle handle) const noexcept {
    return ResolveSlot(handle) != nullptr;
}

const MotionDocumentView* UnifiedMotionRuntime::GetDocumentView(MotionInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    return (slot && slot->doc) ? &slot->doc->View() : nullptr;
}

std::uint32_t UnifiedMotionRuntime::GetArtboardIndex(MotionInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    return slot ? slot->artboardIdx : kMotionInvalidIndex;
}

std::uint32_t UnifiedMotionRuntime::GetStateMachineIndex(MotionInstanceHandle handle) const noexcept {
    const auto* slot=ResolveSlot(handle);
    return slot?slot->stateMachineIdx:kMotionInvalidIndex;
}

ConstSpan<MotionMat2D> UnifiedMotionRuntime::GetEvaluatedWorldMatrices(MotionInstanceHandle handle) const noexcept {
    const auto* slot=ResolveSlot(handle);
    return slot?ConstSpan<MotionMat2D>{slot->evaluatedWorldMats.data(),slot->evaluatedWorldMats.size()}:ConstSpan<MotionMat2D>{};
}

ConstSpan<MotionEvaluatedNodePose> UnifiedMotionRuntime::GetEvaluatedNodes(MotionInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || slot->evaluatedNodes.empty()) {
        return {};
    }
    return ConstSpan<MotionEvaluatedNodePose>{slot->evaluatedNodes.data(), slot->evaluatedNodes.size()};
}

bool UnifiedMotionRuntime::GetNodeIndexByName(
    MotionInstanceHandle handle,
    std::string_view nodeName,
    std::uint32_t& outLocalIdx) const noexcept {
    outLocalIdx = kMotionInvalidIndex;
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || nodeName.empty()) {
        return false;
    }
    const MotionDocumentView& doc = slot->doc->View();
    if (slot->artboardIdx >= doc.artboards.size()) {
        return false;
    }
    const MotionArtboardDef& ab = doc.artboards[slot->artboardIdx];
    const auto nodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    const std::uint64_t targetHash = HashMotionName64(nodeName);
    for (std::uint32_t i = 0u; i < nodes.size(); ++i) {
        if (nodes[i].name.nameHash64 == targetHash && doc.ResolveString(nodes[i].name) == nodeName) {
            outLocalIdx = i;
            return true;
        }
    }
    return false;
}

bool UnifiedMotionRuntime::GetEvaluatedWorldTransform(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx,
    float& outX,
    float& outY,
    float& outRotRad,
    float& outSx,
    float& outSy) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid()) {
        return false;
    }
    const MotionDocumentView& doc = slot->doc->View();
    if (slot->artboardIdx >= doc.artboards.size()) {
        return false;
    }
    const MotionArtboardDef& ab = doc.artboards[slot->artboardIdx];
    const auto nodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    if (localNodeIdx >= nodes.size()) {
        return false;
    }

    if (localNodeIdx < slot->evaluatedWorldMats.size()) {
        const MotionMat2D& m = slot->evaluatedWorldMats[localNodeIdx];
        outX = m.tx;
        outY = m.ty;
        outSx = std::hypot(m.m00, m.m10);
        const float det = m.m00 * m.m11 - m.m01 * m.m10;
        outSy = (det < 0.0f ? -1.0f : 1.0f) * std::hypot(m.m01, m.m11);
        outRotRad = std::atan2(m.m10, m.m00);
        return true;
    }

    // Collect ancestor chain up to 64 deep (zero heap alloc)
    std::uint32_t chain[64]{};
    std::uint32_t depth = 0u;
    std::uint32_t cur = localNodeIdx;
    const std::uint32_t abNodeOff = ab.nodesRange.offset;
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(nodes.size());
    while (cur < nodes.size() && depth < 64u) {
        chain[depth++] = cur;
        const std::uint32_t rawParent = nodes[cur].parentNodeIdx;
        std::uint32_t parent = kMotionInvalidIndex;
        if (rawParent != kMotionInvalidIndex) {
            if (rawParent >= abNodeOff && (rawParent - abNodeOff) < nodeCount) {
                parent = rawParent - abNodeOff;
            } else if (rawParent < nodeCount) {
                parent = rawParent;
            }
        }
        if (parent == kMotionInvalidIndex || parent == cur || parent >= nodes.size()) {
            break;
        }
        cur = parent;
    }

    // Compose affine 2D matrices from root down to target
    float m00 = 1.0f, m01 = 0.0f, m10 = 0.0f, m11 = 1.0f;
    float tx = ab.originX * ab.width;
    float ty = ab.originY * ab.height;
    for (std::uint32_t k = depth; k > 0u; --k) {
        const std::uint32_t ni = chain[k - 1u];
        const MotionNodeDef& nd = nodes[ni];
        const float px = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].x : nd.x;
        const float py = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].y : nd.y;
        const float rot = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].rotationRad : nd.rotationRad;
        const float sx = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].scaleX : nd.scaleX;
        const float sy = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].scaleY : nd.scaleY;
        const float c = std::cos(rot);
        const float s = std::sin(rot);
        const float l00 = c * sx;
        const float l01 = -s * sy;
        const float l10 = s * sx;
        const float l11 = c * sy;
        const float n00 = m00 * l00 + m01 * l10;
        const float n01 = m00 * l01 + m01 * l11;
        const float n10 = m10 * l00 + m11 * l10;
        const float n11 = m10 * l01 + m11 * l11;
        const float ntx = m00 * px + m01 * py + tx;
        const float nty = m10 * px + m11 * py + ty;
        m00 = n00; m01 = n01; m10 = n10; m11 = n11; tx = ntx; ty = nty;
    }
    outX = tx;
    outY = ty;
    outSx = std::hypot(m00, m10);
    outSy = std::hypot(m01, m11);
    outRotRad = std::atan2(m10, m00);
    return true;
}

bool UnifiedMotionRuntime::SetPaused(MotionInstanceHandle handle, bool paused) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot) return false;
    slot->paused = paused;
    if (!paused) {
        slot->idleState = MotionIdleState::Active;
        slot->inputsDirty = true;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetSpeed(MotionInstanceHandle handle, float speed) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot) return false;
    slot->speed = std::isfinite(speed) ? std::clamp(speed, 0.0f, 16.0f) : 1.0f;
    return true;
}

bool UnifiedMotionRuntime::SetInputFloatByName(MotionInstanceHandle handle, std::string_view name, float value) {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !std::isfinite(value)) return false;
    const auto& doc = slot->doc->View();
    const auto hash = HashMotionName64(name);
    if (doc.FindSmInputIndexByHash(slot->stateMachineIdx, hash) >= 0)
        return SetInputByNameHash(handle, hash, value);
    const auto index = FindMotionHostInput(doc, slot->stateMachineIdx, name, MotionSmInputKind::Number);
    return index != kMotionInvalidIndex && SetInputFloat(handle, index, value);
}

bool UnifiedMotionRuntime::SetInputBoolByName(MotionInstanceHandle handle, std::string_view name, bool value) {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc) return false;
    const auto& doc = slot->doc->View();
    const auto hash = HashMotionName64(name);
    if (doc.FindSmInputIndexByHash(slot->stateMachineIdx, hash) >= 0)
        return SetInputByNameHash(handle, hash, value ? 1.0f : 0.0f);
    const auto index = FindMotionHostInput(doc, slot->stateMachineIdx, name, MotionSmInputKind::Bool);
    return index != kMotionInvalidIndex && SetInputBool(handle, index, value);
}

bool UnifiedMotionRuntime::FireTriggerByName(MotionInstanceHandle handle, std::string_view name) {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc) return false;
    const auto& doc = slot->doc->View();
    const auto hash = HashMotionName64(name);
    if (doc.FindSmInputIndexByHash(slot->stateMachineIdx, hash) >= 0)
        return FireTriggerByNameHash(handle, hash);
    const auto index = FindMotionHostInput(doc, slot->stateMachineIdx, name, MotionSmInputKind::Trigger);
    return index != kMotionInvalidIndex && FireTrigger(handle, index);
}

namespace {

inline constexpr float kMotionPi = 3.14159265358979323846f;

[[nodiscard]] float WrapAngleRad(float a) noexcept {
    while (a > kMotionPi) a -= 2.0f * kMotionPi;
    while (a < -kMotionPi) a += 2.0f * kMotionPi;
    return a;
}

[[nodiscard]] float LerpAngleRad(float from, float to, float t) noexcept {
    const float diff = WrapAngleRad(to - from);
    return from + diff * std::clamp(t, 0.0f, 1.0f);
}

[[nodiscard]] MotionMat2D MakeLocalMat2D(const MotionEvaluatedNodePose& p) noexcept {
    const float c = std::cos(p.rotationRad);
    const float s = std::sin(p.rotationRad);
    MotionMat2D m{};
    m.m00 = c * p.scaleX;
    m.m01 = -s * p.scaleY;
    m.m10 = s * p.scaleX;
    m.m11 = c * p.scaleY;
    m.tx = p.x;
    m.ty = p.y;
    return m;
}

[[nodiscard]] MotionMat2D MultiplyMat2D(const MotionMat2D& a, const MotionMat2D& b) noexcept {
    MotionMat2D o{};
    o.m00 = a.m00 * b.m00 + a.m01 * b.m10;
    o.m01 = a.m00 * b.m01 + a.m01 * b.m11;
    o.m10 = a.m10 * b.m00 + a.m11 * b.m10;
    o.m11 = a.m10 * b.m01 + a.m11 * b.m11;
    o.tx = a.m00 * b.tx + a.m01 * b.ty + a.tx;
    o.ty = a.m10 * b.tx + a.m11 * b.ty + a.ty;
    return o;
}

[[nodiscard]] bool InvertMat2D(const MotionMat2D& m, MotionMat2D& outInv) noexcept {
    const float det = m.m00 * m.m11 - m.m01 * m.m10;
    if (std::fabs(det) <= 1e-8f) {
        return false;
    }
    const float invDet = 1.0f / det;
    outInv.m00 = m.m11 * invDet;
    outInv.m01 = -m.m01 * invDet;
    outInv.m10 = -m.m10 * invDet;
    outInv.m11 = m.m00 * invDet;
    outInv.tx = -(outInv.m00 * m.tx + outInv.m01 * m.ty);
    outInv.ty = -(outInv.m10 * m.tx + outInv.m11 * m.ty);
    return true;
}

[[nodiscard]] std::uint32_t ResolveLocalNodeIdx(
    std::uint32_t rawIdx,
    std::uint32_t abNodeOff,
    std::uint32_t nodeCount,
    bool strictGlobalRange = false) noexcept {
    if (rawIdx == kMotionInvalidIndex) {
        return kMotionInvalidIndex;
    }
    if (rawIdx >= abNodeOff && (rawIdx - abNodeOff) < nodeCount) {
        return rawIdx - abNodeOff;
    }
    if (!strictGlobalRange && rawIdx < nodeCount) {
        return rawIdx;
    }
    return kMotionInvalidIndex;
}

[[nodiscard]] MotionMat2D MakeFromTRS(float x, float y, float rotRad, float sx, float sy) noexcept {
    const float c = std::cos(rotRad);
    const float s = std::sin(rotRad);
    MotionMat2D m{};
    m.m00 = c * sx;
    m.m01 = -s * sy;
    m.m10 = s * sx;
    m.m11 = c * sy;
    m.tx = x;
    m.ty = y;
    return m;
}

void DecomposeMat2D(
    const MotionMat2D& m,
    float& outX, float& outY, float& outRot, float& outSx, float& outSy) noexcept {
    outX = m.tx;
    outY = m.ty;
    outRot = std::atan2(m.m10, m.m00);
    outSx = std::hypot(m.m00, m.m10);
    const float det = m.m00 * m.m11 - m.m01 * m.m10;
    outSy = (det < 0.0f ? -1.0f : 1.0f) * std::hypot(m.m01, m.m11);
}

[[nodiscard]] MotionMat2D ComputeNodeWorldMat2D(
    const ConstSpan<MotionNodeDef>& abNodes,
    const std::vector<MotionEvaluatedNodePose>& poses,
    std::uint32_t localIdx,
    std::uint32_t abNodeOff = 0u,
    float abOriginPxX = 0.0f,
    float abOriginPxY = 0.0f) noexcept {
    const std::size_t n = abNodes.size();
    if (localIdx >= n || localIdx >= poses.size()) {
        return MotionMat2D{};
    }
    std::uint32_t chain[64]{};
    std::uint32_t depth = 0u;
    std::uint32_t cur = localIdx;
    while (cur < n && depth < 64u) {
        chain[depth++] = cur;
        const std::uint32_t parent = ResolveLocalNodeIdx(
            abNodes[cur].parentNodeIdx, abNodeOff, static_cast<std::uint32_t>(n));
        if (parent == kMotionInvalidIndex || parent == cur || parent >= n) {
            break;
        }
        cur = parent;
    }
    MotionMat2D m{};
    m.tx = abOriginPxX;
    m.ty = abOriginPxY;
    for (std::uint32_t i = depth; i > 0u; --i) {
        m = MultiplyMat2D(m, MakeLocalMat2D(poses[chain[i - 1u]]));
    }
    return m;
}

void SolveArtboardHierarchyAndConstraints(
    const MotionDocumentView& doc,
    std::uint32_t artboardIdx,
    std::vector<MotionEvaluatedNodePose>& poses,
    std::vector<MotionMat2D>& outWorldMats) {
    outWorldMats.clear();
    if (artboardIdx >= doc.artboards.size()) {
        return;
    }
    const MotionArtboardDef& ab = doc.artboards[artboardIdx];
    const auto abNodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    const std::uint32_t abNodeOff = ab.nodesRange.offset;
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(abNodes.size());
    if (nodeCount == 0u) {
        return;
    }
    if (poses.size() != nodeCount) {
        poses.resize(nodeCount);
        for (std::uint32_t i = 0u; i < nodeCount; ++i) {
            const MotionNodeDef& nd = abNodes[i];
            poses[i].x = nd.x;
            poses[i].y = nd.y;
            poses[i].rotationRad = nd.rotationRad;
            poses[i].scaleX = nd.scaleX;
            poses[i].scaleY = nd.scaleY;
            poses[i].opacity = nd.opacity;
            poses[i].hidden = (nd.hidden != 0u);
        }
    }

    const float abOx = ab.originX * ab.width;
    const float abOy = ab.originY * ab.height;
    const bool multiArtboard = (doc.artboards.size() > 1u);

    // 1. Collect constraints belonging to this artboard.
    //    For multi-artboard documents, ownerNodeIdx must belong strictly to [abNodeOff, abNodeOff + nodeCount).
    std::vector<std::vector<const MotionConstraintDef*>> nodeConstraints(nodeCount);
    std::vector<const MotionConstraintDef*> ikConstraints;
    if (!doc.constraints.empty()) {
        for (const MotionConstraintDef& c : doc.constraints) {
            const float strength = std::clamp(c.strength, 0.0f, 1.0f);
            if (strength <= 1e-5f) {
                continue;
            }
            const std::uint32_t ownerIdx = ResolveLocalNodeIdx(c.ownerNodeIdx, abNodeOff, nodeCount, multiArtboard);
            const std::uint32_t targetIdx = ResolveLocalNodeIdx(c.targetNodeIdx, abNodeOff, nodeCount, multiArtboard);
            if (ownerIdx == kMotionInvalidIndex || targetIdx == kMotionInvalidIndex) {
                continue;
            }
            if (c.kind == MotionConstraintKind::IkTwoBone) {
                ikConstraints.push_back(&c);
            } else if (ownerIdx != targetIdx) {
                nodeConstraints[ownerIdx].push_back(&c);
            }
        }
    }

    // 2. Solve 2-Bone IK constraints first (mutates upper/lower local rotations)
    for (const MotionConstraintDef* cp : ikConstraints) {
        const MotionConstraintDef& c = *cp;
        const float strength = std::clamp(c.strength, 0.0f, 1.0f);
        const std::uint32_t targetIdx = ResolveLocalNodeIdx(c.targetNodeIdx, abNodeOff, nodeCount, multiArtboard);
        std::uint32_t upperIdx = kMotionInvalidIndex;
        std::uint32_t lowerIdx = kMotionInvalidIndex;
        if (c.auxNodeIdx != kMotionInvalidIndex) {
            upperIdx = ResolveLocalNodeIdx(c.ownerNodeIdx, abNodeOff, nodeCount, multiArtboard);
            lowerIdx = ResolveLocalNodeIdx(c.auxNodeIdx, abNodeOff, nodeCount, multiArtboard);
        } else {
            lowerIdx = ResolveLocalNodeIdx(c.ownerNodeIdx, abNodeOff, nodeCount, multiArtboard);
            if (lowerIdx != kMotionInvalidIndex) {
                const std::uint32_t p = ResolveLocalNodeIdx(abNodes[lowerIdx].parentNodeIdx, abNodeOff, nodeCount, multiArtboard);
                if (p < nodeCount && p != lowerIdx) {
                    upperIdx = p;
                }
            }
        }
        if (upperIdx == kMotionInvalidIndex || lowerIdx == kMotionInvalidIndex || upperIdx == lowerIdx) {
            continue;
        }

        const MotionEvaluatedNodePose& lowerPose = poses[lowerIdx];
        const float lx = lowerPose.x;
        const float ly = lowerPose.y;
        float l1Local = std::hypot(lx, ly);
        float lowerBaseAngle = 0.0f;
        if (l1Local > 1e-4f) {
            lowerBaseAngle = std::atan2(ly, lx);
        } else {
            l1Local = abNodes[upperIdx].boneLength;
        }
        if (l1Local <= 1e-4f) {
            continue;
        }

        float l2Local = abNodes[lowerIdx].boneLength;
        if (l2Local <= 1e-4f) {
            for (std::uint32_t ci = 0u; ci < nodeCount; ++ci) {
                const std::uint32_t pLocal = ResolveLocalNodeIdx(abNodes[ci].parentNodeIdx, abNodeOff, nodeCount, multiArtboard);
                if (pLocal == lowerIdx) {
                    const float cd = std::hypot(poses[ci].x, poses[ci].y);
                    if (cd > 1e-4f) {
                        l2Local = cd;
                        break;
                    }
                }
            }
        }
        if (l2Local <= 1e-4f) {
            l2Local = l1Local;
        }

        const std::uint32_t upperParentIdx = ResolveLocalNodeIdx(abNodes[upperIdx].parentNodeIdx, abNodeOff, nodeCount, multiArtboard);
        const MotionMat2D upperParentW = (upperParentIdx < nodeCount && upperParentIdx != upperIdx)
            ? ComputeNodeWorldMat2D(abNodes, poses, upperParentIdx, abNodeOff, abOx, abOy)
            : MotionMat2D{1.0f, 0.0f, 0.0f, 1.0f, abOx, abOy};
        const MotionMat2D upperW = ComputeNodeWorldMat2D(abNodes, poses, upperIdx, abNodeOff, abOx, abOy);
        const MotionMat2D targetW = ComputeNodeWorldMat2D(abNodes, poses, targetIdx, abNodeOff, abOx, abOy);

        const float pScale = 0.5f * (std::hypot(upperParentW.m00, upperParentW.m10) +
                                     std::hypot(upperParentW.m01, upperParentW.m11));
        const float effPScale = (pScale > 1e-4f) ? pScale : 1.0f;
        const float uScale = std::max(1e-4f, std::fabs(poses[upperIdx].scaleX));
        const float lScale = std::max(1e-4f, std::fabs(poses[lowerIdx].scaleX));
        const float L1 = l1Local * effPScale * uScale;
        const float L2 = l2Local * effPScale * uScale * lScale;

        const float dx = targetW.tx - upperW.tx;
        const float dy = targetW.ty - upperW.ty;
        const float rawDist = std::hypot(dx, dy);
        const float minD = std::fabs(L1 - L2) + 1e-4f;
        const float maxD = std::max(minD, (L1 + L2) - 1e-4f);
        const float d = std::clamp(rawDist, minD, maxD);

        const float targetAngle = (rawDist > 1e-5f) ? std::atan2(dy, dx) : 0.0f;
        const float cosAlpha = std::clamp((L1 * L1 + d * d - L2 * L2) / (2.0f * L1 * d), -1.0f, 1.0f);
        const float cosBeta = std::clamp((L1 * L1 + L2 * L2 - d * d) / (2.0f * L1 * L2), -1.0f, 1.0f);
        const float alpha = std::acos(cosAlpha);
        const float beta = std::acos(cosBeta);

        const float bendSign = ((c.flags & 8u) != 0u) ? -1.0f : 1.0f;
        const float parentWorldRot = std::atan2(upperParentW.m10, upperParentW.m00);
        const float desiredUpperLocal = WrapAngleRad((targetAngle - bendSign * alpha) - parentWorldRot - lowerBaseAngle);
        const float desiredLowerLocal = WrapAngleRad(lowerBaseAngle + bendSign * (kMotionPi - beta));

        poses[upperIdx].rotationRad = LerpAngleRad(poses[upperIdx].rotationRad, desiredUpperLocal, strength);
        poses[lowerIdx].rotationRad = LerpAngleRad(poses[lowerIdx].rotationRad, desiredLowerLocal, strength);
    }

    // 3. Topological sort over parent & constraint target dependencies (min-heap preserves component order)
    std::vector<std::uint32_t> evalOrder;
    evalOrder.reserve(nodeCount);
    std::vector<std::uint32_t> parentOf(nodeCount, kMotionInvalidIndex);
    std::vector<std::vector<std::uint32_t>> depAdj(nodeCount);
    std::vector<std::uint32_t> inDeg(nodeCount, 0u);
    for (std::uint32_t i = 0u; i < nodeCount; ++i) {
        const std::uint32_t p = ResolveLocalNodeIdx(abNodes[i].parentNodeIdx, abNodeOff, nodeCount);
        if (p < nodeCount && p != i) {
            parentOf[i] = p;
            depAdj[p].push_back(i);
            ++inDeg[i];
        }
        for (const MotionConstraintDef* cp : nodeConstraints[i]) {
            const std::uint32_t t = ResolveLocalNodeIdx(cp->targetNodeIdx, abNodeOff, nodeCount, multiArtboard);
            if (t < nodeCount && t != i) {
                depAdj[t].push_back(i);
                ++inDeg[i];
            }
        }
    }
    std::vector<std::uint32_t> ready;
    ready.reserve(nodeCount);
    auto cmpGreater = [](std::uint32_t a, std::uint32_t b) noexcept { return a > b; };
    for (std::uint32_t i = 0u; i < nodeCount; ++i) {
        if (inDeg[i] == 0u) {
            ready.push_back(i);
        }
    }
    std::make_heap(ready.begin(), ready.end(), cmpGreater);
    std::vector<std::uint8_t> emitted(nodeCount, 0u);
    while (!ready.empty()) {
        std::pop_heap(ready.begin(), ready.end(), cmpGreater);
        const std::uint32_t u = ready.back();
        ready.pop_back();
        if (emitted[u]) continue;
        emitted[u] = 1u;
        evalOrder.push_back(u);
        for (const std::uint32_t v : depAdj[u]) {
            if (inDeg[v] > 0u && --inDeg[v] == 0u) {
                ready.push_back(v);
                std::push_heap(ready.begin(), ready.end(), cmpGreater);
            }
        }
    }
    if (evalOrder.size() < nodeCount) {
        for (std::uint32_t i = 0u; i < nodeCount; ++i) {
            if (!emitted[i]) {
                evalOrder.push_back(i);
            }
        }
    }

    // 4. Evaluate local & world matrices in topological order, solving attached constraints in-place
    std::vector<MotionMat2D> localMats(nodeCount);
    outWorldMats.assign(nodeCount, MotionMat2D{});
    const MotionMat2D artboardOriginMat{1.0f, 0.0f, 0.0f, 1.0f, abOx, abOy};

    for (const std::uint32_t ch : evalOrder) {
        MotionEvaluatedNodePose& pose = poses[ch];
        localMats[ch] = MakeLocalMat2D(pose);
        const std::uint32_t pid = parentOf[ch];
        const MotionMat2D& parentW = (pid < nodeCount) ? outWorldMats[pid] : artboardOriginMat;
        outWorldMats[ch] = MultiplyMat2D(parentW, localMats[ch]);

        for (const MotionConstraintDef* cp : nodeConstraints[ch]) {
            const MotionConstraintDef& c = *cp;
            const float strength = std::clamp(c.strength, 0.0f, 1.0f);
            if (strength <= 1e-5f) continue;
            const std::uint32_t targetIdx = ResolveLocalNodeIdx(c.targetNodeIdx, abNodeOff, nodeCount, multiArtboard);
            if (targetIdx >= nodeCount || targetIdx == ch) continue;

            const MotionMat2D& tgtMat = (c.srcSpace == 1u) ? localMats[targetIdx] : outWorldMats[targetIdx];
            const bool hasOffset = (c.flags & 1u) != 0u;
            const bool copyX = ((c.flags & 6u) == 0u) || ((c.flags & 2u) != 0u);
            const bool copyY = ((c.flags & 6u) == 0u) || ((c.flags & 4u) != 0u);

            if (c.kind == MotionConstraintKind::Translation) {
                if (c.dstSpace == 1u) {
                    const float ox = hasOffset ? pose.x : 0.0f;
                    const float oy = hasOffset ? pose.y : 0.0f;
                    const float dx = copyX ? (tgtMat.tx * c.copyFactorX + ox) : pose.x;
                    const float dy = copyY ? (tgtMat.ty * c.copyFactorY + oy) : pose.y;
                    pose.x += (dx - pose.x) * strength;
                    pose.y += (dy - pose.y) * strength;
                    localMats[ch].tx = pose.x;
                    localMats[ch].ty = pose.y;
                    outWorldMats[ch].tx = parentW.m00 * pose.x + parentW.m01 * pose.y + parentW.tx;
                    outWorldMats[ch].ty = parentW.m10 * pose.x + parentW.m11 * pose.y + parentW.ty;
                } else {
                    float offX = 0.0f;
                    float offY = 0.0f;
                    if (hasOffset) {
                        offX = parentW.m00 * pose.x + parentW.m01 * pose.y;
                        offY = parentW.m10 * pose.x + parentW.m11 * pose.y;
                    }
                    const float wx = outWorldMats[ch].tx;
                    const float wy = outWorldMats[ch].ty;
                    const float dx = copyX ? (tgtMat.tx * c.copyFactorX + offX) : wx;
                    const float dy = copyY ? (tgtMat.ty * c.copyFactorY + offY) : wy;
                    outWorldMats[ch].tx = wx + (dx - wx) * strength;
                    outWorldMats[ch].ty = wy + (dy - wy) * strength;
                    MotionMat2D invParent{};
                    if (InvertMat2D(parentW, invParent)) {
                        pose.x = invParent.m00 * outWorldMats[ch].tx + invParent.m01 * outWorldMats[ch].ty + invParent.tx;
                        pose.y = invParent.m10 * outWorldMats[ch].tx + invParent.m11 * outWorldMats[ch].ty + invParent.ty;
                        localMats[ch].tx = pose.x;
                        localMats[ch].ty = pose.y;
                    }
                }
            } else if (c.kind == MotionConstraintKind::Scale) {
                float wx = 0.0f, wy = 0.0f, wRot = 0.0f, wSx = 1.0f, wSy = 1.0f;
                float tx = 0.0f, ty = 0.0f, tRot = 0.0f, tSx = 1.0f, tSy = 1.0f;
                DecomposeMat2D(outWorldMats[ch], wx, wy, wRot, wSx, wSy);
                DecomposeMat2D(tgtMat, tx, ty, tRot, tSx, tSy);
                const float dsx = copyX ? (tSx * c.copyFactorX * (hasOffset ? pose.scaleX : 1.0f)) : wSx;
                const float dsy = copyY ? (tSy * c.copyFactorY * (hasOffset ? pose.scaleY : 1.0f)) : wSy;
                wSx += (dsx - wSx) * strength;
                wSy += (dsy - wSy) * strength;
                outWorldMats[ch] = MakeFromTRS(wx, wy, wRot, wSx, wSy);
                MotionMat2D invParent{};
                if (InvertMat2D(parentW, invParent)) {
                    const MotionMat2D newLocal = MultiplyMat2D(invParent, outWorldMats[ch]);
                    float lx = 0.0f, ly = 0.0f, lr = 0.0f, lsx = 1.0f, lsy = 1.0f;
                    DecomposeMat2D(newLocal, lx, ly, lr, lsx, lsy);
                    pose.scaleX = lsx;
                    pose.scaleY = lsy;
                    localMats[ch] = newLocal;
                }
            } else if (c.kind == MotionConstraintKind::Rotation) {
                float wx = 0.0f, wy = 0.0f, wRot = 0.0f, wSx = 1.0f, wSy = 1.0f;
                float tx = 0.0f, ty = 0.0f, tRot = 0.0f, tSx = 1.0f, tSy = 1.0f;
                DecomposeMat2D(outWorldMats[ch], wx, wy, wRot, wSx, wSy);
                DecomposeMat2D(tgtMat, tx, ty, tRot, tSx, tSy);
                float dr = copyX ? (tRot * c.copyFactorX + (hasOffset ? pose.rotationRad : 0.0f)) : wRot;
                if (c.minVal < c.maxVal) {
                    dr = std::clamp(dr, c.minVal, c.maxVal);
                }
                const float diff = WrapAngleRad(dr - wRot);
                wRot += diff * strength;
                outWorldMats[ch] = MakeFromTRS(wx, wy, wRot, wSx, wSy);
                MotionMat2D invParent{};
                if (InvertMat2D(parentW, invParent)) {
                    const MotionMat2D newLocal = MultiplyMat2D(invParent, outWorldMats[ch]);
                    float lx = 0.0f, ly = 0.0f, lr = 0.0f, lsx = 1.0f, lsy = 1.0f;
                    DecomposeMat2D(newLocal, lx, ly, lr, lsx, lsy);
                    pose.rotationRad = lr;
                    localMats[ch] = newLocal;
                }
            } else if (c.kind == MotionConstraintKind::LookAt) {
                const float dx = outWorldMats[targetIdx].tx - outWorldMats[ch].tx;
                const float dy = outWorldMats[targetIdx].ty - outWorldMats[ch].ty;
                if (std::hypot(dx, dy) > 1e-5f) {
                    const float aimWorldRot = std::atan2(dy, dx);
                    const float parentWorldRot = std::atan2(parentW.m10, parentW.m00);
                    const float offsetRad = hasOffset ? abNodes[ch].rotationRad : 0.0f;
                    float desiredLocal = WrapAngleRad(aimWorldRot - parentWorldRot + offsetRad);
                    if (c.minVal < c.maxVal) {
                        desiredLocal = std::clamp(desiredLocal, c.minVal, c.maxVal);
                    }
                    pose.rotationRad = LerpAngleRad(pose.rotationRad, desiredLocal, strength);
                    localMats[ch] = MakeLocalMat2D(pose);
                    outWorldMats[ch] = MultiplyMat2D(parentW, localMats[ch]);
                }
            } else if (c.kind == MotionConstraintKind::Distance) {
                const float dx = outWorldMats[ch].tx - outWorldMats[targetIdx].tx;
                const float dy = outWorldMats[ch].ty - outWorldMats[targetIdx].ty;
                const float dist = std::hypot(dx, dy);
                float desiredDist = dist;
                if (c.minVal > 0.0f && dist < c.minVal) desiredDist = c.minVal;
                if (c.maxVal > 0.0f && dist > c.maxVal) desiredDist = c.maxVal;
                if (std::fabs(desiredDist - dist) > 1e-4f) {
                    const float nx = (dist > 1e-5f) ? (dx / dist) : 1.0f;
                    const float ny = (dist > 1e-5f) ? (dy / dist) : 0.0f;
                    const float dstWx = outWorldMats[targetIdx].tx + nx * desiredDist;
                    const float dstWy = outWorldMats[targetIdx].ty + ny * desiredDist;
                    outWorldMats[ch].tx += (dstWx - outWorldMats[ch].tx) * strength;
                    outWorldMats[ch].ty += (dstWy - outWorldMats[ch].ty) * strength;
                    MotionMat2D invParent{};
                    if (InvertMat2D(parentW, invParent)) {
                        pose.x = invParent.m00 * outWorldMats[ch].tx + invParent.m01 * outWorldMats[ch].ty + invParent.tx;
                        pose.y = invParent.m10 * outWorldMats[ch].tx + invParent.m11 * outWorldMats[ch].ty + invParent.ty;
                        localMats[ch].tx = pose.x;
                        localMats[ch].ty = pose.y;
                    }
                }
            }
        }
    }
}

} // namespace

bool UnifiedMotionRuntime::SetNodePositionOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx,
    float x,
    float y) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || localNodeIdx >= slot->evaluatedNodes.size()) {
        return false;
    }
    if (slot->nodePosOverrides.size() < slot->evaluatedNodes.size()) {
        slot->nodePosOverrides.resize(slot->evaluatedNodes.size());
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    const bool changed = !ov.active || std::fabs(ov.x - x) > 1e-5f || std::fabs(ov.y - y) > 1e-5f;
    ov.x = x;
    ov.y = y;
    ov.active = true;
    if (changed) {
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetNodePositionOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName,
    float x,
    float y) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return SetNodePositionOverride(handle, localIdx, x, y);
}

bool UnifiedMotionRuntime::SetNodeRotationOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx,
    float rotRad) {
    if (!std::isfinite(rotRad)) {
        return false;
    }
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || localNodeIdx >= slot->evaluatedNodes.size()) {
        return false;
    }
    if (slot->nodePosOverrides.size() < slot->evaluatedNodes.size()) {
        slot->nodePosOverrides.resize(slot->evaluatedNodes.size());
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    const bool changed = !ov.hasRotation || std::fabs(ov.rotationRad - rotRad) > 1e-5f;
    ov.rotationRad = rotRad;
    ov.hasRotation = true;
    if (changed) {
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetNodeRotationOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName,
    float rotRad) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return SetNodeRotationOverride(handle, localIdx, rotRad);
}

bool UnifiedMotionRuntime::SetNodeScaleOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx,
    float sx,
    float sy) {
    if (!std::isfinite(sx) || !std::isfinite(sy)) {
        return false;
    }
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || localNodeIdx >= slot->evaluatedNodes.size()) {
        return false;
    }
    if (slot->nodePosOverrides.size() < slot->evaluatedNodes.size()) {
        slot->nodePosOverrides.resize(slot->evaluatedNodes.size());
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    const bool changed = !ov.hasScale || std::fabs(ov.scaleX - sx) > 1e-5f || std::fabs(ov.scaleY - sy) > 1e-5f;
    ov.scaleX = sx;
    ov.scaleY = sy;
    ov.hasScale = true;
    if (changed) {
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetNodeScaleOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName,
    float sx,
    float sy) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return SetNodeScaleOverride(handle, localIdx, sx, sy);
}

bool UnifiedMotionRuntime::SetNodeOpacityOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx,
    float opacity) {
    if (!std::isfinite(opacity)) {
        return false;
    }
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || localNodeIdx >= slot->evaluatedNodes.size()) {
        return false;
    }
    if (slot->nodePosOverrides.size() < slot->evaluatedNodes.size()) {
        slot->nodePosOverrides.resize(slot->evaluatedNodes.size());
    }
    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    const bool changed = !ov.hasOpacity || std::fabs(ov.opacity - clamped) > 1e-5f;
    ov.opacity = clamped;
    ov.hasOpacity = true;
    if (changed) {
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetNodeOpacityOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName,
    float opacity) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return SetNodeOpacityOverride(handle, localIdx, opacity);
}

bool UnifiedMotionRuntime::ClearNodePositionOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || localNodeIdx >= slot->nodePosOverrides.size()) {
        return false;
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    if (ov.active) {
        ov.active = false;
        if (localNodeIdx < slot->animatedNodes.size() && localNodeIdx < slot->evaluatedNodes.size()) {
            slot->evaluatedNodes[localNodeIdx].x = slot->animatedNodes[localNodeIdx].x;
            slot->evaluatedNodes[localNodeIdx].y = slot->animatedNodes[localNodeIdx].y;
        }
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::ClearNodePositionOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return ClearNodePositionOverride(handle, localIdx);
}

bool UnifiedMotionRuntime::ClearNodeRotationOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || localNodeIdx >= slot->nodePosOverrides.size()) {
        return false;
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    if (ov.hasRotation) {
        ov.hasRotation = false;
        if (localNodeIdx < slot->animatedNodes.size() && localNodeIdx < slot->evaluatedNodes.size()) {
            slot->evaluatedNodes[localNodeIdx].rotationRad = slot->animatedNodes[localNodeIdx].rotationRad;
        }
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::ClearNodeRotationOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return ClearNodeRotationOverride(handle, localIdx);
}

bool UnifiedMotionRuntime::ClearNodeScaleOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || localNodeIdx >= slot->nodePosOverrides.size()) {
        return false;
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    if (ov.hasScale) {
        ov.hasScale = false;
        if (localNodeIdx < slot->animatedNodes.size() && localNodeIdx < slot->evaluatedNodes.size()) {
            slot->evaluatedNodes[localNodeIdx].scaleX = slot->animatedNodes[localNodeIdx].scaleX;
            slot->evaluatedNodes[localNodeIdx].scaleY = slot->animatedNodes[localNodeIdx].scaleY;
        }
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::ClearNodeScaleOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return ClearNodeScaleOverride(handle, localIdx);
}

bool UnifiedMotionRuntime::ClearNodeOpacityOverride(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || localNodeIdx >= slot->nodePosOverrides.size()) {
        return false;
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    if (ov.hasOpacity) {
        ov.hasOpacity = false;
        if (localNodeIdx < slot->animatedNodes.size() && localNodeIdx < slot->evaluatedNodes.size()) {
            slot->evaluatedNodes[localNodeIdx].opacity = slot->animatedNodes[localNodeIdx].opacity;
        }
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::ClearNodeOpacityOverrideByName(
    MotionInstanceHandle handle,
    std::string_view nodeName) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return ClearNodeOpacityOverride(handle, localIdx);
}

bool UnifiedMotionRuntime::ClearNodeOverrides(
    MotionInstanceHandle handle,
    std::uint32_t localNodeIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || localNodeIdx >= slot->nodePosOverrides.size()) {
        return false;
    }
    auto& ov = slot->nodePosOverrides[localNodeIdx];
    if (ov.active || ov.hasRotation || ov.hasScale || ov.hasOpacity) {
        ov.active = false;
        ov.hasRotation = false;
        ov.hasScale = false;
        ov.hasOpacity = false;
        if (localNodeIdx < slot->animatedNodes.size() && localNodeIdx < slot->evaluatedNodes.size()) {
            slot->evaluatedNodes[localNodeIdx] = slot->animatedNodes[localNodeIdx];
        }
        ApplyNodeOverridesAndSolveConstraints(*slot);
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::ClearNodeOverridesByName(
    MotionInstanceHandle handle,
    std::string_view nodeName) {
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!GetNodeIndexByName(handle, nodeName, localIdx)) {
        return false;
    }
    return ClearNodeOverrides(handle, localIdx);
}

float UnifiedMotionRuntime::GetElapsedTimeSec(MotionInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    return slot ? slot->elapsedTimeSec : 0.0f;
}

void UnifiedMotionRuntime::EvaluateNestedArtboardPose(
    const MotionDocumentView& doc,
    std::uint32_t artboardIdx,
    std::uint8_t driverKind,
    std::uint32_t driverAnimId,
    float timeOrNormT,
    float speed,
    bool playing,
    std::vector<MotionEvaluatedNodePose>& outPoses,
    std::vector<MotionMat2D>& outWorldMats) {
    outPoses.clear();
    outWorldMats.clear();
    if (!doc.Valid() || artboardIdx >= doc.artboards.size()) {
        return;
    }
    const MotionArtboardDef& ab = doc.artboards[artboardIdx];
    const auto abNodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    const std::uint32_t abNodeOff = ab.nodesRange.offset;
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(abNodes.size());
    outPoses.resize(nodeCount);
    for (std::uint32_t i = 0u; i < nodeCount; ++i) {
        const MotionNodeDef& nd = abNodes[i];
        MotionEvaluatedNodePose& p = outPoses[i];
        p.x = nd.x;
        p.y = nd.y;
        p.rotationRad = nd.rotationRad;
        p.scaleX = nd.scaleX;
        p.scaleY = nd.scaleY;
        p.opacity = nd.opacity;
        p.hidden = (nd.hidden != 0u);
        if (nd.kind == MotionNodeKind::Slot && !doc.slots.empty()) {
            const std::uint32_t globalNodeIdx = abNodeOff + i;
            for (const MotionSlotDef& sl : doc.slots) {
                if (sl.anchorNodeIdx == globalNodeIdx || sl.anchorNodeIdx == i) {
                    p.slotAttachmentIdx = sl.defaultAttachmentIdx;
                    break;
                }
            }
        }
    }

    auto applyClipAtSampleTime = [&](std::uint32_t globalClipIdx, float sampleT) {
        if (globalClipIdx >= doc.clips.size()) return;
        const MotionClipDef& clip = doc.clips[globalClipIdx];
        const auto tracks = doc.tracks.subspan(clip.tracksRange.offset, clip.tracksRange.count);
        for (const MotionTrackDef& trk : tracks) {
            const auto kfs = doc.keyFrames.subspan(trk.keyFramesRange.offset, trk.keyFramesRange.count);
            if (kfs.empty()) continue;
            const std::uint32_t localIdx = ResolveLocalNodeIdx(trk.targetNodeIdx, abNodeOff, nodeCount, doc.artboards.size() > 1u);
            if (localIdx >= nodeCount) continue;

            std::size_t idx0 = 0u, idx1 = 0u;
            if (sampleT <= kfs[0].timeSec) {
                idx0 = idx1 = 0u;
            } else if (sampleT >= kfs[kfs.size() - 1u].timeSec) {
                idx0 = idx1 = kfs.size() - 1u;
            } else {
                for (std::size_t ki = 0u; ki + 1u < kfs.size(); ++ki) {
                    if (sampleT >= kfs[ki].timeSec && sampleT <= kfs[ki + 1u].timeSec) {
                        idx0 = ki;
                        idx1 = ki + 1u;
                        break;
                    }
                }
            }
            const MotionKeyFrameDef& k0 = kfs[idx0];
            const MotionKeyFrameDef& k1 = kfs[idx1];
            float rawU = 0.0f;
            if (idx0 != idx1 && k1.timeSec > k0.timeSec + 1e-6f) {
                rawU = std::clamp((sampleT - k0.timeSec) / (k1.timeSec - k0.timeSec), 0.0f, 1.0f);
            }
            float easedU = rawU;
            if (idx0 == idx1 || k0.interpKind == MotionInterpKind::Hold) {
                easedU = 0.0f;
            } else if (k0.interpKind == MotionInterpKind::CubicBezier) {
                easedU = EvaluateCubicBezier01(rawU, k0.p0, k0.p1, k0.p2, k0.p3);
            } else if (k0.interpKind == MotionInterpKind::WpfEasing) {
                easedU = aero::EvaluateEasing(
                    static_cast<aero::EasingFunctionKind>(k0.wpfEaseKind),
                    static_cast<aero::EasingMode>(k0.wpfEaseMode),
                    rawU, k0.p0, k0.p1, k0.easeParamMask);
            }
            const float sval = (idx0 == idx1) ? k0.scalarValue : (k0.scalarValue + (k1.scalarValue - k0.scalarValue) * easedU);
            const std::uint32_t cval = (trk.valueKind == MotionTrackValueKind::ColorRgba)
                ? ((idx0 == idx1) ? k0.rgbaOrU32 : LerpColorRgba(k0.rgbaOrU32, k1.rgbaOrU32, easedU))
                : k0.rgbaOrU32;

            MotionEvaluatedNodePose& pose = outPoses[localIdx];
            if (IsVertexAnimationChannel(trk.propTarget, trk.flags)) {
                AddVertexDelta(pose, trk.propTarget, trk.flags, sval);
                continue;
            }
            switch (trk.propTarget) {
                case MotionPropTarget::X: pose.x = sval; break;
                case MotionPropTarget::Y: pose.y = sval; break;
                case MotionPropTarget::RotationRad: pose.rotationRad = sval; break;
                case MotionPropTarget::ScaleX: pose.scaleX = sval; break;
                case MotionPropTarget::ScaleY: pose.scaleY = sval; break;
                case MotionPropTarget::Opacity:
                case MotionPropTarget::PaintOpacity: pose.opacity = std::clamp(sval, 0.0f, 1.0f); break;
                case MotionPropTarget::Width: pose.width = sval; pose.hasWidthOverride = true; break;
                case MotionPropTarget::Height: pose.height = sval; pose.hasHeightOverride = true; break;
                case MotionPropTarget::StrokeWidth: pose.strokeWidthOverride = std::max(0.0f, sval); pose.hasStrokeWidthOverride = true; break;
                case MotionPropTarget::TrimStart: pose.trimStart = sval; pose.hasTrimStartOverride = true; break;
                case MotionPropTarget::TrimEnd: pose.trimEnd = sval; pose.hasTrimEndOverride = true; break;
                case MotionPropTarget::TrimOffset: pose.trimOffset = sval; pose.hasTrimOffsetOverride = true; break;
                case MotionPropTarget::CustomScalar0: pose.customScalar0 = sval; pose.hasCustomScalar0Override = true; break;
                case MotionPropTarget::CustomScalar1: pose.customScalar1 = sval; pose.hasCustomScalar1Override = true; break;
                case MotionPropTarget::Hidden: pose.hidden = (sval >= 0.5f); break;
                case MotionPropTarget::FillColor: pose.fillColorOverride = cval; pose.hasFillColorOverride = true; break;
                case MotionPropTarget::StrokeColor: pose.strokeColorOverride = cval; pose.hasStrokeColorOverride = true; break;
                case MotionPropTarget::SlotAttachment:
                    pose.slotAttachmentIdx = (trk.valueKind == MotionTrackValueKind::Uint32)
                        ? cval
                        : ((sval < 0.0f) ? kMotionInvalidIndex : static_cast<std::uint32_t>(std::lround(sval)));
                    pose.hasSlotAttachmentOverride = true;
                    break;
                default: break;
            }
        }
    };

    if (driverKind == 3u) {
        if (driverAnimId < ab.clipsRange.count) {
            const std::uint32_t gClip = ab.clipsRange.offset + driverAnimId;
            if (gClip < doc.clips.size()) {
                const MotionClipDef& clip = doc.clips[gClip];
                const float span = std::max(1e-4f, clip.workEndSec - clip.workStartSec);
                const float sampleT = clip.workStartSec + std::clamp(timeOrNormT, 0.0f, 1.0f) * span;
                applyClipAtSampleTime(gClip, sampleT);
            }
        }
    } else if (driverKind == 2u) {
        if (driverAnimId < ab.clipsRange.count) {
            const std::uint32_t gClip = ab.clipsRange.offset + driverAnimId;
            if (gClip < doc.clips.size()) {
                bool fin = false;
                const float effSpeed = (std::fabs(speed) > 1e-4f) ? std::fabs(speed) : 1.0f;
                const float sampleT = MapClipTime(doc.clips[gClip], playing ? (timeOrNormT * effSpeed) : 0.0f, fin);
                applyClipAtSampleTime(gClip, sampleT);
            }
        }
    } else if (driverKind == 1u) {
        if (driverAnimId < ab.stateMachinesRange.count) {
            const std::uint32_t gSm = ab.stateMachinesRange.offset + driverAnimId;
            if (gSm < doc.stateMachines.size()) {
                const MotionStateMachineDef& sm = doc.stateMachines[gSm];
                const auto layers = doc.smLayers.subspan(sm.layersRange.offset, sm.layersRange.count);
                for (const MotionSmLayerDef& ldef : layers) {
                    const auto states = doc.smStates.subspan(ldef.statesRange.offset, ldef.statesRange.count);
                    std::uint32_t curSt = ldef.entryStateIdx;
                    for (int hop = 0; hop < 4 && curSt < states.size(); ++hop) {
                        if (states[curSt].kind == MotionSmStateKind::Clip) break;
                        const auto trans = doc.smTransitions.subspan(
                            states[curSt].transitionsRange.offset, states[curSt].transitionsRange.count);
                        bool moved = false;
                        for (const MotionSmTransitionDef& tr : trans) {
                            if (tr.conditionsRange.count == 0u && tr.toStateIdx < states.size() && tr.toStateIdx != curSt) {
                                curSt = tr.toStateIdx;
                                moved = true;
                                break;
                            }
                        }
                        if (!moved) break;
                    }
                    if (curSt < states.size() && states[curSt].kind == MotionSmStateKind::Clip &&
                        states[curSt].clipIdx < doc.clips.size()) {
                        bool fin = false;
                        const float sampleT = MapClipTime(doc.clips[states[curSt].clipIdx], timeOrNormT, fin);
                        applyClipAtSampleTime(states[curSt].clipIdx, sampleT);
                    }
                }
            }
        }
    }

    SolveArtboardHierarchyAndConstraints(doc, artboardIdx, outPoses, outWorldMats);
}

void UnifiedMotionRuntime::ComputeArtboardNodeWorldMatrices(
    MotionInstanceHandle handle,
    std::vector<MotionMat2D>& outWorldMats) const {
    outWorldMats.clear();
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid()) {
        return;
    }
    if (!slot->evaluatedWorldMats.empty()) {
        outWorldMats = slot->evaluatedWorldMats;
        return;
    }
    const MotionDocumentView& doc = slot->doc->View();
    const ConstSpan<MotionEvaluatedNodePose> posesSpan = slot->evaluatedNodes.empty()
        ? ConstSpan<MotionEvaluatedNodePose>{}
        : ConstSpan<MotionEvaluatedNodePose>{slot->evaluatedNodes.data(), slot->evaluatedNodes.size()};
    ComputeArtboardNodeWorldMatrices(doc, slot->artboardIdx, posesSpan, outWorldMats);
}

void UnifiedMotionRuntime::ComputeArtboardNodeWorldMatrices(
    const MotionDocumentView& doc,
    std::uint32_t artboardIdx,
    ConstSpan<MotionEvaluatedNodePose> optionalPoses,
    std::vector<MotionMat2D>& outWorldMats) {
    outWorldMats.clear();
    if (!doc.Valid() || artboardIdx >= doc.artboards.size()) {
        return;
    }
    const MotionArtboardDef& ab = doc.artboards[artboardIdx];
    const auto abNodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    std::vector<MotionEvaluatedNodePose> tmpPoses;
    if (!optionalPoses.empty() && optionalPoses.size() == abNodes.size()) {
        tmpPoses.assign(optionalPoses.begin(), optionalPoses.end());
    }
    SolveArtboardHierarchyAndConstraints(doc, artboardIdx, tmpPoses, outWorldMats);
}

bool UnifiedMotionRuntime::HitTestArtboardPoint(
    MotionInstanceHandle handle,
    float artboardX,
    float artboardY) const {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid()) {
        return false;
    }
    const MotionDocumentView& doc = slot->doc->View();
    if (slot->artboardIdx >= doc.artboards.size()) {
        return false;
    }
    const MotionArtboardDef& ab = doc.artboards[slot->artboardIdx];
    if (artboardX < 0.0f || artboardY < 0.0f || artboardX > ab.width || artboardY > ab.height) {
        return false;
    }

    // Opaque artboard background fills hit anywhere inside artboard bounds
    const auto bgPaints = doc.paints.subspan(ab.bgPaintsRange.offset, ab.bgPaintsRange.count);
    for (const MotionPaintDef& bg : bgPaints) {
        if (bg.enabled != 0u && bg.isStroke == 0u && bg.opacity > 0.03f && ((bg.solidArgb >> 24u) & 0xFFu) > 8u) {
            return true;
        }
    }

    // Check bone-synced 2D colliders first
    std::vector<MotionWorldCollider> cols;
    CollectWorldColliders(handle, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, cols);
    for (const auto& c : cols) {
        if (TestPointInCollider(c, artboardX, artboardY)) {
            return true;
        }
    }

    // Check visible shape nodes in artboard space (inverse-transforming point into node local space)
    const auto abNodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    const std::size_t n = abNodes.size();
    const std::uint32_t abNodeOff = ab.nodesRange.offset;
    const std::uint32_t n32 = static_cast<std::uint32_t>(n);
    std::vector<MotionMat2D> worldMats;
    ComputeArtboardNodeWorldMatrices(handle, worldMats);

    auto isNodeEffectivelyVisible = [&](std::uint32_t idx) -> bool {
        float alpha = 1.0f;
        std::uint32_t cur = idx;
        for (int depth = 0; depth < 64 && cur < n; ++depth) {
            const bool hasPose = cur < slot->evaluatedNodes.size();
            const bool hidden = hasPose ? slot->evaluatedNodes[cur].hidden : (abNodes[cur].hidden != 0u);
            if (hidden) return false;
            alpha *= hasPose ? slot->evaluatedNodes[cur].opacity : abNodes[cur].opacity;
            if (alpha <= 0.03f) return false;
            const std::uint32_t parentLocal = ResolveLocalNodeIdx(abNodes[cur].parentNodeIdx, abNodeOff, n32);
            if (parentLocal >= n || parentLocal == cur) break;
            cur = parentLocal;
        }
        return true;
    };

    auto testPathsWithMatrix = [&](const ConstSpan<MotionPathDef>& paths, const MotionMat2D& m) -> bool {
        const float det = m.m00 * m.m11 - m.m01 * m.m10;
        if (std::fabs(det) <= 1e-6f) return false;
        const float dx = artboardX - m.tx;
        const float dy = artboardY - m.ty;
        const float invDet = 1.0f / det;
        const float lx = ( m.m11 * dx - m.m01 * dy) * invDet;
        const float ly = (-m.m10 * dx + m.m00 * dy) * invDet;
        for (const MotionPathDef& path : paths) {
            if (path.kind == MotionPathKind::Rectangle ||
                path.kind == MotionPathKind::Ellipse ||
                path.kind == MotionPathKind::Polygon ||
                path.kind == MotionPathKind::Star) {
                const float hw = path.width * 0.5f;
                const float hh = path.height * 0.5f;
                const float cx = (0.5f - path.originX) * path.width;
                const float cy = (0.5f - path.originY) * path.height;
                if (lx >= cx - hw && lx <= cx + hw && ly >= cy - hh && ly <= cy + hh) {
                    return true;
                }
            } else if (path.kind == MotionPathKind::Points && path.verticesRange.count >= 3u) {
                const auto verts = doc.pathVertices.subspan(path.verticesRange.offset, path.verticesRange.count);
                bool inside = false;
                for (std::size_t a = 0u, b = verts.size() - 1u; a < verts.size(); b = a++) {
                    const float xi = verts[a].x;
                    const float yi = verts[a].y;
                    const float xj = verts[b].x;
                    const float yj = verts[b].y;
                    const bool intersect = ((yi > ly) != (yj > ly)) &&
                        (lx < (xj - xi) * (ly - yi) / ((yj - yi) != 0.0f ? (yj - yi) : 1e-6f) + xi);
                    if (intersect) inside = !inside;
                }
                if (inside) return true;
            }
        }
        return false;
    };

    for (std::size_t i = 0u; i < n; ++i) {
        const MotionNodeDef& nd = abNodes[i];
        if (!isNodeEffectivelyVisible(static_cast<std::uint32_t>(i))) {
            continue;
        }
        if (nd.kind == MotionNodeKind::NestedArtboard && nd.targetArtboardIdx < doc.artboards.size()) {
            const MotionArtboardDef& subAb = doc.artboards[nd.targetArtboardIdx];
            const MotionMat2D& m = worldMats[i];
            const float det = m.m00 * m.m11 - m.m01 * m.m10;
            if (std::fabs(det) > 1e-6f) {
                const float dx = artboardX - m.tx;
                const float dy = artboardY - m.ty;
                const float invDet = 1.0f / det;
                const float lx = ( m.m11 * dx - m.m01 * dy) * invDet + subAb.originX * subAb.width;
                const float ly = (-m.m10 * dx + m.m00 * dy) * invDet + subAb.originY * subAb.height;
                if (lx >= 0.0f && ly >= 0.0f && lx <= subAb.width && ly <= subAb.height) {
                    const auto subBg = doc.paints.subspan(subAb.bgPaintsRange.offset, subAb.bgPaintsRange.count);
                    for (const MotionPaintDef& bg : subBg) {
                        if (bg.enabled != 0u && bg.isStroke == 0u && bg.opacity > 0.03f) {
                            return true;
                        }
                    }
                }
            }
            continue;
        }
        bool hasVisiblePaint = false;
        const auto paints = doc.paints.subspan(nd.paintsRange.offset, nd.paintsRange.count);
        for (const MotionPaintDef& pt : paints) {
            if (pt.enabled != 0u && pt.opacity > 0.03f) {
                hasVisiblePaint = true;
                break;
            }
        }
        if (!hasVisiblePaint) continue;

        if (nd.pathsRange.count > 0u) {
            const auto paths = doc.paths.subspan(nd.pathsRange.offset, nd.pathsRange.count);
            if (testPathsWithMatrix(paths, worldMats[i])) {
                return true;
            }
        }
        const auto childIndices = doc.u32Indices.subspan(nd.childrenRange.offset, nd.childrenRange.count);
        for (std::uint32_t rawChildIdx : childIndices) {
            const std::uint32_t childLocal = ResolveLocalNodeIdx(rawChildIdx, abNodeOff, n32);
            if (childLocal >= n || abNodes[childLocal].pathsRange.count == 0u) continue;
            if (!isNodeEffectivelyVisible(childLocal)) continue;
            const auto childPaths = doc.paths.subspan(abNodes[childLocal].pathsRange.offset, abNodes[childLocal].pathsRange.count);
            if (testPathsWithMatrix(childPaths, worldMats[childLocal])) {
                return true;
            }
        }
    }
    return false;
}

bool UnifiedMotionRuntime::EvaluateSkinnedMeshVertices(
    MotionInstanceHandle handle,
    std::uint32_t meshIdx,
    std::vector<float>& outXYPairs) const {
    outXYPairs.clear();
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid()) {
        return false;
    }
    const MotionDocumentView& doc = slot->doc->View();
    if (meshIdx >= doc.meshes.size() || slot->artboardIdx >= doc.artboards.size()) {
        return false;
    }
    const MotionArtboardDef& ab = doc.artboards[slot->artboardIdx];
    const std::uint32_t abNodeOff = ab.nodesRange.offset;
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(ab.nodesRange.count);
    const MotionMeshDef& mdef = doc.meshes[meshIdx];
    const auto mVerts = doc.meshVertices.subspan(mdef.verticesRange.offset, mdef.verticesRange.count);
    if (mVerts.empty()) {
        return false;
    }

    std::vector<MotionMat2D> nodeWorld;
    ComputeArtboardNodeWorldMatrices(handle, nodeWorld);
    if (nodeWorld.empty()) {
        return false;
    }

    const std::uint32_t ownerLocal = ResolveLocalNodeIdx(mdef.ownerNodeIdx, abNodeOff, nodeCount);
    const MotionMat2D ownerMat = (ownerLocal < nodeWorld.size()) ? nodeWorld[ownerLocal] : MotionMat2D{};

    const auto skinBones = doc.skinBones.subspan(mdef.skinBonesRange.offset, mdef.skinBonesRange.count);
    std::vector<MotionMat2D> skinPalette;
    skinPalette.reserve(skinBones.size());
    for (const MotionSkinBoneDef& sb : skinBones) {
        const std::uint32_t bLocal = ResolveLocalNodeIdx(sb.boneNodeIdx, abNodeOff, nodeCount);
        const MotionMat2D boneW = (bLocal < nodeWorld.size()) ? nodeWorld[bLocal] : MotionMat2D{};
        skinPalette.push_back(MultiplyMat2D(boneW, sb.invBindMulSkinBind));
    }

    outXYPairs.resize(mVerts.size() * 2u);
    for (std::size_t vi = 0u; vi < mVerts.size(); ++vi) {
        const MotionMeshVertexDef& mv = mVerts[vi];
        if (!skinPalette.empty()) {
            float sx = 0.0f;
            float sy = 0.0f;
            float wSum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const std::uint8_t w8 = mv.boneWeight[k];
                if (w8 == 0u) continue;
                const std::uint16_t bi = mv.boneIdx[k];
                if (bi >= skinPalette.size()) continue;
                const float w = static_cast<float>(w8) * (1.0f / 255.0f);
                const MotionMat2D& pm = skinPalette[bi];
                sx += w * (pm.m00 * mv.x + pm.m01 * mv.y + pm.tx);
                sy += w * (pm.m10 * mv.x + pm.m11 * mv.y + pm.ty);
                wSum += w;
            }
            if (wSum > 1e-5f) {
                const float invW = 1.0f / wSum;
                outXYPairs[vi * 2u + 0u] = sx * invW;
                outXYPairs[vi * 2u + 1u] = sy * invW;
                continue;
            }
        }
        outXYPairs[vi * 2u + 0u] = ownerMat.m00 * mv.x + ownerMat.m01 * mv.y + ownerMat.tx;
        outXYPairs[vi * 2u + 1u] = ownerMat.m10 * mv.x + ownerMat.m11 * mv.y + ownerMat.ty;
    }
    return true;
}

void UnifiedMotionRuntime::ApplyNodeOverridesAndSolveConstraints(InstanceSlot& slot) {
    if (!slot.doc || !slot.doc->Valid() || slot.evaluatedNodes.empty()) {
        slot.evaluatedWorldMats.clear();
        return;
    }
    const MotionDocumentView& doc = slot.doc->View();
    if (slot.artboardIdx >= doc.artboards.size()) {
        slot.evaluatedWorldMats.clear();
        return;
    }

    // 1. Apply procedural runtime node overrides (e.g. live mouse/target IK, dials, scales, opacity)
    const std::size_t ovCount = std::min(slot.nodePosOverrides.size(), slot.evaluatedNodes.size());
    for (std::size_t i = 0u; i < ovCount; ++i) {
        const auto& ov = slot.nodePosOverrides[i];
        if (ov.active) {
            slot.evaluatedNodes[i].x = ov.x;
            slot.evaluatedNodes[i].y = ov.y;
        }
        if (ov.hasRotation) {
            slot.evaluatedNodes[i].rotationRad = ov.rotationRad;
        }
        if (ov.hasScale) {
            slot.evaluatedNodes[i].scaleX = ov.scaleX;
            slot.evaluatedNodes[i].scaleY = ov.scaleY;
        }
        if (ov.hasOpacity) {
            slot.evaluatedNodes[i].opacity = ov.opacity;
        }
    }

    // 2. Solve artboard hierarchy & 2D constraints in topological order and cache exact world matrices
    SolveArtboardHierarchyAndConstraints(doc, slot.artboardIdx, slot.evaluatedNodes, slot.evaluatedWorldMats);
}

void UnifiedMotionRuntime::ResetEvaluatedNodesToRestPose(InstanceSlot& slot) {
    slot.animatedNodes.clear();
    slot.evaluatedNodes.clear();
    if (!slot.doc || !slot.doc->Valid()) {
        return;
    }
    const MotionDocumentView& doc = slot.doc->View();
    if (slot.artboardIdx >= doc.artboards.size()) {
        return;
    }
    const MotionArtboardDef& ab = doc.artboards[slot.artboardIdx];
    const auto nodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);
    slot.animatedNodes.resize(nodes.size());
    for (std::size_t i = 0u; i < nodes.size(); ++i) {
        const MotionNodeDef& nd = nodes[i];
        MotionEvaluatedNodePose& pose = slot.animatedNodes[i];
        pose.x = nd.x;
        pose.y = nd.y;
        pose.rotationRad = nd.rotationRad;
        pose.scaleX = nd.scaleX;
        pose.scaleY = nd.scaleY;
        pose.opacity = nd.opacity;
        pose.hidden = (nd.hidden != 0u);
        if (nd.kind == MotionNodeKind::Slot && !doc.slots.empty()) {
            const std::uint32_t globalNodeIdx = ab.nodesRange.offset + static_cast<std::uint32_t>(i);
            for (const MotionSlotDef& sl : doc.slots) {
                if (sl.anchorNodeIdx == globalNodeIdx || sl.anchorNodeIdx == static_cast<std::uint32_t>(i)) {
                    pose.slotAttachmentIdx = sl.defaultAttachmentIdx;
                    break;
                }
            }
        }
    }
    slot.evaluatedNodes = slot.animatedNodes;
    if (slot.nodePosOverrides.size() != nodes.size()) {
        slot.nodePosOverrides.resize(nodes.size());
    }
}

void UnifiedMotionRuntime::ApplySamplesToAnimatedNodes(
    InstanceSlot& slot,
    const std::vector<MotionPropertySample>& samples,
    bool resetToRestFirst) {
    if (resetToRestFirst || slot.animatedNodes.empty()) {
        ResetEvaluatedNodesToRestPose(slot);
    }
    if (slot.animatedNodes.empty() || !slot.doc || !slot.doc->Valid()) {
        return;
    }
    if (samples.empty()) {
        return;
    }
    const MotionDocumentView& doc = slot.doc->View();
    const MotionArtboardDef& ab = doc.artboards[slot.artboardIdx];
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(slot.animatedNodes.size());
    const std::uint32_t abNodeOff = ab.nodesRange.offset;

    constexpr std::size_t kScalarCh = 14u;
    slot.evalWeightAccum.assign(static_cast<std::size_t>(nodeCount) * kScalarCh, 0.0f);

    for (const MotionPropertySample& s : samples) {
        const std::uint32_t localIdx = ResolveLocalNodeIdx(
            s.targetNodeIdx, abNodeOff, nodeCount, doc.artboards.size() > 1u);
        if (localIdx >= nodeCount) {
            continue;
        }
        const float w = std::clamp(s.blendWeight, 0.0f, 1.0f);
        if (w <= 1e-5f) continue;

        MotionEvaluatedNodePose& pose = slot.animatedNodes[localIdx];
        if (IsVertexAnimationChannel(s.prop, s.rgbaValue)) {
            AddVertexDelta(pose, s.prop, s.rgbaValue, s.scalarValue * w);
            continue;
        }
        auto blendScalar = [&](std::size_t ch, float& field, float val) {
            const std::size_t wi = static_cast<std::size_t>(localIdx) * kScalarCh + ch;
            const float prevW = slot.evalWeightAccum[wi];
            if (prevW <= 1e-5f) {
                field = val;
                slot.evalWeightAccum[wi] = w;
            } else {
                const float totalW = prevW + w;
                field = (field * prevW + val * w) / totalW;
                slot.evalWeightAccum[wi] = totalW;
            }
        };

        switch (s.prop) {
            case MotionPropTarget::X:
                blendScalar(0u, pose.x, s.scalarValue);
                break;
            case MotionPropTarget::Y:
                blendScalar(1u, pose.y, s.scalarValue);
                break;
            case MotionPropTarget::RotationRad:
                blendScalar(2u, pose.rotationRad, s.scalarValue);
                break;
            case MotionPropTarget::ScaleX:
                blendScalar(3u, pose.scaleX, s.scalarValue);
                break;
            case MotionPropTarget::ScaleY:
                blendScalar(4u, pose.scaleY, s.scalarValue);
                break;
            case MotionPropTarget::Opacity:
            case MotionPropTarget::PaintOpacity:
                blendScalar(5u, pose.opacity, std::clamp(s.scalarValue, 0.0f, 1.0f));
                break;
            case MotionPropTarget::StrokeWidth:
                blendScalar(6u, pose.strokeWidthOverride, std::max(0.0f, s.scalarValue));
                pose.hasStrokeWidthOverride = true;
                break;
            case MotionPropTarget::Width:
                blendScalar(7u, pose.width, s.scalarValue);
                pose.hasWidthOverride = true;
                break;
            case MotionPropTarget::Height:
                blendScalar(8u, pose.height, s.scalarValue);
                pose.hasHeightOverride = true;
                break;
            case MotionPropTarget::TrimStart:
                blendScalar(9u, pose.trimStart, s.scalarValue);
                pose.hasTrimStartOverride = true;
                break;
            case MotionPropTarget::TrimEnd:
                blendScalar(10u, pose.trimEnd, s.scalarValue);
                pose.hasTrimEndOverride = true;
                break;
            case MotionPropTarget::TrimOffset:
                blendScalar(11u, pose.trimOffset, s.scalarValue);
                pose.hasTrimOffsetOverride = true;
                break;
            case MotionPropTarget::CustomScalar0:
                blendScalar(12u, pose.customScalar0, s.scalarValue);
                pose.hasCustomScalar0Override = true;
                break;
            case MotionPropTarget::CustomScalar1:
                blendScalar(13u, pose.customScalar1, s.scalarValue);
                pose.hasCustomScalar1Override = true;
                break;
            case MotionPropTarget::Hidden:
                pose.hidden = (s.scalarValue >= 0.5f);
                break;
            case MotionPropTarget::FillColor:
                pose.fillColorOverride = pose.hasFillColorOverride
                    ? LerpColorRgba(pose.fillColorOverride, s.rgbaValue, w)
                    : s.rgbaValue;
                pose.hasFillColorOverride = true;
                break;
            case MotionPropTarget::StrokeColor:
                pose.strokeColorOverride = pose.hasStrokeColorOverride
                    ? LerpColorRgba(pose.strokeColorOverride, s.rgbaValue, w)
                    : s.rgbaValue;
                pose.hasStrokeColorOverride = true;
                break;
            case MotionPropTarget::SlotAttachment:
                pose.slotAttachmentIdx = (s.kind == MotionTrackValueKind::Uint32)
                    ? s.rgbaValue
                    : ((s.scalarValue < 0.0f) ? kMotionInvalidIndex : static_cast<std::uint32_t>(std::lround(s.scalarValue)));
                pose.hasSlotAttachmentOverride = true;
                break;
            default:
                break;
        }
    }
}

void UnifiedMotionRuntime::ApplySamplesToEvaluatedNodes(
    InstanceSlot& slot,
    const std::vector<MotionPropertySample>& samples) {
    ApplySamplesToAnimatedNodes(slot, samples, true);
    slot.evaluatedNodes = slot.animatedNodes;
    ApplyNodeOverridesAndSolveConstraints(slot);
}

bool UnifiedMotionRuntime::SwapDocument(
    MotionInstanceHandle handle,
    std::shared_ptr<const MotionDocumentOwner> newDoc) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !newDoc || !newDoc->Valid()) {
        return false;
    }

    // Preserve named inputs and per-layer active state names across document hot-swap
    std::unordered_map<std::uint64_t, float> savedInputs;
    std::unordered_map<std::uint64_t, std::pair<std::uint64_t, float>> savedLayerStates;

    if (slot->doc && slot->doc->Valid()) {
        const MotionDocumentView& oldV = slot->doc->View();
        if (slot->stateMachineIdx < oldV.stateMachines.size()) {
            const MotionStateMachineDef& oldSm = oldV.stateMachines[slot->stateMachineIdx];
            const auto oldInps = oldV.smInputs.subspan(oldSm.inputsRange.offset, oldSm.inputsRange.count);
            for (std::size_t i = 0u; i < oldInps.size() && i < slot->inputValues.size(); ++i) {
                savedInputs[oldInps[i].name.nameHash64] = slot->inputValues[i];
            }
            const auto oldLayers = oldV.smLayers.subspan(oldSm.layersRange.offset, oldSm.layersRange.count);
            for (std::size_t li = 0u; li < oldLayers.size() && li < slot->layers.size(); ++li) {
                const auto oldStates = oldV.smStates.subspan(oldLayers[li].statesRange.offset, oldLayers[li].statesRange.count);
                const std::uint32_t curSt = slot->layers[li].currentStateIdx;
                if (curSt < oldStates.size()) {
                    savedLayerStates[oldLayers[li].name.nameHash64] = {
                        oldStates[curSt].name.nameHash64,
                        slot->layers[li].stateTimeSec
                    };
                }
            }
        }
    }

    slot->nestedArtboards.clear();
    slot->nestedPointerTargets.clear();
    slot->doc = std::move(newDoc);
    DiscoverNestedArtboards(*slot);
    InitStateMachineRuntime(*slot);
    ResetEvaluatedNodesToRestPose(*slot);
    ApplyNodeOverridesAndSolveConstraints(*slot);

    const MotionDocumentView& newV = slot->doc->View();
    if (slot->stateMachineIdx < newV.stateMachines.size()) {
        const MotionStateMachineDef& newSm = newV.stateMachines[slot->stateMachineIdx];
        const auto newInps = newV.smInputs.subspan(newSm.inputsRange.offset, newSm.inputsRange.count);
        for (std::size_t i = 0u; i < newInps.size() && i < slot->inputValues.size(); ++i) {
            const auto it = savedInputs.find(newInps[i].name.nameHash64);
            if (it != savedInputs.end()) {
                slot->inputValues[i] = it->second;
            }
        }
        const auto newLayers = newV.smLayers.subspan(newSm.layersRange.offset, newSm.layersRange.count);
        for (std::size_t li = 0u; li < newLayers.size() && li < slot->layers.size(); ++li) {
            const auto lit = savedLayerStates.find(newLayers[li].name.nameHash64);
            if (lit == savedLayerStates.end()) continue;
            const auto newStates = newV.smStates.subspan(newLayers[li].statesRange.offset, newLayers[li].statesRange.count);
            for (std::size_t si = 0u; si < newStates.size(); ++si) {
                if (newStates[si].name.nameHash64 == lit->second.first) {
                    slot->layers[li].currentStateIdx = static_cast<std::uint32_t>(si);
                    slot->layers[li].stateTimeSec = lit->second.second;
                    break;
                }
            }
        }
    }
    slot->idleState = MotionIdleState::Active;
    slot->inputsDirty = true;
    WakeHost();
    return true;
}

bool UnifiedMotionRuntime::SetInputFloat(MotionInstanceHandle handle, std::uint32_t inputIdx, float value) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || inputIdx >= slot->inputValues.size()) {
        return false;
    }
    if (std::fabs(slot->inputValues[inputIdx] - value) > 1e-6f) {
        slot->inputValues[inputIdx] = value;
        slot->inputsDirty = true;
        slot->idleState = MotionIdleState::Active;
        WakeHost();
    }
    return true;
}

bool UnifiedMotionRuntime::SetInputBool(MotionInstanceHandle handle, std::uint32_t inputIdx, bool value) {
    return SetInputFloat(handle, inputIdx, value ? 1.0f : 0.0f);
}

bool UnifiedMotionRuntime::FireTrigger(MotionInstanceHandle handle, std::uint32_t inputIdx) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || inputIdx >= slot->triggerPending.size()) {
        return false;
    }
    slot->triggerPending[inputIdx] = 1u;
    slot->inputsDirty = true;
    slot->idleState = MotionIdleState::Active;
    WakeHost();
    return true;
}

bool UnifiedMotionRuntime::SetInputByNameHash(MotionInstanceHandle handle, std::uint64_t nameHash64, float value) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc) {
        return false;
    }
    const std::int32_t idx = slot->doc->View().FindSmInputIndexByHash(slot->stateMachineIdx, nameHash64);
    if (idx < 0) {
        return false;
    }
    return SetInputFloat(handle, static_cast<std::uint32_t>(idx), value);
}

bool UnifiedMotionRuntime::FireTriggerByNameHash(MotionInstanceHandle handle, std::uint64_t nameHash64) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc) {
        return false;
    }
    const std::int32_t idx = slot->doc->View().FindSmInputIndexByHash(slot->stateMachineIdx, nameHash64);
    if (idx < 0) {
        return false;
    }
    return FireTrigger(handle, static_cast<std::uint32_t>(idx));
}

float UnifiedMotionRuntime::GetInputFloat(MotionInstanceHandle handle, std::uint32_t inputIdx, float fallback) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || inputIdx >= slot->inputValues.size()) {
        return fallback;
    }
    return slot->inputValues[inputIdx];
}

bool UnifiedMotionRuntime::PlayClip(MotionInstanceHandle handle, std::uint32_t clipIdx, float startTimeSec) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || clipIdx >= slot->doc->View().clips.size()) {
        return false;
    }
    slot->stateMachineIdx = kMotionInvalidIndex;
    slot->layers.clear();
    slot->activeClipIdx = clipIdx;
    slot->standaloneClipTimeSec = std::max(0.0f, startTimeSec);
    slot->standaloneClipFinished = false;
    slot->idleState = MotionIdleState::Active;
    WakeHost();
    return true;
}

bool UnifiedMotionRuntime::TriggerLayerTransition(
    MotionInstanceHandle handle,
    std::uint32_t layerIdx,
    std::uint32_t targetStateIdx,
    float overrideBlendSec) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || layerIdx >= slot->layers.size()) {
        return false;
    }
    const MotionDocumentView& v = slot->doc->View();
    if (slot->stateMachineIdx >= v.stateMachines.size()) {
        return false;
    }
    const MotionStateMachineDef& sm = v.stateMachines[slot->stateMachineIdx];
    const auto layers = v.smLayers.subspan(sm.layersRange.offset, sm.layersRange.count);
    if (layerIdx >= layers.size() || targetStateIdx >= layers[layerIdx].statesRange.count) {
        return false;
    }
    MotionLayerRuntimeState& ls = slot->layers[layerIdx];
    const float dur = (overrideBlendSec >= 0.0f) ? overrideBlendSec : 0.18f;
    if (dur > 1e-4f) {
        ls.previousStateIdx = ls.currentStateIdx;
        ls.previousStateTimeSec = ls.stateTimeSec;
        ls.transitionElapsedSec = 0.0f;
        ls.transitionDurationSec = dur;
        ls.blendAlpha = 0.0f;
    } else {
        ls.previousStateIdx = kMotionInvalidIndex;
        ls.transitionDurationSec = 0.0f;
        ls.blendAlpha = 1.0f;
    }
    ls.currentStateIdx = targetStateIdx;
    ls.stateTimeSec = 0.0f;
    ls.stateFinished = false;
    ls.activeTransitionIdx = kMotionInvalidIndex;
    slot->idleState = MotionIdleState::Active;
    WakeHost();
    return true;
}

bool UnifiedMotionRuntime::CheckTransitionConditions(
    const InstanceSlot& slot,
    const MotionDocumentView& doc,
    const MotionSmTransitionDef& tr,
    float stateTimeSec,
    float stateNormTime,
    bool stateFinished) const noexcept {
    const bool hasExitTime = (tr.flags & 1u) != 0u;
    if (hasExitTime) {
        const bool relative = (tr.flags & 2u) != 0u;
        const float curVal = relative ? stateNormTime : stateTimeSec;
        if (!stateFinished && curVal + 1e-5f < tr.exitTime) {
            return false;
        }
    }
    const auto conds = doc.smConditions.subspan(tr.conditionsRange.offset, tr.conditionsRange.count);
    for (std::size_t i = 0u; i < conds.size(); ++i) {
        const MotionSmConditionDef& c = conds[i];
        const float val = (c.inputIdx < slot.inputValues.size()) ? slot.inputValues[c.inputIdx] : 0.0f;
        const bool trig = (c.inputIdx < slot.triggerPending.size()) && (slot.triggerPending[c.inputIdx] != 0u);
        if (!EvalCond(c, val, trig)) {
            return false;
        }
    }
    return true;
}

void UnifiedMotionRuntime::EvaluateClipSamples(
    InstanceSlot& slot,
    const MotionDocumentView& doc,
    std::uint32_t clipIdx,
    float timeSec,
    float prevTimeSec,
    float weight,
    float dtSec,
    bool emitEvents,
    std::vector<MotionPropertySample>& outAccum) {
    if (clipIdx >= doc.clips.size() || weight <= 1e-5f) {
        return;
    }
    const MotionClipDef& clip = doc.clips[clipIdx];
    bool finished = false;
    const float sampleT = MapClipTime(clip, timeSec, finished);

    // Emit synchronous timeline events crossed in (prevTimeSec, timeSec]
    if (emitEvents && clip.eventsRange.count > 0u) {
        bool prevFin = false;
        const float prevMapped = (prevTimeSec < 0.0f) ? -1.0f : MapClipTime(clip, prevTimeSec, prevFin);
        const auto events = doc.eventKeys.subspan(clip.eventsRange.offset, clip.eventsRange.count);
        const std::uint32_t slotIdx = static_cast<std::uint32_t>(&slot - slots_.data());
        const MotionInstanceHandle h{slotIdx, slot.generation};
        for (std::size_t ei = 0u; ei < events.size(); ++ei) {
            const MotionEventKeyDef& ev = events[ei];
            const bool crossedNormal = (prevMapped < ev.timeSec && ev.timeSec <= sampleT);
            const bool crossedWrap = (sampleT < prevMapped) && (ev.timeSec > prevMapped || ev.timeSec <= sampleT);
            const bool firstFrameHit = (prevTimeSec < 0.0f && ev.timeSec <= sampleT + 1e-5f);
            if (crossedNormal || crossedWrap || firstFrameHit) {
                firedEvents_.push_back(MotionFiredEvent{
                    h, ev.eventId, ev.intArg, ev.floatArg, ev.name, ev.stringArg
                });
            }
        }
    }

    const auto tracks = doc.tracks.subspan(clip.tracksRange.offset, clip.tracksRange.count);
    for (std::size_t ti = 0u; ti < tracks.size(); ++ti) {
        const MotionTrackDef& trk = tracks[ti];
        const auto kfs = doc.keyFrames.subspan(trk.keyFramesRange.offset, trk.keyFramesRange.count);
        if (kfs.empty()) {
            continue;
        }

        MotionPropertySample sample{};
        sample.targetNodeIdx = trk.targetNodeIdx;
        sample.prop = trk.propTarget;
        sample.kind = trk.valueKind;
        sample.subIndex = trk.subIndex;
        sample.blendWeight = weight;
        sample.fillBehaviorStop = (trk.flags & 1u) != 0u;

        // Locate surrounding keyframes
        std::size_t idx0 = 0u;
        std::size_t idx1 = 0u;
        if (sampleT <= kfs[0].timeSec) {
            idx0 = idx1 = 0u;
        } else if (sampleT >= kfs[kfs.size() - 1u].timeSec) {
            idx0 = idx1 = kfs.size() - 1u;
        } else {
            for (std::size_t ki = 0u; ki + 1u < kfs.size(); ++ki) {
                if (sampleT >= kfs[ki].timeSec && sampleT <= kfs[ki + 1u].timeSec) {
                    idx0 = ki;
                    idx1 = ki + 1u;
                    break;
                }
            }
        }

        const MotionKeyFrameDef& k0 = kfs[idx0];
        const MotionKeyFrameDef& k1 = kfs[idx1];
        float rawU = 0.0f;
        if (idx0 != idx1 && k1.timeSec > k0.timeSec + 1e-6f) {
            rawU = std::clamp((sampleT - k0.timeSec) / (k1.timeSec - k0.timeSec), 0.0f, 1.0f);
        }

        if (trk.valueKind == MotionTrackValueKind::SpringFloat) {
            // Spring physics channel driven toward target scalar with energy-snap convergence guard
            const std::uint32_t globalTrkIdx = clip.tracksRange.offset + static_cast<std::uint32_t>(ti);
            SpringTrackState* st = nullptr;
            for (auto& existing : slot.springStates) {
                if (existing.trackGlobalIdx == globalTrkIdx) {
                    st = &existing;
                    break;
                }
            }
            if (!st) {
                slot.springStates.push_back(SpringTrackState{globalTrkIdx, k0.scalarValue, 0.0f, 0.0f, 0u, true, false});
                st = &slot.springStates.back();
            }
            const float target = k1.scalarValue;
            if (dtSec > 0.0f) {
                const float k = std::max(1.0f, trk.springStiffness);
                const float c = std::max(0.01f, trk.springDamping);
                const float m = std::max(0.01f, trk.springMass);
                const float subStep = std::min(dtSec, 1.0f / 60.0f);
                const float force = -k * (st->position - target) - c * st->velocity;
                st->velocity += (force / m) * subStep;
                st->position += st->velocity * subStep;
                st->settledElapsedSec += dtSec;

                if (std::fabs(st->position - target) <= kSpringPosEps &&
                    std::fabs(st->velocity) <= kSpringVelEps) {
                    ++st->lowEnergyFrames;
                } else {
                    st->lowEnergyFrames = 0u;
                }
                if (st->lowEnergyFrames >= kSpringSnapFrames || st->settledElapsedSec >= kSpringMaxSettleSec) {
                    st->position = target;
                    st->velocity = 0.0f;
                    st->settled = true;
                } else {
                    st->settled = false;
                }
            }
            sample.scalarValue = st->position;
        } else {
            float easedU = rawU;
            if (idx0 == idx1 || k0.interpKind == MotionInterpKind::Hold) {
                easedU = 0.0f;
            } else if (k0.interpKind == MotionInterpKind::CubicBezier) {
                easedU = EvaluateCubicBezier01(rawU, k0.p0, k0.p1, k0.p2, k0.p3);
            } else if (k0.interpKind == MotionInterpKind::WpfEasing) {
                easedU = aero::EvaluateEasing(
                    static_cast<aero::EasingFunctionKind>(k0.wpfEaseKind),
                    static_cast<aero::EasingMode>(k0.wpfEaseMode),
                    rawU,
                    k0.p0,
                    k0.p1,
                    k0.easeParamMask);
            }

            if (trk.valueKind == MotionTrackValueKind::ColorRgba) {
                sample.rgbaValue = (idx0 == idx1) ? k0.rgbaOrU32 : LerpColorRgba(k0.rgbaOrU32, k1.rgbaOrU32, easedU);
            } else {
                sample.scalarValue = (idx0 == idx1) ? k0.scalarValue : (k0.scalarValue + (k1.scalarValue - k0.scalarValue) * easedU);
                sample.rgbaValue = k0.rgbaOrU32;
            }
        }

        if (IsVertexAnimationChannel(trk.propTarget, trk.flags)) {
            sample.rgbaValue = trk.flags; // Numeric vertex tracks carry an address instead of a color.
        }
        BlendOrAppendSample(outAccum, sample);
    }
}

void UnifiedMotionRuntime::EvaluateStateSamples(
    InstanceSlot& slot,
    const MotionDocumentView& doc,
    const MotionSmStateDef& st,
    float timeSec,
    float prevTimeSec,
    float weight,
    float dtSec,
    bool emitEvents,
    std::vector<MotionPropertySample>& outAccum) {
    if (weight <= 1e-5f) {
        return;
    }
    if (st.kind == MotionSmStateKind::Clip) {
        EvaluateClipSamples(slot, doc, st.clipIdx, timeSec, prevTimeSec, weight, dtSec, emitEvents, outAccum);
        return;
    }
    if (st.kind == MotionSmStateKind::Blend1D) {
        const auto entries = doc.smBlendEntries.subspan(st.blendEntriesRange.offset, st.blendEntriesRange.count);
        if (entries.empty()) return;
        const float inp = (st.blendInputIdx < slot.inputValues.size()) ? slot.inputValues[st.blendInputIdx] : 0.0f;
        if (entries.size() == 1u || inp <= entries[0].thresholdX) {
            EvaluateClipSamples(slot, doc, entries[0].clipIdx, timeSec, prevTimeSec, weight, dtSec, emitEvents, outAccum);
            return;
        }
        if (inp >= entries[entries.size() - 1u].thresholdX) {
            EvaluateClipSamples(slot, doc, entries[entries.size() - 1u].clipIdx, timeSec, prevTimeSec, weight, dtSec, emitEvents, outAccum);
            return;
        }
        for (std::size_t i = 0u; i + 1u < entries.size(); ++i) {
            if (inp >= entries[i].thresholdX && inp <= entries[i + 1u].thresholdX) {
                const float span = std::max(1e-5f, entries[i + 1u].thresholdX - entries[i].thresholdX);
                const float alpha = std::clamp((inp - entries[i].thresholdX) / span, 0.0f, 1.0f);
                EvaluateClipSamples(slot, doc, entries[i].clipIdx, timeSec, prevTimeSec, weight * (1.0f - alpha), dtSec, emitEvents, outAccum);
                EvaluateClipSamples(slot, doc, entries[i + 1u].clipIdx, timeSec, prevTimeSec, weight * alpha, dtSec, emitEvents, outAccum);
                return;
            }
        }
        return;
    }
    if (st.kind == MotionSmStateKind::BlendDirect) {
        const auto entries = doc.smBlendEntries.subspan(st.blendEntriesRange.offset, st.blendEntriesRange.count);
        for (std::size_t i = 0u; i < entries.size(); ++i) {
            const float w = (entries[i].inputIdx < slot.inputValues.size())
                ? std::clamp(slot.inputValues[entries[i].inputIdx], 0.0f, 1.0f)
                : 0.0f;
            if (w > 1e-5f) {
                EvaluateClipSamples(slot, doc, entries[i].clipIdx, timeSec, prevTimeSec, weight * w, dtSec, emitEvents, outAccum);
            }
        }
    }
}

bool UnifiedMotionRuntime::EvaluateClipAt(
    MotionInstanceHandle handle,
    std::uint32_t clipIdx,
    float timeSec,
    IMotionPropertySink& sink,
    bool suppressEvents) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || clipIdx >= slot->doc->View().clips.size()) {
        return false;
    }
    scratchSamples_.clear();
    EvaluateClipSamples(*slot, slot->doc->View(), clipIdx, timeSec, -1.0f, 1.0f, 0.0f, !suppressEvents, scratchSamples_);
    for (const auto& s : scratchSamples_) {
        sink.ApplySample(handle, s);
    }
    return true;
}

#include "MotionNestedArtboards.inl"
bool UnifiedMotionRuntime::StepDeterministic(float fixedDtSec, IMotionPropertySink* sink) {
    if (fixedDtSec < 0.0f) {
        fixedDtSec = 0.0f;
    }
    bool anyAdvanced = false;

    for (std::size_t si = 0u; si < slots_.size(); ++si) {
        InstanceSlot& slot = slots_[si];
        if (!slot.alive || slot.pendingDestroy || !slot.doc || !slot.doc->Valid()) {
            continue;
        }
        if (slot.idleState != MotionIdleState::Active && !slot.inputsDirty) {
            if (!slot.paused) anyAdvanced=StepNestedArtboards(slot,fixedDtSec*slot.speed)||anyAdvanced;
            continue;
        }
        if (slot.paused && !slot.inputsDirty) {
            continue;
        }
        const float stepDt = slot.paused ? 0.0f : (fixedDtSec * slot.speed);
        slot.elapsedTimeSec += stepDt;

        const MotionDocumentView& doc = slot.doc->View();
        const MotionInstanceHandle h{static_cast<std::uint32_t>(si), slot.generation};
        scratchSamples_.clear();
        bool stillActive = false;

        if (slot.stateMachineIdx < doc.stateMachines.size()) {
            for (auto& animatedPose : slot.animatedNodes) {
                animatedPose.vertexDeltas.clear();
            }
            const MotionStateMachineDef& sm = doc.stateMachines[slot.stateMachineIdx];
            const auto layers = doc.smLayers.subspan(sm.layersRange.offset, sm.layersRange.count);

            for (std::size_t li = 0u; li < layers.size() && li < slot.layers.size(); ++li) {
                const MotionSmLayerDef& ldef = layers[li];
                MotionLayerRuntimeState& ls = slot.layers[li];
                const auto states = doc.smStates.subspan(ldef.statesRange.offset, ldef.statesRange.count);
                if (states.empty() || ls.currentStateIdx >= states.size()) {
                    continue;
                }

                const float prevT = ls.stateTimeSec;
                const float prevPrevT = ls.previousStateTimeSec;
                ls.stateTimeSec += stepDt;

                float stateNormT = 0.0f;
                float curClipDur = 0.0f;
                const MotionSmStateDef& curSt = states[ls.currentStateIdx];
                if (curSt.kind == MotionSmStateKind::Clip && curSt.clipIdx < doc.clips.size()) {
                    const MotionClipDef& cdef = doc.clips[curSt.clipIdx];
                    curClipDur = std::max(1e-4f, cdef.durationSec);
                    stateNormT = ls.stateTimeSec / curClipDur;
                    if (cdef.loopMode == MotionLoopMode::OneShot) {
                        ls.stateFinished = (ls.stateTimeSec >= curClipDur);
                        if (!ls.stateFinished) {
                            stillActive = true;
                        }
                    } else {
                        ls.stateFinished = false;
                        stillActive = true;
                    }
                } else if (curSt.kind == MotionSmStateKind::Blend1D || curSt.kind == MotionSmStateKind::BlendDirect) {
                    stillActive = true;
                }

                auto tryTransitions = [&](std::uint32_t srcStateIdx) -> bool {
                    if (srcStateIdx >= states.size()) return false;
                    const auto trans = doc.smTransitions.subspan(
                        states[srcStateIdx].transitionsRange.offset,
                        states[srcStateIdx].transitionsRange.count);
                    for (std::size_t ti = 0u; ti < trans.size(); ++ti) {
                        const MotionSmTransitionDef& tr = trans[ti];
                        if (tr.toStateIdx >= states.size() || tr.toStateIdx == ls.currentStateIdx) {
                            continue;
                        }
                        if (CheckTransitionConditions(slot, doc, tr, ls.stateTimeSec, stateNormT, ls.stateFinished)) {
                            const MotionSmStateDef& oldSt = states[ls.currentStateIdx];
                            if (tr.durationSec <= 1e-4f && oldSt.kind == MotionSmStateKind::Clip &&
                                oldSt.clipIdx < doc.clips.size() &&
                                ((tr.flags & 1u) != 0u || tr.conditionsRange.count == 0u)) {
                                const bool rel = (tr.flags & 2u) != 0u;
                                const float exitT = ((tr.flags & 1u) != 0u)
                                    ? (rel ? (tr.exitTime * curClipDur) : tr.exitTime)
                                    : curClipDur;
                                layerScratchSamples_.clear();
                                EvaluateStateSamples(
                                    slot, doc, oldSt,
                                    exitT, prevT,
                                    ls.layerWeight, 0.0f, false, layerScratchSamples_);
                                layerScratchSamples_.erase(
                                    std::remove_if(layerScratchSamples_.begin(), layerScratchSamples_.end(),
                                        [](const MotionPropertySample& sample) {
                                            return IsVertexAnimationChannel(sample.prop, sample.rgbaValue);
                                        }),
                                    layerScratchSamples_.end());
                                ApplySamplesToAnimatedNodes(slot, layerScratchSamples_, false);
                            }

                            if (tr.durationSec > 1e-4f) {
                                ls.previousStateIdx = ls.currentStateIdx;
                                ls.previousStateTimeSec = ls.stateTimeSec;
                                ls.transitionElapsedSec = 0.0f;
                                ls.transitionDurationSec = tr.durationSec;
                                ls.blendAlpha = 0.0f;
                                ls.activeTransitionIdx = static_cast<std::uint32_t>(ti);
                            } else {
                                ls.previousStateIdx = kMotionInvalidIndex;
                                ls.transitionDurationSec = 0.0f;
                                ls.blendAlpha = 1.0f;
                                ls.activeTransitionIdx = kMotionInvalidIndex;
                            }
                            ls.currentStateIdx = tr.toStateIdx;
                            ls.stateTimeSec = stepDt;
                            ls.stateFinished = false;
                            stillActive = true;
                            return true;
                        }
                    }
                    return false;
                };

                bool transitioned = false;
                if (ldef.anyStateIdx < states.size()) {
                    transitioned = tryTransitions(ldef.anyStateIdx);
                }
                if (!transitioned) {
                    transitioned = tryTransitions(ls.currentStateIdx);
                }

                if (ls.previousStateIdx < states.size() && ls.transitionDurationSec > 1e-4f) {
                    ls.previousStateTimeSec += stepDt;
                    ls.transitionElapsedSec += stepDt;
                    ls.blendAlpha = std::clamp(ls.transitionElapsedSec / ls.transitionDurationSec, 0.0f, 1.0f);
                    if (ls.blendAlpha >= 1.0f) {
                        ls.previousStateIdx = kMotionInvalidIndex;
                        ls.activeTransitionIdx = kMotionInvalidIndex;
                        ls.transitionDurationSec = 0.0f;
                    } else {
                        stillActive = true;
                    }
                } else {
                    ls.blendAlpha = 1.0f;
                }

                layerScratchSamples_.clear();
                if (ls.previousStateIdx < states.size() && ls.blendAlpha < 1.0f) {
                    EvaluateStateSamples(
                        slot, doc, states[ls.previousStateIdx],
                        ls.previousStateTimeSec, prevPrevT,
                        ls.layerWeight * (1.0f - ls.blendAlpha), stepDt, false, layerScratchSamples_);
                }
                EvaluateStateSamples(
                    slot, doc, states[ls.currentStateIdx],
                    ls.stateTimeSec, transitioned ? -1.0f : prevT,
                    ls.layerWeight * ls.blendAlpha, stepDt, true, layerScratchSamples_);

                ApplySamplesToAnimatedNodes(slot, layerScratchSamples_, false);
                if (sink) {
                    for (const auto& s : layerScratchSamples_) {
                        BlendOrAppendSample(scratchSamples_, s);
                    }
                }
            }

            std::fill(slot.triggerPending.begin(), slot.triggerPending.end(), 0u);

            for (const auto& sp : slot.springStates) {
                if (!sp.settled) {
                    stillActive = true;
                    break;
                }
            }

            slot.evaluatedNodes = slot.animatedNodes;
            ApplyNodeOverridesAndSolveConstraints(slot);
        } else if (slot.activeClipIdx < doc.clips.size()) {
            const float prevT = slot.standaloneClipTimeSec;
            slot.standaloneClipTimeSec += stepDt;
            const MotionClipDef& cdef = doc.clips[slot.activeClipIdx];
            EvaluateClipSamples(slot, doc, slot.activeClipIdx, slot.standaloneClipTimeSec, prevT, 1.0f, stepDt, true, scratchSamples_);
            if (cdef.loopMode == MotionLoopMode::OneShot) {
                slot.standaloneClipFinished = (slot.standaloneClipTimeSec >= cdef.durationSec);
                if (!slot.standaloneClipFinished) {
                    stillActive = true;
                }
            } else {
                stillActive = true;
            }
            for (const auto& sp : slot.springStates) {
                if (!sp.settled) {
                    stillActive = true;
                    break;
                }
            }
            ApplySamplesToEvaluatedNodes(slot, scratchSamples_);
        } else {
            slot.evaluatedNodes = slot.animatedNodes;
            ApplyNodeOverridesAndSolveConstraints(slot);
        }

        if (sink) {
            for (const auto& s : scratchSamples_) {
                sink->ApplySample(h, s);
            }
        }

        if (!slot.paused) (void)StepNestedArtboards(slot,stepDt);
        slot.inputsDirty = false;
        slot.idleState = (stillActive && !slot.paused)
            ? MotionIdleState::Active
            : (slot.hasListeners ? MotionIdleState::EventIdle : MotionIdleState::Sleeping);
        anyAdvanced = true;
    }

    return anyAdvanced;
}

std::size_t UnifiedMotionRuntime::QueryLayerStates(
    MotionInstanceHandle handle,
    MotionLayerRuntimeState* outBuf,
    std::size_t maxCount) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !outBuf || maxCount == 0u) {
        return 0u;
    }
    const std::size_t n = std::min(maxCount, slot->layers.size());
    for (std::size_t i = 0u; i < n; ++i) {
        outBuf[i] = slot->layers[i];
    }
    return n;
}

bool UnifiedMotionRuntime::HasActiveMotion() const noexcept {
    for (const auto& s : slots_) {
        if (s.alive && !s.pendingDestroy && !s.paused && HasActiveNestedArtboards(s)) {
            return true;
        }
        if (s.alive && !s.pendingDestroy && (s.idleState == MotionIdleState::Active || s.inputsDirty)) {
            return true;
        }
    }
    return false;
}

MotionIdleState UnifiedMotionRuntime::GetInstanceIdleState(MotionInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveSlot(handle);
    return slot ? slot->idleState : MotionIdleState::Sleeping;
}

std::uint32_t UnifiedMotionRuntime::DispatchPointerListeners(
    MotionInstanceHandle handle, std::uint32_t localNodeIdx, std::uint8_t eventType) {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid() || eventType > 5u || slot->paused) return 0u;
    const auto& doc = slot->doc->View();
    if (slot->artboardIdx >= doc.artboards.size() || slot->stateMachineIdx >= doc.stateMachines.size()) return 0u;
    const auto nodes = doc.artboards[slot->artboardIdx].nodesRange;
    if (localNodeIdx >= nodes.count) return 0u;
    const auto inputs = doc.stateMachines[slot->stateMachineIdx].inputsRange;
    std::uint32_t count = 0u;
    for (const auto& listener : doc.listeners) {
        if (listener.targetNodeIdx != nodes.offset + localNodeIdx ||
            listener.stateMachineIdx != slot->stateMachineIdx || listener.eventType != eventType ||
            listener.inputIdx >= inputs.count || inputs.offset + listener.inputIdx >= doc.smInputs.size()) continue;
        const auto kind = static_cast<std::uint8_t>(doc.smInputs[inputs.offset + listener.inputIdx].kind);
        bool applied = false;
        if (listener.actionType == 0u && kind == static_cast<std::uint8_t>(MotionSmInputKind::Number) && std::isfinite(listener.value))
            applied = SetInputFloat(handle, listener.inputIdx, listener.value);
        else if (listener.actionType == 1u && kind == static_cast<std::uint8_t>(MotionSmInputKind::Bool) && std::isfinite(listener.value))
            applied = SetInputBool(handle, listener.inputIdx, listener.value != 0.0f);
        else if (listener.actionType == 2u && kind == 2u)
            applied = FireTrigger(handle, listener.inputIdx);
        if (applied) ++count;
    }
    return count;
}
void UnifiedMotionRuntime::NotifyPointerEventWake(MotionInstanceHandle handle) noexcept {
    InstanceSlot* slot = ResolveSlot(handle);
    if (!slot) {
        return;
    }
    if (slot->idleState == MotionIdleState::EventIdle) {
        slot->idleState = MotionIdleState::Active;
        slot->inputsDirty = true;
        WakeHost();
    }
}

std::string_view UnifiedMotionRuntime::ResolveEventString(
    MotionInstanceHandle source,
    const StrRef32& ref) const noexcept {
    const MotionDocumentView* doc = GetDocumentView(source);
    return doc ? doc->ResolveString(ref) : std::string_view{};
}

void UnifiedMotionRuntime::CollectWorldColliders(
    MotionInstanceHandle handle,
    float m00, float m01, float m10, float m11, float tx, float ty,
    std::vector<MotionWorldCollider>& outColliders) const {
    const InstanceSlot* slot = ResolveSlot(handle);
    if (!slot || !slot->doc || !slot->doc->Valid()) {
        return;
    }
    const MotionDocumentView& doc = slot->doc->View();
    if (doc.colliders.empty() || slot->artboardIdx >= doc.artboards.size()) {
        return;
    }
    const MotionArtboardDef& ab = doc.artboards[slot->artboardIdx];
    const auto abNodes = doc.nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);

    for (std::uint32_t ci = 0u; ci < doc.colliders.size(); ++ci) {
        const MotionColliderDef& cd = doc.colliders[ci];

        // Resolve local node index (supports both artboard-local and global node index)
        std::uint32_t localIdx = kMotionInvalidIndex;
        if (cd.boneNodeIdx < abNodes.size()) {
            localIdx = cd.boneNodeIdx;
        } else if (cd.boneNodeIdx >= ab.nodesRange.offset &&
                   (cd.boneNodeIdx - ab.nodesRange.offset) < abNodes.size()) {
            localIdx = cd.boneNodeIdx - ab.nodesRange.offset;
        }

        // Compose bone world matrix inside artboard (skip if hidden)
        float b00 = 1.0f, b01 = 0.0f, b10 = 0.0f, b11 = 1.0f, btx = 0.0f, bty = 0.0f;
        if (localIdx < abNodes.size()) {
            std::uint32_t chain[64]{};
            std::uint32_t depth = 0u;
            std::uint32_t cur = localIdx;
            bool hidden = false;
            while (cur < abNodes.size() && depth < 64u) {
                const bool nodeHidden = (cur < slot->evaluatedNodes.size())
                    ? slot->evaluatedNodes[cur].hidden
                    : (abNodes[cur].hidden != 0u);
                if (nodeHidden) {
                    hidden = true;
                    break;
                }
                chain[depth++] = cur;
                const std::uint32_t parent = abNodes[cur].parentNodeIdx;
                if (parent == kMotionInvalidIndex || parent == cur || parent >= abNodes.size()) {
                    break;
                }
                cur = parent;
            }
            if (hidden) {
                continue;
            }
            for (std::uint32_t k = depth; k > 0u; --k) {
                const std::uint32_t ni = chain[k - 1u];
                const MotionNodeDef& nd = abNodes[ni];
                const float px = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].x : nd.x;
                const float py = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].y : nd.y;
                const float rot = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].rotationRad : nd.rotationRad;
                const float sx = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].scaleX : nd.scaleX;
                const float sy = (ni < slot->evaluatedNodes.size()) ? slot->evaluatedNodes[ni].scaleY : nd.scaleY;
                const float c = std::cos(rot);
                const float s = std::sin(rot);
                const float l00 = c * sx, l01 = -s * sy, l10 = s * sx, l11 = c * sy;
                const float n00 = b00 * l00 + b01 * l10;
                const float n01 = b00 * l01 + b01 * l11;
                const float n10 = b10 * l00 + b11 * l10;
                const float n11 = b10 * l01 + b11 * l11;
                const float ntx = b00 * px + b01 * py + btx;
                const float nty = b10 * px + b11 * py + bty;
                b00 = n00; b01 = n01; b10 = n10; b11 = n11; btx = ntx; bty = nty;
            }
        }

        // Apply collider local offset & rotation in bone space
        const float lc = std::cos(cd.rotationRad);
        const float ls = std::sin(cd.rotationRad);
        const float cb00 = b00 * lc + b01 * ls;
        const float cb01 = -b00 * ls + b01 * lc;
        const float cb10 = b10 * lc + b11 * ls;
        const float cb11 = -b10 * ls + b11 * lc;
        const float cbtx = b00 * cd.offsetX + b01 * cd.offsetY + btx;
        const float cbty = b10 * cd.offsetX + b11 * cd.offsetY + bty;

        // Compose sceneToWorld * colliderBoneMatrix
        const float w00 = m00 * cb00 + m01 * cb10;
        const float w01 = m00 * cb01 + m01 * cb11;
        const float w10 = m10 * cb00 + m11 * cb10;
        const float w11 = m10 * cb01 + m11 * cb11;
        const float wtx = m00 * cbtx + m01 * cbty + tx;
        const float wty = m10 * cbtx + m11 * cbty + ty;

        const float sx = std::hypot(w00, w10);
        const float sy = std::hypot(w01, w11);
        if (sx <= 1e-5f || sy <= 1e-5f) {
            continue;
        }

        MotionWorldCollider wc{};
        wc.colliderIdx = ci;
        wc.boneNodeIdx = localIdx;
        wc.shape = cd.shape;
        wc.role = cd.role;
        wc.layerMask = cd.layerMask;
        wc.name = doc.ResolveString(cd.name);
        wc.centerX = wtx;
        wc.centerY = wty;
        wc.halfW = std::max(0.0f, cd.halfW * sx);
        wc.halfH = std::max(0.0f, cd.halfH * sy);

        if (cd.shape == MotionColliderShape::Aabb) {
            const float ex = std::fabs(w00 * cd.halfW) + std::fabs(w01 * cd.halfH);
            const float ey = std::fabs(w10 * cd.halfW) + std::fabs(w11 * cd.halfH);
            wc.axisXX = 1.0f; wc.axisXY = 0.0f;
            wc.axisYX = 0.0f; wc.axisYY = 1.0f;
            wc.halfW = ex;
            wc.halfH = ey;
            wc.aabbMinX = wtx - ex; wc.aabbMaxX = wtx + ex;
            wc.aabbMinY = wty - ey; wc.aabbMaxY = wty + ey;
        } else if (cd.shape == MotionColliderShape::Circle) {
            const float r = std::max(wc.halfW, wc.halfH);
            wc.axisXX = 1.0f; wc.axisXY = 0.0f;
            wc.axisYX = 0.0f; wc.axisYY = 1.0f;
            wc.halfW = r;
            wc.halfH = r;
            wc.aabbMinX = wtx - r; wc.aabbMaxX = wtx + r;
            wc.aabbMinY = wty - r; wc.aabbMaxY = wty + r;
        } else {
            wc.axisXX = w00 / sx; wc.axisXY = w10 / sx;
            wc.axisYX = w01 / sy; wc.axisYY = w11 / sy;
            const float ex = std::fabs(wc.axisXX) * wc.halfW + std::fabs(wc.axisYX) * wc.halfH;
            const float ey = std::fabs(wc.axisXY) * wc.halfW + std::fabs(wc.axisYY) * wc.halfH;
            wc.aabbMinX = wtx - ex; wc.aabbMaxX = wtx + ex;
            wc.aabbMinY = wty - ey; wc.aabbMaxY = wty + ey;
        }
        outColliders.push_back(wc);
    }
}

namespace {

inline void GetCapsuleSegment(
    const MotionWorldCollider& c,
    float& ax, float& ay,
    float& bx, float& by,
    float& outRadius) noexcept {
    if (c.halfW >= c.halfH) {
        outRadius = c.halfH;
        const float segHalf = std::max(0.0f, c.halfW - outRadius);
        ax = c.centerX - c.axisXX * segHalf;
        ay = c.centerY - c.axisXY * segHalf;
        bx = c.centerX + c.axisXX * segHalf;
        by = c.centerY + c.axisXY * segHalf;
    } else {
        outRadius = c.halfW;
        const float segHalf = std::max(0.0f, c.halfH - outRadius);
        ax = c.centerX - c.axisYX * segHalf;
        ay = c.centerY - c.axisYY * segHalf;
        bx = c.centerX + c.axisYX * segHalf;
        by = c.centerY + c.axisYY * segHalf;
    }
}

inline void ClosestPointOnSegment(
    float ax, float ay, float bx, float by,
    float px, float py,
    float& outX, float& outY) noexcept {
    const float abx = bx - ax;
    const float aby = by - ay;
    const float lenSq = abx * abx + aby * aby;
    float t = 0.0f;
    if (lenSq > 1e-8f) {
        t = std::clamp(((px - ax) * abx + (py - ay) * aby) / lenSq, 0.0f, 1.0f);
    }
    outX = ax + abx * t;
    outY = ay + aby * t;
}

inline bool TestCircleVsObb(
    float cx, float cy, float r,
    const MotionWorldCollider& box,
    float& outContactX, float& outContactY, float& outPen) noexcept {
    const float dx = cx - box.centerX;
    const float dy = cy - box.centerY;
    const float lx = dx * box.axisXX + dy * box.axisXY;
    const float ly = dx * box.axisYX + dy * box.axisYY;
    const float clx = std::clamp(lx, -box.halfW, box.halfW);
    const float cly = std::clamp(ly, -box.halfH, box.halfH);
    const float qx = box.centerX + box.axisXX * clx + box.axisYX * cly;
    const float qy = box.centerY + box.axisXY * clx + box.axisYY * cly;
    const float vx = cx - qx;
    const float vy = cy - qy;
    const float distSq = vx * vx + vy * vy;
    if (distSq > r * r) {
        return false;
    }
    const float dist = std::sqrt(distSq);
    outContactX = qx;
    outContactY = qy;
    outPen = r - dist;
    return true;
}

inline bool TestObbVsObb(
    const MotionWorldCollider& a,
    const MotionWorldCollider& b,
    float& outContactX, float& outContactY, float& outPen) noexcept {
    const float dx = b.centerX - a.centerX;
    const float dy = b.centerY - a.centerY;
    const float axes[4][2] = {
        {a.axisXX, a.axisXY},
        {a.axisYX, a.axisYY},
        {b.axisXX, b.axisXY},
        {b.axisYX, b.axisYY},
    };
    float minOverlap = 1e30f;
    for (int i = 0; i < 4; ++i) {
        const float ux = axes[i][0];
        const float uy = axes[i][1];
        const float ra = a.halfW * std::fabs(ux * a.axisXX + uy * a.axisXY) +
                         a.halfH * std::fabs(ux * a.axisYX + uy * a.axisYY);
        const float rb = b.halfW * std::fabs(ux * b.axisXX + uy * b.axisXY) +
                         b.halfH * std::fabs(ux * b.axisYX + uy * b.axisYY);
        const float dist = std::fabs(dx * ux + dy * uy);
        const float overlap = (ra + rb) - dist;
        if (overlap < 0.0f) {
            return false;
        }
        if (overlap < minOverlap) {
            minOverlap = overlap;
        }
    }
    outContactX = 0.5f * (a.centerX + b.centerX);
    outContactY = 0.5f * (a.centerY + b.centerY);
    outPen = minOverlap;
    return true;
}

} // namespace

bool UnifiedMotionRuntime::TestColliderOverlap(
    const MotionWorldCollider& a,
    const MotionWorldCollider& b,
    float& outContactX,
    float& outContactY,
    float& outPenetration) noexcept {
    // Broad-phase AABB early out
    if (a.aabbMaxX < b.aabbMinX || b.aabbMaxX < a.aabbMinX ||
        a.aabbMaxY < b.aabbMinY || b.aabbMaxY < a.aabbMinY) {
        return false;
    }

    const bool aCircle = (a.shape == MotionColliderShape::Circle);
    const bool bCircle = (b.shape == MotionColliderShape::Circle);
    const bool aCapsule = (a.shape == MotionColliderShape::Capsule);
    const bool bCapsule = (b.shape == MotionColliderShape::Capsule);

    if (aCircle && bCircle) {
        const float dx = b.centerX - a.centerX;
        const float dy = b.centerY - a.centerY;
        const float sumR = a.halfW + b.halfW;
        const float dSq = dx * dx + dy * dy;
        if (dSq > sumR * sumR) return false;
        const float d = std::sqrt(dSq);
        outContactX = 0.5f * (a.centerX + b.centerX);
        outContactY = 0.5f * (a.centerY + b.centerY);
        outPenetration = sumR - d;
        return true;
    }

    if (aCircle && !bCapsule) {
        return TestCircleVsObb(a.centerX, a.centerY, a.halfW, b, outContactX, outContactY, outPenetration);
    }
    if (bCircle && !aCapsule) {
        return TestCircleVsObb(b.centerX, b.centerY, b.halfW, a, outContactX, outContactY, outPenetration);
    }

    if (aCapsule && bCircle) {
        float ax, ay, bx, by, ra;
        GetCapsuleSegment(a, ax, ay, bx, by, ra);
        float px, py;
        ClosestPointOnSegment(ax, ay, bx, by, b.centerX, b.centerY, px, py);
        const float dx = b.centerX - px;
        const float dy = b.centerY - py;
        const float sumR = ra + b.halfW;
        const float dSq = dx * dx + dy * dy;
        if (dSq > sumR * sumR) return false;
        outContactX = 0.5f * (px + b.centerX);
        outContactY = 0.5f * (py + b.centerY);
        outPenetration = sumR - std::sqrt(dSq);
        return true;
    }
    if (bCapsule && aCircle) {
        return TestColliderOverlap(b, a, outContactX, outContactY, outPenetration);
    }

    if (aCapsule && bCapsule) {
        float a0x, a0y, a1x, a1y, ra;
        float b0x, b0y, b1x, b1y, rb;
        GetCapsuleSegment(a, a0x, a0y, a1x, a1y, ra);
        GetCapsuleSegment(b, b0x, b0y, b1x, b1y, rb);
        // Closest pair across 4 endpoint-to-segment candidates (exact for non-crossing 2D segments; crossing checked via SAT)
        float bestDistSq = 1e30f;
        float bestCx = 0.5f * (a.centerX + b.centerX);
        float bestCy = 0.5f * (a.centerY + b.centerY);
        auto evalCand = [&](float px, float py, float s0x, float s0y, float s1x, float s1y) {
            float qx, qy;
            ClosestPointOnSegment(s0x, s0y, s1x, s1y, px, py, qx, qy);
            const float dSq = (px - qx) * (px - qx) + (py - qy) * (py - qy);
            if (dSq < bestDistSq) {
                bestDistSq = dSq;
                bestCx = 0.5f * (px + qx);
                bestCy = 0.5f * (py + qy);
            }
        };
        evalCand(a0x, a0y, b0x, b0y, b1x, b1y);
        evalCand(a1x, a1y, b0x, b0y, b1x, b1y);
        evalCand(b0x, b0y, a0x, a0y, a1x, a1y);
        evalCand(b1x, b1y, a0x, a0y, a1x, a1y);
        const float sumR = ra + rb;
        if (bestDistSq <= sumR * sumR) {
            outContactX = bestCx;
            outContactY = bestCy;
            outPenetration = sumR - std::sqrt(bestDistSq);
            return true;
        }
        // Check segment intersection (distance = 0)
        const auto cross2 = [](float ux, float uy, float vx, float vy) { return ux * vy - uy * vx; };
        const float dax = a1x - a0x, day = a1y - a0y;
        const float dbx = b1x - b0x, dby = b1y - b0y;
        const float denom = cross2(dax, day, dbx, dby);
        if (std::fabs(denom) > 1e-6f) {
            const float t = cross2(b0x - a0x, b0y - a0y, dbx, dby) / denom;
            const float u = cross2(b0x - a0x, b0y - a0y, dax, day) / denom;
            if (t >= 0.0f && t <= 1.0f && u >= 0.0f && u <= 1.0f) {
                outContactX = a0x + dax * t;
                outContactY = a0y + day * t;
                outPenetration = sumR;
                return true;
            }
        }
        return false;
    }

    if (aCapsule || bCapsule) {
        const MotionWorldCollider& cap = aCapsule ? a : b;
        const MotionWorldCollider& box = aCapsule ? b : a;
        float s0x, s0y, s1x, s1y, r;
        GetCapsuleSegment(cap, s0x, s0y, s1x, s1y, r);
        float px, py;
        ClosestPointOnSegment(s0x, s0y, s1x, s1y, box.centerX, box.centerY, px, py);
        if (TestCircleVsObb(px, py, r, box, outContactX, outContactY, outPenetration)) return true;
        if (TestCircleVsObb(s0x, s0y, r, box, outContactX, outContactY, outPenetration)) return true;
        if (TestCircleVsObb(s1x, s1y, r, box, outContactX, outContactY, outPenetration)) return true;
        return TestObbVsObb(a, b, outContactX, outContactY, outPenetration);
    }

    return TestObbVsObb(a, b, outContactX, outContactY, outPenetration);
}

bool UnifiedMotionRuntime::TestPointInCollider(
    const MotionWorldCollider& c,
    float px,
    float py) noexcept {
    if (px < c.aabbMinX || px > c.aabbMaxX || py < c.aabbMinY || py > c.aabbMaxY) {
        return false;
    }
    if (c.shape == MotionColliderShape::Circle) {
        const float dx = px - c.centerX;
        const float dy = py - c.centerY;
        return (dx * dx + dy * dy) <= (c.halfW * c.halfW);
    }
    if (c.shape == MotionColliderShape::Capsule) {
        float ax, ay, bx, by, r;
        GetCapsuleSegment(c, ax, ay, bx, by, r);
        float qx, qy;
        ClosestPointOnSegment(ax, ay, bx, by, px, py, qx, qy);
        const float dx = px - qx;
        const float dy = py - qy;
        return (dx * dx + dy * dy) <= (r * r);
    }
    const float dx = px - c.centerX;
    const float dy = py - c.centerY;
    const float lx = dx * c.axisXX + dy * c.axisXY;
    const float ly = dx * c.axisYX + dy * c.axisYY;
    return std::fabs(lx) <= c.halfW && std::fabs(ly) <= c.halfH;
}

} // namespace aero::motion
