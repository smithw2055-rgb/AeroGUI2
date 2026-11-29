#pragma once

#include <cstdint>

#include "aero/drawing/Geometry.hpp"

namespace aero {

enum class OutputColorEncoding : std::uint8_t {
    GammaSRGB = 0,   // Standalone default (8-bit sRGB blend matching WPF/Web)
    LinearSRGB = 1,  // Linear Rec.709 into _SRGB RenderTarget (UE5/Unity)
    HdrScRgb = 2,    // RGBA16F linear extended (scaled by paperWhiteNits / 80.0f)
    HdrPq10 = 3,     // RGB10A2_UNORM Rec.2020 + ST.2084 PQ EOTF^-1
};

struct ColorPipelineConfig {
    OutputColorEncoding outputEncoding = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits = 200.0f;
    float maxLuminanceNits = 1000.0f;
    bool srgbImageTextures = true;
};

[[nodiscard]] constexpr bool RequiresSrgbImageView(OutputColorEncoding encoding) noexcept {
    return encoding != OutputColorEncoding::GammaSRGB;
}

[[nodiscard]] float SrgbChannelToLinear(float c) noexcept;
[[nodiscard]] float LinearChannelToSrgb(float c) noexcept;
[[nodiscard]] Color SrgbColorToLinear(const Color& srgb) noexcept;
[[nodiscard]] Color LinearColorToSrgb(const Color& linear) noexcept;

// Scales linear Rec.709 RGB by (paperWhiteNits / 80.0f); alpha unchanged.
[[nodiscard]] Color LinearToHdrScRgb(const Color& linear, float paperWhiteNits = 200.0f) noexcept;

// ITU-R BT.2087 Rec.709 -> Rec.2020 primary matrix + ST.2084 PQ encoding in [0..1] for 10,000 nits max.
void LinearRec709ToRec2020(
    float r,
    float g,
    float b,
    float& outR,
    float& outG,
    float& outB) noexcept;
[[nodiscard]] float LinearNitsToPq2084(float nits) noexcept;
[[nodiscard]] Color LinearToHdrPq10(const Color& linear, float paperWhiteNits = 200.0f) noexcept;

// Packs normalized [0..1] RGBA into DXGI_FORMAT_R10G10B10A2_UNORM (R:0..9, G:10..19, B:20..29, A:30..31).
[[nodiscard]] std::uint32_t PackRgb10A2Unorm(const Color& color) noexcept;

// IEEE 754 binary16 conversion for RGBA16F software/upload helpers.
[[nodiscard]] std::uint16_t FloatToHalf(float value) noexcept;
[[nodiscard]] float HalfToFloat(std::uint16_t halfBits) noexcept;

} // namespace aero
