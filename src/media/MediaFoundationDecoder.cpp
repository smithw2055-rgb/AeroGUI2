#include "MediaFoundationDecoder.hpp"

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmsystem.h>
#include <shlwapi.h>
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#include <emmintrin.h>
#define AERO_MEDIA_HAS_SSE2 1
#else
#define AERO_MEDIA_HAS_SSE2 0
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace aero::media {
namespace {

std::mutex gMfMutex;
int gMfRefCount = 0;

bool AcquireMf() noexcept {
    std::lock_guard<std::mutex> lock(gMfMutex);
    if (gMfRefCount == 0) {
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)hrCom;
        if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
            return false;
        }
    }
    ++gMfRefCount;
    return true;
}

void ReleaseMf() noexcept {
    std::lock_guard<std::mutex> lock(gMfMutex);
    if (gMfRefCount > 0) {
        --gMfRefCount;
        if (gMfRefCount == 0) {
            (void)MFShutdown();
        }
    }
}

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string HrToString(const char* stage, HRESULT hr) {
    char buf[128]{};
    std::snprintf(buf, sizeof(buf), "%s (0x%08lX)", stage, static_cast<unsigned long>(hr));
    return std::string(buf);
}

inline std::uint8_t ClampByte(int v) noexcept {
    return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void ComputeScaledSize(
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t maxW,
    std::uint32_t maxH,
    std::uint32_t& outW,
    std::uint32_t& outH) noexcept {
    if (srcW == 0u || srcH == 0u) {
        outW = 0u;
        outH = 0u;
        return;
    }
    if (maxW == 0u || maxH == 0u || (srcW <= maxW && srcH <= maxH)) {
        outW = srcW;
        outH = srcH;
        return;
    }
    const double sx = static_cast<double>(maxW) / static_cast<double>(srcW);
    const double sy = static_cast<double>(maxH) / static_cast<double>(srcH);
    const double s = std::min(sx, sy);
    outW = std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(srcW) * s)));
    outH = std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(srcH) * s)));
}

void ConvertBgraRowToRgba(const std::uint8_t* src, std::uint8_t* dst, std::uint32_t count) noexcept {
    std::uint32_t x = 0u;
#if AERO_MEDIA_HAS_SSE2
    const __m128i kMaskRB = _mm_set1_epi32(static_cast<int>(0x00FF00FFu));
    const __m128i kMaskG = _mm_set1_epi32(static_cast<int>(0x0000FF00u));
    const __m128i kMaskA = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    for (; x + 4u <= count; x += 4u) {
        const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x * 4u));
        const __m128i rb = _mm_and_si128(px, kMaskRB);
        const __m128i swappedRB = _mm_or_si128(_mm_slli_epi32(rb, 16), _mm_srli_epi32(rb, 16));
        const __m128i g = _mm_and_si128(px, kMaskG);
        const __m128i out = _mm_or_si128(_mm_or_si128(swappedRB, g), kMaskA);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + x * 4u), out);
    }
#endif
    for (; x < count; ++x) {
        dst[x * 4u + 0u] = src[x * 4u + 2u];
        dst[x * 4u + 1u] = src[x * 4u + 1u];
        dst[x * 4u + 2u] = src[x * 4u + 0u];
        dst[x * 4u + 3u] = 255u;
    }
}

void ConvertRgb32ToRgbaScaled(
    const std::uint8_t* src,
    int stride,
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t dstW,
    std::uint32_t dstH,
    std::vector<std::uint8_t>& dst,
    std::vector<std::uint32_t>& xLut) {
    dst.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u);
    const bool bottomUp = stride < 0;
    const std::size_t absStride = static_cast<std::size_t>(bottomUp ? -stride : stride);

    if (dstW == srcW && dstH == srcH) {
        for (std::uint32_t y = 0; y < dstH; ++y) {
            const std::uint32_t sy = bottomUp ? (srcH - 1u - y) : y;
            const std::uint8_t* sRow = src + static_cast<std::size_t>(sy) * absStride;
            std::uint8_t* dRow = dst.data() + static_cast<std::size_t>(y) * dstW * 4u;
            ConvertBgraRowToRgba(sRow, dRow, dstW);
        }
        return;
    }

    xLut.resize(dstW);
    for (std::uint32_t x = 0; x < dstW; ++x) {
        xLut[x] = (static_cast<std::uint64_t>(x) * srcW) / dstW;
    }
    for (std::uint32_t y = 0; y < dstH; ++y) {
        const std::uint32_t syRaw = static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * srcH) / dstH);
        const std::uint32_t sy = bottomUp ? (srcH - 1u - syRaw) : syRaw;
        const std::uint8_t* sRow = src + static_cast<std::size_t>(sy) * absStride;
        std::uint8_t* dRow = dst.data() + static_cast<std::size_t>(y) * dstW * 4u;
        for (std::uint32_t x = 0; x < dstW; ++x) {
            const std::size_t si = static_cast<std::size_t>(xLut[x]) * 4u;
            dRow[x * 4u + 0u] = sRow[si + 2u];
            dRow[x * 4u + 1u] = sRow[si + 1u];
            dRow[x * 4u + 2u] = sRow[si + 0u];
            dRow[x * 4u + 3u] = 255u;
        }
    }
}

#if AERO_MEDIA_HAS_SSE2
// Pure SSE2 BT.709 fixed-point conversion for 4 pixels (exact match to scalar math).
inline void Store4YuvToRgbaSse2(
    std::uint8_t* dst,
    const __m128i yVec, // 4 x int32 (clamped >= 0)
    const __m128i uVec, // 4 x int32 (centered at 0)
    const __m128i vVec) noexcept {
    // Pack into 16-bit pairs for _mm_madd_epi16 -> exact 32-bit products with zero overflow.
    const __m128i y16 = _mm_packs_epi32(yVec, yVec);
    const __m128i u16 = _mm_packs_epi32(uVec, uVec);
    const __m128i v16 = _mm_packs_epi32(vVec, vVec);

    const __m128i kBias = _mm_set1_epi32(128);
    const __m128i kCoeffR = _mm_set1_epi32(static_cast<int>((459u << 16) | 298u));
    const __m128i kCoeffG_yu = _mm_set1_epi32(static_cast<int>((static_cast<std::uint16_t>(-55) << 16) | 298u));
    const __m128i kCoeffG_v = _mm_set1_epi32(static_cast<int>(-136));
    const __m128i kCoeffB = _mm_set1_epi32(static_cast<int>((541u << 16) | 298u));

    const __m128i yv = _mm_unpacklo_epi16(y16, v16);
    const __m128i yu = _mm_unpacklo_epi16(y16, u16);

    const __m128i r32 = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yv, kCoeffR), kBias), 8);
    const __m128i g32 = _mm_srai_epi32(
        _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(yu, kCoeffG_yu), _mm_madd_epi16(_mm_unpacklo_epi16(v16, _mm_setzero_si128()), kCoeffG_v)), kBias),
        8);
    const __m128i b32 = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yu, kCoeffB), kBias), 8);

    const __m128i r8 = _mm_packus_epi16(_mm_packs_epi32(r32, r32), _mm_setzero_si128());
    const __m128i g8 = _mm_packus_epi16(_mm_packs_epi32(g32, g32), _mm_setzero_si128());
    const __m128i b8 = _mm_packus_epi16(_mm_packs_epi32(b32, b32), _mm_setzero_si128());
    const __m128i a8 = _mm_set1_epi8(static_cast<char>(0xFF));

    const __m128i rg = _mm_unpacklo_epi8(r8, g8);
    const __m128i ba = _mm_unpacklo_epi8(b8, a8);
    const __m128i rgba = _mm_unpacklo_epi16(rg, ba);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), rgba);
}
#endif

enum class VideoPixelKind : std::uint8_t {
    Unknown = 0,
    Rgb32 = 1,
    Nv12 = 2,
    Iyuv = 3,
};

bool IsRgbDxgiFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return true;
    default:
        return false;
    }
}

void ConvertNv12PlanesToRgbaScaled(
    const std::uint8_t* yPlane,
    std::ptrdiff_t yPitch,
    const std::uint8_t* uvPlane,
    std::ptrdiff_t uvPitch,
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t dstW,
    std::uint32_t dstH,
    std::vector<std::uint8_t>& dst,
    std::vector<std::uint32_t>& xLut) {
    if (!yPlane || !uvPlane || srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) {
        return;
    }
    dst.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u);
    const bool sameSize = (dstW == srcW && dstH == srcH);
    if (!sameSize) {
        xLut.resize(dstW);
        for (std::uint32_t x = 0; x < dstW; ++x) {
            xLut[x] = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * srcW) / dstW);
        }
    }
#if AERO_MEDIA_HAS_SSE2
    const __m128i kYSub = _mm_set1_epi32(16);
    const __m128i kUvSub = _mm_set1_epi32(128);
#endif
    for (std::uint32_t y = 0; y < dstH; ++y) {
        const std::uint32_t sy = sameSize ? y : static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * srcH) / dstH);
        const std::uint8_t* yRow = yPlane + static_cast<std::ptrdiff_t>(sy) * yPitch;
        const std::uint8_t* uvRow = uvPlane + static_cast<std::ptrdiff_t>(sy >> 1u) * uvPitch;
        std::uint8_t* dRow = dst.data() + static_cast<std::size_t>(y) * dstW * 4u;
        std::uint32_t x = 0u;
