#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "aero/motion/UnifiedMotionRuntime.hpp"
#include "aero/visual/VisualExtension.hpp"
#include "aero/visual/VisualTree.hpp"

namespace aero {
class PagedRenderTree;
class UIResourceStore;
} // namespace aero

namespace aero::motion {

inline constexpr std::string_view kMotionExtensionId = "aero.motion";
inline constexpr std::uint8_t kMotionRoleScene = 1u;
inline constexpr std::uint8_t kMotionRoleStage = 2u;

struct VisualMotionBinding {
    std::string source;
    std::string artboardName;
    std::string stateMachineName;
    Stretch stretch = Stretch::Uniform;
    StretchDirection stretchDir = StretchDirection::Both;
    std::uint32_t tintRgba = 0xFFFFFFFFu;
};

struct VisualMotionStageCamera {
    float cameraX = 0.0f;
    float cameraY = 0.0f;
    float zoom = 1.0f;
    float rotationDeg = 0.0f;
    float pivotNormX = 0.5f;
    float pivotNormY = 0.5f;
};

struct VisualMotionEvent {
    VisualNodeId nodeId{};
    std::int32_t eventId = 0;
    std::int32_t intArg = 0;
    float floatArg = 0.0f;
    std::string name;
    std::string stringArg;
};

struct VisualMotionOverlapHit {
    VisualNodeId nodeA{};
    VisualNodeId nodeB{};
    std::uint32_t colliderIdxA = 0u;
    std::uint32_t colliderIdxB = 0u;
    std::string nameA;
    std::string nameB;
    float contactX = 0.0f;
    float contactY = 0.0f;
    float penetration = 0.0f;
};

class MotionVisualExtension final : public IVisualExtension {
public:
    MotionVisualExtension() = default;
    ~MotionVisualExtension() override = default;

    [[nodiscard]] std::string_view ExtensionId() const noexcept override { return kMotionExtensionId; }

    void OnNodeDestroyed(VisualWorld& world, VisualNode& node) noexcept override;
    void OnWorldCleared(VisualWorld& world) noexcept override;

    [[nodiscard]] bool HandlesMeasure(const VisualWorld& world, const VisualNode& node) const noexcept override;
    [[nodiscard]] Size MeasureNode(
        const VisualWorld& world,
        const VisualNode& node,
        float innerAvailW,
        float innerAvailH) const override;
    [[nodiscard]] Matrix2D GetChildTransformOverride(
        const VisualWorld& world,
        const VisualNode& parent,
        VisualNodeId childId) const noexcept override;

    [[nodiscard]] bool HandlesRender(const VisualWorld& world, const VisualNode& node) const noexcept override;
    std::size_t EmitRenderNodes(
        PagedRenderTree& outTree,
        const VisualWorld& world,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) const override;

    [[nodiscard]] bool HandlesHitTest(const VisualWorld& world, const VisualNode& node) const noexcept override;
    [[nodiscard]] bool HitTestNode(
        const VisualWorld& world,
        const VisualNode& node,
        Point viewportPoint,
        Point localPt) const override;
    void OnPointerRoute(
        VisualWorld& world,
        VisualNodeId hitNode,
        Point viewportPoint,
        std::uint8_t eventType,
        std::uint32_t pointerId) override;
    void OnPointerCancel(VisualWorld& world, std::uint32_t pointerId) override;
    [[nodiscard]] bool HasPressedCapture(const VisualWorld& world, std::uint32_t pointerId) const noexcept override;

    void SetWakeCallback(void (*wakeFn)(void*) noexcept, void* userData) noexcept override;
    bool Step(VisualWorld& world, float dtSeconds, bool& outRequestScriptSync) override;
    [[nodiscard]] bool HasActiveWork(const VisualWorld& world) const noexcept override;

    bool RegisterHostBindings(
        BindingRegistry& bindings,
        VisualWorld& world,
        ExecutionDomainContext& domains) override;

    // Motion extension public APIs
    [[nodiscard]] bool IsOwnedSceneNode(const VisualNode& node) const noexcept {
        return node.extensionOwnerTag == OwnerTag() && node.extensionRole == kMotionRoleScene;
    }
    [[nodiscard]] bool IsOwnedStageNode(const VisualNode& node) const noexcept {
        return node.extensionOwnerTag == OwnerTag() && node.extensionRole == kMotionRoleStage;
    }
    [[nodiscard]] UnifiedMotionRuntime& Runtime();
    [[nodiscard]] UnifiedMotionRuntime* RuntimeIfCreated() noexcept { return motionRuntime_.get(); }
    [[nodiscard]] const UnifiedMotionRuntime* RuntimeIfCreated() const noexcept { return motionRuntime_.get(); }

