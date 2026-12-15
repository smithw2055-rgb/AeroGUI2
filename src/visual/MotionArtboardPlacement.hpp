#pragma once

#include "aero/render/ImageAtlas.hpp"
#include <algorithm>

namespace aero::detail {

struct MotionArtboardPlacement {
    Rect clipRect{};
    Matrix2D artboardToNode{};
    bool valid = false;
};

inline MotionArtboardPlacement PlaceMotionArtboard(const Rect& bounds, float width, float height,
    Stretch stretch, StretchDirection direction) noexcept {
    const auto placement = ComputeImageStretchPlacement(bounds,width,height,stretch,direction);
    if (!placement.valid) return {};
    const float spanU = std::max(1e-5f, placement.u1 - placement.u0);
    const float spanV = std::max(1e-5f, placement.v1 - placement.v0);
    const float virtualW = placement.destRect.width / spanU;
    const float virtualH = placement.destRect.height / spanV;
    return {placement.destRect,
        Matrix2D{virtualW / width, 0.0f, 0.0f, virtualH / height,
            placement.destRect.x - placement.u0 * virtualW, placement.destRect.y - placement.v0 * virtualH},
        true};
}

} // namespace aero::detail
