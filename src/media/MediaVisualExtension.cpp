#include "aero/media/MediaVisualExtension.hpp"

#ifdef _WIN32

#include "MediaFoundationDecoder.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace aero::media {
namespace {

ImageAtlas& ResolveImageAtlas(const VisualWorld& world) noexcept {
    const UIResourceStore& store = world.ResourceStore() ? *world.ResourceStore() : UIResourceStore::Default();
    return const_cast<UIResourceStore&>(store).Images();
}

// ============================================================================
// Compile-time Zero-RTTI Typed FFI Helpers (local to Aero.UI.Media plugin)
// ============================================================================

[[nodiscard]] VisualNodeId ArgNode(ValueSpan args, std::size_t idx, const VisualWorld& world) noexcept {
    if (idx >= args.size()) {
        return VisualNodeId{};
    }
    NativeHandle nh{};
    if (!args[idx].tryGetNativeHandle(nh)) {
        return VisualNodeId{};
    }
    return world.ResolveHandle(nh);
}

[[nodiscard]] float ArgFloat(ValueSpan args, std::size_t idx, float def = 0.0f) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    float fv = 0.0f;
    if (args[idx].tryGetFloat(fv)) {
        return fv;
    }
    double dv = 0.0;
    if (args[idx].tryGetDouble(dv)) {
        return static_cast<float>(dv);
    }
    std::int64_t iv = 0;
    if (args[idx].tryGetInt64(iv)) {
        return static_cast<float>(iv);
    }
    return def;
}

[[nodiscard]] bool ArgBool(ValueSpan args, std::size_t idx, bool def = false) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    bool bv = false;
    if (args[idx].tryGetBool(bv)) {
        return bv;
    }
    std::int64_t iv = 0;
    if (args[idx].tryGetInt64(iv)) {
        return iv != 0;
    }
    return def;
}

[[nodiscard]] std::int64_t ArgInt(ValueSpan args, std::size_t idx, std::int64_t def = 0) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    std::int64_t iv = 0;
    if (args[idx].tryGetInt64(iv)) {
        return iv;
    }
    double dv = 0.0;
    if (args[idx].tryGetDouble(dv)) {
        return static_cast<std::int64_t>(dv);
    }
    float fv = 0.0f;
    if (args[idx].tryGetFloat(fv)) {
        return static_cast<std::int64_t>(fv);
    }
    bool bv = false;
    if (args[idx].tryGetBool(bv)) {
        return bv ? 1 : 0;
    }
    return def;
}

[[nodiscard]] std::string_view ArgStringView(
    const ExecutionDomainContext& domains,
    ValueSpan args,
    std::size_t idx) noexcept {
    if (idx >= args.size()) {
        return {};
    }
    if (const auto* sv = std::get_if<StringValue>(&args[idx])) {
        return sv->str();
    }
    if (const auto* ov = std::get_if<ObjectRef>(&args[idx]); ov && ov->valid()) {
        if (const auto view = domains.stringViewAcrossDomains(*ov)) {
            return *view;
        }
    }
    return {};
}

struct FfiEnv {
    BindingRegistry& bindings;
    VisualWorld& world;
    ExecutionDomainContext& domains;
};

template <typename T>
[[nodiscard]] T UnpackFfiArg(const FfiEnv& env, ValueSpan args, std::size_t idx) {
    using Decayed = std::remove_cv_t<std::remove_reference_t<T>>;
    if constexpr (std::is_same_v<Decayed, VisualNodeId>) {
        return ArgNode(args, idx, env.world);
    } else if constexpr (std::is_same_v<Decayed, float>) {
        return ArgFloat(args, idx, 0.0f);
    } else if constexpr (std::is_same_v<Decayed, double>) {
        return static_cast<double>(ArgFloat(args, idx, 0.0f));
    } else if constexpr (std::is_same_v<Decayed, bool>) {
        return ArgBool(args, idx, false);
    } else if constexpr (std::is_same_v<Decayed, std::int64_t>) {
        return ArgInt(args, idx, 0);
    } else if constexpr (std::is_same_v<Decayed, std::int32_t> || std::is_same_v<Decayed, int>) {
        return static_cast<Decayed>(ArgInt(args, idx, 0));
    } else if constexpr (std::is_enum_v<Decayed>) {
        return static_cast<Decayed>(ArgInt(args, idx, 0));
    } else if constexpr (std::is_same_v<Decayed, std::string_view>) {
        return ArgStringView(env.domains, args, idx);
    } else {
        static_assert(!sizeof(Decayed), "Unsupported Media FFI parameter type");
    }
}