    bool AttachSceneRole(VisualWorld& world, VisualNodeId id) noexcept;
    bool AttachStageRole(VisualWorld& world, VisualNodeId id) noexcept;

    [[nodiscard]] std::shared_ptr<const MotionDocumentOwner> ResolveMotionDocument(
        const VisualWorld& world,
        std::string_view assetPath);
    bool SetMotionSource(
        VisualWorld& world,
        VisualNodeId id,
        std::string_view assetPath,
        std::string_view artboardName = {},
        std::string_view stateMachineName = {});
    bool SetMotionDocument(
        VisualWorld& world,
        VisualNodeId id,
        std::shared_ptr<const MotionDocumentOwner> doc,
        std::string_view artboardName = {},
        std::string_view stateMachineName = {});
    bool SetMotionDocumentByIndex(
        VisualWorld& world,
        VisualNodeId id,
        std::shared_ptr<const MotionDocumentOwner> doc,
        std::uint32_t artboardIndex,
        std::uint32_t stateMachineIndex);
    bool SetMotionStretch(
        VisualWorld& world,
        VisualNodeId id,
        Stretch stretch,
        StretchDirection dir = StretchDirection::Both,
        std::uint32_t tintRgba = 0xFFFFFFFFu);
    bool SetMotionBool(VisualWorld& world, VisualNodeId id, std::string_view inputName, bool value);
    bool SetMotionNumber(VisualWorld& world, VisualNodeId id, std::string_view inputName, float value);
    bool FireMotionTrigger(VisualWorld& world, VisualNodeId id, std::string_view triggerName);
    bool PlayMotionClip(VisualWorld& world, VisualNodeId id, std::uint32_t clipIdx, float startTimeSec = 0.0f);
    bool SetMotionPaused(VisualWorld& world, VisualNodeId id, bool paused);
    bool SetMotionSpeed(VisualWorld& world, VisualNodeId id, float speed);
    bool SetMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float x, float y);
    bool SetMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float rotDeg);
    bool SetMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float sx, float sy);
    bool SetMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float opacity);
    bool ClearMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
    bool ClearMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
    bool ClearMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
    bool ClearMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
    bool ClearMotionNodeOverrides(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
    [[nodiscard]] bool GetMotionNaturalSize(
        const VisualWorld& world,
        VisualNodeId id,
        float& outWidth,
        float& outHeight) const noexcept;
    [[nodiscard]] bool GetMotionNodeTransform(
        const VisualWorld& world,
        VisualNodeId id,
        std::string_view nodeName,
        float& outX,
        float& outY,
        float& outRotRad,
        float& outSx,
        float& outSy) const noexcept;
    [[nodiscard]] const VisualMotionBinding* GetMotionBinding(VisualNodeId id) const noexcept;

    std::size_t PumpMotionEvents(VisualWorld& world);
    std::size_t MarkMotionNodesVisualDirty(VisualWorld& world);
    [[nodiscard]] std::size_t BeginConsumeMotionEvents();
    [[nodiscard]] const VisualMotionEvent* GetConsumedMotionEvent(std::size_t idx) const noexcept;
    [[nodiscard]] ObjectRef GetConsumedMotionEventOwner(const VisualWorld& world, std::size_t idx) const noexcept;
    void SetMotionEventCallback(std::function<void(const VisualMotionEvent&)> cb) {
        motionEventCallback_ = std::move(cb);
    }

    bool SetStageCamera(
        VisualWorld& world,
        VisualNodeId stageId,
        float camX,
        float camY,
        float zoom,
        float rotDeg);
    bool SetStageLayerParallax(
        VisualWorld& world,
        VisualNodeId childId,
        float parallaxX,
        float parallaxY);
    [[nodiscard]] std::pair<float, float> GetStageLayerParallax(VisualNodeId childId) const noexcept;
    [[nodiscard]] Matrix2D ComputeStageCameraMatrix(
        const VisualWorld& world,
        VisualNodeId stageId,
        float parallaxX = 1.0f,
        float parallaxY = 1.0f) const noexcept;
    [[nodiscard]] Point StageScreenToWorld(
        const VisualWorld& world,
        VisualNodeId stageId,
        Point screenPt) const noexcept;
    [[nodiscard]] Point StageWorldToScreen(
        const VisualWorld& world,
        VisualNodeId stageId,
        Point worldPt) const noexcept;

    std::size_t QueryMotionOverlaps(
        const VisualWorld& world,
        VisualNodeId stageOrRootId,
        std::uint16_t layerMask,
        std::uint8_t roleA,
        std::uint8_t roleB,
        std::vector<VisualMotionOverlapHit>& outHits) const;
    std::size_t QueryMotionOverlapsCached(
        const VisualWorld& world,
        VisualNodeId stageOrRootId,
        std::uint16_t layerMask,
        std::uint8_t roleA,
        std::uint8_t roleB);
    [[nodiscard]] const VisualMotionOverlapHit* GetCachedMotionOverlap(std::size_t idx) const noexcept;
    [[nodiscard]] ObjectRef GetCachedMotionOverlapOwnerA(const VisualWorld& world, std::size_t idx) const noexcept;
    [[nodiscard]] ObjectRef GetCachedMotionOverlapOwnerB(const VisualWorld& world, std::size_t idx) const noexcept;
    [[nodiscard]] std::uint32_t PickMotionListenerTarget(
        const VisualWorld& world,
        VisualNodeId id,
        Point position) const;
    void DispatchMotionListener(
        VisualWorld& world,
        VisualNodeId id,
        std::uint32_t shape,
        std::uint8_t event);
    [[nodiscard]] bool QueryMotionPointHit(
        const VisualWorld& world,
        VisualNodeId motionNodeId,
        Point worldPt,
        std::uint16_t layerMask,
        std::string& outColliderName) const;

private:
    struct PointerHoverState {
        VisualNodeId hoveredMotion{};
        VisualNodeId pressedMotion{};
        std::uint32_t hoveredMotionShape = 0xFFFFFFFFu;
        std::uint32_t pressedMotionShape = 0xFFFFFFFFu;
    };

    struct BindingEntry {
        std::uint32_t generation = 0u;
        VisualMotionBinding binding{};
    };
    struct StageCameraEntry {
        std::uint32_t generation = 0u;
        VisualMotionStageCamera camera{};
    };
    struct ParallaxEntry {
        std::uint32_t generation = 0u;
        float x = 1.0f;
        float y = 1.0f;
    };

    std::unique_ptr<UnifiedMotionRuntime> motionRuntime_;
    std::unordered_map<std::uint32_t, BindingEntry> motionBindings_;
    std::unordered_map<std::uint32_t, VisualNodeId> motionInstanceToNode_;
    std::unordered_map<std::string, std::shared_ptr<const MotionDocumentOwner>> motionDocCache_;
    std::unordered_map<std::uint32_t, StageCameraEntry> motionStageCameras_;
    std::unordered_map<std::uint32_t, ParallaxEntry> stageLayerParallax_;
    std::vector<VisualMotionEvent> pendingMotionEvents_;
    std::vector<VisualMotionEvent> consumedMotionEvents_;
    std::vector<VisualMotionOverlapHit> lastMotionOverlapHits_;
    std::function<void(const VisualMotionEvent&)> motionEventCallback_;
    std::unordered_map<std::uint32_t, PointerHoverState> pointerStates_;
    void (*wakeFn_)(void*) noexcept = nullptr;
    void* wakeUserData_ = nullptr;
};