#if AERO_MEDIA_HAS_SSE2
        if (sameSize) {
            for (; x + 4u <= dstW; x += 4u) {
                const __m128i yRaw = _mm_sub_epi32(
                    _mm_setr_epi32(yRow[x], yRow[x + 1u], yRow[x + 2u], yRow[x + 3u]),
                    kYSub);
                const __m128i yVec = _mm_andnot_si128(_mm_srai_epi32(yRaw, 31), yRaw);
                const std::uint32_t uv0 = x & ~1u;
                const std::uint32_t uv1 = (x + 2u) & ~1u;
                const __m128i uVec = _mm_sub_epi32(
                    _mm_setr_epi32(uvRow[uv0], uvRow[uv0], uvRow[uv1], uvRow[uv1]),
                    kUvSub);
                const __m128i vVec = _mm_sub_epi32(
                    _mm_setr_epi32(uvRow[uv0 + 1u], uvRow[uv0 + 1u], uvRow[uv1 + 1u], uvRow[uv1 + 1u]),
                    kUvSub);
                Store4YuvToRgbaSse2(dRow + x * 4u, yVec, uVec, vVec);
            }
        } else {
            for (; x + 4u <= dstW; x += 4u) {
                const std::uint32_t sx0 = xLut[x];
                const std::uint32_t sx1 = xLut[x + 1u];
                const std::uint32_t sx2 = xLut[x + 2u];
                const std::uint32_t sx3 = xLut[x + 3u];
                const std::uint32_t uv0 = sx0 & ~1u;
                const std::uint32_t uv1 = sx1 & ~1u;
                const std::uint32_t uv2 = sx2 & ~1u;
                const std::uint32_t uv3 = sx3 & ~1u;
                const __m128i yRaw = _mm_sub_epi32(
                    _mm_setr_epi32(yRow[sx0], yRow[sx1], yRow[sx2], yRow[sx3]),
                    kYSub);
                const __m128i yVec = _mm_andnot_si128(_mm_srai_epi32(yRaw, 31), yRaw);
                const __m128i uVec = _mm_sub_epi32(
                    _mm_setr_epi32(uvRow[uv0], uvRow[uv1], uvRow[uv2], uvRow[uv3]),
                    kUvSub);
                const __m128i vVec = _mm_sub_epi32(
                    _mm_setr_epi32(uvRow[uv0 + 1u], uvRow[uv1 + 1u], uvRow[uv2 + 1u], uvRow[uv3 + 1u]),
                    kUvSub);
                Store4YuvToRgbaSse2(dRow + x * 4u, yVec, uVec, vVec);
            }
        }
#endif
        for (; x < dstW; ++x) {
            const std::uint32_t sx = sameSize ? x : xLut[x];
            const int yy = static_cast<int>(yRow[sx]) - 16;
            const std::uint32_t uvIdx = (sx & ~1u);
            const int u = static_cast<int>(uvRow[uvIdx]) - 128;
            const int v = static_cast<int>(uvRow[uvIdx + 1u]) - 128;
            const int c = yy < 0 ? 0 : yy;
            dRow[x * 4u + 0u] = ClampByte((298 * c + 459 * v + 128) >> 8);
            dRow[x * 4u + 1u] = ClampByte((298 * c - 55 * u - 136 * v + 128) >> 8);
            dRow[x * 4u + 2u] = ClampByte((298 * c + 541 * u + 128) >> 8);
            dRow[x * 4u + 3u] = 255u;
        }
    }
}

void ConvertNv12ToRgbaScaled(
    const std::uint8_t* src,
    std::size_t srcSize,
    int stride,
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t planeHeight,
    std::uint32_t dstW,
    std::uint32_t dstH,
    std::vector<std::uint8_t>& dst,
    std::vector<std::uint32_t>& xLut) {
    const std::uint32_t absStride = static_cast<std::uint32_t>(stride < 0 ? -stride : stride);
    if (absStride < srcW || srcSize < static_cast<std::size_t>(absStride) * planeHeight) {
        return;
    }
    const std::uint8_t* yPlane = src;
    const std::uint8_t* uvPlane = src + static_cast<std::size_t>(absStride) * planeHeight;
    const std::size_t uvAvail = srcSize - static_cast<std::size_t>(absStride) * planeHeight;
    if (uvAvail < static_cast<std::size_t>(absStride) * (srcH / 2u)) {
        return;
    }
    ConvertNv12PlanesToRgbaScaled(yPlane, absStride, uvPlane, absStride, srcW, srcH, dstW, dstH, dst, xLut);
}

void ConvertIyuvPlanesToRgbaScaled(
    const std::uint8_t* yPlane,
    std::ptrdiff_t yPitch,
    const std::uint8_t* uPlane,
    std::ptrdiff_t uPitch,
    const std::uint8_t* vPlane,
    std::ptrdiff_t vPitch,
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t dstW,
    std::uint32_t dstH,
    std::vector<std::uint8_t>& dst,
    std::vector<std::uint32_t>& xLut) {
    if (!yPlane || !uPlane || !vPlane || srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) {
        return;
    }
    dst.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u);
    xLut.resize(dstW);
    for (std::uint32_t x = 0; x < dstW; ++x) {
        xLut[x] = (dstW == srcW) ? x : static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * srcW) / dstW);
    }
    for (std::uint32_t y = 0; y < dstH; ++y) {
        const std::uint32_t sy = (dstH == srcH) ? y : static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * srcH) / dstH);
        const std::uint8_t* yRow = yPlane + static_cast<std::ptrdiff_t>(sy) * yPitch;
        const std::uint8_t* uRow = uPlane + static_cast<std::ptrdiff_t>(sy >> 1u) * uPitch;
        const std::uint8_t* vRow = vPlane + static_cast<std::ptrdiff_t>(sy >> 1u) * vPitch;
        std::uint8_t* dRow = dst.data() + static_cast<std::size_t>(y) * dstW * 4u;
        for (std::uint32_t x = 0; x < dstW; ++x) {
            const std::uint32_t sx = xLut[x];
            const int yy = static_cast<int>(yRow[sx]) - 16;
            const int u = static_cast<int>(uRow[sx >> 1u]) - 128;
            const int v = static_cast<int>(vRow[sx >> 1u]) - 128;
            const int c = yy < 0 ? 0 : yy;
            dRow[x * 4u + 0u] = ClampByte((298 * c + 459 * v + 128) >> 8);
            dRow[x * 4u + 1u] = ClampByte((298 * c - 55 * u - 136 * v + 128) >> 8);
            dRow[x * 4u + 2u] = ClampByte((298 * c + 541 * u + 128) >> 8);
            dRow[x * 4u + 3u] = 255u;
        }
    }
}

void ConvertIyuvToRgbaScaled(
    const std::uint8_t* src,
    std::size_t srcSize,
    int stride,
    std::uint32_t srcW,
    std::uint32_t srcH,
    std::uint32_t planeHeight,
    std::uint32_t dstW,
    std::uint32_t dstH,
    std::vector<std::uint8_t>& dst,
    std::vector<std::uint32_t>& xLut) {
    const std::uint32_t yStride = static_cast<std::uint32_t>(stride < 0 ? -stride : stride);
    const std::uint32_t uvStride = yStride / 2u;
    const std::uint32_t uvHeight = planeHeight / 2u;
    const std::size_t ySize = static_cast<std::size_t>(yStride) * planeHeight;
    const std::size_t uSize = static_cast<std::size_t>(uvStride) * uvHeight;
    if (yStride < srcW || srcSize < ySize + uSize * 2u) {
        return;
    }
    const std::uint8_t* yPlane = src;
    const std::uint8_t* uPlane = src + ySize;
    const std::uint8_t* vPlane = uPlane + uSize;
    ConvertIyuvPlanesToRgbaScaled(
        yPlane, static_cast<std::ptrdiff_t>(yStride),
        uPlane, static_cast<std::ptrdiff_t>(uvStride),
        vPlane, static_cast<std::ptrdiff_t>(uvStride),
        srcW, srcH, dstW, dstH, dst, xLut);
}

struct WaveOutChunk {
    WAVEHDR hdr{};
    std::vector<std::uint8_t> pcm;
    bool prepared = false;
};

} // namespace

struct MediaFoundationDecoder::Impl {
    bool mfAcquired = false;
    IMFSourceReader* reader = nullptr;
    IMFByteStream* memByteStream = nullptr;
    IStream* memIStream = nullptr;

