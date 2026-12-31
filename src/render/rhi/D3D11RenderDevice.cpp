#include "aero/render/rhi/D3D11RenderDevice.hpp"

#include "aero/render/BakedShaders.hpp"
#include "aero/render/PagedRenderTree.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#endif

namespace aero {

namespace rhi::detail {

#if defined(_WIN32)

namespace {

constexpr std::uint32_t kFrameSlotCount = 3u;
constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex);
static_assert(kVertexStrideBytes == 24u, "AeroVertex must be 24 bytes.");

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

struct ScopedDeviceLock {
    std::mutex* mtx;
    explicit ScopedDeviceLock(std::mutex& m, bool skip) noexcept : mtx(skip ? nullptr : &m) {
        if (mtx) mtx->lock();
    }
    ~ScopedDeviceLock() noexcept {
        if (mtx) mtx->unlock();
    }
    ScopedDeviceLock(const ScopedDeviceLock&) = delete;
    ScopedDeviceLock& operator=(const ScopedDeviceLock&) = delete;
};

struct alignas(16) D3D11GlobalsCb {
    float viewportSize[2];
    float quadHalfExtent[2];
    std::uint32_t outputEncoding;
    float paperWhiteNits;
    float maxLuminanceNits;
    std::uint32_t globalFlags;
};
static_assert(sizeof(D3D11GlobalsCb) == 32u, "D3D11GlobalsCb must match HLSL b0 (32 bytes).");

struct alignas(16) D3D11EffectParamsCb {
    float texelSize[2];
    std::int32_t effectMode;
    float pad0;
    float effectParams[2];
    float shadowOffsetUv[2];
    float effectUvMin[2];
    float effectUvMax[2];
    float maskMatRow0[4];
    float maskMatRow1[4];
    float maskSizeGrad[4];
    float maskGradPts[4];
    float maskStopOffsets[4];
    float maskStopAlphas[4];
    std::int32_t maskStopCount;
    float pad1[3];
};
static_assert(sizeof(D3D11EffectParamsCb) == 160u, "D3D11EffectParamsCb must match HLSL b1 (160 bytes).");

[[nodiscard]] DXGI_FORMAT ToDxgiTypelessOrConcrete(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        case TextureFormat::R8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case TextureFormat::RGBA16F:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case TextureFormat::RGB10A2_UNORM:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return DXGI_FORMAT_BC1_TYPELESS;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return DXGI_FORMAT_BC2_TYPELESS;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return DXGI_FORMAT_BC3_TYPELESS;
        case TextureFormat::BC4_UNORM:
            return DXGI_FORMAT_BC4_UNORM;
        case TextureFormat::BC5_UNORM:
            return DXGI_FORMAT_BC5_UNORM;
        case TextureFormat::BC6H_UF16:
            return DXGI_FORMAT_BC6H_UF16;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return DXGI_FORMAT_BC7_TYPELESS;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

[[nodiscard]] DXGI_FORMAT ToDxgiViewFormat(TextureFormat fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
            return wantSrgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::R8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB:
            return wantSrgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::RGBA16F:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case TextureFormat::RGB10A2_UNORM:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case TextureFormat::BC1_UNORM:
        case TextureFormat::BC1_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case TextureFormat::BC2_UNORM:
        case TextureFormat::BC2_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
        case TextureFormat::BC3_UNORM:
        case TextureFormat::BC3_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case TextureFormat::BC4_UNORM:
            return DXGI_FORMAT_BC4_UNORM;
        case TextureFormat::BC5_UNORM:
            return DXGI_FORMAT_BC5_UNORM;
        case TextureFormat::BC6H_UF16:
            return DXGI_FORMAT_BC6H_UF16;
        case TextureFormat::BC7_UNORM:
        case TextureFormat::BC7_SRGB:
            return wantSrgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

[[nodiscard]] DXGI_FORMAT ResolveExternalTypelessFormat(DXGI_FORMAT fmt, bool wantSrgb) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_B8G8R8X8_UNORM_SRGB : DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_R8_TYPELESS:
            return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_BC1_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case DXGI_FORMAT_BC2_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
        case DXGI_FORMAT_BC3_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case DXGI_FORMAT_BC4_TYPELESS:
            return DXGI_FORMAT_BC4_UNORM;
        case DXGI_FORMAT_BC5_TYPELESS:
            return DXGI_FORMAT_BC5_UNORM;
        case DXGI_FORMAT_BC6H_TYPELESS:
            return DXGI_FORMAT_BC6H_UF16;
        case DXGI_FORMAT_BC7_TYPELESS:
            return wantSrgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        default:
            return fmt;
    }
}

[[nodiscard]] DXGI_FORMAT CanonicalD3D11CopyFamily(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            return DXGI_FORMAT_B8G8R8X8_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS:
            return DXGI_FORMAT_R8_TYPELESS;
        default:
            return fmt;
    }
}

[[nodiscard]] bool AreD3D11FormatsCopyCompatible(DXGI_FORMAT a, DXGI_FORMAT b) noexcept {
    return a != DXGI_FORMAT_UNKNOWN && b != DXGI_FORMAT_UNKNOWN &&
           CanonicalD3D11CopyFamily(a) == CanonicalD3D11CopyFamily(b);
}

[[nodiscard]] bool IsSrgbDxgiFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] D3D11_FILTER ToD3D11Filter(TextureFilter minF, TextureFilter magF) noexcept {
    if (minF == TextureFilter::Nearest && magF == TextureFilter::Nearest) {
        return D3D11_FILTER_MIN_MAG_MIP_POINT;
    }
    if (minF == TextureFilter::Nearest && magF == TextureFilter::Linear) {
        return D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR;
    }
    if (minF == TextureFilter::Linear && magF == TextureFilter::Nearest) {
        return D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT;
    }
    return D3D11_FILTER_MIN_MAG_MIP_LINEAR;
}

[[nodiscard]] D3D11_TEXTURE_ADDRESS_MODE ToD3D11Address(TextureAddressMode m) noexcept {
    switch (m) {
        case TextureAddressMode::Repeat: return D3D11_TEXTURE_ADDRESS_WRAP;
        case TextureAddressMode::Mirror: return D3D11_TEXTURE_ADDRESS_MIRROR;
        case TextureAddressMode::ClampToEdge:
        default:
            return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
}

[[nodiscard]] std::uint32_t SamplerKey(const SamplerDesc& s) noexcept {
    return (static_cast<std::uint32_t>(s.minFilter) & 0x3u) |
           ((static_cast<std::uint32_t>(s.magFilter) & 0x3u) << 2u) |
           ((static_cast<std::uint32_t>(s.addressU) & 0x3u) << 4u) |
           ((static_cast<std::uint32_t>(s.addressV) & 0x3u) << 6u);
}

struct SavedD3D11State {
    ID3D11InputLayout* inputLayout = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer* vb[2]{};
    UINT vbStride[2]{};
    UINT vbOffset[2]{};
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
    UINT ibOffset = 0u;

    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11Buffer* vsCb[2]{};
    ID3D11Buffer* psCb[2]{};
    ID3D11ShaderResourceView* psSrv[2]{};
    ID3D11SamplerState* psSampler[2]{};

    ID3D11RasterizerState* rs = nullptr;
    ID3D11DepthStencilState* ds = nullptr;
    UINT stencilRef = 0u;
    ID3D11BlendState* blend = nullptr;
    FLOAT blendFactor[4]{};
    UINT sampleMask = 0xFFFFFFFFu;

    UINT numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT numScissorRects = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissorRects[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};

    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
};

[[nodiscard]] SavedD3D11State CaptureD3D11State(ID3D11DeviceContext* ctx, bool captureOmTargets) noexcept {
    SavedD3D11State s{};
    if (!ctx) {
        return s;
    }
    ctx->IAGetInputLayout(&s.inputLayout);
    ctx->IAGetPrimitiveTopology(&s.topology);
    ctx->IAGetVertexBuffers(0u, 2u, s.vb, s.vbStride, s.vbOffset);
    ctx->IAGetIndexBuffer(&s.ib, &s.ibFormat, &s.ibOffset);

    ctx->VSGetShader(&s.vs, nullptr, nullptr);
    ctx->PSGetShader(&s.ps, nullptr, nullptr);
    ctx->VSGetConstantBuffers(0u, 2u, s.vsCb);
    ctx->PSGetConstantBuffers(0u, 2u, s.psCb);
    ctx->PSGetShaderResources(0u, 2u, s.psSrv);
    ctx->PSGetSamplers(0u, 2u, s.psSampler);

    ctx->RSGetState(&s.rs);
    ctx->OMGetDepthStencilState(&s.ds, &s.stencilRef);
    ctx->OMGetBlendState(&s.blend, s.blendFactor, &s.sampleMask);

    s.numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&s.numViewports, s.viewports);
    s.numScissorRects = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetScissorRects(&s.numScissorRects, s.scissorRects);

    if (captureOmTargets) {
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtvs, &s.dsv);
    }
    return s;
}

void ReleaseSavedD3D11State(SavedD3D11State& s) noexcept {
    SafeRelease(s.inputLayout);
    SafeRelease(s.vb[0]);
    SafeRelease(s.vb[1]);
    SafeRelease(s.ib);
    SafeRelease(s.vs);
    SafeRelease(s.ps);
    for (int i = 0; i < 2; ++i) {
        SafeRelease(s.vsCb[i]);
        SafeRelease(s.psCb[i]);
        SafeRelease(s.psSrv[i]);
        SafeRelease(s.psSampler[i]);
    }
    SafeRelease(s.rs);
    SafeRelease(s.ds);
    SafeRelease(s.blend);
    for (UINT i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        SafeRelease(s.rtvs[i]);
    }
    SafeRelease(s.dsv);
}

void RestoreD3D11State(ID3D11DeviceContext* ctx, SavedD3D11State& s, bool restoreOmTargets) noexcept {
    if (!ctx) {
        ReleaseSavedD3D11State(s);
        return;
    }
    if (restoreOmTargets) {
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtvs, s.dsv);
    }
    ctx->IASetInputLayout(s.inputLayout);
    ctx->IASetPrimitiveTopology(s.topology);
    ctx->IASetVertexBuffers(0u, 2u, s.vb, s.vbStride, s.vbOffset);
    ctx->IASetIndexBuffer(s.ib, s.ibFormat, s.ibOffset);

    ctx->VSSetShader(s.vs, nullptr, 0u);
    ctx->PSSetShader(s.ps, nullptr, 0u);
    ctx->VSSetConstantBuffers(0u, 2u, s.vsCb);
    ctx->PSSetConstantBuffers(0u, 2u, s.psCb);
    ctx->PSSetShaderResources(0u, 2u, s.psSrv);
    ctx->PSSetSamplers(0u, 2u, s.psSampler);

    ctx->RSSetState(s.rs);
    ctx->OMSetDepthStencilState(s.ds, s.stencilRef);
    ctx->OMSetBlendState(s.blend, s.blendFactor, s.sampleMask);
    ctx->RSSetViewports(s.numViewports, s.viewports);
    ctx->RSSetScissorRects(s.numScissorRects, s.scissorRects);

    ReleaseSavedD3D11State(s);
}

void ExpandR8ToRgba8(const std::uint8_t* src, std::size_t pixelCount, std::vector<std::uint8_t>& outRgba) {
    outRgba.resize(pixelCount * 4u);
    for (std::size_t i = 0u; i < pixelCount; ++i) {
        const std::uint8_t v = src[i];
        outRgba[i * 4u + 0u] = 255u;
        outRgba[i * 4u + 1u] = 255u;
        outRgba[i * 4u + 2u] = 255u;
        outRgba[i * 4u + 3u] = v;
    }
}

void ExpandR8SubrectToRgba8(
    const std::uint8_t* src,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t srcRowPitch,
    std::vector<std::uint8_t>& outRgba) {
    const std::uint32_t effectivePitch = (srcRowPitch >= width) ? srcRowPitch : width;
    outRgba.resize(static_cast<std::size_t>(width) * height * 4u);
    for (std::uint32_t y = 0u; y < height; ++y) {
        const std::uint8_t* row = src + static_cast<std::size_t>(y) * effectivePitch;
        std::uint8_t* dst = outRgba.data() + static_cast<std::size_t>(y) * width * 4u;
        for (std::uint32_t x = 0u; x < width; ++x) {
            const std::uint8_t v = row[x];
            dst[x * 4u + 0u] = 255u;
            dst[x * 4u + 1u] = 255u;
            dst[x * 4u + 2u] = 255u;
            dst[x * 4u + 3u] = v;
        }
    }
}

} // namespace

class D3D11RhiDeviceImpl final {
public:
    D3D11RhiDeviceImpl() = default;
    ~D3D11RhiDeviceImpl() { Shutdown(); }

