#include "aero/host/IRenderContext.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/host/IDisplaySurface.hpp"

#include "aero/core/StringUtils.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#if !defined(__EMSCRIPTEN__)
#include "aero/render/rhi/GlRenderDevice.hpp"
#include "aero/render/rhi/VulkanRenderDevice.hpp"
#include "../render/rhi/VulkanRhiAbi.hpp"
#endif
#if defined(__EMSCRIPTEN__) || defined(AERO_BUILD_PORTABLE_WEBGL2)
#include "aero/render/rhi/WebGl2RenderDevice.hpp"
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten/html5_webgl.h>
#endif
#if defined(AERO_HAS_WEBGPU_RHI) || defined(AERO_BUILD_PORTABLE_WEBGPU)
#include "aero/render/rhi/WebGpuRenderDevice.hpp"
#endif

#if defined(_WIN32)
#include "aero/render/rhi/D3D11RenderDevice.hpp"
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#endif
#if defined(__APPLE__)
#include "aero/render/rhi/MetalRenderDevice.hpp"
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_5.h>
#endif

namespace aero {

bool ParseBackendName(std::string_view name, RequestedBackend& outBackend) noexcept {
    if (str::EqualsIgnoreCase(name, "auto")) {
        outBackend = RequestedBackend::Auto;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "d3d11")) {
        outBackend = RequestedBackend::D3D11;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "d3d12")) {
        outBackend = RequestedBackend::D3D12;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "vk") || str::EqualsIgnoreCase(name, "vulkan")) {
        outBackend = RequestedBackend::Vulkan;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "mtl") || str::EqualsIgnoreCase(name, "metal")) {
        outBackend = RequestedBackend::Metal;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "gl") || str::EqualsIgnoreCase(name, "opengl")) {
        outBackend = RequestedBackend::OpenGL;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "webgl2")) {
        outBackend = RequestedBackend::WebGL2;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "wgpu") || str::EqualsIgnoreCase(name, "webgpu")) {
        outBackend = RequestedBackend::WebGPU;
        return true;
    }
    if (str::EqualsIgnoreCase(name, "sw") || str::EqualsIgnoreCase(name, "software")) {
        outBackend = RequestedBackend::Software;
        return true;
    }
    return false;
}

std::string_view BackendCliName(RequestedBackend backend) noexcept {
    switch (backend) {
        case RequestedBackend::Auto:     return "auto";
        case RequestedBackend::D3D11:    return "d3d11";
        case RequestedBackend::D3D12:    return "d3d12";
        case RequestedBackend::Vulkan:   return "vk";
        case RequestedBackend::Metal:    return "mtl";
        case RequestedBackend::OpenGL:   return "gl";
        case RequestedBackend::WebGL2:   return "webgl2";
        case RequestedBackend::WebGPU:   return "wgpu";
        case RequestedBackend::Software: return "sw";
        default:                         return "auto";
    }
}

std::string_view BackendDisplayName(BackendKind kind) noexcept {
    switch (kind) {
        case BackendKind::D3D11:        return "d3d11";
        case BackendKind::D3D12:        return "d3d12";
        case BackendKind::Vulkan:       return "vk";
        case BackendKind::Metal:        return "mtl";
        case BackendKind::OpenGL:       return "gl";
        case BackendKind::WebGL2:       return "webgl2";
        case BackendKind::WebGPU:       return "wgpu";
        case BackendKind::Software:     return "sw";
        case BackendKind::CustomEngine: return "custom";
        default:                        return "unknown";
    }
}

namespace {

class SoftwareRenderContext final : public IRenderContext {
public:
    ~SoftwareRenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;