    // Optional D3D11 DXVA hardware decode + GPU VideoProcessor scale/color-convert.
    ID3D11Device* d3dDevice = nullptr;
    ID3D11DeviceContext* d3dCtx = nullptr;
    IMFDXGIDeviceManager* dxgiManager = nullptr;
    UINT dxgiResetToken = 0u;
    ID3D11VideoDevice* videoDevice = nullptr;
    ID3D11VideoContext* videoCtx = nullptr;
    ID3D11VideoProcessorEnumerator* vpEnum = nullptr;
    ID3D11VideoProcessor* vp = nullptr;
    ID3D11Texture2D* vpOutTex = nullptr;
    ID3D11VideoProcessorOutputView* vpOutView = nullptr;
    struct CachedVpInputView {
        ID3D11Texture2D* srcTex = nullptr;
        UINT subIdx = 0u;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        UINT width = 0u;
        UINT height = 0u;
        ID3D11VideoProcessorInputView* view = nullptr;
    };
    static constexpr std::size_t kMaxCachedVpInputViews = 8u;
    std::vector<CachedVpInputView> vpInputViews;
    ID3D11Texture2D* rgbaStagingTex = nullptr;
    ID3D11Texture2D* nv12StagingTex = nullptr;
    DXGI_FORMAT vpOutFormat = DXGI_FORMAT_UNKNOWN;
    std::uint32_t vpInW = 0u;
    std::uint32_t vpInH = 0u;
    std::uint32_t vpOutW = 0u;
    std::uint32_t vpOutH = 0u;
    std::uint32_t nv12StagingW = 0u;
    std::uint32_t nv12StagingH = 0u;
    bool usingD3dManager = false;

    std::uint32_t naturalW = 0u;
    std::uint32_t naturalH = 0u;
    VideoPixelKind videoKind = VideoPixelKind::Unknown;
    int videoStride = 0;
    std::uint32_t codedHeight = 0u;
    bool videoEos = false;
    bool audioEos = false;
    double lastVideoPtsSec = 0.0;
    double lastAudioPtsSec = 0.0;
    bool hasDecodedFirst = false;
    std::string lastReadError;

    // Optional lightweight WinMM PCM audio output (worker-thread owned)
    HWAVEOUT waveOut = nullptr;
    std::vector<std::unique_ptr<WaveOutChunk>> waveQueue;
    std::uint32_t audioSampleRate = 0u;
    std::uint16_t audioChannels = 0u;
    std::uint16_t audioBits = 0u;
    bool audioConfigured = false;
    bool audioPaused = false;

    // Reusable conversion scratch on worker thread
    std::vector<std::uint32_t> xLut;
    std::vector<std::uint8_t> workRgba;

    // Shared state protected by mutex_
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool stopThread_ = false;
    bool playing_ = false;
    bool looping_ = false;
    bool muted_ = false;
    float volume_ = 1.0f;
    float speedRatio_ = 1.0f;
    std::uint32_t maxOutW_ = 960u;
    std::uint32_t maxOutH_ = 540u;
    MediaState state_ = MediaState::Stopped;
    double positionSec_ = 0.0;

    bool hasSeekRequest_ = false;
    double seekTargetSec_ = 0.0;
    bool stopToZeroRequest_ = false;
    bool volumeDirty_ = false;

    std::chrono::steady_clock::time_point playStartWall_{};
    double playStartPosSec_ = 0.0;

    // Latest decoded RGBA frame handed off to main UI thread
    std::vector<std::uint8_t> pendingRgba;
    std::vector<std::uint8_t> recycledRgba;
    std::uint32_t pendingWidth = 0u;
    std::uint32_t pendingHeight = 0u;
    bool hasPendingFrame = false;

    ~Impl() {
        CloseAll();
    }

    void ReleaseVideoProcessor() noexcept {
        for (auto& entry : vpInputViews) {
            SafeRelease(entry.view);
        }
        vpInputViews.clear();
        SafeRelease(vpOutView);
        SafeRelease(vpOutTex);
        SafeRelease(rgbaStagingTex);
        SafeRelease(vp);
        SafeRelease(vpEnum);
        SafeRelease(nv12StagingTex);
        vpOutFormat = DXGI_FORMAT_UNKNOWN;
        vpInW = 0u;
        vpInH = 0u;
        vpOutW = 0u;
        vpOutH = 0u;
        nv12StagingW = 0u;
        nv12StagingH = 0u;
    }

    void ReleaseD3D11() noexcept {
        ReleaseVideoProcessor();
        SafeRelease(videoCtx);
        SafeRelease(videoDevice);
        SafeRelease(dxgiManager);
        dxgiResetToken = 0u;
        SafeRelease(d3dCtx);
        SafeRelease(d3dDevice);
        usingD3dManager = false;
    }

