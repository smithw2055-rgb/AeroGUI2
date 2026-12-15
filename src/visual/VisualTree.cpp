#include "MotionArtboardPlacement.hpp"
#include "aero/visual/VisualTree.hpp"
#include "aero/visual/MotionVectorHitTest.hpp"
#include "aero/visual/UnifiedMotionRuntime.hpp"
#include "aero/motion/MotionBinaryCodec.hpp"
#include "aero/motion/MotionVertexAnimation.hpp"
#include "aero/foundation/IStreamProvider.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>
#include <realscript/semantic/Semantic.h>

#include "aero/asset/GradientBrush.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"

namespace aero {

namespace {

std::atomic<std::uint64_t> gNextVisualWorldId{1u};

[[nodiscard]] bool IsFinitePositive(float v) noexcept {
    return std::isfinite(v) && v >= 0.0f;
}

[[nodiscard]] bool SameFloatOrNaN(float a, float b) noexcept {
    return (std::isnan(a) && std::isnan(b)) || (a == b);
}

[[nodiscard]] bool SameThicknessExact(const Thickness& a, const Thickness& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

[[nodiscard]] bool SameCornerRadiusExact(const CornerRadius& a, const CornerRadius& b) noexcept {
    return a.topLeft == b.topLeft && a.topRight == b.topRight &&
           a.bottomRight == b.bottomRight && a.bottomLeft == b.bottomLeft;
}

void ReleaseMutableGradIfOwned(
    VisualWorld& world,
    std::int32_t& ioGradId,
    std::int32_t replacementBaseId,
    bool& ioOwnsMutable) noexcept {
    if (!ioOwnsMutable) {
        return;
    }
    if (ioGradId > 0) {
        const auto bid = static_cast<std::uint32_t>(ioGradId);
        UIResourceStore* store = world.ResourceStore();
        if (!(store != nullptr && store->GradientBrushes().ReleaseMutableBrush(bid))) {
            (void)GradientBrushRegistry::Instance().ReleaseMutableBrush(bid);
        }
    }
    ioOwnsMutable = false;
    ioGradId = replacementBaseId;
}

[[nodiscard]] std::uint32_t QueryGradContentRevision(
    const VisualWorld& world,
    std::int32_t gradId) noexcept {
    if (gradId <= 0) {
        return 0u;
    }
    const auto bid = static_cast<std::uint32_t>(gradId);
    if (const UIResourceStore* store = world.ResourceStore()) {
        const std::uint32_t rev = store->GradientBrushes().BrushContentRevision(bid);
        if (rev != 0u) {
            return rev;
        }
    }
    return GradientBrushRegistry::Instance().BrushContentRevision(bid);
}

} // namespace

VisualWorld::VisualWorld(
    NativeHandleRegistry* handleRegistry,
    UIResourceStore* resourceStore,
    ManagedHeap* managedHeap)
    : visualNodeTypeId_(rs_sem::stableTypeId(kVisualNodeTypeName))
    , objectBoxTypeId_(rs_sem::stableTypeId("Aero.ObjectBox"))
    , handleRegistry_(handleRegistry ? handleRegistry : &ownedFallbackRegistry_)
    , resourceStore_(resourceStore)
    , managedHeap_(managedHeap)
    , worldInstanceId_(gNextVisualWorldId.fetch_add(1u, std::memory_order_relaxed)) {
    measureDepthBuckets_.resize(64u);
    arrangeDepthBuckets_.resize(64u);
    transformDepthBuckets_.resize(64u);
    rs_rt::registerExternalValuePoolRootMarker(this, [this]() {
        MarkScriptRootsInPools();
    });
}

VisualWorld::~VisualWorld() {
    rs_rt::unregisterExternalValuePoolRootMarker(this);
    Clear();
}

void VisualWorld::BindRuntime(
    NativeHandleRegistry* handleRegistry,
    ManagedHeap* managedHeap) noexcept {
    if (handleRegistry && handleRegistry != handleRegistry_) {
        for (auto& node : nodes_) {
            if (!node.alive) {
                continue;
            }
            if (node.nativeHandle.valid()) {
                (void)handleRegistry_->release(node.nativeHandle);
            }
            node.nativeHandle = handleRegistry->createBorrowed(visualNodeTypeId_, &node, false);
        }
        for (auto& box : objectBoxes_) {
            if (!box.alive) {
                continue;
            }
            if (box.nativeHandle.valid()) {
                (void)handleRegistry_->release(box.nativeHandle);
            }
            box.nativeHandle = handleRegistry->createBorrowed(objectBoxTypeId_, &box, false);
        }
        handleRegistry_ = handleRegistry;
    }
    managedHeap_ = managedHeap;
    RefreshScriptOwnerPins();
}

UIResourceStore* VisualWorld::ResourceStore() noexcept {
    return resourceStore_ ? resourceStore_ : &UIResourceStore::Default();
}

const UIResourceStore* VisualWorld::ResourceStore() const noexcept {
    return resourceStore_ ? resourceStore_ : &UIResourceStore::Default();
}

NativeHandleRegistry& VisualWorld::HandleRegistry() noexcept {
    return *handleRegistry_;
}

const NativeHandleRegistry& VisualWorld::HandleRegistry() const noexcept {
    return *handleRegistry_;
}

VisualNodeId VisualWorld::CreateNode(VisualKind kind) {
    std::uint32_t idx = 0u;
    if (!freeIndices_.empty()) {
        idx = freeIndices_.back();
        freeIndices_.pop_back();
        VisualNode& slot = nodes_[idx];
        const std::uint32_t nextGen = slot.id.generation + 1u;
        slot = VisualNode{};
        slot.id.index = idx;
        slot.id.generation = (nextGen == 0u) ? 1u : nextGen;
    } else {
        idx = static_cast<std::uint32_t>(nodes_.size());
        nodes_.emplace_back();
        nodes_.back().id.index = idx;
        nodes_.back().id.generation = 1u;
    }

    VisualNode& node = nodes_[idx];
    node.kind = kind;
    node.alive = true;
    node.dirtyFlags = VisualDirty_All;
    node.nativeHandle = handleRegistry_->createBorrowed(visualNodeTypeId_, &node, false);
    SyncCanvasDrawRegistration(node);
    ++liveCount_;
    structureDirty_ = true;
    layoutOrTransformDirty_ = true;
    ++structureVersion_;
    anyDirty_ = true;
    return node.id;
}

void VisualWorld::SyncCanvasDrawRegistration(VisualNode& node) noexcept {
    const bool wantsCanvas = node.alive &&
        (node.kind == VisualKind::CanvasDraw || (node.callbackMask & VisualCallback_Draw) != 0u);
    if (wantsCanvas == node.inCanvasDrawList) {
        return;
    }
    if (wantsCanvas) {
        canvasDrawNodes_.push_back(node.id);
        node.inCanvasDrawList = true;
    } else {
        for (std::size_t i = 0u; i < canvasDrawNodes_.size(); ++i) {
            if (canvasDrawNodes_[i].index == node.id.index) {
                canvasDrawNodes_[i] = canvasDrawNodes_.back();
                canvasDrawNodes_.pop_back();
                break;
            }
        }
        node.inCanvasDrawList = false;
    }
}

void VisualWorld::ReleaseNodeMutableGradients(VisualNode& node) noexcept {
    if (node.box.ownsMutableBgGrad) {
        ReleaseMutableGradIfOwned(*this, node.box.bgGradId, node.box.baseBgGradId, node.box.ownsMutableBgGrad);
    }
    if (node.box.ownsMutableBorderGrad) {
        ReleaseMutableGradIfOwned(*this, node.box.borderGradId, node.box.baseBorderGradId, node.box.ownsMutableBorderGrad);
    }
    if (node.HasVectorData()) {
        auto& vec = *node.extras->vector;
        if (vec.ownsMutableFillGrad) {
            ReleaseMutableGradIfOwned(*this, vec.fillGradId, vec.baseFillGradId, vec.ownsMutableFillGrad);
        }
        if (vec.ownsMutableStrokeGrad) {
            ReleaseMutableGradIfOwned(*this, vec.strokeGradId, vec.baseStrokeGradId, vec.ownsMutableStrokeGrad);
        }
    }
}

void VisualWorld::DestroySubtreeDetached(VisualNodeId id) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) {
        return;
    }
    if (!node->children.empty()) {
        std::vector<VisualNodeId> childrenCopy;
        childrenCopy.swap(node->children);
        for (VisualNodeId childId : childrenCopy) {
            DestroySubtreeDetached(childId);
        }
    }
    if (rootId_ == id) {
        rootId_ = VisualNodeId{};
    }
    ReleaseNodeMutableGradients(*node);
    node->pinnedOwnerRoot.reset();
    node->scriptOwner = ObjectRef{};
    node->hasScriptOwner = false;
    node->callbackMask = VisualCallback_None;
    if (node->nativeHandle.valid()) {
        (void)handleRegistry_->release(node->nativeHandle);
        node->nativeHandle = NativeHandle{};
    }
    if (motionRuntime_ && node->motionInstanceIndex != 0xFFFFFFFFu && node->motionInstanceGen != 0u) {
        motionInstanceToNode_.erase(node->motionInstanceIndex);
        motionRuntime_->DestroyInstanceDeferred(
            motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen});
        node->motionInstanceIndex = 0xFFFFFFFFu;
        node->motionInstanceGen = 0u;
    }
    motionBindings_.erase(id.index);
    motionStageCameras_.erase(id.index);
    stageLayerParallax_.erase(id.index);
    node->parent = VisualNodeId{};
    node->extras.reset();
    node->alive = false;
    SyncCanvasDrawRegistration(*node);
    node->inDirtyBindingPropList = false;
    node->drawDirty = false;
    node->dirtyFlags = VisualDirty_Clean;
    freeIndices_.push_back(id.index);
    if (liveCount_ > 0u) {
        --liveCount_;
    }
    ++destroyedCount_;
}

bool VisualWorld::DestroyNode(VisualNodeId id) {
    VisualNode* node = GetNode(id);
    if (!node) {
        return false;
    }
    DetachFromParent(*node);
    DestroySubtreeDetached(id);
    structureDirty_ = true;
    layoutOrTransformDirty_ = true;
    ++structureVersion_;
    anyDirty_ = true;
    return true;
}

NativeHandle VisualWorld::HandleFor(VisualNodeId id) const noexcept {
    const VisualNode* node = GetNode(id);
    return node ? node->nativeHandle : NativeHandle{};
}

VisualNodeId VisualWorld::ResolveHandle(NativeHandle handle) const noexcept {
    if (!handle.valid()) {
        return VisualNodeId{};
    }
    void* raw = handleRegistry_->resolveRawFast(handle, visualNodeTypeId_);
    if (!raw) {
        return VisualNodeId{};
    }
    const auto* node = static_cast<const VisualNode*>(raw);
    if (!node->alive || node->nativeHandle != handle) {
        return VisualNodeId{};
    }
    return node->id;
}

bool VisualWorld::IsAlive(VisualNodeId id) const noexcept {
    return GetNode(id) != nullptr;
}

VisualNode* VisualWorld::GetNode(VisualNodeId id) noexcept {
    if (!id.IsValid() || id.index >= nodes_.size()) {
        return nullptr;
    }
    VisualNode& node = nodes_[id.index];
    if (!node.alive || node.id.generation != id.generation) {
        return nullptr;
    }
    return &node;
}

const VisualNode* VisualWorld::GetNode(VisualNodeId id) const noexcept {
    if (!id.IsValid() || id.index >= nodes_.size()) {
        return nullptr;
    }
    const VisualNode& node = nodes_[id.index];
    if (!node.alive || node.id.generation != id.generation) {
        return nullptr;
    }
    return &node;
}

void VisualWorld::SetRoot(VisualNodeId id) noexcept {
    rootId_ = IsAlive(id) ? id : VisualNodeId{};
    if (rootId_.IsValid()) {
        RefreshSubtreeDepths(rootId_, 0u);
    }
    structureDirty_ = true;
    ++structureVersion_;
    anyDirty_ = true;
}

bool VisualWorld::AddChild(VisualNodeId parentId, VisualNodeId childId) {
    VisualNode* parent = GetNode(parentId);
    VisualNode* child = GetNode(childId);
    if (!parent || !child || parentId == childId || WouldCreateCycle(parentId, childId)) {
        return false;
    }
    DetachFromParent(*child);
    child->parent = parentId;
    parent->children.push_back(childId);
    const std::uint16_t childDepth = (parent->layout.treeDepth < std::numeric_limits<std::uint16_t>::max())
        ? static_cast<std::uint16_t>(parent->layout.treeDepth + 1u)
        : std::numeric_limits<std::uint16_t>::max();
    RefreshSubtreeDepths(childId, childDepth);
    child->layout.hasValidMeasure = false;
    child->layout.hasValidArrange = false;
    MarkAncestorsDirty(parentId, VisualDirty_All);
    return true;
}

bool VisualWorld::InsertChild(VisualNodeId parentId, std::int32_t index, VisualNodeId childId) {
    VisualNode* parent = GetNode(parentId);
    VisualNode* child = GetNode(childId);
    if (!parent || !child || parentId == childId || WouldCreateCycle(parentId, childId)) {
        return false;
    }
    DetachFromParent(*child);
    child->parent = parentId;
    const std::size_t clampedIndex = (index <= 0)
        ? 0u
        : std::min(static_cast<std::size_t>(index), parent->children.size());
    parent->children.insert(parent->children.begin() + static_cast<std::ptrdiff_t>(clampedIndex), childId);
    const std::uint16_t childDepth = (parent->layout.treeDepth < std::numeric_limits<std::uint16_t>::max())
        ? static_cast<std::uint16_t>(parent->layout.treeDepth + 1u)
        : std::numeric_limits<std::uint16_t>::max();
    RefreshSubtreeDepths(childId, childDepth);
    child->layout.hasValidMeasure = false;
    child->layout.hasValidArrange = false;
    MarkAncestorsDirty(parentId, VisualDirty_All);
    return true;
}

