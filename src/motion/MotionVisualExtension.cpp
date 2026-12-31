#include "aero/motion/MotionVisualExtension.hpp"

#include "MotionArtboardPlacement.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/MotionVectorHitTest.hpp"
#include "aero/motion/MotionVertexAnimation.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace aero::motion {
namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;

void ComputeViewboxScaleMotion(
    float availW,
    float availH,
    float contentW,
    float contentH,
    Stretch stretch,
    StretchDirection dir,
    float& outSx,
    float& outSy) noexcept {
    if (contentW <= 0.0f || contentH <= 0.0f) {
        outSx = 1.0f;
        outSy = 1.0f;
        return;
    }

    const bool infW = !std::isfinite(availW);
    const bool infH = !std::isfinite(availH);
    if (infW && infH) {
        outSx = 1.0f;
        outSy = 1.0f;
        return;
    }

    float sx = infW ? 1.0f : (std::max(0.0f, availW) / contentW);
    float sy = infH ? 1.0f : (std::max(0.0f, availH) / contentH);

    switch (stretch) {
        case Stretch::None:
            sx = 1.0f;
            sy = 1.0f;
            break;
        case Stretch::Fill:
            if (infW && !infH) {
                sx = sy;
            } else if (infH && !infW) {
                sy = sx;
            }
            break;
        case Stretch::Uniform: {
            if (infW) {
                sx = sy;
            } else if (infH) {
                sy = sx;
            }
            const float u = std::min(sx, sy);
            sx = u;
            sy = u;
            break;
        }
        case Stretch::UniformToFill: {
            if (infW) {
                sx = sy;
            } else if (infH) {
                sy = sx;
            }
            const float u = std::max(sx, sy);
            sx = u;
            sy = u;
            break;
        }
    }

    if (stretch != Stretch::None) {
        if (dir == StretchDirection::UpOnly) {
            sx = std::max(1.0f, sx);
            sy = std::max(1.0f, sy);
        } else if (dir == StretchDirection::DownOnly) {
            sx = std::min(1.0f, sx);
            sy = std::min(1.0f, sy);
        }
    }

    outSx = std::isfinite(sx) ? std::max(0.0f, sx) : 1.0f;
    outSy = std::isfinite(sy) ? std::max(0.0f, sy) : 1.0f;
}

[[nodiscard]] float ResolveStretchedExtentMotion(
    float naturalW,
    float naturalH,
    float availW,
    float availH,
    Stretch stretch,
    StretchDirection dir,
    Size& outSize) noexcept {
    if (naturalW <= 0.0f || naturalH <= 0.0f) {
        outSize = Size{0.0f, 0.0f};
        return 0.0f;
    }
    float sx = 1.0f;
    float sy = 1.0f;
    ComputeViewboxScaleMotion(availW, availH, naturalW, naturalH, stretch, dir, sx, sy);
    outSize = Size{naturalW * sx, naturalH * sy};
    return sx;
}

[[nodiscard]] Matrix2D ComputeMotionArtboardToWorldMatrix(
    const MotionVisualExtension& ext,
    const VisualWorld& world,
    const VisualNode& node) noexcept {
    const auto* rt = ext.RuntimeIfCreated();
    if (!rt || !ext.IsOwnedSceneNode(node) || node.extensionInstanceIndex == 0xFFFFFFFFu) {
        return node.layout.worldTransform;
    }
    float natW = 0.0f;
    float natH = 0.0f;
    if (!ext.GetMotionNaturalSize(world, node.id, natW, natH) || natW <= 0.0f || natH <= 0.0f) {
        return node.layout.worldTransform;
    }
    const Rect& lr = node.layout.layoutRect;
    const float rw = (lr.width > 1e-3f) ? lr.width : natW;
    const float rh = (lr.height > 1e-3f) ? lr.height : natH;
    const VisualMotionBinding* bind = ext.GetMotionBinding(node.id);
    const Stretch st = bind ? bind->stretch : Stretch::Uniform;
    float sx = rw / natW;
    float sy = rh / natH;
    float ox = lr.x;
    float oy = lr.y;
    if (st == Stretch::None) {
        sx = 1.0f;
        sy = 1.0f;
        ox = lr.x + (rw - natW) * 0.5f;
        oy = lr.y + (rh - natH) * 0.5f;
    } else if (st == Stretch::Uniform) {
        const float s = std::min(sx, sy);
        sx = s;
        sy = s;
        ox = lr.x + (rw - natW * s) * 0.5f;
        oy = lr.y + (rh - natH * s) * 0.5f;
    } else if (st == Stretch::UniformToFill) {
        const float s = std::max(sx, sy);
        sx = s;
        sy = s;
        ox = lr.x + (rw - natW * s) * 0.5f;
        oy = lr.y + (rh - natH * s) * 0.5f;
    }
    const Matrix2D abToNode{sx, 0.0f, 0.0f, sy, ox, oy};
    return Matrix2D::Multiply(node.layout.worldTransform, abToNode);
}

// ============================================================================
// Compile-time Zero-RTTI Typed FFI Helpers (local to Aero.UI.Motion plugin)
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

[[nodiscard]] std::int64_t ArgInt(ValueSpan args, std::size_t idx, std::int64_t def = 0) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    std::int64_t iv = 0;
    if (args[idx].tryGetInt64(iv)) {
        return iv;
    }
    EnumValue ev{};
    if (args[idx].tryGetEnum(ev)) {
        return ev.value;
    }
    float fv = 0.0f;
    if (args[idx].tryGetFloat(fv)) {
        return static_cast<std::int64_t>(fv);
    }
    return def;
}

[[nodiscard]] std::uint32_t ArgUInt(ValueSpan args, std::size_t idx, std::uint32_t def = 0u) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    if (const auto* uv = std::get_if<rs_rt::UIntValue>(&args[idx])) {
        return uv->value;
    }
    return static_cast<std::uint32_t>(ArgInt(args, idx, static_cast<std::int64_t>(def)));
}

[[nodiscard]] bool ArgBool(ValueSpan args, std::size_t idx, bool def = false) noexcept {
    if (idx >= args.size()) {
        return def;
    }
    bool bv = false;
    if (args[idx].tryGetBool(bv)) {
        return bv;
    }
    return ArgInt(args, idx, def ? 1 : 0) != 0;
}

[[nodiscard]] std::string_view ArgStringView(
    const ExecutionDomainContext& domains,
    ValueSpan args,
    std::size_t idx) {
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

[[nodiscard]] ObjectRef ArgObject(ValueSpan args, std::size_t idx) noexcept {
    if (idx >= args.size()) {
        return ObjectRef{};
    }
    if (const auto* ov = std::get_if<ObjectRef>(&args[idx])) {
        if (ov->valid() && ov->kind == ObjectKind::Record) {
            return *ov;
        }
    }
    return ObjectRef{};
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
    } else if constexpr (std::is_same_v<Decayed, bool>) {
        return ArgBool(args, idx, false);
    } else if constexpr (std::is_same_v<Decayed, std::uint32_t>) {
        return ArgUInt(args, idx, 0u);
    } else if constexpr (std::is_same_v<Decayed, std::int64_t>) {
        return ArgInt(args, idx, 0);
    } else if constexpr (std::is_same_v<Decayed, std::int32_t> || std::is_same_v<Decayed, int>) {
        return static_cast<Decayed>(ArgInt(args, idx, 0));
    } else if constexpr (std::is_same_v<Decayed, std::int8_t>) {
        return static_cast<std::int8_t>(ArgInt(args, idx, 0));
    } else if constexpr (std::is_enum_v<Decayed>) {
        return static_cast<Decayed>(ArgInt(args, idx, 0));
    } else if constexpr (std::is_same_v<Decayed, std::string_view>) {
        return ArgStringView(env.domains, args, idx);
    } else if constexpr (std::is_same_v<Decayed, ObjectRef>) {
        return ArgObject(args, idx);
    } else {
        static_assert(!sizeof(Decayed), "Unsupported Motion FFI parameter type");
    }
}

