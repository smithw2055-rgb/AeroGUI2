#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aero/core/RsAliases.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/DrawingCommandBuffer.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"
#include "aero/visual/VisualHostBindings.hpp"
#include "aero/visual/VisualInputRouter.hpp"
#include "aero/visual/VisualTree.hpp"

namespace realscript::aot {
struct ProgramDescriptor;
} // namespace realscript::aot

namespace aero {

struct ViewConfig {
    std::shared_ptr<IRenderDevice> device;
    IRenderDevice* nonOwningDevice = nullptr;
    std::shared_ptr<UIResourceStore> resourceStore;
    std::uint32_t viewportWidth = 1280u;
    std::uint32_t viewportHeight = 720u;
    float dpiScale = 1.0f;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;
    Color clearColor{0.059f, 0.090f, 0.165f, 1.0f};
    bool clearMainTarget = true;
    bool standaloneSelfBackdropCapture = false;
    std::string entryClassName;
    std::string entryFunctionName;
    std::vector<std::string> assetSearchDirs;
    std::shared_ptr<realscript::runtime::ManagedHeap> simHeap;
    std::shared_ptr<realscript::runtime::ManagedHeap> uiHeap;
    std::shared_ptr<realscript::runtime::NativeHandleRegistry> nativeHandles;
};

class IView {
public:
    virtual ~IView() = default;

    // 1. Content & World Attachment
    virtual bool LoadArbc(
        const void* data,
        std::size_t size,
        std::string_view entryClassOrFn = {},
        std::string_view preferredEntryClass = {}) = 0;

    virtual bool LoadArbcFile(
        const std::filesystem::path& filePath,
        std::string_view entryClassOrFn = {},
        std::string_view preferredEntryClass = {}) = 0;

    virtual bool LoadProgramImage(
        std::shared_ptr<const ProgramImage> image,
        std::string_view entryClassOrFn = {},
        std::string_view preferredEntryClass = {}) = 0;

    virtual bool LoadAot(
        const realscript::aot::ProgramDescriptor* descriptor,
        std::string_view entryFunctionOrClass = {}) = 0;

    virtual void AttachVisualWorld(
        VisualWorld* externalWorld,
        DrawingCommandBuffer* externalDrawBuffer = nullptr) = 0;

    // 2. Viewport & Output Color Encoding
    virtual void Resize(std::uint32_t width, std::uint32_t height, float dpiScale = 1.0f) = 0;
    virtual void SetOutputColorEncoding(OutputColorEncoding encoding, float paperWhiteNits = 80.0f) = 0;
    virtual void SetClearColor(const Color& color, bool clearMainTarget = true) noexcept = 0;
    virtual void SetStandaloneSelfBackdropCapture(bool enabled) noexcept = 0;

    [[nodiscard]] virtual std::uint32_t Width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Height() const noexcept = 0;
    [[nodiscard]] virtual float DpiScale() const noexcept = 0;
    [[nodiscard]] virtual OutputColorEncoding ColorEncoding() const noexcept = 0;
    [[nodiscard]] virtual float PaperWhiteNits() const noexcept = 0;

    // 3. Simulation Update & Lock-Free RenderFramePacket Snapshot
    virtual void Update(double dtSeconds) = 0;
    virtual void ForceSync() = 0;
    [[nodiscard]] virtual std::shared_ptr<const RenderFramePacket> BuildRenderPacket() = 0;
    [[nodiscard]] virtual std::shared_ptr<const RenderFramePacket> LatestPacket() const noexcept = 0;
    [[nodiscard]] virtual bool NeedsOffscreen() const noexcept = 0;

    // 4. Two-Stage Rendering (RenderOffscreen -> RenderMainPass, zero mid-pass RT switches)
    virtual void RenderOffscreen(
        const NativeCommandContext& cmdCtx,
        TextureHandle optSceneColor = TextureHandle::Invalid()) = 0;

    virtual void RenderMainPass(
        const NativeCommandContext& cmdCtx,
        RenderTargetHandle targetRt = RenderTargetHandle::Invalid()) = 0;

    // 5. Input & Focus Routing
    virtual InputDispatchResult InjectPointerMove(
        float x,
        float y,
        std::uint8_t modifiers = KeyMod_None,
        std::uint32_t pointerId = 0u) = 0;

    virtual InputDispatchResult InjectPointerButton(
        float x,
        float y,
        PointerButton button,
        bool isDown,
        std::uint8_t modifiers = KeyMod_None,
        std::uint32_t pointerId = 0u) = 0;

