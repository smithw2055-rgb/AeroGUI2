#pragma once

#include "aero/drawing/Geometry.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"

#include <cmath>
#include <cstdint>

namespace aero {

// ============================================================================
// Tier 3 Extensibility Contract (Vulkan / D3D12 / Metal / WebGPU Compute/PLS)
// Output is strictly Linear Premultiplied RGBA with explicit frame barrier semantics.
// ============================================================================

struct VectorComputePassDesc {
    std::uint32_t viewportWidth = 0u;
    std::uint32_t viewportHeight = 0u;
    OutputColorEncoding outputEncoding = OutputColorEncoding::LinearSRGB;
    bool linearPremultipliedOutput = true;
};

class IRenderVectorComputePass {
public:
    virtual ~IRenderVectorComputePass() = default;
    [[nodiscard]] virtual bool SupportsBackend(BackendKind backend) const noexcept = 0;
    virtual void BeginVectorPass(const NativeCommandContext& ctx, const VectorComputePassDesc& desc) = 0;
    virtual void EndVectorPass(const NativeCommandContext& ctx) = 0;
};

// ============================================================================
// Unified Tiered VectorEmitter (Tier 0 SDF | Tier 1 MTSDF/Mask | Tier 2 Stencil/DynamicMesh)
// ============================================================================

enum class VectorRouteTier : std::uint8_t {
    Tier0AnalyticalSdf = 0u,   // Rect, RoundedRect, Ellipse, RadialArc, <1.5px Capsule Stroke
    Tier1CachedMaskOrMtsdf = 1u, // Static / rigid transformed paths (MTSDF or R8 Analytic Mask)
    Tier2GpuStencilOrMesh = 2u,  // Deforming / skinned paths (Stencil-then-Cover) & Indexed DynamicMesh
    Tier3ComputePls = 3u,        // Future Compute/PLS pass on modern RHI
};

struct VectorRouteHysteresisState {
    std::uint16_t staticFramesCount = 0u;
    VectorRouteTier activeTier = VectorRouteTier::Tier1CachedMaskOrMtsdf;
};

class VectorEmitter final {
public:
    static constexpr float kThinStrokeCapsuleThresholdPx = 1.5f;
    static constexpr std::uint16_t kFreezeToStaticHysteresisFrames = 12u;

    [[nodiscard]] static VectorRouteTier SelectTier(
        bool isDeformingThisFrame,
        bool isIndexedImageMesh,
        bool hasSelfIntersectionOrDeepClip,
        bool gpuStencilAvailable,
        VectorRouteHysteresisState* ioHysteresis = nullptr) noexcept {
        if (isIndexedImageMesh) {
            return VectorRouteTier::Tier2GpuStencilOrMesh;
        }
        if (hasSelfIntersectionOrDeepClip) {
            return VectorRouteTier::Tier1CachedMaskOrMtsdf;
        }
        if (isDeformingThisFrame) {
            if (ioHysteresis) {
                ioHysteresis->staticFramesCount = 0u;
                ioHysteresis->activeTier = gpuStencilAvailable
                    ? VectorRouteTier::Tier2GpuStencilOrMesh
                    : VectorRouteTier::Tier1CachedMaskOrMtsdf;
            }
            return gpuStencilAvailable
                ? VectorRouteTier::Tier2GpuStencilOrMesh
                : VectorRouteTier::Tier1CachedMaskOrMtsdf;
        }
        if (ioHysteresis && ioHysteresis->activeTier == VectorRouteTier::Tier2GpuStencilOrMesh) {
            if (ioHysteresis->staticFramesCount < kFreezeToStaticHysteresisFrames) {
                ++ioHysteresis->staticFramesCount;
                return VectorRouteTier::Tier2GpuStencilOrMesh;
            }
            ioHysteresis->activeTier = VectorRouteTier::Tier1CachedMaskOrMtsdf;
        }
        return VectorRouteTier::Tier1CachedMaskOrMtsdf;
    }

    // Emits a skinned/deformed indexed 2D triangle mesh directly to PagedRenderTree's
    // side-channel indexed DynamicMesh stream (bypassing 4KB 168-vert quad page limit).
    static void EmitIndexedDynamicMesh(
        PagedRenderTree& tree,
        const AeroVertex* verts,
        std::size_t vertCount,
        const std::uint16_t* indices,
        std::size_t indexCount,
        std::uint32_t imageSlotId,
        BlendingMode blendMode = BlendingMode::Normal) {
        tree.AllocateIndexedDynamicMesh(verts, vertCount, indices, indexCount, imageSlotId, blendMode);
    }

    // Emits a thin (<1.5px) stroke segment as an analytical SDF capsule quad to avoid
    // sub-pixel dropouts on non-MSAA embedded render targets.
    static void EmitAnalyticalThinStrokeSegment(
        PagedRenderTree& tree,
        Point a,
        Point b,
        float strokeWidthPx,
        const Color& color,
        const void* owner = nullptr) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::hypot(dx, dy);
        if (len <= 1e-4f || color.a <= 0.001f) {
            return;
        }
        const float effWidth = std::max(1.0f, strokeWidthPx);
        const float coverageScale = std::min(1.0f, strokeWidthPx / 1.0f);
        Color adj = color;
        adj.a *= coverageScale;
        const float angle = std::atan2(dy, dx);
        const float halfH = effWidth * 0.5f;
        const float pad = 0.5f;
        const float x0 = -pad;
        const float y0 = -halfH - pad;
        const float w = len + pad * 2.0f;
        const float h = effWidth + pad * 2.0f;
        const std::uint32_t nid = tree.AllocateRenderNode(
            x0, y0, w, h, adj, halfH, 0.0f, owner);
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        (void)tree.UpdateNodeTransform2D(nid, c, s, -s, c, a.x, a.y);
    }
};

} // namespace aero