template <typename Ret>
[[nodiscard]] UnifiedValue PackFfiReturn(Ret&& ret) {
    using Decayed = std::remove_cv_t<std::remove_reference_t<Ret>>;
    if constexpr (std::is_same_v<Decayed, UnifiedValue>) {
        return std::forward<Ret>(ret);
    } else if constexpr (std::is_same_v<Decayed, float>) {
        return UnifiedValue{FloatValue{ret}};
    } else if constexpr (std::is_same_v<Decayed, std::uint32_t>) {
        return UnifiedValue{rs_rt::UIntValue{ret}};
    } else if constexpr (std::is_same_v<Decayed, bool>) {
        return UnifiedValue{ret};
    } else if constexpr (std::is_same_v<Decayed, std::int64_t>) {
        return UnifiedValue{ret};
    } else if constexpr (std::is_same_v<Decayed, std::int32_t> || std::is_same_v<Decayed, int>) {
        return UnifiedValue{static_cast<std::int64_t>(ret)};
    } else if constexpr (std::is_same_v<Decayed, std::string>) {
        return UnifiedValue{StringValue{std::forward<Ret>(ret)}};
    } else if constexpr (std::is_same_v<Decayed, ObjectRef>) {
        return (ret.valid() && ret.kind == ObjectKind::Record)
            ? UnifiedValue{ret}
            : UnifiedValue{NullObject{}};
    } else {
        static_assert(!sizeof(Decayed), "Unsupported Motion FFI return type");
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

template <typename Fn>
bool RegisterMotionFn(BindingRegistry& bindings, const char* shortName, bool includeVoidTrampoline, Fn&& fn) {
    const std::string bare(shortName);
    const std::string canonicalMotion = "Aero.UI.Motion.Native::" + bare;
    const std::string canonicalCore = "Aero.Native::" + bare;
    bool ok = bindings.bind(canonicalMotion, fn, rs_rt::BindingDeterminism::NonDeterministic);
    ok &= bindings.bind(canonicalCore, fn, rs_rt::BindingDeterminism::NonDeterministic);
    if (includeVoidTrampoline) {
        ok &= bindings.bind("Aero.UI.Motion.Native::__rs_native_" + bare, fn, rs_rt::BindingDeterminism::NonDeterministic);
        ok &= bindings.bind("Aero.Native::__rs_native_" + bare, fn, rs_rt::BindingDeterminism::NonDeterministic);
        ok &= bindings.bind("__rs_native_" + bare, fn, rs_rt::BindingDeterminism::NonDeterministic);
    }
    ok &= bindings.bind(bare, std::forward<Fn>(fn), rs_rt::BindingDeterminism::NonDeterministic);
    return ok;
}

template <typename Callable, typename Tuple, std::size_t... Is>
std::optional<UnifiedValue> InvokeTypedCallableImpl(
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
bool BindMotionTyped(const FfiEnv& env, const char* shortName, Callable&& callable) {
    using Traits = CallableTraits<Callable>;
    using Ret = typename Traits::ReturnType;
    using Tuple = typename Traits::ArgsTuple;
    VisualWorld* worldPtr = &env.world;
    ExecutionDomainContext* domainsPtr = &env.domains;
    BindingRegistry* regPtr = &env.bindings;
    return RegisterMotionFn(
        env.bindings,
        shortName,
        std::is_void_v<Ret>,
        [worldPtr, domainsPtr, regPtr, fn = std::forward<Callable>(callable)](
            const rs_bc::FunctionReference&,
            ValueSpan args,
            RuntimeError&) mutable -> std::optional<UnifiedValue> {
            const FfiEnv callEnv{*regPtr, *worldPtr, *domainsPtr};
            return InvokeTypedCallableImpl<decltype(fn), Tuple>(
                callEnv, fn, args, std::make_index_sequence<std::tuple_size_v<Tuple>>{});
        });
}

} // namespace

// ============================================================================
// MotionVisualExtension — IVisualExtension Implementation
// ============================================================================

void MotionVisualExtension::OnNodeDestroyed(VisualWorld& world, VisualNode& node) noexcept {
    (void)world;
    if (motionRuntime_ &&
        IsOwnedSceneNode(node) &&
        node.extensionInstanceIndex != 0xFFFFFFFFu &&
        node.extensionInstanceGen != 0u) {
        motionInstanceToNode_.erase(node.extensionInstanceIndex);
        motionRuntime_->DestroyInstanceDeferred(
            MotionInstanceHandle{node.extensionInstanceIndex, node.extensionInstanceGen});
    }
    if (const auto it = motionBindings_.find(node.id.index);
        it != motionBindings_.end() && it->second.generation == node.id.generation) {
        motionBindings_.erase(it);
    }
    if (const auto it = motionStageCameras_.find(node.id.index);
        it != motionStageCameras_.end() && it->second.generation == node.id.generation) {
        motionStageCameras_.erase(it);
    }
    if (const auto it = stageLayerParallax_.find(node.id.index);
        it != stageLayerParallax_.end() && it->second.generation == node.id.generation) {
        stageLayerParallax_.erase(it);
    }
    for (auto& kv : pointerStates_) {
        if (kv.second.hoveredMotion == node.id) {
            kv.second.hoveredMotion = VisualNodeId{};
            kv.second.hoveredMotionShape = 0xFFFFFFFFu;
        }
        if (kv.second.pressedMotion == node.id) {
            kv.second.pressedMotion = VisualNodeId{};
            kv.second.pressedMotionShape = 0xFFFFFFFFu;
        }
    }
}

void MotionVisualExtension::OnWorldCleared(VisualWorld& world) noexcept {
    (void)world;
    motionRuntime_.reset();
    motionBindings_.clear();
    motionInstanceToNode_.clear();
    motionDocCache_.clear();
    motionStageCameras_.clear();
    stageLayerParallax_.clear();
    pendingMotionEvents_.clear();
    consumedMotionEvents_.clear();
    lastMotionOverlapHits_.clear();
    pointerStates_.clear();
}

bool MotionVisualExtension::HandlesMeasure(const VisualWorld& world, const VisualNode& node) const noexcept {
    (void)world;
    return IsOwnedSceneNode(node);
}

Size MotionVisualExtension::MeasureNode(
    const VisualWorld& world,
    const VisualNode& node,
    float innerAvailW,
    float innerAvailH) const {
    float natW = 0.0f;
    float natH = 0.0f;
    if (!GetMotionNaturalSize(world, node.id, natW, natH)) {
        return Size{0.0f, 0.0f};
    }
    const VisualMotionBinding* bind = GetMotionBinding(node.id);
    const Stretch stretch = bind ? bind->stretch : Stretch::Uniform;
    const StretchDirection stretchDir = bind ? bind->stretchDir : StretchDirection::Both;
    Size out{};
    (void)ResolveStretchedExtentMotion(
        natW,
        natH,
        innerAvailW,
        innerAvailH,
        stretch,
        stretchDir,
        out);
    return out;
}

Matrix2D MotionVisualExtension::GetChildTransformOverride(
    const VisualWorld& world,
    const VisualNode& parent,
    VisualNodeId childId) const noexcept {
    if (!IsOwnedStageNode(parent)) {
        return Matrix2D::Identity();
    }
    const auto [px, py] = GetStageLayerParallax(childId);
    return ComputeStageCameraMatrix(world, parent.id, px, py);
}

bool MotionVisualExtension::HandlesRender(const VisualWorld& world, const VisualNode& node) const noexcept {
    (void)world;
    return IsOwnedSceneNode(node);
}

std::size_t MotionVisualExtension::EmitRenderNodes(
    PagedRenderTree& outTree,
    const VisualWorld& world,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend) const {
    return EmitMotionSceneVisual(
        outTree,
        *this,
        world,
        node,
        rect,
        effOpacity,
        world2D,
        world3D,
        has3D,
        blend);
}

bool MotionVisualExtension::HandlesHitTest(const VisualWorld& world, const VisualNode& node) const noexcept {
    (void)world;
    return IsOwnedSceneNode(node);
}

bool MotionVisualExtension::HitTestNode(
    const VisualWorld& world,
    const VisualNode& node,
    Point viewportPoint,
    Point localPt) const {
    if (!motionRuntime_ ||
        !IsOwnedSceneNode(node) ||
        node.extensionInstanceIndex == 0xFFFFFFFFu ||
        node.extensionInstanceGen == 0u) {
        return false;
    }
    const MotionInstanceHandle mh{node.extensionInstanceIndex, node.extensionInstanceGen};
    const MotionDocumentView* doc = motionRuntime_->GetDocumentView(mh);
    const std::uint32_t abIdx = motionRuntime_->GetArtboardIndex(mh);
    if (!doc || abIdx >= doc->artboards.size()) {
        return false;
    }
    const MotionArtboardDef& ab = doc->artboards[abIdx];
    if (ab.width <= 0.0f || ab.height <= 0.0f) {
        return false;
    }
    const VisualMotionBinding* bind = GetMotionBinding(node.id);
    const Stretch stretch = bind ? bind->stretch : Stretch::Uniform;
    const StretchDirection stretchDir = bind ? bind->stretchDir : StretchDirection::Both;
    const Rect localBox{0.0f, 0.0f, node.layout.layoutRect.width, node.layout.layoutRect.height};
    const ImageStretchPlacement place = ComputeImageStretchPlacement(
        localBox, ab.width, ab.height, stretch, stretchDir);
    if (!place.valid ||
        localPt.x < place.destRect.x ||
        localPt.y < place.destRect.y ||
        localPt.x > place.destRect.x + place.destRect.width ||
        localPt.y > place.destRect.y + place.destRect.height ||
        place.destRect.width <= 1e-4f ||
        place.destRect.height <= 1e-4f) {
        return false;
    }
    const float spanU = std::max(1e-5f, place.u1 - place.u0);
    const float spanV = std::max(1e-5f, place.v1 - place.v0);
    const float virtualW = place.destRect.width / spanU;
    const float virtualH = place.destRect.height / spanV;
    const float vx = place.destRect.x - place.u0 * virtualW;
    const float vy = place.destRect.y - place.v0 * virtualH;
    const float ax = (localPt.x - vx) * (ab.width / std::max(1e-4f, virtualW));
    const float ay = (localPt.y - vy) * (ab.height / std::max(1e-4f, virtualH));
    // The coarse artboard test preserves generic MotionScene hit behavior,
    // but a live nested listener may be outside every root artboard shape.
    if (!motionRuntime_->HitTestArtboardPoint(mh, ax, ay) &&
        PickMotionListenerTarget(world, node.id, viewportPoint) == kMotionInvalidIndex) {
        return false;
    }
    return true;
}

void MotionVisualExtension::OnPointerRoute(
    VisualWorld& world,
    VisualNodeId hitNode,
    Point viewportPoint,
    std::uint8_t eventType,
    std::uint32_t pointerId) {
    PointerHoverState& slot = pointerStates_[pointerId];
    if (slot.hoveredMotion.IsValid() && !world.IsAlive(slot.hoveredMotion)) {
        slot.hoveredMotion = VisualNodeId{};
        slot.hoveredMotionShape = 0xFFFFFFFFu;
    }
    if (slot.pressedMotion.IsValid() && !world.IsAlive(slot.pressedMotion)) {
        slot.pressedMotion = VisualNodeId{};
        slot.pressedMotionShape = 0xFFFFFFFFu;
    }

    VisualNodeId owner = hitNode;
    std::uint32_t shape = 0xFFFFFFFFu;
    for (std::size_t hops = 0u; owner.IsValid() && hops <= world.LiveNodeCount(); ++hops) {
        const VisualNode* node = world.GetNode(owner);
        if (!node) {
            break;
        }
        if (IsOwnedSceneNode(*node) && node->extensionInstanceIndex != 0xFFFFFFFFu) {
            shape = PickMotionListenerTarget(world, owner, viewportPoint);
            break;
        }
        owner = node->parent;
    }
    if (shape == 0xFFFFFFFFu) {
        owner = VisualNodeId{};
    }
    if (owner != slot.hoveredMotion || shape != slot.hoveredMotionShape) {
        DispatchMotionListener(world, slot.hoveredMotion, slot.hoveredMotionShape, 1u);
        slot.hoveredMotion = owner;
        slot.hoveredMotionShape = shape;
        DispatchMotionListener(world, owner, shape, 0u);
    }
    if (eventType == 4u) {
        DispatchMotionListener(world, owner, shape, 4u);
    }
    if (eventType == 2u) {
        // Pair press/release on the same placement even if hover moves away.
        if (slot.pressedMotion.IsValid()) {
            DispatchMotionListener(world, slot.pressedMotion, slot.pressedMotionShape, 3u);
        }
        slot.pressedMotion = owner;
        slot.pressedMotionShape = shape;
        DispatchMotionListener(world, owner, shape, 2u);
    }
    if (eventType == 3u) {
        const VisualNodeId pressed = slot.pressedMotion;
        const std::uint32_t pressedShape = slot.pressedMotionShape;
        slot.pressedMotion = VisualNodeId{};
        slot.pressedMotionShape = 0xFFFFFFFFu;
        if (pressed.IsValid()) {
            DispatchMotionListener(world, pressed, pressedShape, 3u);
            if (owner == pressed && shape == pressedShape) {
                DispatchMotionListener(world, pressed, pressedShape, 5u);
            }
        }
        if (pointerId != 0u) {
            DispatchMotionListener(world, owner, shape, 1u);
            slot.hoveredMotion = VisualNodeId{};
            slot.hoveredMotionShape = 0xFFFFFFFFu;
        }
    }
}

void MotionVisualExtension::OnPointerCancel(VisualWorld& world, std::uint32_t pointerId) {
    const auto it = pointerStates_.find(pointerId);
    if (it == pointerStates_.end()) {
        return;
    }
    PointerHoverState& slot = it->second;
    DispatchMotionListener(world, slot.hoveredMotion, slot.hoveredMotionShape, 1u);
    // Loss of capture releases the authored press but is never a click.
    if (slot.pressedMotion.IsValid()) {
        DispatchMotionListener(world, slot.pressedMotion, slot.pressedMotionShape, 3u);
    }
    slot = PointerHoverState{};
}

bool MotionVisualExtension::HasPressedCapture(const VisualWorld& world, std::uint32_t pointerId) const noexcept {
    const auto it = pointerStates_.find(pointerId);
    if (it == pointerStates_.end()) {
        return false;
    }
    return it->second.pressedMotion.IsValid() && world.IsAlive(it->second.pressedMotion);
}

void MotionVisualExtension::SetWakeCallback(void (*wakeFn)(void*) noexcept, void* userData) noexcept {
    wakeFn_ = wakeFn;
    wakeUserData_ = userData;
    if (motionRuntime_) {
        if (wakeFn_) {
            motionRuntime_->SetWakeHostCallback([fn = wakeFn_, ud = wakeUserData_]() {
                if (fn) {
                    fn(ud);
                }
            });
        } else {
            motionRuntime_->SetWakeHostCallback({});
        }
    }
}

bool MotionVisualExtension::Step(VisualWorld& world, float dtSeconds, bool& outRequestScriptSync) {
    outRequestScriptSync = false;
    if (!motionRuntime_) {
        return false;
    }
    bool stepped = false;
    const float clampedDt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f) ? dtSeconds : 0.0f;
    if (motionRuntime_->HasActiveMotion()) {
        stepped = motionRuntime_->StepDeterministic(clampedDt, nullptr);
        if (stepped) {
            (void)MarkMotionNodesVisualDirty(world);
        }
        if (PumpMotionEvents(world) > 0u) {
            outRequestScriptSync = true;
        }
    }
    motionRuntime_->FlushDeferredDestroys();
    return stepped;
}

bool MotionVisualExtension::HasActiveWork(const VisualWorld& world) const noexcept {
    (void)world;
    return motionRuntime_ != nullptr && motionRuntime_->HasActiveMotion();
}

UnifiedMotionRuntime& MotionVisualExtension::Runtime() {
    if (!motionRuntime_) {
        motionRuntime_ = std::make_unique<UnifiedMotionRuntime>();
        if (wakeFn_) {
            motionRuntime_->SetWakeHostCallback([fn = wakeFn_, ud = wakeUserData_]() {
                if (fn) {
                    fn(ud);
                }
            });
        }
    }
    return *motionRuntime_;
}

bool MotionVisualExtension::AttachSceneRole(VisualWorld& world, VisualNodeId id) noexcept {
    VisualNode* node = world.GetNode(id);
    if (!node) {
        return false;
    }
    if (!IsOwnedSceneNode(*node)) {
        if (IsOwnedStageNode(*node)) {
            motionStageCameras_.erase(id.index);
        }
        node->extensionOwnerTag = OwnerTag();
        node->extensionRole = kMotionRoleScene;
        world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    }
    return true;
}

bool MotionVisualExtension::AttachStageRole(VisualWorld& world, VisualNodeId id) noexcept {
    VisualNode* node = world.GetNode(id);
    if (!node) {
        return false;
    }
    if (!IsOwnedStageNode(*node)) {
        if (motionRuntime_ &&
            IsOwnedSceneNode(*node) &&
            node->extensionInstanceIndex != 0xFFFFFFFFu &&
            node->extensionInstanceGen != 0u) {
            motionInstanceToNode_.erase(node->extensionInstanceIndex);
            motionRuntime_->DestroyInstanceDeferred(
                MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen});
            node->extensionInstanceIndex = 0xFFFFFFFFu;
            node->extensionInstanceGen = 0u;
            motionBindings_.erase(id.index);
        }
        node->extensionOwnerTag = OwnerTag();
        node->extensionRole = kMotionRoleStage;
        world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    }
    return true;
}

