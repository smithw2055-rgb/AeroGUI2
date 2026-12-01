#include "aero/motion/MotionLiveEditSession.hpp"

#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/RiveToMotionCompiler.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace aero::motion;

thread_local std::string gLastMotionEditorError;

motion_editor_result_t SetErr(motion_editor_result_t code, std::string_view msg) {
    gLastMotionEditorError.assign(msg.data(), msg.size());
    return code;
}

void ClearErr() {
    gLastMotionEditorError.clear();
}

template <std::size_t N>
void CopyStrFixed(char (&dst)[N], std::string_view src) noexcept {
    static_assert(N > 0u);
    const std::size_t n = std::min(src.size(), N - 1u);
    if (n > 0u) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

bool ReadFileToBytes(const char* filePath, std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (!filePath || filePath[0] == '\0') {
        return false;
    }
    std::ifstream ifs(std::filesystem::path(filePath), std::ios::binary | std::ios::ate);
    if (!ifs) {
        return false;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0 || sz > 64 * 1024 * 1024) {
        return false;
    }
    outBytes.resize(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(outBytes.data()), sz));
}

void UnpackDocumentViewToBuilder(const MotionDocumentView& v, MotionDocumentBuilder& out) {
    out = MotionDocumentBuilder{};
    auto reIntern = [&](const StrRef32& r) -> StrRef32 {
        return out.InternString(v.ResolveString(r));
    };

    out.u32Indices.assign(v.u32Indices.begin(), v.u32Indices.end());

    out.artboards.assign(v.artboards.begin(), v.artboards.end());
    for (auto& a : out.artboards) a.name = reIntern(a.name);

    out.nodes.assign(v.nodes.begin(), v.nodes.end());
    for (auto& n : out.nodes) n.name = reIntern(n.name);

    out.paths.assign(v.paths.begin(), v.paths.end());
    out.pathVertices.assign(v.pathVertices.begin(), v.pathVertices.end());
    out.skinBones.assign(v.skinBones.begin(), v.skinBones.end());
    out.clipRefs.assign(v.clipRefs.begin(), v.clipRefs.end());
    out.paints.assign(v.paints.begin(), v.paints.end());
    out.paintStops.assign(v.paintStops.begin(), v.paintStops.end());
    out.paintTrims.assign(v.paintTrims.begin(), v.paintTrims.end());

    out.clips.assign(v.clips.begin(), v.clips.end());
    for (auto& c : out.clips) c.name = reIntern(c.name);

    out.tracks.assign(v.tracks.begin(), v.tracks.end());
    for (auto& t : out.tracks) t.targetPathOverride = reIntern(t.targetPathOverride);

    out.keyFrames.assign(v.keyFrames.begin(), v.keyFrames.end());

    out.eventKeys.assign(v.eventKeys.begin(), v.eventKeys.end());
    for (auto& e : out.eventKeys) {
        e.name = reIntern(e.name);
        e.stringArg = reIntern(e.stringArg);
    }

    out.stateMachines.assign(v.stateMachines.begin(), v.stateMachines.end());
    for (auto& sm : out.stateMachines) sm.name = reIntern(sm.name);

    out.smInputs.assign(v.smInputs.begin(), v.smInputs.end());
    for (auto& in : out.smInputs) in.name = reIntern(in.name);

    out.smLayers.assign(v.smLayers.begin(), v.smLayers.end());
    for (auto& ly : out.smLayers) ly.name = reIntern(ly.name);

    out.smStates.assign(v.smStates.begin(), v.smStates.end());
    for (auto& st : out.smStates) st.name = reIntern(st.name);

    out.smTransitions.assign(v.smTransitions.begin(), v.smTransitions.end());
    out.smConditions.assign(v.smConditions.begin(), v.smConditions.end());
    out.smBlendEntries.assign(v.smBlendEntries.begin(), v.smBlendEntries.end());

    // Extension tables
    out.meshes.assign(v.meshes.begin(), v.meshes.end());
    for (auto& m : out.meshes) m.imageAssetUri = reIntern(m.imageAssetUri);
    out.meshVertices.assign(v.meshVertices.begin(), v.meshVertices.end());
    out.meshIndices.assign(v.meshIndices.begin(), v.meshIndices.end());

    out.slots.assign(v.slots.begin(), v.slots.end());
    for (auto& s : out.slots) s.name = reIntern(s.name);

    out.colliders.assign(v.colliders.begin(), v.colliders.end());
    for (auto& c : out.colliders) c.name = reIntern(c.name);

    out.constraints.assign(v.constraints.begin(), v.constraints.end());
    out.physics.assign(v.physics.begin(), v.physics.end());
    out.listeners.assign(v.listeners.begin(), v.listeners.end());
    for (auto& l : out.listeners) l.name = reIntern(l.name);

    out.viewModels.assign(v.viewModels.begin(), v.viewModels.end());
    for (auto& vm : out.viewModels) vm.name = reIntern(vm.name);

    out.vmFields.assign(v.vmFields.begin(), v.vmFields.end());
    for (auto& f : out.vmFields) f.name = reIntern(f.name);

    out.bindings.assign(v.bindings.begin(), v.bindings.end());
}

template <typename T>
bool PatchSectionElementInPlace(
    std::vector<std::uint8_t>& amobBytes,
    std::uint32_t sectionTag,
    std::uint32_t elemIndex,
    const T& value) noexcept {
    if (amobBytes.size() < sizeof(AmobHeader)) {
        return false;
    }
    AmobHeader hdr{};
    std::memcpy(&hdr, amobBytes.data(), sizeof(AmobHeader));
    if (hdr.magic != kAmobMagic || hdr.version != kAmobVersion) {
        return false;
    }
    const std::uint64_t totalSecs = static_cast<std::uint64_t>(hdr.coreSectionCount) + hdr.extSectionCount;
    const std::uint64_t dirEnd = hdr.sectionDirOffset + totalSecs * sizeof(AmobSectionEntry);
    if (dirEnd > amobBytes.size()) {
        return false;
    }
    for (std::uint64_t i = 0u; i < totalSecs; ++i) {
        AmobSectionEntry sec{};
        std::memcpy(&sec, amobBytes.data() + hdr.sectionDirOffset + i * sizeof(AmobSectionEntry), sizeof(sec));
        if (sec.tag != sectionTag) {
            continue;
        }
        if (elemIndex >= sec.elementCount) {
            return false;
        }
        const std::uint64_t off = sec.payloadOffset + static_cast<std::uint64_t>(elemIndex) * sizeof(T);
        if (off + sizeof(T) > amobBytes.size() ||
            static_cast<std::uint64_t>(elemIndex + 1u) * sizeof(T) > sec.byteSize) {
            return false;
        }
        std::memcpy(amobBytes.data() + off, &value, sizeof(T));
        return true;
    }
    return false;
}