template <typename Ret>
[[nodiscard]] UnifiedValue PackFfiReturn(Ret&& ret) {
    using Decayed = std::remove_cv_t<std::remove_reference_t<Ret>>;
    if constexpr (std::is_same_v<Decayed, float>) {
        return UnifiedValue{FloatValue{ret}};
    } else if constexpr (std::is_same_v<Decayed, double>) {
        return UnifiedValue{FloatValue{static_cast<float>(ret)}};
    } else if constexpr (std::is_same_v<Decayed, bool>) {
        return UnifiedValue{ret};
    } else if constexpr (std::is_same_v<Decayed, std::int64_t>) {
        return UnifiedValue{ret};
    } else if constexpr (std::is_same_v<Decayed, std::int32_t> || std::is_same_v<Decayed, int>) {
        return UnifiedValue{static_cast<std::int64_t>(ret)};
    } else if constexpr (std::is_same_v<Decayed, std::string>) {
        return UnifiedValue{StringValue{std::forward<Ret>(ret)}};
    } else {
        static_assert(!sizeof(Decayed), "Unsupported Media FFI return type");
    }
}

template <typename Callable>
struct CallableTraits : CallableTraits<decltype(&std::remove_reference_t<Callable>::operator())> {};

template <typename ClassType, typename Ret, typename... Args>
struct CallableTraits<Ret (ClassType::*)(Args...) const> {
    using ReturnType = Ret;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename ClassType, typename Ret, typename... Args>
struct CallableTraits<Ret (ClassType::*)(Args...) const noexcept> {
    using ReturnType = Ret;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename Callable, typename Tuple, std::size_t... Is>
std::optional<UnifiedValue> InvokeTyped(
    const FfiEnv& env,
    Callable& fn,
    ValueSpan args,
    std::index_sequence<Is...>) {
    using Ret = typename CallableTraits<Callable>::ReturnType;
    if constexpr (std::is_void_v<Ret>) {
        fn(UnpackFfiArg<std::tuple_element_t<Is, Tuple>>(env, args, Is)...);
        return UnifiedValue{std::int64_t{0}};
    } else {
        return PackFfiReturn(fn(UnpackFfiArg<std::tuple_element_t<Is, Tuple>>(env, args, Is)...));
    }
}

template <typename Callable>
bool BindMediaTyped(const FfiEnv& env, const char* shortName, bool includeVoidTrampoline, Callable&& callable) {
    using Traits = CallableTraits<Callable>;
    using Tuple = typename Traits::ArgsTuple;
    VisualWorld* worldPtr = &env.world;
    ExecutionDomainContext* domainsPtr = &env.domains;
    BindingRegistry* regPtr = &env.bindings;
    auto wrapper = [regPtr, worldPtr, domainsPtr, fn = std::forward<Callable>(callable)](
                       const rs_bc::FunctionReference&,
                       ValueSpan args,
                       RuntimeError&) mutable -> std::optional<UnifiedValue> {
        FfiEnv callEnv{*regPtr, *worldPtr, *domainsPtr};
        return InvokeTyped<decltype(fn), Tuple>(
            callEnv, fn, args, std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    };
    const std::string bare(shortName);
    bool ok = env.bindings.bind("Aero.UI.Media.Native::" + bare, wrapper, rs_rt::BindingDeterminism::NonDeterministic);
    ok &= env.bindings.bind("Aero.Native::" + bare, wrapper, rs_rt::BindingDeterminism::NonDeterministic);
    if (includeVoidTrampoline) {
        ok &= env.bindings.bind("Aero.UI.Media.Native::__rs_native_" + bare, wrapper, rs_rt::BindingDeterminism::NonDeterministic);
        ok &= env.bindings.bind("Aero.Native::__rs_native_" + bare, wrapper, rs_rt::BindingDeterminism::NonDeterministic);
        ok &= env.bindings.bind("__rs_native_" + bare, wrapper, rs_rt::BindingDeterminism::NonDeterministic);
    }
    ok &= env.bindings.bind(bare, std::move(wrapper), rs_rt::BindingDeterminism::NonDeterministic);
    return ok;
}

std::string ResolveFilesystemPath(
    const VisualWorld& world,
    const std::vector<std::string>& extraDirs,
    std::string_view rawUri) {
    if (rawUri.empty()) {
        return {};
    }
    std::string uri(rawUri);
    // Strip optional file:// scheme
    if (uri.size() > 8u && uri.compare(0, 8, "file:///") == 0) {
        uri = uri.substr(8u);
    }
    std::filesystem::path p(uri);
    std::error_code ec;
    if (p.is_absolute() && std::filesystem::is_regular_file(p, ec)) {
        return p.string();
    }
    const std::string norm = NormalizeImageUriPath(rawUri);
    for (const std::string& dir : extraDirs) {
        if (dir.empty()) continue;
        std::filesystem::path candidate = std::filesystem::path(dir) / norm;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate.string();
        }
    }
    const std::string baseDir = ResolveImageAtlas(world).GetBaseDirectory();
    if (!baseDir.empty()) {
        std::filesystem::path candidate = std::filesystem::path(baseDir) / norm;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate.string();
        }
    }
    const std::string defaultBase = FileStreamProvider::Default().BaseDirectory();
    if (!defaultBase.empty()) {
        std::filesystem::path candidate = std::filesystem::path(defaultBase) / norm;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate.string();
        }
    }
    if (std::filesystem::is_regular_file(norm, ec)) {
        return norm;
    }
    return uri;
}

} // namespace