std::shared_ptr<const MotionDocumentOwner> MotionVisualExtension::ResolveMotionDocument(
    const VisualWorld& world,
    std::string_view assetPath) {
    if (assetPath.empty()) {
        return nullptr;
    }
    // Runtime exclusively consumes zero-copy .amob; map legacy .riv references to companion .amob.
    std::string key(assetPath);
    if (key.size() >= 4u) {
        const std::size_t n = key.size();
        const bool isRiv =
            key[n - 4u] == '.' &&
            (key[n - 3u] == 'r' || key[n - 3u] == 'R') &&
            (key[n - 2u] == 'i' || key[n - 2u] == 'I') &&
            (key[n - 1u] == 'v' || key[n - 1u] == 'V');
        if (isRiv) {
            key.replace(n - 4u, 4u, ".amob");
        }
    }
    if (const auto it = motionDocCache_.find(key); it != motionDocCache_.end()) {
        return it->second;
    }

    std::vector<std::uint8_t> rawBytes;
    const std::uint8_t* dataPtr = nullptr;
    std::size_t dataSize = 0u;
    const UIResourceStore* store = world.ResourceStore();

    if (store != nullptr) {
        if (const IStreamProvider* sp = store->StreamProvider()) {
            if (auto stream = const_cast<IStreamProvider*>(sp)->OpenRead(key)) {
                const std::size_t sz = static_cast<std::size_t>(stream->Size());
                if (sz > 4u && sz <= 64u * 1024u * 1024u) {
                    if (const std::uint8_t* zc = stream->TryDataView()) {
                        dataPtr = zc;
                        dataSize = sz;
                    } else {
                        rawBytes.resize(sz);
                        if (stream->Read(rawBytes.data(), sz) == sz) {
                            dataPtr = rawBytes.data();
                            dataSize = sz;
                        }
                    }
                }
            }
        }
    }

    if (!dataPtr || dataSize == 0u) {
        auto tryReadFile = [&](const std::filesystem::path& p) -> bool {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec)) {
                return false;
            }
            std::ifstream ifs(p, std::ios::binary | std::ios::ate);
            if (!ifs) {
                return false;
            }
            const std::streamoff sz = ifs.tellg();
            if (sz <= 4 || sz > 64 * 1024 * 1024) {
                return false;
            }
            rawBytes.resize(static_cast<std::size_t>(sz));
            ifs.seekg(0, std::ios::beg);
            if (!ifs.read(reinterpret_cast<char*>(rawBytes.data()), sz)) {
                rawBytes.clear();
                return false;
            }
            dataPtr = rawBytes.data();
            dataSize = rawBytes.size();
            return true;
        };

        const std::filesystem::path directPath(key);
        bool loaded = tryReadFile(directPath);
        if (!loaded && store != nullptr) {
            const auto dirs = store->AssetSearchDirectoriesSnapshot();
            for (const std::string& dir : dirs) {
                if (tryReadFile(std::filesystem::path(dir) / directPath)) {
                    loaded = true;
                    break;
                }
            }
        }
        (void)loaded;
    }

    if (!dataPtr || dataSize < 4u) {
        return nullptr;
    }

    auto owner = std::make_shared<MotionDocumentOwner>();
    std::uint32_t magic = 0u;
    std::memcpy(&magic, dataPtr, sizeof(magic));

    bool ok = false;
    if (magic == kAmobMagic) {
        ok = DecodeAmobOwned(dataPtr, dataSize, *owner, nullptr);
    }
    if (!ok || !owner->Valid()) {
        return nullptr;
    }
    motionDocCache_[key] = owner;
    return owner;
}

