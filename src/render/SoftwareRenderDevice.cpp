#include "aero/render/SoftwareRenderDevice.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "aero/asset/GradientBrush.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/SoftwareRasterizer.hpp"
#include "aero/render/UIResourceStore.hpp"

namespace aero {

namespace {

constexpr std::size_t kQuadAlignBytes = 4u * sizeof(AeroVertex); // 96 bytes

[[nodiscard]] std::uint8_t FloatToU8(float v) noexcept {
    if (!std::isfinite(v) || v <= 0.0f) {
        return 0u;
    }
    if (v >= 1.0f) {
        return 255u;
    }
    return static_cast<std::uint8_t>(v * 255.0f + 0.5f);
}

[[nodiscard]] float Median3(float a, float b, float c) noexcept {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

[[nodiscard]] float SmoothStep(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) {
        return x >= edge0 ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] Color ReadTextureTexel(
    const std::vector<std::uint8_t>& pixels,
    TextureFormat fmt,
    std::uint32_t width,
    std::uint32_t x,
    std::uint32_t y,
    bool decodeSrgb) noexcept {
    const std::size_t idx = static_cast<std::size_t>(y) * width + x;
    constexpr float kInv255 = 1.0f / 255.0f;
    Color out{0.0f, 0.0f, 0.0f, 1.0f};
    switch (fmt) {
        case TextureFormat::R8_UNORM: {
            if (idx < pixels.size()) {
                const float v = static_cast<float>(pixels[idx]) * kInv255;
                out = Color{1.0f, 1.0f, 1.0f, v};
            }
            break;
        }
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                out.b = static_cast<float>(pixels[off + 0u]) * kInv255;
                out.g = static_cast<float>(pixels[off + 1u]) * kInv255;
                out.r = static_cast<float>(pixels[off + 2u]) * kInv255;
                out.a = static_cast<float>(pixels[off + 3u]) * kInv255;
            }
            break;
        }
        case TextureFormat::RGBA16F: {
            const std::size_t off = idx * 8u;
            if (off + 7u < pixels.size()) {
                std::uint16_t h[4]{};
                std::memcpy(h, pixels.data() + off, 8u);
                out.r = HalfToFloat(h[0]);
                out.g = HalfToFloat(h[1]);
                out.b = HalfToFloat(h[2]);
                out.a = HalfToFloat(h[3]);
            }
            break;
        }
        case TextureFormat::RGB10A2_UNORM: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                std::uint32_t word = 0u;
                std::memcpy(&word, pixels.data() + off, 4u);
                out.r = static_cast<float>(word & 0x3FFu) / 1023.0f;
                out.g = static_cast<float>((word >> 10u) & 0x3FFu) / 1023.0f;
                out.b = static_cast<float>((word >> 20u) & 0x3FFu) / 1023.0f;
                out.a = static_cast<float>((word >> 30u) & 0x3u) / 3.0f;
            }
            break;
        }
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        default: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                out.r = static_cast<float>(pixels[off + 0u]) * kInv255;
                out.g = static_cast<float>(pixels[off + 1u]) * kInv255;
                out.b = static_cast<float>(pixels[off + 2u]) * kInv255;
                out.a = static_cast<float>(pixels[off + 3u]) * kInv255;
            }
            break;
        }
    }
    if (decodeSrgb || IsSrgbTextureFormat(fmt)) {
        out.r = SrgbChannelToLinear(out.r);
        out.g = SrgbChannelToLinear(out.g);
        out.b = SrgbChannelToLinear(out.b);
    }
    return out;
}

void WriteTextureTexel(
    std::vector<std::uint8_t>& pixels,
    TextureFormat fmt,
    std::uint32_t width,
    std::uint32_t x,
    std::uint32_t y,
    const Color& c) noexcept {
    const std::size_t idx = static_cast<std::size_t>(y) * width + x;
    const Color encoded = IsSrgbTextureFormat(fmt) ? LinearColorToSrgb(c) : c;
    switch (fmt) {
        case TextureFormat::R8_UNORM: {
            if (idx < pixels.size()) {
                pixels[idx] = FloatToU8(encoded.a);
            }
            break;
        }
        case TextureFormat::BGRA8_UNORM:
        case TextureFormat::BGRA8_SRGB: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                pixels[off + 0u] = FloatToU8(encoded.b);
                pixels[off + 1u] = FloatToU8(encoded.g);
                pixels[off + 2u] = FloatToU8(encoded.r);
                pixels[off + 3u] = FloatToU8(encoded.a);
            }
            break;
        }
        case TextureFormat::RGBA16F: {
            const std::size_t off = idx * 8u;
            if (off + 7u < pixels.size()) {
                const std::uint16_t h[4]{
                    FloatToHalf(encoded.r),
                    FloatToHalf(encoded.g),
                    FloatToHalf(encoded.b),
                    FloatToHalf(encoded.a)};
                std::memcpy(pixels.data() + off, h, 8u);
            }
            break;
        }
        case TextureFormat::RGB10A2_UNORM: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                const std::uint32_t word = PackRgb10A2Unorm(encoded);
                std::memcpy(pixels.data() + off, &word, 4u);
            }
            break;
        }
        case TextureFormat::RGBA8_UNORM:
        case TextureFormat::RGBA8_SRGB:
        default: {
            const std::size_t off = idx * 4u;
            if (off + 3u < pixels.size()) {
                pixels[off + 0u] = FloatToU8(encoded.r);
                pixels[off + 1u] = FloatToU8(encoded.g);
                pixels[off + 2u] = FloatToU8(encoded.b);
                pixels[off + 3u] = FloatToU8(encoded.a);
            }
            break;
        }
    }
}

[[nodiscard]] Color BlendColors(
    const Color& dst,
    const Color& srcRgb,
    float srcAlpha,
    BlendingMode mode) noexcept {
    const float a = std::clamp(srcAlpha, 0.0f, 1.0f);
    if (a <= 1e-4f) {
        return dst;
    }
    float br = srcRgb.r;
    float bg = srcRgb.g;
    float bb = srcRgb.b;
    if (mode == BlendingMode::Multiply) {
        br = srcRgb.r * dst.r;
        bg = srcRgb.g * dst.g;
        bb = srcRgb.b * dst.b;
    } else if (mode == BlendingMode::Screen) {
        br = 1.0f - (1.0f - srcRgb.r) * (1.0f - dst.r);
        bg = 1.0f - (1.0f - srcRgb.g) * (1.0f - dst.g);
        bb = 1.0f - (1.0f - srcRgb.b) * (1.0f - dst.b);
    } else if (mode == BlendingMode::Additive) {
        return Color{
            std::clamp(dst.r + srcRgb.r * a, 0.0f, 1.0f),
            std::clamp(dst.g + srcRgb.g * a, 0.0f, 1.0f),
            std::clamp(dst.b + srcRgb.b * a, 0.0f, 1.0f),
            std::clamp(dst.a + a * (1.0f - dst.a), 0.0f, 1.0f)};
    }
    const float invA = 1.0f - a;
    return Color{
        br * a + dst.r * invA,
        bg * a + dst.g * invA,
        bb * a + dst.b * invA,
        a + dst.a * invA};
}

[[nodiscard]] std::uint32_t PlasmaHashLattice3D(int ix, int iy, int iz, std::uint32_t seed) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(ix) * 374761393u +
                      static_cast<std::uint32_t>(iy) * 668265263u +
                      static_cast<std::uint32_t>(iz) * 2147483647u +
                      seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

[[nodiscard]] float PlasmaGrad3D(std::uint32_t h, float x, float y, float z) noexcept {
    switch (h & 15u) {
        case 0u:  return  x + y;
        case 1u:  return -x + y;
        case 2u:  return  x - y;
        case 3u:  return -x - y;
        case 4u:  return  x + z;
        case 5u:  return -x + z;
        case 6u:  return  x - z;
        case 7u:  return -x - z;
        case 8u:  return  y + z;
        case 9u:  return -y + z;
        case 10u: return  y - z;
        case 11u: return -y - z;
        case 12u: return  y + x;
        case 13u: return -y + z;
        case 14u: return  y - x;
        default:  return -y - z;
    }
}

[[nodiscard]] float PlasmaPerlin3D(float x, float y, float z, std::uint32_t seed) noexcept {
    const float flX = std::floor(x);
    const float flY = std::floor(y);
    const float flZ = std::floor(z);
    const int x0 = static_cast<int>(flX);
    const int y0 = static_cast<int>(flY);
    const int z0 = static_cast<int>(flZ);
    const float fx = x - flX;
    const float fy = y - flY;
    const float fz = z - flZ;
    const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    const float uy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
    const float uz = fz * fz * fz * (fz * (fz * 6.0f - 15.0f) + 10.0f);
    auto lrp = [](float a, float b, float t) noexcept -> float { return a + (b - a) * t; };
    const float n000 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0,     z0,     seed), fx,        fy,        fz);
    const float n100 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0,     z0,     seed), fx - 1.0f, fy,        fz);
    const float n010 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0 + 1, z0,     seed), fx,        fy - 1.0f, fz);
    const float n110 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0 + 1, z0,     seed), fx - 1.0f, fy - 1.0f, fz);
    const float n001 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0,     z0 + 1, seed), fx,        fy,        fz - 1.0f);
    const float n101 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0,     z0 + 1, seed), fx - 1.0f, fy,        fz - 1.0f);
    const float n011 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0 + 1, z0 + 1, seed), fx,        fy - 1.0f, fz - 1.0f);
    const float n111 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0 + 1, z0 + 1, seed), fx - 1.0f, fy - 1.0f, fz - 1.0f);
    const float nx00 = lrp(n000, n100, ux);
    const float nx10 = lrp(n010, n110, ux);
    const float nx01 = lrp(n001, n101, ux);
    const float nx11 = lrp(n011, n111, ux);
    return lrp(lrp(nx00, nx10, uy), lrp(nx01, nx11, uy), uz);
}