bool VisualWorld::RemoveChild(VisualNodeId parentId, VisualNodeId childId) {
    VisualNode* parent = GetNode(parentId);
    VisualNode* child = GetNode(childId);
    if (!parent || !child || child->parent != parentId) {
        return false;
    }
    auto it = std::find(parent->children.begin(), parent->children.end(), childId);
    if (it != parent->children.end()) {
        parent->children.erase(it);
    }
    child->parent = VisualNodeId{};
    MarkAncestorsDirty(parentId, VisualDirty_All);
    return true;
}

bool VisualWorld::ClearChildren(VisualNodeId parentId) {
    VisualNode* parent = GetNode(parentId);
    if (!parent) {
        return false;
    }
    for (VisualNodeId childId : parent->children) {
        if (VisualNode* child = GetNode(childId)) {
            child->parent = VisualNodeId{};
        }
    }
    parent->children.clear();
    MarkAncestorsDirty(parentId, VisualDirty_All);
    return true;
}

bool VisualWorld::BindOwner(VisualNodeId id, ObjectRef owner, std::uint32_t callbackMask) {
    VisualNode* node = GetNode(id);
    if (!node) {
        return false;
    }
    node->scriptOwner = owner;
    node->hasScriptOwner = owner.valid();
    node->callbackMask = callbackMask;
    SyncCanvasDrawRegistration(*node);
    RefreshOwnerPin(*node);
    return true;
}

ObjectRef VisualWorld::GetOwner(VisualNodeId id) const noexcept {
    const VisualNode* node = GetNode(id);
    return node ? node->scriptOwner : ObjectRef{};
}

NativeHandle VisualWorld::CreateObjectBox() {
    std::uint32_t idx = 0u;
    if (!freeObjectBoxIndices_.empty()) {
        idx = freeObjectBoxIndices_.back();
        freeObjectBoxIndices_.pop_back();
        ObjectBoxSlot& slot = objectBoxes_[idx];
        const std::uint32_t nextGen = slot.generation + 1u;
        slot = ObjectBoxSlot{};
        slot.index = idx;
        slot.generation = (nextGen == 0u) ? 1u : nextGen;
    } else {
        idx = static_cast<std::uint32_t>(objectBoxes_.size());
        objectBoxes_.emplace_back();
        objectBoxes_.back().index = idx;
        objectBoxes_.back().generation = 1u;
    }
    ObjectBoxSlot& slot = objectBoxes_[idx];
    slot.alive = true;
    slot.nativeHandle = handleRegistry_->createBorrowed(objectBoxTypeId_, &slot, false);
    ++liveObjectBoxCount_;
    return slot.nativeHandle;
}

VisualWorld::ObjectBoxSlot* VisualWorld::ResolveObjectBox(NativeHandle handle) noexcept {
    if (!handle.valid()) {
        return nullptr;
    }
    void* raw = handleRegistry_->resolveRawFast(handle, objectBoxTypeId_);
    if (!raw) {
        return nullptr;
    }
    auto* slot = static_cast<ObjectBoxSlot*>(raw);
    if (!slot->alive || slot->nativeHandle != handle) {
        return nullptr;
    }
    return slot;
}

const VisualWorld::ObjectBoxSlot* VisualWorld::ResolveObjectBox(NativeHandle handle) const noexcept {
    if (!handle.valid()) {
        return nullptr;
    }
    void* raw = handleRegistry_->resolveRawFast(handle, objectBoxTypeId_);
    if (!raw) {
        return nullptr;
    }
    const auto* slot = static_cast<const ObjectBoxSlot*>(raw);
    if (!slot->alive || slot->nativeHandle != handle) {
        return nullptr;
    }
    return slot;
}

bool VisualWorld::IsObjectBoxHandle(NativeHandle handle) const noexcept {
    return ResolveObjectBox(handle) != nullptr;
}

void VisualWorld::RefreshObjectBoxPin(ObjectBoxSlot& slot) noexcept {
    slot.pinnedValueRoot.reset();
    if (!managedHeap_) {
        return;
    }
    if (const auto* ov = std::get_if<ObjectRef>(&slot.value); ov && ov->valid() && managedHeap_->isAlive(*ov)) {
        slot.pinnedValueRoot = managedHeap_->retain(*ov);
    }
}

bool VisualWorld::BindObjectBox(NativeHandle handle, const rs_rt::Value& val, std::uint32_t flags) {
    ObjectBoxSlot* slot = ResolveObjectBox(handle);
    if (!slot) {
        return false;
    }
    if (flags == 1u) {
        ObjectRef ref{};
        if (const auto* ov = std::get_if<ObjectRef>(&val); ov && ov->valid()) {
            ref = *ov;
        }
        slot->ownerBox = ref;
    } else {
        slot->value = val;
        RefreshObjectBoxPin(*slot);
    }
    return true;
}

rs_rt::Value VisualWorld::GetObjectBoxValue(NativeHandle handle) const noexcept {
    const ObjectBoxSlot* slot = ResolveObjectBox(handle);
    if (!slot) {
        return rs_rt::Value{rs_rt::NullObject{}};
    }
    if (const auto* ov = std::get_if<ObjectRef>(&slot->value)) {
        if (managedHeap_ && (!ov->valid() || !managedHeap_->isAlive(*ov))) {
            return rs_rt::Value{rs_rt::NullObject{}};
        }
    }
    return slot->value;
}

bool VisualWorld::DestroyObjectBox(NativeHandle handle) noexcept {
    ObjectBoxSlot* slot = ResolveObjectBox(handle);
    if (!slot) {
        return false;
    }
    slot->pinnedValueRoot.reset();
    if (slot->nativeHandle.valid()) {
        (void)handleRegistry_->release(slot->nativeHandle);
        slot->nativeHandle = NativeHandle{};
    }
    slot->alive = false;
    slot->value = rs_rt::Value{};
    slot->ownerBox = ObjectRef{};
    freeObjectBoxIndices_.push_back(slot->index);
    if (liveObjectBoxCount_ > 0u) {
        --liveObjectBoxCount_;
    }
    return true;
}

std::size_t VisualWorld::SweepDeadObjectBoxes() noexcept {
    if (!managedHeap_ || liveObjectBoxCount_ == 0u) {
        return 0u;
    }
    std::size_t swept = 0u;
    for (std::size_t i = 0u; i < objectBoxes_.size(); ++i) {
        ObjectBoxSlot& slot = objectBoxes_[i];
        if (!slot.alive || !slot.ownerBox.valid() || managedHeap_->isAlive(slot.ownerBox)) {
            continue;
        }
        slot.pinnedValueRoot.reset();
        if (slot.nativeHandle.valid()) {
            (void)handleRegistry_->release(slot.nativeHandle);
            slot.nativeHandle = NativeHandle{};
        }
        slot.alive = false;
        slot.value = rs_rt::Value{};
        slot.ownerBox = ObjectRef{};
        freeObjectBoxIndices_.push_back(slot.index);
        if (liveObjectBoxCount_ > 0u) {
            --liveObjectBoxCount_;
        }
        ++swept;
    }
    return swept;
}

bool VisualWorld::SetSize(VisualNodeId id, float width, float height) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (SameFloatOrNaN(node->layout.width, width) &&
        SameFloatOrNaN(node->layout.height, height)) {
        return true;
    }
    node->layout.width = width;
    node->layout.height = height;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetMinMaxSize(VisualNodeId id, float minW, float minH, float maxW, float maxH) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nextMinW = IsFinitePositive(minW) ? minW : 0.0f;
    const float nextMinH = IsFinitePositive(minH) ? minH : 0.0f;
    const float nextMaxW = (std::isnan(maxW) || maxW < 0.0f) ? std::numeric_limits<float>::infinity() : maxW;
    const float nextMaxH = (std::isnan(maxH) || maxH < 0.0f) ? std::numeric_limits<float>::infinity() : maxH;
    if (node->layout.minWidth == nextMinW &&
        node->layout.minHeight == nextMinH &&
        node->layout.maxWidth == nextMaxW &&
        node->layout.maxHeight == nextMaxH) {
        return true;
    }
    node->layout.minWidth = nextMinW;
    node->layout.minHeight = nextMinH;
    node->layout.maxWidth = nextMaxW;
    node->layout.maxHeight = nextMaxH;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetMargin(VisualNodeId id, float l, float t, float r, float b) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const Thickness next{l, t, r, b};
    if (SameThicknessExact(node->layout.margin, next)) {
        return true;
    }
    node->layout.margin = next;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetPadding(VisualNodeId id, float l, float t, float r, float b) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const Thickness next{l, t, r, b};
    if (SameThicknessExact(node->layout.padding, next)) {
        return true;
    }
    node->layout.padding = next;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetAlignment(VisualNodeId id, HorizontalAlignment hAlign, VerticalAlignment vAlign) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.hAlign == hAlign && node->layout.vAlign == vAlign) {
        return true;
    }
    node->layout.hAlign = hAlign;
    node->layout.vAlign = vAlign;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetVisibility(VisualNodeId id, Visibility vis) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.visibility == vis) {
        return true;
    }
    node->layout.visibility = vis;
    MarkAncestorsDirty(id, VisualDirty_All);
    return true;
}

bool VisualWorld::SetOpacity(VisualNodeId id, float opacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nextOp = std::clamp(opacity, 0.0f, 1.0f);
    if (node->layout.opacity == nextOp) {
        return true;
    }
    node->layout.opacity = nextOp;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetZIndex(VisualNodeId id, std::int32_t zIndex) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.zIndex == zIndex) {
        return true;
    }
    node->layout.zIndex = zIndex;
    MarkAncestorsDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetClipToBounds(VisualNodeId id, bool clip) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.clipToBounds == clip) {
        return true;
    }
    node->layout.clipToBounds = clip;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetInteractiveFlags(
    VisualNodeId id,
    bool enabled,
    bool hitTestVisible,
    bool focusable) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->layout.isEnabled = enabled;
    node->layout.isHitTestVisible = hitTestVisible;
    node->layout.isFocusable = focusable;
    return true;
}

bool VisualWorld::SetHitTestBorderOnly(
    VisualNodeId id,
    bool borderOnly) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->layout.hitTestBorderOnly = borderOnly;
    return true;
}

bool VisualWorld::SetCursor(VisualNodeId id, CursorKind cursor) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->cursor = cursor;
    node->layout.hasExplicitCursor = true;
    return true;
}

CursorKind VisualWorld::GetCursor(VisualNodeId id) const noexcept {
    const VisualNode* node = GetNode(id);
    return node ? node->cursor : CursorKind::Arrow;
}

CursorKind VisualWorld::EffectiveCursor(VisualNodeId id) const noexcept {
    VisualNodeId cur = id;
    std::size_t hops = 0u;
    const std::size_t maxHops = liveCount_ + 1u;
    while (cur.IsValid() && hops < maxHops) {
        const VisualNode* node = GetNode(cur);
        if (!node) {
            break;
        }
        if (node->layout.hasExplicitCursor) {
            return node->cursor;
        }
        cur = node->parent;
        ++hops;
    }
    return CursorKind::Arrow;
}

bool VisualWorld::SetTextInputNode(VisualNodeId id, bool isTextInput) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->layout.isTextInput = isTextInput;
    return true;
}

bool VisualWorld::SetXYFocusTarget(
    VisualNodeId id,
    FocusDirection dir,
    VisualNodeId target) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    std::size_t slot = 4u;
    switch (dir) {
        case FocusDirection::Left: slot = 0u; break;
        case FocusDirection::Right: slot = 1u; break;
        case FocusDirection::Up: slot = 2u; break;
        case FocusDirection::Down: slot = 3u; break;
        default: return false;
    }
    const VisualNodeId sanitized = (target.IsValid() && IsAlive(target)) ? target : VisualNodeId{};
    if (!sanitized.IsValid() && !node->HasExtras()) {
        return true;
    }
    node->EnsureExtras().xyFocusTargets[slot] = sanitized;
    return true;
}

VisualNodeId VisualWorld::GetXYFocusTarget(
    VisualNodeId id,
    FocusDirection dir) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node || !node->HasExtras()) {
        return VisualNodeId{};
    }
    std::size_t slot = 4u;
    switch (dir) {
        case FocusDirection::Left: slot = 0u; break;
        case FocusDirection::Right: slot = 1u; break;
        case FocusDirection::Up: slot = 2u; break;
        case FocusDirection::Down: slot = 3u; break;
        default: return VisualNodeId{};
    }
    const VisualNodeId target = node->extras->xyFocusTargets[slot];
    return (target.IsValid() && IsAlive(target)) ? target : VisualNodeId{};
}

bool VisualWorld::SetLayoutMode(
    VisualNodeId id,
    LayoutMode mode,
    float p0,
    float p1,
    std::int32_t i0,
    std::int32_t i1) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.layoutMode == mode &&
        SameFloatOrNaN(node->layout.layoutParam0, p0) &&
        SameFloatOrNaN(node->layout.layoutParam1, p1) &&
        node->layout.layoutInt0 == i0 &&
        node->layout.layoutInt1 == i1) {
        return true;
    }
    node->layout.layoutMode = mode;
    node->layout.layoutParam0 = p0;
    node->layout.layoutParam1 = p1;
    node->layout.layoutInt0 = i0;
    node->layout.layoutInt1 = i1;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::GridClearDefs(VisualNodeId id) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->HasGridDefs()) {
        node->EnsureGridDefs().rowDefs.clear();
        node->EnsureGridDefs().colDefs.clear();
    }
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::GridAddRowDef(VisualNodeId id, GridUnitType unit, float value) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->EnsureGridDefs().rowDefs.push_back(VisualGridLength{unit, value});
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::GridAddColDef(VisualNodeId id, GridUnitType unit, float value) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->EnsureGridDefs().colDefs.push_back(VisualGridLength{unit, value});
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetGridCell(
    VisualNodeId id,
    std::int32_t row,
    std::int32_t col,
    std::int32_t rowSpan,
    std::int32_t colSpan) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const std::int32_t r0 = std::max<std::int32_t>(0, row);
    const std::int32_t c0 = std::max<std::int32_t>(0, col);
    const std::int32_t rs = std::max<std::int32_t>(1, rowSpan);
    const std::int32_t cs = std::max<std::int32_t>(1, colSpan);
    if (node->layout.gridRow == r0 &&
        node->layout.gridCol == c0 &&
        node->layout.gridRowSpan == rs &&
        node->layout.gridColSpan == cs) {
        return true;
    }
    node->layout.gridRow = r0;
    node->layout.gridCol = c0;
    node->layout.gridRowSpan = rs;
    node->layout.gridColSpan = cs;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetDock(VisualNodeId id, Dock dock) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.dock == dock) {
        return true;
    }
    node->layout.dock = dock;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetCanvasOffsets(VisualNodeId id, float l, float t, float r, float b) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (SameFloatOrNaN(node->layout.canvasLeft, l) &&
        SameFloatOrNaN(node->layout.canvasTop, t) &&
        SameFloatOrNaN(node->layout.canvasRight, r) &&
        SameFloatOrNaN(node->layout.canvasBottom, b)) {
        return true;
    }
    node->layout.canvasLeft = l;
    node->layout.canvasTop = t;
    node->layout.canvasRight = r;
    node->layout.canvasBottom = b;
    MarkAncestorsDirty(id, VisualDirty_Layout);
    return true;
}