bool MotionVisualExtension::SetMotionDocument(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !doc || !doc->Valid()) {
        return false;
    }

    const MotionDocumentView& v = doc->View();
    if (v.artboards.empty()) {
        return false;
    }

    std::uint32_t abIdx = 0u;
    if (!artboardName.empty()) {
        const std::uint64_t wantHash = HashMotionName64(artboardName);
        for (std::uint32_t i = 0u; i < v.artboards.size(); ++i) {
            if (v.artboards[i].name.nameHash64 == wantHash &&
                v.ResolveString(v.artboards[i].name) == artboardName) {
                abIdx = i;
                break;
            }
        }
    }

    const MotionArtboardDef& ab = v.artboards[abIdx];
    std::uint32_t smIdx = ab.defaultStateMachineIdx;
    if (!stateMachineName.empty()) {
        const std::uint64_t wantSmHash = HashMotionName64(stateMachineName);
        const std::uint32_t smBegin = ab.stateMachinesRange.offset;
        const std::uint32_t smEnd = std::min<std::uint32_t>(
            smBegin + ab.stateMachinesRange.count,
            static_cast<std::uint32_t>(v.stateMachines.size()));
        for (std::uint32_t i = smBegin; i < smEnd; ++i) {
            if (v.stateMachines[i].name.nameHash64 == wantSmHash &&
                v.ResolveString(v.stateMachines[i].name) == stateMachineName) {
                smIdx = i;
                break;
            }
        }
    }

    if (!SetMotionDocumentByIndex(world, id, std::move(doc), abIdx, smIdx)) {
        return false;
    }
    BindingEntry& entry = motionBindings_[id.index];
    entry.generation = id.generation;
    entry.binding.artboardName = std::string(artboardName);
    entry.binding.stateMachineName = std::string(stateMachineName);
    return true;
}

bool MotionVisualExtension::SetMotionDocumentByIndex(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::uint32_t artboardIndex,
    std::uint32_t stateMachineIndex) {
    VisualNode* node = world.GetNode(id);
    if (!node || !doc || !doc->Valid()) {
        return false;
    }
    const auto& v = doc->View();
    if (artboardIndex >= v.artboards.size()) {
        return false;
    }
    const auto& board = v.artboards[artboardIndex];
    if (stateMachineIndex != kMotionInvalidIndex &&
        (stateMachineIndex >= v.stateMachines.size() ||
         stateMachineIndex < board.stateMachinesRange.offset ||
         stateMachineIndex - board.stateMachinesRange.offset >= board.stateMachinesRange.count)) {
        return false;
    }
    const std::string artboardName(v.ResolveString(board.name));
    const std::string stateMachineName = stateMachineIndex < v.stateMachines.size()
        ? std::string(v.ResolveString(v.stateMachines[stateMachineIndex].name))
        : std::string{};
    auto& rt = Runtime();
    const MotionInstanceHandle h = rt.CreateInstance(std::move(doc), artboardIndex, stateMachineIndex);
    if (!h.IsValid()) {
        return false;
    }
    if (IsOwnedSceneNode(*node) &&
        node->extensionInstanceIndex != 0xFFFFFFFFu &&
        node->extensionInstanceGen != 0u) {
        motionInstanceToNode_.erase(node->extensionInstanceIndex);
        rt.DestroyInstanceDeferred(
            MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen});
    } else if (IsOwnedStageNode(*node)) {
        motionStageCameras_.erase(id.index);
    }
    node->extensionOwnerTag = OwnerTag();
    node->extensionRole = kMotionRoleScene;
    node->extensionInstanceIndex = h.index;
    node->extensionInstanceGen = h.generation;
    motionInstanceToNode_[h.index] = id;

    BindingEntry& entry = motionBindings_[id.index];
    if (entry.generation != id.generation) {
        entry.binding = VisualMotionBinding{};
        entry.generation = id.generation;
    }
    entry.binding.artboardName = artboardName;
    entry.binding.stateMachineName = stateMachineName;

    world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool MotionVisualExtension::SetMotionSource(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view assetPath,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    VisualNode* node = world.GetNode(id);
    if (!node) {
        return false;
    }
    auto doc = ResolveMotionDocument(world, assetPath);
    if (!doc) {
        return false;
    }
    if (!SetMotionDocument(world, id, std::move(doc), artboardName, stateMachineName)) {
        return false;
    }
    BindingEntry& entry = motionBindings_[id.index];
    entry.generation = id.generation;
    entry.binding.source = std::string(assetPath);
    return true;
}

bool MotionVisualExtension::SetMotionStretch(
    VisualWorld& world,
    VisualNodeId id,
    Stretch stretch,
    StretchDirection dir,
    std::uint32_t tintRgba) {
    VisualNode* node = world.GetNode(id);
    if (!node) {
        return false;
    }
    BindingEntry& entry = motionBindings_[id.index];
    if (entry.generation != id.generation) {
        entry.binding = VisualMotionBinding{};
        entry.generation = id.generation;
    }
    entry.binding.stretch = stretch;
    entry.binding.stretchDir = dir;
    entry.binding.tintRgba = tintRgba;
    world.MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool MotionVisualExtension::SetMotionBool(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view inputName,
    bool value) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    if (!motionRuntime_->SetInputBoolByName(h, inputName, value)) {
        return false;
    }
    world.MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool MotionVisualExtension::SetMotionNumber(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view inputName,
    float value) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    if (!motionRuntime_->SetInputFloatByName(h, inputName, value)) {
        return false;
    }
    world.MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool MotionVisualExtension::FireMotionTrigger(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view triggerName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    if (!motionRuntime_->FireTriggerByName(h, triggerName)) {
        return false;
    }
    world.MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool MotionVisualExtension::PlayMotionClip(
    VisualWorld& world,
    VisualNodeId id,
    std::uint32_t clipIdx,
    float startTimeSec) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    if (!motionRuntime_->PlayClip(h, clipIdx, startTimeSec)) {
        return false;
    }
    world.MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool MotionVisualExtension::SetMotionPaused(VisualWorld& world, VisualNodeId id, bool paused) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    return motionRuntime_->SetPaused(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        paused);
}

bool MotionVisualExtension::SetMotionSpeed(VisualWorld& world, VisualNodeId id, float speed) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    return motionRuntime_->SetSpeed(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        speed);
}

