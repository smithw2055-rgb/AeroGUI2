#include "aero/visual/UnifiedMotionRuntime.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"

#include <algorithm>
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

void BlendOrAppendSample(std::vector<MotionPropertySample>& accum, const MotionPropertySample& s) {
    for (auto& existing : accum) {
        if (existing.targetNodeIdx == s.targetNodeIdx &&
            existing.prop == s.prop &&
            existing.subIndex == s.subIndex &&
            existing.kind == s.kind) {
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
    slot.standaloneClipFinished = false;
    slot.paused = false;
    slot.speed = 1.0f;

    InitStateMachineRuntime(slot);
    ResetEvaluatedNodesToRestPose(slot);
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
        slot.doc.reset();
        slot.inputValues.clear();
        slot.triggerPending.clear();
        slot.layers.clear();
        slot.springStates.clear();
        slot.evaluatedNodes.clear();
        slot.evalWeightAccum.clear();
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

    // Collect ancestor chain up to 64 deep (zero heap alloc)
    std::uint32_t chain[64]{};
    std::uint32_t depth = 0u;
    std::uint32_t cur = localNodeIdx;
    while (cur < nodes.size() && depth < 64u) {
        chain[depth++] = cur;
        const std::uint32_t parent = nodes[cur].parentNodeIdx;
        if (parent == kMotionInvalidIndex || parent == cur || parent >= nodes.size()) {
            break;
        }
        cur = parent;
    }

    // Compose affine 2D matrices from root down to target
    float m00 = 1.0f, m01 = 0.0f, m10 = 0.0f, m11 = 1.0f, tx = 0.0f, ty = 0.0f;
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
    return SetInputByNameHash(handle, HashMotionName64(name), value);
}

bool UnifiedMotionRuntime::SetInputBoolByName(MotionInstanceHandle handle, std::string_view name, bool value) {
    return SetInputByNameHash(handle, HashMotionName64(name), value ? 1.0f : 0.0f);
}

bool UnifiedMotionRuntime::FireTriggerByName(MotionInstanceHandle handle, std::string_view name) {
    return FireTriggerByNameHash(handle, HashMotionName64(name));
}

void UnifiedMotionRuntime::ResetEvaluatedNodesToRestPose(InstanceSlot& slot) {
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
    slot.evaluatedNodes.resize(nodes.size());
    for (std::size_t i = 0u; i < nodes.size(); ++i) {
        const MotionNodeDef& nd = nodes[i];
        MotionEvaluatedNodePose& pose = slot.evaluatedNodes[i];
        pose.x = nd.x;
        pose.y = nd.y;
        pose.rotationRad = nd.rotationRad;
        pose.scaleX = nd.scaleX;
        pose.scaleY = nd.scaleY;
        pose.opacity = nd.opacity;
        pose.hidden = (nd.hidden != 0u);
    }
}

void UnifiedMotionRuntime::ApplySamplesToEvaluatedNodes(
    InstanceSlot& slot,
    const std::vector<MotionPropertySample>& samples) {
    ResetEvaluatedNodesToRestPose(slot);
    if (samples.empty() || slot.evaluatedNodes.empty() || !slot.doc || !slot.doc->Valid()) {
        return;
    }
    const MotionDocumentView& doc = slot.doc->View();
    const MotionArtboardDef& ab = doc.artboards[slot.artboardIdx];
    const std::uint32_t nodeCount = static_cast<std::uint32_t>(slot.evaluatedNodes.size());
    const std::uint32_t abNodeOff = ab.nodesRange.offset;

    // 7 scalar channels per node: X(0), Y(1), Rot(2), Sx(3), Sy(4), Opacity(5), StrokeW(6)
    constexpr std::size_t kScalarCh = 7u;
    slot.evalWeightAccum.assign(static_cast<std::size_t>(nodeCount) * kScalarCh, 0.0f);

    for (const MotionPropertySample& s : samples) {
        std::uint32_t localIdx = s.targetNodeIdx;
        if (localIdx >= nodeCount) {
            if (s.targetNodeIdx >= abNodeOff && (s.targetNodeIdx - abNodeOff) < nodeCount) {
                localIdx = s.targetNodeIdx - abNodeOff;
            } else {
                continue;
            }
        }
        const float w = std::clamp(s.blendWeight, 0.0f, 1.0f);
        if (w <= 1e-5f) continue;

        MotionEvaluatedNodePose& pose = slot.evaluatedNodes[localIdx];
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
            default:
                break;
        }
    }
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

    slot->doc = std::move(newDoc);
    InitStateMachineRuntime(*slot);
    ResetEvaluatedNodesToRestPose(*slot);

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
    float stateNormTime,
    bool stateFinished) const noexcept {
    const bool hasExitTime = (tr.flags & 1u) != 0u;
    if (hasExitTime) {
        const bool relative = (tr.flags & 2u) != 0u;
        const float req = relative ? tr.exitTime : tr.exitTime;
        if (!stateFinished && stateNormTime + 1e-5f < req) {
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
            continue;
        }
        if (slot.paused && !slot.inputsDirty) {
            continue;
        }
        const float stepDt = slot.paused ? 0.0f : (fixedDtSec * slot.speed);

        const MotionDocumentView& doc = slot.doc->View();
        const MotionInstanceHandle h{static_cast<std::uint32_t>(si), slot.generation};
        scratchSamples_.clear();
        bool stillActive = false;

        if (slot.stateMachineIdx < doc.stateMachines.size()) {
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

                // Determine current clip duration / finish state
                float stateNormT = 0.0f;
                const MotionSmStateDef& curSt = states[ls.currentStateIdx];
                if (curSt.kind == MotionSmStateKind::Clip && curSt.clipIdx < doc.clips.size()) {
                    const MotionClipDef& cdef = doc.clips[curSt.clipIdx];
                    const float dur = std::max(1e-4f, cdef.durationSec);
                    stateNormT = ls.stateTimeSec / dur;
                    if (cdef.loopMode == MotionLoopMode::OneShot) {
                        ls.stateFinished = (ls.stateTimeSec >= dur);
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

                // Evaluate AnyState transitions first, then current state outgoing transitions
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
                        if (CheckTransitionConditions(slot, doc, tr, stateNormT, ls.stateFinished)) {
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

                // Advance active cross-fade transition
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

                // Sample previous & current states with cross-fade weight
                if (ls.previousStateIdx < states.size() && ls.blendAlpha < 1.0f) {
                    EvaluateStateSamples(
                        slot, doc, states[ls.previousStateIdx],
                        ls.previousStateTimeSec, prevPrevT,
                        ls.layerWeight * (1.0f - ls.blendAlpha), stepDt, false, scratchSamples_);
                }
                EvaluateStateSamples(
                    slot, doc, states[ls.currentStateIdx],
                    ls.stateTimeSec, transitioned ? -1.0f : prevT,
                    ls.layerWeight * ls.blendAlpha, stepDt, true, scratchSamples_);
            }

            // Clear one-shot triggers after all layers evaluated
            std::fill(slot.triggerPending.begin(), slot.triggerPending.end(), 0u);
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
        }

        // Check if any spring track has not yet settled
        for (const auto& sp : slot.springStates) {
            if (!sp.settled) {
                stillActive = true;
                break;
            }
        }

        ApplySamplesToEvaluatedNodes(slot, scratchSamples_);

        if (sink) {
            for (const auto& s : scratchSamples_) {
                sink->ApplySample(h, s);
            }
        }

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