    bool InitD3D11VideoDevice() noexcept {
        ReleaseD3D11();
        static constexpr D3D_FEATURE_LEVEL kLevels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
        const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            kLevels,
            static_cast<UINT>(sizeof(kLevels) / sizeof(kLevels[0])),
            D3D11_SDK_VERSION,
            &d3dDevice,
            &chosen,
            &d3dCtx);
        if (FAILED(hr) || !d3dDevice || !d3dCtx) {
            ReleaseD3D11();
            return false;
        }
        ID3D10Multithread* mt = nullptr;
        if (SUCCEEDED(d3dDevice->QueryInterface(IID_PPV_ARGS(&mt))) && mt) {
            (void)mt->SetMultithreadProtected(TRUE);
            SafeRelease(mt);
        }
        hr = MFCreateDXGIDeviceManager(&dxgiResetToken, &dxgiManager);
        if (FAILED(hr) || !dxgiManager) {
            ReleaseD3D11();
            return false;
        }
        hr = dxgiManager->ResetDevice(d3dDevice, dxgiResetToken);
        if (FAILED(hr)) {
            ReleaseD3D11();
            return false;
        }
        (void)d3dDevice->QueryInterface(IID_PPV_ARGS(&videoDevice));
        (void)d3dCtx->QueryInterface(IID_PPV_ARGS(&videoCtx));
        usingD3dManager = true;
        return true;
    }

    bool EnsureVideoProcessor(
        std::uint32_t inW,
        std::uint32_t inH,
        std::uint32_t outW,
        std::uint32_t outH) noexcept {
        if (!d3dDevice || !videoDevice || !videoCtx || inW == 0u || inH == 0u || outW == 0u || outH == 0u) {
            return false;
        }
        if (vp && vpEnum && vpOutTex && vpOutView && rgbaStagingTex &&
            vpInW == inW && vpInH == inH && vpOutW == outW && vpOutH == outH) {
            return true;
        }
        ReleaseVideoProcessor();

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputWidth = inW;
        desc.InputHeight = inH;
        desc.OutputWidth = outW;
        desc.OutputHeight = outH;
        desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        if (FAILED(videoDevice->CreateVideoProcessorEnumerator(&desc, &vpEnum)) || !vpEnum) {
            ReleaseVideoProcessor();
            return false;
        }

        // Prefer RGBA8 directly (pure memcpy readback, no swizzle); fall back to BGRA8.
        DXGI_FORMAT chosenFmt = DXGI_FORMAT_UNKNOWN;
        UINT fmtSupport = 0u;
        if (SUCCEEDED(vpEnum->CheckVideoProcessorFormat(DXGI_FORMAT_R8G8B8A8_UNORM, &fmtSupport)) &&
            (fmtSupport & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0u) {
            chosenFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        } else if (SUCCEEDED(vpEnum->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &fmtSupport)) &&
                   (fmtSupport & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0u) {
            chosenFmt = DXGI_FORMAT_B8G8R8A8_UNORM;
        } else {
            ReleaseVideoProcessor();
            return false;
        }

        if (FAILED(videoDevice->CreateVideoProcessor(vpEnum, 0u, &vp)) || !vp) {
            ReleaseVideoProcessor();
            return false;
        }

        D3D11_TEXTURE2D_DESC outDesc{};
        outDesc.Width = outW;
        outDesc.Height = outH;
        outDesc.MipLevels = 1u;
        outDesc.ArraySize = 1u;
        outDesc.Format = chosenFmt;
        outDesc.SampleDesc.Count = 1u;
        outDesc.Usage = D3D11_USAGE_DEFAULT;
        outDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(d3dDevice->CreateTexture2D(&outDesc, nullptr, &vpOutTex)) || !vpOutTex) {
            ReleaseVideoProcessor();
            return false;
        }

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
        ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovDesc.Texture2D.MipSlice = 0u;
        if (FAILED(videoDevice->CreateVideoProcessorOutputView(vpOutTex, vpEnum, &ovDesc, &vpOutView)) || !vpOutView) {
            ReleaseVideoProcessor();
            return false;
        }

        D3D11_TEXTURE2D_DESC stDesc = outDesc;
        stDesc.Usage = D3D11_USAGE_STAGING;
        stDesc.BindFlags = 0u;
        stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(d3dDevice->CreateTexture2D(&stDesc, nullptr, &rgbaStagingTex)) || !rgbaStagingTex) {
            ReleaseVideoProcessor();
            return false;
        }

        vpOutFormat = chosenFmt;
        vpInW = inW;
        vpInH = inH;
        vpOutW = outW;
        vpOutH = outH;
        return true;
    }

    bool ConvertDxgiSampleToRgba(
        IMFDXGIBuffer* dxgiBuf,
        std::uint32_t dstW,
        std::uint32_t dstH) {
        if (!dxgiBuf || !d3dDevice || !d3dCtx || dstW == 0u || dstH == 0u) {
            return false;
        }
        ID3D11Texture2D* srcTex = nullptr;
        if (FAILED(dxgiBuf->GetResource(IID_PPV_ARGS(&srcTex))) || !srcTex) {
            return false;
        }
        UINT subIdx = 0u;
        (void)dxgiBuf->GetSubresourceIndex(&subIdx);
        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);

        const std::uint32_t cropW = std::min(naturalW > 0u ? naturalW : srcDesc.Width, srcDesc.Width);
        const std::uint32_t cropH = std::min(naturalH > 0u ? naturalH : srcDesc.Height, srcDesc.Height);

        bool converted = false;
        if (EnsureVideoProcessor(srcDesc.Width, srcDesc.Height, dstW, dstH)) {
            UINT inFmtSupport = 0u;
            const bool srcFmtSupported =
                SUCCEEDED(vpEnum->CheckVideoProcessorFormat(srcDesc.Format, &inFmtSupport)) &&
                (inFmtSupport & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0u;
            ID3D11VideoProcessorInputView* inView = nullptr;
            std::size_t hitIdx = vpInputViews.size();
            if (srcFmtSupported) {
                for (std::size_t i = 0u; i < vpInputViews.size(); ++i) {
                    const CachedVpInputView& e = vpInputViews[i];
                    if (e.srcTex == srcTex && e.subIdx == subIdx &&
                        e.format == srcDesc.Format && e.width == srcDesc.Width && e.height == srcDesc.Height &&
                        e.view) {
                        hitIdx = i;
                        inView = e.view;
                        break;
                    }
                }
                if (!inView) {
                    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
                    ivDesc.FourCC = 0u;
                    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
                    ivDesc.Texture2D.MipSlice = 0u;
                    ivDesc.Texture2D.ArraySlice = subIdx;
                    if (SUCCEEDED(videoDevice->CreateVideoProcessorInputView(srcTex, vpEnum, &ivDesc, &inView)) && inView) {
                        if (vpInputViews.size() >= kMaxCachedVpInputViews) {
                            SafeRelease(vpInputViews.front().view);
                            vpInputViews.erase(vpInputViews.begin());
                        }
                        vpInputViews.push_back(CachedVpInputView{srcTex, subIdx, srcDesc.Format, srcDesc.Width, srcDesc.Height, inView});
                        hitIdx = vpInputViews.size() - 1u;
                    }
                } else if (hitIdx + 1u < vpInputViews.size()) {
                    // Keep most-recently-used entry at the back to avoid evicting active ring surfaces.
                    const CachedVpInputView moved = vpInputViews[hitIdx];
                    vpInputViews.erase(vpInputViews.begin() + static_cast<std::ptrdiff_t>(hitIdx));
                    vpInputViews.push_back(moved);
                }
            }
            if (inView) {
                RECT srcRect{0, 0, static_cast<LONG>(cropW), static_cast<LONG>(cropH)};
                RECT dstRect{0, 0, static_cast<LONG>(dstW), static_cast<LONG>(dstH)};
                const bool srcIsRgb = IsRgbDxgiFormat(srcDesc.Format);
                D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
                inCs.Usage = 0u;
                inCs.RGB_Range = srcIsRgb ? 0u : 1u;
                inCs.YCbCr_Matrix = (!srcIsRgb && cropH >= 720u) ? 1u : 0u;
                inCs.Nominal_Range = srcIsRgb
                    ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                    : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
                D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
                outCs.Usage = 0u;
                outCs.RGB_Range = 0u;
                outCs.YCbCr_Matrix = (cropH >= 720u) ? 1u : 0u;
                outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
                videoCtx->VideoProcessorSetStreamFrameFormat(vp, 0u, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
                videoCtx->VideoProcessorSetStreamColorSpace(vp, 0u, &inCs);
                videoCtx->VideoProcessorSetOutputColorSpace(vp, &outCs);
                videoCtx->VideoProcessorSetStreamSourceRect(vp, 0u, TRUE, &srcRect);
                videoCtx->VideoProcessorSetStreamDestRect(vp, 0u, TRUE, &dstRect);
                videoCtx->VideoProcessorSetOutputTargetRect(vp, TRUE, &dstRect);

                D3D11_VIDEO_PROCESSOR_STREAM stream{};
                stream.Enable = TRUE;
                stream.pInputSurface = inView;
                if (SUCCEEDED(videoCtx->VideoProcessorBlt(vp, vpOutView, 0u, 1u, &stream))) {
                    d3dCtx->CopyResource(rgbaStagingTex, vpOutTex);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(d3dCtx->Map(rgbaStagingTex, 0u, D3D11_MAP_READ, 0u, &mapped)) && mapped.pData) {
                        workRgba.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u);
                        const auto* base = static_cast<const std::uint8_t*>(mapped.pData);
                        const std::size_t rowBytes = static_cast<std::size_t>(dstW) * 4u;
                        for (std::uint32_t y = 0; y < dstH; ++y) {
                            const std::uint8_t* sRow = base + static_cast<std::size_t>(y) * mapped.RowPitch;
                            std::uint8_t* dRow = workRgba.data() + static_cast<std::size_t>(y) * rowBytes;
                            if (vpOutFormat == DXGI_FORMAT_R8G8B8A8_UNORM) {
                                std::memcpy(dRow, sRow, rowBytes);
                            } else {
                                ConvertBgraRowToRgba(sRow, dRow, dstW);
                            }
                        }
                        d3dCtx->Unmap(rgbaStagingTex, 0u);
                        converted = true;
                    }
                }
            }
        }

        // Fallback: copy GPU NV12 texture to reusable staging texture and run SSE2 converter.
        if (!converted && srcDesc.Format == DXGI_FORMAT_NV12) {
            if (!nv12StagingTex || nv12StagingW != srcDesc.Width || nv12StagingH != srcDesc.Height) {
                SafeRelease(nv12StagingTex);
                D3D11_TEXTURE2D_DESC stDesc{};
                stDesc.Width = srcDesc.Width;
                stDesc.Height = srcDesc.Height;
                stDesc.MipLevels = 1u;
                stDesc.ArraySize = 1u;
                stDesc.Format = DXGI_FORMAT_NV12;
                stDesc.SampleDesc.Count = 1u;
                stDesc.Usage = D3D11_USAGE_STAGING;
                stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (SUCCEEDED(d3dDevice->CreateTexture2D(&stDesc, nullptr, &nv12StagingTex)) && nv12StagingTex) {
                    nv12StagingW = srcDesc.Width;
                    nv12StagingH = srcDesc.Height;
                }
            }
            if (nv12StagingTex) {
                d3dCtx->CopySubresourceRegion(nv12StagingTex, 0u, 0u, 0u, 0u, srcTex, subIdx, nullptr);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(d3dCtx->Map(nv12StagingTex, 0u, D3D11_MAP_READ, 0u, &mapped)) && mapped.pData) {
                    const auto* yPlane = static_cast<const std::uint8_t*>(mapped.pData);
                    const auto* uvPlane = yPlane + static_cast<std::size_t>(mapped.RowPitch) * srcDesc.Height;
                    ConvertNv12PlanesToRgbaScaled(
                        yPlane, mapped.RowPitch, uvPlane, mapped.RowPitch,
                        cropW, cropH, dstW, dstH, workRgba, xLut);
                    d3dCtx->Unmap(nv12StagingTex, 0u);
                    converted = !workRgba.empty();
                }
            }
        }

        SafeRelease(srcTex);
        return converted;
    }

    void CloseAudio() noexcept {
        if (waveOut) {
            (void)waveOutReset(waveOut);
            for (auto& chunk : waveQueue) {
                if (chunk && chunk->prepared) {
                    (void)waveOutUnprepareHeader(waveOut, &chunk->hdr, sizeof(WAVEHDR));
                    chunk->prepared = false;
                }
            }
            waveQueue.clear();
            (void)waveOutClose(waveOut);
            waveOut = nullptr;
        }
        audioConfigured = false;
        audioPaused = false;
    }

    void ResetAudio() noexcept {
        if (!waveOut) {
            return;
        }
        (void)waveOutReset(waveOut);
        for (auto& chunk : waveQueue) {
            if (chunk && chunk->prepared) {
                (void)waveOutUnprepareHeader(waveOut, &chunk->hdr, sizeof(WAVEHDR));
                chunk->prepared = false;
            }
        }
        waveQueue.clear();
        audioPaused = false;
    }

    void ReclaimCompletedAudio() noexcept {
        if (!waveOut) {
            return;
        }
        std::size_t writeIdx = 0u;
        for (std::size_t i = 0u; i < waveQueue.size(); ++i) {
            auto& c = waveQueue[i];
            if (c && (!c->prepared || (c->hdr.dwFlags & WHDR_DONE) != 0u)) {
                if (c->prepared) {
                    (void)waveOutUnprepareHeader(waveOut, &c->hdr, sizeof(WAVEHDR));
                    c->prepared = false;
                }
                continue;
            }
            if (writeIdx != i) {
                waveQueue[writeIdx] = std::move(c);
            }
            ++writeIdx;
        }
        waveQueue.resize(writeIdx);
    }

    void ApplyVolumeLocked(float vol, bool muted) noexcept {
        if (!waveOut) {
            return;
        }
        const float eff = muted ? 0.0f : std::clamp(vol, 0.0f, 1.0f);
        const DWORD ch = static_cast<DWORD>(std::lround(eff * 65535.0f));
        const DWORD packed = (ch & 0xFFFFu) | ((ch & 0xFFFFu) << 16u);
        (void)waveOutSetVolume(waveOut, packed);
    }

    void SubmitAudio(const std::uint8_t* data, std::size_t size) {
        if (!waveOut || !data || size == 0u) {
            return;
        }
        ReclaimCompletedAudio();
        if (waveQueue.size() >= 96u) {
            return;
        }
        auto chunk = std::make_unique<WaveOutChunk>();
        chunk->pcm.assign(data, data + size);
        chunk->hdr.lpData = reinterpret_cast<LPSTR>(chunk->pcm.data());
        chunk->hdr.dwBufferLength = static_cast<DWORD>(chunk->pcm.size());
        if (waveOutPrepareHeader(waveOut, &chunk->hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            return;
        }
        chunk->prepared = true;
        if (waveOutWrite(waveOut, &chunk->hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            (void)waveOutUnprepareHeader(waveOut, &chunk->hdr, sizeof(WAVEHDR));
            chunk->prepared = false;
            return;
        }
        waveQueue.push_back(std::move(chunk));
    }

    void StopWorker() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopThread_ = true;
            playing_ = false;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    void CloseAll() noexcept {
        StopWorker();
        CloseAudio();
        SafeRelease(reader);
        ReleaseD3D11();
        SafeRelease(memByteStream);
        SafeRelease(memIStream);
        naturalW = 0u;
        naturalH = 0u;
        videoKind = VideoPixelKind::Unknown;
        videoStride = 0;
        codedHeight = 0u;
        videoEos = false;
        audioEos = false;
        lastVideoPtsSec = 0.0;
        lastAudioPtsSec = 0.0;
        hasDecodedFirst = false;
        lastReadError.clear();
        workRgba.clear();
        xLut.clear();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pendingRgba.clear();
            recycledRgba.clear();
            pendingWidth = 0u;
            pendingHeight = 0u;
            hasPendingFrame = false;
            positionSec_ = 0.0;
            hasSeekRequest_ = false;
            stopToZeroRequest_ = false;
            stopThread_ = false;
            state_ = MediaState::Stopped;
        }
        if (mfAcquired) {
            ReleaseMf();
            mfAcquired = false;
        }
    }

    bool ConfigureVideo(std::uint32_t& outW, std::uint32_t& outH, std::string& outError) {
        IMFMediaType* partial = nullptr;
        HRESULT hr = MFCreateMediaType(&partial);
        if (FAILED(hr)) {
            outError = HrToString("MFCreateMediaType(video)", hr);
            return false;
        }
        const GUID candidates[] = {MFVideoFormat_NV12, MFVideoFormat_RGB32, MFVideoFormat_IYUV};
        const VideoPixelKind kinds[] = {VideoPixelKind::Nv12, VideoPixelKind::Rgb32, VideoPixelKind::Iyuv};
        VideoPixelKind chosen = VideoPixelKind::Unknown;
        // Prefer RGB32 only when native video processing handles it cheaply;
        // NV12 skips an extra full-res MF color-conversion pass when we downscale.
        for (int i = 0; i < 3; ++i) {
            (void)partial->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            (void)partial->SetGUID(MF_MT_SUBTYPE, candidates[i]);
            hr = reader->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, partial);
            if (SUCCEEDED(hr)) {
                chosen = kinds[i];
                break;
            }
        }
        SafeRelease(partial);
        if (chosen == VideoPixelKind::Unknown) {
            if (hr == MF_E_TOPO_CODEC_NOT_FOUND) {
                outError = "MF_E_TOPO_CODEC_NOT_FOUND (0xC00D5212): no Media Foundation video decoder installed for this codec (for VP9 .webm, install Microsoft 'VP9 Video Extensions').";
            } else {
                outError = HrToString("No supported MF video decoder output (NV12/RGB32/IYUV)", hr);
            }
            return false;
        }
        videoKind = chosen;
        (void)reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

        IMFMediaType* actual = nullptr;
        hr = reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &actual);
        if (FAILED(hr) || !actual) {
            outError = HrToString("GetCurrentMediaType(video)", hr);
            return false;
        }
        UINT32 w = 0u, h = 0u;
        hr = MFGetAttributeSize(actual, MF_MT_FRAME_SIZE, &w, &h);
        if (FAILED(hr) || w == 0u || h == 0u) {
            SafeRelease(actual);
            outError = "Invalid video frame dimensions.";
            return false;
        }
        codedHeight = h;

        UINT32 strideRaw = 0u;
        if (SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideRaw))) {
            videoStride = static_cast<int>(static_cast<INT32>(strideRaw));
        } else {
            videoStride = (chosen == VideoPixelKind::Rgb32) ? static_cast<int>(w * 4u) : static_cast<int>(w);
        }

        MFVideoArea area{};
        if (SUCCEEDED(actual->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) ||
            SUCCEEDED(actual->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr))) {
            if (area.Area.cx > 0 && area.Area.cy > 0 &&
                static_cast<UINT32>(area.Area.cx) <= w && static_cast<UINT32>(area.Area.cy) <= h) {
                w = static_cast<UINT32>(area.Area.cx);
                h = static_cast<UINT32>(area.Area.cy);
            }
        }
        SafeRelease(actual);
        naturalW = w;
        naturalH = h;
        outW = w;
        outH = h;
        return true;
    }

    void TryConfigureAudio(bool& outHasAudio, float vol, bool muted) {
        outHasAudio = false;
        if (!reader) {
            return;
        }
        IMFMediaType* partial = nullptr;
        if (FAILED(MFCreateMediaType(&partial))) {
            return;
        }
        (void)partial->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        (void)partial->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        if (FAILED(reader->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, partial))) {
            SafeRelease(partial);
            (void)reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), FALSE);
            return;
        }
        SafeRelease(partial);
        IMFMediaType* actual = nullptr;
        if (FAILED(reader->GetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actual)) || !actual) {
            return;
        }
        UINT32 sampleRate = 0u, channels = 0u, bits = 0u;
        actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate);
        actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        SafeRelease(actual);
        if (sampleRate == 0u || channels == 0u || (bits != 8u && bits != 16u && bits != 32u)) {
            (void)reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), FALSE);
            return;
        }
        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = static_cast<WORD>(channels);
        wfx.nSamplesPerSec = sampleRate;
        wfx.wBitsPerSample = static_cast<WORD>(bits);
        wfx.nBlockAlign = static_cast<WORD>((channels * bits) / 8u);
        wfx.nAvgBytesPerSec = sampleRate * wfx.nBlockAlign;
        if (waveOutOpen(&waveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
            (void)reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
            audioSampleRate = sampleRate;
            audioChannels = static_cast<std::uint16_t>(channels);
            audioBits = static_cast<std::uint16_t>(bits);
            audioConfigured = true;
            ApplyVolumeLocked(vol, muted);
            outHasAudio = true;
        }
    }

    double QueryDuration() const noexcept {
        if (!reader) {
            return 0.0;
        }
        PROPVARIANT var{};
        PropVariantInit(&var);
        double sec = 0.0;
        if (SUCCEEDED(reader->GetPresentationAttribute(
                static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var))) {
            if (var.vt == VT_UI8) {
                sec = static_cast<double>(var.uhVal.QuadPart) / 10000000.0;
            } else if (var.vt == VT_I8) {
                sec = static_cast<double>(var.hVal.QuadPart) / 10000000.0;
            }
        }
        PropVariantClear(&var);
        return sec > 0.0 ? sec : 0.0;
    }

    void PumpAudioUpTo(double targetPtsSec) {
        if (!reader || !audioConfigured || audioEos || !waveOut) {
            return;
        }
        ReclaimCompletedAudio();
        for (int i = 0; i < 16 && lastAudioPtsSec < targetPtsSec && waveQueue.size() < 96u; ++i) {
            DWORD streamIdx = 0u, flags = 0u;
            LONGLONG llPts = 0;
            IMFSample* sample = nullptr;
            const HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                0u, &streamIdx, &flags, &llPts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
                SafeRelease(sample);
                audioEos = true;
                return;
            }
            if (!sample) {
                continue;
            }
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* data = nullptr;
                DWORD maxLen = 0u, curLen = 0u;
                if (SUCCEEDED(buf->Lock(&data, &maxLen, &curLen)) && data && curLen > 0u) {
                    SubmitAudio(data, curLen);
                    buf->Unlock();
                }
                SafeRelease(buf);
            }
            lastAudioPtsSec = static_cast<double>(llPts) / 10000000.0;
            SafeRelease(sample);
        }
    }

    bool ReadNextVideoFrame(bool publishFrame) {
        if (!reader || videoEos) {
            if (!reader) {
                lastReadError = "Video reader is not initialized.";
            } else if (lastReadError.empty()) {
                lastReadError = "Video stream reached end-of-stream before decoding a frame.";
            }
            return false;
        }
        lastReadError.clear();
        std::uint32_t maxW = 960u, maxH = 540u;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            maxW = maxOutW_;
            maxH = maxOutH_;
        }
        for (int tries = 0; tries < 8; ++tries) {
            DWORD streamIdx = 0u;
            DWORD flags = 0u;
            LONGLONG llPts = 0;
            IMFSample* sample = nullptr;
            const HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                0u, &streamIdx, &flags, &llPts, &sample);
            if (FAILED(hr)) {
                SafeRelease(sample);
                lastReadError = HrToString("IMFSourceReader::ReadSample(video)", hr);
                videoEos = true;
                return false;
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
                SafeRelease(sample);
                lastReadError = "Video stream reached end-of-stream before decoding a frame.";
                videoEos = true;
                return false;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0u) {
                ReleaseVideoProcessor();
                IMFMediaType* updated = nullptr;
                if (SUCCEEDED(reader->GetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &updated)) && updated) {
                    GUID subtype = GUID_NULL;
                    if (SUCCEEDED(updated->GetGUID(MF_MT_SUBTYPE, &subtype))) {
                        if (subtype == MFVideoFormat_NV12) {
                            videoKind = VideoPixelKind::Nv12;
                        } else if (subtype == MFVideoFormat_RGB32) {
                            videoKind = VideoPixelKind::Rgb32;
                        } else if (subtype == MFVideoFormat_IYUV) {
                            videoKind = VideoPixelKind::Iyuv;
                        }
                    }
                    UINT32 uw = 0u, uh = 0u;
                    if (SUCCEEDED(MFGetAttributeSize(updated, MF_MT_FRAME_SIZE, &uw, &uh)) && uw > 0u && uh > 0u) {
                        codedHeight = uh;
                        std::uint32_t dispW = uw, dispH = uh;
                        MFVideoArea area{};
                        if (SUCCEEDED(updated->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) ||
                            SUCCEEDED(updated->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr))) {
                            if (area.Area.cx > 0 && area.Area.cy > 0 &&
                                static_cast<UINT32>(area.Area.cx) <= uw && static_cast<UINT32>(area.Area.cy) <= uh) {
                                dispW = static_cast<UINT32>(area.Area.cx);
                                dispH = static_cast<UINT32>(area.Area.cy);
                            }
                        }
                        naturalW = dispW;
                        naturalH = dispH;
                    }
                    UINT32 strideRaw = 0u;
                    if (SUCCEEDED(updated->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideRaw))) {
                        videoStride = static_cast<int>(static_cast<INT32>(strideRaw));
                    } else if (naturalW > 0u) {
                        videoStride = (videoKind == VideoPixelKind::Rgb32)
                            ? static_cast<int>(naturalW * 4u)
                            : static_cast<int>(naturalW);
                    }
                    SafeRelease(updated);
                }
            }
            if (!sample) {
                continue;
            }
            lastVideoPtsSec = static_cast<double>(llPts) / 10000000.0;
            hasDecodedFirst = true;
            if (!publishFrame) {
                SafeRelease(sample);
                return true;
            }
            std::uint32_t dstW = naturalW, dstH = naturalH;
            ComputeScaledSize(naturalW, naturalH, maxW, maxH, dstW, dstH);

            // Reuse a recycled output vector when available to avoid per-frame 2 MB heap churn.
            if (workRgba.empty()) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!recycledRgba.empty()) {
                    workRgba.swap(recycledRgba);
                }
            }
            workRgba.clear();

            bool frameConverted = false;
            if (usingD3dManager) {
                IMFMediaBuffer* rawBuf = nullptr;
                if (SUCCEEDED(sample->GetBufferByIndex(0u, &rawBuf)) && rawBuf) {
                    IMFDXGIBuffer* dxgiBuf = nullptr;
                    if (SUCCEEDED(rawBuf->QueryInterface(IID_PPV_ARGS(&dxgiBuf))) && dxgiBuf) {
                        frameConverted = ConvertDxgiSampleToRgba(dxgiBuf, dstW, dstH);
                        SafeRelease(dxgiBuf);
                    }
                    SafeRelease(rawBuf);
                }
            }

            if (!frameConverted) {
                // Prefer IMF2DBuffer::Lock2D so hardware-aligned row pitch is honored directly
                // (avoids diagonal shearing when driver pitch != MF_MT_DEFAULT_STRIDE).
                DWORD bufCount = 0u;
                if (SUCCEEDED(sample->GetBufferCount(&bufCount)) && bufCount == 1u) {
                    IMFMediaBuffer* rawBuf = nullptr;
                    if (SUCCEEDED(sample->GetBufferByIndex(0u, &rawBuf)) && rawBuf) {
                        IMF2DBuffer* buf2d = nullptr;
                        if (SUCCEEDED(rawBuf->QueryInterface(IID_PPV_ARGS(&buf2d))) && buf2d) {
                            BYTE* scan0 = nullptr;
                            LONG pitch = 0;
                            if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0 && pitch != 0) {
                                const std::uint32_t planeH = std::max(codedHeight, naturalH);
                                if (videoKind == VideoPixelKind::Rgb32) {
                                    ConvertRgb32ToRgbaScaled(scan0, static_cast<int>(pitch), naturalW, naturalH, dstW, dstH, workRgba, xLut);
                                } else if (videoKind == VideoPixelKind::Nv12 && pitch > 0 && static_cast<std::uint32_t>(pitch) >= naturalW) {
                                    const std::uint8_t* uvPlane = scan0 + static_cast<std::ptrdiff_t>(planeH) * pitch;
                                    ConvertNv12PlanesToRgbaScaled(
                                        scan0, pitch, uvPlane, pitch,
                                        naturalW, naturalH, dstW, dstH, workRgba, xLut);
                                } else if (videoKind == VideoPixelKind::Iyuv && pitch > 0 && static_cast<std::uint32_t>(pitch) >= naturalW) {
                                    const std::ptrdiff_t uvPitch = pitch / 2;
                                    const std::uint8_t* uPlane = scan0 + static_cast<std::ptrdiff_t>(planeH) * pitch;
                                    const std::uint8_t* vPlane = uPlane + static_cast<std::ptrdiff_t>(planeH / 2u) * uvPitch;
                                    ConvertIyuvPlanesToRgbaScaled(
                                        scan0, pitch, uPlane, uvPitch, vPlane, uvPitch,
                                        naturalW, naturalH, dstW, dstH, workRgba, xLut);
                                }
                                (void)buf2d->Unlock2D();
                                frameConverted = !workRgba.empty();
                            }
                            SafeRelease(buf2d);
                        }
                        SafeRelease(rawBuf);
                    }
                }
            }

            if (!frameConverted) {
                IMFMediaBuffer* buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    BYTE* data = nullptr;
                    DWORD maxLen = 0u, curLen = 0u;
                    if (SUCCEEDED(buf->Lock(&data, &maxLen, &curLen)) && data && curLen > 0u) {
                        const std::uint32_t planeH = std::max(codedHeight, naturalH);
                        if (videoKind == VideoPixelKind::Rgb32) {
                            const int stride = videoStride != 0 ? videoStride : static_cast<int>(naturalW * 4u);
                            const std::size_t need = static_cast<std::size_t>(stride < 0 ? -stride : stride) * naturalH;
                            if (curLen >= need) {
                                ConvertRgb32ToRgbaScaled(data, stride, naturalW, naturalH, dstW, dstH, workRgba, xLut);
                            }
                        } else if (videoKind == VideoPixelKind::Nv12) {
                            ConvertNv12ToRgbaScaled(data, curLen, videoStride, naturalW, naturalH,
                                planeH, dstW, dstH, workRgba, xLut);
                        } else if (videoKind == VideoPixelKind::Iyuv) {
                            ConvertIyuvToRgbaScaled(data, curLen, videoStride, naturalW, naturalH,
                                planeH, dstW, dstH, workRgba, xLut);
                        }
                        buf->Unlock();
                        frameConverted = !workRgba.empty();
                    }
                    SafeRelease(buf);
                }
            }

            if (frameConverted && !workRgba.empty()) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!pendingRgba.empty() && recycledRgba.empty()) {
                    recycledRgba.swap(pendingRgba);
                }
                pendingRgba.swap(workRgba);
                pendingWidth = dstW;
                pendingHeight = dstH;
                hasPendingFrame = true;
                SafeRelease(sample);
                return true;
            }
            lastReadError = "Failed to convert decoded video frame to RGBA.";
            SafeRelease(sample);
        }
        if (lastReadError.empty()) {
            lastReadError = "No video frame returned by Media Foundation ReadSample.";
        }
        return false;
    }

    bool SeekTo(double seconds) noexcept {
        if (!reader) {
            return false;
        }
        PROPVARIANT var{};
        PropVariantInit(&var);
        var.vt = VT_I8;
        const double clamped = seconds < 0.0 ? 0.0 : seconds;
        var.hVal.QuadPart = static_cast<LONGLONG>(clamped * 10000000.0);
        const HRESULT hr = reader->SetCurrentPosition(GUID_NULL, var);
        PropVariantClear(&var);
        if (FAILED(hr)) {
            return false;
        }
        videoEos = false;
        audioEos = false;
        lastVideoPtsSec = clamped;
        lastAudioPtsSec = clamped;
        hasDecodedFirst = false;
        ResetAudio();
        return true;
    }

    void StartWorker() {
        if (worker_.joinable()) {
            return;
        }
        stopThread_ = false;
        worker_ = std::thread([this]() { WorkerLoop(); });
    }

    void WorkerLoop() {
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        using Clock = std::chrono::steady_clock;
        int skippedVideoFrames = 0;

        while (true) {
            bool doSeek = false;
            bool doStop = false;
            double seekSec = 0.0;
            bool isPlaying = false;
            bool isLooping = false;
            bool isMuted = false;
            float vol = 1.0f;
            float speed = 1.0f;
            bool applyVol = false;
            double playBasePos = 0.0;
            Clock::time_point playBaseWall{};

            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&]() {
                    return stopThread_ || playing_ || hasSeekRequest_ || stopToZeroRequest_ || volumeDirty_;
                });
                if (stopThread_) {
                    break;
                }
                doSeek = hasSeekRequest_;
                seekSec = seekTargetSec_;
                hasSeekRequest_ = false;
                doStop = stopToZeroRequest_;
                stopToZeroRequest_ = false;
                isPlaying = playing_;
                isLooping = looping_;
                isMuted = muted_;
                vol = volume_;
                speed = speedRatio_;
                applyVol = volumeDirty_;
                volumeDirty_ = false;
                playBasePos = playStartPosSec_;
                playBaseWall = playStartWall_;
            }

            if (applyVol) {
                ApplyVolumeLocked(vol, isMuted);
            }
            if (doStop) {
                skippedVideoFrames = 0;
                if (SeekTo(0.0)) {
                    (void)ReadNextVideoFrame(true);
                }
                std::lock_guard<std::mutex> lock(mutex_);
                positionSec_ = 0.0;
                playStartPosSec_ = 0.0;
                continue;
            }
            if (doSeek) {
                skippedVideoFrames = 0;
                if (SeekTo(seekSec)) {
                    (void)ReadNextVideoFrame(true);
                }
                std::lock_guard<std::mutex> lock(mutex_);
                positionSec_ = seekSec;
                playStartPosSec_ = seekSec;
                playStartWall_ = Clock::now();
                continue;
            }
            if (!isPlaying) {
                if (waveOut && !audioPaused) {
                    (void)waveOutPause(waveOut);
                    audioPaused = true;
                }
                continue;
            }

            if (waveOut && audioPaused) {
                (void)waveOutRestart(waveOut);
                audioPaused = false;
            }

            const double elapsed = std::chrono::duration<double>(Clock::now() - playBaseWall).count();
            const double targetPos = playBasePos + std::max(0.0, elapsed) * static_cast<double>(speed);

            {
                std::lock_guard<std::mutex> lock(mutex_);
                positionSec_ = targetPos;
            }

            const bool videoOverdue = !videoEos && hasDecodedFirst && (targetPos - lastVideoPtsSec) > 0.05;
            // Keep audio smoothly buffered without delaying overdue video frames.
            const double audioLead = videoOverdue ? 0.35 : 0.65;
            if (!videoOverdue || lastAudioPtsSec < targetPos + 0.15) {
                PumpAudioUpTo(targetPos + audioLead);
            }

            // Decode video ahead when due; if behind by >0.10s, skip conversion/readback of
            // stale frames to catch up smoothly while still publishing at least 1 of every 5 frames.
            bool skipFrame = false;
            if (!videoEos && (!hasDecodedFirst || lastVideoPtsSec <= targetPos + 0.015)) {
                const bool behind = hasDecodedFirst && (targetPos - lastVideoPtsSec) > 0.10;
                skipFrame = behind && (skippedVideoFrames < 4);
                const bool ok = ReadNextVideoFrame(!skipFrame);
                if (ok) {
                    skippedVideoFrames = skipFrame ? (skippedVideoFrames + 1) : 0;
                }
            }

            if (videoEos) {
                if (isLooping) {
                    skippedVideoFrames = 0;
                    if (SeekTo(0.0)) {
                        (void)ReadNextVideoFrame(true);
                    }
                    std::lock_guard<std::mutex> lock(mutex_);
                    positionSec_ = 0.0;
                    playStartPosSec_ = 0.0;
                    playStartWall_ = Clock::now();
                    continue;
                }
                ReclaimCompletedAudio();
                if (!audioConfigured || (audioEos && waveQueue.empty())) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    playing_ = false;
                    state_ = MediaState::Ended;
                    continue;
                }
            }

            if (skipFrame) {
                // Keep catching up dropped frames without sleeping away the frame budget.
                std::this_thread::yield();
                continue;
            }

            // Ensure audio stays topped up after decoding the video frame.
            if (videoOverdue && lastAudioPtsSec < targetPos + 0.65) {
                PumpAudioUpTo(targetPos + 0.65);
            }

            // Sleep concisely until the next video frame is due (clamped to [1ms, 16ms]).
            double waitSec = (!videoEos && hasDecodedFirst)
                ? (lastVideoPtsSec - targetPos) / static_cast<double>(speed)
                : 0.016;
            if (waitSec > 0.016) waitSec = 0.016;
            if (waitSec >= 0.001) {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_for(lock, std::chrono::microseconds(static_cast<int>(waitSec * 1000000.0)), [&]() {
                    return stopThread_ || !playing_ || hasSeekRequest_ || stopToZeroRequest_ || volumeDirty_;
                });
            }
        }
        if (SUCCEEDED(hrCom)) {
            CoUninitialize();
        }
    }
};

