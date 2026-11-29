#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "aero/render/RenderDevice.hpp"

namespace aero_sample_3d {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Mat4 {
    float m[4][4]{}; // row-major: m[row][col]
};

struct Scene3DInitConfig {
    aero::IRenderDevice* device = nullptr;
    std::uint32_t width = 1280u;
    std::uint32_t height = 720u;
    std::uint32_t diegeticWidth = 512u;
    std::uint32_t diegeticHeight = 320u;
};

struct SceneEnemyProjection {
    float screenX = 0.0f;
    float screenY = 0.0f;
    float hpFraction = 1.0f;
    bool visible = false;
};

class IScene3DRenderer {
public:
    static constexpr std::size_t kEnemyCount = 120u;

    virtual ~IScene3DRenderer() = default;

    [[nodiscard]] virtual bool IsInitialized() const noexcept = 0;
    [[nodiscard]] virtual aero::TextureHandle SceneColorTexture() const noexcept = 0;
    [[nodiscard]] virtual aero::RenderTargetHandle DiegeticRenderTarget() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t Height() const noexcept = 0;
    [[nodiscard]] virtual std::string_view LastDiagnostics() const noexcept = 0;

    virtual bool Resize(std::uint32_t width, std::uint32_t height) = 0;
    virtual void Render(
        const aero::NativeCommandContext& cmdCtx,
        float timeSec,
        bool flipVulkanY = true) = 0;
    virtual void Shutdown() noexcept = 0;

    // Projects 120 3D orbiting entities into 2D screen coordinates for Track-B health bars
    static void ComputeEnemyProjections(
        float timeSec,
        std::uint32_t viewportW,
        std::uint32_t viewportH,
        float* outScreenX,
        float* outScreenY,
        float* outBarWidth,
        std::size_t count);

    // Projects a screen UV or normalized ray onto the 3D diegetic monitor quad; returns true if hit
    static bool RaycastMonitorQuad(
        float screenNormX,
        float screenNormY,
        std::uint32_t viewportW,
        std::uint32_t viewportH,
        float timeSec,
        float& outU,
        float& outV) noexcept;
};

[[nodiscard]] std::unique_ptr<IScene3DRenderer> CreateScene3DRenderer(
    const Scene3DInitConfig& config,
    std::string* outDiagnostics = nullptr);

} // namespace aero_sample_3d
