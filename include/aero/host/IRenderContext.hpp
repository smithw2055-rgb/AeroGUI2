#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aero/drawing/Geometry.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero {

class IDisplaySurface;

enum class RequestedBackend : std::uint8_t {
    Auto = 0,
    D3D11 = 1,
    D3D12 = 2,
    Vulkan = 3,
    Metal = 4,
    OpenGL = 5,
    WebGL2 = 6,
    WebGPU = 7,
    Software = 8,
};

[[nodiscard]] bool ParseBackendName(std::string_view name, RequestedBackend& outBackend) noexcept;
[[nodiscard]] std::string_view BackendCliName(RequestedBackend backend) noexcept;
[[nodiscard]] std::string_view BackendDisplayName(BackendKind kind) noexcept;

struct RenderContextConfig {
    RequestedBackend requestedBackend = RequestedBackend::Auto;
    IDisplaySurface* surface = nullptr;
    std::uint32_t width = 1280u;
    std::uint32_t height = 720u;
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 80.0f;
    Color clearColor{0.059f, 0.090f, 0.165f, 1.0f};
    bool enableVsync = true;
    bool preferSoftwareOnAuto = false;
    bool allowSoftwareFallbackOnAuto = true;
    // Optional borrowed native GPU objects (e.g. ID3D11Device* / ID3D11DeviceContext*)
    // for same-device zero-copy game-engine integration (no second device, no shared-texture copy).
    void* externalNativeDevice = nullptr;
    void* externalNativeContext = nullptr;
};

class IRenderContext {
public:
    virtual ~IRenderContext() = default;

    virtual bool Initialize(const RenderContextConfig& config, std::string* outDiag = nullptr) = 0;
    virtual void Shutdown() noexcept = 0;

    [[nodiscard]] virtual bool IsInitialized() const noexcept = 0;
    [[nodiscard]] virtual BackendKind Kind() const noexcept = 0;
    [[nodiscard]] virtual std::string_view BackendName() const noexcept = 0;
    [[nodiscard]] virtual IRenderDevice* Device() const noexcept = 0;
    [[nodiscard]] virtual std::shared_ptr<IRenderDevice> SharedDevice() const noexcept = 0;

    [[nodiscard]] virtual RenderTargetHandle AcquireNextFrame() = 0;
    virtual void Present(RenderTargetHandle frameRt) = 0;
    virtual void Resize(std::uint32_t width, std::uint32_t height) = 0;

    [[nodiscard]] virtual bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const = 0;

    // Direct borrowed native GPU shader-resource view (e.g. ID3D11ShaderResourceView*)
    // valid on the same device when integrated with a host game engine.
    [[nodiscard]] virtual void* NativeColorSrv(
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const noexcept {
        outWidth = 0u;
        outHeight = 0u;
        return nullptr;
    }

    virtual void SetRetainPresentedBackbuffer(bool enabled) noexcept { (void)enabled; }

    [[nodiscard]] virtual std::uint32_t Width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Height() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t FrameInFlightIndex() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t FrameNumber() const noexcept = 0;
    [[nodiscard]] virtual std::string_view LastDiagnostics() const noexcept = 0;
};

} // namespace aero