[[nodiscard]] Color EvaluatePlasmaBrushPixel(
    const float* cb16,
    float su,
    float sv,
    float maskAlpha,
    const Color& tintColor) noexcept {
    const float sx = std::max(4.0f, cb16[0]);
    const float sy = std::max(4.0f, cb16[1]);
    const float timeSec = cb16[2];
    const float seedF = cb16[3];
    const float baseR = cb16[4];
    const float baseG = cb16[5];
    const float baseB = cb16[6];
    const float baseA = cb16[7];
    const float vw = std::clamp(cb16[8], 32.0f, 512.0f);
    const float vh = std::clamp(cb16[9], 16.0f, 512.0f);
    const bool tileWrap = cb16[10] > 0.5f;
    float normX = su * cb16[14] + cb16[12];
    float normY = sv * cb16[15] + cb16[13];
    if (tileWrap) {
        normX -= std::floor(normX);
        normY -= std::floor(normY);
    } else if (normX < 0.0f || normX > 1.0f || normY < 0.0f || normY > 1.0f) {
        return Color{0.0f, 0.0f, 0.0f, 0.0f};
    }
    const float pxF = std::clamp(normX * vw - 0.5f, 0.0f, std::max(0.0f, vw - 1.0f));
    const float pyF = std::clamp(normY * vh - 0.5f, 0.0f, std::max(0.0f, vh - 1.0f));
    const std::uint32_t seedU = static_cast<std::uint32_t>(static_cast<int>(std::floor(seedF + 0.5f)));
    const float seedOx = static_cast<float>((seedU * 17u) % 997u) * 0.37f;
    const float seedOy = static_cast<float>((seedU * 31u) % 997u) * 0.43f;
    const float invSx = 0.88f / sx;
    const float invSy = 0.88f / sy;
    const float tz = timeSec * 0.55f;
    const float x = (pxF + 0.5f) * invSx + seedOx + timeSec * 0.35f;
    const float y = (pyF + 0.5f) * invSy + seedOy - timeSec * 0.18f;
    const float wx = PlasmaPerlin3D(x * 0.65f, y * 0.65f, tz * 0.80f, seedU * 3u + 11u);
    const float wy = PlasmaPerlin3D(x * 0.65f + 13.7f, y * 0.65f + 7.3f, tz * 0.80f + 5.1f, seedU * 5u + 29u);
    const float n0 = PlasmaPerlin3D(x + wx * 0.60f, y + wy * 0.60f, tz, seedU * 7u + 53u);
    const float n1 = 0.10f * PlasmaPerlin3D(x * 1.40f - wx * 0.20f, y * 1.40f + wy * 0.20f, tz * 1.20f + 9.4f, seedU * 11u + 97u);
    const float field = n0 + n1;
    const float band = std::fabs(std::sin(field * 3.5f + 0.40f));
    const float haloRaw = std::clamp(1.0f - band / 0.68f, 0.0f, 1.0f);
    const float halo = haloRaw * haloRaw * (3.0f - 2.0f * haloRaw);
    const float plasmaAlpha = std::clamp(halo * 1.15f, 0.0f, 1.0f);
    const float boost = 1.0f + 0.35f * halo;
    const float coreT = std::clamp(1.0f - band / 0.28f, 0.0f, 1.0f);
    const float hotCore = coreT * coreT * (3.0f - 2.0f * coreT) * 0.42f;
    const float cR = std::clamp(baseR * boost, 0.0f, 1.0f);
    const float cG = std::clamp(baseG * boost, 0.0f, 1.0f);
    const float cB = std::clamp(baseB * boost, 0.0f, 1.0f);
    const float outR = (cR + (1.0f - cR) * hotCore) * tintColor.r;
    const float outG = (cG + (1.0f - cG) * hotCore) * tintColor.g;
    const float outB = (cB + (1.0f - cB) * hotCore) * tintColor.b;
    const float outA = std::clamp(baseA * plasmaAlpha, 0.0f, 1.0f) * maskAlpha * tintColor.a;
    return Color{outR, outG, outB, outA};
}

} // namespace

SoftwareRenderDevice::SoftwareRenderDevice() noexcept {
    caps_.ndcYUp = false;
    caps_.ndcZZeroToOne = true;
    caps_.textureOriginTopLeft = true;
    caps_.supportsDynamicRendering = true;
    caps_.supportsBindless = false;
    caps_.supportsHdrScRgb = true;
    caps_.supportsHdrPq10 = true;
    caps_.supportsPersistentMap = true;
    caps_.supportsBc1To3 = false;
    caps_.supportsBc4To5 = false;
    caps_.supportsBc6To7 = false;
    caps_.supportsAstc = false;
    caps_.supportsCustomShaders = false;
    caps_.supportsGpuVectorStencil = true;
    caps_.requiresGrayscaleSdfText = false;
    caps_.maxFramesInFlight = kFrameSlotCount;
    caps_.maxTextureSize = 8192u;
}

void SoftwareRenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    std::lock_guard<std::mutex> lock(mutex_);
    activeFrameSlot_ = frameInFlightIndex % kFrameSlotCount;
    lastFrameNumber_ = frameNumber;
    beginFrameGeneration_.fetch_add(1u, std::memory_order_acq_rel);
    vertexRings_[activeFrameSlot_].clear();
    clipWRings_[activeFrameSlot_].clear();
    inFrame_ = true;
    verticesMapped_ = false;
    clipWMapped_ = false;
}

void* SoftwareRenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inFrame_ || byteCount == 0u) {
        outByteOffset = 0u;
        return nullptr;
    }
    auto& ring = vertexRings_[activeFrameSlot_];
    const std::size_t alignedOffset = ((ring.size() + (kQuadAlignBytes - 1u)) / kQuadAlignBytes) * kQuadAlignBytes;
    ring.resize(alignedOffset + byteCount, 0u);
    outByteOffset = alignedOffset;
    verticesMapped_ = true;
    return ring.data() + alignedOffset;
}

void SoftwareRenderDevice::UnmapVertices() {
    std::lock_guard<std::mutex> lock(mutex_);
    verticesMapped_ = false;
}

float* SoftwareRenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!inFrame_ || floatCount == 0u) {
        outFloatOffset = 0u;
        return nullptr;
    }
    auto& ring = clipWRings_[activeFrameSlot_];
    outFloatOffset = ring.size();
    ring.resize(outFloatOffset + floatCount, 1.0f);
    clipWMapped_ = true;
    return ring.data() + outFloatOffset;
}

void SoftwareRenderDevice::UnmapClipW() {
    std::lock_guard<std::mutex> lock(mutex_);
    clipWMapped_ = false;
}

void SoftwareRenderDevice::EndFrame() {
    std::lock_guard<std::mutex> lock(mutex_);
    inFrame_ = false;
    verticesMapped_ = false;
    clipWMapped_ = false;
    activeRt_ = RenderTargetHandle::Invalid();
}

SoftwareRenderDevice::TextureSlot* SoftwareRenderDevice::FindTextureLocked(TextureHandle h) noexcept {
    if (!h.IsValid()) {
        return nullptr;
    }
    const std::uint32_t idx1 = HandleSlotIndex(h.id);
    const std::uint32_t gen = HandleGeneration(h.id);
    if (idx1 == 0u || idx1 > textures_.size()) {
        return nullptr;
    }
    TextureSlot& slot = textures_[idx1 - 1u];
    if (!slot.alive || slot.generation != gen) {
        return nullptr;
    }
    return &slot;
}

const SoftwareRenderDevice::TextureSlot* SoftwareRenderDevice::FindTextureLocked(TextureHandle h) const noexcept {
    return const_cast<SoftwareRenderDevice*>(this)->FindTextureLocked(h);
}

SoftwareRenderDevice::RenderTargetSlot* SoftwareRenderDevice::FindRenderTargetLocked(RenderTargetHandle h) noexcept {
    if (!h.IsValid()) {
        return nullptr;
    }
    const std::uint32_t idx1 = HandleSlotIndex(h.id);
    const std::uint32_t gen = HandleGeneration(h.id);
    if (idx1 == 0u || idx1 > renderTargets_.size()) {
        return nullptr;
    }
    RenderTargetSlot& slot = renderTargets_[idx1 - 1u];
    if (!slot.alive || slot.generation != gen) {
        return nullptr;
    }
    return &slot;
}

const SoftwareRenderDevice::RenderTargetSlot* SoftwareRenderDevice::FindRenderTargetLocked(RenderTargetHandle h) const noexcept {
    return const_cast<SoftwareRenderDevice*>(this)->FindRenderTargetLocked(h);
}

const SoftwareRenderDevice::CustomShaderSlot* SoftwareRenderDevice::FindCustomShaderLocked(CustomShaderHandle h) const noexcept {
    if (!h.IsValid()) {
        return nullptr;
    }
    const std::uint32_t idx1 = HandleSlotIndex(h.id);
    const std::uint32_t gen = HandleGeneration(h.id);
    if (idx1 == 0u || idx1 > customShaders_.size()) {
        return nullptr;
    }
    const CustomShaderSlot& slot = customShaders_[idx1 - 1u];
    if (!slot.alive || slot.generation != gen) {
        return nullptr;
    }
    return &slot;
}

TextureHandle SoftwareRenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    if (desc.width == 0u || desc.height == 0u ||
        desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize ||
        IsCompressedTextureFormat(desc.format)) {
        return TextureHandle::Invalid();
    }
    const std::size_t sliceBytes = ComputeTextureSliceBytes(desc.format, desc.width, desc.height);
    if (sliceBytes == 0u) {
        return TextureHandle::Invalid();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t slotIdx0 = static_cast<std::uint32_t>(textures_.size());
    for (std::uint32_t i = 0u; i < textures_.size(); ++i) {
        if (!textures_[i].alive) {
            slotIdx0 = i;
            break;
        }
    }
    if (slotIdx0 == textures_.size()) {
        textures_.emplace_back();
    }

    TextureSlot& slot = textures_[slotIdx0];
    slot.alive = true;
    slot.desc = desc;
    slot.isExternal = false;
    slot.externalHandle = NativeTextureHandle{};
    slot.pixels.assign(sliceBytes, 0u);
    if (initialData != nullptr) {
        std::memcpy(slot.pixels.data(), initialData, sliceBytes);
    }
    return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
}

void SoftwareRenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    if (!data || region.width == 0u || region.height == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    TextureSlot* slot = FindTextureLocked(tex);
    if (!slot || slot->isExternal || IsCompressedTextureFormat(slot->desc.format)) {
        return;
    }
    if (region.x >= slot->desc.width || region.y >= slot->desc.height) {
        return;
    }
    const std::uint32_t copyW = std::min(region.width, slot->desc.width - region.x);
    const std::uint32_t copyH = std::min(region.height, slot->desc.height - region.y);
    const std::uint32_t bpp = TextureFormatBytesPerPixelOrBlock(slot->desc.format);
    if (bpp == 0u) {
        return;
    }
    const std::size_t srcStride = (rowPitch > 0u)
        ? static_cast<std::size_t>(rowPitch)
        : (static_cast<std::size_t>(region.width) * bpp);
    const std::size_t dstStride = static_cast<std::size_t>(slot->desc.width) * bpp;
    const auto* srcBytes = static_cast<const std::uint8_t*>(data);
    for (std::uint32_t y = 0u; y < copyH; ++y) {
        const std::size_t dstOff =
            static_cast<std::size_t>(region.y + y) * dstStride + static_cast<std::size_t>(region.x) * bpp;
        const std::size_t srcOff = static_cast<std::size_t>(y) * srcStride;
        const std::size_t rowBytes = static_cast<std::size_t>(copyW) * bpp;
        if (dstOff <= slot->pixels.size() && rowBytes <= slot->pixels.size() - dstOff) {
            std::memcpy(slot->pixels.data() + dstOff, srcBytes + srcOff, rowBytes);
        }
    }
}

TextureHandle SoftwareRenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    if (!externalTex.IsValid() ||
        externalTex.backend != BackendKind::Software ||
        externalTex.width == 0u ||
        externalTex.height == 0u) {
        return TextureHandle::Invalid();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t slotIdx0 = static_cast<std::uint32_t>(textures_.size());
    for (std::uint32_t i = 0u; i < textures_.size(); ++i) {
        if (!textures_[i].alive) {
            slotIdx0 = i;
            break;
        }
    }
    if (slotIdx0 == textures_.size()) {
        textures_.emplace_back();
    }
    TextureSlot& slot = textures_[slotIdx0];
    slot.alive = true;
    slot.desc = TextureDesc{};
    slot.desc.width = externalTex.width;
    slot.desc.height = externalTex.height;
    slot.desc.mipLevels = externalTex.mipLevels;
    slot.desc.format = externalTex.format;
    slot.desc.isSrgb = externalTex.isSrgb;
    slot.isExternal = true;
    slot.externalHandle = externalTex;
    slot.pixels.clear();
    return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
}