MediaFoundationDecoder::MediaFoundationDecoder()
    : impl_(std::make_unique<Impl>()) {}

MediaFoundationDecoder::~MediaFoundationDecoder() {
    Close();
}

void MediaFoundationDecoder::SetMaxOutputSize(std::uint32_t maxWidth, std::uint32_t maxHeight) noexcept {
    if (maxOutWidth_ == maxWidth && maxOutHeight_ == maxHeight) {
        return;
    }
    maxOutWidth_ = maxWidth;
    maxOutHeight_ = maxHeight;
    if (impl_) {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->maxOutW_ = maxWidth;
        impl_->maxOutH_ = maxHeight;
    }
}

bool MediaFoundationDecoder::OpenFile(std::string_view utf8Path) {
    Close();
    if (utf8Path.empty()) {
        openState_ = MediaState::Failed;
        lastError_ = "Empty media source path.";
        return false;
    }
    if (!AcquireMf()) {
        openState_ = MediaState::Failed;
        lastError_ = "MFStartup failed.";
        return false;
    }
    impl_->mfAcquired = true;

    const std::wstring wpath = Utf8ToWide(utf8Path);
    if (wpath.empty()) {
        Close();
        openState_ = MediaState::Failed;
        lastError_ = "Invalid UTF-8 media path.";
        return false;
    }

    auto tryOpen = [&](bool useD3d, std::string& outErr) -> bool {
        SafeRelease(impl_->reader);
        if (useD3d) {
            if (!impl_->InitD3D11VideoDevice()) {
                return false;
            }
        } else {
            impl_->ReleaseD3D11();
        }
        IMFAttributes* attrs = nullptr;
        (void)MFCreateAttributes(&attrs, 2u);
        if (attrs) {
            (void)attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            if (useD3d && impl_->dxgiManager) {
                // MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING conflicts with MF_SOURCE_READER_D3D_MANAGER;
                // GPU scaling and NV12->RGBA conversion are handled by ID3D11VideoProcessor.
                (void)attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, impl_->dxgiManager);
            } else {
                (void)attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            }
        }
        const HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), attrs, &impl_->reader);
        SafeRelease(attrs);
        if (FAILED(hr) || !impl_->reader) {
            outErr = HrToString("MFCreateSourceReaderFromURL", hr);
            return false;
        }
        if (!impl_->ConfigureVideo(width_, height_, outErr)) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(impl_->mutex_);
            impl_->maxOutW_ = maxOutWidth_;
            impl_->maxOutH_ = maxOutHeight_;
        }
        // Decode poster frame synchronously so open fails visibly instead of returning silent texId=0.
        if (!impl_->ReadNextVideoFrame(true)) {
            outErr = impl_->lastReadError.empty()
                ? "Failed to decode initial video frame."
                : impl_->lastReadError;
            return false;
        }
        return true;
    };

    std::string cfgErr;
    bool opened = tryOpen(true, cfgErr);
    if (!opened) {
        cfgErr.clear();
        impl_->videoEos = false;
        impl_->hasDecodedFirst = false;
        impl_->lastReadError.clear();
        opened = tryOpen(false, cfgErr);
    }
    if (!opened) {
        Close();
        openState_ = MediaState::Failed;
        lastError_ = cfgErr;
        return false;
    }
    impl_->TryConfigureAudio(hasAudio_, volume_, muted_);
    durationSec_ = impl_->QueryDuration();
    openState_ = MediaState::Stopped;
    lastError_.clear();

    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->maxOutW_ = maxOutWidth_;
        impl_->maxOutH_ = maxOutHeight_;
        impl_->looping_ = looping_;
        impl_->volume_ = volume_;
        impl_->muted_ = muted_;
        impl_->speedRatio_ = speedRatio_;
        impl_->state_ = MediaState::Stopped;
    }
    impl_->StartWorker();
    return true;
}