    bool Initialize(const D3D11RenderDeviceConfig& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        config_ = config;
        saveAndRestoreState_ = config.saveAndRestoreState;
        singleThreaded_ = config.singleThreadedDevice &&
                          config.externalDevice == nullptr &&
                          config.externalContext == nullptr;
        diagnostics_.clear();

        if (config.externalContext != nullptr) {
            ctx_ = config.externalContext;
            ctx_->AddRef();
            if (config.externalDevice != nullptr) {
                device_ = config.externalDevice;
                device_->AddRef();
            } else {
                ctx_->GetDevice(&device_);
            }
        } else if (config.externalDevice != nullptr) {
            device_ = config.externalDevice;
            device_->AddRef();
            device_->GetImmediateContext(&ctx_);
        } else {
            d3d11Module_ = LoadLibraryW(L"d3d11.dll");
            if (!d3d11Module_) {
                diagnostics_ = "Failed to load d3d11.dll.";
                return false;
            }
            auto createDevFn = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
                GetProcAddress(d3d11Module_, "D3D11CreateDevice"));
            if (!createDevFn) {
                diagnostics_ = "d3d11.dll missing D3D11CreateDevice export.";
                ShutdownLocked();
                return false;
            }

            const D3D_FEATURE_LEVEL levels[] = {
                D3D_FEATURE_LEVEL_11_1,
                D3D_FEATURE_LEVEL_11_0,
                D3D_FEATURE_LEVEL_10_1,
                D3D_FEATURE_LEVEL_10_0,
            };
            const UINT baseFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                (singleThreaded_ ? D3D11_CREATE_DEVICE_SINGLETHREADED : 0u);
            auto tryCreate = [&](D3D_DRIVER_TYPE drv, UINT flags) -> HRESULT {
                D3D_FEATURE_LEVEL flOut = D3D_FEATURE_LEVEL_11_0;
                HRESULT hr = createDevFn(
                    nullptr,
                    drv,
                    nullptr,
                    flags,
                    levels,
                    static_cast<UINT>(std::size(levels)),
                    D3D11_SDK_VERSION,
                    &device_,
                    &flOut,
                    &ctx_);
                if (hr == E_INVALIDARG) {
                    hr = createDevFn(
                        nullptr,
                        drv,
                        nullptr,
                        flags,
                        levels + 1,
                        static_cast<UINT>(std::size(levels) - 1),
                        D3D11_SDK_VERSION,
                        &device_,
                        &flOut,
                        &ctx_);
                }
                if (SUCCEEDED(hr)) {
                    featureLevel_ = flOut;
                }
                return hr;
            };

            HRESULT hr = E_FAIL;
            if (config.enableDebugLayer) {
                hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, baseFlags | D3D11_CREATE_DEVICE_DEBUG);
                if (SUCCEEDED(hr)) {
                    hasDebugLayer_ = true;
                } else {
                    hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, baseFlags);
                }
            } else {
                hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, baseFlags);
            }

            if (FAILED(hr) && config.allowWarpFallback) {
                if (config.enableDebugLayer) {
                    hr = tryCreate(D3D_DRIVER_TYPE_WARP, baseFlags | D3D11_CREATE_DEVICE_DEBUG);
                    if (SUCCEEDED(hr)) {
                        hasDebugLayer_ = true;
                    } else {
                        hr = tryCreate(D3D_DRIVER_TYPE_WARP, baseFlags);
                    }
                } else {
                    hr = tryCreate(D3D_DRIVER_TYPE_WARP, baseFlags);
                }
            }

            if (FAILED(hr) || !device_ || !ctx_) {
                diagnostics_ = config.allowWarpFallback
                    ? "D3D11CreateDevice failed for both hardware and WARP adapters."
                    : "D3D11CreateDevice failed for hardware adapter (WARP fallback disabled).";
                ShutdownLocked();
                return false;
            }
        }

        if (!device_ || !ctx_) {
            diagnostics_ = "D3D11 device or immediate context is null.";
            ShutdownLocked();
            return false;
        }
        featureLevel_ = device_->GetFeatureLevel();
        if (config.enableDebugLayer) {
            if (SUCCEEDED(device_->QueryInterface(__uuidof(ID3D11InfoQueue), reinterpret_cast<void**>(&infoQueue_)))) {
                hasDebugLayer_ = true;
            }
        }

        const std::uint32_t hwMaxTex = (featureLevel_ >= D3D_FEATURE_LEVEL_11_0) ? 16384u : 8192u;
        caps_.ndcYUp = true;
        caps_.ndcZZeroToOne = true;
        caps_.textureOriginTopLeft = true;
        caps_.supportsDynamicRendering = false;
        caps_.supportsBindless = false;
        caps_.supportsHdrScRgb = true;
        caps_.supportsHdrPq10 = true;
        caps_.supportsPersistentMap = false;
        caps_.supportsBc1To3 = true;
        caps_.supportsBc4To5 = true;
        caps_.supportsBc6To7 = (featureLevel_ >= D3D_FEATURE_LEVEL_11_0);
        caps_.supportsAstc = false;
        caps_.supportsCustomShaders = true;
        caps_.supportsGpuVectorStencil = true;
        caps_.requiresGrayscaleSdfText = false;
        caps_.maxFramesInFlight = kFrameSlotCount;
        caps_.maxTextureSize = std::clamp(config.maxTextureSize, 1024u, hwMaxTex);

        if (!CreateBuiltinShadersAndLayoutLocked() ||
            !CreateStaticStatesAndBuffersLocked()) {
            ShutdownLocked();
            return false;
        }

        const std::uint32_t initQuads = std::max<std::uint32_t>(64u, config.initialQuadCapacity);
        if (!EnsureQuadIndexCapacityLocked(initQuads)) {
            diagnostics_ = "Failed to allocate initial D3D11 quad index buffer.";
            ShutdownLocked();
            return false;
        }

        const std::size_t initVertBytes = static_cast<std::size_t>(initQuads) * 4u * kVertexStrideBytes;
        const std::size_t initClipWFloats = static_cast<std::size_t>(initQuads) * 4u;
        for (std::uint32_t s = 0u; s < kFrameSlotCount; ++s) {
            RingSlotState& slot = ringSlots_[s];
            if (!EnsureSlotVertexBufferLocked(slot, initVertBytes) ||
                !EnsureSlotClipWBufferLocked(slot, initClipWFloats)) {
                diagnostics_ = "Failed to create D3D11 dynamic upload ring buffers.";
                ShutdownLocked();
                return false;
            }
        }

        const std::uint8_t whitePx[4] = {255u, 255u, 255u, 255u};
        TextureDesc whiteDesc{};
        whiteDesc.width = 1u;
        whiteDesc.height = 1u;
        whiteDesc.format = TextureFormat::RGBA8_UNORM;
        whiteDesc.debugName = "AeroFallbackWhite";
        fallbackWhiteTex_ = CreateTextureLocked(whiteDesc, whitePx);
        if (!fallbackWhiteTex_.IsValid()) {
            diagnostics_ = "Failed to create D3D11 1x1 fallback white texture.";
            ShutdownLocked();
            return false;
        }

        initialized_ = true;
        diagnostics_ = "D3D11RenderDevice initialized (DXBC SM5.0, 3-frame dynamic ring).";
        return true;
    }

    void Shutdown() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();
    }

    [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept { return caps_; }

    void BeginFrame(std::uint64_t, std::uint32_t frameInFlightIndex) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        if (!initialized_) return;
        beginFrameGeneration_.fetch_add(1u, std::memory_order_relaxed);
        InvalidatePassStateCacheLocked();
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedVertBuffer && ctx_) {
            ctx_->Unmap(slot.mappedVertBuffer, 0u);
            slot.mappedVertBuffer = nullptr;
        }
        if (slot.mappedClipWBuffer && ctx_) {
            ctx_->Unmap(slot.mappedClipWBuffer, 0u);
            slot.mappedClipWBuffer = nullptr;
        }
        if (slot.mappedDynIdxBuffer && ctx_) {
            ctx_->Unmap(slot.mappedDynIdxBuffer, 0u);
            slot.mappedDynIdxBuffer = nullptr;
        }
        for (RetiredBufferSlice& rs : slot.retiredVertSlices) {
            SafeRelease(rs.buffer);
        }
        slot.retiredVertSlices.clear();
        for (RetiredBufferSlice& rs : slot.retiredClipWSlices) {
            SafeRelease(rs.buffer);
        }
        slot.retiredClipWSlices.clear();
        slot.vertexCursorBytes = 0u;
        slot.clipWCursorFloats = 0u;
        slot.dynIdxCursorCount = 0u;
        slot.vertexBaseVirtualOffset = 0u;
        slot.clipWBaseVirtualOffset = 0u;
        slot.needVertexDiscard = true;
        slot.needClipWDiscard = true;
        slot.needDynIdxDiscard = true;
    }

    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept {
        return beginFrameGeneration_.load(std::memory_order_relaxed);
    }

    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        outByteOffset = 0u;
        if (!initialized_ || !ctx_ || byteCount == 0u) return nullptr;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedVertBuffer) {
            ctx_->Unmap(slot.mappedVertBuffer, 0u);
            slot.mappedVertBuffer = nullptr;
        }
        const std::size_t aligned = ((slot.vertexCursorBytes + (kVertexStrideBytes - 1u)) / kVertexStrideBytes) * kVertexStrideBytes;
        std::size_t localOffset = aligned - slot.vertexBaseVirtualOffset;
        std::size_t localNeeded = localOffset + byteCount;
        if (localNeeded > slot.vertexBufferBytes) {
            if (!slot.needVertexDiscard && slot.vertexBuffer != nullptr) {
                slot.retiredVertSlices.push_back(RetiredBufferSlice{
                    slot.vertexBaseVirtualOffset,
                    aligned,
                    slot.vertexBuffer});
                slot.vertexBuffer = nullptr;
                slot.vertexBaseVirtualOffset = aligned;
                localOffset = 0u;
                localNeeded = byteCount;
                slot.needVertexDiscard = true;
            }
            if (!EnsureSlotVertexBufferLocked(slot, std::max(localNeeded, aligned + byteCount))) {
                return nullptr;
            }
            slot.needVertexDiscard = true;
        }
        const D3D11_MAP mapMode = slot.needVertexDiscard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(slot.vertexBuffer, 0u, mapMode, 0u, &mapped)) || !mapped.pData) {
            return nullptr;
        }
        slot.needVertexDiscard = false;
        slot.mappedVertBuffer = slot.vertexBuffer;
        slot.vertexCursorBytes = aligned + byteCount;
        outByteOffset = aligned;
        return static_cast<std::uint8_t*>(mapped.pData) + localOffset;
    }

    void UnmapVertices() {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        if (!initialized_ || !ctx_) return;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedVertBuffer) {
            ctx_->Unmap(slot.mappedVertBuffer, 0u);
            slot.mappedVertBuffer = nullptr;
        }
    }

    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        outFloatOffset = 0u;
        if (!initialized_ || !ctx_ || floatCount == 0u) return nullptr;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedClipWBuffer) {
            ctx_->Unmap(slot.mappedClipWBuffer, 0u);
            slot.mappedClipWBuffer = nullptr;
        }
        const std::size_t offset = slot.clipWCursorFloats;
        std::size_t localOffset = offset - slot.clipWBaseVirtualOffset;
        std::size_t localNeeded = localOffset + floatCount;
        if (localNeeded > slot.clipWBufferFloats) {
            if (!slot.needClipWDiscard && slot.clipWBuffer != nullptr) {
                slot.retiredClipWSlices.push_back(RetiredBufferSlice{
                    slot.clipWBaseVirtualOffset,
                    offset,
                    slot.clipWBuffer});
                slot.clipWBuffer = nullptr;
                slot.clipWBaseVirtualOffset = offset;
                localOffset = 0u;
                localNeeded = floatCount;
                slot.needClipWDiscard = true;
            }
            if (!EnsureSlotClipWBufferLocked(slot, std::max(localNeeded, offset + floatCount))) {
                return nullptr;
            }
            slot.needClipWDiscard = true;
        }
        const D3D11_MAP mapMode = slot.needClipWDiscard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(slot.clipWBuffer, 0u, mapMode, 0u, &mapped)) || !mapped.pData) {
            return nullptr;
        }
        slot.needClipWDiscard = false;
        slot.mappedClipWBuffer = slot.clipWBuffer;
        slot.clipWCursorFloats = offset + floatCount;
        outFloatOffset = offset;
        return static_cast<float*>(mapped.pData) + localOffset;
    }

    void UnmapClipW() {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        if (!initialized_ || !ctx_) return;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedClipWBuffer) {
            ctx_->Unmap(slot.mappedClipWBuffer, 0u);
            slot.mappedClipWBuffer = nullptr;
        }
    }

    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        outIndexOffset = 0u;
        if (!initialized_ || !ctx_ || indexCount == 0u) return nullptr;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedDynIdxBuffer) {
            ctx_->Unmap(slot.mappedDynIdxBuffer, 0u);
            slot.mappedDynIdxBuffer = nullptr;
        }
        const std::size_t needed = slot.dynIdxCursorCount + indexCount;
        if (needed > slot.dynIdxBufferCount || slot.dynIdxBuffer == nullptr) {
            std::size_t nextCap = std::max<std::size_t>(4096u, slot.dynIdxBufferCount * 2u);
            while (nextCap < needed) {
                nextCap *= 2u;
            }
            D3D11_BUFFER_DESC ibd{};
            ibd.ByteWidth = static_cast<UINT>(nextCap * sizeof(std::uint16_t));
            ibd.Usage = D3D11_USAGE_DYNAMIC;
            ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ID3D11Buffer* newBuf = nullptr;
            if (FAILED(device_->CreateBuffer(&ibd, nullptr, &newBuf)) || !newBuf) {
                return nullptr;
            }
            SafeRelease(slot.dynIdxBuffer);
            slot.dynIdxBuffer = newBuf;
            slot.dynIdxBufferCount = nextCap;
            slot.dynIdxCursorCount = 0u;
            slot.needDynIdxDiscard = true;
        }
        const D3D11_MAP mapMode = slot.needDynIdxDiscard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(slot.dynIdxBuffer, 0u, mapMode, 0u, &mapped)) || !mapped.pData) {
            return nullptr;
        }
        slot.needDynIdxDiscard = false;
        slot.mappedDynIdxBuffer = slot.dynIdxBuffer;
        outIndexOffset = slot.dynIdxCursorCount;
        slot.dynIdxCursorCount += indexCount;
        return static_cast<std::uint16_t*>(mapped.pData) + outIndexOffset;
    }

    void UnmapDynamicIndices() {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        if (!initialized_ || !ctx_) return;
        RingSlotState& slot = ringSlots_[activeSlot_];
        if (slot.mappedDynIdxBuffer) {
            ctx_->Unmap(slot.mappedDynIdxBuffer, 0u);
            slot.mappedDynIdxBuffer = nullptr;
        }
    }

    void EndFrame() {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        InvalidatePassStateCacheLocked();
    }

    TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData) {
        std::lock_guard<std::mutex> lock(mutex_);
        return CreateTextureLocked(desc, initialData);
    }

    void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        if (!initialized_ || !ctx_ || !data || region.width == 0u || region.height == 0u) {
            return;
        }
        TextureSlot* slot = FindTextureLocked(tex);
        if (!slot || slot->isExternal || !slot->tex2D) {
            return;
        }
        if (region.x >= slot->width || region.y >= slot->height) {
            return;
        }
        const std::uint32_t cw = std::min(region.width, slot->width - region.x);
        const std::uint32_t ch = std::min(region.height, slot->height - region.y);
        if (cw == 0u || ch == 0u) {
            return;
        }

        ID3D11ShaderResourceView* savedSrvs[2] = {nullptr, nullptr};
        if (saveAndRestoreState_) {
            ctx_->PSGetShaderResources(0u, 2u, savedSrvs);
        }
        auto restoreSrvs = [&]() noexcept {
            if (saveAndRestoreState_) {
                ctx_->PSSetShaderResources(0u, 2u, savedSrvs);
                SafeRelease(savedSrvs[0]);
                SafeRelease(savedSrvs[1]);
                stateRestoreCount_ += 1u;
            }
        };

        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        ctx_->PSSetShaderResources(0u, 2u, nullSrvs);
        cachedPass_.srvsBound = false;
        cachedPass_.srvs[0] = nullptr;
        cachedPass_.srvs[1] = nullptr;

        if (slot->format == TextureFormat::R8_UNORM) {
            std::vector<std::uint8_t> expanded;
            ExpandR8SubrectToRgba8(static_cast<const std::uint8_t*>(data), cw, ch, rowPitch, expanded);
            D3D11_BOX box{region.x, region.y, 0u, region.x + cw, region.y + ch, 1u};
            ctx_->UpdateSubresource(slot->tex2D, 0u, &box, expanded.data(), cw * 4u, 0u);
            restoreSrvs();
            return;
        }

        const std::uint32_t blockExt = TextureFormatBlockExtent(slot->format);
        const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(slot->format);
        if (unitBytes == 0u || blockExt == 0u) {
            restoreSrvs();
            return;
        }
        if (blockExt > 1u &&
            ((region.x % blockExt) != 0u ||
             (region.y % blockExt) != 0u ||
             ((cw % blockExt) != 0u && (region.x + cw) != slot->width) ||
             ((ch % blockExt) != 0u && (region.y + ch) != slot->height))) {
            restoreSrvs();
            return;
        }
        const std::uint32_t blocksX = 1u + (cw - 1u) / blockExt;
        const std::uint32_t minPitch = blocksX * unitBytes;
        const std::uint32_t effectivePitch = (rowPitch >= minPitch) ? rowPitch : minPitch;
        D3D11_BOX box{region.x, region.y, 0u, region.x + cw, region.y + ch, 1u};
        ctx_->UpdateSubresource(slot->tex2D, 0u, &box, data, effectivePitch, 0u);
        restoreSrvs();
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_) {
            return TextureHandle::Invalid();
        }
        if ((externalTex.backend != BackendKind::D3D11 &&
             externalTex.backend != BackendKind::CustomEngine) ||
            externalTex.primary == 0u ||
            externalTex.width == 0u ||
            externalTex.height == 0u) {
            return TextureHandle::Invalid();
        }

        auto* unknown = reinterpret_cast<IUnknown*>(externalTex.primary);
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11Texture2D* tex2D = nullptr;
        bool isSrgb = (externalTex.format != TextureFormat::R8_UNORM) &&
            (externalTex.isSrgb || IsSrgbTextureFormat(externalTex.format));
        DXGI_FORMAT resolvedFmt = ToDxgiViewFormat(externalTex.format, isSrgb);

        if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11ShaderResourceView), reinterpret_cast<void**>(&srv)))) {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srv->GetDesc(&srvDesc);
            isSrgb = isSrgb || IsSrgbDxgiFormat(srvDesc.Format);
            resolvedFmt = srvDesc.Format;
            ID3D11Resource* res = nullptr;
            srv->GetResource(&res);
            if (res) {
                (void)res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex2D));
                res->Release();
            }
        } else if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex2D)))) {
            D3D11_TEXTURE2D_DESC td{};
            tex2D->GetDesc(&td);
            DXGI_FORMAT viewFmt = ResolveExternalTypelessFormat(td.Format, isSrgb);
            if (viewFmt == DXGI_FORMAT_UNKNOWN) {
                viewFmt = ToDxgiViewFormat(externalTex.format, isSrgb);
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = viewFmt;
            srvDesc.ViewDimension = (td.SampleDesc.Count > 1u)
                ? D3D11_SRV_DIMENSION_TEXTURE2DMS
                : D3D11_SRV_DIMENSION_TEXTURE2D;
            if (srvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
                srvDesc.Texture2D.MostDetailedMip = 0u;
                srvDesc.Texture2D.MipLevels = (td.MipLevels > 0u) ? td.MipLevels : 1u;
            }
            if (FAILED(device_->CreateShaderResourceView(tex2D, &srvDesc, &srv))) {
                SafeRelease(tex2D);
                return TextureHandle::Invalid();
            }
            isSrgb = isSrgb || IsSrgbDxgiFormat(viewFmt);
            resolvedFmt = viewFmt;
        } else {
            return TextureHandle::Invalid();
        }

        TextureSlot& slot = AllocTextureSlotLocked();
        slot.width = externalTex.width;
        slot.height = externalTex.height;
        slot.format = externalTex.format;
        slot.dxgiFormat = resolvedFmt;
        slot.sampler = SamplerDesc{};
        slot.isSrgb = isSrgb;
        slot.isExternal = true;
        slot.tex2D = tex2D;
        slot.srvUnorm = isSrgb ? nullptr : srv;
        slot.srvSrgb = isSrgb ? srv : nullptr;
        if (!slot.srvUnorm) {
            slot.srvUnorm = srv;
            if (slot.srvSrgb == srv) {
                srv->AddRef();
            }
        }
        return TextureHandle{slot.handleId};
    }

    void DestroyTexture(TextureHandle tex) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        TextureSlot* slot = FindTextureLocked(tex);
        if (!slot) return;
        cachedPass_.srvsBound = false;
        cachedPass_.srvs[0] = nullptr;
        cachedPass_.srvs[1] = nullptr;
        ReleaseTextureSlotLocked(*slot);
    }

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || desc.width == 0u || desc.height == 0u) {
            return RenderTargetHandle::Invalid();
        }
        if (desc.isExternalBackbuffer) {
            auto* rtv = static_cast<ID3D11RenderTargetView*>(desc.nativeTargetView);
            if (!rtv) {
                return RenderTargetHandle::Invalid();
            }
            rtv->AddRef();
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtv->GetDesc(&rtvDesc);
            RenderTargetSlot& rt = AllocRenderTargetSlotLocked();
            rt.width = desc.width;
            rt.height = desc.height;
            rt.format = desc.format;
            rt.dxgiFormat = rtvDesc.Format;
            rt.isExternalBackbuffer = true;
            rt.rtv = rtv;
            rt.colorTexture = TextureHandle::Invalid();
            ID3D11Resource* res = nullptr;
            rtv->GetResource(&res);
            if (res) {
                (void)res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&rt.tex2D));
                res->Release();
            }
            if (desc.needStencil) {
                D3D11_TEXTURE2D_DESC dsd{};
                dsd.Width = desc.width;
                dsd.Height = desc.height;
                dsd.MipLevels = 1u;
                dsd.ArraySize = 1u;
                dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                dsd.SampleDesc.Count = 1u;
                dsd.SampleDesc.Quality = 0u;
                dsd.Usage = D3D11_USAGE_DEFAULT;
                dsd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
                if (SUCCEEDED(device_->CreateTexture2D(&dsd, nullptr, &rt.dsTex2D)) && rt.dsTex2D) {
                    (void)device_->CreateDepthStencilView(rt.dsTex2D, nullptr, &rt.dsv);
                }
            }
            return RenderTargetHandle{rt.handleId};
        }

        const DXGI_FORMAT viewFmt = ToDxgiViewFormat(desc.format, IsSrgbTextureFormat(desc.format));
        if (viewFmt == DXGI_FORMAT_UNKNOWN) {
            return RenderTargetHandle::Invalid();
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = desc.width;
        td.Height = desc.height;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = viewFmt;
        td.SampleDesc.Count = 1u;
        td.SampleDesc.Quality = 0u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        ID3D11Texture2D* tex2D = nullptr;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex2D)) || !tex2D) {
            return RenderTargetHandle::Invalid();
        }
        ID3D11RenderTargetView* rtv = nullptr;
        if (FAILED(device_->CreateRenderTargetView(tex2D, nullptr, &rtv)) || !rtv) {
            SafeRelease(tex2D);
            return RenderTargetHandle::Invalid();
        }
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(device_->CreateShaderResourceView(tex2D, nullptr, &srv)) || !srv) {
            SafeRelease(rtv);
            SafeRelease(tex2D);
            return RenderTargetHandle::Invalid();
        }

        TextureSlot& ts = AllocTextureSlotLocked();
        ts.width = desc.width;
        ts.height = desc.height;
        ts.format = desc.format;
        ts.dxgiFormat = viewFmt;
        ts.sampler = SamplerDesc{};
        ts.isSrgb = IsSrgbTextureFormat(desc.format);
        ts.isRenderTarget = true;
        ts.tex2D = tex2D;
        tex2D->AddRef();
        ts.srvUnorm = srv;

        RenderTargetSlot& rt = AllocRenderTargetSlotLocked();
        rt.width = desc.width;
        rt.height = desc.height;
        rt.format = desc.format;
        rt.dxgiFormat = viewFmt;
        rt.isExternalBackbuffer = false;
        rt.tex2D = tex2D;
        rt.rtv = rtv;
        rt.colorTexture = TextureHandle{ts.handleId};
        if (desc.needStencil) {
            D3D11_TEXTURE2D_DESC dsd{};
            dsd.Width = desc.width;
            dsd.Height = desc.height;
            dsd.MipLevels = 1u;
            dsd.ArraySize = 1u;
            dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            dsd.SampleDesc.Count = 1u;
            dsd.SampleDesc.Quality = 0u;
            dsd.Usage = D3D11_USAGE_DEFAULT;
            dsd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            if (SUCCEEDED(device_->CreateTexture2D(&dsd, nullptr, &rt.dsTex2D)) && rt.dsTex2D) {
                (void)device_->CreateDepthStencilView(rt.dsTex2D, nullptr, &rt.dsv);
            }
        }
        return RenderTargetHandle{rt.handleId};
    }

    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        return slot ? slot->colorTexture : TextureHandle::Invalid();
    }

    void DestroyRenderTarget(RenderTargetHandle rt) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        if (!slot) return;
        if (slot->colorTexture.IsValid()) {
            if (TextureSlot* ts = FindTextureLocked(slot->colorTexture)) {
                ReleaseTextureSlotLocked(*ts);
            }
            slot->colorTexture = TextureHandle::Invalid();
        }
        SafeRelease(slot->dsv);
        SafeRelease(slot->dsTex2D);
        SafeRelease(slot->rtv);
        SafeRelease(slot->tex2D);
        slot->alive = false;
    }

    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_) {
            return CustomShaderHandle::Invalid();
        }
        std::string valErr;
        if (!ValidateCustomShaderPackage(pkg, &valErr)) {
            diagnostics_ = valErr;
            return CustomShaderHandle::Invalid();
        }
        if (pkg.backend != BackendKind::D3D11 && pkg.nativePipelineOrShader == nullptr) {
            diagnostics_ = "D3D11RenderDevice requires BackendKind::D3D11 CustomShaderPackage.";
            return CustomShaderHandle::Invalid();
        }

        if (pkg.nativePipelineOrShader != nullptr) {
            auto* ps = static_cast<ID3D11PixelShader*>(pkg.nativePipelineOrShader);
            ps->AddRef();
            CustomShaderSlot& slot = AllocCustomShaderSlotLocked();
            slot.shaderKey = pkg.shaderKey;
            slot.vs = plasmaVs_;
            if (slot.vs) slot.vs->AddRef();
            slot.ps = ps;
            slot.userParamBytes = pkg.userParamBytes;
            return CustomShaderHandle{slot.handleId};
        }

        CustomShaderPackage effectivePkg = pkg;
        std::string entryStorage;
        std::vector<std::uint8_t> ashaderStorage;
        if (pkg.vertexBytecode == nullptr && pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize >= 4u) {
            std::uint32_t magic = 0u;
            std::memcpy(&magic, pkg.pixelBytecode, 4u);
            if (magic == kAshaderMagic) {
                ashaderStorage.assign(
                    static_cast<const std::uint8_t*>(pkg.pixelBytecode),
                    static_cast<const std::uint8_t*>(pkg.pixelBytecode) + pkg.pixelBytecodeSize);
                if (!ParseAshaderPackage(
                        ashaderStorage.data(),
                        ashaderStorage.size(),
                        BackendKind::D3D11,
                        effectivePkg,
                        &entryStorage,
                        &valErr)) {
                    diagnostics_ = valErr;
                    return CustomShaderHandle::Invalid();
                }
                // Verify the .ashader container explicitly includes a DXBC pixel shader blob
                // (ParseAshaderPackage falls back to Glsl330 if Dxbc is missing).
                bool hasDxbcPs = false;
                if (ashaderStorage.size() >= sizeof(AshaderFileHeader)) {
                    AshaderFileHeader hdr{};
                    std::memcpy(&hdr, ashaderStorage.data(), sizeof(hdr));
                    const std::size_t entryPad = (hdr.entryPointBytes + 3u) & ~3u;
                    const std::size_t tableOff = sizeof(AshaderFileHeader) + entryPad;
                    const std::size_t tableBytes = static_cast<std::size_t>(hdr.blobCount) * sizeof(AshaderBlobEntry);
                    if (tableOff <= ashaderStorage.size() && tableBytes <= ashaderStorage.size() - tableOff) {
                        for (std::uint32_t bi = 0u; bi < hdr.blobCount; ++bi) {
                            AshaderBlobEntry be{};
                            std::memcpy(&be, ashaderStorage.data() + tableOff + static_cast<std::size_t>(bi) * sizeof(AshaderBlobEntry), sizeof(be));
                            if (static_cast<ShaderTargetFormat>(be.targetFormat) == ShaderTargetFormat::Dxbc &&
                                static_cast<ShaderStage>(be.stage) == ShaderStage::Pixel &&
                                be.size > 0u) {
                                hasDxbcPs = true;
                                break;
                            }
                        }
                    }
                }
                if (!hasDxbcPs) {
                    diagnostics_ = "D3D11 .ashader package missing required DXBC pixel shader blob.";
                    return CustomShaderHandle::Invalid();
                }
            }
        }

        auto isDxbcContainer = [](const void* data, std::size_t sz) noexcept -> bool {
            if (!data || sz < 4u) return false;
            const auto* b = static_cast<const char*>(data);
            return b[0] == 'D' && b[1] == 'X' && b[2] == 'B' && b[3] == 'C';
        };

        if (!isDxbcContainer(effectivePkg.pixelBytecode, effectivePkg.pixelBytecodeSize)) {
            diagnostics_ = "D3D11 RegisterCustomShader requires valid DXBC pixel shader bytecode.";
            return CustomShaderHandle::Invalid();
        }

        ID3D11VertexShader* vs = nullptr;
        if (effectivePkg.vertexBytecode != nullptr && effectivePkg.vertexBytecodeSize > 0u) {
            if (!isDxbcContainer(effectivePkg.vertexBytecode, effectivePkg.vertexBytecodeSize) ||
                FAILED(device_->CreateVertexShader(
                    effectivePkg.vertexBytecode,
                    effectivePkg.vertexBytecodeSize,
                    nullptr,
                    &vs))) {
                diagnostics_ = "D3D11 CreateVertexShader failed for custom shader.";
                return CustomShaderHandle::Invalid();
            }
        } else {
            vs = plasmaVs_;
            if (vs) vs->AddRef();
        }

        ID3D11PixelShader* ps = nullptr;
        if (FAILED(device_->CreatePixelShader(
                effectivePkg.pixelBytecode,
                effectivePkg.pixelBytecodeSize,
                nullptr,
                &ps))) {
            SafeRelease(vs);
            diagnostics_ = "D3D11 CreatePixelShader failed for custom shader.";
            return CustomShaderHandle::Invalid();
        }

        CustomShaderSlot& slot = AllocCustomShaderSlotLocked();
        slot.shaderKey = effectivePkg.shaderKey;
        slot.vs = vs;
        slot.ps = ps;
        slot.userParamBytes = effectivePkg.userParamBytes;
        return CustomShaderHandle{slot.handleId};
    }

    void UnregisterCustomShader(CustomShaderHandle handle) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        CustomShaderSlot* slot = FindCustomShaderLocked(handle);
        if (!slot) return;
        InvalidatePassStateCacheLocked();
        SafeRelease(slot->vs);
        SafeRelease(slot->ps);
        slot->alive = false;
    }

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        ID3D11DeviceContext* d3dCtx = ResolveContextLocked(ctx);
        if (!initialized_ || !d3dCtx) return;

        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        if (!slot || !slot->rtv) return;

        if (saveAndRestoreState_) {
            offscreenPassStack_.push_back(CaptureD3D11State(d3dCtx, true));
        }
        InvalidatePassStateCacheLocked();
        cachedPass_.ctx = d3dCtx;

        // Avoid D3D11 RTV/SRV read-write hazard
        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        d3dCtx->PSSetShaderResources(0u, 2u, nullSrvs);
        cachedPass_.srvsBound = true;
        cachedPass_.srvs[0] = nullptr;
        cachedPass_.srvs[1] = nullptr;

        d3dCtx->OMSetRenderTargets(1u, &slot->rtv, slot->dsv);
        D3D11_VIEWPORT vp{};
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = static_cast<float>(slot->width);
        vp.Height = static_cast<float>(slot->height);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        d3dCtx->RSSetViewports(1u, &vp);
        cachedPass_.vpValid = true;
        cachedPass_.vpW = slot->width;
        cachedPass_.vpH = slot->height;

        if (clear.clearColor) {
            const float c[4] = {clear.color.r, clear.color.g, clear.color.b, clear.color.a};
            d3dCtx->ClearRenderTargetView(slot->rtv, c);
        }
        if (clear.clearStencil && slot->dsv != nullptr) {
            d3dCtx->ClearDepthStencilView(slot->dsv, D3D11_CLEAR_STENCIL, 0.0f, 0u);
        }
    }

    void EndOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        ID3D11DeviceContext* d3dCtx = ResolveContextLocked(ctx);
        if (!initialized_ || !d3dCtx) return;
        InvalidatePassStateCacheLocked();
        if (!offscreenPassStack_.empty()) {
            SavedD3D11State saved = offscreenPassStack_.back();
            offscreenPassStack_.pop_back();
            if (saveAndRestoreState_) {
                RestoreD3D11State(d3dCtx, saved, true);
                stateRestoreCount_ += 1u;
                return;
            }
            ReleaseSavedD3D11State(saved);
        }
        ID3D11RenderTargetView* nullRtv = nullptr;
        d3dCtx->OMSetRenderTargets(1u, &nullRtv, nullptr);
    }

    void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        ID3D11DeviceContext* d3dCtx = ResolveContextLocked(ctx);
        if (!initialized_ || !d3dCtx) return;

        const TextureSlot* srcSlot = FindTextureLocked(srcSceneOrRt);
        const RenderTargetSlot* dstSlot = FindRenderTargetLocked(dstRt);
        if (!srcSlot || !dstSlot || !dstSlot->tex2D) {
            return;
        }

        const std::uint32_t sx0 = std::min(srcRect.x, srcSlot->width);
        const std::uint32_t sy0 = std::min(srcRect.y, srcSlot->height);
        const std::uint32_t maxW = std::min(srcSlot->width - sx0, dstSlot->width);
        const std::uint32_t maxH = std::min(srcSlot->height - sy0, dstSlot->height);
        const std::uint32_t copyW = std::min(srcRect.width, maxW);
        const std::uint32_t copyH = std::min(srcRect.height, maxH);
        if (copyW == 0u || copyH == 0u) {
            return;
        }

        InvalidatePassStateCacheLocked();
        SavedD3D11State saved{};
        if (saveAndRestoreState_) {
            saved = CaptureD3D11State(d3dCtx, true);
        }

        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        d3dCtx->PSSetShaderResources(0u, 2u, nullSrvs);
        ID3D11RenderTargetView* nullRtv = nullptr;
        d3dCtx->OMSetRenderTargets(1u, &nullRtv, nullptr);

        if (srcSlot->tex2D &&
            srcSlot->tex2D != dstSlot->tex2D &&
            AreD3D11FormatsCopyCompatible(srcSlot->dxgiFormat, dstSlot->dxgiFormat)) {
            D3D11_BOX srcBox{};
            srcBox.left = sx0;
            srcBox.top = sy0;
            srcBox.front = 0u;
            srcBox.right = sx0 + copyW;
            srcBox.bottom = sy0 + copyH;
            srcBox.back = 1u;
            d3dCtx->CopySubresourceRegion(dstSlot->tex2D, 0u, 0u, 0u, 0u, srcSlot->tex2D, 0u, &srcBox);
        } else if (dstSlot->rtv &&
                   (srcSlot->srvUnorm || srcSlot->srvSrgb) &&
                   backdropQuadVb_ &&
                   effectVs_ &&
                   effectPs_ &&
                   EnsureQuadIndexCapacityLocked(1u)) {
            const float dw = static_cast<float>(dstSlot->width);
            const float dh = static_cast<float>(dstSlot->height);
            const float sw = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->width));
            const float sh = static_cast<float>(std::max<std::uint32_t>(1u, srcSlot->height));
            const float u0 = static_cast<float>(sx0) / sw;
            const float v0 = static_cast<float>(sy0) / sh;
            const float u1 = static_cast<float>(sx0 + copyW) / sw;
            const float v1 = static_cast<float>(sy0 + copyH) / sh;
            const std::uint16_t prim = static_cast<std::uint16_t>(AeroPrimType::TexturedQuad);
            const std::array<AeroVertex, 4> quad{
                AeroVertex{0.0f, 0.0f, u0, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                AeroVertex{dw,   0.0f, u1, v0, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                AeroVertex{dw,   dh,   u1, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
                AeroVertex{0.0f, dh,   u0, v1, 0xFFFFFFFFu, prim, AeroVertexFlag_PremultipliedAlpha},
            };
            D3D11_MAPPED_SUBRESOURCE vbMapped{};
            if (SUCCEEDED(d3dCtx->Map(backdropQuadVb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &vbMapped)) && vbMapped.pData) {
                std::memcpy(vbMapped.pData, quad.data(), sizeof(quad));
                d3dCtx->Unmap(backdropQuadVb_, 0u);

                D3D11GlobalsCb globals{};
                globals.viewportSize[0] = dw;
                globals.viewportSize[1] = dh;
                globals.outputEncoding = 0u;
                globals.paperWhiteNits = 80.0f;
                globals.maxLuminanceNits = 1000.0f;
                globals.globalFlags = 4u;
                UploadDynamicCbLocked(d3dCtx, b0GlobalsCb_, &globals, sizeof(globals));

                D3D11EffectParamsCb epCb{};
                epCb.effectMode = 0;
                epCb.effectParams[0] = 1.0f;
                epCb.effectParams[1] = 1.0f;
                epCb.effectUvMin[0] = u0;
                epCb.effectUvMin[1] = v0;
                epCb.effectUvMax[0] = u1;
                epCb.effectUvMax[1] = v1;
                UploadDynamicCbLocked(d3dCtx, b1EffectCb_, &epCb, sizeof(epCb));

                D3D11_VIEWPORT vp{0.0f, 0.0f, dw, dh, 0.0f, 1.0f};
                d3dCtx->OMSetRenderTargets(1u, &dstSlot->rtv, nullptr);
                d3dCtx->RSSetViewports(1u, &vp);
                d3dCtx->RSSetState(rsNoScissor_);
                d3dCtx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
                d3dCtx->OMSetDepthStencilState(dsDisabled_, 0u);
                d3dCtx->IASetInputLayout(inputLayout_);
                d3dCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

                ID3D11Buffer* vbs[2] = {backdropQuadVb_, defaultClipWBuffer_};
                const UINT strides[2] = {static_cast<UINT>(kVertexStrideBytes), 0u};
                const UINT offsets[2] = {0u, 0u};
                d3dCtx->IASetVertexBuffers(0u, 2u, vbs, strides, offsets);
                d3dCtx->IASetIndexBuffer(quadIB_, DXGI_FORMAT_R32_UINT, 0u);

                ID3D11Buffer* psCbs[2] = {b0GlobalsCb_, b1EffectCb_};
                ID3D11ShaderResourceView* srvs[2] = {
                    srcSlot->srvUnorm ? srcSlot->srvUnorm : srcSlot->srvSrgb,
                    nullptr
                };
                ID3D11SamplerState* sampler0 = GetOrCreateSamplerLocked(srcSlot->sampler);
                ID3D11SamplerState* samplers[2] = {sampler0, sampler0};
                d3dCtx->VSSetShader(effectVs_, nullptr, 0u);
                d3dCtx->PSSetShader(effectPs_, nullptr, 0u);
                d3dCtx->VSSetConstantBuffers(0u, 1u, &b0GlobalsCb_);
                d3dCtx->PSSetConstantBuffers(0u, 2u, psCbs);
                d3dCtx->PSSetShaderResources(0u, 2u, srvs);
                d3dCtx->PSSetSamplers(0u, 2u, samplers);
                d3dCtx->DrawIndexed(6u, 0u, 0);

                d3dCtx->PSSetShaderResources(0u, 2u, nullSrvs);
                d3dCtx->OMSetRenderTargets(1u, &nullRtv, nullptr);
            }
        }

        if (saveAndRestoreState_) {
            RestoreD3D11State(d3dCtx, saved, true);
            stateRestoreCount_ += 1u;
        }
    }

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
        ScopedDeviceLock lock(mutex_, singleThreaded_);
        ID3D11DeviceContext* d3dCtx = ResolveContextLocked(ctx);
        if (!initialized_ || !d3dCtx || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) {
            return;
        }
        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = std::max<std::size_t>(
                (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u,
                (static_cast<std::size_t>(cmd.vertexCount) + 3u) / 4u);
            if (!EnsureQuadIndexCapacityLocked(requiredQuads)) {
                return;
            }
        }

        RingSlotState& ring = ringSlots_[activeSlot_];
        ID3D11Buffer* vb0 = ring.vertexBuffer;
        std::size_t vb0OffsetBytes = cmd.vertexByteOffset >= ring.vertexBaseVirtualOffset
            ? (cmd.vertexByteOffset - ring.vertexBaseVirtualOffset)
            : 0u;
        if (!ring.retiredVertSlices.empty() && cmd.vertexByteOffset < ring.vertexBaseVirtualOffset) {
            for (const RetiredBufferSlice& rs : ring.retiredVertSlices) {
                if (cmd.vertexByteOffset >= rs.virtualStart && cmd.vertexByteOffset < rs.virtualEnd) {
                    vb0 = rs.buffer;
                    vb0OffsetBytes = cmd.vertexByteOffset - rs.virtualStart;
                    break;
                }
            }
        }
        if (!vb0) {
            return;
        }

        ID3D11Buffer* vb1 = defaultClipWBuffer_;
        UINT vb1Stride = 0u;
        UINT vb1OffsetBytes = 0u;
        if (cmd.hasPerspective3D) {
            ID3D11Buffer* cwBuf = ring.clipWBuffer;
            std::size_t cwLocalFloats = cmd.clipWFloatOffset >= ring.clipWBaseVirtualOffset
                ? (cmd.clipWFloatOffset - ring.clipWBaseVirtualOffset)
                : 0u;
            if (!ring.retiredClipWSlices.empty() && cmd.clipWFloatOffset < ring.clipWBaseVirtualOffset) {
                for (const RetiredBufferSlice& rs : ring.retiredClipWSlices) {
                    if (cmd.clipWFloatOffset >= rs.virtualStart && cmd.clipWFloatOffset < rs.virtualEnd) {
                        cwBuf = rs.buffer;
                        cwLocalFloats = cmd.clipWFloatOffset - rs.virtualStart;
                        break;
                    }
                }
            }
            if (cwBuf) {
                vb1 = cwBuf;
                vb1Stride = static_cast<UINT>(sizeof(float));
                vb1OffsetBytes = static_cast<UINT>(cwLocalFloats * sizeof(float));
            }
        }

        // Inside BeginOffscreenPass..EndOffscreenPass, the outer pass already captured and will
        // restore the host D3D11 pipeline state; only standalone DrawBatch calls outside a pass
        // need per-batch Capture/Restore.
        const bool restoreBatchState = saveAndRestoreState_ && offscreenPassStack_.empty();
        SavedD3D11State saved{};
        if (restoreBatchState) {
            InvalidatePassStateCacheLocked();
            saved = CaptureD3D11State(d3dCtx, false);
        } else if (cachedPass_.ctx != d3dCtx) {
            InvalidatePassStateCacheLocked();
            cachedPass_.ctx = d3dCtx;
        }

        const std::uint32_t vpW = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportWidth)));
        const std::uint32_t vpH = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportHeight)));

        if (!cachedPass_.vpValid || cachedPass_.vpW != vpW || cachedPass_.vpH != vpH) {
            D3D11_VIEWPORT vp{};
            vp.TopLeftX = 0.0f;
            vp.TopLeftY = 0.0f;
            vp.Width = static_cast<float>(vpW);
            vp.Height = static_cast<float>(vpH);
            vp.MinDepth = 0.0f;
            vp.MaxDepth = 1.0f;
            d3dCtx->RSSetViewports(1u, &vp);
            cachedPass_.vpValid = true;
            cachedPass_.vpW = vpW;
            cachedPass_.vpH = vpH;
        }

        if (cmd.scissorActive) {
            const LONG left = static_cast<LONG>(std::min(cmd.scissorRect.x, vpW));
            const LONG top = static_cast<LONG>(std::min(cmd.scissorRect.y, vpH));
            const LONG right = static_cast<LONG>(std::min<std::uint32_t>(vpW, cmd.scissorRect.x + cmd.scissorRect.width));
            const LONG bottom = static_cast<LONG>(std::min<std::uint32_t>(vpH, cmd.scissorRect.y + cmd.scissorRect.height));
            const D3D11_RECT scRect{left, top, std::max(left, right), std::max(top, bottom)};
            if (cachedPass_.rs != rsScissor_) {
                d3dCtx->RSSetState(rsScissor_);
                cachedPass_.rs = rsScissor_;
            }
            if (!cachedPass_.scissorValid ||
                cachedPass_.scissorRect.left != scRect.left ||
                cachedPass_.scissorRect.top != scRect.top ||
                cachedPass_.scissorRect.right != scRect.right ||
                cachedPass_.scissorRect.bottom != scRect.bottom) {
                d3dCtx->RSSetScissorRects(1u, &scRect);
                cachedPass_.scissorValid = true;
                cachedPass_.scissorRect = scRect;
            }
        } else if (cachedPass_.rs != rsNoScissor_) {
            d3dCtx->RSSetState(rsNoScissor_);
            cachedPass_.rs = rsNoScissor_;
        }

        const bool colorWriteDisabled =
            cmd.stencilMode == StencilBatchMode::FillNonZero ||
            cmd.stencilMode == StencilBatchMode::FillEvenOdd ||
            cmd.stencilMode == StencilBatchMode::PromoteWindingToClip ||
            cmd.stencilMode == StencilBatchMode::ClearClipBit;
        const std::size_t blendIdx = static_cast<std::size_t>(cmd.blendMode) < 4u
            ? static_cast<std::size_t>(cmd.blendMode)
            : 0u;
        ID3D11BlendState* desiredBlend = colorWriteDisabled ? blendNoColorWrite_ : blendStates_[blendIdx];
        if (cachedPass_.blend != desiredBlend) {
            const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            d3dCtx->OMSetBlendState(desiredBlend, blendFactor, 0xFFFFFFFFu);
            cachedPass_.blend = desiredBlend;
        }

        UINT stencilRef = 0u;
        ID3D11DepthStencilState* desiredDs = ResolveDepthStencilStateLocked(cmd.stencilMode, cmd.stencilClipMask, stencilRef);
        if (cachedPass_.ds != desiredDs || cachedPass_.stencilRef != stencilRef) {
            d3dCtx->OMSetDepthStencilState(desiredDs, stencilRef);
            cachedPass_.ds = desiredDs;
            cachedPass_.stencilRef = stencilRef;
        }

        if (cachedPass_.inputLayout != inputLayout_) {
            d3dCtx->IASetInputLayout(inputLayout_);
            cachedPass_.inputLayout = inputLayout_;
        }
        if (!cachedPass_.topologyTriangleList) {
            d3dCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cachedPass_.topologyTriangleList = true;
        }

        const UINT strides[2] = {static_cast<UINT>(kVertexStrideBytes), vb1Stride};
        const UINT offsets[2] = {static_cast<UINT>(vb0OffsetBytes), vb1OffsetBytes};
        if (cachedPass_.vbs[0] != vb0 ||
            cachedPass_.vbs[1] != vb1 ||
            cachedPass_.vbStrides[1] != vb1Stride ||
            cachedPass_.vbOffsets[0] != offsets[0] ||
            cachedPass_.vbOffsets[1] != offsets[1]) {
            ID3D11Buffer* vbs[2] = {vb0, vb1};
            d3dCtx->IASetVertexBuffers(0u, 2u, vbs, strides, offsets);
            cachedPass_.vbs[0] = vb0;
            cachedPass_.vbs[1] = vb1;
            cachedPass_.vbStrides[0] = strides[0];
            cachedPass_.vbStrides[1] = strides[1];
            cachedPass_.vbOffsets[0] = offsets[0];
            cachedPass_.vbOffsets[1] = offsets[1];
        }
        if (cmd.isIndexedDynamicMesh) {
            if (!ring.dynIdxBuffer) {
                return;
            }
            if (cachedPass_.ib != ring.dynIdxBuffer || cachedPass_.ibFmt != DXGI_FORMAT_R16_UINT) {
                d3dCtx->IASetIndexBuffer(ring.dynIdxBuffer, DXGI_FORMAT_R16_UINT, 0u);
                cachedPass_.ib = ring.dynIdxBuffer;
                cachedPass_.ibFmt = DXGI_FORMAT_R16_UINT;
            }
        } else if (!cmd.isTriangleList) {
            if (cachedPass_.ib != quadIB_ || cachedPass_.ibFmt != DXGI_FORMAT_R32_UINT) {
                d3dCtx->IASetIndexBuffer(quadIB_, DXGI_FORMAT_R32_UINT, 0u);
                cachedPass_.ib = quadIB_;
                cachedPass_.ibFmt = DXGI_FORMAT_R32_UINT;
            }
        }

        const float dpiScale = std::clamp(
            (std::isfinite(cmd.dpiScale) && cmd.dpiScale > 0.0f) ? cmd.dpiScale : 1.0f,
            0.25f,
            8.0f);
        const float logicalVpW = std::max(1.0f, cmd.viewportWidth / dpiScale);
        const float logicalVpH = std::max(1.0f, cmd.viewportHeight / dpiScale);

        D3D11GlobalsCb globals{};
        if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            globals.viewportSize[0] = static_cast<float>(vpW);
            globals.viewportSize[1] = static_cast<float>(vpH);
        } else {
            globals.viewportSize[0] = logicalVpW;
            globals.viewportSize[1] = logicalVpH;
        }
        globals.quadHalfExtent[0] = 0.0f;
        globals.quadHalfExtent[1] = 0.0f;
        globals.outputEncoding = static_cast<std::uint32_t>(cmd.outputEncoding);
        globals.paperWhiteNits = cmd.paperWhiteNits;
        globals.maxLuminanceNits = 1000.0f;
        globals.globalFlags = 4u; // bit 2: textureOriginTopLeft = 1

        if (!cachedPass_.globalsValid ||
            std::memcmp(&cachedPass_.globals, &globals, sizeof(globals)) != 0) {
            UploadDynamicCbLocked(d3dCtx, b0GlobalsCb_, &globals, sizeof(globals));
            cachedPass_.globals = globals;
            cachedPass_.globalsValid = true;
        }

        bool validDraw = true;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11Buffer* psCbs[2] = {b0GlobalsCb_, nullptr};
        ID3D11ShaderResourceView* srvs[2] = {nullptr, nullptr};
        ID3D11SamplerState* samplers[2] = {nullptr, nullptr};

        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            vs = uberVs_;
            ps = uberPs_;
            ResolveSrvAndSamplerLocked(cmd.uiAtlasTex, false, srvs[0], samplers[0]);
            ResolveSrvAndSamplerLocked(cmd.imageTex, RequiresSrgbImageView(cmd.outputEncoding), srvs[1], samplers[1]);
        } else if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            vs = effectVs_;
            ps = effectPs_;
            const EffectUniformParams& ep = cmd.effectParams;
            D3D11EffectParamsCb epCb{};
            epCb.texelSize[0] = ep.texelSizeX;
            epCb.texelSize[1] = ep.texelSizeY;
            epCb.effectMode = static_cast<std::int32_t>(ep.passMode);
            epCb.effectParams[0] = ep.paramX;
            epCb.effectParams[1] = ep.paramY;
            epCb.shadowOffsetUv[0] = ep.shadowOffsetU;
            epCb.shadowOffsetUv[1] = ep.shadowOffsetV;
            epCb.effectUvMin[0] = ep.uvMinX;
            epCb.effectUvMin[1] = ep.uvMinY;
            epCb.effectUvMax[0] = ep.uvMaxX;
            epCb.effectUvMax[1] = ep.uvMaxY;
            std::memcpy(epCb.maskMatRow0, ep.maskMatRow0.data(), sizeof(epCb.maskMatRow0));
            std::memcpy(epCb.maskMatRow1, ep.maskMatRow1.data(), sizeof(epCb.maskMatRow1));
            std::memcpy(epCb.maskSizeGrad, ep.maskSizeGrad.data(), sizeof(epCb.maskSizeGrad));
            std::memcpy(epCb.maskGradPts, ep.maskGradPts.data(), sizeof(epCb.maskGradPts));
            std::memcpy(epCb.maskStopOffsets, ep.maskStopOffsets.data(), sizeof(epCb.maskStopOffsets));
            std::memcpy(epCb.maskStopAlphas, ep.maskStopAlphas.data(), sizeof(epCb.maskStopAlphas));
            epCb.maskStopCount = ep.maskStopCount;
            UploadDynamicCbLocked(d3dCtx, b1EffectCb_, &epCb, sizeof(epCb));
            psCbs[1] = b1EffectCb_;
            ResolveSrvAndSamplerLocked(cmd.imageTex, false, srvs[0], samplers[0]);
            ResolveSrvAndSamplerLocked(cmd.auxTex, false, srvs[1], samplers[1]);
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(cmd.customShader);
            if (!cs || !cs->vs || !cs->ps) {
                validDraw = false;
            } else {
                vs = cs->vs;
                ps = cs->ps;
                std::array<std::uint8_t, kMaxCustomShaderUserParamBytes> userBuf{};
                const std::size_t copyBytes = std::min<std::size_t>(
                    cmd.customUserParamBytes,
                    kMaxCustomShaderUserParamBytes);
                if (copyBytes > 0u) {
                    std::memcpy(userBuf.data(), cmd.customUserParams.data(), copyBytes);
                }
                UploadDynamicCbLocked(d3dCtx, b1CustomCb_, userBuf.data(), userBuf.size());
                psCbs[1] = b1CustomCb_;
                ResolveSrvAndSamplerLocked(cmd.imageTex, false, srvs[0], samplers[0]);
                ResolveSrvAndSamplerLocked(cmd.auxTex, false, srvs[1], samplers[1]);
            }
        }

        if (validDraw && vs && ps) {
            if (cachedPass_.vs != vs) {
                d3dCtx->VSSetShader(vs, nullptr, 0u);
                cachedPass_.vs = vs;
            }
            if (cachedPass_.ps != ps) {
                d3dCtx->PSSetShader(ps, nullptr, 0u);
                cachedPass_.ps = ps;
            }
            if (cachedPass_.vsCb0 != b0GlobalsCb_) {
                d3dCtx->VSSetConstantBuffers(0u, 1u, &b0GlobalsCb_);
                cachedPass_.vsCb0 = b0GlobalsCb_;
            }
            if (!cachedPass_.psCbsBound ||
                cachedPass_.psCbs[0] != psCbs[0] ||
                cachedPass_.psCbs[1] != psCbs[1]) {
                d3dCtx->PSSetConstantBuffers(0u, 2u, psCbs);
                cachedPass_.psCbsBound = true;
                cachedPass_.psCbs[0] = psCbs[0];
                cachedPass_.psCbs[1] = psCbs[1];
            }
            if (!cachedPass_.srvsBound ||
                cachedPass_.srvs[0] != srvs[0] ||
                cachedPass_.srvs[1] != srvs[1]) {
                d3dCtx->PSSetShaderResources(0u, 2u, srvs);
                cachedPass_.srvsBound = true;
                cachedPass_.srvs[0] = srvs[0];
                cachedPass_.srvs[1] = srvs[1];
            }
            if (!cachedPass_.samplersBound ||
                cachedPass_.samplers[0] != samplers[0] ||
                cachedPass_.samplers[1] != samplers[1]) {
                d3dCtx->PSSetSamplers(0u, 2u, samplers);
                cachedPass_.samplersBound = true;
                cachedPass_.samplers[0] = samplers[0];
                cachedPass_.samplers[1] = samplers[1];
            }
            if (cmd.isIndexedDynamicMesh) {
                d3dCtx->DrawIndexed(cmd.indexCount, static_cast<UINT>(cmd.dynamicIndexOffset), 0);
            } else if (cmd.isTriangleList) {
                d3dCtx->Draw(cmd.vertexCount, 0u);
            } else {
                d3dCtx->DrawIndexed(cmd.indexCount, 0u, 0);
            }
            drawBatchCount_ += 1u;
        }

        if (restoreBatchState) {
            RestoreD3D11State(d3dCtx, saved, false);
            stateRestoreCount_ += 1u;
            InvalidatePassStateCacheLocked();
        }
    }

    void SetSaveAndRestoreState(bool enabled) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        saveAndRestoreState_ = enabled;
    }

    [[nodiscard]] bool SaveAndRestoreState() const noexcept {
        return saveAndRestoreState_;
    }

    [[nodiscard]] ID3D11ShaderResourceView* RenderTargetD3D11Srv(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        if (!slot || !slot->colorTexture.IsValid()) return nullptr;
        const TextureSlot* ts = FindTextureLocked(slot->colorTexture);
        return ts ? ts->srvUnorm : nullptr;
    }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !device_ || !ctx_ || width == 0u || height == 0u) {
            return false;
        }
        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        if (!slot) {
            return false;
        }
        ID3D11Texture2D* srcTex = slot->tex2D;
        ID3D11Texture2D* tempTex = nullptr;
        if (!srcTex && slot->rtv) {
            ID3D11Resource* res = nullptr;
            slot->rtv->GetResource(&res);
            if (res) {
                (void)res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tempTex));
                res->Release();
            }
            srcTex = tempTex;
        }
        if (!srcTex) {
            return false;
        }

        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);
        const std::uint32_t rw = std::min(width, srcDesc.Width);
        const std::uint32_t rh = std::min(height, srcDesc.Height);
        if (rw == 0u || rh == 0u) {
            SafeRelease(tempTex);
            return false;
        }

        D3D11_TEXTURE2D_DESC stagingDesc{};
        stagingDesc.Width = rw;
        stagingDesc.Height = rh;
        stagingDesc.MipLevels = 1u;
        stagingDesc.ArraySize = 1u;
        stagingDesc.Format = srcDesc.Format;
        stagingDesc.SampleDesc.Count = 1u;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        ID3D11Texture2D* staging = nullptr;
        if (FAILED(device_->CreateTexture2D(&stagingDesc, nullptr, &staging)) || !staging) {
            SafeRelease(tempTex);
            return false;
        }

        InvalidatePassStateCacheLocked();
        SavedD3D11State saved{};
        if (saveAndRestoreState_) {
            saved = CaptureD3D11State(ctx_, true);
        }

        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        ctx_->PSSetShaderResources(0u, 2u, nullSrvs);
        ID3D11RenderTargetView* nullRtv = nullptr;
        ctx_->OMSetRenderTargets(1u, &nullRtv, nullptr);

        D3D11_BOX box{0u, 0u, 0u, rw, rh, 1u};
        ctx_->CopySubresourceRegion(staging, 0u, 0u, 0u, 0u, srcTex, 0u, &box);

        if (saveAndRestoreState_) {
            RestoreD3D11State(ctx_, saved, true);
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = ctx_->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            SafeRelease(staging);
            SafeRelease(tempTex);
            return false;
        }

        const DXGI_FORMAT resolvedFmt = ResolveExternalTypelessFormat(srcDesc.Format, false);
        const bool isBgra =
            (resolvedFmt == DXGI_FORMAT_B8G8R8A8_UNORM ||
             resolvedFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
             resolvedFmt == DXGI_FORMAT_B8G8R8X8_UNORM ||
             resolvedFmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
        outRgba8.resize(static_cast<std::size_t>(rw) * rh * 4u);
        for (std::uint32_t y = 0u; y < rh; ++y) {
            const std::uint8_t* srcRow = static_cast<const std::uint8_t*>(mapped.pData) +
                static_cast<std::size_t>(y) * mapped.RowPitch;
            std::uint8_t* dstRow = outRgba8.data() + static_cast<std::size_t>(y) * rw * 4u;
            if (resolvedFmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const auto* hrow = reinterpret_cast<const std::uint16_t*>(srcRow);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    for (std::uint32_t c = 0u; c < 4u; ++c) {
                        const float fv = HalfToFloat(hrow[x * 4u + c]);
                        const float clamped = std::clamp(std::isfinite(fv) ? fv : 0.0f, 0.0f, 1.0f);
                        dstRow[x * 4u + c] = static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
                    }
                }
            } else if (resolvedFmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
                const auto* urow = reinterpret_cast<const std::uint32_t*>(srcRow);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint32_t p = urow[x];
                    dstRow[x * 4u + 0u] = static_cast<std::uint8_t>(((p >> 0u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 1u] = static_cast<std::uint8_t>(((p >> 10u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 2u] = static_cast<std::uint8_t>(((p >> 20u) & 0x3FFu) * 255u / 1023u);
                    dstRow[x * 4u + 3u] = static_cast<std::uint8_t>(((p >> 30u) & 0x3u) * 255u / 3u);
                }
            } else if (resolvedFmt == DXGI_FORMAT_R8_UNORM) {
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    const std::uint8_t v = srcRow[x];
                    dstRow[x * 4u + 0u] = v;
                    dstRow[x * 4u + 1u] = v;
                    dstRow[x * 4u + 2u] = v;
                    dstRow[x * 4u + 3u] = 255u;
                }
            } else if (!isBgra) {
                std::memcpy(dstRow, srcRow, static_cast<std::size_t>(rw) * 4u);
            } else {
                const bool opaqueAlpha =
                    (resolvedFmt == DXGI_FORMAT_B8G8R8X8_UNORM ||
                     resolvedFmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
                for (std::uint32_t x = 0u; x < rw; ++x) {
                    dstRow[x * 4u + 0u] = srcRow[x * 4u + 2u];
                    dstRow[x * 4u + 1u] = srcRow[x * 4u + 1u];
                    dstRow[x * 4u + 2u] = srcRow[x * 4u + 0u];
                    dstRow[x * 4u + 3u] = opaqueAlpha ? 255u : srcRow[x * 4u + 3u];
                }
            }
        }
        ctx_->Unmap(staging, 0u);
        SafeRelease(staging);
        SafeRelease(tempTex);
        return true;
    }

    [[nodiscard]] ID3D11Device* D3DDevice() const noexcept { return device_; }
    [[nodiscard]] ID3D11DeviceContext* ImmediateContext() const noexcept { return ctx_; }
    [[nodiscard]] ID3D11InputLayout* InputLayoutHandle() const noexcept { return inputLayout_; }
    [[nodiscard]] ID3D11VertexShader* UberVertexShaderHandle() const noexcept { return uberVs_; }
    [[nodiscard]] ID3D11PixelShader* UberPixelShaderHandle() const noexcept { return uberPs_; }
    [[nodiscard]] ID3D11Buffer* RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
        return slotIndex < kFrameSlotCount ? ringSlots_[slotIndex].vertexBuffer : nullptr;
    }
    [[nodiscard]] ID3D11Buffer* RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
        return slotIndex < kFrameSlotCount ? ringSlots_[slotIndex].clipWBuffer : nullptr;
    }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept { return stateRestoreCount_; }
    [[nodiscard]] bool HasDebugLayer() const noexcept { return hasDebugLayer_; }
    [[nodiscard]] std::size_t DebugMessageCount() const noexcept {
        if (!infoQueue_) return 0u;
        return static_cast<std::size_t>(infoQueue_->GetNumStoredMessagesAllowedByRetrievalFilter());
    }

