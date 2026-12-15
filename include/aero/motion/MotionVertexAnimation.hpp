#pragma once

#include "aero/motion/MotionDocumentView.hpp"

namespace aero::motion {

// Native vertex channels use the existing VertexX/VertexY properties. Unlike
// untagged imported Rive tracks, these target the owning node and a stable
// path-local address. Values are signed deltas from the rest contour.
inline constexpr std::uint32_t kVertexAnimationTag = 0x80000000u;
inline constexpr std::uint32_t kVertexAnimationMaxIndex = 0x3fffu;

inline constexpr bool IsVertexAnimationChannel(MotionPropTarget prop, std::uint32_t address) noexcept {
    return (prop == MotionPropTarget::VertexX || prop == MotionPropTarget::VertexY) &&
           (address & kVertexAnimationTag) && ((address >> 29u) & 3u) <= 2u;
}

inline constexpr std::uint32_t PackVertexAnimationAddress(std::uint32_t pathIndex,
                                                            std::uint32_t vertexIndex,
                                                            std::uint32_t part) noexcept {
    return kVertexAnimationTag | ((part & 3u) << 29u) |
           ((pathIndex & kVertexAnimationMaxIndex) << 15u) | ((vertexIndex & kVertexAnimationMaxIndex) << 1u);
}
inline constexpr std::uint32_t VertexAnimationPath(std::uint32_t address) noexcept { return (address >> 15u) & kVertexAnimationMaxIndex; }
inline constexpr std::uint32_t VertexAnimationPoint(std::uint32_t address) noexcept { return (address >> 1u) & kVertexAnimationMaxIndex; }
inline constexpr std::uint32_t VertexAnimationPart(std::uint32_t address) noexcept { return (address >> 29u) & 3u; }

struct MotionVertexDelta {
    std::uint32_t address = 0u;
    MotionPropTarget prop = MotionPropTarget::None;
    float value = 0.0f;
};

inline void ApplyVertexAnimationDelta(MotionPathVertexDef& vertex, const MotionVertexDelta& delta) noexcept {
    const bool x = delta.prop == MotionPropTarget::VertexX;
    const auto part = VertexAnimationPart(delta.address);
    if (part == 0u) {
        (x ? vertex.x : vertex.y) += delta.value;
        return;
    }
    if (delta.value == 0.0f) return;
    if ((vertex.vertexFlags & 7u) == 0u) {
        vertex.inX = vertex.inY = vertex.outX = vertex.outY = 0.0f;
        vertex.vertexFlags |= 4u;
    }
    if (part == 1u) (x ? vertex.inX : vertex.inY) += delta.value;
    else (x ? vertex.outX : vertex.outY) += delta.value;
}

} // namespace aero::motion