bool MediaFoundationDecoder::OpenMemory(const std::uint8_t* bytes, std::size_t byteSize, std::string_view) {
    Close();
    if (!bytes || byteSize == 0u) {
        openState_ = MediaState::Failed;
        lastError_ = "Empty in-memory media buffer.";
        return false;
    }
    if (!AcquireMf()) {
        openState_ = MediaState::Failed;
        lastError_ = "MFStartup failed.";
        return false;
    }
    impl_->mfAcquired = true;

    impl_->memIStream = SHCreateMemStream(bytes, static_cast<UINT>(byteSize));
    if (!impl_->memIStream) {
        Close();
        openState_ = MediaState::Failed;
        lastError_ = "SHCreateMemStream failed.";
        return false;
    }
    HRESULT hr = MFCreateMFByteStreamOnStream(impl_->memIStream, &impl_->memByteStream);
    if (FAILED(hr) || !impl_->memByteStream) {
        const std::string err = HrToString("MFCreateMFByteStreamOnStream", hr);
        Close();
        openState_ = MediaState::Failed;
        lastError_ = err;
        return false;
    }

    auto tryOpen = [&](bool useD3d, std::string& outErr) -> bool {
        SafeRelease(impl_->reader);
        if (useD3d) {
            if (!impl_->InitD3D11VideoDevice()) {
                return false;
            }
        } else {
            impl_->ReleaseD3D11();
        }
        LARGE_INTEGER zero{};
        (void)impl_->memIStream->Seek(zero, STREAM_SEEK_SET, nullptr);
        IMFAttributes* attrs = nullptr;
        (void)MFCreateAttributes(&attrs, 2u);
        if (attrs) {
            (void)attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            if (useD3d && impl_->dxgiManager) {
                // MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING conflicts with MF_SOURCE_READER_D3D_MANAGER;
                // GPU scaling and NV12->RGBA conversion are handled by ID3D11VideoProcessor.
                (void)attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, impl_->dxgiManager);
            } else {
                (void)attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            }
        }
        const HRESULT openHr = MFCreateSourceReaderFromByteStream(impl_->memByteStream, attrs, &impl_->reader);
        SafeRelease(attrs);
        if (FAILED(openHr) || !impl_->reader) {
            outErr = HrToString("MFCreateSourceReaderFromByteStream", openHr);
            return false;
        }
        if (!impl_->ConfigureVideo(width_, height_, outErr)) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(impl_->mutex_);
            impl_->maxOutW_ = maxOutWidth_;
            impl_->maxOutH_ = maxOutHeight_;
        }
        // Decode poster frame synchronously so open fails visibly instead of returning silent texId=0.
        if (!impl_->ReadNextVideoFrame(true)) {
            outErr = impl_->lastReadError.empty()
                ? "Failed to decode initial video frame."
                : impl_->lastReadError;
            return false;
        }
        return true;
    };

    std::string cfgErr;
    bool opened = tryOpen(true, cfgErr);
    if (!opened) {
        cfgErr.clear();
        impl_->videoEos = false;
        impl_->hasDecodedFirst = false;
        impl_->lastReadError.clear();
        opened = tryOpen(false, cfgErr);
    }
    if (!opened) {
        Close();
        openState_ = MediaState::Failed;
        lastError_ = cfgErr;
        return false;
    }
    impl_->TryConfigureAudio(hasAudio_, volume_, muted_);
    durationSec_ = impl_->QueryDuration();
    openState_ = MediaState::Stopped;
    lastError_.clear();

    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->maxOutW_ = maxOutWidth_;
        impl_->maxOutH_ = maxOutHeight_;
        impl_->looping_ = looping_;
        impl_->volume_ = volume_;
        impl_->muted_ = muted_;
        impl_->speedRatio_ = speedRatio_;
        impl_->state_ = MediaState::Stopped;
    }
    impl_->StartWorker();
    return true;
}