private:
    struct RetiredBufferSlice {
        std::size_t virtualStart = 0u;
        std::size_t virtualEnd = 0u;
        ID3D11Buffer* buffer = nullptr;
    };

    struct RingSlotState {
        ID3D11Buffer* vertexBuffer = nullptr;
        ID3D11Buffer* clipWBuffer = nullptr;
        ID3D11Buffer* dynIdxBuffer = nullptr;
        ID3D11Buffer* mappedVertBuffer = nullptr;
        ID3D11Buffer* mappedClipWBuffer = nullptr;
        ID3D11Buffer* mappedDynIdxBuffer = nullptr;
        std::vector<RetiredBufferSlice> retiredVertSlices;
        std::vector<RetiredBufferSlice> retiredClipWSlices;
        std::size_t vertexBufferBytes = 0u;
        std::size_t clipWBufferFloats = 0u;
        std::size_t dynIdxBufferCount = 0u;
        std::size_t vertexCursorBytes = 0u;
        std::size_t clipWCursorFloats = 0u;
        std::size_t dynIdxCursorCount = 0u;
        std::size_t vertexBaseVirtualOffset = 0u;
        std::size_t clipWBaseVirtualOffset = 0u;
        bool needVertexDiscard = true;
        bool needClipWDiscard = true;
        bool needDynIdxDiscard = true;
    };

    struct CachedD3D11PassState {
        ID3D11DeviceContext* ctx = nullptr;
        bool vpValid = false;
        std::uint32_t vpW = 0u;
        std::uint32_t vpH = 0u;
        ID3D11RasterizerState* rs = nullptr;
        bool scissorValid = false;
        D3D11_RECT scissorRect{};
        ID3D11BlendState* blend = nullptr;
        ID3D11DepthStencilState* ds = nullptr;
        UINT stencilRef = 0u;
        ID3D11InputLayout* inputLayout = nullptr;
        bool topologyTriangleList = false;
        ID3D11Buffer* vbs[2]{};
        UINT vbStrides[2]{};
        UINT vbOffsets[2]{};
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
        bool globalsValid = false;
        D3D11GlobalsCb globals{};
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11Buffer* vsCb0 = nullptr;
        bool psCbsBound = false;
        ID3D11Buffer* psCbs[2]{};
        bool srvsBound = false;
        ID3D11ShaderResourceView* srvs[2]{};
        bool samplersBound = false;
        ID3D11SamplerState* samplers[2]{};
    };

    void InvalidatePassStateCacheLocked() const noexcept {
        cachedPass_ = CachedD3D11PassState{};
    }

    struct TextureSlot {
        bool alive = false;
        std::uint64_t handleId = 0u;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        TextureFormat format = TextureFormat::Unknown;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        SamplerDesc sampler{};
        bool isSrgb = false;
        bool isExternal = false;
        bool isRenderTarget = false;
        ID3D11Texture2D* tex2D = nullptr;
        ID3D11ShaderResourceView* srvUnorm = nullptr;
        ID3D11ShaderResourceView* srvSrgb = nullptr;
    };

    struct RenderTargetSlot {
        bool alive = false;
        std::uint64_t handleId = 0u;
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        TextureFormat format = TextureFormat::Unknown;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        bool isExternalBackbuffer = false;
        ID3D11Texture2D* tex2D = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11Texture2D* dsTex2D = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        TextureHandle colorTexture{};
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint64_t handleId = 0u;
        std::uint64_t shaderKey = 0u;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        std::uint32_t userParamBytes = 0u;
    };

    struct CachedSampler {
        std::uint32_t key = 0u;
        ID3D11SamplerState* sampler = nullptr;
    };

    [[nodiscard]] ID3D11DeviceContext* ResolveContextLocked(const NativeCommandContext& ctx) const noexcept {
        if (ctx.commandList != nullptr && ctx.backend == BackendKind::D3D11) {
            return static_cast<ID3D11DeviceContext*>(ctx.commandList);
        }
        return ctx_;
    }

    bool CreateBuiltinShadersAndLayoutLocked() {
        const ShaderBlobView uberVsBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxbc, ShaderStage::Vertex);
        const ShaderBlobView uberPsBlob = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, ShaderTargetFormat::Dxbc, ShaderStage::Pixel);
        const ShaderBlobView effVsBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxbc, ShaderStage::Vertex);
        const ShaderBlobView effPsBlob = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, ShaderTargetFormat::Dxbc, ShaderStage::Pixel);
        const ShaderBlobView plsVsBlob = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, ShaderTargetFormat::Dxbc, ShaderStage::Vertex);
        const ShaderBlobView plsPsBlob = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, ShaderTargetFormat::Dxbc, ShaderStage::Pixel);

        if (!uberVsBlob.IsValid() || !uberPsBlob.IsValid() ||
            !effVsBlob.IsValid() || !effPsBlob.IsValid() ||
            !plsVsBlob.IsValid() || !plsPsBlob.IsValid()) {
            diagnostics_ = "Missing baked DXBC shader blobs in BakedShadersData.inc.";
            return false;
        }

        if (FAILED(device_->CreateVertexShader(uberVsBlob.data, uberVsBlob.size, nullptr, &uberVs_)) ||
            FAILED(device_->CreatePixelShader(uberPsBlob.data, uberPsBlob.size, nullptr, &uberPs_)) ||
            FAILED(device_->CreateVertexShader(effVsBlob.data, effVsBlob.size, nullptr, &effectVs_)) ||
            FAILED(device_->CreatePixelShader(effPsBlob.data, effPsBlob.size, nullptr, &effectPs_)) ||
            FAILED(device_->CreateVertexShader(plsVsBlob.data, plsVsBlob.size, nullptr, &plasmaVs_)) ||
            FAILED(device_->CreatePixelShader(plsPsBlob.data, plsPsBlob.size, nullptr, &plasmaPs_))) {
            diagnostics_ = "Failed to create built-in D3D11 DXBC vertex/pixel shaders.";
            return false;
        }

        const D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
            {"POSITION", 0u, DXGI_FORMAT_R32G32_FLOAT, 0u, 0u,  D3D11_INPUT_PER_VERTEX_DATA, 0u},
            {"TEXCOORD", 0u, DXGI_FORMAT_R32G32_FLOAT, 0u, 8u,  D3D11_INPUT_PER_VERTEX_DATA, 0u},
            {"COLOR",    0u, DXGI_FORMAT_R32_UINT,     0u, 16u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
            {"TEXCOORD", 1u, DXGI_FORMAT_R32_UINT,     0u, 20u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
            {"TEXCOORD", 2u, DXGI_FORMAT_R32_FLOAT,    1u, 0u,  D3D11_INPUT_PER_VERTEX_DATA, 0u},
        };
        if (FAILED(device_->CreateInputLayout(
                layoutDesc,
                static_cast<UINT>(std::size(layoutDesc)),
                uberVsBlob.data,
                uberVsBlob.size,
                &inputLayout_)) ||
            !inputLayout_) {
            diagnostics_ = "Failed to create D3D11 InputLayout from UberUi DXBC VS.";
            return false;
        }
        return true;
    }

    bool CreateStaticStatesAndBuffersLocked() {
        D3D11_RASTERIZER_DESC rsDesc{};
        rsDesc.FillMode = D3D11_FILL_SOLID;
        rsDesc.CullMode = D3D11_CULL_NONE;
        rsDesc.DepthClipEnable = TRUE;
        rsDesc.MultisampleEnable = TRUE;
        rsDesc.ScissorEnable = FALSE;
        if (FAILED(device_->CreateRasterizerState(&rsDesc, &rsNoScissor_))) {
            diagnostics_ = "Failed to create D3D11 rasterizer state (no scissor).";
            return false;
        }
        rsDesc.ScissorEnable = TRUE;
        if (FAILED(device_->CreateRasterizerState(&rsDesc, &rsScissor_))) {
            diagnostics_ = "Failed to create D3D11 rasterizer state (scissor).";
            return false;
        }

        D3D11_DEPTH_STENCIL_DESC dsDesc{};
        dsDesc.DepthEnable = FALSE;
        dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dsDesc.StencilEnable = FALSE;
        if (FAILED(device_->CreateDepthStencilState(&dsDesc, &dsDisabled_))) {
            diagnostics_ = "Failed to create D3D11 depth-stencil state.";
            return false;
        }

        auto makeBlend = [&](D3D11_BLEND srcRgb, D3D11_BLEND dstRgb, D3D11_BLEND srcA, D3D11_BLEND dstA, ID3D11BlendState*& outState) -> bool {
            D3D11_BLEND_DESC bd{};
            bd.RenderTarget[0].BlendEnable = TRUE;
            bd.RenderTarget[0].SrcBlend = srcRgb;
            bd.RenderTarget[0].DestBlend = dstRgb;
            bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].SrcBlendAlpha = srcA;
            bd.RenderTarget[0].DestBlendAlpha = dstA;
            bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            return SUCCEEDED(device_->CreateBlendState(&bd, &outState));
        };
        // Index matches aero::BlendingMode: Normal=0, Multiply=1, Screen=2, Additive=3
        if (!makeBlend(D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, blendStates_[0]) ||
            !makeBlend(D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, blendStates_[1]) ||
            !makeBlend(D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, blendStates_[2]) ||
            !makeBlend(D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, blendStates_[3])) {
            diagnostics_ = "Failed to create D3D11 blend states.";
            return false;
        }
        {
            D3D11_BLEND_DESC noCol{};
            noCol.RenderTarget[0].BlendEnable = FALSE;
            noCol.RenderTarget[0].RenderTargetWriteMask = 0u;
            if (FAILED(device_->CreateBlendState(&noCol, &blendNoColorWrite_))) {
                diagnostics_ = "Failed to create D3D11 no-color-write blend state.";
                return false;
            }
        }

        const float one = 1.0f;
        D3D11_BUFFER_DESC defClipDesc{};
        defClipDesc.ByteWidth = sizeof(float);
        defClipDesc.Usage = D3D11_USAGE_IMMUTABLE;
        defClipDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA defClipData{&one, 0u, 0u};
        if (FAILED(device_->CreateBuffer(&defClipDesc, &defClipData, &defaultClipWBuffer_))) {
            diagnostics_ = "Failed to create default D3D11 clipW buffer.";
            return false;
        }

        auto makeDynCb = [&](UINT bytes, ID3D11Buffer*& outCb) -> bool {
            D3D11_BUFFER_DESC cbd{};
            cbd.ByteWidth = bytes;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device_->CreateBuffer(&cbd, nullptr, &outCb));
        };
        if (!makeDynCb(sizeof(D3D11GlobalsCb), b0GlobalsCb_) ||
            !makeDynCb(sizeof(D3D11EffectParamsCb), b1EffectCb_) ||
            !makeDynCb(kMaxCustomShaderUserParamBytes, b1CustomCb_)) {
            diagnostics_ = "Failed to create D3D11 dynamic constant buffers.";
            return false;
        }

        D3D11_BUFFER_DESC bqDesc{};
        bqDesc.ByteWidth = static_cast<UINT>(4u * kVertexStrideBytes);
        bqDesc.Usage = D3D11_USAGE_DYNAMIC;
        bqDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bqDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&bqDesc, nullptr, &backdropQuadVb_))) {
            diagnostics_ = "Failed to create D3D11 backdrop quad vertex buffer.";
            return false;
        }

        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t quadCount) {
        if (quadCount <= quadIBCapacityQuads_ && quadIB_ != nullptr) {
            return true;
        }
        const std::size_t newQuads = std::max<std::size_t>(quadCount, std::max<std::size_t>(4096u, quadIBCapacityQuads_ * 2u));
        std::vector<std::uint32_t> indices(newQuads * 6u);
        for (std::size_t q = 0u; q < newQuads; ++q) {
            const std::uint32_t base = static_cast<std::uint32_t>(q * 4u);
            indices[q * 6u + 0u] = base + 0u;
            indices[q * 6u + 1u] = base + 1u;
            indices[q * 6u + 2u] = base + 2u;
            indices[q * 6u + 3u] = base + 0u;
            indices[q * 6u + 4u] = base + 2u;
            indices[q * 6u + 5u] = base + 3u;
        }
        D3D11_BUFFER_DESC ibDesc{};
        ibDesc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(std::uint32_t));
        ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
        ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA initData{indices.data(), 0u, 0u};
        ID3D11Buffer* newIb = nullptr;
        if (FAILED(device_->CreateBuffer(&ibDesc, &initData, &newIb)) || !newIb) {
            return false;
        }
        SafeRelease(quadIB_);
        quadIB_ = newIb;
        quadIBCapacityQuads_ = newQuads;
        cachedPass_.ib = nullptr;
        return true;
    }

    bool EnsureSlotVertexBufferLocked(RingSlotState& slot, std::size_t byteCapacity) {
        if (slot.vertexBuffer && slot.vertexBufferBytes >= byteCapacity) {
            return true;
        }
        const std::size_t newBytes = std::max(byteCapacity, std::max<std::size_t>(4096u, slot.vertexBufferBytes * 2u));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(newBytes);
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer* newBuf = nullptr;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &newBuf)) || !newBuf) {
            return false;
        }
        SafeRelease(slot.vertexBuffer);
        slot.vertexBuffer = newBuf;
        slot.vertexBufferBytes = newBytes;
        return true;
    }

    bool EnsureSlotClipWBufferLocked(RingSlotState& slot, std::size_t floatCapacity) {
        if (slot.clipWBuffer && slot.clipWBufferFloats >= floatCapacity) {
            return true;
        }
        const std::size_t newFloats = std::max(floatCapacity, std::max<std::size_t>(1024u, slot.clipWBufferFloats * 2u));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(newFloats * sizeof(float));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer* newBuf = nullptr;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &newBuf)) || !newBuf) {
            return false;
        }
        SafeRelease(slot.clipWBuffer);
        slot.clipWBuffer = newBuf;
        slot.clipWBufferFloats = newFloats;
        return true;
    }

    void UploadDynamicCbLocked(ID3D11DeviceContext* d3dCtx, ID3D11Buffer* cb, const void* data, std::size_t sizeBytes) const noexcept {
        if (!d3dCtx || !cb || !data || sizeBytes == 0u) return;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(d3dCtx->Map(cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
            std::memcpy(mapped.pData, data, sizeBytes);
            d3dCtx->Unmap(cb, 0u);
        }
    }

    TextureHandle CreateTextureLocked(const TextureDesc& desc, const void* initialData) {
        if (!device_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize ||
            !caps_.SupportsTextureFormat(desc.format)) {
            return TextureHandle::Invalid();
        }
        const DXGI_FORMAT texFmt = ToDxgiTypelessOrConcrete(desc.format);
        const bool isSrgb = desc.isSrgb || IsSrgbTextureFormat(desc.format);
        const DXGI_FORMAT unormFmt = ToDxgiViewFormat(desc.format, false);
        const DXGI_FORMAT srgbFmt = ToDxgiViewFormat(desc.format, true);
        if (texFmt == DXGI_FORMAT_UNKNOWN || unormFmt == DXGI_FORMAT_UNKNOWN) {
            return TextureHandle::Invalid();
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = desc.width;
        td.Height = desc.height;
        td.MipLevels = std::max<std::uint32_t>(1u, desc.mipLevels);
        td.ArraySize = 1u;
        td.Format = texFmt;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        std::vector<std::uint8_t> expandedR8;
        D3D11_SUBRESOURCE_DATA initData{};
        const D3D11_SUBRESOURCE_DATA* pInit = nullptr;
        bool hasMip0Init = false;
        if (initialData != nullptr) {
            if (desc.format == TextureFormat::R8_UNORM) {
                ExpandR8ToRgba8(
                    static_cast<const std::uint8_t*>(initialData),
                    static_cast<std::size_t>(desc.width) * desc.height,
                    expandedR8);
                initData.pSysMem = expandedR8.data();
                initData.SysMemPitch = desc.width * 4u;
            } else {
                const std::uint32_t blockExt = TextureFormatBlockExtent(desc.format);
                const std::uint32_t unitBytes = TextureFormatBytesPerPixelOrBlock(desc.format);
                const std::uint32_t blocksX = 1u + (desc.width - 1u) / blockExt;
                initData.pSysMem = initialData;
                initData.SysMemPitch = blocksX * unitBytes;
            }
            hasMip0Init = true;
            if (td.MipLevels == 1u) {
                pInit = &initData;
            }
        }

        ID3D11Texture2D* tex2D = nullptr;
        if (FAILED(device_->CreateTexture2D(&td, pInit, &tex2D)) || !tex2D) {
            return TextureHandle::Invalid();
        }
        if (hasMip0Init && td.MipLevels > 1u && ctx_ != nullptr) {
            ctx_->UpdateSubresource(tex2D, 0u, nullptr, initData.pSysMem, initData.SysMemPitch, 0u);
        }

        auto makeSrv = [&](DXGI_FORMAT vf) -> ID3D11ShaderResourceView* {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = vf;
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MostDetailedMip = 0u;
            sd.Texture2D.MipLevels = td.MipLevels;
            ID3D11ShaderResourceView* srv = nullptr;
            if (FAILED(device_->CreateShaderResourceView(tex2D, &sd, &srv))) {
                return nullptr;
            }
            return srv;
        };

        ID3D11ShaderResourceView* srvUnorm = makeSrv(unormFmt);
        ID3D11ShaderResourceView* srvSrgb = (srgbFmt != unormFmt) ? makeSrv(srgbFmt) : nullptr;
        if (!srvUnorm && !srvSrgb) {
            SafeRelease(tex2D);
            return TextureHandle::Invalid();
        }

        TextureSlot& slot = AllocTextureSlotLocked();
        slot.width = desc.width;
        slot.height = desc.height;
        slot.format = desc.format;
        slot.dxgiFormat = isSrgb ? srgbFmt : unormFmt;
        slot.sampler = desc.sampler;
        slot.isSrgb = isSrgb;
        slot.tex2D = tex2D;
        slot.srvUnorm = srvUnorm ? srvUnorm : srvSrgb;
        slot.srvSrgb = srvSrgb ? srvSrgb : srvUnorm;
        if (slot.srvSrgb == slot.srvUnorm && slot.srvUnorm != nullptr) {
            slot.srvUnorm->AddRef();
        }
        return TextureHandle{slot.handleId};
    }

    ID3D11SamplerState* GetOrCreateSamplerLocked(const SamplerDesc& desc) {
        const std::uint32_t key = SamplerKey(desc);
        for (const CachedSampler& cs : samplers_) {
            if (cs.key == key) {
                return cs.sampler;
            }
        }
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = ToD3D11Filter(desc.minFilter, desc.magFilter);
        sd.AddressU = ToD3D11Address(desc.addressU);
        sd.AddressV = ToD3D11Address(desc.addressV);
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1u;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11SamplerState* samp = nullptr;
        if (FAILED(device_->CreateSamplerState(&sd, &samp)) || !samp) {
            return nullptr;
        }
        samplers_.push_back(CachedSampler{key, samp});
        return samp;
    }

    void ResolveSrvAndSamplerLocked(
        TextureHandle handle,
        bool preferSrgbForUberImage,
        ID3D11ShaderResourceView*& outSrv,
        ID3D11SamplerState*& outSampler) {
        const TextureSlot* slot = FindTextureLocked(handle);
        if (!slot) {
            slot = FindTextureLocked(fallbackWhiteTex_);
        }
        if (!slot) {
            outSrv = nullptr;
            outSampler = nullptr;
            return;
        }
        const bool formatAllowsSrgb =
            slot->format != TextureFormat::R8_UNORM &&
            slot->format != TextureFormat::BC4_UNORM &&
            slot->format != TextureFormat::BC5_UNORM &&
            slot->format != TextureFormat::RGBA16F &&
            slot->format != TextureFormat::RGB10A2_UNORM &&
            slot->format != TextureFormat::BC6H_UF16;
        const bool useSrgb = !slot->isRenderTarget && formatAllowsSrgb && (slot->isSrgb || preferSrgbForUberImage);
        outSrv = (useSrgb && slot->srvSrgb) ? slot->srvSrgb : slot->srvUnorm;
        outSampler = GetOrCreateSamplerLocked(slot->sampler);
    }

    TextureSlot& AllocTextureSlotLocked() {
        for (TextureSlot& s : textures_) {
            if (!s.alive) {
                s = TextureSlot{};
                s.alive = true;
                s.handleId = nextHandleId_++;
                return s;
            }
        }
        textures_.emplace_back();
        TextureSlot& s = textures_.back();
        s.alive = true;
        s.handleId = nextHandleId_++;
        return s;
    }

    RenderTargetSlot& AllocRenderTargetSlotLocked() {
        for (RenderTargetSlot& r : renderTargets_) {
            if (!r.alive) {
                r = RenderTargetSlot{};
                r.alive = true;
                r.handleId = nextHandleId_++;
                return r;
            }
        }
        renderTargets_.emplace_back();
        RenderTargetSlot& r = renderTargets_.back();
        r.alive = true;
        r.handleId = nextHandleId_++;
        return r;
    }

    CustomShaderSlot& AllocCustomShaderSlotLocked() {
        for (CustomShaderSlot& c : customShaders_) {
            if (!c.alive) {
                c = CustomShaderSlot{};
                c.alive = true;
                c.handleId = nextHandleId_++;
                return c;
            }
        }
        customShaders_.emplace_back();
        CustomShaderSlot& c = customShaders_.back();
        c.alive = true;
        c.handleId = nextHandleId_++;
        return c;
    }

    TextureSlot* FindTextureLocked(TextureHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        for (TextureSlot& s : textures_) {
            if (s.alive && s.handleId == h.id) return &s;
        }
        return nullptr;
    }

    const TextureSlot* FindTextureLocked(TextureHandle h) const noexcept {
        if (!h.IsValid()) return nullptr;
        for (const TextureSlot& s : textures_) {
            if (s.alive && s.handleId == h.id) return &s;
        }
        return nullptr;
    }

    RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        for (RenderTargetSlot& r : renderTargets_) {
            if (r.alive && r.handleId == h.id) return &r;
        }
        return nullptr;
    }

    const RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) const noexcept {
        if (!h.IsValid()) return nullptr;
        for (const RenderTargetSlot& r : renderTargets_) {
            if (r.alive && r.handleId == h.id) return &r;
        }
        return nullptr;
    }

    CustomShaderSlot* FindCustomShaderLocked(CustomShaderHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        for (CustomShaderSlot& c : customShaders_) {
            if (c.alive && c.handleId == h.id) return &c;
        }
        return nullptr;
    }

    void ReleaseTextureSlotLocked(TextureSlot& slot) noexcept {
        InvalidatePassStateCacheLocked();
        SafeRelease(slot.srvUnorm);
        SafeRelease(slot.srvSrgb);
        SafeRelease(slot.tex2D);
        slot.alive = false;
    }

    void ShutdownLocked() noexcept {
        InvalidatePassStateCacheLocked();
        for (RenderTargetSlot& rt : renderTargets_) {
            if (rt.alive) {
                SafeRelease(rt.rtv);
                SafeRelease(rt.tex2D);
                rt.alive = false;
            }
        }
        renderTargets_.clear();

        for (TextureSlot& ts : textures_) {
            if (ts.alive) {
                ReleaseTextureSlotLocked(ts);
            }
        }
        textures_.clear();
        fallbackWhiteTex_ = TextureHandle::Invalid();

        for (CustomShaderSlot& cs : customShaders_) {
            if (cs.alive) {
                SafeRelease(cs.vs);
                SafeRelease(cs.ps);
                cs.alive = false;
            }
        }
        customShaders_.clear();

        for (CachedSampler& s : samplers_) {
            SafeRelease(s.sampler);
        }
        samplers_.clear();

        for (RingSlotState& slot : ringSlots_) {
            if (slot.mappedVertBuffer && ctx_) {
                ctx_->Unmap(slot.mappedVertBuffer, 0u);
                slot.mappedVertBuffer = nullptr;
            }
            if (slot.mappedClipWBuffer && ctx_) {
                ctx_->Unmap(slot.mappedClipWBuffer, 0u);
                slot.mappedClipWBuffer = nullptr;
            }
            if (slot.mappedDynIdxBuffer && ctx_) {
                ctx_->Unmap(slot.mappedDynIdxBuffer, 0u);
                slot.mappedDynIdxBuffer = nullptr;
            }
            for (RetiredBufferSlice& rs : slot.retiredVertSlices) {
                SafeRelease(rs.buffer);
            }
            for (RetiredBufferSlice& rs : slot.retiredClipWSlices) {
                SafeRelease(rs.buffer);
            }
            SafeRelease(slot.vertexBuffer);
            SafeRelease(slot.clipWBuffer);
            SafeRelease(slot.dynIdxBuffer);
            slot = RingSlotState{};
        }

        for (SavedD3D11State& saved : offscreenPassStack_) {
            ReleaseSavedD3D11State(saved);
        }
        offscreenPassStack_.clear();

        SafeRelease(quadIB_);
        quadIBCapacityQuads_ = 0u;
        SafeRelease(backdropQuadVb_);
        SafeRelease(defaultClipWBuffer_);
        SafeRelease(b0GlobalsCb_);
        SafeRelease(b1EffectCb_);
        SafeRelease(b1CustomCb_);

        for (ID3D11BlendState*& bs : blendStates_) {
            SafeRelease(bs);
        }
        SafeRelease(blendNoColorWrite_);
        for (auto& kv : dsStencilCache_) {
            SafeRelease(kv.second);
        }
        dsStencilCache_.clear();
        SafeRelease(dsDisabled_);
        SafeRelease(rsNoScissor_);
        SafeRelease(rsScissor_);

        SafeRelease(inputLayout_);
        SafeRelease(uberVs_);
        SafeRelease(uberPs_);
        SafeRelease(effectVs_);
        SafeRelease(effectPs_);
        SafeRelease(plasmaVs_);
        SafeRelease(plasmaPs_);

        SafeRelease(infoQueue_);
        SafeRelease(ctx_);
        SafeRelease(device_);

        if (d3d11Module_) {
            FreeLibrary(d3d11Module_);
            d3d11Module_ = nullptr;
        }

        hasDebugLayer_ = false;
        singleThreaded_ = false;
        initialized_ = false;
        activeSlot_ = 0u;
        drawBatchCount_ = 0u;
        stateRestoreCount_ = 0u;
    }

    mutable std::mutex mutex_;
    D3D11RenderDeviceConfig config_{};
    DeviceCaps caps_{};
    bool initialized_ = false;
    bool saveAndRestoreState_ = true;
    bool singleThreaded_ = false;
    bool hasDebugLayer_ = false;
    mutable CachedD3D11PassState cachedPass_{};
    std::string diagnostics_;

    HMODULE d3d11Module_ = nullptr;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11InfoQueue* infoQueue_ = nullptr;
    D3D_FEATURE_LEVEL featureLevel_ = D3D_FEATURE_LEVEL_11_0;

    ID3D11InputLayout* inputLayout_ = nullptr;
    ID3D11VertexShader* uberVs_ = nullptr;
    ID3D11PixelShader* uberPs_ = nullptr;
    ID3D11VertexShader* effectVs_ = nullptr;
    ID3D11PixelShader* effectPs_ = nullptr;
    ID3D11VertexShader* plasmaVs_ = nullptr;
    ID3D11PixelShader* plasmaPs_ = nullptr;

    ID3D11DepthStencilState* ResolveDepthStencilStateLocked(
        StencilBatchMode mode,
        std::uint8_t rawClipMask,
        UINT& outStencilRef) {
        outStencilRef = 0u;
        if (mode == StencilBatchMode::None) {
            return dsDisabled_;
        }
        constexpr UINT8 kWindMask = 0x1Fu;
        const UINT8 clipMask = static_cast<UINT8>(rawClipMask & 0xE0u);
        switch (mode) {
            case StencilBatchMode::FillNonZero:
            case StencilBatchMode::FillEvenOdd:
            case StencilBatchMode::PromoteWindingToClip:
            case StencilBatchMode::TestClipOnly:
                outStencilRef = static_cast<UINT>(clipMask);
                break;
            default:
                outStencilRef = 0u;
                break;
        }
        const std::uint16_t key = static_cast<std::uint16_t>((static_cast<std::uint16_t>(mode) << 8u) | clipMask);
        if (auto it = dsStencilCache_.find(key); it != dsStencilCache_.end() && it->second != nullptr) {
            return it->second;
        }
        D3D11_DEPTH_STENCIL_DESC d{};
        d.DepthEnable = FALSE;
        d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        d.StencilEnable = TRUE;
        d.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
        d.BackFace = d.FrontFace;

        switch (mode) {
            case StencilBatchMode::FillNonZero:
                d.StencilReadMask = clipMask;
                d.StencilWriteMask = kWindMask;
                d.FrontFace.StencilFunc = (clipMask != 0u) ? D3D11_COMPARISON_EQUAL : D3D11_COMPARISON_ALWAYS;
                d.BackFace.StencilFunc = d.FrontFace.StencilFunc;
                d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_INCR;
                d.BackFace.StencilPassOp = D3D11_STENCIL_OP_DECR;
                break;
            case StencilBatchMode::FillEvenOdd:
                d.StencilReadMask = clipMask;
                d.StencilWriteMask = 0x01u;
                d.FrontFace.StencilFunc = (clipMask != 0u) ? D3D11_COMPARISON_EQUAL : D3D11_COMPARISON_ALWAYS;
                d.BackFace.StencilFunc = d.FrontFace.StencilFunc;
                d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_INVERT;
                d.BackFace.StencilPassOp = D3D11_STENCIL_OP_INVERT;
                break;
            case StencilBatchMode::CoverAndZeroWinding:
                d.StencilReadMask = kWindMask;
                d.StencilWriteMask = kWindMask;
                d.FrontFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;
                d.BackFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;
                d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_ZERO;
                d.BackFace.StencilPassOp = D3D11_STENCIL_OP_ZERO;
                break;
            case StencilBatchMode::PromoteWindingToClip:
                d.StencilReadMask = kWindMask;
                d.StencilWriteMask = static_cast<UINT8>(clipMask | kWindMask);
                d.FrontFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;
                d.BackFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;
                d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
                d.BackFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
                break;
            case StencilBatchMode::ClearClipBit:
                d.StencilReadMask = 0x00u;
                d.StencilWriteMask = clipMask;
                d.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
                d.BackFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
                d.FrontFace.StencilFailOp = D3D11_STENCIL_OP_ZERO;
                d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_ZERO;
                d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_ZERO;
                d.BackFace = d.FrontFace;
                break;
            case StencilBatchMode::TestClipOnly:
                d.StencilReadMask = clipMask;
                d.StencilWriteMask = 0x00u;
                d.FrontFace.StencilFunc = D3D11_COMPARISON_EQUAL;
                d.BackFace.StencilFunc = D3D11_COMPARISON_EQUAL;
                break;
            case StencilBatchMode::None:
            default:
                return dsDisabled_;
        }

        ID3D11DepthStencilState* created = nullptr;
        if (SUCCEEDED(device_->CreateDepthStencilState(&d, &created)) && created != nullptr) {
            dsStencilCache_[key] = created;
            return created;
        }
        return dsDisabled_;
    }

    ID3D11RasterizerState* rsNoScissor_ = nullptr;
    ID3D11RasterizerState* rsScissor_ = nullptr;
    ID3D11DepthStencilState* dsDisabled_ = nullptr;
    std::unordered_map<std::uint16_t, ID3D11DepthStencilState*> dsStencilCache_;
    ID3D11BlendState* blendStates_[4]{};
    ID3D11BlendState* blendNoColorWrite_ = nullptr;

    ID3D11Buffer* defaultClipWBuffer_ = nullptr;
    ID3D11Buffer* backdropQuadVb_ = nullptr;
    ID3D11Buffer* quadIB_ = nullptr;
    std::size_t quadIBCapacityQuads_ = 0u;
    ID3D11Buffer* b0GlobalsCb_ = nullptr;
    ID3D11Buffer* b1EffectCb_ = nullptr;
    ID3D11Buffer* b1CustomCb_ = nullptr;

    std::array<RingSlotState, kFrameSlotCount> ringSlots_{};
    std::uint32_t activeSlot_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::uint64_t nextHandleId_ = 1u;
    std::size_t drawBatchCount_ = 0u;
    std::size_t stateRestoreCount_ = 0u;

    std::vector<SavedD3D11State> offscreenPassStack_;
    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    std::vector<CachedSampler> samplers_;
    TextureHandle fallbackWhiteTex_{};
};