bool VisualWorld::SetScrollOffsets(VisualNodeId id, float ox, float oy) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->layout.scrollOffsetX == ox && node->layout.scrollOffsetY == oy) {
        return true;
    }
    node->layout.scrollOffsetX = ox;
    node->layout.scrollOffsetY = oy;
    MarkDirty(id, VisualDirty_All);
    return true;
}

float VisualWorld::GetLayoutRectScalar(VisualNodeId id, VisualLayoutRectQuery which) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node) return 0.0f;
    switch (which) {
    case VisualLayoutRectQuery::X: return node->layout.layoutRect.x;
    case VisualLayoutRectQuery::Y: return node->layout.layoutRect.y;
    case VisualLayoutRectQuery::Width: return node->layout.layoutRect.width;
    case VisualLayoutRectQuery::Height: return node->layout.layoutRect.height;
    case VisualLayoutRectQuery::DesiredWidth: return node->layout.desiredSize.width;
    case VisualLayoutRectQuery::DesiredHeight: return node->layout.desiredSize.height;
    case VisualLayoutRectQuery::ScrollExtentWidth: return node->layout.scrollExtent.width;
    case VisualLayoutRectQuery::ScrollExtentHeight: return node->layout.scrollExtent.height;
    case VisualLayoutRectQuery::ViewportX:
    case VisualLayoutRectQuery::ViewportY:
    case VisualLayoutRectQuery::ViewportWidth:
    case VisualLayoutRectQuery::ViewportHeight: {
        Rect bounds = node->layout.layoutRect;
        if (node->layout.hasPerspective3D) {
            bounds = node->WorldMatrix3D().TransformRectBounds(bounds);
        } else if (!node->layout.worldTransform.IsIdentity()) {
            bounds = node->layout.worldTransform.TransformRectBounds(bounds);
        }
        switch (which) {
        case VisualLayoutRectQuery::ViewportX: return bounds.x;
        case VisualLayoutRectQuery::ViewportY: return bounds.y;
        case VisualLayoutRectQuery::ViewportWidth: return bounds.width;
        case VisualLayoutRectQuery::ViewportHeight: return bounds.height;
        default: break;
        }
        return 0.0f;
    }
    }
    return 0.0f;
}

bool VisualWorld::TryScreenToLocal(VisualNodeId id, Point viewportPoint, Point& outLocal) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node) {
        outLocal = Point{};
        return false;
    }
    Point worldPt = viewportPoint;
    if (node->layout.hasPerspective3D) {
        if (!node->WorldMatrix3D().InverseProjectScreenToLocalPlane(viewportPoint, worldPt)) {
            outLocal = Point{};
            return false;
        }
    } else if (!node->layout.worldTransform.IsIdentity()) {
        Matrix2D invM{};
        if (!node->layout.worldTransform.TryInvert(invM)) {
            outLocal = Point{};
            return false;
        }
        worldPt = invM.TransformPoint(viewportPoint);
    }
    outLocal = Point{
        worldPt.x - node->layout.layoutRect.x,
        worldPt.y - node->layout.layoutRect.y};
    return std::isfinite(outLocal.x) && std::isfinite(outLocal.y);
}

Point VisualWorld::ScreenToLocal(VisualNodeId id, Point viewportPoint) const noexcept {
    Point local{};
    if (TryScreenToLocal(id, viewportPoint, local)) {
        return local;
    }
    const VisualNode* node = GetNode(id);
    if (!node) {
        return Point{};
    }
    return Point{
        viewportPoint.x - node->layout.layoutRect.x,
        viewportPoint.y - node->layout.layoutRect.y};
}

bool VisualWorld::SetBoxStyle(
    VisualNodeId id,
    std::uint32_t bgRgba,
    std::uint32_t borderRgba,
    float btL,
    float btT,
    float btR,
    float btB,
    float crTL,
    float crTR,
    float crBR,
    float crBL) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const Thickness nextBt{btL, btT, btR, btB};
    const CornerRadius nextCr{crTL, crTR, crBR, crBL};
    if (node->box.bgRgba == bgRgba &&
        node->box.borderRgba == borderRgba &&
        SameThicknessExact(node->box.borderThickness, nextBt) &&
        SameCornerRadiusExact(node->box.cornerRadius, nextCr)) {
        return true;
    }
    node->box.bgRgba = bgRgba;
    node->box.borderRgba = borderRgba;
    node->box.borderThickness = nextBt;
    node->box.cornerRadius = nextCr;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetBoxColors(
    VisualNodeId id,
    std::uint32_t bgRgba,
    std::uint32_t borderRgba) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->box.bgRgba == bgRgba && node->box.borderRgba == borderRgba) {
        return true;
    }
    node->box.bgRgba = bgRgba;
    node->box.borderRgba = borderRgba;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetBorderThickness(
    VisualNodeId id,
    float l,
    float t,
    float r,
    float b) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const Thickness next{l, t, r, b};
    if (SameThicknessExact(node->box.borderThickness, next)) {
        return true;
    }
    node->box.borderThickness = next;
    MarkDirty(id, VisualDirty_Visual);
    if (node->layout.includeBorderInPadding) {
        MarkAncestorsDirty(id, VisualDirty_Layout);
    }
    return true;
}