bool MotionVisualExtension::SetMotionNodeTarget(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float x,
    float y) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->SetNodePositionOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName, x, y);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::SetMotionNodeRotation(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float rotDeg) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const float rotRad = rotDeg * kDegToRad;
    const bool ok = motionRuntime_->SetNodeRotationOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName, rotRad);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::SetMotionNodeScale(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float sx,
    float sy) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->SetNodeScaleOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName, sx, sy);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::SetMotionNodeOpacity(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float opacity) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->SetNodeOpacityOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName, opacity);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::ClearMotionNodeTarget(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodePositionOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::ClearMotionNodeRotation(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodeRotationOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::ClearMotionNodeScale(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodeScaleOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::ClearMotionNodeOpacity(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodeOpacityOverrideByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::ClearMotionNodeOverrides(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName) {
    VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodeOverridesByName(
        MotionInstanceHandle{node->extensionInstanceIndex, node->extensionInstanceGen},
        nodeName);
    if (ok) {
        world.MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool MotionVisualExtension::GetMotionNaturalSize(
    const VisualWorld& world,
    VisualNodeId id,
    float& outWidth,
    float& outHeight) const noexcept {
    outWidth = 0.0f;
    outHeight = 0.0f;
    const VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    const MotionDocumentView* doc = motionRuntime_->GetDocumentView(h);
    const std::uint32_t abIdx = motionRuntime_->GetArtboardIndex(h);
    if (!doc || abIdx >= doc->artboards.size()) {
        return false;
    }
    outWidth = doc->artboards[abIdx].width;
    outHeight = doc->artboards[abIdx].height;
    return outWidth > 0.0f && outHeight > 0.0f;
}

bool MotionVisualExtension::GetMotionNodeTransform(
    const VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float& outX,
    float& outY,
    float& outRotRad,
    float& outSx,
    float& outSy) const noexcept {
    const VisualNode* node = world.GetNode(id);
    if (!node || !motionRuntime_ ||
        !IsOwnedSceneNode(*node) ||
        node->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const MotionInstanceHandle h{node->extensionInstanceIndex, node->extensionInstanceGen};
    std::uint32_t localIdx = kMotionInvalidIndex;
    if (!motionRuntime_->GetNodeIndexByName(h, nodeName, localIdx)) {
        return false;
    }
    return motionRuntime_->GetEvaluatedWorldTransform(h, localIdx, outX, outY, outRotRad, outSx, outSy);
}

const VisualMotionBinding* MotionVisualExtension::GetMotionBinding(VisualNodeId id) const noexcept {
    if (!id.IsValid()) {
        return nullptr;
    }
    const auto it = motionBindings_.find(id.index);
    return (it != motionBindings_.end() && it->second.generation == id.generation)
        ? &it->second.binding
        : nullptr;
}

std::size_t MotionVisualExtension::PumpMotionEvents(VisualWorld& world) {
    if (!motionRuntime_) {
        return 0u;
    }
    const std::size_t cnt = motionRuntime_->EventCount();
    if (cnt == 0u) {
        return 0u;
    }
    const MotionFiredEvent* evs = motionRuntime_->EventsData();
    std::size_t pumped = 0u;
    for (std::size_t i = 0u; i < cnt; ++i) {
        const MotionFiredEvent& src = evs[i];
        VisualMotionEvent out{};
        if (const auto it = motionInstanceToNode_.find(src.source.index); it != motionInstanceToNode_.end()) {
            const VisualNode* n = world.GetNode(it->second);
            if (n && IsOwnedSceneNode(*n) &&
                n->extensionInstanceIndex == src.source.index &&
                n->extensionInstanceGen == src.source.generation) {
                out.nodeId = it->second;
            }
        }
        out.eventId = src.eventId;
        out.intArg = src.intArg;
        out.floatArg = src.floatArg;
        out.name = std::string(motionRuntime_->ResolveEventString(src.source, src.name));
        out.stringArg = std::string(motionRuntime_->ResolveEventString(src.source, src.stringArg));
        if (motionEventCallback_) {
            motionEventCallback_(out);
        }
        pendingMotionEvents_.push_back(std::move(out));
        ++pumped;
    }
    motionRuntime_->ClearEvents();
    return pumped;
}

std::size_t MotionVisualExtension::MarkMotionNodesVisualDirty(VisualWorld& world) {
    if (!motionRuntime_ || motionInstanceToNode_.empty()) {
        return 0u;
    }
    std::size_t marked = 0u;
    for (const auto& kv : motionInstanceToNode_) {
        const VisualNode* n = world.GetNode(kv.second);
        if (!n || !n->alive || !IsOwnedSceneNode(*n) || n->extensionInstanceIndex == 0xFFFFFFFFu) {
            continue;
        }
        world.MarkDirty(kv.second, VisualDirty_Visual);
        ++marked;
    }
    return marked;
}

std::size_t MotionVisualExtension::BeginConsumeMotionEvents() {
    consumedMotionEvents_.clear();
    if (!pendingMotionEvents_.empty()) {
        consumedMotionEvents_.swap(pendingMotionEvents_);
    }
    return consumedMotionEvents_.size();
}

const VisualMotionEvent* MotionVisualExtension::GetConsumedMotionEvent(std::size_t idx) const noexcept {
    return (idx < consumedMotionEvents_.size()) ? &consumedMotionEvents_[idx] : nullptr;
}

ObjectRef MotionVisualExtension::GetConsumedMotionEventOwner(const VisualWorld& world, std::size_t idx) const noexcept {
    if (idx >= consumedMotionEvents_.size()) {
        return ObjectRef{};
    }
    const VisualNode* node = world.GetNode(consumedMotionEvents_[idx].nodeId);
    return (node && node->hasScriptOwner) ? node->scriptOwner : ObjectRef{};
}

bool MotionVisualExtension::SetStageCamera(
    VisualWorld& world,
    VisualNodeId stageId,
    float camX,
    float camY,
    float zoom,
    float rotDeg) {
    if (!AttachStageRole(world, stageId)) {
        return false;
    }
    StageCameraEntry& entry = motionStageCameras_[stageId.index];
    if (entry.generation != stageId.generation) {
        entry.camera = VisualMotionStageCamera{};
        entry.generation = stageId.generation;
    }
    VisualMotionStageCamera& cam = entry.camera;
    const float safeX = std::isfinite(camX) ? camX : 0.0f;
    const float safeY = std::isfinite(camY) ? camY : 0.0f;
    const float safeZoom = (std::isfinite(zoom) && zoom > 1e-3f) ? std::clamp(zoom, 0.01f, 64.0f) : 1.0f;
    const float safeRot = std::isfinite(rotDeg) ? rotDeg : 0.0f;
    if (std::fabs(cam.cameraX - safeX) <= 1e-6f &&
        std::fabs(cam.cameraY - safeY) <= 1e-6f &&
        std::fabs(cam.zoom - safeZoom) <= 1e-6f &&
        std::fabs(cam.rotationDeg - safeRot) <= 1e-6f) {
        return true;
    }
    cam.cameraX = safeX;
    cam.cameraY = safeY;
    cam.zoom = safeZoom;
    cam.rotationDeg = safeRot;
    world.MarkDirty(stageId, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool MotionVisualExtension::SetStageLayerParallax(
    VisualWorld& world,
    VisualNodeId childId,
    float parallaxX,
    float parallaxY) {
    VisualNode* node = world.GetNode(childId);
    if (!node) {
        return false;
    }
    const float px = std::isfinite(parallaxX) ? parallaxX : 1.0f;
    const float py = std::isfinite(parallaxY) ? parallaxY : 1.0f;
    stageLayerParallax_[childId.index] = ParallaxEntry{childId.generation, px, py};
    world.MarkDirty(childId, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

std::pair<float, float> MotionVisualExtension::GetStageLayerParallax(VisualNodeId childId) const noexcept {
    if (!childId.IsValid()) {
        return {1.0f, 1.0f};
    }
    const auto it = stageLayerParallax_.find(childId.index);
    return (it != stageLayerParallax_.end() && it->second.generation == childId.generation)
        ? std::pair<float, float>{it->second.x, it->second.y}
        : std::pair<float, float>{1.0f, 1.0f};
}

Matrix2D MotionVisualExtension::ComputeStageCameraMatrix(
    const VisualWorld& world,
    VisualNodeId stageId,
    float parallaxX,
    float parallaxY) const noexcept {
    const VisualNode* node = world.GetNode(stageId);
    const auto it = motionStageCameras_.find(stageId.index);
    if (!node || it == motionStageCameras_.end() || it->second.generation != stageId.generation) {
        return Matrix2D::Identity();
    }
    const VisualMotionStageCamera& cam = it->second.camera;
    const float pivX = node->layout.layoutRect.width * cam.pivotNormX;
    const float pivY = node->layout.layoutRect.height * cam.pivotNormY;
    const float rad = -cam.rotationDeg * kDegToRad;
    const float c = std::cos(rad) * cam.zoom;
    const float s = std::sin(rad) * cam.zoom;
    const float cx = cam.cameraX * parallaxX;
    const float cy = cam.cameraY * parallaxY;
    // Maps world (wx, wy) -> stage-local screen (sx, sy):
    // p' = R(-rot) * S(zoom) * (p - cam) + pivot
    const float tx = pivX - (c * cx - s * cy);
    const float ty = pivY - (s * cx + c * cy);
    return Matrix2D{c, -s, s, c, tx, ty};
}

Point MotionVisualExtension::StageWorldToScreen(
    const VisualWorld& world,
    VisualNodeId stageId,
    Point worldPt) const noexcept {
    const VisualNode* node = world.GetNode(stageId);
    if (!node) {
        return worldPt;
    }
    const Matrix2D camM = ComputeStageCameraMatrix(world, stageId, 1.0f, 1.0f);
    const Matrix2D total = Matrix2D::Multiply(node->layout.worldTransform, camM);
    return total.TransformPoint(worldPt);
}

Point MotionVisualExtension::StageScreenToWorld(
    const VisualWorld& world,
    VisualNodeId stageId,
    Point screenPt) const noexcept {
    const VisualNode* node = world.GetNode(stageId);
    if (!node) {
        return screenPt;
    }
    const Matrix2D camM = ComputeStageCameraMatrix(world, stageId, 1.0f, 1.0f);
    const Matrix2D total = Matrix2D::Multiply(node->layout.worldTransform, camM);
    Matrix2D inv{};
    if (!total.TryInvert(inv)) {
        return screenPt;
    }
    return inv.TransformPoint(screenPt);
}

std::size_t MotionVisualExtension::QueryMotionOverlaps(
    const VisualWorld& world,
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB,
    std::vector<VisualMotionOverlapHit>& outHits) const {
    outHits.clear();
    if (!motionRuntime_) {
        return 0u;
    }
    const VisualNodeId startId = stageOrRootId.IsValid() ? stageOrRootId : world.Root();
    if (!startId.IsValid()) {
        return 0u;
    }

    struct TaggedCollider {
        VisualNodeId nodeId{};
        MotionWorldCollider col{};
    };
    std::vector<TaggedCollider> listA;
    std::vector<TaggedCollider> listB;
    std::vector<MotionWorldCollider> scratch;
    std::vector<VisualNodeId> stack;
    stack.push_back(startId);

    while (!stack.empty()) {
        const VisualNodeId nid = stack.back();
        stack.pop_back();
        const VisualNode* n = world.GetNode(nid);
        if (!n || n->layout.visibility != Visibility::Visible) {
            continue;
        }
        if (IsOwnedSceneNode(*n) &&
            n->extensionInstanceIndex != 0xFFFFFFFFu &&
            n->extensionInstanceGen != 0u) {
            const Matrix2D abWorld = ComputeMotionArtboardToWorldMatrix(*this, world, *n);
            scratch.clear();
            motionRuntime_->CollectWorldColliders(
                MotionInstanceHandle{n->extensionInstanceIndex, n->extensionInstanceGen},
                abWorld.m00, abWorld.m01, abWorld.m10, abWorld.m11, abWorld.tx, abWorld.ty,
                scratch);
            for (const auto& c : scratch) {
                if ((c.layerMask & layerMask) == 0u) {
                    continue;
                }
                if (roleA == 0xFFu || c.role == roleA) {
                    listA.push_back(TaggedCollider{nid, c});
                }
                if (roleB == 0xFFu || c.role == roleB) {
                    listB.push_back(TaggedCollider{nid, c});
                }
            }
        }
        for (const VisualNodeId cid : n->children) {
            stack.push_back(cid);
        }
    }

    const bool sameRole = (roleA == roleB);
    for (std::size_t i = 0u; i < listA.size(); ++i) {
        const std::size_t jStart = sameRole ? (i + 1u) : 0u;
        for (std::size_t j = jStart; j < listB.size(); ++j) {
            if (listA[i].nodeId == listB[j].nodeId) {
                continue; // Do not self-collide colliders on the same actor
            }
            float cx = 0.0f;
            float cy = 0.0f;
            float pen = 0.0f;
            if (UnifiedMotionRuntime::TestColliderOverlap(listA[i].col, listB[j].col, cx, cy, pen)) {
                VisualMotionOverlapHit hit{};
                hit.nodeA = listA[i].nodeId;
                hit.nodeB = listB[j].nodeId;
                hit.colliderIdxA = listA[i].col.colliderIdx;
                hit.colliderIdxB = listB[j].col.colliderIdx;
                hit.nameA = std::string(listA[i].col.name);
                hit.nameB = std::string(listB[j].col.name);
                hit.contactX = cx;
                hit.contactY = cy;
                hit.penetration = pen;
                outHits.push_back(std::move(hit));
            }
        }
    }
    return outHits.size();
}

std::size_t MotionVisualExtension::QueryMotionOverlapsCached(
    const VisualWorld& world,
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB) {
    return QueryMotionOverlaps(world, stageOrRootId, layerMask, roleA, roleB, lastMotionOverlapHits_);
}

const VisualMotionOverlapHit* MotionVisualExtension::GetCachedMotionOverlap(std::size_t idx) const noexcept {
    return (idx < lastMotionOverlapHits_.size()) ? &lastMotionOverlapHits_[idx] : nullptr;
}

ObjectRef MotionVisualExtension::GetCachedMotionOverlapOwnerA(
    const VisualWorld& world,
    std::size_t idx) const noexcept {
    if (idx >= lastMotionOverlapHits_.size()) {
        return ObjectRef{};
    }
    const VisualNode* n = world.GetNode(lastMotionOverlapHits_[idx].nodeA);
    return (n && n->hasScriptOwner) ? n->scriptOwner : ObjectRef{};
}

ObjectRef MotionVisualExtension::GetCachedMotionOverlapOwnerB(
    const VisualWorld& world,
    std::size_t idx) const noexcept {
    if (idx >= lastMotionOverlapHits_.size()) {
        return ObjectRef{};
    }
    const VisualNode* n = world.GetNode(lastMotionOverlapHits_[idx].nodeB);
    return (n && n->hasScriptOwner) ? n->scriptOwner : ObjectRef{};
}

std::uint32_t MotionVisualExtension::PickMotionListenerTarget(
    const VisualWorld& world,
    VisualNodeId id,
    Point pos) const {
    const VisualNode* n = world.GetNode(id);
    if (!n || !motionRuntime_ ||
        !IsOwnedSceneNode(*n) ||
        n->extensionInstanceIndex == 0xFFFFFFFFu) {
        return kMotionInvalidIndex;
    }
    const MotionInstanceHandle h{n->extensionInstanceIndex, n->extensionInstanceGen};
    const MotionDocumentView* doc = motionRuntime_->GetDocumentView(h);
    const std::uint32_t ab = motionRuntime_->GetArtboardIndex(h);
    if (!doc || doc->listeners.empty() || ab >= doc->artboards.size()) {
        return kMotionInvalidIndex;
    }
    const MotionArtboardDef& board = doc->artboards[ab];
    const VisualMotionBinding* binding = GetMotionBinding(id);
    const Stretch stretch = binding ? binding->stretch : Stretch::Uniform;
    const StretchDirection direction = binding ? binding->stretchDir : StretchDirection::Both;
    if (binding && (binding->tintRgba >> 24u) == 0u) {
        return kMotionInvalidIndex;
    }
    const auto place = aero::detail::PlaceMotionArtboard(
        n->layout.layoutRect, board.width, board.height, stretch, direction);
    Matrix2D inverseWorld{};
    Matrix2D inversePlacement{};
    if (!place.valid ||
        !n->layout.worldTransform.TryInvert(inverseWorld) ||
        !place.artboardToNode.TryInvert(inversePlacement)) {
        return kMotionInvalidIndex;
    }
    pos = inverseWorld.TransformPoint(pos);
    const Rect& clip = place.clipRect;
    if (pos.x < clip.x || pos.y < clip.y ||
        pos.x > clip.x + clip.width || pos.y > clip.y + clip.height) {
        return kMotionInvalidIndex;
    }
    pos = inversePlacement.TransformPoint(pos);
    const UIResourceStore& store = world.ResourceStore() ? *world.ResourceStore() : UIResourceStore::Default();
    FontAtlas* fonts = &const_cast<UIResourceStore&>(store).Fonts();
    // Keep a path of placement-local indices so repeated uses of the same source artboard stay isolated.
    std::array<std::uint32_t, 5u> path{};
    const auto pick = [&](UnifiedMotionRuntime& runtime, MotionInstanceHandle instance,
                          Point point, std::size_t depth, std::uint32_t clipBudget,
                          float clipOpacity, auto& self) -> std::uint32_t {
        const MotionDocumentView* current = runtime.GetDocumentView(instance);
        const std::uint32_t artboard = runtime.GetArtboardIndex(instance);
        if (!current || current->listeners.empty() || artboard >= current->artboards.size() ||
            !runtime.CanDispatchPointerListeners(instance)) {
            return kMotionInvalidIndex;
        }
        const MotionArtboardDef& a = current->artboards[artboard];
        const auto evaluatedWorld = runtime.GetEvaluatedWorldMatrices(instance);
        const auto poses = runtime.GetEvaluatedNodes(instance);
        const auto nodes = current->nodes.subspan(a.nodesRange.offset, a.nodesRange.count);
        if (nodes.empty() || evaluatedWorld.size() != nodes.size()) {
            return kMotionInvalidIndex;
        }
        const std::uint32_t machine = runtime.GetStateMachineIndex(instance);
        const std::uint32_t shape = (machine < current->stateMachines.size())
            ? PickMotionVectorNodeWithClipBudget(
                *current, artboard, poses, evaluatedWorld, point.x, point.y,
                0.0f, true, machine, clipBudget, clipOpacity, fonts)
            : kMotionInvalidIndex;
        if (depth < path.size()) {
            const auto visible = [&](std::uint32_t i) {
                for (std::size_t guard = 0u; i < nodes.size() && guard < nodes.size(); ++guard) {
                    const MotionEvaluatedNodePose* pose = (i < poses.size()) ? &poses[i] : nullptr;
                    if (pose ? (pose->hidden || pose->opacity <= 0.001f)
                             : (nodes[i].hidden || nodes[i].opacity <= 0.001f)) {
                        return false;
                    }
                    const std::uint32_t raw = nodes[i].parentNodeIdx;
                    if (raw < a.nodesRange.offset ||
                        raw - a.nodesRange.offset >= nodes.size() ||
                        raw - a.nodesRange.offset == i) {
                        break;
                    }
                    i = raw - a.nodesRange.offset;
                }
                return true;
            };
            const auto order = current->u32Indices.subspan(a.renderOrderRange.offset, a.renderOrderRange.count);
            for (std::size_t i = order.empty() ? nodes.size() : order.size(); i > 0u; --i) {
                const std::uint32_t global = order.empty()
                    ? (a.nodesRange.offset + static_cast<std::uint32_t>(i - 1u))
                    : order[i - 1u];
                if (global < a.nodesRange.offset || global - a.nodesRange.offset >= nodes.size()) {
                    continue;
                }
                const std::uint32_t local = global - a.nodesRange.offset;
                if (local == shape) {
                    break;
                }
                const MotionNodeDef& placement = nodes[local];
                if (placement.kind != MotionNodeKind::NestedArtboard || !visible(local)) {
                    continue;
                }
                const auto child = runtime.GetNestedArtboardInstance(instance, local);
                std::uint32_t childBudget = clipBudget;
                float childOpacity = clipOpacity;
                if (!child.runtime ||
                    !MotionVectorPointPassesMasks(*current, artboard, poses, evaluatedWorld, local,
                        point.x, point.y, &childBudget, &childOpacity)) {
                    continue;
                }
                const MotionDocumentView* childDoc = child.runtime->GetDocumentView(child.handle);
                const std::uint32_t childAb = child.runtime->GetArtboardIndex(child.handle);
                if (!childDoc || childAb >= childDoc->artboards.size()) {
                    continue;
                }
                const MotionArtboardDef& b = childDoc->artboards[childAb];
                const MotionMat2D& m = evaluatedWorld[local];
                const Matrix2D toParent{m.m00, m.m01, m.m10, m.m11, m.tx, m.ty};
                Matrix2D inverse{};
                if (!toParent.TryInvert(inverse)) {
                    continue;
                }
                Point p = inverse.TransformPoint(point);
                p.x += b.originX * b.width;
                p.y += b.originY * b.height;
                path[depth] = local;
                const std::uint32_t hit = self(*child.runtime, child.handle, p, depth + 1u, childBudget, childOpacity, self);
                if (hit != kMotionInvalidIndex) {
                    return hit;
                }
            }
        }
        if (shape == kMotionInvalidIndex || depth == 0u) {
            return shape;
        }
        return motionRuntime_->RegisterNestedPointerTarget(h, {path.data(), depth}, shape);
    };
    return pick(*motionRuntime_, h, pos, 0u, kMotionVectorStencilClipBudget, 1.0f, pick);
}

void MotionVisualExtension::DispatchMotionListener(
    VisualWorld& world,
    VisualNodeId id,
    std::uint32_t shape,
    std::uint8_t event) {
    const VisualNode* n = world.GetNode(id);
    if (n && motionRuntime_ &&
        IsOwnedSceneNode(*n) &&
        n->extensionInstanceIndex != 0xFFFFFFFFu) {
        (void)motionRuntime_->DispatchPointerTarget(
            MotionInstanceHandle{n->extensionInstanceIndex, n->extensionInstanceGen}, shape, event);
    }
}

bool MotionVisualExtension::QueryMotionPointHit(
    const VisualWorld& world,
    VisualNodeId motionNodeId,
    Point worldPt,
    std::uint16_t layerMask,
    std::string& outColliderName) const {
    outColliderName.clear();
    const VisualNode* n = world.GetNode(motionNodeId);
    if (!n || !motionRuntime_ ||
        !IsOwnedSceneNode(*n) ||
        n->extensionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const Matrix2D abWorld = ComputeMotionArtboardToWorldMatrix(*this, world, *n);
    std::vector<MotionWorldCollider> cols;
    motionRuntime_->CollectWorldColliders(
        MotionInstanceHandle{n->extensionInstanceIndex, n->extensionInstanceGen},
        abWorld.m00, abWorld.m01, abWorld.m10, abWorld.m11, abWorld.tx, abWorld.ty,
        cols);
    for (const auto& c : cols) {
        if ((c.layerMask & layerMask) == 0u) {
            continue;
        }
        if (UnifiedMotionRuntime::TestPointInCollider(c, worldPt.x, worldPt.y)) {
            outColliderName = std::string(c.name);
            return true;
        }
    }
    return false;
}

bool MotionVisualExtension::RegisterHostBindings(
    BindingRegistry& bindings,
    VisualWorld& world,
    ExecutionDomainContext& domains) {
    const FfiEnv env{bindings, world, domains};
    MotionVisualExtension* self = this;
    bool ok = true;

    ok &= BindMotionTyped(env, "Motion_AttachScene",
        [self, &world](VisualNodeId n) {
            (void)self->AttachSceneRole(world, n);
        });
    ok &= BindMotionTyped(env, "Motion_AttachStage",
        [self, &world](VisualNodeId n) {
            (void)self->AttachStageRole(world, n);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionSource",
        [self, &world](VisualNodeId n, std::string_view path, std::string_view artboard, std::string_view sm) -> bool {
            return self->SetMotionSource(world, n, path, artboard, sm);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionStretch",
        [self, &world](VisualNodeId n, Stretch stretch, StretchDirection dir, std::uint32_t tintRgba) {
            (void)self->SetMotionStretch(world, n, stretch, dir, tintRgba);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionBool",
        [self, &world](VisualNodeId n, std::string_view inputName, bool value) {
            (void)self->SetMotionBool(world, n, inputName, value);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionNumber",
        [self, &world](VisualNodeId n, std::string_view inputName, float value) {
            (void)self->SetMotionNumber(world, n, inputName, value);
        });
    ok &= BindMotionTyped(env, "Visual_FireMotionTrigger",
        [self, &world](VisualNodeId n, std::string_view triggerName) {
            (void)self->FireMotionTrigger(world, n, triggerName);
        });
    ok &= BindMotionTyped(env, "Visual_PlayMotionClip",
        [self, &world](VisualNodeId n, std::int64_t clipIdx, float startTimeSec) {
            if (clipIdx >= 0) {
                (void)self->PlayMotionClip(world, n, static_cast<std::uint32_t>(clipIdx), startTimeSec);
            }
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionPaused",
        [self, &world](VisualNodeId n, bool paused) {
            (void)self->SetMotionPaused(world, n, paused);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionSpeed",
        [self, &world](VisualNodeId n, float speed) {
            (void)self->SetMotionSpeed(world, n, speed);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionNodeTarget",
        [self, &world](VisualNodeId n, std::string_view nodeName, float x, float y) {
            (void)self->SetMotionNodeTarget(world, n, nodeName, x, y);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionNodeRotation",
        [self, &world](VisualNodeId n, std::string_view nodeName, float rotDeg) {
            (void)self->SetMotionNodeRotation(world, n, nodeName, rotDeg);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionNodeScale",
        [self, &world](VisualNodeId n, std::string_view nodeName, float sx, float sy) {
            (void)self->SetMotionNodeScale(world, n, nodeName, sx, sy);
        });
    ok &= BindMotionTyped(env, "Visual_SetMotionNodeOpacity",
        [self, &world](VisualNodeId n, std::string_view nodeName, float opacity) {
            (void)self->SetMotionNodeOpacity(world, n, nodeName, opacity);
        });
    ok &= BindMotionTyped(env, "Visual_ClearMotionNodeTarget",
        [self, &world](VisualNodeId n, std::string_view nodeName) {
            (void)self->ClearMotionNodeTarget(world, n, nodeName);
        });
    ok &= BindMotionTyped(env, "Visual_ClearMotionNodeRotation",
        [self, &world](VisualNodeId n, std::string_view nodeName) {
            (void)self->ClearMotionNodeRotation(world, n, nodeName);
        });
    ok &= BindMotionTyped(env, "Visual_ClearMotionNodeScale",
        [self, &world](VisualNodeId n, std::string_view nodeName) {
            (void)self->ClearMotionNodeScale(world, n, nodeName);
        });
    ok &= BindMotionTyped(env, "Visual_ClearMotionNodeOpacity",
        [self, &world](VisualNodeId n, std::string_view nodeName) {
            (void)self->ClearMotionNodeOpacity(world, n, nodeName);
        });
    ok &= BindMotionTyped(env, "Visual_ClearMotionNodeOverrides",
        [self, &world](VisualNodeId n, std::string_view nodeName) {
            (void)self->ClearMotionNodeOverrides(world, n, nodeName);
        });
    ok &= BindMotionTyped(env, "Visual_GetMotionNodeTransform",
        [self, &world](VisualNodeId n, std::string_view nodeName, std::int64_t comp) -> float {
            float x = 0.0f, y = 0.0f, rotRad = 0.0f, sx = 1.0f, sy = 1.0f;
            if (!self->GetMotionNodeTransform(world, n, nodeName, x, y, rotRad, sx, sy)) {
                return (comp == 3 || comp == 4) ? 1.0f : 0.0f;
            }
            switch (comp) {
                case 0: return x;
                case 1: return y;
                case 2: return rotRad * kRadToDeg;
                case 3: return sx;
                case 4: return sy;
                default: return 0.0f;
            }
        });
    ok &= BindMotionTyped(env, "Visual_BeginConsumeMotionEvents", [self]() -> std::int64_t {
        return static_cast<std::int64_t>(self->BeginConsumeMotionEvents());
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventOwner", [self, &world](std::int64_t idx) -> ObjectRef {
        return (idx >= 0)
            ? self->GetConsumedMotionEventOwner(world, static_cast<std::size_t>(idx))
            : ObjectRef{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventId", [self](std::int64_t idx) -> std::int64_t {
        const auto* ev = (idx >= 0) ? self->GetConsumedMotionEvent(static_cast<std::size_t>(idx)) : nullptr;
        return ev ? static_cast<std::int64_t>(ev->eventId) : 0;
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventName", [self](std::int64_t idx) -> std::string {
        const auto* ev = (idx >= 0) ? self->GetConsumedMotionEvent(static_cast<std::size_t>(idx)) : nullptr;
        return ev ? ev->name : std::string{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventInt", [self](std::int64_t idx) -> std::int64_t {
        const auto* ev = (idx >= 0) ? self->GetConsumedMotionEvent(static_cast<std::size_t>(idx)) : nullptr;
        return ev ? static_cast<std::int64_t>(ev->intArg) : 0;
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventFloat", [self](std::int64_t idx) -> float {
        const auto* ev = (idx >= 0) ? self->GetConsumedMotionEvent(static_cast<std::size_t>(idx)) : nullptr;
        return ev ? ev->floatArg : 0.0f;
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionEventString", [self](std::int64_t idx) -> std::string {
        const auto* ev = (idx >= 0) ? self->GetConsumedMotionEvent(static_cast<std::size_t>(idx)) : nullptr;
        return ev ? ev->stringArg : std::string{};
    });
    ok &= BindMotionTyped(env, "Visual_QueryMotionOverlaps",
        [self, &world](VisualNodeId stageId, std::int64_t layerMask, std::int64_t roleA, std::int64_t roleB) -> std::int64_t {
            const auto mask16 = static_cast<std::uint16_t>(layerMask & 0xFFFF);
            const auto rA = static_cast<std::uint8_t>(roleA & 0xFF);
            const auto rB = static_cast<std::uint8_t>(roleB & 0xFF);
            return static_cast<std::int64_t>(self->QueryMotionOverlapsCached(world, stageId, mask16, rA, rB));
        });
    ok &= BindMotionTyped(env, "Visual_GetMotionOverlapOwnerA", [self, &world](std::int64_t idx) -> ObjectRef {
        return (idx >= 0)
            ? self->GetCachedMotionOverlapOwnerA(world, static_cast<std::size_t>(idx))
            : ObjectRef{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionOverlapOwnerB", [self, &world](std::int64_t idx) -> ObjectRef {
        return (idx >= 0)
            ? self->GetCachedMotionOverlapOwnerB(world, static_cast<std::size_t>(idx))
            : ObjectRef{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionOverlapNameA", [self](std::int64_t idx) -> std::string {
        const auto* h = (idx >= 0) ? self->GetCachedMotionOverlap(static_cast<std::size_t>(idx)) : nullptr;
        return h ? h->nameA : std::string{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionOverlapNameB", [self](std::int64_t idx) -> std::string {
        const auto* h = (idx >= 0) ? self->GetCachedMotionOverlap(static_cast<std::size_t>(idx)) : nullptr;
        return h ? h->nameB : std::string{};
    });
    ok &= BindMotionTyped(env, "Visual_GetMotionOverlapContact", [self](std::int64_t idx, std::int64_t axis) -> float {
        const auto* h = (idx >= 0) ? self->GetCachedMotionOverlap(static_cast<std::size_t>(idx)) : nullptr;
        if (!h) {
            return 0.0f;
        }
        if (axis == 0) {
            return h->contactX;
        }
        if (axis == 1) {
            return h->contactY;
        }
        return h->penetration;
    });
    ok &= BindMotionTyped(env, "Visual_QueryMotionPointHit",
        [self, &world](VisualNodeId motionNodeId, float wx, float wy, std::int64_t layerMask) -> std::string {
            std::string hitName;
            (void)self->QueryMotionPointHit(
                world,
                motionNodeId,
                Point{wx, wy},
                static_cast<std::uint16_t>(layerMask & 0xFFFF),
                hitName);
            return hitName;
        });
    ok &= BindMotionTyped(env, "Visual_SetStageCamera",
        [self, &world](VisualNodeId stageId, float camX, float camY, float zoom, float rotDeg) {
            (void)self->SetStageCamera(world, stageId, camX, camY, zoom, rotDeg);
        });
    ok &= BindMotionTyped(env, "Visual_SetStageLayerParallax",
        [self, &world](VisualNodeId childId, float px, float py) {
            (void)self->SetStageLayerParallax(world, childId, px, py);
        });
    ok &= BindMotionTyped(env, "Visual_StageScreenToWorld",
        [self, &world](VisualNodeId stageId, float sx, float sy, std::int64_t axis) -> float {
            const Point wp = self->StageScreenToWorld(world, stageId, Point{sx, sy});
            return (axis == 0) ? wp.x : wp.y;
        });
    ok &= BindMotionTyped(env, "Visual_StageWorldToScreen",
        [self, &world](VisualNodeId stageId, float wx, float wy, std::int64_t axis) -> float {
            const Point sp = self->StageWorldToScreen(world, stageId, Point{wx, wy});
            return (axis == 0) ? sp.x : sp.y;
        });

    return ok;
}

// ============================================================================
// Registration & Convenience APIs for Hosts, Tools, and Tests
// ============================================================================

void RegisterMotionExtension() {
    RegisterGlobalVisualExtensionFactory(kMotionExtensionId, []() -> std::unique_ptr<IVisualExtension> {
        return std::make_unique<MotionVisualExtension>();
    });
}

void UnregisterMotionExtension() {
    UnregisterGlobalVisualExtensionFactory(kMotionExtensionId);
}

MotionVisualExtension* EnsureMotionExtension(VisualWorld& world) {
    if (IVisualExtension* existing = world.FindExtension(kMotionExtensionId)) {
        return static_cast<MotionVisualExtension*>(existing);
    }
    auto ext = std::make_unique<MotionVisualExtension>();
    return static_cast<MotionVisualExtension*>(world.AddExtension(std::move(ext)));
}

MotionVisualExtension* GetMotionExtension(VisualWorld& world) noexcept {
    return static_cast<MotionVisualExtension*>(world.FindExtension(kMotionExtensionId));
}

const MotionVisualExtension* GetMotionExtension(const VisualWorld& world) noexcept {
    return static_cast<const MotionVisualExtension*>(world.FindExtension(kMotionExtensionId));
}

VisualNodeId CreateMotionSceneNode(VisualWorld& world) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    const VisualNodeId id = world.CreateNode(VisualKind::Box);
    if (ext && id.IsValid()) {
        (void)ext->AttachSceneRole(world, id);
    }
    return id;
}

VisualNodeId CreateMotionStageNode(VisualWorld& world) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    const VisualNodeId id = world.CreateNode(VisualKind::Box);
    if (ext && id.IsValid()) {
        (void)ext->AttachStageRole(world, id);
    }
    return id;
}

bool IsMotionSceneNode(const VisualNode& node) noexcept {
    return node.extensionRole == kMotionRoleScene;
}

bool IsMotionStageNode(const VisualNode& node) noexcept {
    return node.extensionRole == kMotionRoleStage;
}

UnifiedMotionRuntime* MotionRuntimeIfCreated(VisualWorld& world) noexcept {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->RuntimeIfCreated() : nullptr;
}

const UnifiedMotionRuntime* MotionRuntimeIfCreated(const VisualWorld& world) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->RuntimeIfCreated() : nullptr;
}

UnifiedMotionRuntime& MotionRuntime(VisualWorld& world) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext->Runtime();
}

bool SetMotionSource(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view assetPath,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetMotionSource(world, id, assetPath, artboardName, stateMachineName);
}

bool SetMotionDocument(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetMotionDocument(world, id, std::move(doc), artboardName, stateMachineName);
}

bool SetMotionDocumentByIndex(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::uint32_t artboardIndex,
    std::uint32_t stateMachineIndex) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetMotionDocumentByIndex(world, id, std::move(doc), artboardIndex, stateMachineIndex);
}

bool SetMotionStretch(
    VisualWorld& world,
    VisualNodeId id,
    Stretch stretch,
    StretchDirection dir,
    std::uint32_t tintRgba) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetMotionStretch(world, id, stretch, dir, tintRgba);
}

bool SetMotionBool(VisualWorld& world, VisualNodeId id, std::string_view inputName, bool value) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionBool(world, id, inputName, value);
}

bool SetMotionNumber(VisualWorld& world, VisualNodeId id, std::string_view inputName, float value) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionNumber(world, id, inputName, value);
}

bool FireMotionTrigger(VisualWorld& world, VisualNodeId id, std::string_view triggerName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->FireMotionTrigger(world, id, triggerName);
}

bool PlayMotionClip(VisualWorld& world, VisualNodeId id, std::uint32_t clipIdx, float startTimeSec) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->PlayMotionClip(world, id, clipIdx, startTimeSec);
}

bool SetMotionPaused(VisualWorld& world, VisualNodeId id, bool paused) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionPaused(world, id, paused);
}

bool SetMotionSpeed(VisualWorld& world, VisualNodeId id, float speed) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionSpeed(world, id, speed);
}

bool SetMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float x, float y) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionNodeTarget(world, id, nodeName, x, y);
}

bool SetMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float rotDeg) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionNodeRotation(world, id, nodeName, rotDeg);
}

bool SetMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float sx, float sy) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionNodeScale(world, id, nodeName, sx, sy);
}

bool SetMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float opacity) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->SetMotionNodeOpacity(world, id, nodeName, opacity);
}

bool ClearMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->ClearMotionNodeTarget(world, id, nodeName);
}

bool ClearMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->ClearMotionNodeRotation(world, id, nodeName);
}

bool ClearMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->ClearMotionNodeScale(world, id, nodeName);
}

bool ClearMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->ClearMotionNodeOpacity(world, id, nodeName);
}

bool ClearMotionNodeOverrides(VisualWorld& world, VisualNodeId id, std::string_view nodeName) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->ClearMotionNodeOverrides(world, id, nodeName);
}

bool GetMotionNaturalSize(
    const VisualWorld& world,
    VisualNodeId id,
    float& outWidth,
    float& outHeight) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->GetMotionNaturalSize(world, id, outWidth, outHeight);
}

bool GetMotionNodeTransform(
    const VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float& outX,
    float& outY,
    float& outRotRad,
    float& outSx,
    float& outSy) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->GetMotionNodeTransform(world, id, nodeName, outX, outY, outRotRad, outSx, outSy);
}

