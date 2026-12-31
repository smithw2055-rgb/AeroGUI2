#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include "aero/core/RsAliases.hpp"
#include "aero/drawing/Geometry.hpp"

namespace aero {

struct VisualNodeId {
    static constexpr std::uint32_t kInvalidIndex = 0xFFFFFFFFu;

    std::uint32_t index = kInvalidIndex;
    std::uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return index != kInvalidIndex && generation != 0u;
    }

    friend constexpr bool operator==(VisualNodeId a, VisualNodeId b) noexcept {
        return a.index == b.index && a.generation == b.generation;
    }

    friend constexpr bool operator!=(VisualNodeId a, VisualNodeId b) noexcept {
        return !(a == b);
    }
};

class ExecutionDomainContext;
class PagedRenderTree;
class VisualWorld;
struct VisualNode;

// ============================================================================
// IVisualExtension — Decoupled Extension Hook for VisualWorld Microkernel
// ============================================================================
// Core microkernel targets (aerogui_visual, aerogui_app_runtime) interact only
// with this interface and store zero extension-specific headers or state.
// Compiled under C++17 /GR- (no RTTI).

class IVisualExtension {
public:
    virtual ~IVisualExtension() = default;

    [[nodiscard]] virtual std::string_view ExtensionId() const noexcept = 0;

    [[nodiscard]] std::uint16_t OwnerTag() const noexcept { return ownerTag_; }
    void SetOwnerTag(std::uint16_t tag) noexcept { ownerTag_ = tag; }

    virtual void OnAttached(VisualWorld& world) noexcept { (void)world; }
    virtual void OnNodeDestroyed(VisualWorld& world, VisualNode& node) noexcept {
        (void)world;
        (void)node;
    }
    virtual void OnWorldCleared(VisualWorld& world) noexcept { (void)world; }

    // Layout & child transform hooks
    [[nodiscard]] virtual bool HandlesMeasure(
        const VisualWorld& world,
        const VisualNode& node) const noexcept {
        (void)world;
        (void)node;
        return false;
    }
    [[nodiscard]] virtual Size MeasureNode(
        const VisualWorld& world,
        const VisualNode& node,
        float innerAvailW,
        float innerAvailH) const {
        (void)world;
        (void)node;
        (void)innerAvailW;
        (void)innerAvailH;
        return Size{};
    }
    [[nodiscard]] virtual Matrix2D GetChildTransformOverride(
        const VisualWorld& world,
        const VisualNode& parent,
        VisualNodeId childId) const noexcept {
        (void)world;
        (void)parent;
        (void)childId;
        return Matrix2D::Identity();
    }

    // Render emission hooks
    [[nodiscard]] virtual bool HandlesRender(
        const VisualWorld& world,
        const VisualNode& node) const noexcept {
        (void)world;
        (void)node;
        return false;
    }
    virtual std::size_t EmitRenderNodes(
        PagedRenderTree& outTree,
        const VisualWorld& world,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) const {
        (void)outTree;
        (void)world;
        (void)node;
        (void)rect;
        (void)effOpacity;
        (void)world2D;
        (void)world3D;
        (void)has3D;
        (void)blend;
        return 0u;
    }

    // Hit testing & pointer routing hooks
    [[nodiscard]] virtual bool HandlesHitTest(
        const VisualWorld& world,
        const VisualNode& node) const noexcept {
        (void)world;
        (void)node;
        return false;
    }
    [[nodiscard]] virtual bool HitTestNode(
        const VisualWorld& world,
        const VisualNode& node,
        Point viewportPoint,
        Point localPt) const {
        (void)world;
        (void)node;
        (void)viewportPoint;
        (void)localPt;
        return true;
    }
    // eventType matches VisualInputRouter pointer event codes:
    // 0=enter, 1=exit, 2=down, 3=up, 4=move
    virtual void OnPointerRoute(
        VisualWorld& world,
        VisualNodeId hitNode,
        Point viewportPoint,
        std::uint8_t eventType,
        std::uint32_t pointerId) {
        (void)world;
        (void)hitNode;
        (void)viewportPoint;
        (void)eventType;
        (void)pointerId;
    }
    virtual void OnPointerCancel(
        VisualWorld& world,
        std::uint32_t pointerId) {
        (void)world;
        (void)pointerId;
    }
    [[nodiscard]] virtual bool HasPressedCapture(
        const VisualWorld& world,
        std::uint32_t pointerId) const noexcept {
        (void)world;
        (void)pointerId;
        return false;
    }

    // Frame step & 0% CPU idle tracking
    virtual void SetWakeCallback(void (*wakeFn)(void*) noexcept, void* userData) noexcept {
        (void)wakeFn;
        (void)userData;
    }
    virtual bool Step(
        VisualWorld& world,
        float dtSeconds,
        bool& outRequestScriptSync) {
        (void)world;
        (void)dtSeconds;
        (void)outRequestScriptSync;
        return false;
    }
    [[nodiscard]] virtual bool HasActiveWork(const VisualWorld& world) const noexcept {
        (void)world;
        return false;
    }

    // FFI host bindings
    virtual bool RegisterHostBindings(
        BindingRegistry& bindings,
        VisualWorld& world,
        ExecutionDomainContext& domains) {
        (void)bindings;
        (void)world;
        (void)domains;
        return true;
    }

private:
    std::uint16_t ownerTag_ = 0u;
};

using VisualExtensionFactoryFn = std::unique_ptr<IVisualExtension> (*)();

void RegisterGlobalVisualExtensionFactory(
    std::string_view extensionId,
    VisualExtensionFactoryFn factory);

void UnregisterGlobalVisualExtensionFactory(std::string_view extensionId);

void InstantiateGlobalVisualExtensions(VisualWorld& world);

} // namespace aero