void SoftwareRenderDevice::DestroyTexture(TextureHandle tex) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    TextureSlot* slot = FindTextureLocked(tex);
    if (!slot) {
        return;
    }
    slot->alive = false;
    slot->generation += 1u;
    slot->isExternal = false;
    slot->externalHandle = NativeTextureHandle{};
    slot->pixels.clear();
    slot->pixels.shrink_to_fit();
}

RenderTargetHandle SoftwareRenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    if (desc.width == 0u || desc.height == 0u ||
        desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
        return RenderTargetHandle::Invalid();
    }
    TextureDesc texDesc{};
    texDesc.width = desc.width;
    texDesc.height = desc.height;
    texDesc.format = desc.format;
    texDesc.isDynamic = true;
    texDesc.isSrgb = IsSrgbTextureFormat(desc.format);
    texDesc.debugName = desc.debugName;
    const TextureHandle backingTex = CreateTexture(texDesc, nullptr);
    if (!backingTex.IsValid()) {
        return RenderTargetHandle::Invalid();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t slotIdx0 = static_cast<std::uint32_t>(renderTargets_.size());
    for (std::uint32_t i = 0u; i < renderTargets_.size(); ++i) {
        if (!renderTargets_[i].alive) {
            slotIdx0 = i;
            break;
        }
    }
    if (slotIdx0 == renderTargets_.size()) {
        renderTargets_.emplace_back();
    }
    RenderTargetSlot& rt = renderTargets_[slotIdx0];
    rt.alive = true;
    rt.desc = desc;
    rt.colorTexture = backingTex;
    return RenderTargetHandle{MakeHandleId(slotIdx0 + 1u, rt.generation)};
}

TextureHandle SoftwareRenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
    return slot ? slot->colorTexture : TextureHandle::Invalid();
}

void SoftwareRenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept {
    TextureHandle texToDestroy = TextureHandle::Invalid();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        if (!slot) {
            return;
        }
        texToDestroy = slot->colorTexture;
        slot->alive = false;
        slot->generation += 1u;
        slot->colorTexture = TextureHandle::Invalid();
        if (activeRt_ == rt) {
            activeRt_ = RenderTargetHandle::Invalid();
        }
        if (defaultRt_ == rt) {
            defaultRt_ = RenderTargetHandle::Invalid();
        }
    }
    if (texToDestroy.IsValid()) {
        DestroyTexture(texToDestroy);
    }
}

CustomShaderHandle SoftwareRenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    if (!ValidateCustomShaderPackage(pkg)) {
        return CustomShaderHandle::Invalid();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint32_t slotIdx0 = static_cast<std::uint32_t>(customShaders_.size());
    for (std::uint32_t i = 0u; i < customShaders_.size(); ++i) {
        if (!customShaders_[i].alive) {
            slotIdx0 = i;
            break;
        }
    }
    if (slotIdx0 == customShaders_.size()) {
        customShaders_.emplace_back();
    }
    CustomShaderSlot& slot = customShaders_[slotIdx0];
    slot.alive = true;
    slot.pkg = pkg;
    return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
}

void SoftwareRenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    if (!handle.IsValid()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint32_t idx1 = HandleSlotIndex(handle.id);
    const std::uint32_t gen = HandleGeneration(handle.id);
    if (idx1 == 0u || idx1 > customShaders_.size()) {
        return;
    }
    CustomShaderSlot& slot = customShaders_[idx1 - 1u];
    if (slot.alive && slot.generation == gen) {
        slot.alive = false;
        slot.generation += 1u;
        slot.pkg = CustomShaderPackage{};
    }
}

void SoftwareRenderDevice::WriteClearColorToTexture(TextureSlot& tex, const Color& clearColor) {
    for (std::uint32_t y = 0u; y < tex.desc.height; ++y) {
        for (std::uint32_t x = 0u; x < tex.desc.width; ++x) {
            WriteTextureTexel(tex.pixels, tex.desc.format, tex.desc.width, x, y, clearColor);
        }
    }
}

Color SoftwareRenderDevice::SampleTextureBilinear(
    const TextureSlot& tex,
    float u,
    float v,
    bool decodeSrgb) noexcept {
    if (tex.pixels.empty() || tex.desc.width == 0u || tex.desc.height == 0u) {
        return Color{1.0f, 1.0f, 1.0f, 1.0f};
    }
    const float cu = std::clamp(u, 0.0f, 1.0f);
    const float cv = std::clamp(v, 0.0f, 1.0f);
    const float tx = cu * static_cast<float>(tex.desc.width) - 0.5f;
    const float ty = cv * static_cast<float>(tex.desc.height) - 0.5f;
    const int maxX = static_cast<int>(tex.desc.width) - 1;
    const int maxY = static_cast<int>(tex.desc.height) - 1;
    const float fx0 = std::floor(tx);
    const float fy0 = std::floor(ty);
    const int x0 = std::clamp(static_cast<int>(fx0), 0, maxX);
    const int y0 = std::clamp(static_cast<int>(fy0), 0, maxY);
    const int x1 = std::min(x0 + 1, maxX);
    const int y1 = std::min(y0 + 1, maxY);
    const float wx = std::clamp(tx - fx0, 0.0f, 1.0f);
    const float wy = std::clamp(ty - fy0, 0.0f, 1.0f);

    const Color c00 = ReadTextureTexel(tex.pixels, tex.desc.format, tex.desc.width, static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y0), decodeSrgb);
    const Color c10 = ReadTextureTexel(tex.pixels, tex.desc.format, tex.desc.width, static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(y0), decodeSrgb);
    const Color c01 = ReadTextureTexel(tex.pixels, tex.desc.format, tex.desc.width, static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y1), decodeSrgb);
    const Color c11 = ReadTextureTexel(tex.pixels, tex.desc.format, tex.desc.width, static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(y1), decodeSrgb);

    auto lerp = [](float a, float b, float t) noexcept -> float { return a + (b - a) * t; };
    const Color top{lerp(c00.r, c10.r, wx), lerp(c00.g, c10.g, wx), lerp(c00.b, c10.b, wx), lerp(c00.a, c10.a, wx)};
    const Color bot{lerp(c01.r, c11.r, wx), lerp(c01.g, c11.g, wx), lerp(c01.b, c11.b, wx), lerp(c01.a, c11.a, wx)};
    return Color{lerp(top.r, bot.r, wy), lerp(top.g, bot.g, wy), lerp(top.b, bot.b, wy), lerp(top.a, bot.a, wy)};
}

void SoftwareRenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    if (ctx.backend != BackendKind::Software) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    RenderTargetSlot* slot = FindRenderTargetLocked(rt);
    if (!slot) {
        return;
    }
    activeRt_ = rt;
    if (clear.clearColor) {
        if (TextureSlot* tex = FindTextureLocked(slot->colorTexture)) {
            WriteClearColorToTexture(*tex, clear.color);
        }
    }
    if (clear.clearStencil) {
        if (const TextureSlot* tex = FindTextureLocked(slot->colorTexture)) {
            slot->stencilPixels.assign(
                static_cast<std::size_t>(tex->desc.width) * static_cast<std::size_t>(tex->desc.height),
                0u);
        } else {
            slot->stencilPixels.clear();
        }
    }
}

void SoftwareRenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    if (ctx.backend != BackendKind::Software) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (activeRt_ == rt) {
        activeRt_ = RenderTargetHandle::Invalid();
    }
}

void SoftwareRenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    if (ctx.backend != BackendKind::Software) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const TextureSlot* src = FindTextureLocked(srcSceneOrRt);
    const RenderTargetSlot* rt = FindRenderTargetLocked(dstRt);
    if (!src || !rt || src->pixels.empty()) {
        return;
    }
    TextureSlot* dst = FindTextureLocked(rt->colorTexture);
    if (!dst || dst->pixels.empty()) {
        return;
    }
    if (srcRect.x >= src->desc.width || srcRect.y >= src->desc.height) {
        return;
    }
    const std::uint32_t copyW = std::min({srcRect.width, src->desc.width - srcRect.x, dst->desc.width});
    const std::uint32_t copyH = std::min({srcRect.height, src->desc.height - srcRect.y, dst->desc.height});
    for (std::uint32_t y = 0u; y < copyH; ++y) {
        for (std::uint32_t x = 0u; x < copyW; ++x) {
            const Color c = ReadTextureTexel(
                src->pixels,
                src->desc.format,
                src->desc.width,
                srcRect.x + x,
                srcRect.y + y,
                false);
            WriteTextureTexel(dst->pixels, dst->desc.format, dst->desc.width, x, y, c);
        }
    }
}

void SoftwareRenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    if (ctx.backend != BackendKind::Software) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (cmd.vertexCount < (cmd.isTriangleList ? 3u : 4u) || cmd.customUserParamBytes > kMaxCustomShaderUserParamBytes) {
        return;
    }
    const CustomShaderSlot* customShaderSlot = nullptr;
    if (cmd.pipeline == RenderPipelineKind::CustomBrush) {
        customShaderSlot = FindCustomShaderLocked(cmd.customShader);
        if (!customShaderSlot ||
            customShaderSlot->pkg.userParamBytes > kMaxCustomShaderUserParamBytes ||
            customShaderSlot->pkg.customTextureSlots > kMaxCustomShaderTextureSlots) {
            return;
        }
    }
    const RenderTargetHandle targetHandle = activeRt_.IsValid() ? activeRt_ : defaultRt_;
    RenderTargetSlot* rt = FindRenderTargetLocked(targetHandle);
    if (!rt) {
        return;
    }
    TextureSlot* dstTex = FindTextureLocked(rt->colorTexture);
    if (!dstTex || dstTex->pixels.empty() || dstTex->desc.width == 0u || dstTex->desc.height == 0u) {
        return;
    }

    const auto& vRing = vertexRings_[activeFrameSlot_];
    const std::size_t vertCountSz = static_cast<std::size_t>(cmd.vertexCount);
    if (vertCountSz > (std::numeric_limits<std::size_t>::max)() / sizeof(AeroVertex)) {
        return;
    }
    const std::size_t neededVertBytes = vertCountSz * sizeof(AeroVertex);
    if (cmd.vertexByteOffset > vRing.size() || neededVertBytes > vRing.size() - cmd.vertexByteOffset) {
        return;
    }

    const auto& cwRing = clipWRings_[activeFrameSlot_];
    const bool useClipW = cmd.hasPerspective3D &&
        cmd.clipWFloatOffset <= cwRing.size() &&
        vertCountSz <= cwRing.size() - cmd.clipWFloatOffset;

    const TextureSlot* uiAtlas = FindTextureLocked(cmd.uiAtlasTex);
    const TextureSlot* imgTex = FindTextureLocked(cmd.imageTex);
    const TextureSlot* auxTex = FindTextureLocked(cmd.auxTex);
    const bool decodeSrgbImg = RequiresSrgbImageView(cmd.outputEncoding);
    const bool isLinearPipeline = (cmd.outputEncoding != OutputColorEncoding::GammaSRGB);

    const std::uint32_t rtWu32 = dstTex->desc.width;
    const std::uint32_t rtHu32 = dstTex->desc.height;
    const int rtW = static_cast<int>(rtWu32);
    const int rtH = static_cast<int>(rtHu32);
    int clipX0 = 0;
    int clipY0 = 0;
    int clipX1 = rtW;
    int clipY1 = rtH;
    if (cmd.scissorActive) {
        if (cmd.scissorRect.x >= rtWu32 || cmd.scissorRect.y >= rtHu32 ||
            cmd.scissorRect.width == 0u || cmd.scissorRect.height == 0u) {
            return;
        }
        const std::uint64_t x0 = cmd.scissorRect.x;
        const std::uint64_t y0 = cmd.scissorRect.y;
        const std::uint64_t x1 = std::min<std::uint64_t>(
            rtWu32,
            static_cast<std::uint64_t>(cmd.scissorRect.x) + static_cast<std::uint64_t>(cmd.scissorRect.width));
        const std::uint64_t y1 = std::min<std::uint64_t>(
            rtHu32,
            static_cast<std::uint64_t>(cmd.scissorRect.y) + static_cast<std::uint64_t>(cmd.scissorRect.height));
        if (x1 <= x0 || y1 <= y0) {
            return;
        }
        clipX0 = static_cast<int>(x0);
        clipY0 = static_cast<int>(y0);
        clipX1 = static_cast<int>(x1);
        clipY1 = static_cast<int>(y1);
    }

    const float effDpiScale = std::clamp(
        (std::isfinite(cmd.dpiScale) && cmd.dpiScale > 0.0f) ? cmd.dpiScale : 1.0f,
        0.25f,
        8.0f);
    const float vertPosScale = (cmd.pipeline == RenderPipelineKind::EffectPostProcess) ? 1.0f : effDpiScale;

    const bool needsStencilBuf = (cmd.stencilMode != StencilBatchMode::None) || cmd.isTriangleList;
    if (needsStencilBuf) {
        const std::size_t neededStencil = static_cast<std::size_t>(rtWu32) * static_cast<std::size_t>(rtHu32);
        if (rt->stencilPixels.size() != neededStencil) {
            rt->stencilPixels.assign(neededStencil, 0u);
        }
    }

    if (cmd.isTriangleList) {
        const std::uint32_t triCount = cmd.vertexCount / 3u;
        const bool evenOdd = (cmd.stencilMode == StencilBatchMode::FillEvenOdd);
        const std::uint8_t clipMask = cmd.stencilClipMask;
        std::uint8_t* stBuf = rt->stencilPixels.data();
        for (std::uint32_t ti = 0u; ti < triCount; ++ti) {
            AeroVertex tri[3]{};
            std::memcpy(
                tri,
                vRing.data() + cmd.vertexByteOffset + static_cast<std::size_t>(ti) * 3u * sizeof(AeroVertex),
                sizeof(tri));
            if (vertPosScale != 1.0f) {
                for (AeroVertex& vv : tri) {
                    vv.x *= vertPosScale;
                    vv.y *= vertPosScale;
                }
            }
            if (!std::isfinite(tri[0].x) || !std::isfinite(tri[0].y) ||
                !std::isfinite(tri[1].x) || !std::isfinite(tri[1].y) ||
                !std::isfinite(tri[2].x) || !std::isfinite(tri[2].y)) {
                continue;
            }
            const float signedArea =
                (tri[1].x - tri[0].x) * (tri[2].y - tri[0].y) -
                (tri[1].y - tri[0].y) * (tri[2].x - tri[0].x);
            if (std::fabs(signedArea) <= 1e-6f) {
                continue;
            }
            const int delta = (signedArea > 0.0f) ? 1 : -1;
            const Point p0{tri[0].x, tri[0].y};
            const Point p1 = (signedArea > 0.0f) ? Point{tri[1].x, tri[1].y} : Point{tri[2].x, tri[2].y};
            const Point p2 = (signedArea > 0.0f) ? Point{tri[2].x, tri[2].y} : Point{tri[1].x, tri[1].y};

            const int tMinX = std::clamp(static_cast<int>(std::floor(std::min({p0.x, p1.x, p2.x}))), clipX0, clipX1);
            const int tMaxX = std::clamp(static_cast<int>(std::ceil(std::max({p0.x, p1.x, p2.x}))), clipX0, clipX1);
            const int tMinY = std::clamp(static_cast<int>(std::floor(std::min({p0.y, p1.y, p2.y}))), clipY0, clipY1);
            const int tMaxY = std::clamp(static_cast<int>(std::ceil(std::max({p0.y, p1.y, p2.y}))), clipY0, clipY1);
            if (tMaxX <= tMinX || tMaxY <= tMinY) {
                continue;
            }

            const float e0dx = p1.x - p0.x, e0dy = p1.y - p0.y;
            const float e1dx = p2.x - p1.x, e1dy = p2.y - p1.y;
            const float e2dx = p0.x - p2.x, e2dy = p0.y - p2.y;
            const bool tl0 = (e0dy < 0.0f) || (e0dy == 0.0f && e0dx > 0.0f);
            const bool tl1 = (e1dy < 0.0f) || (e1dy == 0.0f && e1dx > 0.0f);
            const bool tl2 = (e2dy < 0.0f) || (e2dy == 0.0f && e2dx > 0.0f);

            const float startFx = static_cast<float>(tMinX) + 0.5f;
            const int span = tMaxX - tMinX;
            for (int py = tMinY; py < tMaxY; ++py) {
                const float fy = static_cast<float>(py) + 0.5f;
                float w0 = e0dx * (fy - p0.y) - e0dy * (startFx - p0.x);
                float w1 = e1dx * (fy - p1.y) - e1dy * (startFx - p1.x);
                float w2 = e2dx * (fy - p2.y) - e2dy * (startFx - p2.x);
                std::uint8_t* stRow = stBuf +
                    static_cast<std::size_t>(py) * static_cast<std::size_t>(rtWu32) +
                    static_cast<std::size_t>(tMinX);
                for (int i = 0; i < span; ++i) {
                    if ((w0 > 0.0f || (w0 == 0.0f && tl0)) &&
                        (w1 > 0.0f || (w1 == 0.0f && tl1)) &&
                        (w2 > 0.0f || (w2 == 0.0f && tl2))) {
                        const std::uint8_t s = stRow[i];
                        if (clipMask == 0u || (s & clipMask) == clipMask) {
                            if (evenOdd) {
                                stRow[i] = static_cast<std::uint8_t>((s & 0xE0u) | ((s ^ 1u) & 0x1Fu));
                            } else {
                                stRow[i] = static_cast<std::uint8_t>((s & 0xE0u) | ((static_cast<int>(s & 0x1Fu) + delta) & 0x1F));
                            }
                        }
                    }
                    w0 -= e0dy;
                    w1 -= e1dy;
                    w2 -= e2dy;
                }
            }
        }
        return;
    }

    if (cmd.stencilMode == StencilBatchMode::PromoteWindingToClip ||
        cmd.stencilMode == StencilBatchMode::ClearClipBit) {
        const std::uint32_t qCount = cmd.vertexCount / 4u;
        const std::uint8_t bit = cmd.stencilClipMask;
        const std::uint8_t keepMask = static_cast<std::uint8_t>(~bit);
        std::uint8_t* stBuf = rt->stencilPixels.data();
        for (std::uint32_t q = 0u; q < qCount; ++q) {
            AeroVertex verts[4]{};
            std::memcpy(
                verts,
                vRing.data() + cmd.vertexByteOffset + static_cast<std::size_t>(q) * 4u * sizeof(AeroVertex),
                sizeof(verts));
            if (vertPosScale != 1.0f) {
                for (AeroVertex& vv : verts) {
                    vv.x *= vertPosScale;
                    vv.y *= vertPosScale;
                }
            }
            const int qx0 = std::clamp(static_cast<int>(std::floor(std::min({verts[0].x, verts[1].x, verts[2].x, verts[3].x}))), clipX0, clipX1);
            const int qx1 = std::clamp(static_cast<int>(std::ceil(std::max({verts[0].x, verts[1].x, verts[2].x, verts[3].x}))), clipX0, clipX1);
            const int qy0 = std::clamp(static_cast<int>(std::floor(std::min({verts[0].y, verts[1].y, verts[2].y, verts[3].y}))), clipY0, clipY1);
            const int qy1 = std::clamp(static_cast<int>(std::ceil(std::max({verts[0].y, verts[1].y, verts[2].y, verts[3].y}))), clipY0, clipY1);
            if (qx1 <= qx0 || qy1 <= qy0) {
                continue;
            }
            const int span = qx1 - qx0;
            if (cmd.stencilMode == StencilBatchMode::PromoteWindingToClip) {
                for (int py = qy0; py < qy1; ++py) {
                    std::uint8_t* stRow = stBuf +
                        static_cast<std::size_t>(py) * static_cast<std::size_t>(rtWu32) +
                        static_cast<std::size_t>(qx0);
                    for (int i = 0; i < span; ++i) {
                        const std::uint8_t s = stRow[i];
                        stRow[i] = ((s & 0x1Fu) != 0u)
                            ? static_cast<std::uint8_t>((s & 0xE0u) | bit)
                            : static_cast<std::uint8_t>(s & 0xE0u);
                    }
                }
            } else {
                for (int py = qy0; py < qy1; ++py) {
                    std::uint8_t* stRow = stBuf +
                        static_cast<std::size_t>(py) * static_cast<std::size_t>(rtWu32) +
                        static_cast<std::size_t>(qx0);
                    for (int i = 0; i < span; ++i) {
                        stRow[i] &= keepMask;
                    }
                }
            }
        }
        return;
    }

    const std::uint32_t quadCount = cmd.vertexCount / 4u;
    for (std::uint32_t q = 0u; q < quadCount; ++q) {
        AeroVertex verts[4]{};
        std::memcpy(
            verts,
            vRing.data() + cmd.vertexByteOffset + static_cast<std::size_t>(q) * 4u * sizeof(AeroVertex),
            sizeof(verts));
        if (vertPosScale != 1.0f) {
            for (AeroVertex& vv : verts) {
                vv.x *= vertPosScale;
                vv.y *= vertPosScale;
            }
        }
        const AeroVertex& v0 = verts[0];
        const AeroVertex& v1 = verts[1];
        const AeroVertex& v2 = verts[2];
        const AeroVertex& v3 = verts[3];

        // Skip degenerate zero-area quads
        const float minX = std::min({v0.x, v1.x, v2.x, v3.x});
        const float maxX = std::max({v0.x, v1.x, v2.x, v3.x});
        const float minY = std::min({v0.y, v1.y, v2.y, v3.y});
        const float maxY = std::max({v0.y, v1.y, v2.y, v3.y});
        if (!(maxX > minX) || !(maxY > minY)) {
            continue;
        }

        const int px0 = std::max(clipX0, static_cast<int>(std::floor(minX)));
        const int py0 = std::max(clipY0, static_cast<int>(std::floor(minY)));
        const int px1 = std::min(clipX1, static_cast<int>(std::ceil(maxX)));
        const int py1 = std::min(clipY1, static_cast<int>(std::ceil(maxY)));
        if (px1 <= px0 || py1 <= py0) {
            continue;
        }

        const float e1x = v1.x - v0.x;
        const float e1y = v1.y - v0.y;
        const float e3x = v3.x - v0.x;
        const float e3y = v3.y - v0.y;
        const float det = e1x * e3y - e1y * e3x;
        if (std::fabs(det) <= 1e-6f) {
            continue;
        }
        const float invDet = 1.0f / det;

        const AeroPrimType prim = DecodeVertexPrimType(v0.primType);
        const Color rawVertColor = Color::FromRgba8(v0.rgba, 1.0f);
        if (cmd.stencilMode != StencilBatchMode::CoverAndZeroWinding && rawVertColor.a <= 1e-4f) {
            continue;
        }
        const Color effVertColor = isLinearPipeline ? SrgbColorToLinear(rawVertColor) : rawVertColor;

        const float localQuadW = std::hypot(e1x, e1y);
        const float localQuadH = std::hypot(e3x, e3y);
        const float quadUnscaledHalfW = std::max(std::fabs(v0.u), std::fabs(v2.u));
        const float quadUnscaledHalfH = std::max(std::fabs(v0.v), std::fabs(v2.v));
        const float quadHalfW = (quadUnscaledHalfW > 1e-4f) ? quadUnscaledHalfW : (localQuadW * 0.5f);
        const float quadHalfH = (quadUnscaledHalfH > 1e-4f) ? quadUnscaledHalfH : (localQuadH * 0.5f);
        const float aaFeather = std::max(1e-4f, (quadHalfW * localQuadH + quadHalfH * localQuadW) * std::fabs(invDet));

        CornerRadius sdfRadii{};
        Thickness sdfBorder{};
        bool sdfHollow = false;
        float sdfPadPx = 0.0f;
        if (prim == AeroPrimType::SdfRoundedRect) {
            UnpackSdfRoundedRectVertexParams(v0.primType, v0.flags, sdfRadii, sdfBorder, sdfHollow);
            const auto sdfMode = static_cast<std::uint16_t>((v0.primType >> 3u) & 0x3u);
            if (sdfMode == 0u) {
                sdfPadPx = static_cast<float>((v0.primType >> 5u) & 0x07FFu) * 0.5f;
            } else if (sdfMode == 1u && (v0.primType & 0x8000u) == 0u && (v0.primType & 0x4000u) != 0u) {
                sdfPadPx = 1.0f;
            } else if (sdfMode == 2u && (v0.primType & 0x8000u) != 0u) {
                sdfPadPx = 1.0f;
            }
        }
        float ellipseStrokePx = 0.0f;
        bool ellipseHollow = false;
        if (prim == AeroPrimType::SdfEllipse) {
            UnpackSdfEllipseParams(v0.flags, ellipseStrokePx, ellipseHollow);
            if ((v0.flags & 0x4000u) != 0u) {
                sdfPadPx = 1.0f;
            }
        }
        float arcStartDeg = 0.0f;
        float arcSweepDeg = 0.0f;
        float arcInnerRatio = 0.0f;
        if (prim == AeroPrimType::SdfRadialArc) {
            UnpackSdfRadialArcParams(v0.flags, arcStartDeg, arcSweepDeg, arcInnerRatio);
        }
        std::uint32_t gradBrushId = 0u;
        float gradRadius = 0.0f;
        bool gradIsEllipse = false;
        GradientEvalPod gradPod{};
        bool hasGradPod = false;
        const GradientBrushRegistry& activeGradReg = resourceStore_
            ? resourceStore_->GradientBrushes()
            : GradientBrushRegistry::Instance();
        if (prim == AeroPrimType::GradientRoundedRect) {
            UnpackGradientRoundedRectVertexParams(v0.primType, v0.flags, gradBrushId, gradRadius, gradIsEllipse);
            if ((v0.flags & 0x4000u) != 0u) {
                sdfPadPx = 1.0f;
            }
            if (gradBrushId != 0u) {
                hasGradPod = activeGradReg.TryGetEvalPod(gradBrushId, gradPod);
            }
        } else if (prim == AeroPrimType::TexturedQuad ||
                   prim == AeroPrimType::MsdfVectorPath ||
                   prim == AeroPrimType::SdfEllipse) {
            gradBrushId = static_cast<std::uint32_t>((v0.primType >> 4u) & 0x0FFFu);
            if (gradBrushId != 0u) {
                hasGradPod = activeGradReg.TryGetEvalPod(gradBrushId, gradPod);
            }
        }

        float w0 = 1.0f, w1 = 1.0f, w2 = 1.0f, w3 = 1.0f;
        if (useClipW) {
            const std::size_t cwBase = cmd.clipWFloatOffset + static_cast<std::size_t>(q) * 4u;
            w0 = std::max(1e-4f, cwRing[cwBase + 0u]);
            w1 = std::max(1e-4f, cwRing[cwBase + 1u]);
            w2 = std::max(1e-4f, cwRing[cwBase + 2u]);
            w3 = std::max(1e-4f, cwRing[cwBase + 3u]);
        }

        for (int py = py0; py < py1; ++py) {
            const float sy = static_cast<float>(py) + 0.5f;
            const float dy = sy - v0.y;
            for (int px = px0; px < px1; ++px) {
                const float sx = static_cast<float>(px) + 0.5f;
                const float dx = sx - v0.x;
                float su = (dx * e3y - dy * e3x) * invDet;
                float sv = (e1x * dy - e1y * dx) * invDet;
                if (su < 0.0f || su >= 1.0f || sv < 0.0f || sv >= 1.0f) {
                    continue;
                }
                if (cmd.stencilMode == StencilBatchMode::CoverAndZeroWinding) {
                    std::uint8_t& stCell = rt->stencilPixels[
                        static_cast<std::size_t>(py) * static_cast<std::size_t>(rtWu32) +
                        static_cast<std::size_t>(px)];
                    const bool hit = ((stCell & 0x1Fu) != 0u);
                    stCell &= 0xE0u;
                    if (!hit) {
                        continue;
                    }
                } else if (cmd.stencilMode == StencilBatchMode::TestClipOnly && cmd.stencilClipMask != 0u) {
                    const std::uint8_t stCell = rt->stencilPixels[
                        static_cast<std::size_t>(py) * static_cast<std::size_t>(rtWu32) +
                        static_cast<std::size_t>(px)];
                    if ((stCell & cmd.stencilClipMask) != cmd.stencilClipMask) {
                        continue;
                    }
                }
                if (useClipW) {
                    if (su >= sv) {
                        const float b0 = (1.0f - su) / w0;
                        const float b1 = (su - sv) / w1;
                        const float b2 = sv / w2;
                        const float sumB = b0 + b1 + b2;
                        if (sumB > 1e-6f) {
                            su = (b1 + b2) / sumB;
                            sv = b2 / sumB;
                        }
                    } else {
                        const float b0 = (1.0f - sv) / w0;
                        const float b2 = su / w2;
                        const float b3 = (sv - su) / w3;
                        const float sumB = b0 + b2 + b3;
                        if (sumB > 1e-6f) {
                            su = b2 / sumB;
                            sv = (b2 + b3) / sumB;
                        }
                    }
                }

                Color srcRgb = effVertColor;
                float coverage = 1.0f;
                bool srcAlreadyPremul = false;

                if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
                    const float u = v0.u + su * (v1.u - v0.u) + sv * (v3.u - v0.u);
                    const float v = v0.v + su * (v1.v - v0.v) + sv * (v3.v - v0.v);
                    const float physX = v0.x + su * (v1.x - v0.x) + sv * (v3.x - v0.x);
                    const float physY = v0.y + su * (v1.y - v0.y) + sv * (v3.y - v0.y);
                    const EffectUniformParams& ep = cmd.effectParams;
                    const float uvMinX = std::min(ep.uvMinX, ep.uvMaxX);
                    const float uvMaxX = std::max(ep.uvMinX, ep.uvMaxX);
                    const float uvMinY = std::min(ep.uvMinY, ep.uvMaxY);
                    const float uvMaxY = std::max(ep.uvMinY, ep.uvMaxY);

                    auto sampleClamped = [&](const TextureSlot* tex, float suCoord, float svCoord) noexcept -> Color {
                        if (!tex) {
                            return Color{0.0f, 0.0f, 0.0f, 0.0f};
                        }
                        return SampleTextureBilinear(
                            *tex,
                            std::clamp(suCoord, uvMinX, uvMaxX),
                            std::clamp(svCoord, uvMinY, uvMaxY),
                            false);
                    };
                    auto sampleInBounds = [&](const TextureSlot* tex, float suCoord, float svCoord) noexcept -> Color {
                        if (!tex || suCoord < uvMinX || suCoord > uvMaxX || svCoord < uvMinY || svCoord > uvMaxY) {
                            return Color{0.0f, 0.0f, 0.0f, 0.0f};
                        }
                        return SampleTextureBilinear(*tex, suCoord, svCoord, false);
                    };

                    Color epOut{0.0f, 0.0f, 0.0f, 0.0f};
                    if (ep.passMode == 10u) {
                        const float hx = ep.texelSizeX;
                        const float hy = ep.texelSizeY;
                        const Color s0 = (ep.paramX > 0.5f) ? sampleClamped(imgTex, u - hx, v - hy) : sampleInBounds(imgTex, u - hx, v - hy);
                        const Color s1 = (ep.paramX > 0.5f) ? sampleClamped(imgTex, u + hx, v - hy) : sampleInBounds(imgTex, u + hx, v - hy);
                        const Color s2 = (ep.paramX > 0.5f) ? sampleClamped(imgTex, u - hx, v + hy) : sampleInBounds(imgTex, u - hx, v + hy);
                        const Color s3 = (ep.paramX > 0.5f) ? sampleClamped(imgTex, u + hx, v + hy) : sampleInBounds(imgTex, u + hx, v + hy);
                        epOut = Color{
                            0.25f * (s0.r + s1.r + s2.r + s3.r),
                            0.25f * (s0.g + s1.g + s2.g + s3.g),
                            0.25f * (s0.b + s1.b + s2.b + s3.b),
                            0.25f * (s0.a + s1.a + s2.a + s3.a)};
                    } else if (ep.passMode == 12u) {
                        const Color src = sampleClamped(imgTex, u, v);
                        float cov = 1.0f;
                        if (ep.maskStopAlphas[3] > 0.5f && auxTex != nullptr) {
                            const float relX = std::clamp((physX - ep.maskGradPts[0]) * ep.maskGradPts[2], 0.0f, 1.0f);
                            const float relY = std::clamp((physY - ep.maskGradPts[1]) * ep.maskGradPts[3], 0.0f, 1.0f);
                            const float maskU = ep.maskStopOffsets[0] + relX * ep.maskStopOffsets[2];
                            const float maskV = ep.maskStopOffsets[1] + relY * ep.maskStopOffsets[3];
                            const Color mtsdf = SampleTextureBilinear(*auxTex, maskU, maskV, false);
                            const float sd = Median3(mtsdf.r, mtsdf.g, mtsdf.b);
                            const float spr = std::max(ep.maskStopAlphas[0], 1.0f);
                            cov = std::clamp((sd - 0.5f) * spr + 0.5f, 0.0f, 1.0f);
                        }
                        const float effMask = std::clamp(cov * ep.maskStopAlphas[2], 0.0f, 1.0f);
                        epOut = Color{src.r * effMask, src.g * effMask, src.b * effMask, src.a * effMask};
                    } else if (ep.passMode == 11u) {
                        const float dpX = physX - ep.maskGradPts[0];
                        const float dpY = physY - ep.maskGradPts[1];
                        const float hU = std::clamp(dpX * ep.maskGradPts[2], uvMinX, uvMaxX);
                        const float hV = std::clamp(dpY * ep.maskGradPts[3], uvMinY, uvMaxY);
                        const float blurA = std::clamp(
                            imgTex ? SampleTextureBilinear(*imgTex, hU, hV, false).a : 0.0f,
                            0.0f,
                            1.0f);
                        const Color src = auxTex
                            ? SampleTextureBilinear(
                                  *auxTex,
                                  std::clamp(u, std::min(ep.maskStopOffsets[0], ep.maskStopOffsets[2]), std::max(ep.maskStopOffsets[0], ep.maskStopOffsets[2])),
                                  std::clamp(v, std::min(ep.maskStopOffsets[1], ep.maskStopOffsets[3]), std::max(ep.maskStopOffsets[1], ep.maskStopOffsets[3])),
                                  false)
                            : Color{0.0f, 0.0f, 0.0f, 0.0f};
                        const float shA = std::clamp(blurA * effVertColor.a, 0.0f, 1.0f);
                        const float invSrcA = 1.0f - std::clamp(src.a, 0.0f, 1.0f);
                        const float op = std::clamp(ep.paramY, 0.0f, 1.0f);
                        epOut = Color{
                            (src.r + effVertColor.r * shA * invSrcA) * op,
                            (src.g + effVertColor.g * shA * invSrcA) * op,
                            (src.b + effVertColor.b * shA * invSrcA) * op,
                            (src.a + shA * invSrcA) * op};
                    } else if (ep.passMode == 1u) {
                        const float radius = std::clamp(ep.paramX, 0.5f, 256.0f);
                        const float sigma = std::max(0.35f, radius * 0.38f);
                        const float stepPx = std::max(1.0f, radius / 12.0f);
                        float ar = 0.0f, ag = 0.0f, ab = 0.0f, aa = 0.0f, wSum = 0.0f;
                        for (int k = -12; k <= 12; ++k) {
                            const float d = static_cast<float>(k) * stepPx;
                            if (std::fabs(d) <= radius + 0.5f) {
                                const float w = std::exp(-0.5f * (d * d) / (sigma * sigma));
                                const Color s = sampleClamped(imgTex, u + ep.texelSizeX * d, v + ep.texelSizeY * d);
                                ar += s.r * w;
                                ag += s.g * w;
                                ab += s.b * w;
                                aa += s.a * w;
                                wSum += w;
                            }
                        }
                        const Color res = (wSum > 0.0f)
                            ? Color{ar / wSum, ag / wSum, ab / wSum, aa / wSum}
                            : sampleClamped(imgTex, u, v);
                        epOut = Color{
                            res.r * effVertColor.a,
                            res.g * effVertColor.a,
                            res.b * effVertColor.a,
                            res.a * effVertColor.a};
                    } else if (ep.passMode == 8u) {
                        const float baseU = u + ep.shadowOffsetU;
                        const float baseV = v + ep.shadowOffsetV;
                        const float radius = std::clamp(ep.paramX, 0.0f, 256.0f);
                        float blurA = 0.0f;
                        if (radius <= 0.5f) {
                            blurA = sampleInBounds(imgTex, baseU, baseV).a;
                        } else {
                            const float sigma = std::max(0.35f, radius * 0.38f);
                            const float stepPx = std::max(1.0f, radius / 12.0f);
                            float accA = 0.0f, wSum = 0.0f;
                            for (int k = -12; k <= 12; ++k) {
                                const float d = static_cast<float>(k) * stepPx;
                                if (std::fabs(d) <= radius + 0.5f) {
                                    const float w = std::exp(-0.5f * (d * d) / (sigma * sigma));
                                    accA += sampleInBounds(imgTex, baseU + ep.texelSizeX * d, baseV + ep.texelSizeY * d).a * w;
                                    wSum += w;
                                }
                            }
                            blurA = (wSum > 0.0f) ? (accA / wSum) : sampleInBounds(imgTex, baseU, baseV).a;
                        }
                        epOut = Color{0.0f, 0.0f, 0.0f, std::clamp(blurA, 0.0f, 1.0f)};
                    } else if (ep.passMode == 9u) {
                        const float radius = std::clamp(ep.paramX, 0.0f, 256.0f);
                        float blurA = 0.0f;
                        if (radius <= 0.5f) {
                            blurA = sampleInBounds(imgTex, u, v).a;
                        } else {
                            const float sigma = std::max(0.35f, radius * 0.38f);
                            const float stepPx = std::max(1.0f, radius / 12.0f);
                            float accA = 0.0f, wSum = 0.0f;
                            for (int k = -12; k <= 12; ++k) {
                                const float d = static_cast<float>(k) * stepPx;
                                if (std::fabs(d) <= radius + 0.5f) {
                                    const float w = std::exp(-0.5f * (d * d) / (sigma * sigma));
                                    accA += sampleInBounds(imgTex, u + ep.texelSizeX * d, v + ep.texelSizeY * d).a * w;
                                    wSum += w;
                                }
                            }
                            blurA = (wSum > 0.0f) ? (accA / wSum) : sampleInBounds(imgTex, u, v).a;
                        }
                        const Color src = sampleClamped(auxTex, u, v);
                        const float shA = std::clamp(blurA * effVertColor.a, 0.0f, 1.0f);
                        const float invSrcA = 1.0f - std::clamp(src.a, 0.0f, 1.0f);
                        const float op = std::clamp(ep.paramY, 0.0f, 1.0f);
                        epOut = Color{
                            (src.r + effVertColor.r * shA * invSrcA) * op,
                            (src.g + effVertColor.g * shA * invSrcA) * op,
                            (src.b + effVertColor.b * shA * invSrcA) * op,
                            (src.a + shA * invSrcA) * op};
                    } else if (ep.passMode == 2u) {
                        const float radius = std::clamp(ep.paramX, 0.5f, 128.0f);
                        const float stepPx = radius / 6.0f;
                        float ar = 0.0f, ag = 0.0f, ab = 0.0f, aa = 0.0f;
                        for (int k = -6; k <= 6; ++k) {
                            const Color s = sampleClamped(imgTex, u + ep.texelSizeX * (static_cast<float>(k) * stepPx),
                                v + ep.texelSizeY * (static_cast<float>(k) * stepPx));
                            ar += s.r;
                            ag += s.g;
                            ab += s.b;
                            aa += s.a;
                        }
                        epOut = Color{
                            (ar / 13.0f) * effVertColor.a,
                            (ag / 13.0f) * effVertColor.a,
                            (ab / 13.0f) * effVertColor.a,
                            (aa / 13.0f) * effVertColor.a};
                    } else if (ep.passMode == 3u) {
                        const float blockPx = std::max(1.5f, ep.paramX);
                        const float cellU = std::max(ep.texelSizeX * blockPx, 1e-6f);
                        const float cellV = std::max(ep.texelSizeY * blockPx, 1e-6f);
                        const float snU = std::min(std::floor((u - uvMinX) / cellU) * cellU + 0.5f * cellU + uvMinX, uvMaxX);
                        const float snV = std::min(std::floor((v - uvMinY) / cellV) * cellV + 0.5f * cellV + uvMinY, uvMaxY);
                        const Color s = sampleClamped(imgTex, snU, snV);
                        epOut = Color{s.r * effVertColor.a, s.g * effVertColor.a, s.b * effVertColor.a, s.a * effVertColor.a};
                    } else {
                        Color c = sampleClamped(imgTex, u, v);
                        if (ep.passMode == 4u) {
                            const float str = std::clamp(ep.paramX, 0.0f, 1.0f);
                            auto lerp1 = [](float a, float b, float t) noexcept { return a + (b - a) * t; };
                            c.r = std::clamp(c.r * lerp1(1.0f, effVertColor.r, str), 0.0f, c.a);
                            c.g = std::clamp(c.g * lerp1(1.0f, effVertColor.g, str), 0.0f, c.a);
                            c.b = std::clamp(c.b * lerp1(1.0f, effVertColor.b, str), 0.0f, c.a);
                        } else if (ep.passMode == 5u) {
                            const float shift = std::clamp(ep.paramX, -64.0f, 64.0f);
                            const Color sR = sampleClamped(imgTex, u - ep.texelSizeX * shift, v - ep.texelSizeY * shift);
                            const Color sB = sampleClamped(imgTex, u + ep.texelSizeX * shift, v + ep.texelSizeY * shift);
                            const float outA = std::max({c.a, sR.a, sB.a});
                            c = Color{std::min(sR.r, outA), std::min(c.g, outA), std::min(sB.b, outA), outA};
                        } else if (ep.passMode == 6u) {
                            const float sat = std::max(0.0f, ep.paramX);
                            if (c.a > 1e-4f) {
                                const float sr = c.r / c.a;
                                const float sg = c.g / c.a;
                                const float sb = c.b / c.a;
                                const float lum = sr * 0.2126f + sg * 0.7152f + sb * 0.0722f;
                                c.r = std::clamp(lum + (sr - lum) * sat, 0.0f, 1.0f) * c.a;
                                c.g = std::clamp(lum + (sg - lum) * sat, 0.0f, 1.0f) * c.a;
                                c.b = std::clamp(lum + (sb - lum) * sat, 0.0f, 1.0f) * c.a;
                            }
                        } else if (ep.passMode == 7u) {
                            if (ep.maskStopCount <= 0) {
                                const float op = std::clamp(ep.paramX, 0.0f, 1.0f);
                                c = Color{c.r * op, c.g * op, c.b * op, c.a * op};
                            } else {
                                const float localX = ep.maskMatRow0[0] * physX + ep.maskMatRow0[1] * physY + ep.maskMatRow0[2];
                                const float localY = ep.maskMatRow1[0] * physX + ep.maskMatRow1[1] * physY + ep.maskMatRow1[2];
                                const float normU = (localX - ep.maskMatRow0[3]) / std::max(1e-4f, ep.maskSizeGrad[0]);
                                const float normV = (localY - ep.maskMatRow1[3]) / std::max(1e-4f, ep.maskSizeGrad[1]);
                                const bool isRadial = (ep.maskSizeGrad[2] >= 1.5f);
                                const float absMap = isRadial ? (ep.maskSizeGrad[2] - 2.0f) : ep.maskSizeGrad[2];
                                const float sampleX = (absMap > 0.5f) ? (normU * ep.maskSizeGrad[0]) : normU;
                                const float sampleY = (absMap > 0.5f) ? (normV * ep.maskSizeGrad[1]) : normV;
                                float rawT = 0.0f;
                                if (isRadial) {
                                    const float rx = (sampleX - ep.maskGradPts[0]) / std::max(ep.maskGradPts[2], 1e-5f);
                                    const float ry = (sampleY - ep.maskGradPts[1]) / std::max(ep.maskGradPts[3], 1e-5f);
                                    rawT = std::hypot(rx, ry);
                                } else {
                                    const float boxW = std::max(1e-4f, ep.maskSizeGrad[0]);
                                    const float boxH = std::max(1e-4f, ep.maskSizeGrad[1]);
                                    const float scX = (absMap > 0.5f) ? 1.0f : boxW;
                                    const float scY = (absMap > 0.5f) ? 1.0f : boxH;
                                    const float p0x = ep.maskGradPts[0] * scX;
                                    const float p0y = ep.maskGradPts[1] * scY;
                                    const float dxG = (ep.maskGradPts[2] - ep.maskGradPts[0]) * scX;
                                    const float dyG = (ep.maskGradPts[3] - ep.maskGradPts[1]) * scY;
                                    const float lenSq = dxG * dxG + dyG * dyG;
                                    const float qx = normU * boxW;
                                    const float qy = normV * boxH;
                                    rawT = (lenSq > 1e-8f)
                                        ? (((qx - p0x) * dxG + (qy - p0y) * dyG) / lenSq)
                                        : 0.0f;
                                }
                                float t01 = std::clamp(rawT, 0.0f, 1.0f);
                                if (ep.maskSizeGrad[3] > 1.5f) {
                                    t01 = std::clamp(rawT - std::floor(rawT), 0.0f, 1.0f);
                                } else if (ep.maskSizeGrad[3] > 0.5f) {
                                    const float m = std::fabs(rawT) - 2.0f * std::floor(std::fabs(rawT) * 0.5f);
                                    t01 = std::clamp((m > 1.0f) ? (2.0f - m) : m, 0.0f, 1.0f);
                                }
                                const int sc = std::min(ep.maskStopCount, 4);
                                float maskA = ep.maskStopAlphas[0];
                                const float lastOff = ep.maskStopOffsets[static_cast<std::size_t>(sc - 1)];
                                const float lastA = ep.maskStopAlphas[static_cast<std::size_t>(sc - 1)];
                                if (t01 <= ep.maskStopOffsets[0] || sc == 1) {
                                    maskA = ep.maskStopAlphas[0];
                                } else if (t01 >= lastOff) {
                                    maskA = lastA;
                                } else {
                                    for (int si = 1; si < sc; ++si) {
                                        if (t01 <= ep.maskStopOffsets[static_cast<std::size_t>(si)]) {
                                            const float o0 = ep.maskStopOffsets[static_cast<std::size_t>(si - 1)];
                                            const float o1 = ep.maskStopOffsets[static_cast<std::size_t>(si)];
                                            const float a0 = ep.maskStopAlphas[static_cast<std::size_t>(si - 1)];
                                            const float a1 = ep.maskStopAlphas[static_cast<std::size_t>(si)];
                                            const float f = (o1 - o0 > 1e-6f) ? std::clamp((t01 - o0) / (o1 - o0), 0.0f, 1.0f) : 0.0f;
                                            maskA = a0 + (a1 - a0) * f;
                                            break;
                                        }
                                    }
                                }
                                const float mEff = std::clamp(maskA * ep.paramX, 0.0f, 1.0f);
                                c = Color{c.r * mEff, c.g * mEff, c.b * mEff, c.a * mEff};
                            }
                        }
                        epOut = Color{
                            c.r * effVertColor.a,
                            c.g * effVertColor.a,
                            c.b * effVertColor.a,
                            c.a * effVertColor.a};
                    }
                    srcRgb = epOut;
                    coverage = epOut.a;
                    srcAlreadyPremul = true;
                } else if (cmd.pipeline == RenderPipelineKind::CustomBrush && customShaderSlot != nullptr) {
                    const float u = v0.u + su * (v1.u - v0.u) + sv * (v3.u - v0.u);
                    const float v = v0.v + su * (v1.v - v0.v) + sv * (v3.v - v0.v);
                    if (customShaderSlot->pkg.shaderKey == kBuiltinPlasmaShaderKey &&
                        cmd.customUserParamBytes >= 64u) {
                        float cb16[16]{};
                        std::memcpy(cb16, cmd.customUserParams.data(), 64u);
                        float maskA = 1.0f;
                        if (cb16[11] > 0.5f && imgTex != nullptr) {
                            maskA = SampleTextureBilinear(*imgTex, u, v, false).a;
                        }
                        const Color pCol = EvaluatePlasmaBrushPixel(cb16, su, sv, maskA, rawVertColor);
                        srcRgb = isLinearPipeline ? SrgbColorToLinear(pCol) : pCol;
                        coverage = 1.0f;
                    } else {
                        if (cmd.customUserParamBytes >= 16u) {
                            float u4[4]{1.0f, 1.0f, 1.0f, 1.0f};
                            std::memcpy(u4, cmd.customUserParams.data(), 16u);
                            Color paramCol{u4[0], u4[1], u4[2], u4[3]};
                            if (isLinearPipeline) {
                                paramCol = SrgbColorToLinear(paramCol);
                            }
                            srcRgb.r *= paramCol.r;
                            srcRgb.g *= paramCol.g;
                            srcRgb.b *= paramCol.b;
                            srcRgb.a *= std::clamp(paramCol.a, 0.0f, 1.0f);
                        }
                        if (imgTex != nullptr) {
                            const Color t0 = SampleTextureBilinear(*imgTex, u, v, decodeSrgbImg);
                            srcRgb.r *= t0.r;
                            srcRgb.g *= t0.g;
                            srcRgb.b *= t0.b;
                            coverage *= t0.a;
                        }
                        if (auxTex != nullptr) {
                            const Color t1 = SampleTextureBilinear(*auxTex, u, v, decodeSrgbImg);
                            srcRgb.r *= t1.r;
                            srcRgb.g *= t1.g;
                            srcRgb.b *= t1.b;
                            coverage *= t1.a;
                        }
                    }
                } else switch (prim) {
                    case AeroPrimType::SolidQuad:
                        break;
                    case AeroPrimType::SdfRoundedRect: {
                        const float localX = (su - 0.5f) * (2.0f * quadHalfW);
                        const float localY = (sv - 0.5f) * (2.0f * quadHalfH);
                        const float boxHalfW = std::max(0.5f, quadHalfW - sdfPadPx);
                        const float boxHalfH = std::max(0.5f, quadHalfH - sdfPadPx);
                        if (sdfHollow) {
                            coverage = EvaluateSdfRoundedBorderCoverage(
                                localX, localY, boxHalfW, boxHalfH, sdfRadii, sdfBorder, aaFeather);
                        } else if (sdfPadPx > 1.05f) {
                            const float r = std::clamp(sdfRadii.topLeft, 0.0f, std::min(boxHalfW, boxHalfH));
                            const float qx = std::fabs(localX) - (boxHalfW - r);
                            const float qy = std::fabs(localY) - (boxHalfH - r);
                            const float dist = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) +
                                               std::min(std::max(qx, qy), 0.0f) - r;
                            const float s = std::max(0.5f, sdfPadPx * 0.145f);
                            const float efT = std::clamp((sdfPadPx - dist) / std::max(1e-4f, sdfPadPx * 0.28f), 0.0f, 1.0f);
                            const float edgeFade = efT * efT * (3.0f - 2.0f * efT);
                            coverage = (1.0f / (1.0f + std::exp(std::clamp(dist / s, -16.0f, 16.0f)))) * edgeFade;
                        } else {
                            coverage = EvaluateSdfRoundedRectCoverage(
                                localX, localY, boxHalfW, boxHalfH, sdfRadii, aaFeather);
                        }
                        if (hasGradPod && coverage > 0.0f) {
                            const float gradU = std::clamp(localX / (2.0f * boxHalfW) + 0.5f, 0.0f, 1.0f);
                            const float gradV = std::clamp(localY / (2.0f * boxHalfH) + 0.5f, 0.0f, 1.0f);
                            Color gc = EvaluateGradientPodAtNormalizedUv(
                                gradPod, gradU, gradV,
                                std::max(1.0f, 2.0f * boxHalfW), std::max(1.0f, 2.0f * boxHalfH));
                            if (isLinearPipeline) {
                                gc = SrgbColorToLinear(gc);
                            }
                            srcRgb.r *= gc.r;
                            srcRgb.g *= gc.g;
                            srcRgb.b *= gc.b;
                            coverage *= std::clamp(gc.a, 0.0f, 1.0f);
                        }
                        break;
                    }
                    case AeroPrimType::SdfEllipse: {
                        const float localX = (su - 0.5f) * (2.0f * quadHalfW);
                        const float localY = (sv - 0.5f) * (2.0f * quadHalfH);
                        const float boxHalfW = std::max(0.5f, quadHalfW - sdfPadPx);
                        const float boxHalfH = std::max(0.5f, quadHalfH - sdfPadPx);
                        coverage = EvaluateSdfEllipseCoverage(
                            localX, localY, boxHalfW, boxHalfH, ellipseStrokePx, ellipseHollow, aaFeather);
                        if (hasGradPod && coverage > 0.0f) {
                            const float gradU = std::clamp(localX / (2.0f * boxHalfW) + 0.5f, 0.0f, 1.0f);
                            const float gradV = std::clamp(localY / (2.0f * boxHalfH) + 0.5f, 0.0f, 1.0f);
                            Color gc = EvaluateGradientPodAtNormalizedUv(
                                gradPod, gradU, gradV,
                                std::max(1.0f, 2.0f * boxHalfW), std::max(1.0f, 2.0f * boxHalfH));
                            if (isLinearPipeline) {
                                gc = SrgbColorToLinear(gc);
                            }
                            srcRgb.r *= gc.r;
                            srcRgb.g *= gc.g;
                            srcRgb.b *= gc.b;
                            coverage *= std::clamp(gc.a, 0.0f, 1.0f);
                        }
                        break;
                    }
                    case AeroPrimType::SdfRadialArc: {
                        const float localX = (su - 0.5f) * (2.0f * quadHalfW);
                        const float localY = (sv - 0.5f) * (2.0f * quadHalfH);
                        coverage = EvaluateSdfRadialArcCoverage(
                            localX, localY, quadHalfW, quadHalfH, arcStartDeg, arcSweepDeg, arcInnerRatio, aaFeather);
                        break;
                    }
                    case AeroPrimType::TexturedQuad: {
                        const float u = v0.u + su * (v1.u - v0.u) + sv * (v3.u - v0.u);
                        const float v = v0.v + su * (v1.v - v0.v) + sv * (v3.v - v0.v);
                        if (hasGradPod) {
                            Color gc = EvaluateGradientPodAtNormalizedUv(
                                gradPod, std::clamp(su, 0.0f, 1.0f), std::clamp(sv, 0.0f, 1.0f),
                                std::max(1.0f, localQuadW), std::max(1.0f, localQuadH));
                            if (isLinearPipeline) {
                                gc = SrgbColorToLinear(gc);
                            }
                            srcRgb.r *= gc.r;
                            srcRgb.g *= gc.g;
                            srcRgb.b *= gc.b;
                            srcRgb.a *= std::clamp(gc.a, 0.0f, 1.0f);
                        }
                        if (imgTex != nullptr) {
                            const Color texel = SampleTextureBilinear(*imgTex, u, v, decodeSrgbImg);
                            if ((v0.flags & AeroVertexFlag_PremultipliedAlpha) != 0u) {
                                srcRgb.r *= texel.r;
                                srcRgb.g *= texel.g;
                                srcRgb.b *= texel.b;
                                srcRgb.a *= texel.a;
                                srcAlreadyPremul = true;
                            } else {
                                srcRgb.r *= texel.r;
                                srcRgb.g *= texel.g;
                                srcRgb.b *= texel.b;
                                coverage = texel.a;
                            }
                        }
                        break;
                    }
                    case AeroPrimType::SdfTextGlyph: {
                        const float u = v0.u + su * (v1.u - v0.u) + sv * (v3.u - v0.u);
                        const float v = v0.v + su * (v1.v - v0.v) + sv * (v3.v - v0.v);
                        if (uiAtlas != nullptr) {
                            const Color texel = SampleTextureBilinear(*uiAtlas, u, v, false);
                            const float sd = (uiAtlas->desc.format == TextureFormat::R8_UNORM) ? texel.a : texel.r;
                            const float du = std::max(std::fabs(v1.u - v0.u), std::fabs(v3.u - v0.u)) / std::max(1.0f, localQuadW);
                            const float dv = std::max(std::fabs(v1.v - v0.v), std::fabs(v3.v - v0.v)) / std::max(1.0f, localQuadH);
                            const float texW = std::max(1.0f, std::max(du * static_cast<float>(uiAtlas->desc.width), 1e-4f));
                            const float texH = std::max(1.0f, std::max(dv * static_cast<float>(uiAtlas->desc.height), 1e-4f));
                            const float screenPxRange = std::max(4.0f / std::max(texW, texH), 1.25f);
                            const float cov = std::clamp((sd - (128.0f / 255.0f)) * screenPxRange + 0.5f, 0.0f, 1.0f);
                            coverage = cov * cov * (3.0f - 2.0f * cov);
                        }
                        break;
                    }
                    case AeroPrimType::MsdfVectorPath: {
                        const float u = v0.u + su * (v1.u - v0.u) + sv * (v3.u - v0.u);
                        const float v = v0.v + su * (v1.v - v0.v) + sv * (v3.v - v0.v);
                        if (uiAtlas != nullptr) {
                            const Color texel = SampleTextureBilinear(*uiAtlas, u, v, false);
                            const float uvRange = std::max(static_cast<float>(v0.flags & 0xFFu), 1.0f) / 4096.0f;
                            const float du = std::max(std::fabs(v1.u - v0.u), std::fabs(v3.u - v0.u)) / std::max(1.0f, localQuadW);
                            const float dv = std::max(std::fabs(v1.v - v0.v), std::fabs(v3.v - v0.v)) / std::max(1.0f, localQuadH);
                            const float screenPxRange = std::max(
                                0.5f * (uvRange / std::max(du, 1e-5f) + uvRange / std::max(dv, 1e-5f)),
                                1.0f);
                            const float sd = Median3(texel.r, texel.g, texel.b);
                            const bool strokeOnly = (v0.flags & 0x8000u) != 0u;
                            float fillCov = strokeOnly
                                ? 0.0f
                                : std::clamp((sd - 0.5f) * screenPxRange + 0.5f, 0.0f, 1.0f);
                            const float strokePx = static_cast<float>((v0.flags >> 8u) & 0x7Fu) * 0.5f;
                            if (strokePx > 0.0f) {
                                const float trueDistPx = (texel.a - 0.5f) * screenPxRange;
                                const float strokeCov = std::clamp(0.5f + strokePx * 0.5f - std::fabs(trueDistPx), 0.0f, 1.0f);
                                fillCov = std::max(fillCov, strokeCov);
                            }
                            coverage = fillCov;
                        }
                        if (hasGradPod && coverage > 0.0f) {
                            Color gc = EvaluateGradientPodAtNormalizedUv(
                                gradPod, std::clamp(su, 0.0f, 1.0f), std::clamp(sv, 0.0f, 1.0f),
                                std::max(1.0f, localQuadW), std::max(1.0f, localQuadH));
                            if (isLinearPipeline) {
                                gc = SrgbColorToLinear(gc);
                            }
                            srcRgb.r *= gc.r;
                            srcRgb.g *= gc.g;
                            srcRgb.b *= gc.b;
                            coverage *= std::clamp(gc.a, 0.0f, 1.0f);
                        }
                        break;
                    }
                    case AeroPrimType::GradientRoundedRect: {
                        const float localX = (su - 0.5f) * (2.0f * quadHalfW);
                        const float localY = (sv - 0.5f) * (2.0f * quadHalfH);
                        const float boxHalfW = std::max(0.5f, quadHalfW - sdfPadPx);
                        const float boxHalfH = std::max(0.5f, quadHalfH - sdfPadPx);
                        coverage = gradIsEllipse
                            ? EvaluateSdfEllipseCoverage(localX, localY, boxHalfW, boxHalfH, 0.0f, false, aaFeather)
                            : EvaluateSdfRoundedRectCoverage(localX, localY, boxHalfW, boxHalfH, gradRadius, aaFeather);
                        if (hasGradPod) {
                            const float normU = std::clamp(localX / (2.0f * boxHalfW) + 0.5f, 0.0f, 1.0f);
                            const float normV = std::clamp(localY / (2.0f * boxHalfH) + 0.5f, 0.0f, 1.0f);
                            Color gc = EvaluateGradientPodAtNormalizedUv(
                                gradPod, normU, normV,
                                std::max(1.0f, 2.0f * boxHalfW), std::max(1.0f, 2.0f * boxHalfH));
                            if (isLinearPipeline) {
                                gc = SrgbColorToLinear(gc);
                            }
                            srcRgb.r = gc.r * effVertColor.r;
                            srcRgb.g = gc.g * effVertColor.g;
                            srcRgb.b = gc.b * effVertColor.b;
                            srcRgb.a = effVertColor.a * gc.a;
                        }
                        break;
                    }
                    default:
                        break;
                }

                const float finalAlpha = std::clamp(srcAlreadyPremul ? srcRgb.a : (srcRgb.a * coverage), 0.0f, 1.0f);
                if (finalAlpha <= 1e-4f) {
                    continue;
                }
                Color outSrc = srcRgb;
                if (srcAlreadyPremul) {
                    outSrc.r /= finalAlpha;
                    outSrc.g /= finalAlpha;
                    outSrc.b /= finalAlpha;
                }
                if (cmd.outputEncoding == OutputColorEncoding::HdrScRgb) {
                    const float safeWhite = (std::isfinite(cmd.paperWhiteNits) && cmd.paperWhiteNits > 0.0f)
                        ? std::clamp(cmd.paperWhiteNits, 1.0f, 10000.0f)
                        : 80.0f;
                    outSrc = LinearToHdrScRgb(outSrc, safeWhite);
                } else if (cmd.outputEncoding == OutputColorEncoding::HdrPq10) {
                    const float safeWhite = (std::isfinite(cmd.paperWhiteNits) && cmd.paperWhiteNits > 0.0f)
                        ? std::clamp(cmd.paperWhiteNits, 1.0f, 10000.0f)
                        : 200.0f;
                    outSrc = LinearToHdrPq10(outSrc, safeWhite);
                }
                const Color dst = ReadTextureTexel(
                    dstTex->pixels,
                    dstTex->desc.format,
                    dstTex->desc.width,
                    static_cast<std::uint32_t>(px),
                    static_cast<std::uint32_t>(py),
                    false);
                const Color blended = BlendColors(dst, outSrc, finalAlpha, cmd.blendMode);
                WriteTextureTexel(
                    dstTex->pixels,
                    dstTex->desc.format,
                    dstTex->desc.width,
                    static_cast<std::uint32_t>(px),
                    static_cast<std::uint32_t>(py),
                    blended);
            }
        }
    }
    ++drawBatchCount_;
}

