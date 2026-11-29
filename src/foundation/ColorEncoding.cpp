#include "aero/foundation/ColorEncoding.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace aero {

float SrgbChannelToLinear(float c) noexcept {
    if (!std::isfinite(c)) {
        return 0.0f;
    }
    if (c <= 0.0f) {
        return 0.0f;
    }
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float LinearChannelToSrgb(float c) noexcept {
    if (!std::isfinite(c)) {
        return 0.0f;
    }
    if (c <= 0.0f) {
        return 0.0f;
    }
    if (c <= 0.0031308f) {
        return c * 12.92f;
    }
    return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

Color SrgbColorToLinear(const Color& srgb) noexcept {
    return Color{
        SrgbChannelToLinear(srgb.r),
        SrgbChannelToLinear(srgb.g),
        SrgbChannelToLinear(srgb.b),
        srgb.a};
}

Color LinearColorToSrgb(const Color& linear) noexcept {
    return Color{
        LinearChannelToSrgb(linear.r),
        LinearChannelToSrgb(linear.g),
        LinearChannelToSrgb(linear.b),
        linear.a};
}

Color LinearToHdrScRgb(const Color& linear, float paperWhiteNits) noexcept {
    const float safePaperWhite = (std::isfinite(paperWhiteNits) && paperWhiteNits > 0.0f)
        ? std::clamp(paperWhiteNits, 1.0f, 10000.0f)
        : 80.0f;
    const float scale = safePaperWhite / 80.0f;
    return Color{
        linear.r * scale,
        linear.g * scale,
        linear.b * scale,
        linear.a};
}

void LinearRec709ToRec2020(
    float r,
    float g,
    float b,
    float& outR,
    float& outG,
    float& outB) noexcept {
    outR = 0.627404f * r + 0.329283f * g + 0.043313f * b;
    outG = 0.069097f * r + 0.919540f * g + 0.011362f * b;
    outB = 0.016391f * r + 0.088013f * g + 0.895595f * b;
}

float LinearNitsToPq2084(float nits) noexcept {
    if (!std::isfinite(nits) || nits <= 0.0f) {
        return 0.0f;
    }
    constexpr float kM1 = 2610.0f / 16384.0f;
    constexpr float kM2 = (2523.0f / 4096.0f) * 128.0f;
    constexpr float kC1 = 3424.0f / 4096.0f;
    constexpr float kC2 = (2413.0f / 4096.0f) * 32.0f;
    constexpr float kC3 = (2392.0f / 4096.0f) * 32.0f;

    const float y = std::clamp(nits / 10000.0f, 0.0f, 1.0f);
    const float ym1 = std::pow(y, kM1);
    const float num = kC1 + kC2 * ym1;
    const float den = 1.0f + kC3 * ym1;
    return std::clamp(std::pow(num / den, kM2), 0.0f, 1.0f);
}

Color LinearToHdrPq10(const Color& linear, float paperWhiteNits) noexcept {
    const float safePaperWhite = (std::isfinite(paperWhiteNits) && paperWhiteNits > 0.0f)
        ? std::clamp(paperWhiteNits, 1.0f, 10000.0f)
        : 200.0f;
    float r2020 = 0.0f;
    float g2020 = 0.0f;
    float b2020 = 0.0f;
    LinearRec709ToRec2020(
        std::max(0.0f, linear.r),
        std::max(0.0f, linear.g),
        std::max(0.0f, linear.b),
        r2020,
        g2020,
        b2020);
    return Color{
        LinearNitsToPq2084(std::max(0.0f, r2020) * safePaperWhite),
        LinearNitsToPq2084(std::max(0.0f, g2020) * safePaperWhite),
        LinearNitsToPq2084(std::max(0.0f, b2020) * safePaperWhite),
        std::clamp(linear.a, 0.0f, 1.0f)};
}

std::uint32_t PackRgb10A2Unorm(const Color& color) noexcept {
    auto quant10 = [](float v) noexcept -> std::uint32_t {
        if (std::isnan(v) || v <= 0.0f) {
            return 0u;
        }
        if (v >= 1.0f) {
            return 1023u;
        }
        return static_cast<std::uint32_t>(v * 1023.0f + 0.5f);
    };
    auto quant2 = [](float v) noexcept -> std::uint32_t {
        if (std::isnan(v) || v <= 0.0f) {
            return 0u;
        }
        if (v >= 1.0f) {
            return 3u;
        }
        return static_cast<std::uint32_t>(v * 3.0f + 0.5f);
    };
    return quant10(color.r) |
           (quant10(color.g) << 10u) |
           (quant10(color.b) << 20u) |
           (quant2(color.a) << 30u);
}

std::uint16_t FloatToHalf(float value) noexcept {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16u) & 0x8000u;
    const std::uint32_t exp = (bits >> 23u) & 0xFFu;
    std::uint32_t mant = bits & 0x007FFFFFu;

    if (exp == 0xFFu) {
        if (mant == 0u) {
            return static_cast<std::uint16_t>(sign | 0x7C00u);
        }
        std::uint16_t nanMant = static_cast<std::uint16_t>(mant >> 13u);
        if (nanMant == 0u) {
            nanMant = 1u;
        }
        return static_cast<std::uint16_t>(sign | 0x7C00u | nanMant);
    }

    const std::int32_t halfExp = static_cast<std::int32_t>(exp) - 127 + 15;
    if (halfExp >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    }
    if (halfExp <= 0) {
        if (halfExp < -10) {
            return static_cast<std::uint16_t>(sign);
        }
        mant |= 0x00800000u;
        const std::uint32_t shift = static_cast<std::uint32_t>(14 - halfExp);
        std::uint32_t subMant = mant >> shift;
        const std::uint32_t roundBit = 1u << (shift - 1u);
        if ((mant & roundBit) != 0u &&
            ((mant & (roundBit - 1u)) != 0u || (subMant & 1u) != 0u)) {
            ++subMant;
        }
        return static_cast<std::uint16_t>(sign | subMant);
    }

    std::uint32_t hMant = mant >> 13u;
    const std::uint32_t roundMask = 0x1FFFu;
    const std::uint32_t rem = mant & roundMask;
    if (rem > 0x1000u || (rem == 0x1000u && (hMant & 1u) != 0u)) {
        ++hMant;
        if (hMant >= 0x0400u) {
            hMant = 0u;
            const std::int32_t bumpedExp = halfExp + 1;
            if (bumpedExp >= 31) {
                return static_cast<std::uint16_t>(sign | 0x7C00u);
            }
            return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(bumpedExp) << 10u));
        }
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(halfExp) << 10u) | hMant);
}

float HalfToFloat(std::uint16_t halfBits) noexcept {
    const std::uint32_t sign = (static_cast<std::uint32_t>(halfBits) & 0x8000u) << 16u;
    const std::uint32_t exp = (static_cast<std::uint32_t>(halfBits) >> 10u) & 0x1Fu;
    std::uint32_t mant = static_cast<std::uint32_t>(halfBits) & 0x03FFu;

    std::uint32_t outBits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            outBits = sign;
        } else {
            std::uint32_t fExp = 127u - 15u + 1u;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1u;
                --fExp;
            }
            mant &= 0x03FFu;
            outBits = sign | (fExp << 23u) | (mant << 13u);
        }
    } else if (exp == 31u) {
        outBits = sign | 0x7F800000u | (mant << 13u);
    } else {
        const std::uint32_t fExp = exp + (127u - 15u);
        outBits = sign | (fExp << 23u) | (mant << 13u);
    }

    float outVal = 0.0f;
    std::memcpy(&outVal, &outBits, sizeof(outVal));
    return outVal;
}

} // namespace aero