// Registration & convenience APIs for hosts, tools, and tests
void RegisterMotionExtension();
void UnregisterMotionExtension();

[[nodiscard]] MotionVisualExtension* EnsureMotionExtension(VisualWorld& world);
[[nodiscard]] MotionVisualExtension* GetMotionExtension(VisualWorld& world) noexcept;
[[nodiscard]] const MotionVisualExtension* GetMotionExtension(const VisualWorld& world) noexcept;

[[nodiscard]] VisualNodeId CreateMotionSceneNode(VisualWorld& world);
[[nodiscard]] VisualNodeId CreateMotionStageNode(VisualWorld& world);
[[nodiscard]] bool IsMotionSceneNode(const VisualNode& node) noexcept;
[[nodiscard]] bool IsMotionStageNode(const VisualNode& node) noexcept;

[[nodiscard]] UnifiedMotionRuntime* MotionRuntimeIfCreated(VisualWorld& world) noexcept;
[[nodiscard]] const UnifiedMotionRuntime* MotionRuntimeIfCreated(const VisualWorld& world) noexcept;
[[nodiscard]] UnifiedMotionRuntime& MotionRuntime(VisualWorld& world);

bool SetMotionSource(
    VisualWorld& world,
    VisualNodeId id,
    std::string_view assetPath,
    std::string_view artboardName = {},
    std::string_view stateMachineName = {});
bool SetMotionDocument(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::string_view artboardName = {},
    std::string_view stateMachineName = {});