// ============================================================================
// MediaVisualExtension Implementation
// ============================================================================

MediaVisualExtension::MediaVisualExtension() = default;
MediaVisualExtension::~MediaVisualExtension() {
    for (auto& kv : entries_) {
        ReleaseEntryResources(kv.second);
    }
    entries_.clear();
}

MediaVisualExtension::Entry* MediaVisualExtension::FindEntry(VisualNodeId id) noexcept {
    if (!id.IsValid()) {
        return nullptr;
    }
    const auto it = entries_.find(id.index);
    if (it == entries_.end() || it->second.nodeId != id) {
        return nullptr;
    }
    return &it->second;
}

const MediaVisualExtension::Entry* MediaVisualExtension::FindEntry(VisualNodeId id) const noexcept {
    if (!id.IsValid()) {
        return nullptr;
    }
    const auto it = entries_.find(id.index);
    if (it == entries_.end() || it->second.nodeId != id) {
        return nullptr;
    }
    return &it->second;
}

MediaVisualExtension::Entry& MediaVisualExtension::EnsureEntry(VisualWorld& world, VisualNodeId id) {
    auto it = entries_.find(id.index);
    if (it == entries_.end() || it->second.nodeId != id) {
        if (it != entries_.end()) {
            ReleaseEntryResources(it->second);
        }
        Entry e{};
        e.nodeId = id;
        it = entries_.insert_or_assign(id.index, std::move(e)).first;
    }
    if (VisualNode* node = world.GetNode(id)) {
        node->extensionOwnerTag = OwnerTag();
        node->extensionRole = kMediaRoleElement;
    }
    return it->second;
}

void MediaVisualExtension::ReleaseEntryResources(Entry& entry) noexcept {
    if (entry.decoder) {
        entry.decoder->Close();
        entry.decoder.reset();
    }
    if (entry.state.textureId > 0u) {
        ImageAtlas::Instance().ReleaseRgbaTextureSlot(entry.state.textureId);
        entry.state.textureId = 0u;
    }
    entry.state.naturalWidth = 0u;
    entry.state.naturalHeight = 0u;
    entry.state.durationSeconds = 0.0;
    entry.state.positionSeconds = 0.0;
    entry.state.hasAudio = false;
    entry.firstFrameReady = false;
    entry.openPending = false;
}

void MediaVisualExtension::RequestWake() const noexcept {
    if (wakeFn_) {
        wakeFn_(wakeUserData_);
    }
}

void MediaVisualExtension::OnNodeDestroyed(VisualWorld& world, VisualNode& node) noexcept {
    if (!IsOwnedMediaNode(node)) {
        return;
    }
    const auto it = entries_.find(node.id.index);
    if (it != entries_.end() && it->second.nodeId == node.id) {
        if (it->second.state.textureId > 0u) {
            it->second.decoder.reset();
            ResolveImageAtlas(world).ReleaseRgbaTextureSlot(it->second.state.textureId);
            it->second.state.textureId = 0u;
        }
        entries_.erase(it);
    }
}

void MediaVisualExtension::OnWorldCleared(VisualWorld& world) noexcept {
    ImageAtlas& atlas = ResolveImageAtlas(world);
    for (auto& kv : entries_) {
        if (kv.second.decoder) {
            kv.second.decoder->Close();
            kv.second.decoder.reset();
        }
        if (kv.second.state.textureId > 0u) {
            atlas.ReleaseRgbaTextureSlot(kv.second.state.textureId);
            kv.second.state.textureId = 0u;
        }
    }
    entries_.clear();
}

bool MediaVisualExtension::HandlesMeasure(const VisualWorld&, const VisualNode& node) const noexcept {
    return IsOwnedMediaNode(node);
}