#else

class D3D11RhiDeviceImpl final {
public:
    bool Initialize(const D3D11RenderDeviceConfig&) {
        diagnostics_ = "D3D11RenderDevice is only supported on Windows.";
        return false;
    }
    void Shutdown() noexcept {}
    [[nodiscard]] bool IsInitialized() const noexcept { return false; }
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept { return caps_; }
    void BeginFrame(std::uint64_t, std::uint32_t) {}
    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept { return 0u; }
    void* MapVertices(std::size_t, std::size_t& outOffset) { outOffset = 0u; return nullptr; }
    void UnmapVertices() {}
    float* MapClipW(std::size_t, std::size_t& outOffset) { outOffset = 0u; return nullptr; }
    void UnmapClipW() {}
    std::uint16_t* MapDynamicIndices(std::size_t, std::size_t& outOffset) { outOffset = 0u; return nullptr; }
    void UnmapDynamicIndices() {}
    void EndFrame() {}
    TextureHandle CreateTexture(const TextureDesc&, const void*) { return TextureHandle::Invalid(); }
    void UpdateTextureRegion(TextureHandle, const RectU32&, const void*, std::uint32_t) {}
    TextureHandle WrapExternalTexture(const NativeTextureHandle&) { return TextureHandle::Invalid(); }
    void DestroyTexture(TextureHandle) noexcept {}
    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc&) { return RenderTargetHandle::Invalid(); }
    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle) const noexcept { return TextureHandle::Invalid(); }
    void DestroyRenderTarget(RenderTargetHandle) noexcept {}
    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage&) { return CustomShaderHandle::Invalid(); }
    void UnregisterCustomShader(CustomShaderHandle) noexcept {}
    void BeginOffscreenPass(const NativeCommandContext&, RenderTargetHandle, const ClearDesc&) {}
    void EndOffscreenPass(const NativeCommandContext&, RenderTargetHandle) {}
    void CopyBackdropRegion(const NativeCommandContext&, TextureHandle, const RectU32&, RenderTargetHandle) {}
    void DrawBatch(const NativeCommandContext&, const RenderBatchCommand&) {}
    void SetSaveAndRestoreState(bool) noexcept {}
    [[nodiscard]] bool SaveAndRestoreState() const noexcept { return false; }
    [[nodiscard]] bool ReadbackRenderTargetRgba8(RenderTargetHandle, std::uint32_t, std::uint32_t, std::vector<std::uint8_t>&) const { return false; }
    [[nodiscard]] ID3D11ShaderResourceView* RenderTargetD3D11Srv(RenderTargetHandle) const noexcept { return nullptr; }
    [[nodiscard]] ID3D11Device* D3DDevice() const noexcept { return nullptr; }
    [[nodiscard]] ID3D11DeviceContext* ImmediateContext() const noexcept { return nullptr; }
    [[nodiscard]] ID3D11InputLayout* InputLayoutHandle() const noexcept { return nullptr; }
    [[nodiscard]] ID3D11VertexShader* UberVertexShaderHandle() const noexcept { return nullptr; }
    [[nodiscard]] ID3D11PixelShader* UberPixelShaderHandle() const noexcept { return nullptr; }
    [[nodiscard]] ID3D11Buffer* RingVertexBufferHandle(std::uint32_t) const noexcept { return nullptr; }
    [[nodiscard]] ID3D11Buffer* RingClipWBufferHandle(std::uint32_t) const noexcept { return nullptr; }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return 0u; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return 0u; }
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept { return 0u; }
    [[nodiscard]] bool HasDebugLayer() const noexcept { return false; }
    [[nodiscard]] std::size_t DebugMessageCount() const noexcept { return 0u; }