void SoftwareRenderDevice::SetDefaultRenderTarget(RenderTargetHandle rt) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    defaultRt_ = rt;
}

RenderTargetHandle SoftwareRenderDevice::DefaultRenderTarget() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return defaultRt_;
}

bool SoftwareRenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::vector<std::uint8_t>& outRgba8,
    std::uint32_t& outWidth,
    std::uint32_t& outHeight) const {
    const TextureHandle tex = GetRenderTargetTexture(rt);
    if (!tex.IsValid()) {
        outRgba8.clear();
        outWidth = 0u;
        outHeight = 0u;
        return false;
    }
    return ReadbackTextureRgba8(tex, outRgba8, outWidth, outHeight);
}

bool SoftwareRenderDevice::ReadbackTextureRgba8(
    TextureHandle tex,
    std::vector<std::uint8_t>& outRgba8,
    std::uint32_t& outWidth,
    std::uint32_t& outHeight) const {
    outRgba8.clear();
    outWidth = 0u;
    outHeight = 0u;
    std::lock_guard<std::mutex> lock(mutex_);
    const TextureSlot* slot = FindTextureLocked(tex);
    if (!slot || slot->pixels.empty() || slot->desc.width == 0u || slot->desc.height == 0u) {
        return false;
    }
    outWidth = slot->desc.width;
    outHeight = slot->desc.height;
    const std::size_t pixelCount = static_cast<std::size_t>(outWidth) * outHeight;
    outRgba8.resize(pixelCount * 4u);
    if (slot->desc.format == TextureFormat::RGBA8_UNORM ||
        slot->desc.format == TextureFormat::RGBA8_SRGB) {
        std::memcpy(outRgba8.data(), slot->pixels.data(), outRgba8.size());
        return true;
    }
    if (slot->desc.format == TextureFormat::BGRA8_UNORM ||
        slot->desc.format == TextureFormat::BGRA8_SRGB) {
        for (std::size_t i = 0u; i < pixelCount; ++i) {
            const std::size_t off = i * 4u;
            if (off + 3u < slot->pixels.size()) {
                outRgba8[off + 0u] = slot->pixels[off + 2u];
                outRgba8[off + 1u] = slot->pixels[off + 1u];
                outRgba8[off + 2u] = slot->pixels[off + 0u];
                outRgba8[off + 3u] = slot->pixels[off + 3u];
            }
        }
        return true;
    }
    for (std::uint32_t y = 0u; y < outHeight; ++y) {
        for (std::uint32_t x = 0u; x < outWidth; ++x) {
            const Color c = ReadTextureTexel(slot->pixels, slot->desc.format, outWidth, x, y, false);
            const std::size_t off = (static_cast<std::size_t>(y) * outWidth + x) * 4u;
            outRgba8[off + 0u] = FloatToU8(c.r);
            outRgba8[off + 1u] = FloatToU8(c.g);
            outRgba8[off + 2u] = FloatToU8(c.b);
            outRgba8[off + 3u] = FloatToU8(c.a);
        }
    }
    return true;
}

bool SoftwareRenderDevice::RasterizePagedTree(
    const PagedRenderTree& tree,
    std::uint32_t width,
    std::uint32_t height,
    Color clearColor,
    RenderTargetHandle dstRt) {
    if (width == 0u || height == 0u) {
        return false;
    }
    RenderTargetHandle targetRt = dstRt.IsValid() ? dstRt : DefaultRenderTarget();
    if (!targetRt.IsValid()) {
        return false;
    }
    const TextureHandle targetTex = GetRenderTargetTexture(targetRt);
    if (!targetTex.IsValid()) {
        return false;
    }

    std::vector<std::uint8_t> rgba;
    SoftwareRasterizer::RasterizeTreeToRgba8(tree, width, height, rgba, clearColor);
    if (rgba.size() != static_cast<std::size_t>(width) * height * 4u) {
        return false;
    }
    UpdateTextureRegion(
        targetTex,
        RectU32{0u, 0u, width, height},
        rgba.data(),
        width * 4u);
    return true;
}

} // namespace aero