Size MediaVisualExtension::MeasureNode(
    const VisualWorld&,
    const VisualNode& node,
    float innerAvailW,
    float innerAvailH) const {
    const Entry* entry = FindEntry(node.id);
    if (!entry || entry->state.naturalWidth == 0u || entry->state.naturalHeight == 0u) {
        return Size{0.0f, 0.0f};
    }
    const float natW = static_cast<float>(entry->state.naturalWidth);
    const float natH = static_cast<float>(entry->state.naturalHeight);
    const Rect avail{0.0f, 0.0f, std::isfinite(innerAvailW) ? innerAvailW : natW, std::isfinite(innerAvailH) ? innerAvailH : natH};
    const ImageStretchPlacement place = ComputeImageStretchPlacement(avail, natW, natH, entry->state.stretch);
    return place.valid ? Size{place.destRect.width, place.destRect.height} : Size{natW, natH};
}

bool MediaVisualExtension::HandlesRender(const VisualWorld&, const VisualNode& node) const noexcept {
    return IsOwnedMediaNode(node);
}

std::size_t MediaVisualExtension::EmitRenderNodes(
    PagedRenderTree& outTree,
    const VisualWorld&,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) const {
    const Entry* entry = FindEntry(node.id);
    if (!entry || entry->state.textureId == 0u || entry->state.naturalWidth == 0u || entry->state.naturalHeight == 0u) {
        return 0u;
    }
    const ImageStretchPlacement place = ComputeImageStretchPlacement(
        rect,
        static_cast<float>(entry->state.naturalWidth),
        static_cast<float>(entry->state.naturalHeight),
        entry->state.stretch);
    if (!place.valid) {
        return 0u;
    }
    const auto beginNid = static_cast<std::uint32_t>(outTree.NodeCount());
    (void)outTree.AllocateTexturedNode(
        place.destRect.x,
        place.destRect.y,
        place.destRect.width,
        place.destRect.height,
        place.u0,
        place.v0,
        place.u1,
        place.v1,
        Color{1.0f, 1.0f, 1.0f, 1.0f},
        effOpacity,
        &node,
        entry->state.textureId);
    const auto endNid = static_cast<std::uint32_t>(outTree.NodeCount());
    VisualRenderAdapter::ApplyNodeTransform(outTree, beginNid, endNid, world2D, world3D, has3D, blend);
    return static_cast<std::size_t>(endNid - beginNid);
}

void MediaVisualExtension::SetWakeCallback(void (*wakeFn)(void*) noexcept, void* userData) noexcept {
    wakeFn_ = wakeFn;
    wakeUserData_ = userData;
}

bool MediaVisualExtension::Step(VisualWorld& world, float dtSeconds, bool& outRequestScriptSync) {
    bool anyDirty = false;
    ImageAtlas& atlas = ResolveImageAtlas(world);
    for (auto& kv : entries_) {
        Entry& entry = kv.second;
        if (!entry.decoder) {
            continue;
        }
        const MediaState prevState = entry.state.state;
        // Downscale uploaded video frames to match displayed node size (capped at 960x540).
        if (const VisualNode* vnode = world.GetNode(entry.nodeId)) {
            const float lw = vnode->layout.layoutRect.width;
            const float lh = vnode->layout.layoutRect.height;
            if (lw >= 16.0f && lh >= 16.0f) {
                const std::uint32_t capW = std::min<std::uint32_t>(960u, static_cast<std::uint32_t>(lw + 0.5f));
                const std::uint32_t capH = std::min<std::uint32_t>(540u, static_cast<std::uint32_t>(lh + 0.5f));
                entry.decoder->SetMaxOutputSize(capW, capH);
            }
        }
        const bool frameReady = entry.decoder->Step(static_cast<double>(dtSeconds > 0.0f ? dtSeconds : 0.0f));
        if (frameReady) {
            std::uint32_t fw = 0u, fh = 0u;
            std::vector<std::uint8_t> rgba;
            if (entry.decoder->ConsumeFrame(fw, fh, rgba)) {
                std::vector<std::uint8_t> recycled;
                const std::uint32_t texId = atlas.RegisterOrUpdateRgbaTextureSlot(
                    entry.state.textureId, fw, fh, std::move(rgba), &recycled);
                if (!recycled.empty()) {
                    entry.decoder->RecycleFrameBuffer(std::move(recycled));
                }
                if (texId > 0u) {
                    const std::uint32_t nw = entry.decoder->NaturalWidth();
                    const std::uint32_t nh = entry.decoder->NaturalHeight();
                    const bool sizeChanged = (entry.state.naturalWidth != nw || entry.state.naturalHeight != nh);
                    entry.state.textureId = texId;
                    entry.state.naturalWidth = nw;
                    entry.state.naturalHeight = nh;
                    entry.firstFrameReady = true;
                    world.MarkDirty(
                        entry.nodeId,
                        sizeChanged
                            ? static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual)
                            : VisualDirty_Visual);
                    anyDirty = true;
                }
            }
        }
        entry.state.positionSeconds = entry.decoder->PositionSeconds();
        entry.state.durationSeconds = entry.decoder->DurationSeconds();
        entry.state.state = entry.decoder->State();
        entry.state.hasAudio = entry.decoder->HasAudio();
        entry.state.lastError = entry.decoder->LastError();
        if (entry.state.state != prevState) {
            outRequestScriptSync = true;
            anyDirty = true;
        }
    }
    return anyDirty;
}

