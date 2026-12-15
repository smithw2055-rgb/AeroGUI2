#include "aero/visual/VisualInputRouter.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "aero/render/UIResourceStore.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/visual/UnifiedMotionRuntime.hpp"

namespace aero {

void ImeCompositionController::AppendBoundedCommittedText(std::string& ioHistory, std::string_view committed) {
    if (committed.empty()) {
        return;
    }
    if (committed.size() >= kMaxCommittedHistoryBytes) {
        std::size_t start = committed.size() - kMaxCommittedHistoryBytes;
        while (start < committed.size() &&
               (static_cast<std::uint8_t>(committed[start]) & 0xC0u) == 0x80u) {
            ++start;
        }
        ioHistory.assign(committed.substr(start));
        return;
    }
    if (ioHistory.size() + committed.size() > kMaxCommittedHistoryBytes) {
        std::size_t drop = (ioHistory.size() + committed.size()) - kMaxCommittedHistoryBytes;
        while (drop < ioHistory.size() &&
               (static_cast<std::uint8_t>(ioHistory[drop]) & 0xC0u) == 0x80u) {
            ++drop;
        }
        ioHistory.erase(0u, drop);
    }
    ioHistory.append(committed);
}

void ImeCompositionController::BeginFocus(VisualNodeId focusedNode) {
    if (focusedNode_ != focusedNode) {
        isComposing_ = false;
        preeditText_.clear();
        committedText_.clear();
        caretOffset_ = 0u;
    }
    focusedNode_ = focusedNode;
    imeFocused_ = focusedNode.IsValid();
}

void ImeCompositionController::EndBlur() {
    focusedNode_ = VisualNodeId{};
    imeFocused_ = false;
    isComposing_ = false;
    caretOffset_ = 0u;
    preeditText_.clear();
    committedText_.clear();
}

void ImeCompositionController::BeginComposition() {
    isComposing_ = true;
}

void ImeCompositionController::UpdateComposition(std::string_view preeditText, std::uint32_t caretOffset) {
    isComposing_ = true;
    preeditText_.assign(preeditText);
    caretOffset_ = caretOffset;
}

void ImeCompositionController::CommitComposition(std::string_view committedText) {
    isComposing_ = false;
    preeditText_.clear();
    AppendBoundedCommittedText(committedText_, committedText);
}

VisualInputRouter::VisualInputRouter(
    VisualWorld* world,
    ITextInputMethodHost* imeHost,
    UIHostPlatformHooks* platformHooks) noexcept
    : world_(world)
    , imeHost_(imeHost)
    , platformHooks_(platformHooks) {}

bool VisualInputRouter::EnqueueEvent(const NativeInputEvent& ev) noexcept {
    if (queueCount_ >= kEventQueueCapacity) {
        return false;
    }
    queue_[queueTail_] = ev;
    queueTail_ = (queueTail_ + 1u) % kEventQueueCapacity;
    ++queueCount_;
    if (platformHooks_ && platformHooks_->requestWake) {
        platformHooks_->requestWake();
    }
    return true;
}

bool VisualInputRouter::QueuePointerMove(
    Point position,
    std::uint8_t modifiers,
    std::uint32_t pointerId) noexcept {
    if (queueCount_ > 0u) {
        const std::size_t lastIdx = (queueTail_ + kEventQueueCapacity - 1u) % kEventQueueCapacity;
        NativeInputEvent& tail = queue_[lastIdx];
        if (tail.kind == NativeInputEventKind::PointerMove &&
            tail.pointerId == pointerId &&
            tail.modifiers == modifiers) {
            tail.x = position.x;
            tail.y = position.y;
            return true;
        }
    }
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::PointerMove;
    ev.modifiers = modifiers;
    ev.pointerId = pointerId;
    ev.x = position.x;
    ev.y = position.y;
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueuePointerButton(
    Point position,
    PointerButton button,
    bool isDown,
    std::uint8_t modifiers,
    std::uint32_t pointerId) noexcept {
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::PointerButton;
    ev.button = button;
    ev.isDown = isDown;
    ev.modifiers = modifiers;
    ev.pointerId = pointerId;
    ev.x = position.x;
    ev.y = position.y;
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueueMouseWheel(
    Point position,
    float scrollDeltaX,
    float scrollDeltaY,
    std::uint8_t modifiers) noexcept {
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::MouseWheel;
    ev.modifiers = modifiers;
    ev.x = position.x;
    ev.y = position.y;
    ev.deltaX = scrollDeltaX;
    ev.deltaY = scrollDeltaY;
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueueKey(KeyCode key, bool isDown, std::uint8_t modifiers) noexcept {
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::Key;
    ev.key = key;
    ev.isDown = isDown;
    ev.modifiers = modifiers;
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueueTextInput(std::string_view utf8Text) noexcept {
    if (utf8Text.empty()) {
        return false;
    }
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::TextInput;
    const std::size_t len = std::min<std::size_t>(utf8Text.size(), ev.utf8Bytes.size());
    std::memcpy(ev.utf8Bytes.data(), utf8Text.data(), len);
    ev.utf8Length = static_cast<std::uint8_t>(len);
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueueGamepadButton(
    GamepadButton button,
    bool isDown,
    std::uint32_t gamepadIndex) noexcept {
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::GamepadButton;
    ev.gamepadButton = button;
    ev.isDown = isDown;
    ev.pointerId = gamepadIndex;
    return EnqueueEvent(ev);
}

bool VisualInputRouter::QueueGamepadAxes(
    float leftX,
    float leftY,
    float rightX,
    float rightY,
    std::uint32_t gamepadIndex) noexcept {
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::GamepadAxes;
    ev.pointerId = gamepadIndex;
    ev.x = leftX;
    ev.y = leftY;
    ev.deltaX = rightX;
    ev.deltaY = rightY;
    return EnqueueEvent(ev);
}

std::size_t VisualInputRouter::FlushQueuedEvents() {
    std::size_t processed = 0u;
    while (queueCount_ > 0u) {
        const NativeInputEvent ev = queue_[queueHead_];
        queueHead_ = (queueHead_ + 1u) % kEventQueueCapacity;
        --queueCount_;
        ++processed;
        switch (ev.kind) {
        case NativeInputEventKind::PointerMove:
            (void)DispatchPointerMove(Point{ev.x, ev.y}, ev.modifiers, ev.pointerId);
            break;
        case NativeInputEventKind::PointerButton:
            if (ev.isDown) {
                (void)DispatchPointerDown(Point{ev.x, ev.y}, ev.button, ev.modifiers, ev.pointerId);
            } else {
                (void)DispatchPointerUp(Point{ev.x, ev.y}, ev.button, ev.modifiers, ev.pointerId);
            }
            break;
        case NativeInputEventKind::MouseWheel:
            (void)DispatchMouseWheel(Point{ev.x, ev.y}, ev.deltaX, ev.deltaY, ev.modifiers);
            break;
        case NativeInputEventKind::Key:
            (void)DispatchKey(ev.key, ev.isDown, ev.modifiers);
            break;
        case NativeInputEventKind::TextInput:
            (void)DispatchTextInput(std::string_view(ev.utf8Bytes.data(), ev.utf8Length));
            break;
        case NativeInputEventKind::GamepadButton:
            (void)DispatchGamepadButton(ev.gamepadButton, ev.isDown, ev.pointerId);
            break;
        case NativeInputEventKind::GamepadAxes:
            (void)DispatchGamepadAxes(ev.x, ev.y, ev.deltaX, ev.deltaY, 1.0f / 60.0f, ev.pointerId);
            break;
        }
    }
    return processed;
}

namespace {

[[nodiscard]] std::vector<VisualNodeId> SortedChildrenByZOrder(
    const VisualWorld& world,
    const std::vector<VisualNodeId>& children) {
    struct ZEntry {
        VisualNodeId id{};
        std::int32_t zIndex = 0;
        std::size_t order = 0u;
    };
    std::vector<ZEntry> sorted;
    sorted.reserve(children.size());
    for (std::size_t i = 0u; i < children.size(); ++i) {
        const VisualNode* child = world.GetNode(children[i]);
        if (child) {
            sorted.push_back(ZEntry{children[i], child->layout.zIndex, i});
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](const ZEntry& a, const ZEntry& b) {
        if (a.zIndex != b.zIndex) {
            return a.zIndex < b.zIndex;
        }
        return a.order < b.order;
    });
    std::vector<VisualNodeId> out;
    out.reserve(sorted.size());
    for (const ZEntry& e : sorted) {
        out.push_back(e.id);
    }
    return out;
}

[[nodiscard]] VisualNodeId HitTestNodeRecursive(
    const VisualWorld& world,
    VisualNodeId id,
    Point viewportPoint) noexcept {
    const VisualNode* node = world.GetNode(id);
    if (!node || node->layout.visibility != Visibility::Visible || !node->layout.isEnabled) {
        return VisualNodeId{};
    }

    Point localPt{};
    if (!world.TryScreenToLocal(id, viewportPoint, localPt)) {
        return VisualNodeId{};
    }
    const bool inside = localPt.x >= 0.0f &&
                        localPt.y >= 0.0f &&
                        localPt.x <= node->layout.layoutRect.width &&
                        localPt.y <= node->layout.layoutRect.height;
    const bool clipsChildren =
        node->layout.clipToBounds || node->layout.needsLayoutClip ||
        (node->layout.layoutMode == LayoutMode::ScrollViewport);
    if (clipsChildren && !inside) {
        return VisualNodeId{};
    }

    if (!node->children.empty()) {
        bool uniformZ = (node->children.size() <= 1u);
        if (!uniformZ) {
            std::int32_t firstZ = 0;
            bool hasFirstZ = false;
            uniformZ = true;
            for (VisualNodeId cid : node->children) {
                if (const VisualNode* ch = world.GetNode(cid)) {
                    if (!hasFirstZ) {
                        firstZ = ch->layout.zIndex;
                        hasFirstZ = true;
                    } else if (ch->layout.zIndex != firstZ) {
                        uniformZ = false;
                        break;
                    }
                }
            }
        }
        if (uniformZ) {
            for (std::size_t i = node->children.size(); i > 0u; --i) {
                const VisualNodeId childHit = HitTestNodeRecursive(world, node->children[i - 1u], viewportPoint);
                if (childHit.IsValid()) {
                    return childHit;
                }
            }
        } else {
            const std::vector<VisualNodeId> paintOrder = SortedChildrenByZOrder(world, node->children);
            for (std::size_t i = paintOrder.size(); i > 0u; --i) {
                const VisualNodeId childHit = HitTestNodeRecursive(world, paintOrder[i - 1u], viewportPoint);
                if (childHit.IsValid()) {
                    return childHit;
                }
            }
        }
    }

    if (inside && node->layout.isHitTestVisible) {
        if (node->kind == VisualKind::Box && node->layout.hitTestBorderOnly) {
            const Thickness& bt = node->box.borderThickness;
            const float w = node->layout.layoutRect.width;
            const float h = node->layout.layoutRect.height;
            const bool onBorderBand =
                (bt.left > 0.0f && localPt.x < bt.left) ||
                (bt.right > 0.0f && localPt.x > w - bt.right) ||
                (bt.top > 0.0f && localPt.y < bt.top) ||
                (bt.bottom > 0.0f && localPt.y > h - bt.bottom);
            if (!onBorderBand) {
                return VisualNodeId{};
            }
        }
        if (node->kind == VisualKind::MotionScene) {
            const motion::UnifiedMotionRuntime* rt = world.MotionRuntimeIfCreated();
            if (!rt || node->motionInstanceIndex == 0xFFFFFFFFu || node->motionInstanceGen == 0u) {
                return VisualNodeId{};
            }
            const motion::MotionInstanceHandle mh{node->motionInstanceIndex, node->motionInstanceGen};
            const motion::MotionDocumentView* doc = rt->GetDocumentView(mh);
            const std::uint32_t abIdx = rt->GetArtboardIndex(mh);
            if (!doc || abIdx >= doc->artboards.size()) {
                return VisualNodeId{};
            }
            const motion::MotionArtboardDef& ab = doc->artboards[abIdx];
            if (ab.width <= 0.0f || ab.height <= 0.0f) {
                return VisualNodeId{};
            }
            const VisualMotionBinding* bind = world.GetMotionBinding(node->id);
            const Stretch stretch = bind ? bind->stretch : Stretch::Uniform;
            const StretchDirection stretchDir = bind ? bind->stretchDir : StretchDirection::Both;
            const Rect localBox{0.0f, 0.0f, node->layout.layoutRect.width, node->layout.layoutRect.height};
            const ImageStretchPlacement place = ComputeImageStretchPlacement(
                localBox, ab.width, ab.height, stretch, stretchDir);
            if (!place.valid ||
                localPt.x < place.destRect.x ||
                localPt.y < place.destRect.y ||
                localPt.x > place.destRect.x + place.destRect.width ||
                localPt.y > place.destRect.y + place.destRect.height ||
                place.destRect.width <= 1e-4f ||
                place.destRect.height <= 1e-4f) {
                return VisualNodeId{};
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
            if (!rt->HitTestArtboardPoint(mh, ax, ay) &&
                world.PickMotionListenerTarget(id, viewportPoint) == motion::kMotionInvalidIndex) {
                return VisualNodeId{};
            }
        }
        return id;
    }
    return VisualNodeId{};
}

[[nodiscard]] Point NodeViewportCenter(const VisualNode& node) noexcept {
    const Rect& r = node.layout.layoutRect;
    const Point untransformed{r.x + r.width * 0.5f, r.y + r.height * 0.5f};
    if (node.layout.hasPerspective3D) {
        return node.WorldMatrix3D().ProjectPoint2D(untransformed);
    }
    return node.layout.worldTransform.TransformPoint(untransformed);
}

void CollectFocusablesRecursive(
    const VisualWorld& world,
    VisualNodeId id,
    std::vector<VisualNodeId>& outFocusables) {
    const VisualNode* node = world.GetNode(id);
    if (!node || node->layout.visibility != Visibility::Visible || !node->layout.isEnabled) {
        return;
    }
    if (node->layout.isFocusable) {
        outFocusables.push_back(id);
    }
    if (!node->children.empty()) {
        const std::vector<VisualNodeId> paintOrder = SortedChildrenByZOrder(world, node->children);
        for (VisualNodeId childId : paintOrder) {
            CollectFocusablesRecursive(world, childId, outFocusables);
        }
    }
}

[[nodiscard]] bool DispatchWithCallbackMask(
    VisualWorld* world,
    const VisualInputRouter::ScriptEventDispatchFn& dispatcher,
    VisualNodeId startTarget,
    VisualCallbackFlags flag,
    const NativeInputEvent& ev,
    bool allowBubble) {
    if (!dispatcher || !world || !startTarget.IsValid()) {
        return false;
    }

    bool anyExplicitMaskInChain = false;
    VisualNodeId cur = startTarget;
    std::size_t hops = 0u;
    const std::size_t maxHops = world->LiveNodeCount() + 1u;
    while (cur.IsValid() && hops < maxHops) {
        const VisualNode* node = world->GetNode(cur);
        if (!node) {
            break;
        }
        if (node->hasScriptOwner || node->callbackMask != VisualCallback_None) {
            anyExplicitMaskInChain = true;
            if ((node->callbackMask & flag) != 0u) {
                if (dispatcher(cur, flag, ev)) {
                    return true;
                }
            }
        }
        if (!allowBubble) {
            break;
        }
        cur = node->parent;
        ++hops;
    }

    if (!anyExplicitMaskInChain) {
        return dispatcher(startTarget, flag, ev);
    }
    return false;
}

[[nodiscard]] bool IsNodeDescendantOrSelf(
    const VisualWorld* world,
    VisualNodeId ancestor,
    VisualNodeId candidate) noexcept {
    if (!world || !ancestor.IsValid() || !candidate.IsValid()) {
        return false;
    }
    VisualNodeId cur = candidate;
    std::size_t hops = 0u;
    const std::size_t maxHops = world->LiveNodeCount() + 1u;
    while (cur.IsValid() && hops < maxHops) {
        if (cur == ancestor) {
            return true;
        }
        const VisualNode* n = world->GetNode(cur);
        if (!n) {
            break;
        }
        cur = n->parent;
        ++hops;
    }
    return false;
}

void SyncHoverTransition(
    VisualWorld* world,
    const VisualInputRouter::ScriptEventDispatchFn& dispatcher,
    VisualNodeId& hoveredNode,
    VisualNodeId capturedNode,
    VisualNodeId rawHit,
    Point position,
    std::uint8_t modifiers,
    std::uint32_t pointerId) {
    const VisualNodeId effectiveHover = capturedNode.IsValid()
        ? (IsNodeDescendantOrSelf(world, capturedNode, rawHit) ? rawHit : VisualNodeId{})
        : rawHit;
    if (effectiveHover == hoveredNode) {
        return;
    }
    NativeInputEvent transitionEv{};
    transitionEv.kind = NativeInputEventKind::PointerMove;
    transitionEv.pointerId = pointerId;
    transitionEv.x = position.x;
    transitionEv.y = position.y;
    transitionEv.modifiers = modifiers;
    // deltaX == 1.0 signals that PointerEnter immediately follows so LCA ancestor hover does not flicker.
    transitionEv.deltaX = effectiveHover.IsValid() ? 1.0f : 0.0f;
    bool dispatchedLeave = false;
    if (hoveredNode.IsValid()) {
        dispatchedLeave = DispatchWithCallbackMask(
            world, dispatcher, hoveredNode, VisualCallback_PointerLeave, transitionEv, false);
    }
    hoveredNode = effectiveHover;
    if (hoveredNode.IsValid()) {
        transitionEv.deltaX = 0.0f;
        (void)DispatchWithCallbackMask(
            world, dispatcher, hoveredNode, VisualCallback_PointerEnter, transitionEv, false);
    } else if (!dispatchedLeave && dispatcher) {
        transitionEv.deltaX = 0.0f;
        (void)dispatcher(VisualNodeId{}, VisualCallback_PointerLeave, transitionEv);
    }
}

[[nodiscard]] bool IsTextEditingKey(KeyCode key) noexcept {
    if (key >= KeyCode::A && key <= KeyCode::D9) {
        return true;
    }
    switch (key) {
        case KeyCode::Space:
        case KeyCode::Enter:
        case KeyCode::Backspace:
        case KeyCode::Delete:
        case KeyCode::Left:
        case KeyCode::Right:
        case KeyCode::Home:
        case KeyCode::End:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool IsNodeScrollableViewport(const VisualNode& node) noexcept {
    return node.layout.layoutMode == LayoutMode::ScrollViewport &&
           node.layout.visibility == Visibility::Visible &&
           node.layout.isEnabled;
}

[[nodiscard]] VisualNodeId FindFirstScrollViewportRecursive(
    const VisualWorld& world,
    VisualNodeId id,
    bool requireExtentOverflow) noexcept {
    const VisualNode* node = world.GetNode(id);
    if (!node || node->layout.visibility != Visibility::Visible || !node->layout.isEnabled) {
        return VisualNodeId{};
    }
    if (IsNodeScrollableViewport(*node)) {
        const bool hasOverflow =
            (node->layout.scrollExtent.width > node->layout.layoutRect.width + 0.5f) ||
            (node->layout.scrollExtent.height > node->layout.layoutRect.height + 0.5f);
        if (!requireExtentOverflow || hasOverflow) {
            return id;
        }
    }
    for (VisualNodeId cid : node->children) {
        const VisualNodeId found = FindFirstScrollViewportRecursive(world, cid, requireExtentOverflow);
        if (found.IsValid()) {
            return found;
        }
    }
    return VisualNodeId{};
}

[[nodiscard]] VisualNodeId FindScrollViewportForNode(
    const VisualWorld* world,
    VisualNodeId focused,
    VisualNodeId hovered) noexcept {
    if (!world || !world->Root().IsValid()) {
        return VisualNodeId{};
    }
    const std::size_t maxHops = world->LiveNodeCount() + 1u;
    auto walkAncestors = [&](VisualNodeId start) -> VisualNodeId {
        VisualNodeId cur = start;
        std::size_t hops = 0u;
        while (cur.IsValid() && hops < maxHops) {
            const VisualNode* n = world->GetNode(cur);
            if (!n) break;
            if (IsNodeScrollableViewport(*n)) {
                return cur;
            }
            cur = n->parent;
            ++hops;
        }
        return VisualNodeId{};
    };
    if (focused.IsValid()) {
        if (const VisualNodeId anc = walkAncestors(focused); anc.IsValid()) {
            return anc;
        }
        if (const VisualNodeId desc = FindFirstScrollViewportRecursive(*world, focused, false); desc.IsValid()) {
            return desc;
        }
    }
    if (hovered.IsValid()) {
        if (const VisualNodeId anc = walkAncestors(hovered); anc.IsValid()) {
            return anc;
        }
    }
    if (const VisualNodeId overflowSv = FindFirstScrollViewportRecursive(*world, world->Root(), true); overflowSv.IsValid()) {
        return overflowSv;
    }
    return FindFirstScrollViewportRecursive(*world, world->Root(), false);
}

struct ActivePointerScope {
    std::uint32_t& target;
    std::uint32_t prev;
    ActivePointerScope(std::uint32_t& slot, std::uint32_t next) noexcept : target(slot), prev(slot) {
        target = next;
    }
    ~ActivePointerScope() noexcept {
        target = prev;
    }
};

} // namespace

VisualInputRouter::PointerSlot* VisualInputRouter::FindPointerSlot(std::uint32_t pointerId) noexcept {
    for (PointerSlot& slot : pointers_) {
        if (slot.active && slot.pointerId == pointerId) {
            return &slot;
        }
    }
    return nullptr;
}

const VisualInputRouter::PointerSlot* VisualInputRouter::FindPointerSlot(std::uint32_t pointerId) const noexcept {
    for (const PointerSlot& slot : pointers_) {
        if (slot.active && slot.pointerId == pointerId) {
            return &slot;
        }
    }
    return nullptr;
}

VisualInputRouter::PointerSlot* VisualInputRouter::FindOrAllocPointerSlot(std::uint32_t pointerId) noexcept {
    if (PointerSlot* existing = FindPointerSlot(pointerId)) {
        return existing;
    }
    for (PointerSlot& slot : pointers_) {
        if (!slot.active) {
            slot = PointerSlot{};
            slot.active = true;
            slot.pointerId = pointerId;
            return &slot;
        }
    }
    return nullptr;
}

void VisualInputRouter::SanitizeSlot(PointerSlot& slot) noexcept {
    if (world_) {
        if (slot.hoveredNode.IsValid() && !world_->IsAlive(slot.hoveredNode)) {
            slot.hoveredNode = VisualNodeId{};
        }
        if (slot.capturedNode.IsValid() && !world_->IsAlive(slot.capturedNode)) {
            slot.capturedNode = VisualNodeId{};
        }
        if (slot.hoveredMotion.IsValid() && !world_->IsAlive(slot.hoveredMotion)) {
            slot.hoveredMotion = VisualNodeId{};
            slot.hoveredMotionShape = 0xFFFFFFFFu;
        }
        if (slot.pressedMotion.IsValid() && !world_->IsAlive(slot.pressedMotion)) {
            slot.pressedMotion = VisualNodeId{};
            slot.pressedMotionShape = 0xFFFFFFFFu;
        }
    }
}

CursorKind VisualInputRouter::ResolveCursorForNode(VisualNodeId id) const noexcept {
    if (!world_ || !id.IsValid()) {
        return CursorKind::Arrow;
    }
    return world_->EffectiveCursor(id);
}

void VisualInputRouter::RouteMotionPointer(PointerSlot& slot, VisualNodeId owner, Point position, std::uint8_t event) {
    if (!world_) return;
    std::uint32_t shape=0xFFFFFFFFu;
    for (std::size_t hops=0;owner.IsValid() && hops<=world_->LiveNodeCount();++hops) {
        const auto* node=world_->GetNode(owner);
        if (!node) break;
        if (node->motionInstanceIndex!=0xFFFFFFFFu) {
            shape=world_->PickMotionListenerTarget(owner,position);
            break;
        }
        owner=node->parent;
    }
    if (shape==0xFFFFFFFFu) owner={};
    if (owner!=slot.hoveredMotion || shape!=slot.hoveredMotionShape) {
        world_->DispatchMotionListener(slot.hoveredMotion,slot.hoveredMotionShape,1u);
        slot.hoveredMotion=owner;
        slot.hoveredMotionShape=shape;
        world_->DispatchMotionListener(owner,shape,0u);
    }
    if (event==4u) world_->DispatchMotionListener(owner,shape,4u);
    if (event==2u) {
        // Pair press/release on the same placement even if hover moves away.
        if (slot.pressedMotion.IsValid())
            world_->DispatchMotionListener(slot.pressedMotion,slot.pressedMotionShape,3u);
        slot.pressedMotion=owner;
        slot.pressedMotionShape=shape;
        world_->DispatchMotionListener(owner,shape,2u);
    }
    if (event==3u) {
        const auto pressed=slot.pressedMotion;
        const auto pressedShape=slot.pressedMotionShape;
        slot.pressedMotion={}; slot.pressedMotionShape=0xFFFFFFFFu;
        if (pressed.IsValid()) {
            world_->DispatchMotionListener(pressed,pressedShape,3u);
            if (owner==pressed && shape==pressedShape)
                world_->DispatchMotionListener(pressed,pressedShape,5u);
        }
        if (slot.pointerId!=0u) {
            world_->DispatchMotionListener(owner,shape,1u);
            slot.hoveredMotion={}; slot.hoveredMotionShape=0xFFFFFFFFu;
        }
    }
}
InputDispatchResult VisualInputRouter::DispatchPointerMove(
    Point position,
    std::uint8_t modifiers,
    std::uint32_t pointerId) {
    PointerSlot* slot = FindOrAllocPointerSlot(pointerId);
    if (!slot) {
        return InputDispatchResult{false, CursorKind::Arrow};
    }
    ActivePointerScope scope(activeDispatchPointerId_, pointerId);
    slot->lastPos = position;
    SanitizeSlot(*slot);
    const VisualNodeId rawHit = HitTest(position);
    RouteMotionPointer(*slot, rawHit, position, 4u);
    SyncHoverTransition(
        world_,
        scriptDispatcher_,
        slot->hoveredNode,
        slot->capturedNode,
        rawHit,
        position,
        modifiers,
        pointerId);
    const VisualNodeId target = slot->capturedNode.IsValid() ? slot->capturedNode : rawHit;
    if (target.IsValid()) {
        NativeInputEvent ev{};
        ev.kind = NativeInputEventKind::PointerMove;
        ev.pointerId = pointerId;
        ev.x = position.x;
        ev.y = position.y;
        ev.modifiers = modifiers;
        (void)DispatchWithCallbackMask(
            world_, scriptDispatcher_, target, VisualCallback_PointerMove, ev, true);
        return InputDispatchResult{true, ResolveCursorForNode(target)};
    }
    if (!slot->isDown && !slot->pressedMotion.IsValid() &&
        !slot->capturedNode.IsValid() && !slot->hoveredNode.IsValid()) {
        slot->active = false;
    }
    return InputDispatchResult{false, CursorKind::Arrow};
}

InputDispatchResult VisualInputRouter::DispatchPointerDown(
    Point position,
    PointerButton button,
    std::uint8_t modifiers,
    std::uint32_t pointerId) {
    PointerSlot* slot = FindOrAllocPointerSlot(pointerId);
    if (!slot) {
        return InputDispatchResult{false, CursorKind::Arrow};
    }
    ActivePointerScope scope(activeDispatchPointerId_, pointerId);
    slot->lastPos = position;
    slot->isDown = true;
    SanitizeSlot(*slot);
    const VisualNodeId rawHit = HitTest(position);
    RouteMotionPointer(*slot, rawHit, position, button == PointerButton::Left ? 2u : 0u);
    SyncHoverTransition(
        world_,
        scriptDispatcher_,
        slot->hoveredNode,
        slot->capturedNode,
        rawHit,
        position,
        modifiers,
        pointerId);
    const VisualNodeId target = slot->capturedNode.IsValid() ? slot->capturedNode : rawHit;
    if (!target.IsValid()) {
        bool handled = false;
        if (scriptDispatcher_) {
            NativeInputEvent ev{};
            ev.kind = NativeInputEventKind::PointerButton;
            ev.button = button;
            ev.isDown = true;
            ev.pointerId = pointerId;
            ev.x = position.x;
            ev.y = position.y;
            ev.modifiers = modifiers;
            handled = scriptDispatcher_(VisualNodeId{}, VisualCallback_PointerDown, ev);
        }
        if (!handled) {
            slot->isDown = false;
            SanitizeSlot(*slot);
            if (!slot->pressedMotion.IsValid() && !slot->capturedNode.IsValid() && !slot->hoveredNode.IsValid()) {
                slot->active = false;
            }
        }
        return InputDispatchResult{handled, CursorKind::Arrow};
    }

    if (button == PointerButton::Left && world_) {
        VisualNodeId cur = target;
        std::size_t hops = 0u;
        const std::size_t maxHops = world_->LiveNodeCount() + 1u;
        while (cur.IsValid() && hops < maxHops) {
            const VisualNode* n = world_->GetNode(cur);
            if (!n) break;
            if (n->layout.isFocusable && n->layout.isEnabled && n->layout.visibility == Visibility::Visible) {
                (void)SetFocus(cur);
                break;
            }
            cur = n->parent;
            ++hops;
        }
    }

    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::PointerButton;
    ev.button = button;
    ev.isDown = true;
    ev.pointerId = pointerId;
    ev.x = position.x;
    ev.y = position.y;
    ev.modifiers = modifiers;
    (void)DispatchWithCallbackMask(
        world_, scriptDispatcher_, target, VisualCallback_PointerDown, ev, true);
    return InputDispatchResult{true, ResolveCursorForNode(target)};
}

InputDispatchResult VisualInputRouter::DispatchPointerUp(
    Point position,
    PointerButton button,
    std::uint8_t modifiers,
    std::uint32_t pointerId) {
    PointerSlot* slot = FindPointerSlot(pointerId);
    if (!slot) {
        return InputDispatchResult{false, CursorKind::Arrow};
    }
    ActivePointerScope scope(activeDispatchPointerId_, pointerId);
    slot->lastPos = position;
    slot->isDown = false;
    SanitizeSlot(*slot);
    const VisualNodeId rawHit = HitTest(position);
    RouteMotionPointer(*slot, rawHit, position, button == PointerButton::Left ? 3u : 0u);
    SyncHoverTransition(
        world_,
        scriptDispatcher_,
        slot->hoveredNode,
        slot->capturedNode,
        rawHit,
        position,
        modifiers,
        pointerId);
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::PointerButton;
    ev.button = button;
    ev.isDown = false;
    ev.pointerId = pointerId;
    ev.x = position.x;
    ev.y = position.y;
    ev.modifiers = modifiers;
    const VisualNodeId target = slot->capturedNode.IsValid() ? slot->capturedNode : rawHit;
    bool handled = false;
    if (!target.IsValid()) {
        if (scriptDispatcher_) {
            handled = scriptDispatcher_(VisualNodeId{}, VisualCallback_PointerUp, ev);
        }
    } else {
        handled = DispatchWithCallbackMask(
            world_, scriptDispatcher_, target, VisualCallback_PointerUp, ev, true);
    }
    SanitizeSlot(*slot);
    if (pointerId != 0u && !slot->pressedMotion.IsValid()) {
        if (slot->capturedNode.IsValid()) {
            ReleasePointerCaptureFor(pointerId, slot->capturedNode);
        }
        if (slot->hoveredNode.IsValid()) {
            SyncHoverTransition(
                world_, scriptDispatcher_, slot->hoveredNode, VisualNodeId{}, VisualNodeId{}, position, modifiers, pointerId);
        }
        slot->active = false;
    } else if (!slot->capturedNode.IsValid()) {
        SyncHoverTransition(
            world_, scriptDispatcher_, slot->hoveredNode, VisualNodeId{}, HitTest(position), position, modifiers, pointerId);
        if (!slot->hoveredNode.IsValid() && !slot->pressedMotion.IsValid()) {
            slot->active = false;
        }
    }
    const bool consumed = handled || target.IsValid();
    return InputDispatchResult{consumed, target.IsValid() ? ResolveCursorForNode(target) : CursorKind::Arrow};
}

InputDispatchResult VisualInputRouter::DispatchMouseWheel(
    Point position,
    float scrollDeltaX,
    float scrollDeltaY,
    std::uint8_t modifiers) {
    if (PointerSlot* slot0 = FindPointerSlot(0u)) {
        slot0->lastPos = position;
    }
    const VisualNodeId target = HitTest(position);
    if (!target.IsValid()) {
        return InputDispatchResult{false, CursorKind::Arrow};
    }
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::MouseWheel;
    ev.x = position.x;
    ev.y = position.y;
    ev.deltaX = scrollDeltaX;
    ev.deltaY = scrollDeltaY;
    ev.modifiers = modifiers;
    const bool handled = DispatchWithCallbackMask(
        world_, scriptDispatcher_, target, VisualCallback_MouseWheel, ev, true);
    return InputDispatchResult{handled || target.IsValid(), ResolveCursorForNode(target)};
}

InputDispatchResult VisualInputRouter::DispatchKey(KeyCode key, bool isDown, std::uint8_t modifiers) {
    if (world_ && focusedNode_.IsValid() && !world_->IsAlive(focusedNode_)) {
        focusedNode_ = VisualNodeId{};
    }
    bool handled = false;
    const VisualNodeId keyTarget = focusedNode_.IsValid()
        ? focusedNode_
        : ((world_ && world_->Root().IsValid()) ? world_->Root() : VisualNodeId{});
    if (keyTarget.IsValid()) {
        NativeInputEvent ev{};
        ev.kind = NativeInputEventKind::Key;
        ev.key = key;
        ev.isDown = isDown;
        ev.modifiers = modifiers;
        handled = DispatchWithCallbackMask(
            world_,
            scriptDispatcher_,
            keyTarget,
            isDown ? VisualCallback_KeyDown : VisualCallback_KeyUp,
            ev,
            true);
    }
    if (!handled && isDown && key == KeyCode::Tab) {
        const FocusDirection dir = (modifiers & KeyMod_Shift) != 0u
            ? FocusDirection::Previous
            : FocusDirection::Next;
        handled = MoveFocus(dir);
    }
    if (!handled && HasTextInputFocus() && IsTextEditingKey(key)) {
        handled = true;
    }
    const CursorKind cur = HasTextInputFocus()
        ? CursorKind::IBeam
        : ResolveCursorForNode(focusedNode_);
    return InputDispatchResult{handled, cur};
}

InputDispatchResult VisualInputRouter::DispatchTextInput(std::string_view utf8Text) {
    if (world_ && focusedNode_.IsValid() && !world_->IsAlive(focusedNode_)) {
        focusedNode_ = VisualNodeId{};
    }
    if (!focusedNode_.IsValid() || utf8Text.empty()) {
        return InputDispatchResult{false, CursorKind::Arrow};
    }
    NativeInputEvent ev{};
    ev.kind = NativeInputEventKind::TextInput;
    const std::size_t len = std::min<std::size_t>(utf8Text.size(), ev.utf8Bytes.size());
    std::memcpy(ev.utf8Bytes.data(), utf8Text.data(), len);
    ev.utf8Length = static_cast<std::uint8_t>(len);
    const bool handled = DispatchWithCallbackMask(
        world_, scriptDispatcher_, focusedNode_, VisualCallback_TextInput, ev, true);
    const bool textFocused = HasTextInputFocus();
    return InputDispatchResult{
        handled || textFocused,
        textFocused ? CursorKind::IBeam : ResolveCursorForNode(focusedNode_)};
}

InputDispatchResult VisualInputRouter::DispatchGamepadButton(
    GamepadButton button,
    bool isDown,
    std::uint32_t gamepadIndex) {
    if (world_ && focusedNode_.IsValid() && !world_->IsAlive(focusedNode_)) {
        focusedNode_ = VisualNodeId{};
    }
    const VisualNodeId target = focusedNode_.IsValid()
        ? focusedNode_
        : ((world_ && world_->Root().IsValid()) ? world_->Root() : VisualNodeId{});
    bool handled = false;
    if (target.IsValid() && scriptDispatcher_) {
        NativeInputEvent gpEv{};
        gpEv.kind = NativeInputEventKind::GamepadButton;
        gpEv.gamepadButton = button;
        gpEv.isDown = isDown;
        gpEv.pointerId = gamepadIndex;
        handled = DispatchWithCallbackMask(
            world_, scriptDispatcher_, target, VisualCallback_GamepadButton, gpEv, true);
    }
    if (!handled) {
        switch (button) {
            case GamepadButton::DPadUp:
                if (isDown) handled = MoveFocus(FocusDirection::Up);
                break;
            case GamepadButton::DPadDown:
                if (isDown) handled = MoveFocus(FocusDirection::Down);
                break;
            case GamepadButton::DPadLeft:
                if (isDown) handled = MoveFocus(FocusDirection::Left);
                break;
            case GamepadButton::DPadRight:
                if (isDown) handled = MoveFocus(FocusDirection::Right);
                break;
            case GamepadButton::Accept:
                if (focusedNode_.IsValid()) {
                    const InputDispatchResult keyRes = DispatchKey(KeyCode::Enter, isDown, KeyMod_None);
                    handled = keyRes.consumed;
                    if (!handled && isDown && world_) {
                        if (const VisualNode* fn = world_->GetNode(focusedNode_)) {
                            handled = fn->layout.isFocusable && fn->layout.isEnabled;
                        }
                    }
                }
                break;
            case GamepadButton::Cancel:
                if (focusedNode_.IsValid()) {
                    handled = DispatchKey(KeyCode::Escape, isDown, KeyMod_None).consumed;
                }
                break;
            default:
                break;
        }
    }
    return InputDispatchResult{handled, ResolveCursorForNode(focusedNode_)};
}

InputDispatchResult VisualInputRouter::DispatchGamepadAxes(
    float leftX,
    float leftY,
    float rightX,
    float rightY,
    float dtSeconds,
    std::uint32_t gamepadIndex) {
    if (world_ && focusedNode_.IsValid() && !world_->IsAlive(focusedNode_)) {
        focusedNode_ = VisualNodeId{};
    }
    const float lx = std::isfinite(leftX) ? std::clamp(leftX, -1.0f, 1.0f) : 0.0f;
    const float ly = std::isfinite(leftY) ? std::clamp(leftY, -1.0f, 1.0f) : 0.0f;
    const float rx = std::isfinite(rightX) ? std::clamp(rightX, -1.0f, 1.0f) : 0.0f;
    const float ry = std::isfinite(rightY) ? std::clamp(rightY, -1.0f, 1.0f) : 0.0f;
    const float dt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f)
        ? std::min(dtSeconds, 0.25f)
        : (1.0f / 60.0f);

    bool consumed = false;
    constexpr float kLeftDeadzone = 0.35f;
    const float absLx = std::fabs(lx);
    const float absLy = std::fabs(ly);
    if (absLx >= kLeftDeadzone || absLy >= kLeftDeadzone) {
        const FocusDirection dir = (absLx >= absLy)
            ? ((lx > 0.0f) ? FocusDirection::Right : FocusDirection::Left)
            : ((ly > 0.0f) ? FocusDirection::Up : FocusDirection::Down);
        if (dir != lastStickDir_) {
            consumed |= MoveFocus(dir);
            lastStickDir_ = dir;
            leftStickHoldTimer_ = 0.35f;
        } else {
            leftStickHoldTimer_ -= dt;
            if (leftStickHoldTimer_ <= 0.0f) {
                consumed |= MoveFocus(dir);
                leftStickHoldTimer_ = 0.15f;
            }
        }
    } else {
        lastStickDir_ = FocusDirection::Next;
        leftStickHoldTimer_ = 0.0f;
    }

    constexpr float kRightDeadzone = 0.15f;
    if ((std::fabs(rx) >= kRightDeadzone || std::fabs(ry) >= kRightDeadzone) && world_) {
        const VisualNodeId svId = FindScrollViewportForNode(world_, focusedNode_, HoveredNode(0u));
        if (svId.IsValid()) {
            const VisualNode* sv = world_->GetNode(svId);
            if (sv) {
                constexpr float kScrollSpeedPxPerSec = 420.0f;
                const float stepX = (std::fabs(rx) >= kRightDeadzone) ? (rx * kScrollSpeedPxPerSec * dt) : 0.0f;
                const float stepY = (std::fabs(ry) >= kRightDeadzone) ? (-ry * kScrollSpeedPxPerSec * dt) : 0.0f;
                bool wheelHandled = false;
                if (scriptDispatcher_) {
                    const Point center = NodeViewportCenter(*sv);
                    NativeInputEvent wheelEv{};
                    wheelEv.kind = NativeInputEventKind::MouseWheel;
                    wheelEv.pointerId = gamepadIndex;
                    wheelEv.x = center.x;
                    wheelEv.y = center.y;
                    wheelEv.deltaX = -stepX / 48.0f;
                    wheelEv.deltaY = -stepY / 48.0f;
                    wheelHandled = DispatchWithCallbackMask(
                        world_, scriptDispatcher_, svId, VisualCallback_MouseWheel, wheelEv, true);
                }
                if (!wheelHandled) {
                    const float maxOffX = std::max(0.0f, sv->layout.scrollExtent.width - sv->layout.layoutRect.width);
                    const float maxOffY = std::max(0.0f, sv->layout.scrollExtent.height - sv->layout.layoutRect.height);
                    const float nextX = std::clamp(sv->layout.scrollOffsetX + stepX, 0.0f, maxOffX);
                    const float nextY = std::clamp(sv->layout.scrollOffsetY + stepY, 0.0f, maxOffY);
                    (void)world_->SetScrollOffsets(svId, nextX, nextY);
                }
                consumed = true;
            }
        }
    }

    return InputDispatchResult{consumed, ResolveCursorForNode(focusedNode_)};
}

VisualNodeId VisualInputRouter::HitTest(Point viewportPoint) const noexcept {
    if (!world_ || !world_->Root().IsValid()) {
        return VisualNodeId{};
    }
    return HitTestNodeRecursive(*world_, world_->Root(), viewportPoint);
}

void VisualInputRouter::SetPointerCapture(VisualNodeId node) noexcept {
    SetPointerCaptureFor(activeDispatchPointerId_, node);
}

void VisualInputRouter::ReleasePointerCapture(VisualNodeId node) noexcept {
    ReleasePointerCaptureFor(activeDispatchPointerId_, node);
}

void VisualInputRouter::SetPointerCaptureFor(std::uint32_t pointerId, VisualNodeId node) noexcept {
    PointerSlot* slot = FindOrAllocPointerSlot(pointerId);
    if (!slot) {
        return;
    }
    slot->capturedNode = (world_ && world_->IsAlive(node)) ? node : VisualNodeId{};
    if (platformHooks_ && platformHooks_->setPointerCapture && slot->capturedNode.IsValid()) {
        platformHooks_->setPointerCapture(slot->capturedNode);
    }
}

void VisualInputRouter::ReleasePointerCaptureFor(std::uint32_t pointerId, VisualNodeId node) noexcept {
    PointerSlot* slot = FindPointerSlot(pointerId);
    if (!slot) {
        return;
    }
    if (!node.IsValid() || slot->capturedNode == node) {
        const VisualNodeId prev = slot->capturedNode;
        slot->capturedNode = VisualNodeId{};
        if (platformHooks_ && platformHooks_->releasePointerCapture && prev.IsValid()) {
            platformHooks_->releasePointerCapture(prev);
        }
    }
}

void VisualInputRouter::CancelPointerInteraction() noexcept {
    for (PointerSlot& slot : pointers_) {
        if (!slot.active) {
            continue;
        }
        if (slot.capturedNode.IsValid()) {
            ReleasePointerCaptureFor(slot.pointerId, slot.capturedNode);
        }
        if (slot.hoveredNode.IsValid() && world_ && world_->IsAlive(slot.hoveredNode)) {
            NativeInputEvent leaveEv{};
            leaveEv.kind = NativeInputEventKind::PointerMove;
            leaveEv.pointerId = slot.pointerId;
            (void)DispatchWithCallbackMask(
                world_, scriptDispatcher_, slot.hoveredNode, VisualCallback_PointerLeave, leaveEv, false);
        }
        if (world_) {
            world_->DispatchMotionListener(slot.hoveredMotion,slot.hoveredMotionShape,1u);
            // Loss of capture releases the authored press but is never a click.
            if (slot.pressedMotion.IsValid())
                world_->DispatchMotionListener(slot.pressedMotion,slot.pressedMotionShape,3u);
        }
        slot = PointerSlot{};
    }
}

VisualNodeId VisualInputRouter::CapturedNode(std::uint32_t pointerId) const noexcept {
    const PointerSlot* slot = FindPointerSlot(pointerId);
    return slot ? slot->capturedNode : VisualNodeId{};
}

VisualNodeId VisualInputRouter::HoveredNode(std::uint32_t pointerId) const noexcept {
    const PointerSlot* slot = FindPointerSlot(pointerId);
    return slot ? slot->hoveredNode : VisualNodeId{};
}

bool VisualInputRouter::WantsMouseCapture() const noexcept {
    for (const PointerSlot& slot : pointers_) {
        if (!slot.active) {
            continue;
        }
        if (slot.capturedNode.IsValid() && (!world_ || world_->IsAlive(slot.capturedNode))) {
            return true;
        }
        if (slot.hoveredNode.IsValid() && (!world_ || world_->IsAlive(slot.hoveredNode))) {
            return true;
        }
    }
    return false;
}

bool VisualInputRouter::HasTextInputFocus() const noexcept {
    if (imeActive_) {
        return true;
    }
    if (world_ && focusedNode_.IsValid() && world_->IsAlive(focusedNode_)) {
        const VisualNode* node = world_->GetNode(focusedNode_);
        return node && node->layout.isTextInput;
    }
    return false;
}

bool VisualInputRouter::SetFocus(VisualNodeId node) {
    const VisualNodeId sanitized = (world_ && world_->IsAlive(node)) ? node : VisualNodeId{};
    if (focusedNode_ == sanitized) {
        return true;
    }
    const VisualNodeId oldFocus = focusedNode_;
    focusedNode_ = sanitized;
    if (oldFocus.IsValid() && world_ && world_->IsAlive(oldFocus)) {
        NativeInputEvent ev{};
        (void)DispatchWithCallbackMask(
            world_, scriptDispatcher_, oldFocus, VisualCallback_FocusChanged, ev, false);
    }
    if (imeActive_) {
        const VisualNode* newNode = (world_ && focusedNode_.IsValid()) ? world_->GetNode(focusedNode_) : nullptr;
        if (!newNode || !newNode->layout.isTextInput) {
            SyncImeCaretRect(Rect{}, false);
        }
    }
    if (focusedNode_.IsValid()) {
        NativeInputEvent ev{};
        ev.isDown = true;
        (void)DispatchWithCallbackMask(
            world_, scriptDispatcher_, focusedNode_, VisualCallback_FocusChanged, ev, false);
    }
    return true;
}

bool VisualInputRouter::MoveFocus(FocusDirection direction) {
    if (!world_ || !world_->Root().IsValid()) {
        return false;
    }
    std::vector<VisualNodeId> focusables;
    CollectFocusablesRecursive(*world_, world_->Root(), focusables);
    if (focusables.empty()) {
        return false;
    }

    auto it = std::find(focusables.begin(), focusables.end(), focusedNode_);
    if (direction == FocusDirection::Next) {
        if (it == focusables.end()) {
            return SetFocus(focusables.front());
        }
        const std::size_t idx = static_cast<std::size_t>(it - focusables.begin());
        return SetFocus(focusables[(idx + 1u) % focusables.size()]);
    }
    if (direction == FocusDirection::Previous) {
        if (it == focusables.end()) {
            return SetFocus(focusables.back());
        }
        const std::size_t idx = static_cast<std::size_t>(it - focusables.begin());
        const std::size_t prevIdx = (idx == 0u) ? (focusables.size() - 1u) : (idx - 1u);
        return SetFocus(focusables[prevIdx]);
    }

    if (it == focusables.end()) {
        return SetFocus(focusables.front());
    }

    const VisualNodeId explicitTarget = world_->GetXYFocusTarget(focusedNode_, direction);
    if (explicitTarget.IsValid()) {
        const VisualNode* tn = world_->GetNode(explicitTarget);
        if (tn && tn->layout.visibility == Visibility::Visible &&
            tn->layout.isEnabled && tn->layout.isFocusable) {
            return SetFocus(explicitTarget);
        }
    }

    const VisualNode* curNode = world_->GetNode(focusedNode_);
    if (!curNode) {
        return SetFocus(focusables.front());
    }
    const Point curCenter = NodeViewportCenter(*curNode);

    VisualNodeId bestId{};
    float bestScore = std::numeric_limits<float>::infinity();
    for (VisualNodeId candId : focusables) {
        if (candId == focusedNode_) {
            continue;
        }
        const VisualNode* candNode = world_->GetNode(candId);
        if (!candNode) {
            continue;
        }
        const Point candCenter = NodeViewportCenter(*candNode);
        const float dx = candCenter.x - curCenter.x;
        const float dy = candCenter.y - curCenter.y;
        float primary = 0.0f;
        float cross = 0.0f;
        bool validDir = false;
        switch (direction) {
            case FocusDirection::Left:
                validDir = (dx < -1e-3f);
                primary = -dx;
                cross = std::fabs(dy);
                break;
            case FocusDirection::Right:
                validDir = (dx > 1e-3f);
                primary = dx;
                cross = std::fabs(dy);
                break;
            case FocusDirection::Up:
                validDir = (dy < -1e-3f);
                primary = -dy;
                cross = std::fabs(dx);
                break;
            case FocusDirection::Down:
                validDir = (dy > 1e-3f);
                primary = dy;
                cross = std::fabs(dx);
                break;
            default:
                break;
        }
        if (!validDir) {
            continue;
        }
        const float score = primary * primary + 4.0f * cross * cross;
        if (score < bestScore) {
            bestScore = score;
            bestId = candId;
        }
    }
    return bestId.IsValid() ? SetFocus(bestId) : false;
}

void VisualInputRouter::SyncImeCaretRect(Rect caretScreenRect, bool active) noexcept {
    imeActive_ = active;
    imeCaretRect_ = caretScreenRect;
    if (imeHost_) {
        if (active && focusedNode_.IsValid()) {
            imeHost_->FocusTextInput(focusedNode_, caretScreenRect);
        } else if (!active) {
            imeHost_->BlurTextInput();
        }
    }
    if (platformHooks_ && platformHooks_->syncImeRect) {
        platformHooks_->syncImeRect(caretScreenRect, active);
    }
}

std::string VisualInputRouter::GetClipboardText() const {
    if (platformHooks_ && platformHooks_->getClipboardText) {
        return platformHooks_->getClipboardText();
    }
    return {};
}

void VisualInputRouter::SetClipboardText(std::string_view text) {
    if (platformHooks_ && platformHooks_->setClipboardText) {
        platformHooks_->setClipboardText(text);
    }
}

} // namespace aero