bool VisualWorld::SetCornerRadius(
    VisualNodeId id,
    float tl,
    float tr,
    float br,
    float bl) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const CornerRadius next{tl, tr, br, bl};
    if (SameCornerRadiusExact(node->box.cornerRadius, next)) {
        return true;
    }
    node->box.cornerRadius = next;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetTransformOrigin(VisualNodeId id, float ox, float oy) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->transform2D.originX == ox && node->transform2D.originY == oy) {
        return true;
    }
    node->transform2D.originX = ox;
    node->transform2D.originY = oy;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetNodeVisualFlags(
    VisualNodeId id,
    bool suppressPadding,
    bool suppressBoxVisual,
    bool includeBorderInPadding) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool padChanged = (node->layout.suppressNativePadding != suppressPadding) ||
                            (node->layout.includeBorderInPadding != includeBorderInPadding);
    const bool boxChanged = (node->layout.suppressNativeBoxVisual != suppressBoxVisual);
    if (!padChanged && !boxChanged) {
        return true;
    }
    node->layout.suppressNativePadding = suppressPadding;
    node->layout.suppressNativeBoxVisual = suppressBoxVisual;
    node->layout.includeBorderInPadding = includeBorderInPadding;
    if (padChanged) {
        MarkAncestorsDirty(id, VisualDirty_Layout);
    }
    if (boxChanged) {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

float VisualWorld::GetNodeGeometryFloat(VisualNodeId id, std::int32_t propCode) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node) {
        return (propCode == 16 || propCode == 17) ? 0.5f : 0.0f;
    }
    switch (propCode) {
    case 0: return node->layout.margin.left;
    case 1: return node->layout.margin.top;
    case 2: return node->layout.margin.right;
    case 3: return node->layout.margin.bottom;
    case 4: return node->layout.padding.left;
    case 5: return node->layout.padding.top;
    case 6: return node->layout.padding.right;
    case 7: return node->layout.padding.bottom;
    case 8: return node->box.borderThickness.left;
    case 9: return node->box.borderThickness.top;
    case 10: return node->box.borderThickness.right;
    case 11: return node->box.borderThickness.bottom;
    case 12: return node->box.cornerRadius.topLeft;
    case 13: return node->box.cornerRadius.topRight;
    case 14: return node->box.cornerRadius.bottomRight;
    case 15: return node->box.cornerRadius.bottomLeft;
    case 16: return node->transform2D.originX;
    case 17: return node->transform2D.originY;
    case 18:
        return (node->box.borderThickness.left > 0.0f ||
                node->box.borderThickness.top > 0.0f ||
                node->box.borderThickness.right > 0.0f ||
                node->box.borderThickness.bottom > 0.0f) ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

bool VisualWorld::SetBoxGradients(VisualNodeId id, std::int32_t bgGradId, std::int32_t borderGradId) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    bool changed = false;
    const std::uint32_t bgRev = QueryGradContentRevision(*this, bgGradId);
    if (!node->box.ownsMutableBgGrad ||
        node->box.baseBgGradId != bgGradId ||
        node->box.baseBgGradRev != bgRev) {
        const bool wasOwned = node->box.ownsMutableBgGrad;
        ReleaseMutableGradIfOwned(*this, node->box.bgGradId, bgGradId, node->box.ownsMutableBgGrad);
        if (wasOwned ||
            node->box.bgGradId != bgGradId ||
            node->box.baseBgGradId != bgGradId ||
            node->box.baseBgGradRev != bgRev) {
            node->box.bgGradId = bgGradId;
            node->box.baseBgGradId = bgGradId;
            node->box.baseBgGradRev = bgRev;
            changed = true;
        }
    }
    const std::uint32_t borderRev = QueryGradContentRevision(*this, borderGradId);
    if (!node->box.ownsMutableBorderGrad ||
        node->box.baseBorderGradId != borderGradId ||
        node->box.baseBorderGradRev != borderRev) {
        const bool wasOwned = node->box.ownsMutableBorderGrad;
        ReleaseMutableGradIfOwned(*this, node->box.borderGradId, borderGradId, node->box.ownsMutableBorderGrad);
        if (wasOwned ||
            node->box.borderGradId != borderGradId ||
            node->box.baseBorderGradId != borderGradId ||
            node->box.baseBorderGradRev != borderRev) {
            node->box.borderGradId = borderGradId;
            node->box.baseBorderGradId = borderGradId;
            node->box.baseBorderGradRev = borderRev;
            changed = true;
        }
    }
    if (!changed) {
        return true;
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetBoxBrushOpacity(VisualNodeId id, float bgOpacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nextOp = std::clamp(bgOpacity, 0.0f, 1.0f);
    if (node->box.bgOpacity == nextOp) {
        return true;
    }
    node->box.bgOpacity = nextOp;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetBoxShadow(VisualNodeId id, bool isBoxShadow) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->box.isBoxShadow == isBoxShadow) {
        return true;
    }
    node->box.isBoxShadow = isBoxShadow;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetTransform2D(
    VisualNodeId id,
    float tx,
    float ty,
    float sx,
    float sy,
    float rotDeg,
    float skewX,
    float skewY,
    float originX,
    float originY) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->transform2D.tx == tx &&
        node->transform2D.ty == ty &&
        node->transform2D.sx == sx &&
        node->transform2D.sy == sy &&
        node->transform2D.rotDeg == rotDeg &&
        node->transform2D.skewX == skewX &&
        node->transform2D.skewY == skewY &&
        node->transform2D.originX == originX &&
        node->transform2D.originY == originY) {
        return true;
    }
    node->transform2D.tx = tx;
    node->transform2D.ty = ty;
    node->transform2D.sx = sx;
    node->transform2D.sy = sy;
    node->transform2D.rotDeg = rotDeg;
    node->transform2D.skewX = skewX;
    node->transform2D.skewY = skewY;
    node->transform2D.originX = originX;
    node->transform2D.originY = originY;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetBlendMode(VisualNodeId id, BlendingMode mode) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->transform2D.blendMode == mode) return true;
    node->transform2D.blendMode = mode;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetLayoutTransform2D(
    VisualNodeId id,
    float sx,
    float sy,
    float rotDeg,
    float skewX,
    float skewY) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    VisualLayoutTransform2D& lt = node->layout.layoutTransform2D;
    const float safeSx = std::isfinite(sx) ? sx : 1.0f;
    const float safeSy = std::isfinite(sy) ? sy : 1.0f;
    const float safeRot = std::isfinite(rotDeg) ? rotDeg : 0.0f;
    const float safeSkX = std::isfinite(skewX) ? skewX : 0.0f;
    const float safeSkY = std::isfinite(skewY) ? skewY : 0.0f;
    const bool nextHas =
        std::fabs(safeSx - 1.0f) > 1e-6f ||
        std::fabs(safeSy - 1.0f) > 1e-6f ||
        std::fabs(safeRot) > 1e-6f ||
        std::fabs(safeSkX) > 1e-6f ||
        std::fabs(safeSkY) > 1e-6f;
    if (node->layout.hasLayoutTransform == nextHas &&
        std::fabs(lt.sx - safeSx) <= 1e-6f &&
        std::fabs(lt.sy - safeSy) <= 1e-6f &&
        std::fabs(lt.rotDeg - safeRot) <= 1e-6f &&
        std::fabs(lt.skewX - safeSkX) <= 1e-6f &&
        std::fabs(lt.skewY - safeSkY) <= 1e-6f) {
        return true;
    }
    lt.sx = safeSx;
    lt.sy = safeSy;
    lt.rotDeg = safeRot;
    lt.skewX = safeSkX;
    lt.skewY = safeSkY;
    node->layout.hasLayoutTransform = nextHas;
    node->customScalars[1] = safeSx;
    node->customScalars[2] = safeSy;
    node->customScalars[3] = safeRot;
    node->layout.hasValidMeasure = false;
    node->layout.hasValidArrange = false;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetLayoutTransform(
    VisualNodeId id,
    float sx,
    float sy,
    float rotDeg,
    bool enabled) noexcept {
    if (!enabled) {
        return SetLayoutTransform2D(id, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    }
    VisualNode* node = GetNode(id);
    if (!node) return false;
    VisualLayoutTransform2D& lt = node->layout.layoutTransform2D;
    const float safeSx = std::isfinite(sx) ? sx : 1.0f;
    const float safeSy = std::isfinite(sy) ? sy : 1.0f;
    const float safeRot = std::isfinite(rotDeg) ? rotDeg : 0.0f;
    if (node->layout.hasLayoutTransform &&
        std::fabs(lt.sx - safeSx) <= 1e-6f &&
        std::fabs(lt.sy - safeSy) <= 1e-6f &&
        std::fabs(lt.rotDeg - safeRot) <= 1e-6f &&
        std::fabs(lt.skewX) <= 1e-6f &&
        std::fabs(lt.skewY) <= 1e-6f) {
        return true;
    }
    lt.sx = safeSx;
    lt.sy = safeSy;
    lt.rotDeg = safeRot;
    lt.skewX = 0.0f;
    lt.skewY = 0.0f;
    node->layout.hasLayoutTransform = true;
    node->customScalars[1] = safeSx;
    node->customScalars[2] = safeSy;
    node->customScalars[3] = safeRot;
    node->layout.hasValidMeasure = false;
    node->layout.hasValidArrange = false;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetTransform3D(
    VisualNodeId id,
    float rx,
    float ry,
    float rz,
    float tx,
    float ty,
    float tz,
    float camDist) noexcept {
    return SetTransform3DEx(
        id, rx, ry, rz, tx, ty, tz,
        1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f,
        camDist, false);
}

bool VisualWorld::SetTransform3DEx(
    VisualNodeId id,
    float rx,
    float ry,
    float rz,
    float tx,
    float ty,
    float tz,
    float sx,
    float sy,
    float sz,
    float cx,
    float cy,
    float cz,
    float camDist,
    bool useExplicitCenter) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float safeSx = std::isfinite(sx) ? sx : 1.0f;
    const float safeSy = std::isfinite(sy) ? sy : 1.0f;
    const float safeSz = std::isfinite(sz) ? sz : 1.0f;
    const float safeCx = std::isfinite(cx) ? cx : 0.0f;
    const float safeCy = std::isfinite(cy) ? cy : 0.0f;
    const float safeCz = std::isfinite(cz) ? cz : 0.0f;
    const bool effEnabled =
        std::fabs(rx) > 1e-6f || std::fabs(ry) > 1e-6f || std::fabs(rz) > 1e-6f ||
        std::fabs(tx) > 1e-6f || std::fabs(ty) > 1e-6f || std::fabs(tz) > 1e-6f ||
        std::fabs(safeSx - 1.0f) > 1e-6f || std::fabs(safeSy - 1.0f) > 1e-6f || std::fabs(safeSz - 1.0f) > 1e-6f ||
        camDist > 0.0f;
    if (!node->HasSpatial3D() && !effEnabled) {
        return true;
    }
    auto& t3d = node->EnsureSpatial3D().transform3D;
    if (t3d.enabled == effEnabled &&
        t3d.rx == rx && t3d.ry == ry && t3d.rz == rz &&
        t3d.tx == tx && t3d.ty == ty && t3d.tz == tz &&
        t3d.sx == safeSx && t3d.sy == safeSy && t3d.sz == safeSz &&
        t3d.cx == safeCx && t3d.cy == safeCy && t3d.cz == safeCz &&
        t3d.camDist == camDist && t3d.useExplicitCenter == useExplicitCenter) {
        return true;
    }
    t3d.rx = rx;
    t3d.ry = ry;
    t3d.rz = rz;
    t3d.tx = tx;
    t3d.ty = ty;
    t3d.tz = tz;
    t3d.sx = safeSx;
    t3d.sy = safeSy;
    t3d.sz = safeSz;
    t3d.cx = safeCx;
    t3d.cy = safeCy;
    t3d.cz = safeCz;
    t3d.camDist = camDist;
    t3d.useExplicitCenter = useExplicitCenter;
    t3d.enabled = effEnabled;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetEffect(
    VisualNodeId id,
    UIEffectKind kind,
    float radius,
    float depth,
    float dirDeg,
    std::uint32_t colorRgba,
    float opacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (!node->HasEffectMask() && kind == UIEffectKind::None) {
        return true;
    }
    auto& eff = node->EnsureEffectMask().effect;
    if (eff.kind == kind &&
        eff.radius == radius &&
        eff.depth == depth &&
        eff.dirDeg == dirDeg &&
        eff.colorRgba == colorRgba &&
        eff.opacity == opacity) {
        return true;
    }
    eff.kind = kind;
    eff.radius = radius;
    eff.depth = depth;
    eff.dirDeg = dirDeg;
    eff.colorRgba = colorRgba;
    eff.opacity = opacity;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetOpacityMask(
    VisualNodeId id,
    bool enabled,
    std::int32_t gradId,
    std::uint32_t solidRgba,
    float opacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (!node->HasEffectMask() && !enabled) {
        return true;
    }
    auto& om = node->EnsureEffectMask().opacityMask;
    const float nextOp = std::clamp(opacity, 0.0f, 1.0f);
    if (om.enabled == enabled &&
        (!enabled || (om.gradId == gradId && om.solidRgba == solidRgba && om.opacity == nextOp))) {
        return true;
    }
    const bool gradChanged = (om.gradId != gradId) || !enabled;
    om.enabled = enabled;
    om.gradId = gradId;
    om.solidRgba = solidRgba;
    om.opacity = nextOp;
    if (gradChanged) {
        om.stopOffsets.fill(std::numeric_limits<float>::quiet_NaN());
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetText(
    VisualNodeId id,
    std::string_view text,
    std::string_view fontFamily,
    float fontSize,
    std::uint32_t fgRgba,
    TextWrapping wrap,
    TextAlignment align,
    TextTrimming trim) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool hadText = node->HasTextData();
    auto& txt = node->EnsureTextData();
    const float nextSize = (fontSize > 0.0f) ? fontSize : 14.0f;
    if (hadText &&
        txt.text == text &&
        txt.fontFamily == fontFamily &&
        txt.fontSize == nextSize &&
        txt.fgRgba == fgRgba &&
        txt.wrap == wrap &&
        txt.align == align &&
        txt.trim == trim) {
        return true;
    }
    const bool layoutChanged =
        !hadText ||
        txt.text != text ||
        txt.fontFamily != fontFamily ||
        std::fabs(txt.fontSize - nextSize) > 1e-4f ||
        txt.wrap != wrap ||
        txt.trim != trim;
    if (layoutChanged) {
        txt.InvalidateLayoutCache();
    }
    txt.text.assign(text);
    txt.fontFamily.assign(fontFamily);
    txt.fontSize = nextSize;
    txt.fgRgba = fgRgba;
    txt.wrap = wrap;
    txt.align = align;
    txt.trim = trim;
    if (layoutChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetTextMetrics(
    VisualNodeId id,
    float lineHeight,
    float charSpacing,
    std::int32_t maxLines,
    std::int32_t decorations) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool hadText = node->HasTextData();
    auto& txt = node->EnsureTextData();
    if (hadText &&
        txt.lineHeight == lineHeight &&
        txt.charSpacing == charSpacing &&
        txt.maxLines == maxLines &&
        txt.decorations == decorations) {
        return true;
    }
    const bool layoutChanged =
        !hadText ||
        std::fabs(txt.lineHeight - lineHeight) > 1e-4f ||
        std::fabs(txt.charSpacing - charSpacing) > 1e-4f ||
        txt.maxLines != maxLines;
    if (layoutChanged) {
        txt.InvalidateLayoutCache();
    }
    txt.lineHeight = lineHeight;
    txt.charSpacing = charSpacing;
    txt.maxLines = maxLines;
    txt.decorations = decorations;
    if (layoutChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetTextStyle(
    VisualNodeId id,
    int fontWeight,
    bool fontItalic,
    std::int32_t fgGradId) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool hadText = node->HasTextData();
    auto& txt = node->EnsureTextData();
    const int nextWeight = (fontWeight > 0) ? fontWeight : 400;
    if (hadText &&
        txt.fontWeight == nextWeight &&
        txt.fontItalic == fontItalic &&
        txt.fgGradId == fgGradId) {
        return true;
    }
    const bool layoutChanged =
        !hadText ||
        txt.fontWeight != nextWeight ||
        txt.fontItalic != fontItalic;
    if (layoutChanged) {
        txt.InvalidateLayoutCache();
    }
    txt.fontWeight = nextWeight;
    txt.fontItalic = fontItalic;
    txt.fgGradId = fgGradId;
    if (layoutChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetTextBrushOpacity(VisualNodeId id, float fgOpacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nextOp = std::clamp(fgOpacity, 0.0f, 1.0f);
    if (!node->HasTextData() && nextOp == 1.0f) {
        return true;
    }
    auto& txt = node->EnsureTextData();
    if (txt.fgOpacity == nextOp) {
        return true;
    }
    txt.fgOpacity = nextOp;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::ClearTextSpans(VisualNodeId id) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (node->HasTextData() && !node->Text().richSpans.empty()) {
        auto& txt = node->EnsureTextData();
        txt.richSpans.clear();
        txt.InvalidateLayoutCache();
        MarkAncestorsDirty(id, VisualDirty_All);
    }
    return true;
}

bool VisualWorld::AddTextSpan(
    VisualNodeId id,
    std::string_view text,
    std::string_view fontFamily,
    float fontSize,
    int fontWeight,
    std::int8_t fontItalic,
    std::uint32_t fgRgba,
    bool hasFg,
    std::int32_t decorations) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    VisualTextSpan span{};
    span.text.assign(text);
    span.fontFamily.assign(fontFamily);
    span.fontSize = fontSize;
    span.fontWeight = fontWeight;
    span.fontItalic = fontItalic;
    span.fgRgba = fgRgba;
    span.hasFg = hasFg;
    span.decorations = decorations;
    auto& txtRef = node->EnsureTextData();
    txtRef.richSpans.push_back(std::move(span));
    txtRef.InvalidateLayoutCache();
    MarkAncestorsDirty(id, VisualDirty_All);
    return true;
}

const TextLayoutResult* VisualWorld::ResolveOrComputeNodeTextLayout(
    const VisualNode& node,
    float maxWidth,
    float maxHeight,
    UIResourceStore* store,
    TextLayoutResult* optScratchFallback) {
    const VisualTextData& txt = node.Text();
    if (!store) {
        if (!optScratchFallback) {
            return nullptr;
        }
        *optScratchFallback = TextLayoutResult{};
        const float safeFont = (txt.fontSize > 1.0f) ? txt.fontSize : 14.0f;
        optScratchFallback->totalWidth = static_cast<float>(txt.text.size()) * safeFont * 0.6f;
        optScratchFallback->totalHeight = safeFont * 1.25f;
        return optScratchFallback;
    }
    const std::uint64_t fontRev = store->Fonts().Revision();
    if (node.HasTextData() &&
        txt.hasCachedLayout &&
        txt.cachedRtl == node.layout.effectiveRtl &&
        txt.cachedFontRev == fontRev &&
        std::fabs(txt.cachedMaxW - maxWidth) <= 1e-3f &&
        (std::fabs(txt.cachedMaxH - maxHeight) <= 1e-3f ||
         (txt.trim == TextTrimming::None &&
          maxHeight >= txt.cachedLayout.totalHeight - 1e-3f &&
          txt.cachedMaxH >= txt.cachedLayout.totalHeight - 1e-3f))) {
        return &txt.cachedLayout;
    }
    TextLayoutResult computed{};
    if (!txt.richSpans.empty()) {
        std::vector<RichTextRunInput> runs;
        runs.reserve(txt.richSpans.size());
        for (const VisualTextSpan& sp : txt.richSpans) {
            RichTextRunInput r{};
            r.text = sp.text;
            r.fontFamily = sp.fontFamily;
            r.fontSize = sp.fontSize;
            r.fontWeight = sp.fontWeight;
            r.fontItalic = sp.fontItalic;
            r.fgRgba = sp.fgRgba;
            r.hasFg = sp.hasFg;
            r.decorations = sp.decorations;
            runs.push_back(r);
        }
        computed = store->Fonts().MeasureRichLayout(
            runs,
            txt.fontFamily,
            txt.fontSize,
            txt.fontWeight,
            txt.fontItalic,
            maxWidth,
            txt.wrap,
            txt.charSpacing,
            txt.lineHeight,
            node.layout.effectiveRtl,
            txt.trim,
            maxHeight);
    } else {
        computed = store->Fonts().MeasureLayout(
            txt.text,
            txt.fontFamily,
            txt.fontSize,
            maxWidth,
            txt.wrap,
            txt.charSpacing,
            txt.fontWeight,
            txt.fontItalic,
            txt.lineHeight,
            node.layout.effectiveRtl,
            txt.trim,
            maxHeight);
    }
    if (node.HasTextData()) {
        txt.cachedLayout = std::move(computed);
        txt.cachedMaxW = maxWidth;
        txt.cachedMaxH = maxHeight;
        txt.cachedRtl = node.layout.effectiveRtl;
        txt.cachedFontRev = fontRev;
        txt.hasCachedLayout = true;
        return &txt.cachedLayout;
    }
    if (optScratchFallback) {
        *optScratchFallback = std::move(computed);
        return optScratchFallback;
    }
    return nullptr;
}

const TextLayoutResult* VisualWorld::GetOrComputeTextLayout(
    const VisualNode& node,
    float maxWidth,
    float maxHeight,
    TextLayoutResult* optScratchFallback) const {
    return ResolveOrComputeNodeTextLayout(
        node,
        maxWidth,
        maxHeight,
        const_cast<VisualWorld*>(this)->ResourceStore(),
        optScratchFallback);
}

TextLayoutResult VisualWorld::LayoutTextNode(const VisualNode& node, float maxWidth) const {
    TextLayoutResult fallback{};
    const TextLayoutResult* res = GetOrComputeTextLayout(node, maxWidth, 1000000.0f, &fallback);
    if (!res) {
        return TextLayoutResult{};
    }
    if (res == &fallback) {
        return fallback;
    }
    return *res;
}

Size VisualWorld::MeasureTextNode(const VisualNode& node, float maxWidth) const {
    const VisualTextData& txt = node.Text();
    if (txt.text.empty() && txt.richSpans.empty()) {
        const float safeFont = std::max(1.0f, txt.fontSize);
        return Size{0.0f, (txt.lineHeight > 0.0f) ? std::max(safeFont * 1.25f, txt.lineHeight) : (safeFont * 1.25f)};
    }
    TextLayoutResult fallback{};
    const TextLayoutResult* res = GetOrComputeTextLayout(node, maxWidth, 1000000.0f, &fallback);
    return res ? Size{res->totalWidth, res->totalHeight} : Size{};
}

bool VisualWorld::SetTextSelection(
    VisualNodeId id,
    std::int32_t selStartCp,
    std::int32_t selLenCp,
    std::int32_t caretCp,
    bool showCaret,
    std::uint32_t selRgba,
    std::uint32_t caretRgba) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    if (!node->HasTextData() && selLenCp == 0 && !showCaret && caretCp < 0) {
        return true;
    }
    auto& txt = node->EnsureTextData();
    if (txt.selStartCp == selStartCp &&
        txt.selLenCp == selLenCp &&
        txt.caretCp == caretCp &&
        txt.showCaret == showCaret &&
        txt.selRgba == selRgba &&
        txt.caretRgba == caretRgba) {
        return true;
    }
    txt.selStartCp = selStartCp;
    txt.selLenCp = selLenCp;
    txt.caretCp = caretCp;
    txt.showCaret = showCaret;
    txt.selRgba = selRgba;
    txt.caretRgba = caretRgba;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

Size VisualWorld::MeasureText(
    std::string_view text,
    std::string_view fontFamily,
    float fontSize,
    float maxWidth,
    TextWrapping wrap,
    float charSpacing) const {
    if (text.empty()) {
        return Size{0.0f, 0.0f};
    }
    UIResourceStore* store = const_cast<VisualWorld*>(this)->ResourceStore();
    if (store) {
        const TextLayoutResult res = store->Fonts().MeasureLayout(
            text, fontFamily, fontSize, maxWidth, wrap, charSpacing);
        return Size{res.totalWidth, res.totalHeight};
    }
    const float safeFont = (fontSize > 1.0f) ? fontSize : 14.0f;
    return Size{static_cast<float>(text.size()) * safeFont * 0.6f, safeFont * 1.25f};
}

std::int32_t VisualWorld::HitTestTextCodePoint(VisualNodeId id, float localX, float localY) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node) {
        return 0;
    }
    const VisualTextData& txt = node->Text();
    if (txt.text.empty() && txt.richSpans.empty()) {
        return 0;
    }
    const float padL = std::max(0.0f, node->layout.padding.left);
    const float padT = std::max(0.0f, node->layout.padding.top);
    const float padR = std::max(0.0f, node->layout.padding.right);
    const float boxW = std::max(0.0f, node->layout.layoutRect.width - padL - padR);
    const float tx = localX - padL;
    const float ty = localY - padT;
    const float maxW = (txt.wrap == TextWrapping::NoWrap && txt.trim == TextTrimming::None)
        ? 1000000.0f
        : std::max(1.0f, boxW);
    TextLayoutResult fallback{};
    const TextLayoutResult* layoutPtr = GetOrComputeTextLayout(*node, maxW, 1000000.0f, &fallback);
    if (!layoutPtr || layoutPtr->lines.empty()) {
        return 0;
    }
    const TextLayoutResult& layout = *layoutPtr;

    const TextLineMetrics* chosenLine = &layout.lines.back();
    if (ty <= layout.lines.front().topY + layout.lines.front().lineHeight) {
        chosenLine = &layout.lines.front();
    } else {
        for (const TextLineMetrics& line : layout.lines) {
            if (ty <= line.topY + line.lineHeight) {
                chosenLine = &line;
                break;
            }
        }
    }

    const float alignDx = ComputeAlignedLineOffsetX(
        txt.align,
        node->layout.effectiveRtl,
        boxW,
        chosenLine->width,
        chosenLine->endedByNewline);

    const std::size_t lineBegin = std::min(chosenLine->firstGlyphIndex, layout.glyphs.size());
    const std::size_t lineEnd = std::min(lineBegin + chosenLine->glyphCount, layout.glyphs.size());
    for (std::size_t i = lineBegin; i < lineEnd; ++i) {
        const PositionedGlyph& g = layout.glyphs[i];
        const float midX = g.penX + alignDx + g.advanceX * 0.5f;
        if (tx < midX) {
            return static_cast<std::int32_t>(g.sourceCodePointIndex);
        }
    }
    if (lineEnd > lineBegin) {
        return static_cast<std::int32_t>(layout.glyphs[lineEnd - 1u].sourceCodePointIndex + 1u);
    }
    return static_cast<std::int32_t>(chosenLine->firstCodePointIndex);
}

bool VisualWorld::SetImage(
    VisualNodeId id,
    std::string_view uri,
    Stretch stretch,
    StretchDirection stretchDir,
    std::uint32_t tintRgba) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool hadImg = node->HasImageData();
    auto& img = node->EnsureImageData();
    const bool hadSpecial = img.plasma.active;
    if (hadImg && !hadSpecial &&
        img.uri == uri &&
        img.stretch == stretch &&
        img.stretchDir == stretchDir &&
        img.tintRgba == tintRgba) {
        return true;
    }
    const bool layoutChanged = !hadImg || hadSpecial || (img.uri != uri) || (img.stretch != stretch) || (img.stretchDir != stretchDir);
    img.plasma.active = false;
    img.uri.assign(uri);
    img.stretch = stretch;
    img.stretchDir = stretchDir;
    img.tintRgba = tintRgba;
    if (layoutChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetPlasmaImage(
    VisualNodeId id,
    float sx,
    float sy,
    float timeSec,
    float seed,
    std::uint32_t colorRgba,
    float vw,
    float vh,
    Stretch stretch,
    StretchDirection stretchDir,
    std::uint32_t tintRgba) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool hadImg = node->HasImageData();
    auto& img = node->EnsureImageData();
    const bool wasPlasma = img.plasma.active;
    const float clSx = std::max(4.0f, sx);
    const float clSy = std::max(4.0f, sy);
    const float clVw = std::clamp(vw, 32.0f, 512.0f);
    const float clVh = std::clamp(vh, 16.0f, 512.0f);
    if (hadImg && wasPlasma &&
        img.plasma.sx == clSx &&
        img.plasma.sy == clSy &&
        img.plasma.timeSec == timeSec &&
        img.plasma.seed == seed &&
        img.plasma.colorRgba == colorRgba &&
        img.plasma.vw == clVw &&
        img.plasma.vh == clVh &&
        img.stretch == stretch &&
        img.stretchDir == stretchDir &&
        img.tintRgba == tintRgba) {
        return true;
    }
    const bool layoutChanged =
        !hadImg || !wasPlasma ||
        img.stretch != stretch || img.stretchDir != stretchDir ||
        img.plasma.vw != clVw || img.plasma.vh != clVh;
    img.uri.clear();
    img.plasma.active = true;
    img.plasma.sx = clSx;
    img.plasma.sy = clSy;
    img.plasma.timeSec = timeSec;
    img.plasma.seed = seed;
    img.plasma.colorRgba = colorRgba;
    img.plasma.vw = clVw;
    img.plasma.vh = clVh;
    img.stretch = stretch;
    img.stretchDir = stretchDir;
    img.tintRgba = tintRgba;
    if (layoutChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetImageViewbox(
    VisualNodeId id,
    float vx,
    float vy,
    float vw,
    float vh) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nx = std::isfinite(vx) ? vx : 0.0f;
    const float ny = std::isfinite(vy) ? vy : 0.0f;
    const float nw = std::isfinite(vw) ? vw : 1.0f;
    const float nh = std::isfinite(vh) ? vh : 1.0f;
    if (!node->HasImageData() && nx == 0.0f && ny == 0.0f && nw == 1.0f && nh == 1.0f) {
        return true;
    }
    auto& img = node->EnsureImageData();
    if (img.viewboxX == nx && img.viewboxY == ny && img.viewboxW == nw && img.viewboxH == nh) {
        return true;
    }
    img.viewboxX = nx;
    img.viewboxY = ny;
    img.viewboxW = nw;
    img.viewboxH = nh;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetImageViewport(
    VisualNodeId id,
    float vpx,
    float vpy,
    float vpw,
    float vph,
    bool hasExplicit,
    bool isAbsolute) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nx = std::isfinite(vpx) ? vpx : 0.0f;
    const float ny = std::isfinite(vpy) ? vpy : 0.0f;
    const float nw = (std::isfinite(vpw) && vpw > 0.0f) ? vpw : 1.0f;
    const float nh = (std::isfinite(vph) && vph > 0.0f) ? vph : 1.0f;
    if (!node->HasImageData() && !hasExplicit && !isAbsolute && nx == 0.0f && ny == 0.0f && nw == 1.0f && nh == 1.0f) {
        return true;
    }
    auto& img = node->EnsureImageData();
    if (img.viewportX == nx && img.viewportY == ny && img.viewportW == nw && img.viewportH == nh &&
        img.hasExplicitViewport == hasExplicit && img.viewportAbsolute == isAbsolute) {
        return true;
    }
    img.viewportX = nx;
    img.viewportY = ny;
    img.viewportW = nw;
    img.viewportH = nh;
    img.hasExplicitViewport = hasExplicit;
    img.viewportAbsolute = isAbsolute;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetVisualBrushSource(
    VisualNodeId id,
    VisualNodeId sourceId,
    int alignX,
    int alignY) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const auto ax = static_cast<std::uint8_t>(std::clamp(alignX, 0, 2));
    const auto ay = static_cast<std::uint8_t>(std::clamp(alignY, 0, 2));
    if (!node->HasImageData() && !sourceId.IsValid() && ax == 1u && ay == 1u) {
        return true;
    }
    auto& img = node->EnsureImageData();
    if (img.visualBrushSource == sourceId && img.alignX == ax && img.alignY == ay) {
        return true;
    }
    img.visualBrushSource = sourceId;
    img.alignX = ax;
    img.alignY = ay;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetImageTileMode(VisualNodeId id, bool tileWrap) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    auto& img = node->EnsureImageData();
    if (img.tileWrap == tileWrap) {
        return true;
    }
    img.tileWrap = tileWrap;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetVectorShape(
    VisualNodeId id,
    VectorShapeKind shapeKind,
    std::string_view pathOrParams,
    std::uint32_t fillRgba,
    std::int32_t fillGradId,
    std::uint32_t strokeRgba,
    std::int32_t strokeGradId,
    float strokeWidth,
    Stretch stretch,
    float trimStart,
    float trimEnd) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const bool firstInit = !node->HasVectorData();
    auto& vec = node->EnsureVectorData();
    const bool geomChanged = firstInit || (vec.shapeKind != shapeKind) || (vec.pathOrParams != pathOrParams);
    const bool layoutRelevantChanged =
        geomChanged ||
        (std::fabs(vec.strokeWidth - strokeWidth) > 1e-6f) ||
        (vec.stretch != stretch) ||
        (std::fabs(vec.trimStart - trimStart) > 1e-6f) ||
        (std::fabs(vec.trimEnd - trimEnd) > 1e-6f);
    const std::uint32_t prevFillRgba = vec.fillRgba;
    const std::int32_t prevFillGrad = vec.fillGradId;
    const std::uint32_t prevStrokeRgba = vec.strokeRgba;
    const std::int32_t prevStrokeGrad = vec.strokeGradId;

    vec.shapeKind = shapeKind;
    if (geomChanged) {
        vec.pathOrParams.assign(pathOrParams);
        vec.cachedPathHash = 0u;
        vec.cachedSvgBounds = Rect{};
        vec.svgBoundsCached = false;
    }
    vec.fillRgba = fillRgba;
    bool gradRevChanged = false;
    const std::uint32_t fillRev = QueryGradContentRevision(*this, fillGradId);
    if (!vec.ownsMutableFillGrad || vec.baseFillGradId != fillGradId || vec.baseFillGradRev != fillRev) {
        if (vec.ownsMutableFillGrad || vec.baseFillGradRev != fillRev) {
            gradRevChanged = true;
        }
        ReleaseMutableGradIfOwned(*this, vec.fillGradId, fillGradId, vec.ownsMutableFillGrad);
        vec.fillGradId = fillGradId;
        vec.baseFillGradId = fillGradId;
        vec.baseFillGradRev = fillRev;
    }
    vec.strokeRgba = strokeRgba;
    const std::uint32_t strokeRev = QueryGradContentRevision(*this, strokeGradId);
    if (!vec.ownsMutableStrokeGrad || vec.baseStrokeGradId != strokeGradId || vec.baseStrokeGradRev != strokeRev) {
        if (vec.ownsMutableStrokeGrad || vec.baseStrokeGradRev != strokeRev) {
            gradRevChanged = true;
        }
        ReleaseMutableGradIfOwned(*this, vec.strokeGradId, strokeGradId, vec.ownsMutableStrokeGrad);
        vec.strokeGradId = strokeGradId;
        vec.baseStrokeGradId = strokeGradId;
        vec.baseStrokeGradRev = strokeRev;
    }
    vec.strokeWidth = strokeWidth;
    vec.stretch = stretch;
    vec.trimStart = trimStart;
    vec.trimEnd = trimEnd;

    const bool visualChanged =
        layoutRelevantChanged ||
        gradRevChanged ||
        (prevFillRgba != vec.fillRgba) ||
        (prevFillGrad != vec.fillGradId) ||
        (prevStrokeRgba != vec.strokeRgba) ||
        (prevStrokeGrad != vec.strokeGradId);
    if (!visualChanged) {
        return true;
    }
    if (layoutRelevantChanged) {
        MarkAncestorsDirty(id, VisualDirty_All);
    } else {
        MarkDirty(id, VisualDirty_Visual);
    }
    return true;
}

bool VisualWorld::SetVectorBrushOpacity(VisualNodeId id, float fillOpacity, float strokeOpacity) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    const float nf = std::clamp(fillOpacity, 0.0f, 1.0f);
    const float ns = std::clamp(strokeOpacity, 0.0f, 1.0f);
    if (!node->HasVectorData() && nf == 1.0f && ns == 1.0f) {
        return true;
    }
    auto& vec = node->EnsureVectorData();
    if (vec.fillOpacity == nf && vec.strokeOpacity == ns) {
        return true;
    }
    vec.fillOpacity = nf;
    vec.strokeOpacity = ns;
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetVectorStrokeDash(
    VisualNodeId id,
    std::string_view dashSpec,
    std::int32_t dashCap,
    std::int32_t startCap,
    std::int32_t endCap) {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    auto& vec = node->EnsureVectorData();
    vec.dashArray.clear();
    std::size_t pos = 0u;
    while (pos < dashSpec.size()) {
        while (pos < dashSpec.size() &&
               (dashSpec[pos] == ' ' || dashSpec[pos] == '\t' ||
                dashSpec[pos] == ',' || dashSpec[pos] == '\r' || dashSpec[pos] == '\n')) {
            ++pos;
        }
        if (pos >= dashSpec.size()) break;
        std::size_t endPos = pos;
        while (endPos < dashSpec.size() &&
               dashSpec[endPos] != ' ' && dashSpec[endPos] != '\t' &&
               dashSpec[endPos] != ',' && dashSpec[endPos] != '\r' && dashSpec[endPos] != '\n') {
            ++endPos;
        }
        const std::string tok(dashSpec.substr(pos, endPos - pos));
        char* parseEnd = nullptr;
        const float v = std::strtof(tok.c_str(), &parseEnd);
        if (parseEnd != tok.c_str() && std::isfinite(v) && v >= 0.0f) {
            vec.dashArray.push_back(v);
        }
        pos = endPos;
    }
    vec.dashCap = static_cast<std::uint8_t>(std::clamp(dashCap, 0, 3));
    vec.startLineCap = static_cast<std::uint8_t>(std::clamp(startCap, 0, 3));
    vec.endLineCap = static_cast<std::uint8_t>(std::clamp(endCap, 0, 3));
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::InvalidateDraw(VisualNodeId id) noexcept {
    VisualNode* node = GetNode(id);
    if (!node) return false;
    node->drawDirty = true;
    SyncCanvasDrawRegistration(*node);
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

void VisualWorld::SetCustomLayoutCallbacks(CustomMeasureCallback onMeasure, CustomArrangeCallback onArrange) {
    customMeasureCallback_ = std::move(onMeasure);
    customArrangeCallback_ = std::move(onArrange);
    if (rootId_.IsValid()) {
        MarkDirty(rootId_, VisualDirty_Layout);
    }
}

bool VisualWorld::BindEcsColumn(
    VisualNodeId nodeId,
    std::uint32_t targetProp,
    const float* columnData,
    std::size_t rowIndex,
    std::size_t columnCount) {
    if (!IsAlive(nodeId) || !columnData || rowIndex >= columnCount) {
        return false;
    }
    for (auto& existing : ecsBindings_) {
        if (existing.targetNode == nodeId && existing.targetProp == targetProp) {
            existing.columnData = columnData;
            existing.rowIndex = rowIndex;
            existing.columnCount = columnCount;
            existing.hasApplied = false;
            return true;
        }
    }
    VisualEcsColumnBinding binding{};
    binding.targetNode = nodeId;
    binding.targetProp = targetProp;
    binding.columnData = columnData;
    binding.rowIndex = rowIndex;
    binding.columnCount = columnCount;
    ecsBindings_.push_back(binding);
    return true;
}

void VisualWorld::ClearEcsBindings() noexcept {
    ecsBindings_.clear();
}

std::size_t VisualWorld::FlushTrackB() {
    std::size_t updated = 0u;
    for (auto& binding : ecsBindings_) {
        if (!binding.columnData || binding.rowIndex >= binding.columnCount) {
            continue;
        }
        VisualNode* node = GetNode(binding.targetNode);
        if (!node) {
            continue;
        }
        const float v = binding.columnData[binding.rowIndex];
        if (!std::isfinite(v) || (binding.hasApplied && v == binding.lastAppliedValue)) {
            continue;
        }
        binding.lastAppliedValue = v;
        binding.hasApplied = true;
        switch (static_cast<VisualAnimProp>(binding.targetProp)) {
            case VisualAnimProp::Opacity:
                node->layout.opacity = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::Width:
                node->layout.width = std::max(0.0f, v);
                MarkAncestorsDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
                break;
            case VisualAnimProp::Height:
                node->layout.height = std::max(0.0f, v);
                MarkAncestorsDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
                break;
            case VisualAnimProp::TranslateX:
                node->transform2D.tx = v;
                MarkDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
                break;
            case VisualAnimProp::TranslateY:
                node->transform2D.ty = v;
                MarkDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
                break;
            case VisualAnimProp::ScaleX:
                node->transform2D.sx = v;
                MarkDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
                break;
            case VisualAnimProp::ScaleY:
                node->transform2D.sy = v;
                MarkDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
                break;
            case VisualAnimProp::RotateDeg:
                node->transform2D.rotDeg = v;
                MarkDirty(
                    binding.targetNode,
                    static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
                break;
            case VisualAnimProp::CornerRadius:
                node->box.cornerRadius = CornerRadius{std::max(0.0f, v)};
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::PathTrimStart:
                node->EnsureVectorData().trimStart = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::PathTrimEnd:
                node->EnsureVectorData().trimEnd = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::EffectRadius:
                node->EnsureEffectMask().effect.radius = std::max(0.0f, v);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::EffectOpacity:
                node->EnsureEffectMask().effect.opacity = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::BrushOpacity:
                node->box.bgOpacity = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            case VisualAnimProp::FgBrushOpacity:
                node->EnsureTextData().fgOpacity = std::clamp(v, 0.0f, 1.0f);
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
            default:
                node->customScalars[binding.targetProp % 4u] = v;
                MarkDirty(binding.targetNode, VisualDirty_Visual);
                break;
        }
        ++updated;
    }
    return updated;
}

void VisualWorld::MarkDirty(VisualNodeId id, VisualDirtyFlags flags) noexcept {
    if (VisualNode* node = GetNode(id)) {
        const std::uint8_t prev = node->dirtyFlags;
        node->dirtyFlags = static_cast<std::uint8_t>(prev | flags);
        if ((flags & (VisualDirty_Structure | VisualDirty_Layout | VisualDirty_Transform)) != 0u) {
            layoutOrTransformDirty_ = true;
        }
        if ((flags & (VisualDirty_Structure | VisualDirty_Layout)) != 0u) {
            structureDirty_ = true;
            ++structureVersion_;
        } else if (!structureDirty_ && prev == VisualDirty_Clean) {
            dirtyNodes_.push_back(id);
        }
        anyDirty_ = true;
    }
}

void VisualWorld::MarkBindingPropDirty(VisualNodeId id) noexcept {
    if (dirtyBindingPropOverflow_) {
        return;
    }
    VisualNode* node = GetNode(id);
    if (!node || !node->alive || !node->hasScriptOwner || !node->scriptOwner.valid() ||
        node->inDirtyBindingPropList) {
        return;
    }
    if (dirtyBindingPropNodes_.size() >= 512u) {
        dirtyBindingPropOverflow_ = true;
        for (const VisualNodeId prevId : dirtyBindingPropNodes_) {
            if (VisualNode* prevNode = GetNode(prevId)) {
                prevNode->inDirtyBindingPropList = false;
            }
        }
        dirtyBindingPropNodes_.clear();
        return;
    }
    node->inDirtyBindingPropList = true;
    dirtyBindingPropNodes_.push_back(id);
}

std::int32_t VisualWorld::BeginConsumeDirtyBindingPropNodes() {
    consumedDirtyBindingPropNodes_.clear();
    if (dirtyBindingPropOverflow_) {
        dirtyBindingPropOverflow_ = false;
        for (const VisualNodeId id : dirtyBindingPropNodes_) {
            if (VisualNode* node = GetNode(id)) {
                node->inDirtyBindingPropList = false;
            }
        }
        dirtyBindingPropNodes_.clear();
        return -1;
    }
    for (const VisualNodeId id : dirtyBindingPropNodes_) {
        if (VisualNode* node = GetNode(id)) {
            node->inDirtyBindingPropList = false;
        }
    }
    consumedDirtyBindingPropNodes_.swap(dirtyBindingPropNodes_);
    return static_cast<std::int32_t>(consumedDirtyBindingPropNodes_.size());
}

ObjectRef VisualWorld::GetConsumedDirtyBindingPropOwner(std::size_t idx) const noexcept {
    if (idx >= consumedDirtyBindingPropNodes_.size()) {
        return ObjectRef{};
    }
    const VisualNode* node = GetNode(consumedDirtyBindingPropNodes_[idx]);
    if (!node || !node->alive || !node->hasScriptOwner) {
        return ObjectRef{};
    }
    return node->scriptOwner;
}

motion::UnifiedMotionRuntime& VisualWorld::MotionRuntime() {
    if (!motionRuntime_) {
        motionRuntime_ = std::make_unique<motion::UnifiedMotionRuntime>();
    }
    return *motionRuntime_;
}

std::shared_ptr<const motion::MotionDocumentOwner> VisualWorld::ResolveMotionDocument(std::string_view assetPath) {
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

    if (resourceStore_ != nullptr) {
        if (IStreamProvider* sp = resourceStore_->StreamProvider()) {
            if (auto stream = sp->OpenRead(key)) {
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

        std::filesystem::path directPath(key);
        bool loaded = tryReadFile(directPath);
        if (!loaded && resourceStore_ != nullptr) {
            const auto dirs = resourceStore_->AssetSearchDirectoriesSnapshot();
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

    auto owner = std::make_shared<motion::MotionDocumentOwner>();
    std::uint32_t magic = 0u;
    std::memcpy(&magic, dataPtr, sizeof(magic));

    bool ok = false;
    if (magic == motion::kAmobMagic) {
        ok = motion::DecodeAmobOwned(dataPtr, dataSize, *owner, nullptr);
    }
    if (!ok || !owner->Valid()) {
        return nullptr;
    }
    motionDocCache_[key] = owner;
    return owner;
}

bool VisualWorld::SetMotionDocument(
    VisualNodeId id,
    std::shared_ptr<const motion::MotionDocumentOwner> doc,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    VisualNode* node = GetNode(id);
    if (!node || !doc || !doc->Valid()) {
        return false;
    }
    if (node->kind != VisualKind::MotionScene) {
        node->kind = VisualKind::MotionScene;
    }

    const motion::MotionDocumentView& v = doc->View();
    if (v.artboards.empty()) {
        return false;
    }

    std::uint32_t abIdx = 0u;
    if (!artboardName.empty()) {
        const std::uint64_t wantHash = motion::HashMotionName64(artboardName);
        for (std::uint32_t i = 0u; i < v.artboards.size(); ++i) {
            if (v.artboards[i].name.nameHash64 == wantHash && v.ResolveString(v.artboards[i].name) == artboardName) {
                abIdx = i;
                break;
            }
        }
    }

    const motion::MotionArtboardDef& ab = v.artboards[abIdx];
    std::uint32_t smIdx = ab.defaultStateMachineIdx;
    if (!stateMachineName.empty()) {
        const std::uint64_t wantSmHash = motion::HashMotionName64(stateMachineName);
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

    if (!SetMotionDocumentByIndex(id, std::move(doc), abIdx, smIdx)) return false;
    auto& binding = motionBindings_[id.index];
    binding.artboardName = std::string(artboardName);
    binding.stateMachineName = std::string(stateMachineName);
    return true;
}

bool VisualWorld::SetMotionDocumentByIndex(VisualNodeId id,
    std::shared_ptr<const motion::MotionDocumentOwner> doc,
    std::uint32_t abIdx, std::uint32_t smIdx) {
    VisualNode* node = GetNode(id);
    if (!node || !doc || !doc->Valid()) return false;
    const auto& v = doc->View();
    if (abIdx >= v.artboards.size()) return false;
    const auto& board = v.artboards[abIdx];
    if (smIdx != motion::kMotionInvalidIndex &&
        (smIdx >= v.stateMachines.size() || smIdx < board.stateMachinesRange.offset ||
         smIdx - board.stateMachinesRange.offset >= board.stateMachinesRange.count)) return false;
    const std::string artboardName(v.ResolveString(board.name));
    const std::string stateMachineName = smIdx < v.stateMachines.size()
        ? std::string(v.ResolveString(v.stateMachines[smIdx].name)) : std::string{};
    auto& rt = MotionRuntime();
    const motion::MotionInstanceHandle h = rt.CreateInstance(std::move(doc), abIdx, smIdx);
    if (!h.IsValid()) return false;
    if (node->motionInstanceIndex != 0xFFFFFFFFu && node->motionInstanceGen != 0u) {
        motionInstanceToNode_.erase(node->motionInstanceIndex);
        rt.DestroyInstanceDeferred(
            motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen});
    }
    node->kind = VisualKind::MotionScene;
    node->motionInstanceIndex = h.index;
    node->motionInstanceGen = h.generation;
    motionInstanceToNode_[h.index] = id;

    VisualMotionBinding& bind = motionBindings_[id.index];
    bind.artboardName = std::string(artboardName);
    bind.stateMachineName = std::string(stateMachineName);

    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetMotionSource(
    VisualNodeId id,
    std::string_view assetPath,
    std::string_view artboardName,
    std::string_view stateMachineName) {
    VisualNode* node = GetNode(id);
    if (!node) {
        return false;
    }
    auto doc = ResolveMotionDocument(assetPath);
    if (!doc) {
        return false;
    }
    VisualMotionBinding& bind = motionBindings_[id.index];
    bind.source = std::string(assetPath);
    return SetMotionDocument(id, std::move(doc), artboardName, stateMachineName);
}

bool VisualWorld::SetMotionStretch(
    VisualNodeId id,
    Stretch stretch,
    StretchDirection dir,
    std::uint32_t tintRgba) {
    VisualNode* node = GetNode(id);
    if (!node) {
        return false;
    }
    VisualMotionBinding& bind = motionBindings_[id.index];
    bind.stretch = stretch;
    bind.stretchDir = dir;
    bind.tintRgba = tintRgba;
    MarkDirty(id, static_cast<VisualDirtyFlags>(VisualDirty_Layout | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetMotionBool(VisualNodeId id, std::string_view inputName, bool value) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    if (!motionRuntime_->SetInputBoolByName(h, inputName, value)) {
        return false;
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetMotionNumber(VisualNodeId id, std::string_view inputName, float value) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    if (!motionRuntime_->SetInputFloatByName(h, inputName, value)) {
        return false;
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::FireMotionTrigger(VisualNodeId id, std::string_view triggerName) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    if (!motionRuntime_->FireTriggerByName(h, triggerName)) {
        return false;
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::PlayMotionClip(VisualNodeId id, std::uint32_t clipIdx, float startTimeSec) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    if (!motionRuntime_->PlayClip(h, clipIdx, startTimeSec)) {
        return false;
    }
    MarkDirty(id, VisualDirty_Visual);
    return true;
}

bool VisualWorld::SetMotionPaused(VisualNodeId id, bool paused) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    return motionRuntime_->SetPaused(
        motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen},
        paused);
}

bool VisualWorld::SetMotionSpeed(VisualNodeId id, float speed) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    return motionRuntime_->SetSpeed(
        motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen},
        speed);
}

bool VisualWorld::SetMotionNodeTarget(VisualNodeId id, std::string_view nodeName, float x, float y) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->SetNodePositionOverrideByName(
        motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen},
        nodeName, x, y);
    if (ok) {
        MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool VisualWorld::ClearMotionNodeTarget(VisualNodeId id, std::string_view nodeName) {
    VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const bool ok = motionRuntime_->ClearNodePositionOverrideByName(
        motion::MotionInstanceHandle{node->motionInstanceIndex, node->motionInstanceGen},
        nodeName);
    if (ok) {
        MarkDirty(id, VisualDirty_Visual);
    }
    return ok;
}

bool VisualWorld::GetMotionNaturalSize(VisualNodeId id, float& outWidth, float& outHeight) const noexcept {
    outWidth = 0.0f;
    outHeight = 0.0f;
    const VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    const motion::MotionDocumentView* doc = motionRuntime_->GetDocumentView(h);
    const std::uint32_t abIdx = motionRuntime_->GetArtboardIndex(h);
    if (!doc || abIdx >= doc->artboards.size()) {
        return false;
    }
    outWidth = doc->artboards[abIdx].width;
    outHeight = doc->artboards[abIdx].height;
    return outWidth > 0.0f && outHeight > 0.0f;
}

bool VisualWorld::GetMotionNodeTransform(
    VisualNodeId id,
    std::string_view nodeName,
    float& outX,
    float& outY,
    float& outRotRad,
    float& outSx,
    float& outSy) const noexcept {
    const VisualNode* node = GetNode(id);
    if (!node || !motionRuntime_ || node->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const motion::MotionInstanceHandle h{node->motionInstanceIndex, node->motionInstanceGen};
    std::uint32_t localIdx = motion::kMotionInvalidIndex;
    if (!motionRuntime_->GetNodeIndexByName(h, nodeName, localIdx)) {
        return false;
    }
    return motionRuntime_->GetEvaluatedWorldTransform(h, localIdx, outX, outY, outRotRad, outSx, outSy);
}

const VisualMotionBinding* VisualWorld::GetMotionBinding(VisualNodeId id) const noexcept {
    const auto it = motionBindings_.find(id.index);
    return (it != motionBindings_.end()) ? &it->second : nullptr;
}

std::size_t VisualWorld::PumpMotionEvents() {
    if (!motionRuntime_) {
        return 0u;
    }
    const std::size_t cnt = motionRuntime_->EventCount();
    if (cnt == 0u) {
        return 0u;
    }
    const motion::MotionFiredEvent* evs = motionRuntime_->EventsData();
    std::size_t pumped = 0u;
    for (std::size_t i = 0u; i < cnt; ++i) {
        const motion::MotionFiredEvent& src = evs[i];
        VisualMotionEvent out{};
        if (const auto it = motionInstanceToNode_.find(src.source.index); it != motionInstanceToNode_.end()) {
            const VisualNode* n = GetNode(it->second);
            if (n && n->motionInstanceIndex == src.source.index && n->motionInstanceGen == src.source.generation) {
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

std::size_t VisualWorld::MarkMotionNodesVisualDirty() {
    if (!motionRuntime_ || motionInstanceToNode_.empty()) {
        return 0u;
    }
    std::size_t marked = 0u;
    for (const auto& kv : motionInstanceToNode_) {
        const VisualNode* n = GetNode(kv.second);
        if (!n || !n->alive || n->motionInstanceIndex == 0xFFFFFFFFu) {
            continue;
        }
        MarkDirty(kv.second, VisualDirty_Visual);
        ++marked;
    }
    return marked;
}

std::size_t VisualWorld::BeginConsumeMotionEvents() {
    consumedMotionEvents_.clear();
    if (!pendingMotionEvents_.empty()) {
        consumedMotionEvents_.swap(pendingMotionEvents_);
    }
    return consumedMotionEvents_.size();
}

const VisualMotionEvent* VisualWorld::GetConsumedMotionEvent(std::size_t idx) const noexcept {
    return (idx < consumedMotionEvents_.size()) ? &consumedMotionEvents_[idx] : nullptr;
}

ObjectRef VisualWorld::GetConsumedMotionEventOwner(std::size_t idx) const noexcept {
    if (idx >= consumedMotionEvents_.size()) {
        return ObjectRef{};
    }
    const VisualNode* node = GetNode(consumedMotionEvents_[idx].nodeId);
    return (node && node->hasScriptOwner) ? node->scriptOwner : ObjectRef{};
}

bool VisualWorld::SetStageCamera(VisualNodeId stageId, float camX, float camY, float zoom, float rotDeg) {
    VisualNode* node = GetNode(stageId);
    if (!node) {
        return false;
    }
    if (node->kind != VisualKind::MotionStage) {
        node->kind = VisualKind::MotionStage;
    }
    VisualMotionStageCamera& cam = motionStageCameras_[stageId.index];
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
    MarkDirty(stageId, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

bool VisualWorld::SetStageLayerParallax(VisualNodeId childId, float parallaxX, float parallaxY) {
    VisualNode* node = GetNode(childId);
    if (!node) {
        return false;
    }
    const float px = std::isfinite(parallaxX) ? parallaxX : 1.0f;
    const float py = std::isfinite(parallaxY) ? parallaxY : 1.0f;
    stageLayerParallax_[childId.index] = {px, py};
    MarkDirty(childId, static_cast<VisualDirtyFlags>(VisualDirty_Transform | VisualDirty_Visual));
    return true;
}

std::pair<float, float> VisualWorld::GetStageLayerParallax(VisualNodeId childId) const noexcept {
    const auto it = stageLayerParallax_.find(childId.index);
    return (it != stageLayerParallax_.end()) ? it->second : std::pair<float, float>{1.0f, 1.0f};
}

Matrix2D VisualWorld::ComputeStageCameraMatrix(
    VisualNodeId stageId,
    float parallaxX,
    float parallaxY) const noexcept {
    const VisualNode* node = GetNode(stageId);
    const auto it = motionStageCameras_.find(stageId.index);
    if (!node || it == motionStageCameras_.end()) {
        return Matrix2D::Identity();
    }
    const VisualMotionStageCamera& cam = it->second;
    const float pivX = node->layout.layoutRect.width * cam.pivotNormX;
    const float pivY = node->layout.layoutRect.height * cam.pivotNormY;
    const float rad = -cam.rotationDeg * (3.14159265358979323846f / 180.0f);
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

Point VisualWorld::StageWorldToScreen(VisualNodeId stageId, Point worldPt) const noexcept {
    const VisualNode* node = GetNode(stageId);
    if (!node) {
        return worldPt;
    }
    const Matrix2D camM = ComputeStageCameraMatrix(stageId, 1.0f, 1.0f);
    const Matrix2D total = Matrix2D::Multiply(node->layout.worldTransform, camM);
    return total.TransformPoint(worldPt);
}

Point VisualWorld::StageScreenToWorld(VisualNodeId stageId, Point screenPt) const noexcept {
    const VisualNode* node = GetNode(stageId);
    if (!node) {
        return screenPt;
    }
    const Matrix2D camM = ComputeStageCameraMatrix(stageId, 1.0f, 1.0f);
    const Matrix2D total = Matrix2D::Multiply(node->layout.worldTransform, camM);
    Matrix2D inv{};
    if (!total.TryInvert(inv)) {
        return screenPt;
    }
    return inv.TransformPoint(screenPt);
}

namespace {

[[nodiscard]] Matrix2D ComputeMotionArtboardToWorldMatrix(
    const VisualWorld& world,
    const VisualNode& node) noexcept {
    const auto* rt = world.MotionRuntimeIfCreated();
    if (!rt || node.motionInstanceIndex == 0xFFFFFFFFu) {
        return node.layout.worldTransform;
    }
    float natW = 0.0f, natH = 0.0f;
    if (!world.GetMotionNaturalSize(node.id, natW, natH) || natW <= 0.0f || natH <= 0.0f) {
        return node.layout.worldTransform;
    }
    const Rect& lr = node.layout.layoutRect;
    const float rw = (lr.width > 1e-3f) ? lr.width : natW;
    const float rh = (lr.height > 1e-3f) ? lr.height : natH;
    const VisualMotionBinding* bind = world.GetMotionBinding(node.id);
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

} // namespace

std::size_t VisualWorld::QueryMotionOverlaps(
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB,
    std::vector<VisualMotionOverlapHit>& outHits) const {
    outHits.clear();
    if (!motionRuntime_) {
        return 0u;
    }
    const VisualNodeId startId = stageOrRootId.IsValid() ? stageOrRootId : rootId_;
    if (!startId.IsValid()) {
        return 0u;
    }

    struct TaggedCollider {
        VisualNodeId nodeId{};
        motion::MotionWorldCollider col{};
    };
    std::vector<TaggedCollider> listA;
    std::vector<TaggedCollider> listB;
    std::vector<motion::MotionWorldCollider> scratch;
    std::vector<VisualNodeId> stack;
    stack.push_back(startId);

    while (!stack.empty()) {
        const VisualNodeId nid = stack.back();
        stack.pop_back();
        const VisualNode* n = GetNode(nid);
        if (!n || n->layout.visibility != Visibility::Visible) {
            continue;
        }
        if (n->kind == VisualKind::MotionScene &&
            n->motionInstanceIndex != 0xFFFFFFFFu &&
            n->motionInstanceGen != 0u) {
            const Matrix2D abWorld = ComputeMotionArtboardToWorldMatrix(*this, *n);
            scratch.clear();
            motionRuntime_->CollectWorldColliders(
                motion::MotionInstanceHandle{n->motionInstanceIndex, n->motionInstanceGen},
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
            float cx = 0.0f, cy = 0.0f, pen = 0.0f;
            if (motion::UnifiedMotionRuntime::TestColliderOverlap(listA[i].col, listB[j].col, cx, cy, pen)) {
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

std::size_t VisualWorld::QueryMotionOverlapsCached(
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB) {
    return QueryMotionOverlaps(stageOrRootId, layerMask, roleA, roleB, lastMotionOverlapHits_);
}

const VisualMotionOverlapHit* VisualWorld::GetCachedMotionOverlap(std::size_t idx) const noexcept {
    return (idx < lastMotionOverlapHits_.size()) ? &lastMotionOverlapHits_[idx] : nullptr;
}

ObjectRef VisualWorld::GetCachedMotionOverlapOwnerA(std::size_t idx) const noexcept {
    if (idx >= lastMotionOverlapHits_.size()) return ObjectRef{};
    const VisualNode* n = GetNode(lastMotionOverlapHits_[idx].nodeA);
    return (n && n->hasScriptOwner) ? n->scriptOwner : ObjectRef{};
}

ObjectRef VisualWorld::GetCachedMotionOverlapOwnerB(std::size_t idx) const noexcept {
    if (idx >= lastMotionOverlapHits_.size()) return ObjectRef{};
    const VisualNode* n = GetNode(lastMotionOverlapHits_[idx].nodeB);
    return (n && n->hasScriptOwner) ? n->scriptOwner : ObjectRef{};
}

std::uint32_t VisualWorld::PickMotionListenerTarget(VisualNodeId id, Point pos) const {
    using namespace motion;
    const auto* n=GetNode(id);
    if (!n || !motionRuntime_ || n->motionInstanceIndex==0xFFFFFFFFu) return kMotionInvalidIndex;
    const MotionInstanceHandle h{n->motionInstanceIndex,n->motionInstanceGen};
    const auto* doc=motionRuntime_->GetDocumentView(h);
    const auto ab=motionRuntime_->GetArtboardIndex(h);

    if (!doc || doc->listeners.empty() || ab>=doc->artboards.size())
        return kMotionInvalidIndex;
    const auto& board=doc->artboards[ab];
    const auto* binding=GetMotionBinding(id);
    const auto stretch=binding?binding->stretch:Stretch::Uniform;
    const auto direction=binding?binding->stretchDir:StretchDirection::Both;
    if (binding && (binding->tintRgba >> 24u)==0u) return kMotionInvalidIndex;
    const auto place=detail::PlaceMotionArtboard(n->layout.layoutRect,board.width,board.height,stretch,direction);
    Matrix2D inverseWorld{}, inversePlacement{};
    if (!place.valid || !n->layout.worldTransform.TryInvert(inverseWorld) ||
        !place.artboardToNode.TryInvert(inversePlacement)) return kMotionInvalidIndex;
    pos=inverseWorld.TransformPoint(pos);
    const auto& clip=place.clipRect;
    if (pos.x<clip.x || pos.y<clip.y || pos.x>clip.x+clip.width || pos.y>clip.y+clip.height)
        return kMotionInvalidIndex;
    pos=inversePlacement.TransformPoint(pos);
    FontAtlas* fonts = &(resourceStore_ ? *resourceStore_ : UIResourceStore::Default()).Fonts();
    // Keep a path of placement-local indices. Two uses of the same source
    // artboard must not share hover or press identity.
    std::array<std::uint32_t,5u> path{};
    const auto pick=[&](UnifiedMotionRuntime& runtime, MotionInstanceHandle instance,
        Point point, std::size_t depth, std::uint32_t clipBudget, float clipOpacity, auto& self) -> std::uint32_t {
        const auto* current=runtime.GetDocumentView(instance);
        const auto artboard=runtime.GetArtboardIndex(instance);
        if (!current || current->listeners.empty() || artboard>=current->artboards.size() ||
            !runtime.CanDispatchPointerListeners(instance)) return kMotionInvalidIndex;
        const auto& a=current->artboards[artboard];
        const auto world=runtime.GetEvaluatedWorldMatrices(instance);
        const auto poses=runtime.GetEvaluatedNodes(instance);
        const auto nodes=current->nodes.subspan(a.nodesRange.offset,a.nodesRange.count);
        if (nodes.empty() || world.size()!=nodes.size()) return kMotionInvalidIndex;
        const auto machine=runtime.GetStateMachineIndex(instance);
        const auto shape=machine<current->stateMachines.size()?
            PickMotionVectorNodeWithClipBudget(*current,artboard,poses,world,point.x,point.y,0.0f,true,machine,clipBudget,clipOpacity,fonts):kMotionInvalidIndex;
        if (depth<path.size()) {
            const auto visible=[&](std::uint32_t i) {
                for (std::size_t guard=0;i<nodes.size() && guard<nodes.size();++guard) {
                    const auto* pose=i<poses.size()?&poses[i]:nullptr;
                    if (pose ? (pose->hidden || pose->opacity<=.001f) : (nodes[i].hidden || nodes[i].opacity<=.001f))
                        return false;
                    const auto raw=nodes[i].parentNodeIdx;
                    if (raw<a.nodesRange.offset || raw-a.nodesRange.offset>=nodes.size() || raw-a.nodesRange.offset==i) break;
                    i=raw-a.nodesRange.offset;
                }
                return true;
            };
            const auto order=current->u32Indices.subspan(a.renderOrderRange.offset,a.renderOrderRange.count);
            for (std::size_t i=order.empty()?nodes.size():order.size();i>0;--i) {
                const auto global=order.empty()?a.nodesRange.offset+static_cast<std::uint32_t>(i-1u):order[i-1u];
                if (global<a.nodesRange.offset || global-a.nodesRange.offset>=nodes.size()) continue;
                const auto local=global-a.nodesRange.offset;
                if (local==shape) break;
                const auto& placement=nodes[local];
                if (placement.kind!=MotionNodeKind::NestedArtboard || !visible(local)) continue;
                const auto child=runtime.GetNestedArtboardInstance(instance,local);
                auto childBudget=clipBudget;
                auto childOpacity=clipOpacity;
                if (!child.runtime || !MotionVectorPointPassesMasks(*current,artboard,poses,world,local,point.x,point.y,&childBudget,&childOpacity))
                    continue;
                const auto* childDoc=child.runtime->GetDocumentView(child.handle);
                const auto childAb=child.runtime->GetArtboardIndex(child.handle);
                if (!childDoc || childAb>=childDoc->artboards.size()) continue;
                const auto& b=childDoc->artboards[childAb];
                const auto& m=world[local];
                const Matrix2D toParent{m.m00,m.m01,m.m10,m.m11,m.tx,m.ty};
                Matrix2D inverse{};
                if (!toParent.TryInvert(inverse)) continue;
                auto p=inverse.TransformPoint(point);
                p.x+=b.originX*b.width;
                p.y+=b.originY*b.height;
                path[depth]=local;
                const auto hit=self(*child.runtime,child.handle,p,depth+1u,childBudget,childOpacity,self);
                if (hit!=kMotionInvalidIndex) return hit;
            }
        }
        if (shape==kMotionInvalidIndex || depth==0u) return shape;
        return motionRuntime_->RegisterNestedPointerTarget(h,{path.data(),depth},shape);
    };
    return pick(*motionRuntime_,h,pos,0u,kMotionVectorStencilClipBudget,1.0f,pick);
}

void VisualWorld::DispatchMotionListener(VisualNodeId id,std::uint32_t shape,std::uint8_t event) {
    const auto* n=GetNode(id);
    if (n && motionRuntime_ && n->motionInstanceIndex!=0xFFFFFFFFu)
        (void)motionRuntime_->DispatchPointerTarget({n->motionInstanceIndex,n->motionInstanceGen},shape,event);
}
bool VisualWorld::QueryMotionPointHit(
    VisualNodeId motionNodeId,
    Point worldPt,
    std::uint16_t layerMask,
    std::string& outColliderName) const {
    outColliderName.clear();
    const VisualNode* n = GetNode(motionNodeId);
    if (!n || !motionRuntime_ || n->motionInstanceIndex == 0xFFFFFFFFu) {
        return false;
    }
    const Matrix2D abWorld = ComputeMotionArtboardToWorldMatrix(*this, *n);
    std::vector<motion::MotionWorldCollider> cols;
    motionRuntime_->CollectWorldColliders(
        motion::MotionInstanceHandle{n->motionInstanceIndex, n->motionInstanceGen},
        abWorld.m00, abWorld.m01, abWorld.m10, abWorld.m11, abWorld.tx, abWorld.ty,
        cols);
    for (const auto& c : cols) {
        if ((c.layerMask & layerMask) == 0u) continue;
        if (motion::UnifiedMotionRuntime::TestPointInCollider(c, worldPt.x, worldPt.y)) {
            outColliderName = std::string(c.name);
            return true;
        }
    }
    return false;
}

void VisualWorld::ClearDirtyFlags() noexcept {
    if (!structureDirty_ && !dirtyNodes_.empty() && dirtyNodes_.size() * 2u < nodes_.size()) {
        for (VisualNodeId id : dirtyNodes_) {
            if (VisualNode* node = GetNode(id)) {
                node->dirtyFlags = VisualDirty_Clean;
                node->drawDirty = false;
            }
        }
    } else {
        for (auto& node : nodes_) {
            if (node.alive) {
                node.dirtyFlags = VisualDirty_Clean;
                node.drawDirty = false;
            }
        }
    }
    dirtyNodes_.clear();
    structureDirty_ = false;
    layoutOrTransformDirty_ = false;
    anyDirty_ = false;
}

void VisualWorld::Clear() noexcept {
    for (auto& node : nodes_) {
        if (!node.alive) {
            continue;
        }
        node.pinnedOwnerRoot.reset();
        node.scriptOwner = ObjectRef{};
        node.hasScriptOwner = false;
        node.inDirtyBindingPropList = false;
        if (node.nativeHandle.valid()) {
            (void)handleRegistry_->release(node.nativeHandle);
            node.nativeHandle = NativeHandle{};
        }
    }
    for (auto& slot : objectBoxes_) {
        if (!slot.alive) {
            continue;
        }
        slot.pinnedValueRoot.reset();
        slot.value = rs_rt::Value{};
        slot.ownerBox = ObjectRef{};
        if (slot.nativeHandle.valid()) {
            (void)handleRegistry_->release(slot.nativeHandle);
            slot.nativeHandle = NativeHandle{};
        }
    }
    nodes_.clear();
    freeIndices_.clear();
    objectBoxes_.clear();
    freeObjectBoxIndices_.clear();
    liveObjectBoxCount_ = 0u;
    canvasDrawNodes_.clear();
    ecsBindings_.clear();
    if (motionRuntime_) {
        motionRuntime_.reset();
    }
    motionBindings_.clear();
    motionInstanceToNode_.clear();
    motionDocCache_.clear();
    motionStageCameras_.clear();
    stageLayerParallax_.clear();
    pendingMotionEvents_.clear();
    consumedMotionEvents_.clear();
    lastMotionOverlapHits_.clear();
    for (auto& bucket : measureDepthBuckets_) {
        bucket.clear();
    }
    for (auto& bucket : arrangeDepthBuckets_) {
        bucket.clear();
    }
    for (auto& bucket : transformDepthBuckets_) {
        bucket.clear();
    }
    lastViewportSize_ = Size{
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN()};
    lastLaidOutRoot_ = VisualNodeId{};
    rootId_ = VisualNodeId{};
    liveCount_ = 0u;
    dirtyNodes_.clear();
    dirtyBindingPropNodes_.clear();
    consumedDirtyBindingPropNodes_.clear();
    dirtyBindingPropOverflow_ = false;
    structureDirty_ = true;
    layoutOrTransformDirty_ = true;
    ++structureVersion_;
    anyDirty_ = false;
}

void VisualWorld::MarkScriptRootsInPools() const noexcept {
    for (const auto& node : nodes_) {
        if (node.alive && node.hasScriptOwner && node.scriptOwner.valid()) {
            rs_rt::markValueInPools(UnifiedValue{node.scriptOwner});
        }
    }
    for (const auto& slot : objectBoxes_) {
        if (slot.alive) {
            rs_rt::markValueInPools(slot.value);
        }
    }
}

void VisualWorld::RefreshScriptOwnerPins() noexcept {
    for (auto& node : nodes_) {
        if (node.alive) {
            RefreshOwnerPin(node);
        }
    }
    for (auto& slot : objectBoxes_) {
        if (slot.alive) {
            RefreshObjectBoxPin(slot);
        }
    }
}

VisualNode* VisualWorld::NodeAtSlot(std::size_t slot) noexcept {
    return (slot < nodes_.size() && nodes_[slot].alive) ? &nodes_[slot] : nullptr;
}

const VisualNode* VisualWorld::NodeAtSlot(std::size_t slot) const noexcept {
    return (slot < nodes_.size() && nodes_[slot].alive) ? &nodes_[slot] : nullptr;
}

void VisualWorld::MarkAncestorsDirty(VisualNodeId id, VisualDirtyFlags flags) noexcept {
    VisualNodeId cur = id;
    while (cur.IsValid()) {
        VisualNode* node = GetNode(cur);
        if (!node) {
            break;
        }
        node->dirtyFlags = static_cast<std::uint8_t>(node->dirtyFlags | flags);
        cur = node->parent;
    }
    structureDirty_ = true;
    layoutOrTransformDirty_ = true;
    ++structureVersion_;
    anyDirty_ = true;
}

void VisualWorld::DetachFromParent(VisualNode& child) noexcept {
    if (!child.parent.IsValid()) {
        return;
    }
    if (VisualNode* oldParent = GetNode(child.parent)) {
        auto it = std::find(oldParent->children.begin(), oldParent->children.end(), child.id);
        if (it != oldParent->children.end()) {
            oldParent->children.erase(it);
        }
        MarkAncestorsDirty(oldParent->id, VisualDirty_All);
    }
    child.parent = VisualNodeId{};
}

void VisualWorld::RefreshOwnerPin(VisualNode& node) noexcept {
    node.pinnedOwnerRoot.reset();
    if (!managedHeap_ || !node.hasScriptOwner || !node.scriptOwner.valid()) {
        return;
    }
    if (managedHeap_->isAlive(node.scriptOwner)) {
        node.pinnedOwnerRoot = managedHeap_->retain(node.scriptOwner);
    }
}

bool VisualWorld::WouldCreateCycle(VisualNodeId parentId, VisualNodeId childId) const noexcept {
    VisualNodeId cur = parentId;
    std::size_t hops = 0u;
    const std::size_t maxHops = liveCount_ + 1u;
    while (cur.IsValid() && hops < maxHops) {
        if (cur == childId) {
            return true;
        }
        const VisualNode* n = GetNode(cur);
        if (!n) {
            break;
        }
        cur = n->parent;
        ++hops;
    }
    return false;
}

void VisualWorld::RefreshSubtreeDepths(VisualNodeId id, std::uint16_t depth) noexcept {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
    try {
#endif
        depthRefreshStack_.clear();
        if (depthRefreshStack_.capacity() < 64u) {
            depthRefreshStack_.reserve(64u);
        }
        depthRefreshStack_.emplace_back(id, depth);
        while (!depthRefreshStack_.empty()) {
            const auto [curId, curDepth] = depthRefreshStack_.back();
            depthRefreshStack_.pop_back();
            VisualNode* node = GetNode(curId);
            if (!node) {
                continue;
            }
            node->layout.treeDepth = curDepth;
            const std::uint16_t nextDepth = (curDepth < std::numeric_limits<std::uint16_t>::max())
                ? static_cast<std::uint16_t>(curDepth + 1u)
                : std::numeric_limits<std::uint16_t>::max();
            for (VisualNodeId childId : node->children) {
                depthRefreshStack_.emplace_back(childId, nextDepth);
            }
        }
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
    } catch (...) {
    }
#endif
}

std::size_t VisualWorld::EstimatedMemoryBytes() const noexcept {
    std::size_t total = nodes_.capacity_bytes() + objectBoxes_.capacity_bytes();
    total += freeIndices_.capacity() * sizeof(std::uint32_t);
    total += freeObjectBoxIndices_.capacity() * sizeof(std::uint32_t);
    total += canvasDrawNodes_.capacity() * sizeof(VisualNodeId);
    total += dirtyNodes_.capacity() * sizeof(VisualNodeId);
    total += ecsBindings_.capacity() * sizeof(VisualEcsColumnBinding);
    for (const auto& b : measureDepthBuckets_) {
        total += b.capacity() * sizeof(VisualNodeId);
    }
    for (const auto& b : arrangeDepthBuckets_) {
        total += b.capacity() * sizeof(VisualNodeId);
    }
    for (const auto& b : transformDepthBuckets_) {
        total += b.capacity() * sizeof(VisualNodeId);
    }
    for (std::size_t i = 0u; i < nodes_.size(); ++i) {
        const VisualNode& n = nodes_[i];
        total += n.children.capacity() * sizeof(VisualNodeId);
        if (n.extras) {
            total += sizeof(VisualNodeExtras);
            if (n.extras->spatial3D) total += sizeof(VisualSpatial3DData);
            if (n.extras->effectMask) total += sizeof(VisualEffectAndMaskData);
            if (n.extras->text) {
                total += sizeof(VisualTextData) + n.extras->text->text.capacity() +
                         n.extras->text->fontFamily.capacity() +
                         n.extras->text->richSpans.capacity() * sizeof(VisualTextSpan) +
                         n.extras->text->cachedLayout.glyphs.capacity() * sizeof(PositionedGlyph);
            }
            if (n.extras->image) total += sizeof(VisualImageData) + n.extras->image->uri.capacity();
            if (n.extras->vector) {
                total += sizeof(VisualVectorData) + n.extras->vector->pathOrParams.capacity() +
                         n.extras->vector->dashArray.capacity() * sizeof(float);
            }
            if (n.extras->gridDefs) {
                total += sizeof(VisualGridDefsData) +
                         (n.extras->gridDefs->rowDefs.capacity() + n.extras->gridDefs->colDefs.capacity()) *
                             sizeof(VisualGridLength);
            }
        }
    }
    return total;
}

} // namespace aero