bool MediaVisualExtension::HasActiveWork(const VisualWorld&) const noexcept {
    for (const auto& kv : entries_) {
        if (kv.second.state.state == MediaState::Playing || kv.second.openPending) {
            return true;
        }
    }
    return false;
}

bool MediaVisualExtension::AttachMediaRole(VisualWorld& world, VisualNodeId id) noexcept {
    if (!id.IsValid() || !world.GetNode(id)) {
        return false;
    }
    EnsureEntry(world, id);
    world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool MediaVisualExtension::OpenEntryFromResolvedSource(VisualWorld& world, Entry& entry) {
    entry.openPending = false;
    if (entry.state.textureId > 0u) {
        ResolveImageAtlas(world).ReleaseRgbaTextureSlot(entry.state.textureId);
        entry.state.textureId = 0u;
    }
    entry.decoder = std::make_unique<MediaFoundationDecoder>();
    if (const VisualNode* vnode = world.GetNode(entry.nodeId)) {
        const float lw = vnode->layout.layoutRect.width;
        const float lh = vnode->layout.layoutRect.height;
        if (lw >= 16.0f && lh >= 16.0f) {
            entry.decoder->SetMaxOutputSize(
                std::min<std::uint32_t>(960u, static_cast<std::uint32_t>(lw + 0.5f)),
                std::min<std::uint32_t>(540u, static_cast<std::uint32_t>(lh + 0.5f)));
        }
    }
    entry.decoder->SetLooping(entry.state.isLooping);
    entry.decoder->SetVolume(entry.state.volume);
    entry.decoder->SetMuted(entry.state.isMuted);
    entry.decoder->SetSpeedRatio(entry.state.speedRatio);

    bool opened = false;
    // Prefer direct filesystem streaming (avoids loading large cutscenes into RAM).
    const std::string fsPath = ResolveFilesystemPath(world, searchDirs_, entry.state.source);
    std::error_code fsEc;
    if (!fsPath.empty() && std::filesystem::is_regular_file(fsPath, fsEc)) {
        opened = entry.decoder->OpenFile(fsPath);
    } else {
        // Fallback to stream provider for virtual/in-memory pack assets.
        IStreamProvider* sp = ResolveImageAtlas(world).StreamProvider();
        if (sp && !entry.state.source.empty()) {
            std::vector<std::uint8_t> memBytes;
            const std::string norm = NormalizeImageUriPath(entry.state.source);
            if (sp->ReadAll(norm, memBytes) && !memBytes.empty()) {
                opened = entry.decoder->OpenMemory(memBytes.data(), memBytes.size(), norm);
            }
        }
        if (!opened) {
            opened = entry.decoder->OpenFile(fsPath);
        }
    }

    if (!opened) {
        entry.state.state = MediaState::Failed;
        entry.state.lastError = entry.decoder->LastError();
        return false;
    }

    entry.state.naturalWidth = entry.decoder->NaturalWidth();
    entry.state.naturalHeight = entry.decoder->NaturalHeight();
    entry.state.durationSeconds = entry.decoder->DurationSeconds();
    entry.state.positionSeconds = 0.0;
    entry.state.hasAudio = entry.decoder->HasAudio();
    entry.state.lastError.clear();

    // Upload the decoded poster frame immediately so first render is populated.
    std::uint32_t fw = 0u, fh = 0u;
    std::vector<std::uint8_t> rgba;
    if (entry.decoder->ConsumeFrame(fw, fh, rgba)) {
        entry.state.textureId = ResolveImageAtlas(world).RegisterOrUpdateRgbaTextureSlot(
            entry.state.textureId, fw, fh, std::move(rgba));
        entry.firstFrameReady = (entry.state.textureId > 0u);
    }

    if (entry.state.autoPlay) {
        entry.decoder->Play();
        entry.state.state = MediaState::Playing;
    } else {
        entry.state.state = MediaState::Stopped;
    }
    world.MarkDirty(entry.nodeId, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    RequestWake();
    return true;
}

bool MediaVisualExtension::SetSource(VisualWorld& world, VisualNodeId id, std::string_view uri) {
    if (!id.IsValid() || !world.GetNode(id)) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.source.assign(uri.data(), uri.size());
    if (uri.empty()) {
        ReleaseEntryResources(entry);
        entry.state.state = MediaState::Stopped;
        entry.state.lastError.clear();
        world.MarkDirty(id, VisualDirty_Visual);
        return true;
    }
    return OpenEntryFromResolvedSource(world, entry);
}

bool MediaVisualExtension::SetSourceMemory(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view debugUri,
    const std::uint8_t* bytes,
    std::size_t byteSize) {
    if (!id.IsValid() || !world.GetNode(id)) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    if (entry.state.textureId > 0u) {
        ResolveImageAtlas(world).ReleaseRgbaTextureSlot(entry.state.textureId);
        entry.state.textureId = 0u;
    }
    entry.state.source.assign(debugUri.data(), debugUri.size());
    entry.decoder = std::make_unique<MediaFoundationDecoder>();
    if (const VisualNode* vnode = world.GetNode(entry.nodeId)) {
        const float lw = vnode->layout.layoutRect.width;
        const float lh = vnode->layout.layoutRect.height;
        if (lw >= 16.0f && lh >= 16.0f) {
            entry.decoder->SetMaxOutputSize(
                std::min<std::uint32_t>(960u, static_cast<std::uint32_t>(lw + 0.5f)),
                std::min<std::uint32_t>(540u, static_cast<std::uint32_t>(lh + 0.5f)));
        }
    }
    entry.decoder->SetLooping(entry.state.isLooping);
    entry.decoder->SetVolume(entry.state.volume);
    entry.decoder->SetMuted(entry.state.isMuted);
    entry.decoder->SetSpeedRatio(entry.state.speedRatio);
    if (!entry.decoder->OpenMemory(bytes, byteSize, debugUri)) {
        entry.state.state = MediaState::Failed;
        entry.state.lastError = entry.decoder->LastError();
        return false;
    }
    entry.state.naturalWidth = entry.decoder->NaturalWidth();
    entry.state.naturalHeight = entry.decoder->NaturalHeight();
    entry.state.durationSeconds = entry.decoder->DurationSeconds();
    entry.state.positionSeconds = 0.0;
    entry.state.hasAudio = entry.decoder->HasAudio();
    entry.state.lastError.clear();
    std::uint32_t fw = 0u, fh = 0u;
    std::vector<std::uint8_t> rgba;
    if (entry.decoder->ConsumeFrame(fw, fh, rgba)) {
        entry.state.textureId = ResolveImageAtlas(world).RegisterOrUpdateRgbaTextureSlot(
            entry.state.textureId, fw, fh, std::move(rgba));
        entry.firstFrameReady = (entry.state.textureId > 0u);
    }
    if (entry.state.autoPlay) {
        entry.decoder->Play();
        entry.state.state = MediaState::Playing;
    } else {
        entry.state.state = MediaState::Stopped;
    }
    world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    RequestWake();
    return true;
}

bool MediaVisualExtension::SetStretch(VisualWorld& world, VisualNodeId id, Stretch stretch) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.stretch = stretch;
    world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool MediaVisualExtension::SetLooping(VisualWorld& world, VisualNodeId id, bool looping) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.isLooping = looping;
    if (entry.decoder) {
        entry.decoder->SetLooping(looping);
    }
    return true;
}

bool MediaVisualExtension::SetAutoPlay(VisualWorld& world, VisualNodeId id, bool autoPlay) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.autoPlay = autoPlay;
    return true;
}