        device_ = std::make_shared<SoftwareRenderDevice>();
        EnsureBackbufferRt();
        if (!backbufferRt_.IsValid()) {
            diagnostics_ = "SoftwareRenderDevice failed to create backbuffer RenderTarget.";
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        initialized_ = true;
        diagnostics_ = "SoftwareRenderContext initialized.";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_ && backbufferRt_.IsValid()) {
            device_->DestroyRenderTarget(backbufferRt_);
            backbufferRt_ = RenderTargetHandle::Invalid();
        }
        device_.reset();
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::Software; }
    std::string_view BackendName() const noexcept override { return "sw"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        EnsureBackbufferRt();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return backbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        device_->EndFrame();
        if (surface_ && surface_->NativeHandle().IsWindowed()) {
            std::vector<std::uint8_t> px;
            std::uint32_t rw = 0u, rh = 0u;
            if (device_->ReadbackRenderTargetRgba8(backbufferRt_, px, rw, rh)) {
                surface_->PresentSoftwareRgba8(rw, rh, px.data());
            }
        }
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw != width_ || nh != height_) {
            width_ = nw;
            height_ = nh;
            if (device_ && backbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(backbufferRt_);
                backbufferRt_ = RenderTargetHandle::Invalid();
            }
            EnsureBackbufferRt();
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_ || !backbufferRt_.IsValid()) return false;
        return device_->ReadbackRenderTargetRgba8(backbufferRt_, outRgba8, outWidth, outHeight);
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    void EnsureBackbufferRt() {
        if (device_ && !backbufferRt_.IsValid()) {
            RenderTargetDesc rtd{};
            rtd.width = width_;
            rtd.height = height_;
            rtd.format = TextureFormat::RGBA8_UNORM;
            rtd.outputEncoding = outputEncoding_;
            rtd.paperWhiteNits = paperWhiteNits_;
            backbufferRt_ = device_->CreateRenderTarget(rtd);
        }
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<SoftwareRenderDevice> device_;
    RenderTargetHandle backbufferRt_{};
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};

#if !defined(__EMSCRIPTEN__)
class OpenGlRenderContext final : public IRenderContext {
public:
    ~OpenGlRenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());

#if defined(_WIN32)
        HWND targetHwnd = nullptr;
        HDC targetHdc = nullptr;
        if (isWindowed_) {
            targetHwnd = static_cast<HWND>(surface_->NativeHandle().windowHandle);
            targetHdc = static_cast<HDC>(surface_->NativeHandle().deviceContextHandle);
        } else {
            // Create hidden helper HWND so `--backend gl` runs a real OpenGL 3.3 Core GPU context even headless
            static bool sHiddenClassReg = false;
            HINSTANCE hInst = GetModuleHandleW(nullptr);
            constexpr const wchar_t* kHiddenCls = L"AeroGui3HiddenWglHelperClass";
            if (!sHiddenClassReg) {
                WNDCLASSEXW wc{};
                wc.cbSize = sizeof(WNDCLASSEXW);
                wc.style = CS_OWNDC;
                wc.lpfnWndProc = DefWindowProcW;
                wc.hInstance = hInst;
                wc.lpszClassName = kHiddenCls;
                if (RegisterClassExW(&wc) != 0) sHiddenClassReg = true;
            }
            ownedHiddenHwnd_ = CreateWindowExW(
                0, kHiddenCls, L"", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr, hInst, nullptr);
            if (!ownedHiddenHwnd_) {
                diagnostics_ = "Failed to create hidden WGL helper window.";
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
            targetHwnd = ownedHiddenHwnd_;
            ownedHiddenHdc_ = GetDC(ownedHiddenHwnd_);
            targetHdc = ownedHiddenHdc_;
        }

        if (!targetHwnd || !targetHdc) {
            diagnostics_ = "Win32 OpenGL RenderContext missing valid HDC/HWND.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        activeHdc_ = targetHdc;

        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cAlphaBits = 8;
        pfd.cStencilBits = 8;
        const int pf = ChoosePixelFormat(targetHdc, &pfd);
        if (pf == 0 || SetPixelFormat(targetHdc, pf, &pfd) == FALSE) {
            diagnostics_ = "Win32 OpenGL SetPixelFormat failed.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        openglModule_ = LoadLibraryA("opengl32.dll");
        if (!openglModule_) {
            diagnostics_ = "Failed to load opengl32.dll.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        auto wglCreate = reinterpret_cast<HGLRC (WINAPI*)(HDC)>(GetProcAddress(openglModule_, "wglCreateContext"));
        auto wglMakeCur = reinterpret_cast<BOOL (WINAPI*)(HDC, HGLRC)>(GetProcAddress(openglModule_, "wglMakeCurrent"));
        auto wglDelete = reinterpret_cast<BOOL (WINAPI*)(HGLRC)>(GetProcAddress(openglModule_, "wglDeleteContext"));
        auto wglGetProc = reinterpret_cast<PROC (WINAPI*)(LPCSTR)>(GetProcAddress(openglModule_, "wglGetProcAddress"));
        wglMakeCurrentFn_ = reinterpret_cast<void*>(wglMakeCur);
        wglDeleteContextFn_ = reinterpret_cast<void*>(wglDelete);

        HGLRC tempRc = wglCreate ? wglCreate(targetHdc) : nullptr;
        if (!tempRc || !wglMakeCur || wglMakeCur(targetHdc, tempRc) == FALSE) {
            if (tempRc && wglDelete) wglDelete(tempRc);
            diagnostics_ = "Failed to create or activate WGL context.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        HGLRC finalRc = tempRc;
        if (wglGetProc) {
            using CreateAttribsFn = HGLRC (WINAPI*)(HDC, HGLRC, const int*);
            if (auto createAttribs = reinterpret_cast<CreateAttribsFn>(wglGetProc("wglCreateContextAttribsARB"))) {
                const int attribs[] = {
                    0x2091, 3,      // WGL_CONTEXT_MAJOR_VERSION_ARB
                    0x2092, 3,      // WGL_CONTEXT_MINOR_VERSION_ARB
                    0x9126, 0x0001, // WGL_CONTEXT_CORE_PROFILE_BIT_ARB
                    0
                };
                if (HGLRC coreRc = createAttribs(targetHdc, nullptr, attribs)) {
                    wglMakeCur(targetHdc, coreRc);
                    if (wglDelete) wglDelete(tempRc);
                    finalRc = coreRc;
                }
            }
            using SwapIntervalFn = BOOL (WINAPI*)(int);
            if (auto swapInt = reinterpret_cast<SwapIntervalFn>(wglGetProc("wglSwapIntervalEXT"))) {
                (void)swapInt(config.enableVsync ? 1 : 0);
            }
        }
        hglrc_ = finalRc;
#else
        diagnostics_ = "OpenGlRenderContext offscreen/windowed WGL/GLX setup requires active GL context on non-Win32.";
        if (!isWindowed_) {
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
#endif

        device_ = std::make_shared<GlRenderDevice>();
        GlRenderDeviceConfig glCfg{};
        glCfg.saveAndRestoreState = false;
        if (!device_->Initialize(glCfg)) {
            diagnostics_ = "GlRenderDevice initialization failed: " + std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        EnsureFrameTarget();
        initialized_ = true;
        diagnostics_ = isWindowed_
            ? "OpenGlRenderContext (WGL 3.3 Core + GlRenderDevice) initialized."
            : "OpenGlRenderContext (Offscreen WGL 3.3 Core + GlRenderDevice) initialized.";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_) {
            MakeContextCurrent();
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (externalBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(externalBackbufferRt_);
                externalBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
#if defined(_WIN32)
        if (hglrc_) {
            auto wglMakeCur = reinterpret_cast<BOOL (WINAPI*)(HDC, HGLRC)>(wglMakeCurrentFn_);
            auto wglDel = reinterpret_cast<BOOL (WINAPI*)(HGLRC)>(wglDeleteContextFn_);
            if (wglMakeCur) wglMakeCur(nullptr, nullptr);
            if (wglDel) wglDel(hglrc_);
            hglrc_ = nullptr;
        }
        if (openglModule_) {
            FreeLibrary(openglModule_);
            openglModule_ = nullptr;
        }
        if (ownedHiddenHdc_ && ownedHiddenHwnd_) {
            ReleaseDC(ownedHiddenHwnd_, ownedHiddenHdc_);
            ownedHiddenHdc_ = nullptr;
        }
        if (ownedHiddenHwnd_) {
            DestroyWindow(ownedHiddenHwnd_);
            ownedHiddenHwnd_ = nullptr;
        }
        activeHdc_ = nullptr;
#endif
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::OpenGL; }
    std::string_view BackendName() const noexcept override { return "gl"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        MakeContextCurrent();
        EnsureFrameTarget();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        MakeContextCurrent();
        device_->EndFrame();
#if defined(_WIN32)
        if (isWindowed_ && activeHdc_) {
            SwapBuffers(activeHdc_);
        }
#endif
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw != width_ || nh != height_) {
            width_ = nw;
            height_ = nh;
            MakeContextCurrent();
            if (device_ && offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (device_ && externalBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(externalBackbufferRt_);
                externalBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            EnsureFrameTarget();
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        MakeContextCurrent();
        const RenderTargetHandle target = isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
        if (!device_->ReadbackRenderTargetRgba8(target, width_, height_, outRgba8)) {
            return false;
        }
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    void MakeContextCurrent() const noexcept {
#if defined(_WIN32)
        if (activeHdc_ && hglrc_ && wglMakeCurrentFn_) {
            auto fn = reinterpret_cast<BOOL (WINAPI*)(HDC, HGLRC)>(wglMakeCurrentFn_);
            (void)fn(activeHdc_, hglrc_);
        }
#endif
    }

    void EnsureFrameTarget() {
        if (!device_) return;
        if (isWindowed_) {
            if (!externalBackbufferRt_.IsValid()) {
                RenderTargetDesc ext{};
                ext.width = width_;
                ext.height = height_;
                ext.format = TextureFormat::RGBA8_UNORM;
                ext.outputEncoding = outputEncoding_;
                ext.paperWhiteNits = paperWhiteNits_;
                ext.isExternalBackbuffer = true;
                ext.nativeTargetView = nullptr;
                ext.needStencil = device_->Caps().supportsGpuVectorStencil;
                externalBackbufferRt_ = device_->CreateRenderTarget(ext);
            }
        } else {
            if (!offscreenBackbufferRt_.IsValid()) {
                RenderTargetDesc off{};
                off.width = width_;
                off.height = height_;
                off.format = TextureFormat::RGBA8_UNORM;
                off.outputEncoding = outputEncoding_;
                off.paperWhiteNits = paperWhiteNits_;
                off.isExternalBackbuffer = false;
                off.needStencil = device_->Caps().supportsGpuVectorStencil;
                offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
            }
        }
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<GlRenderDevice> device_;
    RenderTargetHandle externalBackbufferRt_{};
    RenderTargetHandle offscreenBackbufferRt_{};
    bool isWindowed_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;

#if defined(_WIN32)
    HWND ownedHiddenHwnd_ = nullptr;
    HDC ownedHiddenHdc_ = nullptr;
    HDC activeHdc_ = nullptr;
    HMODULE openglModule_ = nullptr;
    HGLRC hglrc_ = nullptr;
    void* wglMakeCurrentFn_ = nullptr;
    void* wglDeleteContextFn_ = nullptr;
#endif
};
#endif

#if defined(_WIN32)
class D3D11RenderContext final : public IRenderContext {
public:
    ~D3D11RenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;
        enableVsync_ = config.enableVsync;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());

        device_ = std::make_shared<D3D11RenderDevice>();
        D3D11RenderDeviceConfig d3dCfg{};
        integratedExternalDevice_ = (config.externalNativeDevice != nullptr || config.externalNativeContext != nullptr);
        d3dCfg.externalDevice = static_cast<ID3D11Device*>(config.externalNativeDevice);
        d3dCfg.externalContext = static_cast<ID3D11DeviceContext*>(config.externalNativeContext);
        d3dCfg.saveAndRestoreState = integratedExternalDevice_;
        d3dCfg.singleThreadedDevice = !integratedExternalDevice_;
        if (const char* dbgEnv = std::getenv("AERO_D3D11_DEBUG")) {
            d3dCfg.enableDebugLayer = (dbgEnv[0] == '1');
        }
        if (!device_->Initialize(d3dCfg)) {
            diagnostics_ = "D3D11RenderDevice initialization failed: " + std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        if (isWindowed_) {
            HWND hwnd = static_cast<HWND>(surface_->NativeHandle().windowHandle);
            if (!hwnd) {
                diagnostics_ = "D3D11RenderContext missing Win32 HWND.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
            IDXGIDevice* dxgiDev = nullptr;
            IDXGIAdapter* adapter = nullptr;
            IDXGIFactory2* factory2 = nullptr;
            ID3D11Device* d3dDev = device_->D3DDevice();
            if (!d3dDev ||
                FAILED(d3dDev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDev))) || !dxgiDev ||
                FAILED(dxgiDev->GetAdapter(&adapter)) || !adapter ||
                FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory2))) || !factory2) {
                if (factory2) factory2->Release();
                if (adapter) adapter->Release();
                if (dxgiDev) dxgiDev->Release();
                diagnostics_ = "Failed to acquire IDXGIFactory2 from D3D11 device.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }

            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = width_;
            scd.Height = height_;
            scd.Format = BackbufferDxgiFormat();
            scd.Stereo = FALSE;
            scd.SampleDesc.Count = 1u;
            scd.SampleDesc.Quality = 0u;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = 2u;
            scd.Scaling = DXGI_SCALING_STRETCH;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            scd.Flags = 0u;

            HRESULT hr = factory2->CreateSwapChainForHwnd(d3dDev, hwnd, &scd, nullptr, nullptr, &swapChain_);
            if (SUCCEEDED(hr) && swapChain_) {
                (void)factory2->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            }
            factory2->Release();
            adapter->Release();
            dxgiDev->Release();

            if (FAILED(hr) || !swapChain_) {
                diagnostics_ = "D3D11 CreateSwapChainForHwnd (DXGI_SWAP_EFFECT_FLIP_DISCARD) failed.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
        }

        if (!EnsureFrameTarget()) {
            diagnostics_ = "D3D11RenderContext failed to create backbuffer RenderTarget.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        initialized_ = true;
        diagnostics_ = isWindowed_
            ? "D3D11RenderContext (DXGI_SWAP_EFFECT_FLIP_DISCARD + D3D11RenderDevice) initialized."
            : (integratedExternalDevice_
                ? "D3D11RenderContext (Integrated Host D3D11 Device + Offscreen RT) initialized."
                : "D3D11RenderContext (Headless RT + D3D11RenderDevice) initialized.");
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        ReleaseSwapChainTargets();
        if (swapChain_) {
            swapChain_->Release();
            swapChain_ = nullptr;
        }
        if (device_) {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        hasPresentedFrame_ = false;
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::D3D11; }
    std::string_view BackendName() const noexcept override { return "d3d11"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        if (!EnsureFrameTarget()) return RenderTargetHandle::Invalid();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
    }

    void SetRetainPresentedBackbuffer(bool enabled) noexcept override {
        retainPresentedBackbuffer_ = enabled;
        if (!enabled) {
            hasPresentedFrame_ = false;
        }
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        if (isWindowed_ && swapChain_) {
            if (retainPresentedBackbuffer_ && backbufferTex_ && device_->ImmediateContext()) {
                EnsureLastPresentedShadowTex();
                if (lastPresentedTex_) {
                    device_->ImmediateContext()->CopyResource(lastPresentedTex_, backbufferTex_);
                    hasPresentedFrame_ = true;
                }
            } else {
                hasPresentedFrame_ = false;
            }
        }
        device_->EndFrame();
        if (isWindowed_ && swapChain_) {
            (void)swapChain_->Present(enableVsync_ ? 1u : 0u, 0u);
        }
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw != width_ || nh != height_) {
            width_ = nw;
            height_ = nh;
            if (isWindowed_ && swapChain_) {
                ReleaseSwapChainTargets();
                if (device_ && device_->ImmediateContext()) {
                    ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
                    device_->ImmediateContext()->PSSetShaderResources(0u, 2u, nullSrvs);
                    device_->ImmediateContext()->OMSetRenderTargets(0u, nullptr, nullptr);
                    device_->ImmediateContext()->Flush();
                }
                const HRESULT rHr = swapChain_->ResizeBuffers(0u, nw, nh, DXGI_FORMAT_UNKNOWN, 0u);
                if (FAILED(rHr) || !EnsureFrameTarget()) {
                    diagnostics_ = "D3D11RenderContext::Resize failed to resize swapchain or recreate backbuffer RTV.";
                }
            } else if (device_) {
                if (offscreenBackbufferRt_.IsValid()) {
                    device_->DestroyRenderTarget(offscreenBackbufferRt_);
                    offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
                }
                (void)EnsureFrameTarget();
            }
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        if (!isWindowed_) {
            if (!device_->ReadbackRenderTargetRgba8(offscreenBackbufferRt_, width_, height_, outRgba8)) {
                return false;
            }
            outWidth = width_;
            outHeight = height_;
            return true;
        }
        ID3D11Texture2D* srcTex = (hasPresentedFrame_ && lastPresentedTex_) ? lastPresentedTex_ : backbufferTex_;
        if (!srcTex || !device_->D3DDevice() || !device_->ImmediateContext()) return false;
        D3D11_TEXTURE2D_DESC td{};
        srcTex->GetDesc(&td);
        D3D11_TEXTURE2D_DESC stDesc = td;
        stDesc.Usage = D3D11_USAGE_STAGING;
        stDesc.BindFlags = 0u;
        stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stDesc.MiscFlags = 0u;
        ID3D11Texture2D* staging = nullptr;
        if (FAILED(device_->D3DDevice()->CreateTexture2D(&stDesc, nullptr, &staging)) || !staging) {
            return false;
        }
        device_->ImmediateContext()->CopyResource(staging, srcTex);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(device_->ImmediateContext()->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped)) || !mapped.pData) {
            staging->Release();
            return false;
        }
        outWidth = td.Width;
        outHeight = td.Height;
        outRgba8.resize(static_cast<std::size_t>(td.Width) * td.Height * 4u);
        const bool isBgra =
            (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
             td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
             td.Format == DXGI_FORMAT_B8G8R8X8_UNORM ||
             td.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
        for (UINT y = 0u; y < td.Height; ++y) {
            const std::uint8_t* srcRow = static_cast<const std::uint8_t*>(mapped.pData) +
                static_cast<std::size_t>(y) * mapped.RowPitch;
            std::uint8_t* dstRow = outRgba8.data() + static_cast<std::size_t>(y) * td.Width * 4u;
            if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const auto* hrow = reinterpret_cast<const std::uint16_t*>(srcRow);
                for (UINT x = 0u; x < td.Width; ++x) {
                    for (UINT c = 0u; c < 4u; ++c) {
                        const float fv = HalfToFloat(hrow[x * 4u + c]);
                        const float clamped = std::clamp(std::isfinite(fv) ? fv : 0.0f, 0.0f, 1.0f);
                        dstRow[x * 4u + c] = static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
                    }
                }
            } else if (td.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                const auto* urow = reinterpret_cast<const std::uint32_t*>(srcRow);
                for (UINT x = 0u; x < td.Width; ++x) {
                    const std::uint32_t p = urow[x];
                    dstRow[x * 4u + 0u] = static_cast<std::uint8_t>(((p >> 0u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 1u] = static_cast<std::uint8_t>(((p >> 10u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 2u] = static_cast<std::uint8_t>(((p >> 20u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 3u] = static_cast<std::uint8_t>(((p >> 30u) & 0x3u) * 255u / 3u);
                }
            } else if (isBgra) {
                for (UINT x = 0u; x < td.Width; ++x) {
                    dstRow[x * 4u + 0u] = srcRow[x * 4u + 2u];
                    dstRow[x * 4u + 1u] = srcRow[x * 4u + 1u];
                    dstRow[x * 4u + 2u] = srcRow[x * 4u + 0u];
                    dstRow[x * 4u + 3u] = (td.Format == DXGI_FORMAT_B8G8R8X8_UNORM || td.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB)
                        ? 255u
                        : srcRow[x * 4u + 3u];
                }
            } else {
                std::memcpy(dstRow, srcRow, static_cast<std::size_t>(td.Width) * 4u);
            }
        }
        device_->ImmediateContext()->Unmap(staging, 0u);
        staging->Release();
        return true;
    }

    void* NativeColorSrv(std::uint32_t& outWidth, std::uint32_t& outHeight) const noexcept override {
        if (!initialized_ || !device_ || isWindowed_ || !offscreenBackbufferRt_.IsValid()) {
            outWidth = 0u;
            outHeight = 0u;
            return nullptr;
        }
        ID3D11ShaderResourceView* srv = device_->RenderTargetD3D11Srv(offscreenBackbufferRt_);
        if (!srv) {
            outWidth = 0u;
            outHeight = 0u;
            return nullptr;
        }
        outWidth = width_;
        outHeight = height_;
        return static_cast<void*>(srv);
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    [[nodiscard]] DXGI_FORMAT BackbufferDxgiFormat() const noexcept {
        switch (outputEncoding_) {
            case OutputColorEncoding::HdrScRgb: return DXGI_FORMAT_R16G16B16A16_FLOAT;
            case OutputColorEncoding::HdrPq10:  return DXGI_FORMAT_R10G10B10A2_UNORM;
            default:                            return DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    [[nodiscard]] TextureFormat BackbufferTextureFormat() const noexcept {
        switch (outputEncoding_) {
            case OutputColorEncoding::HdrScRgb: return TextureFormat::RGBA16F;
            case OutputColorEncoding::HdrPq10:  return TextureFormat::RGB10A2_UNORM;
            default:                            return TextureFormat::RGBA8_UNORM;
        }
    }

    void EnsureLastPresentedShadowTex() noexcept {
        if (lastPresentedTex_ || !backbufferTex_ || !device_ || !device_->D3DDevice()) return;
        D3D11_TEXTURE2D_DESC td{};
        backbufferTex_->GetDesc(&td);
        td.BindFlags = 0u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.CPUAccessFlags = 0u;
        td.MiscFlags = 0u;
        (void)device_->D3DDevice()->CreateTexture2D(&td, nullptr, &lastPresentedTex_);
    }

    void ReleaseSwapChainTargets() noexcept {
        if (device_ && externalBackbufferRt_.IsValid()) {
            device_->DestroyRenderTarget(externalBackbufferRt_);
            externalBackbufferRt_ = RenderTargetHandle::Invalid();
        }
        if (backbufferRtv_) {
            backbufferRtv_->Release();
            backbufferRtv_ = nullptr;
        }
        if (backbufferTex_) {
            backbufferTex_->Release();
            backbufferTex_ = nullptr;
        }
        if (lastPresentedTex_) {
            lastPresentedTex_->Release();
            lastPresentedTex_ = nullptr;
        }
        hasPresentedFrame_ = false;
    }

    bool EnsureFrameTarget() {
        if (!device_) return false;
        if (isWindowed_) {
            if (!externalBackbufferRt_.IsValid() && swapChain_ && device_->D3DDevice()) {
                if (FAILED(swapChain_->GetBuffer(0u, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backbufferTex_))) || !backbufferTex_) {
                    return false;
                }
                if (FAILED(device_->D3DDevice()->CreateRenderTargetView(backbufferTex_, nullptr, &backbufferRtv_)) || !backbufferRtv_) {
                    return false;
                }
                RenderTargetDesc ext{};
                ext.width = width_;
                ext.height = height_;
                ext.format = BackbufferTextureFormat();
                ext.outputEncoding = outputEncoding_;
                ext.paperWhiteNits = paperWhiteNits_;
                ext.isExternalBackbuffer = true;
                ext.nativeTargetView = backbufferRtv_;
                ext.needStencil = device_->Caps().supportsGpuVectorStencil;
                externalBackbufferRt_ = device_->CreateRenderTarget(ext);
                return externalBackbufferRt_.IsValid();
            }
            return externalBackbufferRt_.IsValid();
        }
        if (!offscreenBackbufferRt_.IsValid()) {
            RenderTargetDesc off{};
            off.width = width_;
            off.height = height_;
            off.format = BackbufferTextureFormat();
            off.outputEncoding = outputEncoding_;
            off.paperWhiteNits = paperWhiteNits_;
            off.isExternalBackbuffer = false;
            off.needStencil = device_->Caps().supportsGpuVectorStencil;
            offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
        }
        return offscreenBackbufferRt_.IsValid();
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<D3D11RenderDevice> device_;
    IDXGISwapChain1* swapChain_ = nullptr;
    ID3D11Texture2D* backbufferTex_ = nullptr;
    ID3D11Texture2D* lastPresentedTex_ = nullptr;
    bool integratedExternalDevice_ = false;
    ID3D11RenderTargetView* backbufferRtv_ = nullptr;
    RenderTargetHandle externalBackbufferRt_{};
    RenderTargetHandle offscreenBackbufferRt_{};
    bool isWindowed_ = false;
    bool enableVsync_ = true;
    bool retainPresentedBackbuffer_ = true;
    bool hasPresentedFrame_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};

class D3D12RenderContext final : public IRenderContext {
public:
    ~D3D12RenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;
        enableVsync_ = config.enableVsync;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());

        device_ = std::make_shared<D3D12RenderDevice>();
        D3D12RenderDeviceConfig d3dCfg{};
        d3dCfg.saveAndRestoreState = false;
        d3dCfg.defaultBackbufferDxgiFormat = static_cast<std::uint32_t>(BackbufferDxgiFormat());
#if !defined(NDEBUG)
        d3dCfg.enableDebugLayer = true;
#endif
        if (const char* dbgEnv = std::getenv("AERO_D3D12_DEBUG")) {
            d3dCfg.enableDebugLayer = (dbgEnv[0] == '1');
        }
        if (!device_->Initialize(d3dCfg)) {
            diagnostics_ = "D3D12RenderDevice initialization failed: " + std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        if (isWindowed_) {
            HWND hwnd = static_cast<HWND>(surface_->NativeHandle().windowHandle);
            auto* queue = static_cast<ID3D12CommandQueue*>(device_->ActiveCommandQueue());
            if (!hwnd || !queue) {
                diagnostics_ = "D3D12RenderContext missing Win32 HWND or command queue.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
            dxgiModule_ = LoadLibraryW(L"dxgi.dll");
            if (!dxgiModule_) {
                diagnostics_ = "D3D12RenderContext failed to load dxgi.dll.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
            using CreateDxgiFactory2Fn = HRESULT (WINAPI*)(UINT, REFIID, void**);
            auto createFactory2 = reinterpret_cast<CreateDxgiFactory2Fn>(
                GetProcAddress(dxgiModule_, "CreateDXGIFactory2"));
            if (!createFactory2) {
                diagnostics_ = "dxgi.dll missing CreateDXGIFactory2.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
            IDXGIFactory4* factory4 = nullptr;
            const UINT fFlags = device_->IsDebugLayerActive() ? DXGI_CREATE_FACTORY_DEBUG : 0u;
            if (FAILED(createFactory2(fFlags, __uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory4))) || !factory4) {
                if (FAILED(createFactory2(0u, __uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory4))) || !factory4) {
                    diagnostics_ = "D3D12RenderContext CreateDXGIFactory2 failed.";
                    Shutdown();
                    if (outDiag) *outDiag = diagnostics_;
                    return false;
                }
            }

            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = width_;
            scd.Height = height_;
            scd.Format = BackbufferDxgiFormat();
            scd.Stereo = FALSE;
            scd.SampleDesc.Count = 1u;
            scd.SampleDesc.Quality = 0u;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = kSwapBufferCount;
            scd.Scaling = DXGI_SCALING_STRETCH;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

            IDXGISwapChain1* sc1 = nullptr;
            HRESULT hr = factory4->CreateSwapChainForHwnd(queue, hwnd, &scd, nullptr, nullptr, &sc1);
            if (SUCCEEDED(hr) && sc1) {
                (void)factory4->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
                hr = sc1->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain_));
                sc1->Release();
            }
            factory4->Release();
            if (FAILED(hr) || !swapChain_) {
                diagnostics_ = "D3D12 CreateSwapChainForHwnd (DXGI_SWAP_EFFECT_FLIP_DISCARD) failed.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
        }

        if (!EnsureFrameTargets()) {
            diagnostics_ = "D3D12RenderContext failed to create backbuffer RenderTargets.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        initialized_ = true;
        diagnostics_ = isWindowed_
            ? "D3D12RenderContext (3-buffer FLIP_DISCARD + D3D12RenderDevice) initialized."
            : "D3D12RenderContext (Headless RT + D3D12RenderDevice) initialized.";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_) {
            device_->WaitForGpuIdle();
        }
        ReleaseSwapChainTargets();
        if (swapChain_) {
            swapChain_->Release();
            swapChain_ = nullptr;
        }
        if (device_) {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        if (dxgiModule_) {
            FreeLibrary(dxgiModule_);
            dxgiModule_ = nullptr;
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::D3D12; }
    std::string_view BackendName() const noexcept override { return "d3d12"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        if (!EnsureFrameTargets()) return RenderTargetHandle::Invalid();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        if (isWindowed_ && swapChain_) {
            currentBackbufferIdx_ = swapChain_->GetCurrentBackBufferIndex() % kSwapBufferCount;
        }
        device_->BeginFrame(frameNumber_, frameSlot_);
        return isWindowed_ ? swapChainRts_[currentBackbufferIdx_] : offscreenBackbufferRt_;
    }

    void SetRetainPresentedBackbuffer(bool enabled) noexcept override {
        retainPresentedBackbuffer_ = enabled;
        if (!enabled) {
            hasPresentedFrame_ = false;
        }
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        if (isWindowed_ && swapChain_) {
            const NativeCommandContext cmdCtx{
                BackendKind::D3D12,
                device_->ActiveCommandList(),
                nullptr,
                frameSlot_};
            const RenderTargetHandle activeRt = swapChainRts_[currentBackbufferIdx_];
            if (retainPresentedBackbuffer_) {
                EnsureLastPresentedRt();
                if (lastPresentedRt_.IsValid() && device_->CopyRenderTarget(cmdCtx, activeRt, lastPresentedRt_)) {
                    hasPresentedFrame_ = true;
                }
            } else {
                hasPresentedFrame_ = false;
            }
            device_->TransitionRenderTargetForPresent(cmdCtx, activeRt);
        }
        device_->EndFrame();
        lastPresentedBackbufferIdx_ = currentBackbufferIdx_;
        if (isWindowed_ && swapChain_) {
            (void)swapChain_->Present(enableVsync_ ? 1u : 0u, 0u);
        }
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw != width_ || nh != height_) {
            width_ = nw;
            height_ = nh;
            if (device_) {
                device_->WaitForGpuIdle();
            }
            if (isWindowed_ && swapChain_) {
                ReleaseSwapChainTargets();
                const HRESULT rHr = swapChain_->ResizeBuffers(kSwapBufferCount, nw, nh, DXGI_FORMAT_UNKNOWN, 0u);
                if (FAILED(rHr) || !EnsureFrameTargets()) {
                    diagnostics_ = "D3D12RenderContext::Resize failed to resize swapchain or recreate backbuffer RTVs.";
                }
                currentBackbufferIdx_ = swapChain_->GetCurrentBackBufferIndex() % kSwapBufferCount;
            } else if (device_) {
                if (offscreenBackbufferRt_.IsValid()) {
                    device_->DestroyRenderTarget(offscreenBackbufferRt_);
                    offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
                }
                device_->WaitForGpuIdle();
                if (!EnsureFrameTargets()) {
                    diagnostics_ = "D3D12RenderContext::Resize failed to recreate headless offscreen RT.";
                }
            }
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        const RenderTargetHandle target = isWindowed_
            ? ((hasPresentedFrame_ && lastPresentedRt_.IsValid()) ? lastPresentedRt_ : swapChainRts_[lastPresentedBackbufferIdx_])
            : offscreenBackbufferRt_;
        if (!target.IsValid()) return false;
        if (!device_->ReadbackRenderTargetRgba8(target, width_, height_, outRgba8)) {
            return false;
        }
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    static constexpr std::uint32_t kSwapBufferCount = 3u;

    [[nodiscard]] DXGI_FORMAT BackbufferDxgiFormat() const noexcept {
        switch (outputEncoding_) {
            case OutputColorEncoding::HdrScRgb: return DXGI_FORMAT_R16G16B16A16_FLOAT;
            case OutputColorEncoding::HdrPq10:  return DXGI_FORMAT_R10G10B10A2_UNORM;
            default:                            return DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    [[nodiscard]] TextureFormat BackbufferTextureFormat() const noexcept {
        switch (outputEncoding_) {
            case OutputColorEncoding::HdrScRgb: return TextureFormat::RGBA16F;
            case OutputColorEncoding::HdrPq10:  return TextureFormat::RGB10A2_UNORM;
            default:                            return TextureFormat::RGBA8_UNORM;
        }
    }

    void ReleaseSwapChainTargets() noexcept {
        for (std::uint32_t i = 0u; i < kSwapBufferCount; ++i) {
            if (device_ && swapChainRts_[i].IsValid()) {
                device_->DestroyRenderTarget(swapChainRts_[i]);
                swapChainRts_[i] = RenderTargetHandle::Invalid();
            }
        }
        if (device_ && lastPresentedRt_.IsValid()) {
            device_->DestroyRenderTarget(lastPresentedRt_);
            lastPresentedRt_ = RenderTargetHandle::Invalid();
        }
        hasPresentedFrame_ = false;
        if (device_) {
            device_->WaitForGpuIdle();
        }
    }

    bool EnsureFrameTargets() {
        if (!device_) return false;
        if (isWindowed_) {
            if (!swapChain_) return false;
            if (!swapChainRts_[0].IsValid()) {
                for (std::uint32_t i = 0u; i < kSwapBufferCount; ++i) {
                    ID3D12Resource* bbRes = nullptr;
                    if (FAILED(swapChain_->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&bbRes))) ||
                        !bbRes) {
                        return false;
                    }
                    RenderTargetDesc ext{};
                    ext.width = width_;
                    ext.height = height_;
                    ext.format = BackbufferTextureFormat();
                    ext.outputEncoding = outputEncoding_;
                    ext.paperWhiteNits = paperWhiteNits_;
                    ext.isExternalBackbuffer = true;
                    ext.nativeTargetView = bbRes;
                    ext.needStencil = device_->Caps().supportsGpuVectorStencil;
                    swapChainRts_[i] = device_->CreateRenderTarget(ext);
                    bbRes->Release();
                    if (!swapChainRts_[i].IsValid()) {
                        return false;
                    }
                }
                if (retainPresentedBackbuffer_) {
                    EnsureLastPresentedRt();
                }
            }
            return true;
        }
        if (!offscreenBackbufferRt_.IsValid()) {
            RenderTargetDesc off{};
            off.width = width_;
            off.height = height_;
            off.format = BackbufferTextureFormat();
            off.outputEncoding = outputEncoding_;
            off.paperWhiteNits = paperWhiteNits_;
            off.isExternalBackbuffer = false;
            off.needStencil = device_->Caps().supportsGpuVectorStencil;
            offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
        }
        return offscreenBackbufferRt_.IsValid();
    }

    void EnsureLastPresentedRt() {
        if (lastPresentedRt_.IsValid() || !device_) return;
        RenderTargetDesc cap{};
        cap.width = width_;
        cap.height = height_;
        cap.format = BackbufferTextureFormat();
        cap.outputEncoding = outputEncoding_;
        cap.paperWhiteNits = paperWhiteNits_;
        cap.isExternalBackbuffer = false;
        lastPresentedRt_ = device_->CreateRenderTarget(cap);
    }

    IDisplaySurface* surface_ = nullptr;
    HMODULE dxgiModule_ = nullptr;
    std::shared_ptr<D3D12RenderDevice> device_;
    IDXGISwapChain3* swapChain_ = nullptr;
    std::array<RenderTargetHandle, kSwapBufferCount> swapChainRts_{};
    RenderTargetHandle lastPresentedRt_{};
    RenderTargetHandle offscreenBackbufferRt_{};
    std::uint32_t currentBackbufferIdx_ = 0u;
    std::uint32_t lastPresentedBackbufferIdx_ = 0u;
    bool isWindowed_ = false;
    bool enableVsync_ = true;
    bool retainPresentedBackbuffer_ = true;
    bool hasPresentedFrame_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};
#endif

#if !defined(__EMSCRIPTEN__)
class VulkanRenderContext final : public IRenderContext {
public:
    ~VulkanRenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;
        enableVsync_ = config.enableVsync;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());

        device_ = std::make_shared<VulkanRenderDevice>();
        VulkanRenderDeviceConfig vkCfg{};
        vkCfg.saveAndRestoreState = false;
        vkCfg.preferDiscreteGpu = true;
        vkCfg.defaultBackbufferVkFormat = static_cast<std::uint32_t>(DesiredBackbufferVkFormat());
        if (const char* valEnv = std::getenv("AERO_VK_VALIDATION")) {
            vkCfg.enableValidation = (valEnv[0] == '1');
        }
        if (isWindowed_) {
            const DisplaySurfaceKind sKind = surface_->NativeHandle().kind;
            vkCfg.extraInstanceExtensions.push_back("VK_KHR_surface");
            if (sKind == DisplaySurfaceKind::Win32) {
                vkCfg.extraInstanceExtensions.push_back("VK_KHR_win32_surface");
            } else if (sKind == DisplaySurfaceKind::PosixX11) {
                vkCfg.extraInstanceExtensions.push_back("VK_KHR_xlib_surface");
            }
            vkCfg.extraDeviceExtensions.push_back("VK_KHR_swapchain");
        }

        if (!device_->Initialize(vkCfg)) {
            diagnostics_ = "VulkanRenderDevice initialization failed: " + std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        if (isWindowed_) {
            if (!InitializeSwapChainWsiLocked()) {
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
        } else if (!EnsureOffscreenRtLocked()) {
            diagnostics_ = "VulkanRenderContext failed to create headless offscreen RenderTarget.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        initialized_ = true;
        diagnostics_ = isWindowed_
            ? (device_->IsDynamicRenderingActive()
                ? "VulkanRenderContext (VkSwapchainKHR + VK_KHR_dynamic_rendering) initialized."
                : "VulkanRenderContext (VkSwapchainKHR + legacy VkRenderPass) initialized.")
            : (device_->IsDynamicRenderingActive()
                ? "VulkanRenderContext (Headless RT + VK_KHR_dynamic_rendering) initialized."
                : "VulkanRenderContext (Headless RT + legacy VkRenderPass) initialized.");
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_) {
            device_->WaitForGpuIdle();
        }
        ReleaseSwapChainLocked();
        auto vkDev = device_ ? static_cast<rhi::vk::VkDevice>(device_->ActiveDevice()) : nullptr;
        auto vkInst = device_ ? static_cast<rhi::vk::VkInstance>(device_->ActiveInstance()) : nullptr;
        if (vkDev && pfnDestroySemaphore_) {
            for (auto& sem : imageAvailableSemaphores_) {
                if (sem != rhi::vk::VK_NULL_HANDLE) {
                    pfnDestroySemaphore_(vkDev, sem, nullptr);
                    sem = rhi::vk::VK_NULL_HANDLE;
                }
            }
        }
        if (vkInst && surfaceKhr_ != rhi::vk::VK_NULL_HANDLE && pfnDestroySurfaceKHR_) {
            pfnDestroySurfaceKHR_(vkInst, surfaceKhr_, nullptr);
            surfaceKhr_ = rhi::vk::VK_NULL_HANDLE;
        }
        if (device_) {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::Vulkan; }
    std::string_view BackendName() const noexcept override { return "vk"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        if (!isWindowed_ && !EnsureOffscreenRtLocked()) return RenderTargetHandle::Invalid();

        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);

        if (isWindowed_ && swapChain_ != rhi::vk::VK_NULL_HANDLE) {
            auto vkDev = static_cast<rhi::vk::VkDevice>(device_->ActiveDevice());
            std::uint32_t imgIdx = 0u;
            rhi::vk::VkResult res = pfnAcquireNextImageKHR_(
                vkDev,
                swapChain_,
                ~0ULL,
                imageAvailableSemaphores_[frameSlot_],
                rhi::vk::VK_NULL_HANDLE,
                &imgIdx);
            if (res == rhi::vk::VK_ERROR_OUT_OF_DATE_KHR) {
                device_->EndFrame();
                device_->WaitForGpuIdle();
                if (!RecreateSwapChainLocked()) {
                    return RenderTargetHandle::Invalid();
                }
                frameNumber_ += 1u;
                frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
                device_->BeginFrame(frameNumber_, frameSlot_);
                res = pfnAcquireNextImageKHR_(
                    vkDev,
                    swapChain_,
                    ~0ULL,
                    imageAvailableSemaphores_[frameSlot_],
                    rhi::vk::VK_NULL_HANDLE,
                    &imgIdx);
            }
            if ((res != rhi::vk::VK_SUCCESS && res != rhi::vk::VK_SUBOPTIMAL_KHR) ||
                imgIdx >= swapChainRts_.size()) {
                return RenderTargetHandle::Invalid();
            }
            currentBackbufferIdx_ = imgIdx;
            return swapChainRts_[currentBackbufferIdx_];
        }
        return offscreenBackbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        if (isWindowed_ && swapChain_ != rhi::vk::VK_NULL_HANDLE &&
            currentBackbufferIdx_ < swapChainRts_.size() &&
            currentBackbufferIdx_ < renderFinishedSemaphores_.size()) {
            const NativeCommandContext cmdCtx{
                BackendKind::Vulkan,
                device_->ActiveCommandBuffer(),
                nullptr,
                frameSlot_};
            const RenderTargetHandle activeRt = swapChainRts_[currentBackbufferIdx_];
            if (swapSupportsTransferSrc_ && lastPresentedRt_.IsValid() &&
                device_->CopyRenderTarget(cmdCtx, activeRt, lastPresentedRt_)) {
                hasPresentedFrame_ = true;
            }
            device_->TransitionRenderTargetForPresent(cmdCtx, activeRt);
            const rhi::vk::VkSemaphore waitSem = imageAvailableSemaphores_[frameSlot_];
            const rhi::vk::VkSemaphore sigSem = renderFinishedSemaphores_[currentBackbufferIdx_];
            device_->EndFrameWithSemaphores(waitSem, rhi::vk::VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, sigSem);

            auto queue = static_cast<rhi::vk::VkQueue>(device_->ActiveGraphicsQueue());
            rhi::vk::VkPresentInfoKHR pi{};
            pi.sType = rhi::vk::VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            pi.waitSemaphoreCount = 1u;
            pi.pWaitSemaphores = &sigSem;
            pi.swapchainCount = 1u;
            pi.pSwapchains = &swapChain_;
            pi.pImageIndices = &currentBackbufferIdx_;
            (void)pfnQueuePresentKHR_(queue, &pi);
        } else {
            device_->EndFrame();
        }
        lastPresentedBackbufferIdx_ = currentBackbufferIdx_;
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return;
        width_ = nw;
        height_ = nh;
        if (!device_) return;
        device_->WaitForGpuIdle();
        if (isWindowed_ && surfaceKhr_ != rhi::vk::VK_NULL_HANDLE) {
            if (!RecreateSwapChainLocked()) {
                diagnostics_ = "VulkanRenderContext::Resize failed to recreate VkSwapchainKHR.";
            }
        } else {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->WaitForGpuIdle();
            if (!EnsureOffscreenRtLocked()) {
                diagnostics_ = "VulkanRenderContext::Resize failed to recreate headless offscreen RT.";
            }
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        RenderTargetHandle target = offscreenBackbufferRt_;
        if (isWindowed_) {
            if (hasPresentedFrame_ && lastPresentedRt_.IsValid()) {
                target = lastPresentedRt_;
            } else if (swapSupportsTransferSrc_ && lastPresentedBackbufferIdx_ < swapChainRts_.size()) {
                target = swapChainRts_[lastPresentedBackbufferIdx_];
            } else {
                return false;
            }
        }
        if (!target.IsValid()) return false;
        if (!device_->ReadbackRenderTargetRgba8(target, width_, height_, outRgba8)) {
            return false;
        }
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    [[nodiscard]] rhi::vk::VkFormat DesiredBackbufferVkFormat() const noexcept {
        switch (outputEncoding_) {
            case OutputColorEncoding::HdrScRgb: return rhi::vk::VK_FORMAT_R16G16B16A16_SFLOAT;
            case OutputColorEncoding::HdrPq10:  return rhi::vk::VK_FORMAT_A2B10G10R10_UNORM_PACK32;
            case OutputColorEncoding::LinearSRGB: return rhi::vk::VK_FORMAT_B8G8R8A8_SRGB;
            default:                            return rhi::vk::VK_FORMAT_B8G8R8A8_UNORM;
        }
    }

    [[nodiscard]] TextureFormat BackbufferTextureFormatFromVk(rhi::vk::VkFormat fmt) const noexcept {
        switch (fmt) {
            case rhi::vk::VK_FORMAT_R16G16B16A16_SFLOAT:      return TextureFormat::RGBA16F;
            case rhi::vk::VK_FORMAT_A2B10G10R10_UNORM_PACK32: return TextureFormat::RGB10A2_UNORM;
            case rhi::vk::VK_FORMAT_R8G8B8A8_SRGB:            return TextureFormat::RGBA8_SRGB;
            case rhi::vk::VK_FORMAT_B8G8R8A8_SRGB:            return TextureFormat::BGRA8_SRGB;
            case rhi::vk::VK_FORMAT_B8G8R8A8_UNORM:           return TextureFormat::BGRA8_UNORM;
            case rhi::vk::VK_FORMAT_R8G8B8A8_UNORM:
            default:                                          return TextureFormat::RGBA8_UNORM;
        }
    }

    bool InitializeSwapChainWsiLocked() {
        auto vkInst = static_cast<rhi::vk::VkInstance>(device_->ActiveInstance());
        auto vkPd = static_cast<rhi::vk::VkPhysicalDevice>(device_->ActivePhysicalDevice());
        auto vkDev = static_cast<rhi::vk::VkDevice>(device_->ActiveDevice());
        auto gipa = reinterpret_cast<rhi::vk::PFN_vkGetInstanceProcAddr>(device_->GetInstanceProcAddrPtr());
        if (!vkInst || !vkPd || !vkDev || !gipa) {
            diagnostics_ = "VulkanRenderContext missing instance/device handles.";
            return false;
        }

        auto pfnGdpa = reinterpret_cast<rhi::vk::PFN_vkGetDeviceProcAddr>(gipa(vkInst, "vkGetDeviceProcAddr"));
        pfnDestroySurfaceKHR_ = reinterpret_cast<rhi::vk::PFN_vkDestroySurfaceKHR>(gipa(vkInst, "vkDestroySurfaceKHR"));
        pfnGetSurfaceSupport_ = reinterpret_cast<rhi::vk::PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(gipa(vkInst, "vkGetPhysicalDeviceSurfaceSupportKHR"));
        pfnGetSurfaceCaps_ = reinterpret_cast<rhi::vk::PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(gipa(vkInst, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
        pfnGetSurfaceFormats_ = reinterpret_cast<rhi::vk::PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(gipa(vkInst, "vkGetPhysicalDeviceSurfaceFormatsKHR"));
        pfnGetPresentModes_ = reinterpret_cast<rhi::vk::PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(gipa(vkInst, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
        if (!pfnGdpa || !pfnDestroySurfaceKHR_ || !pfnGetSurfaceSupport_ ||
            !pfnGetSurfaceCaps_ || !pfnGetSurfaceFormats_ || !pfnGetPresentModes_) {
            diagnostics_ = "Failed to resolve Vulkan WSI instance PFNs.";
            return false;
        }

        pfnCreateSwapchainKHR_ = reinterpret_cast<rhi::vk::PFN_vkCreateSwapchainKHR>(pfnGdpa(vkDev, "vkCreateSwapchainKHR"));
        pfnDestroySwapchainKHR_ = reinterpret_cast<rhi::vk::PFN_vkDestroySwapchainKHR>(pfnGdpa(vkDev, "vkDestroySwapchainKHR"));
        pfnGetSwapchainImagesKHR_ = reinterpret_cast<rhi::vk::PFN_vkGetSwapchainImagesKHR>(pfnGdpa(vkDev, "vkGetSwapchainImagesKHR"));
        pfnAcquireNextImageKHR_ = reinterpret_cast<rhi::vk::PFN_vkAcquireNextImageKHR>(pfnGdpa(vkDev, "vkAcquireNextImageKHR"));
        pfnQueuePresentKHR_ = reinterpret_cast<rhi::vk::PFN_vkQueuePresentKHR>(pfnGdpa(vkDev, "vkQueuePresentKHR"));
        pfnCreateSemaphore_ = reinterpret_cast<rhi::vk::PFN_vkCreateSemaphore>(pfnGdpa(vkDev, "vkCreateSemaphore"));
        pfnDestroySemaphore_ = reinterpret_cast<rhi::vk::PFN_vkDestroySemaphore>(pfnGdpa(vkDev, "vkDestroySemaphore"));
        if (!pfnCreateSwapchainKHR_ || !pfnDestroySwapchainKHR_ || !pfnGetSwapchainImagesKHR_ ||
            !pfnAcquireNextImageKHR_ || !pfnQueuePresentKHR_ || !pfnCreateSemaphore_ || !pfnDestroySemaphore_) {
            diagnostics_ = "Failed to resolve Vulkan WSI swapchain PFNs.";
            return false;
        }

        const NativeSurfaceHandle nh = surface_->NativeHandle();
#if defined(_WIN32)
        if (nh.kind == DisplaySurfaceKind::Win32) {
            auto pfnCreateWin32 = reinterpret_cast<rhi::vk::PFN_vkCreateWin32SurfaceKHR>(gipa(vkInst, "vkCreateWin32SurfaceKHR"));
            if (!pfnCreateWin32 || !nh.windowHandle) {
                diagnostics_ = "VK_KHR_win32_surface unavailable or HWND is null.";
                return false;
            }
            rhi::vk::VkWin32SurfaceCreateInfoKHR sci{};
            sci.sType = rhi::vk::VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
            sci.hinstance = GetModuleHandleW(nullptr);
            sci.hwnd = nh.windowHandle;
            if (pfnCreateWin32(vkInst, &sci, nullptr, &surfaceKhr_) != rhi::vk::VK_SUCCESS ||
                surfaceKhr_ == rhi::vk::VK_NULL_HANDLE) {
                diagnostics_ = "vkCreateWin32SurfaceKHR failed.";
                return false;
            }
        }
#elif defined(__linux__) && !defined(__ANDROID__)
        if (nh.kind == DisplaySurfaceKind::PosixX11) {
            auto pfnCreateXlib = reinterpret_cast<rhi::vk::PFN_vkCreateXlibSurfaceKHR>(gipa(vkInst, "vkCreateXlibSurfaceKHR"));
            if (!pfnCreateXlib || !nh.displayHandle || nh.nativeWindowId == 0u) {
                diagnostics_ = "VK_KHR_xlib_surface unavailable or X11 Window is null.";
                return false;
            }
            rhi::vk::VkXlibSurfaceCreateInfoKHR sci{};
            sci.sType = rhi::vk::VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
            sci.dpy = nh.displayHandle;
            sci.window = static_cast<unsigned long>(nh.nativeWindowId);
            if (pfnCreateXlib(vkInst, &sci, nullptr, &surfaceKhr_) != rhi::vk::VK_SUCCESS ||
                surfaceKhr_ == rhi::vk::VK_NULL_HANDLE) {
                diagnostics_ = "vkCreateXlibSurfaceKHR failed.";
                return false;
            }
        }
#endif
        if (surfaceKhr_ == rhi::vk::VK_NULL_HANDLE) {
            diagnostics_ = "Unsupported surface kind for Vulkan WSI.";
            return false;
        }

        rhi::vk::VkBool32 supported = rhi::vk::VK_FALSE;
        if (pfnGetSurfaceSupport_(vkPd, device_->GraphicsQueueFamilyIndex(), surfaceKhr_, &supported) != rhi::vk::VK_SUCCESS ||
            supported != rhi::vk::VK_TRUE) {
            diagnostics_ = "Selected Vulkan graphics queue family does not support presentation.";
            return false;
        }

        rhi::vk::VkSemaphoreCreateInfo sci{};
        sci.sType = rhi::vk::VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (std::uint32_t i = 0u; i < 3u; ++i) {
            if (pfnCreateSemaphore_(vkDev, &sci, nullptr, &imageAvailableSemaphores_[i]) != rhi::vk::VK_SUCCESS) {
                diagnostics_ = "Failed to create Vulkan acquire semaphore.";
                return false;
            }
        }
        return RecreateSwapChainLocked();
    }

    void ReleaseSwapChainLocked() noexcept {
        if (device_) {
            for (RenderTargetHandle rt : swapChainRts_) {
                if (rt.IsValid()) device_->DestroyRenderTarget(rt);
            }
            if (lastPresentedRt_.IsValid()) {
                device_->DestroyRenderTarget(lastPresentedRt_);
                lastPresentedRt_ = RenderTargetHandle::Invalid();
            }
            device_->WaitForGpuIdle();
            auto vkDev = static_cast<rhi::vk::VkDevice>(device_->ActiveDevice());
            if (vkDev && pfnDestroySemaphore_) {
                for (auto sem : renderFinishedSemaphores_) {
                    if (sem != rhi::vk::VK_NULL_HANDLE) pfnDestroySemaphore_(vkDev, sem, nullptr);
                }
            }
            if (vkDev && swapChain_ != rhi::vk::VK_NULL_HANDLE && pfnDestroySwapchainKHR_) {
                pfnDestroySwapchainKHR_(vkDev, swapChain_, nullptr);
            }
        }
        swapChainRts_.clear();
        renderFinishedSemaphores_.clear();
        swapChain_ = rhi::vk::VK_NULL_HANDLE;
        hasPresentedFrame_ = false;
    }

    bool RecreateSwapChainLocked() {
        auto vkPd = static_cast<rhi::vk::VkPhysicalDevice>(device_->ActivePhysicalDevice());
        auto vkDev = static_cast<rhi::vk::VkDevice>(device_->ActiveDevice());
        if (!vkPd || !vkDev || surfaceKhr_ == rhi::vk::VK_NULL_HANDLE) return false;

        ReleaseSwapChainLocked();

        rhi::vk::VkSurfaceCapabilitiesKHR caps{};
        if (pfnGetSurfaceCaps_(vkPd, surfaceKhr_, &caps) != rhi::vk::VK_SUCCESS) {
            diagnostics_ = "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed.";
            return false;
        }
        std::uint32_t fmtCount = 0u;
        (void)pfnGetSurfaceFormats_(vkPd, surfaceKhr_, &fmtCount, nullptr);
        std::vector<rhi::vk::VkSurfaceFormatKHR> formats(fmtCount);
        if (fmtCount > 0u) {
            (void)pfnGetSurfaceFormats_(vkPd, surfaceKhr_, &fmtCount, formats.data());
        }
        if (formats.empty()) {
            diagnostics_ = "Vulkan surface reported zero formats.";
            return false;
        }

        const rhi::vk::VkFormat preferredFmt = DesiredBackbufferVkFormat();
        rhi::vk::VkSurfaceFormatKHR chosenFmt = formats[0];
        for (const auto& sf : formats) {
            if (sf.format == preferredFmt) {
                chosenFmt = sf;
                break;
            }
            if (preferredFmt == rhi::vk::VK_FORMAT_B8G8R8A8_UNORM &&
                (sf.format == rhi::vk::VK_FORMAT_B8G8R8A8_UNORM || sf.format == rhi::vk::VK_FORMAT_R8G8B8A8_UNORM)) {
                chosenFmt = sf;
            }
        }

        std::uint32_t pmCount = 0u;
        (void)pfnGetPresentModes_(vkPd, surfaceKhr_, &pmCount, nullptr);
        std::vector<std::uint32_t> modes(pmCount);
        if (pmCount > 0u) {
            (void)pfnGetPresentModes_(vkPd, surfaceKhr_, &pmCount, modes.data());
        }
        std::uint32_t chosenPm = rhi::vk::VK_PRESENT_MODE_FIFO_KHR;
        if (!enableVsync_) {
            for (std::uint32_t m : modes) {
                if (m == rhi::vk::VK_PRESENT_MODE_IMMEDIATE_KHR) {
                    chosenPm = m;
                    break;
                }
                if (m == rhi::vk::VK_PRESENT_MODE_MAILBOX_KHR) {
                    chosenPm = m;
                }
            }
        }

        std::uint32_t imgW = width_;
        std::uint32_t imgH = height_;
        if (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.width > 0u && caps.currentExtent.height > 0u) {
            imgW = caps.currentExtent.width;
            imgH = caps.currentExtent.height;
        }
        imgW = std::clamp(imgW, std::max(1u, caps.minImageExtent.width), std::max(1u, caps.maxImageExtent.width));
        imgH = std::clamp(imgH, std::max(1u, caps.minImageExtent.height), std::max(1u, caps.maxImageExtent.height));
        width_ = imgW;
        height_ = imgH;

        std::uint32_t minCount = std::max(3u, caps.minImageCount);
        if (caps.maxImageCount > 0u && minCount > caps.maxImageCount) {
            minCount = caps.maxImageCount;
        }
        swapSupportsTransferSrc_ = (caps.supportedUsageFlags & rhi::vk::VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0u;
        const rhi::vk::VkFlags imgUsage = rhi::vk::VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            (swapSupportsTransferSrc_ ? rhi::vk::VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);

        rhi::vk::VkSwapchainCreateInfoKHR sci{};
        sci.sType = rhi::vk::VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = surfaceKhr_;
        sci.minImageCount = minCount;
        sci.imageFormat = chosenFmt.format;
        sci.imageColorSpace = chosenFmt.colorSpace;
        sci.imageExtent = {imgW, imgH};
        sci.imageArrayLayers = 1u;
        sci.imageUsage = imgUsage;
        sci.imageSharingMode = rhi::vk::VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = rhi::vk::VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sci.presentMode = chosenPm;
        sci.clipped = rhi::vk::VK_TRUE;
        if (pfnCreateSwapchainKHR_(vkDev, &sci, nullptr, &swapChain_) != rhi::vk::VK_SUCCESS ||
            swapChain_ == rhi::vk::VK_NULL_HANDLE) {
            diagnostics_ = "vkCreateSwapchainKHR failed.";
            return false;
        }

        std::uint32_t actualCount = 0u;
        (void)pfnGetSwapchainImagesKHR_(vkDev, swapChain_, &actualCount, nullptr);
        std::vector<rhi::vk::VkImage> imgs(actualCount);
        if (actualCount == 0u ||
            pfnGetSwapchainImagesKHR_(vkDev, swapChain_, &actualCount, imgs.data()) != rhi::vk::VK_SUCCESS) {
            diagnostics_ = "vkGetSwapchainImagesKHR failed.";
            return false;
        }

        const TextureFormat rtFmt = BackbufferTextureFormatFromVk(chosenFmt.format);
        swapChainRts_.reserve(actualCount);
        renderFinishedSemaphores_.resize(actualCount, rhi::vk::VK_NULL_HANDLE);
        rhi::vk::VkSemaphoreCreateInfo semCi{};
        semCi.sType = rhi::vk::VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (std::uint32_t i = 0u; i < actualCount; ++i) {
            RenderTargetDesc ext{};
            ext.width = imgW;
            ext.height = imgH;
            ext.format = rtFmt;
            ext.outputEncoding = outputEncoding_;
            ext.paperWhiteNits = paperWhiteNits_;
            ext.isExternalBackbuffer = true;
            ext.needStencil = device_->Caps().supportsGpuVectorStencil;
            ext.nativeTargetView = reinterpret_cast<void*>(static_cast<std::uintptr_t>(imgs[i]));
            RenderTargetHandle h = device_->CreateRenderTarget(ext);
            if (!h.IsValid()) {
                diagnostics_ = "VulkanRenderDevice failed to wrap swapchain image.";
                return false;
            }
            swapChainRts_.push_back(h);
            if (pfnCreateSemaphore_(vkDev, &semCi, nullptr, &renderFinishedSemaphores_[i]) != rhi::vk::VK_SUCCESS) {
                diagnostics_ = "Failed to create Vulkan render-finished semaphore.";
                return false;
            }
        }

        RenderTargetDesc cap{};
        cap.width = imgW;
        cap.height = imgH;
        cap.format = rtFmt;
        cap.outputEncoding = outputEncoding_;
        cap.paperWhiteNits = paperWhiteNits_;
        cap.isExternalBackbuffer = false;
        lastPresentedRt_ = device_->CreateRenderTarget(cap);
        currentBackbufferIdx_ = 0u;
        lastPresentedBackbufferIdx_ = 0u;
        return true;
    }

    bool EnsureOffscreenRtLocked() {
        if (!device_) return false;
        if (!offscreenBackbufferRt_.IsValid()) {
            RenderTargetDesc off{};
            off.width = width_;
            off.height = height_;
            switch (outputEncoding_) {
                case OutputColorEncoding::HdrScRgb: off.format = TextureFormat::RGBA16F; break;
                case OutputColorEncoding::HdrPq10:  off.format = TextureFormat::RGB10A2_UNORM; break;
                default:                            off.format = TextureFormat::RGBA8_UNORM; break;
            }
            off.outputEncoding = outputEncoding_;
            off.paperWhiteNits = paperWhiteNits_;
            off.isExternalBackbuffer = false;
            off.needStencil = device_->Caps().supportsGpuVectorStencil;
            offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
        }
        return offscreenBackbufferRt_.IsValid();
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<VulkanRenderDevice> device_;
    rhi::vk::VkSurfaceKHR surfaceKhr_ = rhi::vk::VK_NULL_HANDLE;
    rhi::vk::VkSwapchainKHR swapChain_ = rhi::vk::VK_NULL_HANDLE;
    std::array<rhi::vk::VkSemaphore, 3> imageAvailableSemaphores_{};
    std::vector<rhi::vk::VkSemaphore> renderFinishedSemaphores_;
    std::vector<RenderTargetHandle> swapChainRts_;
    RenderTargetHandle lastPresentedRt_{};
    RenderTargetHandle offscreenBackbufferRt_{};
    std::uint32_t currentBackbufferIdx_ = 0u;
    std::uint32_t lastPresentedBackbufferIdx_ = 0u;
    bool isWindowed_ = false;
    bool enableVsync_ = true;
    bool swapSupportsTransferSrc_ = false;
    bool hasPresentedFrame_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;

    rhi::vk::PFN_vkDestroySurfaceKHR pfnDestroySurfaceKHR_ = nullptr;
    rhi::vk::PFN_vkGetPhysicalDeviceSurfaceSupportKHR pfnGetSurfaceSupport_ = nullptr;
    rhi::vk::PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pfnGetSurfaceCaps_ = nullptr;
    rhi::vk::PFN_vkGetPhysicalDeviceSurfaceFormatsKHR pfnGetSurfaceFormats_ = nullptr;
    rhi::vk::PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pfnGetPresentModes_ = nullptr;
    rhi::vk::PFN_vkCreateSwapchainKHR pfnCreateSwapchainKHR_ = nullptr;
    rhi::vk::PFN_vkDestroySwapchainKHR pfnDestroySwapchainKHR_ = nullptr;
    rhi::vk::PFN_vkGetSwapchainImagesKHR pfnGetSwapchainImagesKHR_ = nullptr;
    rhi::vk::PFN_vkAcquireNextImageKHR pfnAcquireNextImageKHR_ = nullptr;
    rhi::vk::PFN_vkQueuePresentKHR pfnQueuePresentKHR_ = nullptr;
    rhi::vk::PFN_vkCreateSemaphore pfnCreateSemaphore_ = nullptr;
    rhi::vk::PFN_vkDestroySemaphore pfnDestroySemaphore_ = nullptr;
};
#endif

#if defined(__APPLE__)
class MetalRenderContext final : public IRenderContext {
public:
    ~MetalRenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());

        device_ = std::make_shared<MetalRenderDevice>();
        MetalRenderDeviceConfig mtlCfg{};
        mtlCfg.saveAndRestoreState = true;
        if (!device_->Initialize(mtlCfg)) {
            diagnostics_ = "MetalRenderDevice initialization failed: " + std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        if (isWindowed_) {
            caMetalLayer_ = surface_->NativeHandle().displayHandle;
        }
        if (isWindowed_ && caMetalLayer_ != nullptr) {
            if (!device_->ConfigureLayer(caMetalLayer_, width_, height_, outputEncoding_)) {
                diagnostics_ = "MetalRenderContext failed to configure CAMetalLayer.";
                Shutdown();
                if (outDiag) *outDiag = diagnostics_;
                return false;
            }
        } else if (!EnsureOffscreenRtLocked()) {
            diagnostics_ = "MetalRenderContext failed to create headless offscreen RT.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        initialized_ = true;
        diagnostics_ = "MetalRenderContext initialized.";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_) {
            device_->WaitForGpuIdle();
            if (swapChainBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(swapChainBackbufferRt_);
                swapChainBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        caMetalLayer_ = nullptr;
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::Metal; }
    std::string_view BackendName() const noexcept override { return "mtl"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        if (isWindowed_ && caMetalLayer_ != nullptr) {
            if (swapChainBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(swapChainBackbufferRt_);
                swapChainBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            frameNumber_ += 1u;
            frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
            device_->BeginFrame(frameNumber_, frameSlot_);
            void* drawableTex = nullptr;
            if (!device_->AcquireLayerDrawable(caMetalLayer_, &drawableTex) || drawableTex == nullptr) {
                device_->EndFrame();
                return RenderTargetHandle::Invalid();
            }
            RenderTargetDesc ext{};
            ext.width = width_;
            ext.height = height_;
            switch (outputEncoding_) {
                case OutputColorEncoding::HdrScRgb: ext.format = TextureFormat::RGBA16F; break;
                case OutputColorEncoding::HdrPq10:  ext.format = TextureFormat::RGB10A2_UNORM; break;
                default:                            ext.format = TextureFormat::BGRA8_UNORM; break;
            }
            ext.outputEncoding = outputEncoding_;
            ext.paperWhiteNits = paperWhiteNits_;
            ext.isExternalBackbuffer = true;
            ext.needStencil = device_->Caps().supportsGpuVectorStencil;
            ext.nativeTargetView = drawableTex;
            swapChainBackbufferRt_ = device_->CreateRenderTarget(ext);
            return swapChainBackbufferRt_;
        }
        if (!EnsureOffscreenRtLocked()) return RenderTargetHandle::Invalid();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return offscreenBackbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        device_->EndFrame();
        if (swapChainBackbufferRt_.IsValid()) {
            device_->DestroyRenderTarget(swapChainBackbufferRt_);
            swapChainBackbufferRt_ = RenderTargetHandle::Invalid();
        }
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return;
        width_ = nw;
        height_ = nh;
        if (device_) {
            device_->WaitForGpuIdle();
            if (swapChainBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(swapChainBackbufferRt_);
                swapChainBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (isWindowed_ && caMetalLayer_ != nullptr) {
                (void)device_->ConfigureLayer(caMetalLayer_, width_, height_, outputEncoding_);
            } else {
                (void)EnsureOffscreenRtLocked();
            }
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        const RenderTargetHandle target = swapChainBackbufferRt_.IsValid() ? swapChainBackbufferRt_ : offscreenBackbufferRt_;
        if (!target.IsValid()) return false;
        if (!device_->ReadbackRenderTargetRgba8(target, width_, height_, outRgba8)) return false;
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    bool EnsureOffscreenRtLocked() {
        if (!device_) return false;
        if (!offscreenBackbufferRt_.IsValid()) {
            RenderTargetDesc off{};
            off.width = width_;
            off.height = height_;
            switch (outputEncoding_) {
                case OutputColorEncoding::HdrScRgb: off.format = TextureFormat::RGBA16F; break;
                case OutputColorEncoding::HdrPq10:  off.format = TextureFormat::RGB10A2_UNORM; break;
                default:                            off.format = TextureFormat::RGBA8_UNORM; break;
            }
            off.outputEncoding = outputEncoding_;
            off.paperWhiteNits = paperWhiteNits_;
            off.needStencil = device_->Caps().supportsGpuVectorStencil;
            offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
        }
        return offscreenBackbufferRt_.IsValid();
    }

    IDisplaySurface* surface_ = nullptr;
    void* caMetalLayer_ = nullptr;
    std::shared_ptr<MetalRenderDevice> device_;
    RenderTargetHandle offscreenBackbufferRt_{};
    RenderTargetHandle swapChainBackbufferRt_{};
    bool isWindowed_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};
#endif

#if defined(__EMSCRIPTEN__)
class WebGl2RenderContext final : public IRenderContext {
public:
    ~WebGl2RenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        isWindowed_ = (surface_ != nullptr && surface_->NativeHandle().IsWindowed());
        const bool useSurfaceSize = isWindowed_;
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;

        const char* selector =
            (surface_ && surface_->NativeHandle().canvasSelector && surface_->NativeHandle().canvasSelector[0] != '\0')
                ? surface_->NativeHandle().canvasSelector
                : "#canvas";
        canvasSelector_ = selector;

        EmscriptenWebGLContextAttributes attrs{};
        emscripten_webgl_init_context_attributes(&attrs);
        attrs.majorVersion = 2;
        attrs.minorVersion = 0;
        attrs.alpha = EM_TRUE;
        attrs.depth = EM_FALSE;
        attrs.stencil = EM_TRUE;
        attrs.antialias = EM_TRUE;
        attrs.premultipliedAlpha = EM_TRUE;
        attrs.preserveDrawingBuffer = EM_FALSE;
        attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;

        webglCtx_ = emscripten_webgl_create_context(canvasSelector_.c_str(), &attrs);
        if (webglCtx_ <= 0) {
            diagnostics_ = "WebGl2RenderContext: emscripten_webgl_create_context failed for '" + canvasSelector_ + "'.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        if (emscripten_webgl_make_context_current(webglCtx_) != EMSCRIPTEN_RESULT_SUCCESS) {
            diagnostics_ = "WebGl2RenderContext: emscripten_webgl_make_context_current failed.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        device_ = std::make_shared<WebGl2RenderDevice>();
        WebGl2RenderDeviceConfig devCfg{};
        devCfg.saveAndRestoreState = false;
        if (!device_->Initialize(devCfg)) {
            diagnostics_ = "WebGl2RenderContext: WebGl2RenderDevice::Initialize failed: " +
                           std::string(device_->LastDiagnostics());
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        EnsureFrameTarget();
        const RenderTargetHandle activeTarget = isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
        if (!activeTarget.IsValid()) {
            diagnostics_ = "WebGl2RenderContext: failed to create frame RenderTarget.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }

        initialized_ = true;
        diagnostics_ = "WebGl2RenderContext initialized (" + canvasSelector_ + ").";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        MakeContextCurrent();
        if (device_) {
            if (externalBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(externalBackbufferRt_);
                externalBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        if (webglCtx_ > 0) {
            (void)emscripten_webgl_destroy_context(webglCtx_);
            webglCtx_ = 0;
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::WebGL2; }
    std::string_view BackendName() const noexcept override { return "webgl2"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_) return RenderTargetHandle::Invalid();
        MakeContextCurrent();
        EnsureFrameTarget();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        MakeContextCurrent();
        device_->EndFrame();
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw != width_ || nh != height_) {
            width_ = nw;
            height_ = nh;
            MakeContextCurrent();
            if (device_ && offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            if (device_ && externalBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(externalBackbufferRt_);
                externalBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            EnsureFrameTarget();
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_) return false;
        MakeContextCurrent();
        const RenderTargetHandle target = isWindowed_ ? externalBackbufferRt_ : offscreenBackbufferRt_;
        if (!device_->ReadbackRenderTargetRgba8(target, width_, height_, outRgba8)) {
            return false;
        }
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    void MakeContextCurrent() const noexcept {
        if (webglCtx_ > 0) {
            (void)emscripten_webgl_make_context_current(webglCtx_);
        }
    }

    void EnsureFrameTarget() {
        if (!device_) return;
        if (isWindowed_) {
            if (!externalBackbufferRt_.IsValid()) {
                RenderTargetDesc ext{};
                ext.width = width_;
                ext.height = height_;
                ext.format = TextureFormat::RGBA8_UNORM;
                ext.outputEncoding = outputEncoding_;
                ext.paperWhiteNits = paperWhiteNits_;
                ext.isExternalBackbuffer = true;
                ext.nativeTargetView = nullptr;
                ext.needStencil = device_->Caps().supportsGpuVectorStencil;
                externalBackbufferRt_ = device_->CreateRenderTarget(ext);
            }
        } else {
            if (!offscreenBackbufferRt_.IsValid()) {
                RenderTargetDesc off{};
                off.width = width_;
                off.height = height_;
                off.format = TextureFormat::RGBA8_UNORM;
                off.outputEncoding = outputEncoding_;
                off.paperWhiteNits = paperWhiteNits_;
                off.isExternalBackbuffer = false;
                off.needStencil = device_->Caps().supportsGpuVectorStencil;
                offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
            }
        }
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<WebGl2RenderDevice> device_;
    RenderTargetHandle externalBackbufferRt_{};
    RenderTargetHandle offscreenBackbufferRt_{};
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE webglCtx_ = 0;
    std::string canvasSelector_ = "#canvas";
    bool isWindowed_ = false;
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};
#endif

#if defined(AERO_HAS_WEBGPU_RHI) || defined(AERO_BUILD_PORTABLE_WEBGPU)
class WebGpuRenderContext final : public IRenderContext {
public:
    ~WebGpuRenderContext() override { Shutdown(); }

    bool Initialize(const RenderContextConfig& config, std::string* outDiag) override {
        Shutdown();
        surface_ = config.surface;
        const bool useSurfaceSize = surface_ && surface_->NativeHandle().IsWindowed();
        const std::uint32_t targetW = useSurfaceSize
            ? surface_->Width()
            : (config.width > 0u ? config.width : (surface_ ? surface_->Width() : 1u));
        const std::uint32_t targetH = useSurfaceSize
            ? surface_->Height()
            : (config.height > 0u ? config.height : (surface_ ? surface_->Height() : 1u));
        width_ = std::max<std::uint32_t>(1u, targetW);
        height_ = std::max<std::uint32_t>(1u, targetH);
        outputEncoding_ = config.outputEncoding;
        paperWhiteNits_ = config.paperWhiteNits;

        device_ = std::make_shared<WebGpuRenderDevice>();
        WebGpuRenderDeviceConfig wgpuCfg{};
        wgpuCfg.saveAndRestoreState = true;
        if (!device_->Initialize(wgpuCfg)) {
            diagnostics_ = std::string(device_->LastDiagnostics());
            if (diagnostics_.empty()) {
                diagnostics_ = "WebGPU runtime library (webgpu_dawn / wgpu_native) not found.";
            }
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        if (!EnsureOffscreenRtLocked()) {
            diagnostics_ = "WebGpuRenderContext failed to create offscreen RenderTarget.";
            Shutdown();
            if (outDiag) *outDiag = diagnostics_;
            return false;
        }
        initialized_ = true;
        diagnostics_ = "WebGpuRenderContext initialized.";
        if (outDiag) *outDiag = diagnostics_;
        return true;
    }

    void Shutdown() noexcept override {
        if (device_) {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            device_->Shutdown();
            device_.reset();
        }
        initialized_ = false;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    BackendKind Kind() const noexcept override { return BackendKind::WebGPU; }
    std::string_view BackendName() const noexcept override { return "wgpu"; }
    IRenderDevice* Device() const noexcept override { return device_.get(); }
    std::shared_ptr<IRenderDevice> SharedDevice() const noexcept override { return device_; }

    RenderTargetHandle AcquireNextFrame() override {
        if (!initialized_ || !device_ || !EnsureOffscreenRtLocked()) return RenderTargetHandle::Invalid();
        frameNumber_ += 1u;
        frameSlot_ = static_cast<std::uint32_t>(frameNumber_ % 3u);
        device_->BeginFrame(frameNumber_, frameSlot_);
        return offscreenBackbufferRt_;
    }

    void Present(RenderTargetHandle) override {
        if (!initialized_ || !device_) return;
        device_->EndFrame();
    }

    void Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return;
        width_ = nw;
        height_ = nh;
        if (device_) {
            if (offscreenBackbufferRt_.IsValid()) {
                device_->DestroyRenderTarget(offscreenBackbufferRt_);
                offscreenBackbufferRt_ = RenderTargetHandle::Invalid();
            }
            (void)EnsureOffscreenRtLocked();
        }
    }

    bool CaptureBackbufferRgba8(
        std::vector<std::uint8_t>& outRgba8,
        std::uint32_t& outWidth,
        std::uint32_t& outHeight) const override {
        if (!initialized_ || !device_ || !offscreenBackbufferRt_.IsValid()) return false;
        if (!device_->ReadbackRenderTargetRgba8(offscreenBackbufferRt_, width_, height_, outRgba8)) return false;
        outWidth = width_;
        outHeight = height_;
        return true;
    }

    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::uint32_t FrameInFlightIndex() const noexcept override { return frameSlot_; }
    std::uint64_t FrameNumber() const noexcept override { return frameNumber_; }
    std::string_view LastDiagnostics() const noexcept override { return diagnostics_; }

private:
    bool EnsureOffscreenRtLocked() {
        if (!device_) return false;
        if (!offscreenBackbufferRt_.IsValid()) {
            RenderTargetDesc off{};
            off.width = width_;
            off.height = height_;
            switch (outputEncoding_) {
                case OutputColorEncoding::HdrScRgb: off.format = TextureFormat::RGBA16F; break;
                case OutputColorEncoding::HdrPq10:  off.format = TextureFormat::RGB10A2_UNORM; break;
                default:                            off.format = TextureFormat::RGBA8_UNORM; break;
            }
            off.outputEncoding = outputEncoding_;
            off.paperWhiteNits = paperWhiteNits_;
            off.needStencil = device_->Caps().supportsGpuVectorStencil;
            offscreenBackbufferRt_ = device_->CreateRenderTarget(off);
        }
        return offscreenBackbufferRt_.IsValid();
    }

    IDisplaySurface* surface_ = nullptr;
    std::shared_ptr<WebGpuRenderDevice> device_;
    RenderTargetHandle offscreenBackbufferRt_{};
    std::uint32_t width_ = 1280u;
    std::uint32_t height_ = 720u;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    std::uint64_t frameNumber_ = 0u;
    std::uint32_t frameSlot_ = 0u;
    bool initialized_ = false;
    std::string diagnostics_;
};
#endif

struct FactoryRegistryState {
    std::mutex mutex;
    bool builtinsRegistered = false;
    std::unordered_map<std::uint8_t, RenderContextFactory::BackendFactoryFn> factories;
};

FactoryRegistryState& GetRegistryState() {
    static FactoryRegistryState sState;
    std::lock_guard<std::mutex> lock(sState.mutex);
    if (!sState.builtinsRegistered) {
        sState.builtinsRegistered = true;
#if defined(_WIN32)
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::D3D11)] = []() {
            return std::make_unique<D3D11RenderContext>();
        };
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::D3D12)] = []() {
            return std::make_unique<D3D12RenderContext>();
        };
#endif
#if defined(__APPLE__)
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::Metal)] = []() {
            return std::make_unique<MetalRenderContext>();
        };
#endif
#if !defined(__EMSCRIPTEN__)
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::Vulkan)] = []() {
            return std::make_unique<VulkanRenderContext>();
        };
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::OpenGL)] = []() {
            return std::make_unique<OpenGlRenderContext>();
        };
#endif
#if defined(__EMSCRIPTEN__)
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::WebGL2)] = []() {
            return std::make_unique<WebGl2RenderContext>();
        };
#endif
#if defined(AERO_HAS_WEBGPU_RHI) || defined(AERO_BUILD_PORTABLE_WEBGPU)
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::WebGPU)] = []() {
            return std::make_unique<WebGpuRenderContext>();
        };
#endif
        sState.factories[static_cast<std::uint8_t>(RequestedBackend::Software)] = []() {
            return std::make_unique<SoftwareRenderContext>();
        };
    }
    return sState;
}

} // namespace

void RenderContextFactory::RegisterBackend(RequestedBackend backend, BackendFactoryFn factory) {
    auto& state = GetRegistryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (factory) {
        state.factories[static_cast<std::uint8_t>(backend)] = std::move(factory);
    } else {
        state.factories.erase(static_cast<std::uint8_t>(backend));
    }
}

bool RenderContextFactory::IsBackendRegistered(RequestedBackend backend) {
    auto& state = GetRegistryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.factories.find(static_cast<std::uint8_t>(backend)) != state.factories.end();
}

std::vector<RequestedBackend> RenderContextFactory::AutoProbeOrder(bool preferSoftware) {
    if (preferSoftware) {
        return {RequestedBackend::Software};
    }
#if defined(__EMSCRIPTEN__)
    return {RequestedBackend::WebGL2, RequestedBackend::Software};
#elif defined(_WIN32)
    return {RequestedBackend::D3D11, RequestedBackend::D3D12, RequestedBackend::OpenGL, RequestedBackend::Software};
#elif defined(__APPLE__)
    return {RequestedBackend::Metal, RequestedBackend::OpenGL, RequestedBackend::Software};
#else
    return {RequestedBackend::Vulkan, RequestedBackend::OpenGL, RequestedBackend::Software};
#endif
}

std::unique_ptr<IRenderContext> RenderContextFactory::CreateRenderContext(
    const RenderContextConfig& config,
    std::string* outDiagnostics) {
    auto& state = GetRegistryState();

    auto findFactory = [&](RequestedBackend b) -> BackendFactoryFn {
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto it = state.factories.find(static_cast<std::uint8_t>(b));
        return (it != state.factories.end()) ? it->second : BackendFactoryFn{};
    };

    if (config.requestedBackend != RequestedBackend::Auto) {
        BackendFactoryFn fn = findFactory(config.requestedBackend);
        if (!fn) {
            if (outDiagnostics) {
                *outDiagnostics = "Requested backend '" +
                    std::string(BackendCliName(config.requestedBackend)) +
                    "' is not available or not registered in this build.";
            }
            return nullptr;
        }
        std::unique_ptr<IRenderContext> ctx = fn();
        if (!ctx) {
            if (outDiagnostics) {
                *outDiagnostics = "Backend factory returned null for '" +
                    std::string(BackendCliName(config.requestedBackend)) + "'.";
            }
            return nullptr;
        }
        std::string initDiag;
        if (!ctx->Initialize(config, &initDiag)) {
            if (outDiagnostics) {
                *outDiagnostics = initDiag.empty()
                    ? ("Failed to initialize backend '" + std::string(BackendCliName(config.requestedBackend)) + "'.")
                    : initDiag;
            }
            return nullptr;
        }
        if (outDiagnostics) {
            *outDiagnostics = initDiag;
        }
        return ctx;
    }

    const auto order = AutoProbeOrder(config.preferSoftwareOnAuto);
    std::string combinedErrors;
    for (const RequestedBackend candidate : order) {
        if (candidate == RequestedBackend::Software && !config.allowSoftwareFallbackOnAuto &&
            !config.preferSoftwareOnAuto) {
            continue;
        }
        BackendFactoryFn fn = findFactory(candidate);
        if (!fn) {
            continue;
        }
        std::unique_ptr<IRenderContext> ctx = fn();
        if (!ctx) {
            continue;
        }
        std::string initDiag;
        if (ctx->Initialize(config, &initDiag)) {
            if (outDiagnostics) {
                *outDiagnostics = initDiag;
            }
            return ctx;
        }
        if (!combinedErrors.empty()) {
            combinedErrors += "; ";
        }
        combinedErrors += std::string(BackendCliName(candidate)) + ": " + initDiag;
    }

    if (outDiagnostics) {
        *outDiagnostics = combinedErrors.empty()
            ? "No render backend available for --backend auto."
            : combinedErrors;
    }
    return nullptr;
}

} // namespace aero