void MediaFoundationDecoder::Close() noexcept {
    if (impl_) {
        impl_->CloseAll();
    }
    width_ = 0u;
    height_ = 0u;
    durationSec_ = 0.0;
    hasAudio_ = false;
    if (openState_ != MediaState::Failed) {
        openState_ = MediaState::Stopped;
    }
}

void MediaFoundationDecoder::Play() noexcept {
    if (!impl_ || !impl_->reader || openState_ == MediaState::Failed) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (impl_->state_ == MediaState::Ended) {
            impl_->hasSeekRequest_ = true;
            impl_->seekTargetSec_ = 0.0;
            impl_->positionSec_ = 0.0;
        }
        impl_->playStartPosSec_ = impl_->positionSec_;
        impl_->playStartWall_ = std::chrono::steady_clock::now();
        impl_->playing_ = true;
        impl_->state_ = MediaState::Playing;
    }
    openState_ = MediaState::Playing;
    impl_->cv_.notify_all();
}

void MediaFoundationDecoder::Pause() noexcept {
    if (!impl_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (impl_->state_ != MediaState::Playing) {
            return;
        }
        const double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - impl_->playStartWall_).count();
        impl_->positionSec_ = impl_->playStartPosSec_ + std::max(0.0, elapsed) * static_cast<double>(impl_->speedRatio_);
        impl_->playing_ = false;
        impl_->state_ = MediaState::Paused;
    }
    openState_ = MediaState::Paused;
    impl_->cv_.notify_all();
}