bool MediaVisualExtension::SetVolume(VisualWorld& world, VisualNodeId id, float volume) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.volume = std::clamp(volume, 0.0f, 1.0f);
    if (entry.decoder) {
        entry.decoder->SetVolume(entry.state.volume);
    }
    return true;
}

bool MediaVisualExtension::SetMuted(VisualWorld& world, VisualNodeId id, bool muted) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.isMuted = muted;
    if (entry.decoder) {
        entry.decoder->SetMuted(muted);
    }
    return true;
}

bool MediaVisualExtension::SetSpeedRatio(VisualWorld& world, VisualNodeId id, float speedRatio) {
    if (!id.IsValid()) {
        return false;
    }
    Entry& entry = EnsureEntry(world, id);
    entry.state.speedRatio = std::isfinite(speedRatio) ? std::clamp(speedRatio, 0.1f, 8.0f) : 1.0f;
    if (entry.decoder) {
        entry.decoder->SetSpeedRatio(entry.state.speedRatio);
    }
    return true;
}

bool MediaVisualExtension::Play(VisualWorld&, VisualNodeId id) {
    Entry* entry = FindEntry(id);
    if (!entry || !entry->decoder) {
        return false;
    }
    entry->decoder->Play();
    entry->state.state = entry->decoder->State();
    RequestWake();
    return entry->state.state == MediaState::Playing;
}