class ScrubPoseSink final : public IMotionPropertySink {
public:
    explicit ScrubPoseSink(std::vector<motion_editor_node_pose_t>& poses)
        : poses_(poses) {}

    void ApplySample(MotionInstanceHandle, const MotionPropertySample& s) override {
        if (s.targetNodeIdx >= poses_.size()) {
            return;
        }
        motion_editor_node_pose_t& p = poses_[s.targetNodeIdx];
        const float w = std::clamp(s.blendWeight, 0.0f, 1.0f);
        auto blendScalar = [w](float cur, float next) {
            return (w >= 0.999f) ? next : (cur + (next - cur) * w);
        };
        switch (s.prop) {
            case MotionPropTarget::X: p.x = blendScalar(p.x, s.scalarValue); break;
            case MotionPropTarget::Y: p.y = blendScalar(p.y, s.scalarValue); break;
            case MotionPropTarget::RotationRad: p.rotation_rad = blendScalar(p.rotation_rad, s.scalarValue); break;
            case MotionPropTarget::ScaleX: p.scale_x = blendScalar(p.scale_x, s.scalarValue); break;
            case MotionPropTarget::ScaleY: p.scale_y = blendScalar(p.scale_y, s.scalarValue); break;
            case MotionPropTarget::Opacity: p.opacity = std::clamp(blendScalar(p.opacity, s.scalarValue), 0.0f, 1.0f); break;
            case MotionPropTarget::Hidden: p.hidden = (s.scalarValue >= 0.5f) ? 1u : 0u; break;
            case MotionPropTarget::FillColor:
                p.fill_color_rgba = p.has_fill_override
                    ? UnifiedMotionRuntime::LerpColorRgba(p.fill_color_rgba, s.rgbaValue, w)
                    : s.rgbaValue;
                p.has_fill_override = 1u;
                break;
            case MotionPropTarget::StrokeColor:
                p.stroke_color_rgba = p.has_stroke_override
                    ? UnifiedMotionRuntime::LerpColorRgba(p.stroke_color_rgba, s.rgbaValue, w)
                    : s.rgbaValue;
                p.has_stroke_override = 1u;
                break;
            case MotionPropTarget::StrokeWidth:
                p.stroke_width = p.has_stroke_width_override
                    ? blendScalar(p.stroke_width, s.scalarValue)
                    : s.scalarValue;
                p.has_stroke_width_override = 1u;
                break;
            default:
                break;
        }
    }

private:
    std::vector<motion_editor_node_pose_t>& poses_;
};

} // namespace

struct motion_editor_session_s {
    std::mutex mutex;

    // Standalone owned runtime OR attached external runtime (zero core invasion)
    UnifiedMotionRuntime ownedRuntime;
    MotionInstanceHandle ownedHandle{};

    UnifiedMotionRuntime* externalRuntime = nullptr;
    MotionInstanceHandle externalHandle{};
    aero::VisualWorld* externalWorld = nullptr;
    aero::VisualNodeId externalNodeId{};

    // Editable document mirror + CoW 64B-aligned live AMOB buffer
    MotionDocumentBuilder builder;
    std::vector<std::uint8_t> liveAmobBytes;
    bool loaded = false;
    std::uint32_t artboardIdx = 0u;
    std::uint32_t stateMachineIdx = kMotionInvalidIndex;
    std::uint64_t patchRevision = 0u;
    bool inLiveDrag = false;
    bool dragMutated = false;

    UnifiedMotionRuntime* ActiveRuntime() noexcept {
        return externalRuntime ? externalRuntime : &ownedRuntime;
    }
    const UnifiedMotionRuntime* ActiveRuntime() const noexcept {
        return externalRuntime ? externalRuntime : &ownedRuntime;
    }
    MotionInstanceHandle ActiveHandle() const noexcept {
        return externalRuntime ? externalHandle : ownedHandle;
    }
    bool IsAttachedLive() const noexcept {
        return externalRuntime != nullptr && externalHandle.IsValid();
    }

    bool CommitBytesToRuntime(const std::vector<std::uint8_t>& bytes, bool preserveLiveState, std::string* outErr = nullptr) {
        auto owner = std::make_shared<MotionDocumentOwner>();
        if (!DecodeAmobOwned(bytes.data(), bytes.size(), *owner, outErr) || !owner->Valid()) {
            return false;
        }
        UnifiedMotionRuntime* rt = ActiveRuntime();
        MotionInstanceHandle h = ActiveHandle();
        if (preserveLiveState && rt && h.IsValid() && rt->IsAlive(h)) {
            if (!rt->SwapDocument(h, owner)) {
                if (outErr) *outErr = "UnifiedMotionRuntime::SwapDocument failed";
                return false;
            }
        } else {
            if (externalRuntime) {
                if (!externalRuntime->SwapDocument(externalHandle, owner)) {
                    if (outErr) *outErr = "Failed to swap document on attached external runtime";
                    return false;
                }
            } else {
                if (ownedHandle.IsValid()) {
                    ownedRuntime.DestroyInstanceDeferred(ownedHandle);
                    ownedRuntime.FlushDeferredDestroys();
                }
                const MotionDocumentView& v = owner->View();
                const std::uint32_t effAb = (artboardIdx < v.artboards.size()) ? artboardIdx : 0u;
                std::uint32_t effSm = stateMachineIdx;
                if (effSm == kMotionInvalidIndex && effAb < v.artboards.size()) {
                    effSm = v.artboards[effAb].defaultStateMachineIdx;
                }
                ownedHandle = ownedRuntime.CreateInstance(owner, effAb, effSm);
                if (!ownedHandle.IsValid()) {
                    if (outErr) *outErr = "UnifiedMotionRuntime::CreateInstance failed";
                    return false;
                }
            }
        }

        if (externalWorld && externalNodeId.IsValid()) {
            externalWorld->MarkDirty(externalNodeId, aero::VisualDirty_Visual);
        }
        if (inLiveDrag) {
            dragMutated = true;
        } else {
            ++patchRevision;
        }
        return true;
    }

    bool RebuildAndSwapFromBuilder(std::string* outErr = nullptr) {
        std::vector<std::uint8_t> newBytes;
        if (!builder.BuildAmobBytes(newBytes, outErr)) {
            return false;
        }
        if (!CommitBytesToRuntime(newBytes, true, outErr)) {
            return false;
        }
        liveAmobBytes = std::move(newBytes);
        return true;
    }
};