private:
    DeviceCaps caps_{};
    std::string diagnostics_;
};

#endif

} // namespace rhi::detail

D3D11RenderDevice::D3D11RenderDevice()
    : impl_(std::make_unique<rhi::detail::D3D11RhiDeviceImpl>()) {}

D3D11RenderDevice::~D3D11RenderDevice() = default;

bool D3D11RenderDevice::Initialize(const D3D11RenderDeviceConfig& config) {
    return impl_->Initialize(config);
}
void D3D11RenderDevice::Shutdown() noexcept { impl_->Shutdown(); }
bool D3D11RenderDevice::IsInitialized() const noexcept { return impl_->IsInitialized(); }
std::string_view D3D11RenderDevice::LastDiagnostics() const noexcept { return impl_->LastDiagnostics(); }
const DeviceCaps& D3D11RenderDevice::Caps() const noexcept { return impl_->Caps(); }

void D3D11RenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}
std::uint64_t D3D11RenderDevice::BeginFrameGeneration() const noexcept {
    return impl_->BeginFrameGeneration();
}
void* D3D11RenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}
void D3D11RenderDevice::UnmapVertices() { impl_->UnmapVertices(); }
float* D3D11RenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}
void D3D11RenderDevice::UnmapClipW() { impl_->UnmapClipW(); }
std::uint16_t* D3D11RenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}
void D3D11RenderDevice::UnmapDynamicIndices() { impl_->UnmapDynamicIndices(); }
void D3D11RenderDevice::EndFrame() { impl_->EndFrame(); }