bool MediaVisualExtension::Pause(VisualWorld&, VisualNodeId id) {
    Entry* entry = FindEntry(id);
    if (!entry || !entry->decoder) {
        return false;
    }
    entry->decoder->Pause();
    entry->state.state = entry->decoder->State();
    return true;
}

bool MediaVisualExtension::Stop(VisualWorld& world, VisualNodeId id) {
    Entry* entry = FindEntry(id);
    if (!entry || !entry->decoder) {
        return false;
    }
    entry->decoder->Stop();
    entry->state.state = entry->decoder->State();
    entry->state.positionSeconds = entry->decoder->PositionSeconds();
    std::uint32_t fw = 0u, fh = 0u;
    std::vector<std::uint8_t> rgba;
    if (entry->decoder->ConsumeFrame(fw, fh, rgba)) {
        entry->state.textureId = ResolveImageAtlas(world).RegisterOrUpdateRgbaTextureSlot(
            entry->state.textureId, fw, fh, std::move(rgba));
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool MediaVisualExtension::Close(VisualWorld& world, VisualNodeId id) {
    Entry* entry = FindEntry(id);
    if (!entry) {
        return false;
    }
    ReleaseEntryResources(*entry);
    entry->state.source.clear();
    entry->state.state = MediaState::Stopped;
    world.MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool MediaVisualExtension::Seek(VisualWorld& world, VisualNodeId id, double seconds) {
    Entry* entry = FindEntry(id);
    if (!entry || !entry->decoder) {
        return false;
    }
    if (!entry->decoder->Seek(seconds)) {
        return false;
    }
    entry->state.positionSeconds = entry->decoder->PositionSeconds();
    std::uint32_t fw = 0u, fh = 0u;
    std::vector<std::uint8_t> rgba;
    if (entry->decoder->ConsumeFrame(fw, fh, rgba)) {
        entry->state.textureId = ResolveImageAtlas(world).RegisterOrUpdateRgbaTextureSlot(
            entry->state.textureId, fw, fh, std::move(rgba));
        world.MarkDirty(id, VisualDirty_Visual);
    }
    RequestWake();
    return true;
}

void MediaVisualExtension::AddSearchDirectory(std::string_view dir) {
    if (dir.empty()) {
        return;
    }
    const std::string s(dir);
    if (std::find(searchDirs_.begin(), searchDirs_.end(), s) == searchDirs_.end()) {
        searchDirs_.push_back(s);
    }
}

void MediaVisualExtension::ClearSearchDirectories() noexcept {
    searchDirs_.clear();
}

const MediaElementState* MediaVisualExtension::GetState(VisualNodeId id) const noexcept {
    const Entry* entry = FindEntry(id);
    return entry ? &entry->state : nullptr;
}

bool MediaVisualExtension::RegisterHostBindings(
    BindingRegistry& bindings,
    VisualWorld& world,
    ExecutionDomainContext& domains) {
    FfiEnv env{bindings, world, domains};
    MediaVisualExtension* self = this;
    bool ok = true;

    ok &= BindMediaTyped(env, "Media_AttachElement", true, [self, &world](VisualNodeId id) {
        (void)self->AttachMediaRole(world, id);
    });
    ok &= BindMediaTyped(env, "Media_SetSource", false, [self, &world](VisualNodeId id, std::string_view uri) -> bool {
        return self->SetSource(world, id, uri);
    });
    ok &= BindMediaTyped(env, "Media_SetStretch", true, [self, &world](VisualNodeId id, int stretch) {
        (void)self->SetStretch(world, id, static_cast<Stretch>(stretch));
    });
    ok &= BindMediaTyped(env, "Media_SetLooping", true, [self, &world](VisualNodeId id, bool looping) {
        (void)self->SetLooping(world, id, looping);
    });
    ok &= BindMediaTyped(env, "Media_SetAutoPlay", true, [self, &world](VisualNodeId id, bool autoPlay) {
        (void)self->SetAutoPlay(world, id, autoPlay);
    });
    ok &= BindMediaTyped(env, "Media_SetVolume", true, [self, &world](VisualNodeId id, float volume) {
        (void)self->SetVolume(world, id, volume);
    });
    ok &= BindMediaTyped(env, "Media_SetMuted", true, [self, &world](VisualNodeId id, bool muted) {
        (void)self->SetMuted(world, id, muted);
    });
    ok &= BindMediaTyped(env, "Media_SetSpeedRatio", true, [self, &world](VisualNodeId id, float speed) {
        (void)self->SetSpeedRatio(world, id, speed);
    });
    ok &= BindMediaTyped(env, "Media_Play", true, [self, &world](VisualNodeId id) {
        (void)self->Play(world, id);
    });
    ok &= BindMediaTyped(env, "Media_Pause", true, [self, &world](VisualNodeId id) {
        (void)self->Pause(world, id);
    });
    ok &= BindMediaTyped(env, "Media_Stop", true, [self, &world](VisualNodeId id) {
        (void)self->Stop(world, id);
    });
    ok &= BindMediaTyped(env, "Media_Close", true, [self, &world](VisualNodeId id) {
        (void)self->Close(world, id);
    });
    ok &= BindMediaTyped(env, "Media_Seek", false, [self, &world](VisualNodeId id, float seconds) -> bool {
        return self->Seek(world, id, static_cast<double>(seconds));
    });
    ok &= BindMediaTyped(env, "Media_GetState", false, [self](VisualNodeId id) -> int {
        const auto* st = self->GetState(id);
        return st ? static_cast<int>(st->state) : 0;
    });
    ok &= BindMediaTyped(env, "Media_GetPosition", false, [self](VisualNodeId id) -> float {
        const auto* st = self->GetState(id);
        return st ? static_cast<float>(st->positionSeconds) : 0.0f;
    });
    ok &= BindMediaTyped(env, "Media_GetDuration", false, [self](VisualNodeId id) -> float {
        const auto* st = self->GetState(id);
        return st ? static_cast<float>(st->durationSeconds) : 0.0f;
    });
    ok &= BindMediaTyped(env, "Media_GetNaturalWidth", false, [self](VisualNodeId id) -> int {
        const auto* st = self->GetState(id);
        return st ? static_cast<int>(st->naturalWidth) : 0;
    });
    ok &= BindMediaTyped(env, "Media_GetNaturalHeight", false, [self](VisualNodeId id) -> int {
        const auto* st = self->GetState(id);
        return st ? static_cast<int>(st->naturalHeight) : 0;
    });
    ok &= BindMediaTyped(env, "Media_GetLastError", false, [self](VisualNodeId id) -> std::string {
        const auto* st = self->GetState(id);
        return st ? st->lastError : std::string{};
    });
    ok &= BindMediaTyped(env, "Media_HasActiveAudio", false, [self](VisualNodeId id) -> bool {
        const auto* st = self->GetState(id);
        return st ? st->hasAudio : false;
    });

    return ok;
}

void RegisterMediaExtension() {
    RegisterGlobalVisualExtensionFactory(kMediaExtensionId, []() -> std::unique_ptr<IVisualExtension> {
        return std::make_unique<MediaVisualExtension>();
    });
}

void UnregisterMediaExtension() {
    UnregisterGlobalVisualExtensionFactory(kMediaExtensionId);
}

MediaVisualExtension* EnsureMediaExtension(VisualWorld& world) {
    if (IVisualExtension* existing = world.FindExtension(kMediaExtensionId)) {
        return static_cast<MediaVisualExtension*>(existing);
    }
    auto ext = std::make_unique<MediaVisualExtension>();
    return static_cast<MediaVisualExtension*>(world.AddExtension(std::move(ext)));
}

MediaVisualExtension* GetMediaExtension(VisualWorld& world) noexcept {
    return static_cast<MediaVisualExtension*>(world.FindExtension(kMediaExtensionId));
}

const MediaVisualExtension* GetMediaExtension(const VisualWorld& world) noexcept {
    return static_cast<const MediaVisualExtension*>(world.FindExtension(kMediaExtensionId));
}

VisualNodeId CreateMediaElementNode(VisualWorld& world) {
    MediaVisualExtension* ext = EnsureMediaExtension(world);
    if (!ext) {
        return VisualNodeId{};
    }
    const VisualNodeId id = world.CreateNode(VisualKind::Box);
    if (!id.IsValid()) {
        return id;
    }
    (void)ext->AttachMediaRole(world, id);
    return id;
}

} // namespace aero::media

#endif // _WIN32