const VisualMotionBinding* GetMotionBinding(const VisualWorld& world, VisualNodeId id) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->GetMotionBinding(id) : nullptr;
}

std::size_t PumpMotionEvents(VisualWorld& world) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->PumpMotionEvents(world) : 0u;
}

std::size_t MarkMotionNodesVisualDirty(VisualWorld& world) {
    MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->MarkMotionNodesVisualDirty(world) : 0u;
}

void SetMotionEventCallback(VisualWorld& world, std::function<void(const VisualMotionEvent&)> cb) {
    if (MotionVisualExtension* ext = EnsureMotionExtension(world)) {
        ext->SetMotionEventCallback(std::move(cb));
    }
}

bool SetStageCamera(
    VisualWorld& world,
    VisualNodeId stageId,
    float camX,
    float camY,
    float zoom,
    float rotDeg) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetStageCamera(world, stageId, camX, camY, zoom, rotDeg);
}

bool SetStageLayerParallax(
    VisualWorld& world,
    VisualNodeId childId,
    float parallaxX,
    float parallaxY) {
    MotionVisualExtension* ext = EnsureMotionExtension(world);
    return ext && ext->SetStageLayerParallax(world, childId, parallaxX, parallaxY);
}

Matrix2D ComputeStageCameraMatrix(
    const VisualWorld& world,
    VisualNodeId stageId,
    float parallaxX,
    float parallaxY) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->ComputeStageCameraMatrix(world, stageId, parallaxX, parallaxY) : Matrix2D::Identity();
}