TextureHandle D3D11RenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}
void D3D11RenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}
TextureHandle D3D11RenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}
void D3D11RenderDevice::DestroyTexture(TextureHandle tex) noexcept {
    impl_->DestroyTexture(tex);
}

RenderTargetHandle D3D11RenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}
TextureHandle D3D11RenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}
void D3D11RenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept {
    impl_->DestroyRenderTarget(rt);
}

CustomShaderHandle D3D11RenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}
void D3D11RenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}

void D3D11RenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}
void D3D11RenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}
void D3D11RenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}

void D3D11RenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}

void D3D11RenderDevice::SetSaveAndRestoreState(bool enabled) noexcept {
    impl_->SetSaveAndRestoreState(enabled);
}
bool D3D11RenderDevice::SaveAndRestoreState() const noexcept {
    return impl_->SaveAndRestoreState();
}

bool D3D11RenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}

ID3D11Device* D3D11RenderDevice::D3DDevice() const noexcept { return impl_->D3DDevice(); }
ID3D11DeviceContext* D3D11RenderDevice::ImmediateContext() const noexcept { return impl_->ImmediateContext(); }
ID3D11ShaderResourceView* D3D11RenderDevice::RenderTargetD3D11Srv(RenderTargetHandle rt) const noexcept {
    return impl_->RenderTargetD3D11Srv(rt);
}
ID3D11InputLayout* D3D11RenderDevice::InputLayoutHandle() const noexcept { return impl_->InputLayoutHandle(); }
ID3D11VertexShader* D3D11RenderDevice::UberVertexShaderHandle() const noexcept { return impl_->UberVertexShaderHandle(); }
ID3D11PixelShader* D3D11RenderDevice::UberPixelShaderHandle() const noexcept { return impl_->UberPixelShaderHandle(); }
ID3D11Buffer* D3D11RenderDevice::RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingVertexBufferHandle(slotIndex);
}
ID3D11Buffer* D3D11RenderDevice::RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingClipWBufferHandle(slotIndex);
}
std::uint32_t D3D11RenderDevice::ActiveFrameSlot() const noexcept { return impl_->ActiveFrameSlot(); }
std::size_t D3D11RenderDevice::DrawBatchCount() const noexcept { return impl_->DrawBatchCount(); }
std::size_t D3D11RenderDevice::StateRestoreCount() const noexcept { return impl_->StateRestoreCount(); }
bool D3D11RenderDevice::HasDebugLayer() const noexcept { return impl_->HasDebugLayer(); }
std::size_t D3D11RenderDevice::DebugMessageCount() const noexcept { return impl_->DebugMessageCount(); }

} // namespace aero