void MediaFoundationDecoder::Stop() noexcept {
    if (!impl_ || !impl_->reader) {
        openState_ = MediaState::Stopped;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->playing_ = false;
        impl_->stopToZeroRequest_ = true;
        impl_->positionSec_ = 0.0;
        impl_->playStartPosSec_ = 0.0;
        impl_->state_ = MediaState::Stopped;
    }
    openState_ = MediaState::Stopped;
    impl_->cv_.notify_all();
}

bool MediaFoundationDecoder::Seek(double seconds) noexcept {
    if (!impl_ || !impl_->reader) {
        return false;
    }
    const double clamped = durationSec_ > 0.0 ? std::clamp(seconds, 0.0, durationSec_) : std::max(0.0, seconds);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->hasSeekRequest_ = true;
        impl_->seekTargetSec_ = clamped;
        impl_->positionSec_ = clamped;
        impl_->playStartPosSec_ = clamped;
        impl_->playStartWall_ = std::chrono::steady_clock::now();
        if (impl_->state_ == MediaState::Ended) {
            impl_->state_ = MediaState::Paused;
            openState_ = MediaState::Paused;
        }
    }
    impl_->cv_.notify_all();
    return true;
}

void MediaFoundationDecoder::SetLooping(bool looping) noexcept {
    looping_ = looping;
    if (impl_) {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->looping_ = looping;
    }
}

void MediaFoundationDecoder::SetVolume(float volume) noexcept {
    volume_ = std::clamp(volume, 0.0f, 1.0f);
    if (impl_) {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex_);
            impl_->volume_ = volume_;
            impl_->volumeDirty_ = true;
        }
        impl_->cv_.notify_all();
    }
}

void MediaFoundationDecoder::SetMuted(bool muted) noexcept {
    muted_ = muted;
    if (impl_) {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex_);
            impl_->muted_ = muted;
            impl_->volumeDirty_ = true;
        }
        impl_->cv_.notify_all();
    }
}

void MediaFoundationDecoder::SetSpeedRatio(float speedRatio) noexcept {
    speedRatio_ = std::isfinite(speedRatio) ? std::clamp(speedRatio, 0.1f, 8.0f) : 1.0f;
    if (impl_) {
        std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (impl_->playing_) {
            const double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - impl_->playStartWall_).count();
            impl_->playStartPosSec_ = impl_->playStartPosSec_ + std::max(0.0, elapsed) * static_cast<double>(impl_->speedRatio_);
            impl_->playStartWall_ = std::chrono::steady_clock::now();
        }
        impl_->speedRatio_ = speedRatio_;
    }
}

MediaState MediaFoundationDecoder::State() const noexcept {
    if (openState_ == MediaState::Failed) {
        return MediaState::Failed;
    }
    if (!impl_) {
        return openState_;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    return impl_->state_;
}

double MediaFoundationDecoder::PositionSeconds() const noexcept {
    if (!impl_) {
        return 0.0;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    return impl_->positionSec_;
}

bool MediaFoundationDecoder::Step(double) {
    if (!impl_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    return impl_->hasPendingFrame;
}

bool MediaFoundationDecoder::ConsumeFrame(
    std::uint32_t& outWidth,
    std::uint32_t& outHeight,
    std::vector<std::uint8_t>& outRgba) noexcept {
    if (!impl_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (!impl_->hasPendingFrame) {
        return false;
    }
    outWidth = impl_->pendingWidth;
    outHeight = impl_->pendingHeight;
    outRgba = std::move(impl_->pendingRgba);
    impl_->pendingRgba.clear();
    impl_->hasPendingFrame = false;
    return outWidth > 0u && outHeight > 0u && !outRgba.empty();
}

void MediaFoundationDecoder::RecycleFrameBuffer(std::vector<std::uint8_t>&& buffer) noexcept {
    if (!impl_ || buffer.empty()) {
        return;
    }
    buffer.clear();
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (impl_->recycledRgba.capacity() < buffer.capacity()) {
        impl_->recycledRgba = std::move(buffer);
    }
}

} // namespace aero::media

#endif // _WIN32