    virtual InputDispatchResult InjectMouseWheel(
        float x,
        float y,
        float deltaX,
        float deltaY,
        std::uint8_t modifiers = KeyMod_None) = 0;

    virtual InputDispatchResult InjectKey(
        KeyCode key,
        bool isDown,
        std::uint8_t modifiers = KeyMod_None) = 0;
    virtual InputDispatchResult InjectTextInput(std::string_view utf8Text) = 0;
    virtual InputDispatchResult InjectGamepadButton(
        GamepadButton button,
        bool isDown,
        std::uint32_t gamepadIndex = 0u) = 0;
    virtual InputDispatchResult InjectGamepadAxes(
        float leftX,
        float leftY,
        float rightX,
        float rightY,
        float dtSeconds = 1.0f / 60.0f,
        std::uint32_t gamepadIndex = 0u) = 0;
    virtual InputDispatchResult InjectWorldRayUv(
        float u,
        float v,
        PointerButton button = PointerButton::Left,
        bool isDown = false,
        std::uint8_t modifiers = KeyMod_None,
        std::uint32_t pointerId = 0u,
        bool isButtonTransition = false) = 0;

    [[nodiscard]] virtual bool WantsMouseCapture() const noexcept = 0;
    [[nodiscard]] virtual bool HasTextInputFocus() const noexcept = 0;
    virtual bool SetFocus(VisualNodeId nodeId) = 0;
    virtual bool MoveFocus(FocusDirection direction = FocusDirection::Next) = 0;
    bool MoveFocus(bool reverse) {
        return MoveFocus(reverse ? FocusDirection::Previous : FocusDirection::Next);
    }

    // 6. Subsystem Accessors (for host/app composition & tests)
    [[nodiscard]] virtual VisualWorld& World() noexcept = 0;
    [[nodiscard]] virtual const VisualWorld& World() const noexcept = 0;
    [[nodiscard]] virtual DrawingCommandBuffer& DrawBuffer() noexcept = 0;
    [[nodiscard]] virtual VisualAnimationEngine& AnimationEngine() noexcept = 0;
    [[nodiscard]] virtual VisualInputRouter& InputRouter() noexcept = 0;
    [[nodiscard]] virtual const VisualInputRouter& InputRouter() const noexcept = 0;
    [[nodiscard]] virtual PagedRenderTree& RenderTree() noexcept = 0;
    [[nodiscard]] virtual const PagedRenderTree& RenderTree() const noexcept = 0;
    [[nodiscard]] virtual UIResourceStore* ResourceStore() const noexcept = 0;
    [[nodiscard]] virtual IRenderDevice* Device() const noexcept = 0;
    [[nodiscard]] virtual ExecutionDomainContext& Domains() noexcept = 0;
    [[nodiscard]] virtual std::string_view LastError() const noexcept = 0;

    // 7. Script / Sim Hooks & Platform Hooks
    virtual void SetPlatformHooks(const UIHostPlatformHooks& hooks) = 0;
    virtual void SetRenderDevice(std::shared_ptr<IRenderDevice> device, IRenderDevice* nonOwning = nullptr) = 0;
    virtual void AddAssetSearchDirectory(std::string_view directory) = 0;
    virtual void SetSimTickCallback(std::function<void(float)> callback) = 0;
    virtual bool BindSimFloatColumn(
        VisualNodeId nodeId,
        VisualAnimProp targetProp,
        const float* columnData,
        std::size_t rowIndex,
        std::size_t columnCount) = 0;
    virtual bool InvokeScriptMethod(
        ObjectRef targetObj,
        std::string_view methodName,
        const std::vector<UnifiedValue>& args,
        UnifiedValue* outResult = nullptr,
        DomainKind domain = DomainKind::UiPresentation) const = 0;
    [[nodiscard]] virtual ObjectRef RootObject() const noexcept = 0;
    [[nodiscard]] virtual ObjectRef SimObject() const noexcept = 0;
    [[nodiscard]] virtual const ProgramImage* LoadedProgramImage() const noexcept = 0;
    [[nodiscard]] virtual const Interpreter* LoadedInterpreter() const noexcept = 0;
    [[nodiscard]] virtual const realscript::aot::ProgramDescriptor* LoadedAotDescriptor() const noexcept = 0;
    [[nodiscard]] virtual realscript::aot::ExecutionContext* LoadedAotContext() const noexcept = 0;
    virtual void SetStencilJitHooks(
        std::function<void(const ProgramImage*, ExecutionDomainContext&)> onInstall,
        std::function<void()> onReset) = 0;
};

[[nodiscard]] std::unique_ptr<IView> CreateView(const ViewConfig& config = ViewConfig{});

} // namespace aero