bool SetMotionDocumentByIndex(
    VisualWorld& world,
    VisualNodeId id,
    std::shared_ptr<const MotionDocumentOwner> doc,
    std::uint32_t artboardIndex,
    std::uint32_t stateMachineIndex);
bool SetMotionStretch(
    VisualWorld& world,
    VisualNodeId id,
    Stretch stretch,
    StretchDirection dir = StretchDirection::Both,
    std::uint32_t tintRgba = 0xFFFFFFFFu);
bool SetMotionBool(VisualWorld& world, VisualNodeId id, std::string_view inputName, bool value);
bool SetMotionNumber(VisualWorld& world, VisualNodeId id, std::string_view inputName, float value);
bool FireMotionTrigger(VisualWorld& world, VisualNodeId id, std::string_view triggerName);
bool PlayMotionClip(VisualWorld& world, VisualNodeId id, std::uint32_t clipIdx, float startTimeSec = 0.0f);
bool SetMotionPaused(VisualWorld& world, VisualNodeId id, bool paused);
bool SetMotionSpeed(VisualWorld& world, VisualNodeId id, float speed);
bool SetMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float x, float y);
bool SetMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float rotDeg);
bool SetMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float sx, float sy);
bool SetMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName, float opacity);
bool ClearMotionNodeTarget(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
bool ClearMotionNodeRotation(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
bool ClearMotionNodeScale(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
bool ClearMotionNodeOpacity(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
bool ClearMotionNodeOverrides(VisualWorld& world, VisualNodeId id, std::string_view nodeName);
[[nodiscard]] bool GetMotionNaturalSize(
    const VisualWorld& world,
    VisualNodeId id,
    float& outWidth,
    float& outHeight) noexcept;
[[nodiscard]] bool GetMotionNodeTransform(
    const VisualWorld& world,
    VisualNodeId id,
    std::string_view nodeName,
    float& outX,
    float& outY,
    float& outRotRad,
    float& outSx,
    float& outSy) noexcept;
[[nodiscard]] const VisualMotionBinding* GetMotionBinding(const VisualWorld& world, VisualNodeId id) noexcept;
std::size_t PumpMotionEvents(VisualWorld& world);
std::size_t MarkMotionNodesVisualDirty(VisualWorld& world);
void SetMotionEventCallback(VisualWorld& world, std::function<void(const VisualMotionEvent&)> cb);
bool SetStageCamera(VisualWorld& world, VisualNodeId stageId, float camX, float camY, float zoom, float rotDeg);
bool SetStageLayerParallax(VisualWorld& world, VisualNodeId childId, float parallaxX, float parallaxY);
[[nodiscard]] Matrix2D ComputeStageCameraMatrix(
    const VisualWorld& world,
    VisualNodeId stageId,
    float parallaxX = 1.0f,
    float parallaxY = 1.0f) noexcept;
[[nodiscard]] Point StageScreenToWorld(const VisualWorld& world, VisualNodeId stageId, Point screenPt) noexcept;
[[nodiscard]] Point StageWorldToScreen(const VisualWorld& world, VisualNodeId stageId, Point worldPt) noexcept;
std::size_t QueryMotionOverlaps(
    const VisualWorld& world,
    VisualNodeId stageOrRootId,
    std::uint16_t layerMask,
    std::uint8_t roleA,
    std::uint8_t roleB,
    std::vector<VisualMotionOverlapHit>& outHits);
[[nodiscard]] std::uint32_t PickMotionListenerTarget(const VisualWorld& world, VisualNodeId id, Point position);
void DispatchMotionListener(VisualWorld& world, VisualNodeId id, std::uint32_t shape, std::uint8_t event);
[[nodiscard]] bool QueryMotionPointHit(
    const VisualWorld& world,
    VisualNodeId motionNodeId,
    Point worldPt,
    std::uint16_t layerMask,
    std::string& outColliderName);

std::size_t EmitMotionSceneVisual(
    PagedRenderTree& tree,
    const MotionVisualExtension& ext,
    const VisualWorld& world,
    const VisualNode& node,
    const Rect& rect,
    float effOpacity,
    const Matrix2D& world2D,
    const Matrix4x4& world3D,
    bool has3D,
    BlendingMode blend);

std::size_t BuildMotionVectorLayer(
    const MotionDocumentView& doc,
    std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,
    const std::vector<MotionMat2D>& worldMats,
    float elapsedTimeSec,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t localNode,
    PagedRenderTree& tree,
    UIResourceStore* resources);

} // namespace aero::motion