Point StageScreenToWorld(const VisualWorld& world, VisualNodeId stageId, Point screenPt) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->StageScreenToWorld(world, stageId, screenPt) : screenPt;
}

Point StageWorldToScreen(const VisualWorld& world, VisualNodeId stageId, Point worldPt) noexcept {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->StageWorldToScreen(world, stageId, worldPt) : worldPt;
}

std::size_t QueryMotionOverlaps(
    const VisualWorld& world,
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB,
    std::vector<VisualMotionOverlapHit>& outHits) {
    outHits.clear();
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->QueryMotionOverlaps(world, stageOrRootId, layerMask, roleA, roleB, outHits) : 0u;
}

std::uint32_t PickMotionListenerTarget(const VisualWorld& world, VisualNodeId id, Point position) {
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext ? ext->PickMotionListenerTarget(world, id, position) : kMotionInvalidIndex;
}

void DispatchMotionListener(VisualWorld& world, VisualNodeId id, std::uint32_t shape, std::uint8_t event) {
    if (MotionVisualExtension* ext = GetMotionExtension(world)) {
        ext->DispatchMotionListener(world, id, shape, event);
    }
}

bool QueryMotionPointHit(
    const VisualWorld& world,
    VisualNodeId motionNodeId,
    Point worldPt,
    std::uint16_t layerMask,
    std::string& outColliderName) {
    outColliderName.clear();
    const MotionVisualExtension* ext = GetMotionExtension(world);
    return ext && ext->QueryMotionPointHit(world, motionNodeId, worldPt, layerMask, outColliderName);
}

} // namespace aero::motion