namespace aero::motion {

bool AttachMotionEditorToRuntime(
    motion_editor_session_t session,
    UnifiedMotionRuntime* runtime,
    MotionInstanceHandle handle) noexcept {
    if (!session || !runtime || !runtime->IsAlive(handle)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(session->mutex);
    session->externalRuntime = runtime;
    session->externalHandle = handle;
    session->externalWorld = nullptr;
    session->externalNodeId = {};
    session->artboardIdx = runtime->GetArtboardIndex(handle);

    if (const MotionDocumentView* v = runtime->GetDocumentView(handle)) {
        UnpackDocumentViewToBuilder(*v, session->builder);
        std::vector<std::uint8_t> bytes;
        if (session->builder.BuildAmobBytes(bytes, nullptr)) {
            session->liveAmobBytes = std::move(bytes);
            session->loaded = true;
        }
    }
    return session->loaded;
}

bool AttachMotionEditorToVisualNode(
    motion_editor_session_t session,
    VisualWorld* world,
    VisualNodeId motionNodeId) noexcept {
    if (!session || !world) {
        return false;
    }
    const VisualNode* vn = world->GetNode(motionNodeId);
    if (!vn || vn->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    UnifiedMotionRuntime* rt = world->MotionRuntimeIfCreated();
    if (!rt) {
        return false;
    }
    const MotionInstanceHandle h{vn->motionInstanceIndex, vn->motionInstanceGen};
    if (!AttachMotionEditorToRuntime(session, rt, h)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(session->mutex);
    session->externalWorld = world;
    session->externalNodeId = motionNodeId;
    return true;
}

void DetachMotionEditor(motion_editor_session_t session) noexcept {
    if (!session) return;
    std::lock_guard<std::mutex> lock(session->mutex);
    session->externalRuntime = nullptr;
    session->externalHandle = {};
    session->externalWorld = nullptr;
    session->externalNodeId = {};
}

} // namespace aero::motion

extern "C" {

uint32_t MotionEditor_ApiVersion(void) {
    return MOTION_EDITOR_C_API_VERSION;
}

const char* MotionEditor_GetLastError(void) {
    return gLastMotionEditorError.c_str();
}

motion_editor_session_t MotionEditor_CreateSession(void) {
    ClearErr();
    return new motion_editor_session_s();
}

void MotionEditor_DestroySession(motion_editor_session_t session) {
    delete session;
}

motion_editor_result_t MotionEditor_LoadAmobBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size,
    uint32_t artboard_idx,
    uint32_t state_machine_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!data || byte_size < sizeof(AmobHeader)) {
        return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "invalid AMOB byte buffer");
    }
    std::lock_guard<std::mutex> lock(session->mutex);

    MotionDocumentOwner tmpOwner;
    std::string err;
    if (!DecodeAmobOwned(data, byte_size, tmpOwner, &err) || !tmpOwner.Valid()) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err.empty() ? "AMOB decode failed" : err);
    }

    session->artboardIdx = artboard_idx;
    session->stateMachineIdx = state_machine_idx;
    UnpackDocumentViewToBuilder(tmpOwner.View(), session->builder);

    std::vector<std::uint8_t> canonical;
    if (!session->builder.BuildAmobBytes(canonical, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    if (!session->CommitBytesToRuntime(canonical, false, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    session->liveAmobBytes = std::move(canonical);
    session->loaded = true;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_LoadAmobFile(
    motion_editor_session_t session,
    const char* file_path,
    uint32_t artboard_idx,
    uint32_t state_machine_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::vector<std::uint8_t> bytes;
    if (!ReadFileToBytes(file_path, bytes)) {
        return SetErr(MOTION_EDITOR_ERR_IO, "failed to read .amob file");
    }
    return MotionEditor_LoadAmobBytes(session, bytes.data(), bytes.size(), artboard_idx, state_machine_idx);
}

motion_editor_result_t MotionEditor_ImportRiveBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size,
    uint32_t artboard_idx,
    uint32_t state_machine_idx,
    motion_editor_diag_t* out_diags,
    uint32_t max_diags,
    uint32_t* out_diag_count) {
    if (out_diag_count) *out_diag_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!data || byte_size < 4u) {
        return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "invalid .riv byte buffer");
    }

    MotionDocumentOwner owner;
    const RiveCompileResult res = CompileRiveBytesToMotion(
        static_cast<const std::uint8_t*>(data), byte_size, owner);

    const std::uint32_t totalDiags = static_cast<std::uint32_t>(res.diagnostics.size());
    if (out_diag_count) *out_diag_count = totalDiags;
    if (out_diags && max_diags > 0u) {
        const std::uint32_t copyN = std::min(totalDiags, max_diags);
        for (std::uint32_t i = 0u; i < copyN; ++i) {
            const auto& d = res.diagnostics[i];
            std::memset(&out_diags[i], 0, sizeof(motion_editor_diag_t));
            out_diags[i].severity = static_cast<uint8_t>(d.severity);
            out_diags[i].object_id = d.objectIndex;
            out_diags[i].type_key = d.typeKey;
            CopyStrFixed(out_diags[i].message, d.message);
        }
    }

    if (!res.ok || !owner.Valid()) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, "Rive compile failed");
    }

    std::lock_guard<std::mutex> lock(session->mutex);
    session->artboardIdx = artboard_idx;
    session->stateMachineIdx = state_machine_idx;
    UnpackDocumentViewToBuilder(owner.View(), session->builder);

    std::string err;
    std::vector<std::uint8_t> amobBytes;
    if (!session->builder.BuildAmobBytes(amobBytes, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    if (!session->CommitBytesToRuntime(amobBytes, false, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    session->liveAmobBytes = std::move(amobBytes);
    session->loaded = true;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_ImportRiveFile(
    motion_editor_session_t session,
    const char* file_path,
    uint32_t artboard_idx,
    uint32_t state_machine_idx,
    motion_editor_diag_t* out_diags,
    uint32_t max_diags,
    uint32_t* out_diag_count) {
    if (out_diag_count) *out_diag_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::vector<std::uint8_t> bytes;
    if (!ReadFileToBytes(file_path, bytes)) {
        return SetErr(MOTION_EDITOR_ERR_IO, "failed to read .riv file");
    }
    return MotionEditor_ImportRiveBytes(
        session, bytes.data(), bytes.size(), artboard_idx, state_machine_idx,
        out_diags, max_diags, out_diag_count);
}

motion_editor_result_t MotionEditor_SwapAmobBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!data || byte_size < sizeof(AmobHeader)) {
        return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "invalid AMOB byte buffer");
    }
    std::lock_guard<std::mutex> lock(session->mutex);
    MotionDocumentOwner tmpOwner;
    std::string err;
    if (!DecodeAmobOwned(data, byte_size, tmpOwner, &err) || !tmpOwner.Valid()) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err.empty() ? "AMOB decode failed" : err);
    }
    UnpackDocumentViewToBuilder(tmpOwner.View(), session->builder);
    std::vector<std::uint8_t> canonical;
    if (!session->builder.BuildAmobBytes(canonical, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    if (!session->CommitBytesToRuntime(canonical, true, &err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    session->liveAmobBytes = std::move(canonical);
    session->loaded = true;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_ExportAmobBytes(
    motion_editor_session_t session,
    void* out_buf,
    size_t capacity,
    size_t* out_written_size) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_written_size) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_written_size is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded || session->liveAmobBytes.empty()) {
        *out_written_size = 0u;
        return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    }
    const size_t sz = session->liveAmobBytes.size();
    *out_written_size = sz;
    if (!out_buf) {
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    if (capacity < sz) {
        return SetErr(MOTION_EDITOR_ERR_BUFFER_TOO_SMALL, "output buffer too small");
    }
    std::memcpy(out_buf, session->liveAmobBytes.data(), sz);
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_BeginLiveDrag(motion_editor_session_t session) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    session->inLiveDrag = true;
    session->dragMutated = false;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_EndLiveDrag(motion_editor_session_t session) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (session->inLiveDrag && session->dragMutated) {
        ++session->patchRevision;
    }
    session->inLiveDrag = false;
    session->dragMutated = false;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PatchKeyframe(
    motion_editor_session_t session,
    uint32_t keyframe_global_idx,
    const motion_editor_keyframe_t* kf) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!kf) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "kf is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (keyframe_global_idx >= session->builder.keyFrames.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "keyframe index out of range");
    }

    MotionKeyFrameDef updated{};
    updated.timeSec = std::max(0.0f, kf->time_sec);
    updated.scalarValue = kf->scalar_value;
    updated.rgbaOrU32 = kf->rgba_or_u32;
    updated.interpKind = static_cast<MotionInterpKind>(kf->interp_kind);
    updated.wpfEaseKind = kf->wpf_ease_kind;
    updated.wpfEaseMode = kf->wpf_ease_mode;
    updated.easeParamMask = kf->ease_param_mask;
    updated.p0 = kf->p0;
    updated.p1 = kf->p1;
    updated.p2 = kf->p2;
    updated.p3 = kf->p3;

    // Check whether time ordering within owning track remained monotonic (enables O(1) CoW in-place patch!)
    bool orderChanged = false;
    for (const MotionTrackDef& tr : session->builder.tracks) {
        const std::uint32_t start = tr.keyFramesRange.offset;
        const std::uint32_t end = start + tr.keyFramesRange.count;
        if (keyframe_global_idx >= start && keyframe_global_idx < end) {
            if (keyframe_global_idx > start && updated.timeSec < session->builder.keyFrames[keyframe_global_idx - 1u].timeSec) {
                orderChanged = true;
            }
            if (keyframe_global_idx + 1u < end && updated.timeSec > session->builder.keyFrames[keyframe_global_idx + 1u].timeSec) {
                orderChanged = true;
            }
            session->builder.keyFrames[keyframe_global_idx] = updated;
            if (orderChanged) {
                std::stable_sort(
                    session->builder.keyFrames.begin() + start,
                    session->builder.keyFrames.begin() + end,
                    [](const MotionKeyFrameDef& a, const MotionKeyFrameDef& b) {
                        return a.timeSec < b.timeSec;
                    });
            }
            break;
        }
    }

    std::string err;
    if (!orderChanged &&
        PatchSectionElementInPlace(session->liveAmobBytes, kSecTagKFRM, keyframe_global_idx, updated)) {
        if (!session->CommitBytesToRuntime(session->liveAmobBytes, true, &err)) {
            return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
        }
        ClearErr();
        return MOTION_EDITOR_OK;
    }

    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PatchTrackSpring(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    float stiffness,
    float damping,
    float mass) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (track_global_idx >= session->builder.tracks.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "track index out of range");
    }

    MotionTrackDef& tr = session->builder.tracks[track_global_idx];
    tr.springStiffness = std::max(0.01f, stiffness);
    tr.springDamping = std::max(0.01f, damping);
    tr.springMass = std::max(0.01f, mass);

    std::string err;
    if (PatchSectionElementInPlace(session->liveAmobBytes, kSecTagTRK, track_global_idx, tr)) {
        if (!session->CommitBytesToRuntime(session->liveAmobBytes, true, &err)) {
            return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
        }
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PatchNodeRestTransform(
    motion_editor_session_t session,
    uint32_t node_local_idx,
    float x,
    float y,
    float rotation_rad,
    float scale_x,
    float scale_y,
    float opacity,
    bool hidden) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded || session->artboardIdx >= session->builder.artboards.size()) {
        return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    }
    const auto& ab = session->builder.artboards[session->artboardIdx];
    if (node_local_idx >= ab.nodesRange.count) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "node index out of range");
    }
    const std::uint32_t globalIdx = ab.nodesRange.offset + node_local_idx;
    if (globalIdx >= session->builder.nodes.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "global node index out of range");
    }

    MotionNodeDef& nd = session->builder.nodes[globalIdx];
    nd.x = x;
    nd.y = y;
    nd.rotationRad = rotation_rad;
    nd.scaleX = scale_x;
    nd.scaleY = scale_y;
    nd.opacity = std::clamp(opacity, 0.0f, 1.0f);
    nd.hidden = hidden ? 1u : 0u;

    std::string err;
    if (PatchSectionElementInPlace(session->liveAmobBytes, kSecTagNODE, globalIdx, nd)) {
        if (!session->CommitBytesToRuntime(session->liveAmobBytes, true, &err)) {
            return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
        }
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PatchTransition(
    motion_editor_session_t session,
    uint32_t transition_global_idx,
    const motion_editor_transition_patch_t* patch) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!patch) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "patch is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (transition_global_idx >= session->builder.smTransitions.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "transition index out of range");
    }

    MotionSmTransitionDef& tr = session->builder.smTransitions[transition_global_idx];
    tr.durationSec = std::max(0.0f, patch->duration_sec);
    tr.exitTime = std::max(0.0f, patch->exit_time);
    tr.flags = patch->flags;
    tr.easeKind = static_cast<MotionInterpKind>(patch->ease_kind);
    tr.wpfEaseKind = patch->wpf_ease_kind;
    tr.wpfEaseMode = patch->wpf_ease_mode;

    std::string err;
    if (PatchSectionElementInPlace(session->liveAmobBytes, kSecTagSMTR, transition_global_idx, tr)) {
        if (!session->CommitBytesToRuntime(session->liveAmobBytes, true, &err)) {
            return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
        }
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PatchCollider(
    motion_editor_session_t session,
    uint32_t collider_idx,
    const motion_editor_collider_t* col) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!col) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "col is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (collider_idx >= session->builder.colliders.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "collider index out of range");
    }

    MotionColliderDef& c = session->builder.colliders[collider_idx];
    bool renamed = false;
    if (col->name[0] != '\0') {
        const std::string_view newName(col->name);
        if (HashMotionName64(newName) != c.name.nameHash64) {
            c.name = session->builder.InternString(newName);
            renamed = true;
        }
    }
    c.boneNodeIdx = col->bone_node_index;
    c.shape = static_cast<MotionColliderShape>(col->shape);
    c.role = col->role;
    c.layerMask = col->layer_mask;
    c.offsetX = col->offset_x;
    c.offsetY = col->offset_y;
    c.halfW = std::max(0.5f, col->half_w);
    c.halfH = std::max(0.5f, col->half_h);
    c.rotationRad = col->rotation_rad;

    std::string err;
    if (!renamed && PatchSectionElementInPlace(session->liveAmobBytes, kSecTagCLDR, collider_idx, c)) {
        if (!session->CommitBytesToRuntime(session->liveAmobBytes, true, &err)) {
            return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
        }
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_AddKeyframe(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    const motion_editor_keyframe_t* kf,
    uint32_t* out_keyframe_global_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!kf) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "kf is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (track_global_idx >= session->builder.tracks.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "track index out of range");
    }

    MotionKeyFrameDef def{};
    def.timeSec = std::max(0.0f, kf->time_sec);
    def.scalarValue = kf->scalar_value;
    def.rgbaOrU32 = kf->rgba_or_u32;
    def.interpKind = static_cast<MotionInterpKind>(kf->interp_kind);
    def.wpfEaseKind = kf->wpf_ease_kind;
    def.wpfEaseMode = kf->wpf_ease_mode;
    def.easeParamMask = kf->ease_param_mask;
    def.p0 = kf->p0;
    def.p1 = kf->p1;
    def.p2 = kf->p2;
    def.p3 = kf->p3;

    const std::uint32_t start = session->builder.tracks[track_global_idx].keyFramesRange.offset;
    const std::uint32_t count = session->builder.tracks[track_global_idx].keyFramesRange.count;
    std::uint32_t insertPos = start;
    while (insertPos < start + count &&
           session->builder.keyFrames[insertPos].timeSec <= def.timeSec) {
        ++insertPos;
    }

    session->builder.keyFrames.insert(
        session->builder.keyFrames.begin() + static_cast<std::ptrdiff_t>(insertPos), def);
    session->builder.tracks[track_global_idx].keyFramesRange.count += 1u;

    for (std::uint32_t ti = 0u; ti < session->builder.tracks.size(); ++ti) {
        if (ti == track_global_idx) continue;
        if (session->builder.tracks[ti].keyFramesRange.offset >= insertPos ||
            (session->builder.tracks[ti].keyFramesRange.offset == start && ti > track_global_idx)) {
            session->builder.tracks[ti].keyFramesRange.offset += 1u;
        }
    }

    // Expand owning clip duration if new keyframe extends beyond clip end
    for (MotionClipDef& clip : session->builder.clips) {
        if (track_global_idx >= clip.tracksRange.offset &&
            track_global_idx < clip.tracksRange.offset + clip.tracksRange.count) {
            if (def.timeSec > clip.durationSec) {
                clip.durationSec = def.timeSec;
            }
        }
    }

    if (out_keyframe_global_idx) *out_keyframe_global_idx = insertPos;

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_RemoveKeyframe(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    uint32_t keyframe_local_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (track_global_idx >= session->builder.tracks.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "track index out of range");
    }
    auto& tr = session->builder.tracks[track_global_idx];
    if (keyframe_local_idx >= tr.keyFramesRange.count) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "keyframe local index out of range");
    }

    const std::uint32_t removePos = tr.keyFramesRange.offset + keyframe_local_idx;
    session->builder.keyFrames.erase(
        session->builder.keyFrames.begin() + static_cast<std::ptrdiff_t>(removePos));
    tr.keyFramesRange.count -= 1u;

    for (std::uint32_t ti = 0u; ti < session->builder.tracks.size(); ++ti) {
        if (ti == track_global_idx) continue;
        if (session->builder.tracks[ti].keyFramesRange.offset > removePos) {
            session->builder.tracks[ti].keyFramesRange.offset -= 1u;
        }
    }

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_AddEventKey(
    motion_editor_session_t session,
    uint32_t clip_idx,
    const motion_editor_event_key_t* ev,
    uint32_t* out_event_global_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!ev) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "ev is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (clip_idx >= session->builder.clips.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "clip index out of range");
    }

    MotionEventKeyDef def{};
    def.timeSec = std::max(0.0f, ev->time_sec);
    def.eventId = ev->event_id;
    def.intArg = ev->int_arg;
    def.floatArg = ev->float_arg;
    def.name = session->builder.InternString(ev->name);
    def.stringArg = session->builder.InternString(ev->string_arg);

    MotionClipDef& clip = session->builder.clips[clip_idx];
    if (clip.eventsRange.count == 0u) {
        clip.eventsRange.offset = static_cast<std::uint32_t>(session->builder.eventKeys.size());
    }
    const std::uint32_t start = clip.eventsRange.offset;
    const std::uint32_t count = clip.eventsRange.count;
    std::uint32_t insertPos = start;
    while (insertPos < start + count &&
           session->builder.eventKeys[insertPos].timeSec <= def.timeSec) {
        ++insertPos;
    }

    session->builder.eventKeys.insert(
        session->builder.eventKeys.begin() + static_cast<std::ptrdiff_t>(insertPos), def);
    clip.eventsRange.count += 1u;

    for (std::uint32_t ci = 0u; ci < session->builder.clips.size(); ++ci) {
        if (ci == clip_idx || session->builder.clips[ci].eventsRange.count == 0u) continue;
        if (session->builder.clips[ci].eventsRange.offset >= insertPos) {
            session->builder.clips[ci].eventsRange.offset += 1u;
        }
    }

    if (out_event_global_idx) *out_event_global_idx = insertPos;

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_RemoveEventKey(
    motion_editor_session_t session,
    uint32_t clip_idx,
    uint32_t event_local_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (clip_idx >= session->builder.clips.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "clip index out of range");
    }
    MotionClipDef& clip = session->builder.clips[clip_idx];
    if (event_local_idx >= clip.eventsRange.count) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "event local index out of range");
    }

    const std::uint32_t removePos = clip.eventsRange.offset + event_local_idx;
    session->builder.eventKeys.erase(
        session->builder.eventKeys.begin() + static_cast<std::ptrdiff_t>(removePos));
    clip.eventsRange.count -= 1u;

    for (std::uint32_t ci = 0u; ci < session->builder.clips.size(); ++ci) {
        if (ci == clip_idx || session->builder.clips[ci].eventsRange.count == 0u) continue;
        if (session->builder.clips[ci].eventsRange.offset > removePos) {
            session->builder.clips[ci].eventsRange.offset -= 1u;
        }
    }

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_AddCollider(
    motion_editor_session_t session,
    const motion_editor_collider_t* col,
    uint32_t* out_collider_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!col) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "col is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    MotionColliderDef def{};
    def.name = session->builder.InternString(col->name);
    def.boneNodeIdx = col->bone_node_index;
    def.shape = static_cast<MotionColliderShape>(col->shape);
    def.role = col->role;
    def.layerMask = col->layer_mask;
    def.offsetX = col->offset_x;
    def.offsetY = col->offset_y;
    def.halfW = std::max(0.5f, col->half_w);
    def.halfH = std::max(0.5f, col->half_h);
    def.rotationRad = col->rotation_rad;

    const std::uint32_t idx = static_cast<std::uint32_t>(session->builder.colliders.size());
    session->builder.colliders.push_back(def);
    if (out_collider_idx) *out_collider_idx = idx;

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_RemoveCollider(
    motion_editor_session_t session,
    uint32_t collider_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (collider_idx >= session->builder.colliders.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "collider index out of range");
    }
    session->builder.colliders.erase(
        session->builder.colliders.begin() + static_cast<std::ptrdiff_t>(collider_idx));

    std::string err;
    if (!session->RebuildAndSwapFromBuilder(&err)) {
        return SetErr(MOTION_EDITOR_ERR_COMPILE_FAILED, err);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_Step(motion_editor_session_t session, float dt_sec) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    UnifiedMotionRuntime* rt = session->ActiveRuntime();
    if (!rt) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "runtime unavailable");
    (void)rt->StepDeterministic(dt_sec, nullptr);
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_PlayClip(
    motion_editor_session_t session,
    uint32_t clip_idx,
    float start_time_sec) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->PlayClip(session->ActiveHandle(), clip_idx, start_time_sec)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "PlayClip failed");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_SetPaused(motion_editor_session_t session, bool paused) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    (void)session->ActiveRuntime()->SetPaused(session->ActiveHandle(), paused);
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_SetSpeed(motion_editor_session_t session, float speed) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    (void)session->ActiveRuntime()->SetSpeed(session->ActiveHandle(), speed);
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_SetInputFloat(
    motion_editor_session_t session,
    uint32_t input_idx,
    float value) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->SetInputFloat(session->ActiveHandle(), input_idx, value)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "input index out of range");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_SetInputFloatByName(
    motion_editor_session_t session,
    const char* name,
    float value) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!name) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "name is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->SetInputFloatByName(session->ActiveHandle(), name, value)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "input name not found");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_FireTrigger(motion_editor_session_t session, uint32_t input_idx) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->FireTrigger(session->ActiveHandle(), input_idx)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "trigger index out of range");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_FireTriggerByName(motion_editor_session_t session, const char* name) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!name) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "name is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->FireTriggerByName(session->ActiveHandle(), name)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "trigger name not found");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_ForceStateTransition(
    motion_editor_session_t session,
    uint32_t layer_idx,
    uint32_t target_state_idx,
    float override_blend_sec) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    if (!session->ActiveRuntime()->TriggerLayerTransition(
            session->ActiveHandle(), layer_idx, target_state_idx, override_blend_sec)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "ForceStateTransition failed");
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_ScrubClip(
    motion_editor_session_t session,
    uint32_t clip_idx,
    float time_sec,
    motion_editor_node_pose_t* out_poses,
    uint32_t max_poses,
    uint32_t* out_count) {
    if (out_count) *out_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    UnifiedMotionRuntime* rt = session->ActiveRuntime();
    const MotionInstanceHandle h = session->ActiveHandle();
    const MotionDocumentView* doc = rt->GetDocumentView(h);
    const std::uint32_t abIdx = rt->GetArtboardIndex(h);
    if (!doc || abIdx >= doc->artboards.size()) {
        return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "document view unavailable");
    }
    const auto& ab = doc->artboards[abIdx];
    const auto abNodes = doc->nodes.subspan(ab.nodesRange.offset, ab.nodesRange.count);

    std::vector<motion_editor_node_pose_t> poses(abNodes.size());
    for (std::size_t i = 0u; i < abNodes.size(); ++i) {
        motion_editor_node_pose_t& p = poses[i];
        std::memset(&p, 0, sizeof(p));
        p.node_index = static_cast<uint32_t>(i);
        p.x = abNodes[i].x;
        p.y = abNodes[i].y;
        p.rotation_rad = abNodes[i].rotationRad;
        p.scale_x = abNodes[i].scaleX;
        p.scale_y = abNodes[i].scaleY;
        p.opacity = abNodes[i].opacity;
        p.hidden = abNodes[i].hidden;
    }

    ScrubPoseSink sink(poses);
    if (!rt->EvaluateClipAt(h, clip_idx, time_sec, sink, /*suppressEvents=*/true)) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "EvaluateClipAt failed");
    }

    const uint32_t total = static_cast<uint32_t>(poses.size());
    if (out_count) *out_count = total;
    if (out_poses && max_poses > 0u) {
        const uint32_t n = std::min(total, max_poses);
        std::memcpy(out_poses, poses.data(), n * sizeof(motion_editor_node_pose_t));
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_SampleCubicBezier(
    float x1,
    float y1,
    float x2,
    float y2,
    uint32_t sample_count,
    float* out_y_samples) {
    if (!out_y_samples || sample_count == 0u) {
        return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "invalid curve sample buffer");
    }
    if (sample_count == 1u) {
        out_y_samples[0] = UnifiedMotionRuntime::EvaluateCubicBezier01(0.5f, x1, y1, x2, y2);
        ClearErr();
        return MOTION_EDITOR_OK;
    }
    const float invDenom = 1.0f / static_cast<float>(sample_count - 1u);
    for (uint32_t i = 0u; i < sample_count; ++i) {
        const float t = static_cast<float>(i) * invDenom;
        out_y_samples[i] = UnifiedMotionRuntime::EvaluateCubicBezier01(t, x1, y1, x2, y2);
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetSummary(
    motion_editor_session_t session,
    motion_editor_summary_t* out_summary) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_summary) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_summary is null");
    std::memset(out_summary, 0, sizeof(*out_summary));
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    const UnifiedMotionRuntime* rt = session->ActiveRuntime();
    const MotionInstanceHandle h = session->ActiveHandle();
    const MotionDocumentView* doc = rt->GetDocumentView(h);
    if (!doc) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "document view unavailable");

    out_summary->artboard_count = static_cast<uint32_t>(doc->artboards.size());
    out_summary->node_count = static_cast<uint32_t>(doc->nodes.size());
    out_summary->clip_count = static_cast<uint32_t>(doc->clips.size());
    out_summary->track_count = static_cast<uint32_t>(doc->tracks.size());
    out_summary->keyframe_count = static_cast<uint32_t>(doc->keyFrames.size());
    out_summary->event_count = static_cast<uint32_t>(doc->eventKeys.size());
    out_summary->collider_count = static_cast<uint32_t>(doc->colliders.size());
    out_summary->state_machine_count = static_cast<uint32_t>(doc->stateMachines.size());
    out_summary->input_count = static_cast<uint32_t>(doc->smInputs.size());
    out_summary->layer_count = static_cast<uint32_t>(doc->smLayers.size());
    out_summary->schema_hash64 = doc->schemaHash64;
    out_summary->patch_revision = session->patchRevision;
    out_summary->idle_state = static_cast<uint8_t>(rt->GetInstanceIdleState(h));
    out_summary->is_attached_live = session->IsAttachedLive() ? 1u : 0u;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetNodeInfo(
    motion_editor_session_t session,
    uint32_t node_local_idx,
    motion_editor_node_info_t* out_info) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_info) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_info is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const MotionDocumentView* doc = session->ActiveRuntime()->GetDocumentView(session->ActiveHandle());
    const std::uint32_t abIdx = session->ActiveRuntime()->GetArtboardIndex(session->ActiveHandle());
    if (!doc || abIdx >= doc->artboards.size()) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no artboard");
    const auto abNodes = doc->nodes.subspan(
        doc->artboards[abIdx].nodesRange.offset, doc->artboards[abIdx].nodesRange.count);
    if (node_local_idx >= abNodes.size()) return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "node index out of range");

    const MotionNodeDef& n = abNodes[node_local_idx];
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->index = node_local_idx;
    out_info->parent_index = n.parentNodeIdx;
    out_info->kind = static_cast<uint8_t>(n.kind);
    out_info->hidden = n.hidden;
    out_info->x = n.x;
    out_info->y = n.y;
    out_info->rotation_rad = n.rotationRad;
    out_info->scale_x = n.scaleX;
    out_info->scale_y = n.scaleY;
    out_info->opacity = n.opacity;
    CopyStrFixed(out_info->name, doc->ResolveString(n.name));
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetClipInfo(
    motion_editor_session_t session,
    uint32_t clip_idx,
    motion_editor_clip_info_t* out_info) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_info) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_info is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const MotionDocumentView* doc = session->ActiveRuntime()->GetDocumentView(session->ActiveHandle());
    if (!doc || clip_idx >= doc->clips.size()) return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "clip index out of range");

    const MotionClipDef& c = doc->clips[clip_idx];
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->index = clip_idx;
    out_info->duration_sec = c.durationSec;
    out_info->loop_mode = static_cast<uint8_t>(c.loopMode);
    out_info->track_offset = c.tracksRange.offset;
    out_info->track_count = c.tracksRange.count;
    out_info->event_offset = c.eventsRange.offset;
    out_info->event_count = c.eventsRange.count;
    CopyStrFixed(out_info->name, doc->ResolveString(c.name));
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetTrackInfo(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    motion_editor_track_info_t* out_info) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_info) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_info is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const MotionDocumentView* doc = session->ActiveRuntime()->GetDocumentView(session->ActiveHandle());
    if (!doc || track_global_idx >= doc->tracks.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "track index out of range");
    }

    const MotionTrackDef& t = doc->tracks[track_global_idx];
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->index = track_global_idx;
    out_info->target_node_index = t.targetNodeIdx;
    out_info->prop_target = static_cast<uint16_t>(t.propTarget);
    out_info->value_kind = static_cast<uint8_t>(t.valueKind);
    out_info->keyframe_offset = t.keyFramesRange.offset;
    out_info->keyframe_count = t.keyFramesRange.count;
    out_info->spring_stiffness = t.springStiffness;
    out_info->spring_damping = t.springDamping;
    out_info->spring_mass = t.springMass;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetKeyframeInfo(
    motion_editor_session_t session,
    uint32_t keyframe_global_idx,
    motion_editor_keyframe_t* out_kf) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_kf) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_kf is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const MotionDocumentView* doc = session->ActiveRuntime()->GetDocumentView(session->ActiveHandle());
    if (!doc || keyframe_global_idx >= doc->keyFrames.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "keyframe index out of range");
    }

    const MotionKeyFrameDef& k = doc->keyFrames[keyframe_global_idx];
    out_kf->time_sec = k.timeSec;
    out_kf->scalar_value = k.scalarValue;
    out_kf->rgba_or_u32 = k.rgbaOrU32;
    out_kf->interp_kind = static_cast<uint8_t>(k.interpKind);
    out_kf->wpf_ease_kind = k.wpfEaseKind;
    out_kf->wpf_ease_mode = k.wpfEaseMode;
    out_kf->ease_param_mask = k.easeParamMask;
    out_kf->p0 = k.p0;
    out_kf->p1 = k.p1;
    out_kf->p2 = k.p2;
    out_kf->p3 = k.p3;
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetInputInfo(
    motion_editor_session_t session,
    uint32_t input_idx,
    motion_editor_input_info_t* out_info) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_info) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_info is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const UnifiedMotionRuntime* rt = session->ActiveRuntime();
    const MotionInstanceHandle h = session->ActiveHandle();
    const MotionDocumentView* doc = rt->GetDocumentView(h);
    if (!doc || input_idx >= doc->smInputs.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "input index out of range");
    }

    const MotionSmInputDef& in = doc->smInputs[input_idx];
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->index = input_idx;
    out_info->kind = static_cast<uint8_t>(in.kind);
    out_info->default_value = in.defaultValue;
    out_info->current_value = rt->GetInputFloat(h, input_idx, in.defaultValue);
    CopyStrFixed(out_info->name, doc->ResolveString(in.name));
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetColliderInfo(
    motion_editor_session_t session,
    uint32_t collider_idx,
    motion_editor_collider_t* out_col) {
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    if (!out_col) return SetErr(MOTION_EDITOR_ERR_INVALID_ARG, "out_col is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");
    const MotionDocumentView* doc = session->ActiveRuntime()->GetDocumentView(session->ActiveHandle());
    if (!doc || collider_idx >= doc->colliders.size()) {
        return SetErr(MOTION_EDITOR_ERR_OUT_OF_RANGE, "collider index out of range");
    }

    const MotionColliderDef& c = doc->colliders[collider_idx];
    std::memset(out_col, 0, sizeof(*out_col));
    out_col->index = collider_idx;
    out_col->bone_node_index = c.boneNodeIdx;
    out_col->shape = static_cast<uint8_t>(c.shape);
    out_col->role = c.role;
    out_col->layer_mask = c.layerMask;
    out_col->offset_x = c.offsetX;
    out_col->offset_y = c.offsetY;
    out_col->half_w = c.halfW;
    out_col->half_h = c.halfH;
    out_col->rotation_rad = c.rotationRad;
    CopyStrFixed(out_col->name, doc->ResolveString(c.name));
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_QueryLayerStates(
    motion_editor_session_t session,
    motion_editor_layer_state_t* out_layers,
    uint32_t max_layers,
    uint32_t* out_count) {
    if (out_count) *out_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    const UnifiedMotionRuntime* rt = session->ActiveRuntime();
    const MotionInstanceHandle h = session->ActiveHandle();
    const MotionDocumentView* doc = rt->GetDocumentView(h);
    if (!doc) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "document view unavailable");

    std::vector<MotionLayerRuntimeState> raw(std::max<std::size_t>(doc->smLayers.size(), 1u));
    const std::size_t count = rt->QueryLayerStates(h, raw.data(), raw.size());
    if (out_count) *out_count = static_cast<uint32_t>(count);

    if (out_layers && max_layers > 0u) {
        const std::size_t n = std::min<std::size_t>(count, max_layers);
        for (std::size_t i = 0u; i < n; ++i) {
            const MotionLayerRuntimeState& s = raw[i];
            motion_editor_layer_state_t& d = out_layers[i];
            std::memset(&d, 0, sizeof(d));
            d.layer_index = s.layerIdx;
            d.current_state_index = s.currentStateIdx;
            d.previous_state_index = s.previousStateIdx;
            d.active_transition_index = s.activeTransitionIdx;
            d.state_time_sec = s.stateTimeSec;
            d.previous_state_time_sec = s.previousStateTimeSec;
            d.transition_elapsed_sec = s.transitionElapsedSec;
            d.transition_duration_sec = s.transitionDurationSec;
            d.blend_alpha = s.blendAlpha;
            d.layer_weight = s.layerWeight;
            d.state_finished = s.stateFinished ? 1u : 0u;

            if (s.layerIdx < doc->smLayers.size()) {
                const auto& ly = doc->smLayers[s.layerIdx];
                CopyStrFixed(d.layer_name, doc->ResolveString(ly.name));
                const auto states = doc->smStates.subspan(ly.statesRange.offset, ly.statesRange.count);
                if (s.currentStateIdx < states.size()) {
                    CopyStrFixed(d.current_state_name, doc->ResolveString(states[s.currentStateIdx].name));
                }
            }
        }
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_GetEvaluatedNodes(
    motion_editor_session_t session,
    motion_editor_node_pose_t* out_poses,
    uint32_t max_poses,
    uint32_t* out_count) {
    if (out_count) *out_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    const auto poses = session->ActiveRuntime()->GetEvaluatedNodes(session->ActiveHandle());
    const uint32_t total = static_cast<uint32_t>(poses.size());
    if (out_count) *out_count = total;

    if (out_poses && max_poses > 0u) {
        const uint32_t n = std::min(total, max_poses);
        for (uint32_t i = 0u; i < n; ++i) {
            const MotionEvaluatedNodePose& s = poses[i];
            motion_editor_node_pose_t& d = out_poses[i];
            d.node_index = i;
            d.x = s.x;
            d.y = s.y;
            d.rotation_rad = s.rotationRad;
            d.scale_x = s.scaleX;
            d.scale_y = s.scaleY;
            d.opacity = s.opacity;
            d.hidden = s.hidden ? 1u : 0u;
            d.has_fill_override = s.hasFillColorOverride ? 1u : 0u;
            d.has_stroke_override = s.hasStrokeColorOverride ? 1u : 0u;
            d.has_stroke_width_override = s.hasStrokeWidthOverride ? 1u : 0u;
            d.fill_color_rgba = s.fillColorOverride;
            d.stroke_color_rgba = s.strokeColorOverride;
            d.stroke_width = s.strokeWidthOverride;
        }
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_QueryWorldColliders(
    motion_editor_session_t session,
    motion_editor_world_collider_t* out_colliders,
    uint32_t max_colliders,
    uint32_t* out_count) {
    if (out_count) *out_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    std::vector<MotionWorldCollider> cols;
    session->ActiveRuntime()->CollectWorldColliders(
        session->ActiveHandle(), 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, cols);

    const uint32_t total = static_cast<uint32_t>(cols.size());
    if (out_count) *out_count = total;

    if (out_colliders && max_colliders > 0u) {
        const uint32_t n = std::min(total, max_colliders);
        for (uint32_t i = 0u; i < n; ++i) {
            const MotionWorldCollider& s = cols[i];
            motion_editor_world_collider_t& d = out_colliders[i];
            std::memset(&d, 0, sizeof(d));
            d.collider_index = s.colliderIdx;
            d.bone_node_index = s.boneNodeIdx;
            d.shape = static_cast<uint8_t>(s.shape);
            d.role = s.role;
            d.layer_mask = s.layerMask;
            d.center_x = s.centerX;
            d.center_y = s.centerY;
            d.axis_xx = s.axisXX;
            d.axis_xy = s.axisXY;
            d.axis_yx = s.axisYX;
            d.axis_yy = s.axisYY;
            d.half_w = s.halfW;
            d.half_h = s.halfH;
            d.aabb_min_x = s.aabbMinX;
            d.aabb_min_y = s.aabbMinY;
            d.aabb_max_x = s.aabbMaxX;
            d.aabb_max_y = s.aabbMaxY;
            CopyStrFixed(d.name, s.name);
        }
    }
    ClearErr();
    return MOTION_EDITOR_OK;
}

motion_editor_result_t MotionEditor_ConsumeEvents(
    motion_editor_session_t session,
    motion_editor_event_key_t* out_events,
    uint32_t max_events,
    uint32_t* out_count) {
    if (out_count) *out_count = 0u;
    if (!session) return SetErr(MOTION_EDITOR_ERR_NULL_HANDLE, "session is null");
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->loaded) return SetErr(MOTION_EDITOR_ERR_NOT_LOADED, "no document loaded");

    UnifiedMotionRuntime* rt = session->ActiveRuntime();
    const MotionInstanceHandle h = session->ActiveHandle();
    const std::size_t total = rt->EventCount();
    const MotionFiredEvent* evs = rt->EventsData();

    uint32_t matched = 0u;
    for (std::size_t i = 0u; i < total; ++i) {
        if (evs[i].source != h) continue;
        if (out_events && matched < max_events) {
            motion_editor_event_key_t& d = out_events[matched];
            std::memset(&d, 0, sizeof(d));
            d.event_id = evs[i].eventId;
            d.int_arg = evs[i].intArg;
            d.float_arg = evs[i].floatArg;
            CopyStrFixed(d.name, rt->ResolveEventString(h, evs[i].name));
            CopyStrFixed(d.string_arg, rt->ResolveEventString(h, evs[i].stringArg));
        }
        ++matched;
    }
    if (!session->IsAttachedLive()) {
        rt->ClearEvents();
    }
    if (out_count) *out_count = matched;
    ClearErr();
    return MOTION_EDITOR_OK;
}

} // extern "C"
