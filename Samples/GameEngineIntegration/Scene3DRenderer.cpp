#include "Scene3DRenderer.hpp"
#include "Scene3DShaders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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
#include <d3d12.h>
#include "aero/render/rhi/D3D11RenderDevice.hpp"
#include "aero/render/rhi/D3D12RenderDevice.hpp"
#endif

#include "aero/render/rhi/VulkanRenderDevice.hpp"
#include "src/render/rhi/VulkanRhiAbi.hpp"

namespace aero_sample_3d {

namespace {

struct Vertex3D {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
};

struct alignas(16) Scene3DCB {
    float mvpRow[4][4]{};
    float modelRow[4][4]{};
    float lightDir[4]{0.45f, 0.78f, 0.42f, 0.0f};
    float tintColor[4]{1.0f, 1.0f, 1.0f, 1.0f};
    std::uint32_t useTexture = 0u;
    float pad0[3]{};
};

static_assert(sizeof(Scene3DCB) == 176, "Scene3DCB size mismatch");

constexpr std::size_t kCbAlignedBytes = 256u;

[[nodiscard]] Mat4 MatIdentity() noexcept {
    Mat4 r{};
    r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
    return r;
}

[[nodiscard]] Mat4 MatMul(const Mat4& a, const Mat4& b) noexcept {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] =
                a.m[i][0] * b.m[0][j] +
                a.m[i][1] * b.m[1][j] +
                a.m[i][2] * b.m[2][j] +
                a.m[i][3] * b.m[3][j];
        }
    }
    return r;
}

[[nodiscard]] Mat4 MatTranslation(float tx, float ty, float tz) noexcept {
    Mat4 r = MatIdentity();
    r.m[0][3] = tx;
    r.m[1][3] = ty;
    r.m[2][3] = tz;
    return r;
}

[[nodiscard]] Mat4 MatScale(float sx, float sy, float sz) noexcept {
    Mat4 r = MatIdentity();
    r.m[0][0] = sx;
    r.m[1][1] = sy;
    r.m[2][2] = sz;
    return r;
}

[[nodiscard]] Mat4 MatRotationY(float rad) noexcept {
    Mat4 r = MatIdentity();
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    r.m[0][0] = c;
    r.m[0][2] = s;
    r.m[2][0] = -s;
    r.m[2][2] = c;
    return r;
}

[[nodiscard]] Mat4 MatRotationX(float rad) noexcept {
    Mat4 r = MatIdentity();
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    r.m[1][1] = c;
    r.m[1][2] = -s;
    r.m[2][1] = s;
    r.m[2][2] = c;
    return r;
}

[[nodiscard]] Vec3 VecSub(Vec3 a, Vec3 b) noexcept {
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}
[[nodiscard]] float VecDot(Vec3 a, Vec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
[[nodiscard]] Vec3 VecCross(Vec3 a, Vec3 b) noexcept {
    return Vec3{
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x};
}
[[nodiscard]] Vec3 VecNorm(Vec3 v) noexcept {
    const float len = std::sqrt(VecDot(v, v));
    if (len <= 1e-6f) return Vec3{0.0f, 1.0f, 0.0f};
    const float inv = 1.0f / len;
    return Vec3{v.x * inv, v.y * inv, v.z * inv};
}

// Right-handed look-at & perspective [0..1] Z
[[nodiscard]] Mat4 MatLookAtRH(Vec3 eye, Vec3 target, Vec3 up) noexcept {
    const Vec3 f = VecNorm(VecSub(target, eye));
    const Vec3 s = VecNorm(VecCross(f, up));
    const Vec3 u = VecCross(s, f);
    Mat4 r = MatIdentity();
    r.m[0][0] = s.x;  r.m[0][1] = s.y;  r.m[0][2] = s.z;  r.m[0][3] = -VecDot(s, eye);
    r.m[1][0] = u.x;  r.m[1][1] = u.y;  r.m[1][2] = u.z;  r.m[1][3] = -VecDot(u, eye);
    r.m[2][0] = -f.x; r.m[2][1] = -f.y; r.m[2][2] = -f.z; r.m[2][3] = VecDot(f, eye);
    return r;
}

[[nodiscard]] Mat4 MatPerspectiveRH_ZO(float fovYRad, float aspect, float zn, float zf) noexcept {
    const float f = 1.0f / std::tan(fovYRad * 0.5f);
    Mat4 r{};
    r.m[0][0] = f / std::max(0.01f, aspect);
    r.m[1][1] = f;
    r.m[2][2] = zf / (zn - zf);
    r.m[2][3] = (zf * zn) / (zn - zf);
    r.m[3][2] = -1.0f;
    return r;
}

[[nodiscard]] Mat4 ComputeViewProj(std::uint32_t w, std::uint32_t h, float timeSec, bool flipY) noexcept {
    const float aspect = static_cast<float>(std::max<std::uint32_t>(1u, w)) /
                         static_cast<float>(std::max<std::uint32_t>(1u, h));
    const float orbit = std::sin(timeSec * 0.35f) * 0.45f;
    const Vec3 eye{std::sin(orbit) * 6.2f, 2.6f, std::cos(orbit) * 6.2f};
    const Vec3 target{0.0f, 0.35f, -0.6f};
    const Mat4 view = MatLookAtRH(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    Mat4 proj = MatPerspectiveRH_ZO(52.0f * 3.14159265f / 180.0f, aspect, 0.1f, 80.0f);
    if (flipY) {
        proj.m[1][1] = -proj.m[1][1];
    }
    return MatMul(proj, view);
}

[[nodiscard]] Mat4 MonitorModelMatrix() noexcept {
    return MatMul(MatTranslation(2.15f, 0.85f, -1.25f), MatRotationY(-0.52f));
}

void AppendCube(
    std::vector<Vertex3D>& verts,
    std::vector<std::uint32_t>& indices,
    float hx,
    float hy,
    float hz,
    float r,
    float g,
    float b,
    float a = 1.0f) {
    struct Face {
        Vec3 n;
        Vec3 p0, p1, p2, p3;
    };
    const Face faces[6]{
        {{0, 0, 1},  {-hx, -hy, hz}, {hx, -hy, hz}, {hx, hy, hz}, {-hx, hy, hz}},
        {{0, 0, -1}, {hx, -hy, -hz}, {-hx, -hy, -hz}, {-hx, hy, -hz}, {hx, hy, -hz}},
        {{-1, 0, 0}, {-hx, -hy, -hz}, {-hx, -hy, hz}, {-hx, hy, hz}, {-hx, hy, -hz}},
        {{1, 0, 0},  {hx, -hy, hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {hx, hy, hz}},
        {{0, 1, 0},  {-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}, {-hx, hy, -hz}},
        {{0, -1, 0}, {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}, {-hx, -hy, hz}},
    };
    for (const Face& f : faces) {
        const std::uint32_t base = static_cast<std::uint32_t>(verts.size());
        verts.push_back(Vertex3D{f.p0.x, f.p0.y, f.p0.z, f.n.x, f.n.y, f.n.z, 0.0f, 1.0f, r, g, b, a});
        verts.push_back(Vertex3D{f.p1.x, f.p1.y, f.p1.z, f.n.x, f.n.y, f.n.z, 1.0f, 1.0f, r, g, b, a});
        verts.push_back(Vertex3D{f.p2.x, f.p2.y, f.p2.z, f.n.x, f.n.y, f.n.z, 1.0f, 0.0f, r, g, b, a});
        verts.push_back(Vertex3D{f.p3.x, f.p3.y, f.p3.z, f.n.x, f.n.y, f.n.z, 0.0f, 0.0f, r, g, b, a});
        indices.push_back(base + 0u);
        indices.push_back(base + 1u);
        indices.push_back(base + 2u);
        indices.push_back(base + 0u);
        indices.push_back(base + 2u);
        indices.push_back(base + 3u);
    }
}

void AppendFloorGrid(std::vector<Vertex3D>& verts, std::vector<std::uint32_t>& indices) {
    constexpr int kTiles = 8;
    constexpr float kTileSize = 1.6f;
    const float halfSpan = static_cast<float>(kTiles) * kTileSize * 0.5f;
    for (int z = 0; z < kTiles; ++z) {
        for (int x = 0; x < kTiles; ++x) {
            const float x0 = -halfSpan + static_cast<float>(x) * kTileSize;
            const float z0 = -halfSpan + static_cast<float>(z) * kTileSize;
            const float x1 = x0 + kTileSize;
            const float z1 = z0 + kTileSize;
            const bool dark = ((x + z) & 1) == 0;
            const float c = dark ? 0.16f : 0.24f;
            const float b = dark ? 0.23f : 0.34f;
            const std::uint32_t base = static_cast<std::uint32_t>(verts.size());
            verts.push_back(Vertex3D{x0, -1.2f, z1, 0, 1, 0, 0, 1, c, c + 0.02f, b, 1.0f});
            verts.push_back(Vertex3D{x1, -1.2f, z1, 0, 1, 0, 1, 1, c, c + 0.02f, b, 1.0f});
            verts.push_back(Vertex3D{x1, -1.2f, z0, 0, 1, 0, 1, 0, c, c + 0.02f, b, 1.0f});
            verts.push_back(Vertex3D{x0, -1.2f, z0, 0, 1, 0, 0, 0, c, c + 0.02f, b, 1.0f});
            indices.push_back(base + 0u);
            indices.push_back(base + 1u);
            indices.push_back(base + 2u);
            indices.push_back(base + 0u);
            indices.push_back(base + 2u);
            indices.push_back(base + 3u);
        }
    }
}

void AppendMonitorQuad(std::vector<Vertex3D>& verts, std::vector<std::uint32_t>& indices) {
    const std::uint32_t base = static_cast<std::uint32_t>(verts.size());
    constexpr float hw = 1.6f;
    constexpr float hh = 1.0f;
    verts.push_back(Vertex3D{-hw, -hh, 0.0f, 0, 0, 1, 0.0f, 1.0f, 1, 1, 1, 1});
    verts.push_back(Vertex3D{ hw, -hh, 0.0f, 0, 0, 1, 1.0f, 1.0f, 1, 1, 1, 1});
    verts.push_back(Vertex3D{ hw,  hh, 0.0f, 0, 0, 1, 1.0f, 0.0f, 1, 1, 1, 1});
    verts.push_back(Vertex3D{-hw,  hh, 0.0f, 0, 0, 1, 0.0f, 0.0f, 1, 1, 1, 1});
    indices.push_back(base + 0u);
    indices.push_back(base + 1u);
    indices.push_back(base + 2u);
    indices.push_back(base + 0u);
    indices.push_back(base + 2u);
    indices.push_back(base + 3u);
}

struct SceneMeshRanges {
    std::uint32_t floorIndexStart = 0u;
    std::uint32_t floorIndexCount = 0u;
    std::uint32_t cubeIndexStart = 0u;
    std::uint32_t cubeIndexCount = 0u;
    std::uint32_t monitorIndexStart = 0u;
    std::uint32_t monitorIndexCount = 0u;
    std::uint32_t frameIndexStart = 0u;
    std::uint32_t frameIndexCount = 0u;
};

void BuildSceneMesh(
    std::vector<Vertex3D>& verts,
    std::vector<std::uint32_t>& indices,
    SceneMeshRanges& ranges) {
    verts.clear();
    indices.clear();

    ranges.floorIndexStart = 0u;
    AppendFloorGrid(verts, indices);
    ranges.floorIndexCount = static_cast<std::uint32_t>(indices.size()) - ranges.floorIndexStart;

    ranges.cubeIndexStart = static_cast<std::uint32_t>(indices.size());
    AppendCube(verts, indices, 0.75f, 0.75f, 0.75f, 0.25f, 0.78f, 0.98f, 1.0f);
    ranges.cubeIndexCount = static_cast<std::uint32_t>(indices.size()) - ranges.cubeIndexStart;

    ranges.monitorIndexStart = static_cast<std::uint32_t>(indices.size());
    AppendMonitorQuad(verts, indices);
    ranges.monitorIndexCount = static_cast<std::uint32_t>(indices.size()) - ranges.monitorIndexStart;

    ranges.frameIndexStart = static_cast<std::uint32_t>(indices.size());
    AppendCube(verts, indices, 1.68f, 1.08f, 0.06f, 0.14f, 0.17f, 0.23f, 1.0f);
    ranges.frameIndexCount = static_cast<std::uint32_t>(indices.size()) - ranges.frameIndexStart;
}

void FillCb(
    Scene3DCB& cb,
    const Mat4& vp,
    const Mat4& model,
    const float tint[4],
    bool useTex) noexcept {
    const Mat4 mvp = MatMul(vp, model);
    std::memcpy(cb.mvpRow, mvp.m, sizeof(cb.mvpRow));
    std::memcpy(cb.modelRow, model.m, sizeof(cb.modelRow));
    cb.lightDir[0] = 0.45f;
    cb.lightDir[1] = 0.78f;
    cb.lightDir[2] = 0.42f;
    cb.lightDir[3] = 0.0f;
    std::memcpy(cb.tintColor, tint, sizeof(cb.tintColor));
    cb.useTexture = useTex ? 1u : 0u;
}

struct DrawItem {
    std::uint32_t indexStart = 0u;
    std::uint32_t indexCount = 0u;
    Scene3DCB cb{};
};

void BuildDrawList(
    const SceneMeshRanges& ranges,
    std::uint32_t width,
    std::uint32_t height,
    float timeSec,
    bool flipVulkanY,
    std::vector<DrawItem>& outDraws) {
    outDraws.clear();
    const Mat4 vp = ComputeViewProj(width, height, timeSec, flipVulkanY);
    const float white[4]{1.0f, 1.0f, 1.0f, 1.0f};

    // 1. Floor
    {
        DrawItem d{};
        d.indexStart = ranges.floorIndexStart;
        d.indexCount = ranges.floorIndexCount;
        FillCb(d.cb, vp, MatIdentity(), white, false);
        outDraws.push_back(d);
    }

    // 2. Central rotating hero cube
    {
        DrawItem d{};
        d.indexStart = ranges.cubeIndexStart;
        d.indexCount = ranges.cubeIndexCount;
        const Mat4 rot = MatMul(MatRotationY(timeSec * 0.9f), MatRotationX(timeSec * 0.55f));
        const Mat4 model = MatMul(MatTranslation(-0.9f, 0.45f + 0.18f * std::sin(timeSec * 2.0f), -0.4f), rot);
        FillCb(d.cb, vp, model, white, false);
        outDraws.push_back(d);
    }

    // 3. Sampling of 3D enemy markers in the 3D scene (all 120 projected via Track-B)
    for (std::size_t i = 0u; i < 16u; ++i) {
        const float angle = static_cast<float>(i) * (6.2831853f / 16.0f) + timeSec * 0.35f;
        const float radius = 2.6f + 0.8f * std::sin(static_cast<float>(i) * 1.3f);
        const float wx = std::cos(angle) * radius;
        const float wz = std::sin(angle) * radius - 1.2f;
        const float wy = -0.65f + 0.15f * std::sin(timeSec * 2.4f + static_cast<float>(i));
        DrawItem d{};
        d.indexStart = ranges.cubeIndexStart;
        d.indexCount = ranges.cubeIndexCount;
        const Mat4 model = MatMul(MatTranslation(wx, wy, wz), MatScale(0.24f, 0.45f, 0.24f));
        const float tint[4]{0.95f, 0.35f + 0.4f * (static_cast<float>(i % 4u) / 3.0f), 0.32f, 1.0f};
        FillCb(d.cb, vp, model, tint, false);
        outDraws.push_back(d);
    }

    // 4. Diegetic 3D monitor frame
    const Mat4 monModel = MonitorModelMatrix();
    {
        DrawItem d{};
        d.indexStart = ranges.frameIndexStart;
        d.indexCount = ranges.frameIndexCount;
        const Mat4 backFrame = MatMul(monModel, MatTranslation(0.0f, 0.0f, -0.07f));
        FillCb(d.cb, vp, backFrame, white, false);
        outDraws.push_back(d);
    }

    // 5. Diegetic 3D monitor screen (samples diegeticTex)
    {
        DrawItem d{};
        d.indexStart = ranges.monitorIndexStart;
        d.indexCount = ranges.monitorIndexCount;
        FillCb(d.cb, vp, monModel, white, true);
        outDraws.push_back(d);
    }
}

#if defined(_WIN32)
class D3D11Scene3DRenderer final : public IScene3DRenderer {
public:
    explicit D3D11Scene3DRenderer(aero::D3D11RenderDevice* dev) : dev_(dev) {}
    ~D3D11Scene3DRenderer() override { Shutdown(); }

    bool Init(const Scene3DInitConfig& cfg, std::string* outDiag) {
        if (!dev_ || !dev_->D3DDevice() || !dev_->ImmediateContext()) {
            if (outDiag) *outDiag = "D3D11RenderDevice not initialized.";
            return false;
        }
        width_ = std::max<std::uint32_t>(1u, cfg.width);
        height_ = std::max<std::uint32_t>(1u, cfg.height);
        diegW_ = std::max<std::uint32_t>(64u, cfg.diegeticWidth);
        diegH_ = std::max<std::uint32_t>(64u, cfg.diegeticHeight);

        ID3D11Device* d3d = dev_->D3DDevice();
        if (FAILED(d3d->CreateVertexShader(kScene3D_VS_DXBC, sizeof(kScene3D_VS_DXBC), nullptr, &vs_)) ||
            FAILED(d3d->CreatePixelShader(kScene3D_PS_DXBC, sizeof(kScene3D_PS_DXBC), nullptr, &ps_))) {
            if (outDiag) *outDiag = "Failed to create D3D11 Scene3D shaders.";
            Shutdown();
            return false;
        }

        const D3D11_INPUT_ELEMENT_DESC layout[]{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (FAILED(d3d->CreateInputLayout(layout, 4u, kScene3D_VS_DXBC, sizeof(kScene3D_VS_DXBC), &il_))) {
            if (outDiag) *outDiag = "Failed to create D3D11 Scene3D InputLayout.";
            Shutdown();
            return false;
        }

        std::vector<Vertex3D> verts;
        std::vector<std::uint32_t> indices;
        BuildSceneMesh(verts, indices, ranges_);

        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(Vertex3D));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vsd{verts.data(), 0u, 0u};
        if (FAILED(d3d->CreateBuffer(&vbd, &vsd, &vb_))) {
            Shutdown();
            return false;
        }

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(indices.size() * sizeof(std::uint32_t));
        ibd.Usage = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA isd{indices.data(), 0u, 0u};
        if (FAILED(d3d->CreateBuffer(&ibd, &isd, &ib_))) {
            Shutdown();
            return false;
        }

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(Scene3DCB);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3d->CreateBuffer(&cbd, nullptr, &cb_))) {
            Shutdown();
            return false;
        }

        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode = D3D11_FILL_SOLID;
        rsd.CullMode = D3D11_CULL_NONE;
        rsd.DepthClipEnable = TRUE;
        (void)d3d->CreateRasterizerState(&rsd, &rs_);

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = TRUE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        (void)d3d->CreateDepthStencilState(&dsd, &dss_);

        D3D11_BLEND_DESC bld{};
        bld.RenderTarget[0].BlendEnable = FALSE;
        bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        (void)d3d->CreateBlendState(&bld, &bs_);

        D3D11_SAMPLER_DESC smpd{};
        smpd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smpd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        smpd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        smpd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smpd.MaxLOD = D3D11_FLOAT32_MAX;
        (void)d3d->CreateSamplerState(&smpd, &smp_);

        // Diegetic RT texture + RTV + SRV wrapped as external backbuffer RT
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = diegW_;
            td.Height = diegH_;
            td.MipLevels = 1u;
            td.ArraySize = 1u;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1u;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(d3d->CreateTexture2D(&td, nullptr, &diegTex_)) ||
                FAILED(d3d->CreateRenderTargetView(diegTex_, nullptr, &diegRtv_)) ||
                FAILED(d3d->CreateShaderResourceView(diegTex_, nullptr, &diegSrv_))) {
                if (outDiag) *outDiag = "Failed to create D3D11 diegetic RT.";
                Shutdown();
                return false;
            }
            aero::RenderTargetDesc rtd{};
            rtd.width = diegW_;
            rtd.height = diegH_;
            rtd.format = aero::TextureFormat::RGBA8_UNORM;
            rtd.isExternalBackbuffer = true;
            rtd.nativeTargetView = diegRtv_;
            rtd.debugName = "DiegeticMonitorRT";
            diegRt_ = dev_->CreateRenderTarget(rtd);
        }

        if (!CreateSceneTargets(width_, height_)) {
            if (outDiag) *outDiag = "Failed to create D3D11 SceneColor/Depth targets.";
            Shutdown();
            return false;
        }
        initialized_ = true;
        diag_ = "D3D11Scene3DRenderer ready.";
        if (outDiag) *outDiag = diag_;
        return true;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    aero::TextureHandle SceneColorTexture() const noexcept override { return sceneColorHandle_; }
    aero::RenderTargetHandle DiegeticRenderTarget() const noexcept override { return diegRt_; }
    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::string_view LastDiagnostics() const noexcept override { return diag_; }

    bool Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return true;
        ReleaseSceneTargets();
        width_ = nw;
        height_ = nh;
        return CreateSceneTargets(width_, height_);
    }

    void Render(const aero::NativeCommandContext&, float timeSec, bool) override {
        if (!initialized_ || !dev_) return;
        ID3D11DeviceContext* ctx = dev_->ImmediateContext();
        if (!ctx) return;

        ID3D11ShaderResourceView* nullSrvs[2]{nullptr, nullptr};
        ctx->PSSetShaderResources(0u, 2u, nullSrvs);

        const float clearCol[4]{0.06f, 0.085f, 0.135f, 1.0f};
        ctx->ClearRenderTargetView(sceneRtv_, clearCol);
        ctx->ClearDepthStencilView(depthDsv_, D3D11_CLEAR_DEPTH, 1.0f, 0u);
        ctx->OMSetRenderTargets(1u, &sceneRtv_, depthDsv_);

        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
        ctx->RSSetViewports(1u, &vp);
        ctx->RSSetState(rs_);
        ctx->OMSetDepthStencilState(dss_, 0u);
        ctx->OMSetBlendState(bs_, nullptr, 0xFFFFFFFFu);

        ctx->IASetInputLayout(il_);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const UINT stride = sizeof(Vertex3D);
        const UINT offset = 0u;
        ctx->IASetVertexBuffers(0u, 1u, &vb_, &stride, &offset);
        ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R32_UINT, 0u);

        ctx->VSSetShader(vs_, nullptr, 0u);
        ctx->PSSetShader(ps_, nullptr, 0u);
        ctx->VSSetConstantBuffers(0u, 1u, &cb_);
        ctx->PSSetConstantBuffers(0u, 1u, &cb_);
        ctx->PSSetSamplers(0u, 1u, &smp_);

        BuildDrawList(ranges_, width_, height_, timeSec, false, draws_);
        for (const DrawItem& d : draws_) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(cb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
                std::memcpy(mapped.pData, &d.cb, sizeof(d.cb));
                ctx->Unmap(cb_, 0u);
            }
            ID3D11ShaderResourceView* srv = d.cb.useTexture ? diegSrv_ : nullptr;
            ctx->PSSetShaderResources(0u, 1u, &srv);
            ctx->DrawIndexed(d.indexCount, d.indexStart, 0);
        }

        ctx->PSSetShaderResources(0u, 2u, nullSrvs);
        ID3D11RenderTargetView* nullRtv = nullptr;
        ctx->OMSetRenderTargets(1u, &nullRtv, nullptr);
    }

    void Shutdown() noexcept override {
        if (!initialized_ && !dev_) {
            return;
        }
        ReleaseSceneTargets();
        if (dev_ && diegRt_.IsValid()) {
            dev_->DestroyRenderTarget(diegRt_);
            diegRt_ = aero::RenderTargetHandle::Invalid();
        }
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(diegSrv_);
        rel(diegRtv_);
        rel(diegTex_);
        rel(smp_);
        rel(bs_);
        rel(dss_);
        rel(rs_);
        rel(cb_);
        rel(ib_);
        rel(vb_);
        rel(il_);
        rel(ps_);
        rel(vs_);
        dev_ = nullptr;
        initialized_ = false;
    }

private:
    bool CreateSceneTargets(std::uint32_t w, std::uint32_t h) {
        ID3D11Device* d3d = dev_->D3DDevice();
        D3D11_TEXTURE2D_DESC ctd{};
        ctd.Width = w;
        ctd.Height = h;
        ctd.MipLevels = 1u;
        ctd.ArraySize = 1u;
        ctd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        ctd.SampleDesc.Count = 1u;
        ctd.Usage = D3D11_USAGE_DEFAULT;
        ctd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3d->CreateTexture2D(&ctd, nullptr, &sceneTex_)) ||
            FAILED(d3d->CreateRenderTargetView(sceneTex_, nullptr, &sceneRtv_)) ||
            FAILED(d3d->CreateShaderResourceView(sceneTex_, nullptr, &sceneSrv_))) {
            ReleaseSceneTargets();
            return false;
        }
        D3D11_TEXTURE2D_DESC dtd = ctd;
        dtd.Format = DXGI_FORMAT_D32_FLOAT;
        dtd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(d3d->CreateTexture2D(&dtd, nullptr, &depthTex_)) ||
            FAILED(d3d->CreateDepthStencilView(depthTex_, nullptr, &depthDsv_))) {
            ReleaseSceneTargets();
            return false;
        }
        aero::NativeTextureHandle nth{};
        nth.backend = aero::BackendKind::D3D11;
        nth.primary = reinterpret_cast<std::uintptr_t>(sceneSrv_);
        nth.format = aero::TextureFormat::RGBA8_UNORM;
        nth.width = w;
        nth.height = h;
        sceneColorHandle_ = dev_->WrapExternalTexture(nth);
        return sceneColorHandle_.IsValid();
    }

    void ReleaseSceneTargets() noexcept {
        if (dev_ && sceneColorHandle_.IsValid()) {
            dev_->DestroyTexture(sceneColorHandle_);
            sceneColorHandle_ = aero::TextureHandle::Invalid();
        }
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(depthDsv_);
        rel(depthTex_);
        rel(sceneSrv_);
        rel(sceneRtv_);
        rel(sceneTex_);
    }

    aero::D3D11RenderDevice* dev_ = nullptr;
    std::uint32_t width_ = 0u;
    std::uint32_t height_ = 0u;
    std::uint32_t diegW_ = 512u;
    std::uint32_t diegH_ = 320u;
    bool initialized_ = false;
    std::string diag_;
    SceneMeshRanges ranges_{};
    std::vector<DrawItem> draws_;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* il_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    ID3D11Buffer* ib_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    ID3D11RasterizerState* rs_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11BlendState* bs_ = nullptr;
    ID3D11SamplerState* smp_ = nullptr;

    ID3D11Texture2D* diegTex_ = nullptr;
    ID3D11RenderTargetView* diegRtv_ = nullptr;
    ID3D11ShaderResourceView* diegSrv_ = nullptr;
    aero::RenderTargetHandle diegRt_{};

    ID3D11Texture2D* sceneTex_ = nullptr;
    ID3D11RenderTargetView* sceneRtv_ = nullptr;
    ID3D11ShaderResourceView* sceneSrv_ = nullptr;
    ID3D11Texture2D* depthTex_ = nullptr;
    ID3D11DepthStencilView* depthDsv_ = nullptr;
    aero::TextureHandle sceneColorHandle_{};
};

class D3D12Scene3DRenderer final : public IScene3DRenderer {
public:
    static constexpr std::size_t kMaxDrawsPerFrame = 32u;

    explicit D3D12Scene3DRenderer(aero::D3D12RenderDevice* dev) : dev_(dev) {}
    ~D3D12Scene3DRenderer() override { Shutdown(); }

    bool Init(const Scene3DInitConfig& cfg, std::string* outDiag) {
        if (!dev_ || !dev_->ActiveDevice()) {
            if (outDiag) *outDiag = "D3D12RenderDevice not initialized.";
            return false;
        }
        width_ = std::max<std::uint32_t>(1u, cfg.width);
        height_ = std::max<std::uint32_t>(1u, cfg.height);
        diegW_ = std::max<std::uint32_t>(64u, cfg.diegeticWidth);
        diegH_ = std::max<std::uint32_t>(64u, cfg.diegeticHeight);

        auto* d3d = static_cast<ID3D12Device*>(dev_->ActiveDevice());

        // Descriptor heaps: 1 RTV, 1 DSV, 1 shader-visible SRV
        {
            D3D12_DESCRIPTOR_HEAP_DESC hd{};
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            hd.NumDescriptors = 1u;
            if (FAILED(d3d->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&rtvHeap_)))) {
                Shutdown();
                return false;
            }
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
            if (FAILED(d3d->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&dsvHeap_)))) {
                Shutdown();
                return false;
            }
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            hd.NumDescriptors = 1u;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(d3d->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&srvHeap_)))) {
                Shutdown();
                return false;
            }
        }

        // Root signature: [0]=CBV(b0), [1]=DescriptorTable(SRV t0) + StaticSampler(s0)
        d3d12Module_ = LoadLibraryW(L"d3d12.dll");
        if (!d3d12Module_) {
            Shutdown();
            return false;
        }
        using SerializeRsFn = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
        auto pfnSerialize = reinterpret_cast<SerializeRsFn>(GetProcAddress(d3d12Module_, "D3D12SerializeRootSignature"));
        if (!pfnSerialize) {
            Shutdown();
            return false;
        }

        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1u;
        srvRange.BaseShaderRegister = 0u;
        srvRange.RegisterSpace = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = 0u;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0u;
        params[0].Descriptor.RegisterSpace = 0u;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1u;
        params[1].DescriptorTable.pDescriptorRanges = &srvRange;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderRegister = 0u;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2u;
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = 1u;
        rsDesc.pStaticSamplers = &samp;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ID3DBlob* rsBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        if (FAILED(pfnSerialize(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob)) || !rsBlob) {
            if (errBlob) errBlob->Release();
            if (rsBlob) rsBlob->Release();
            Shutdown();
            return false;
        }
        const HRESULT rsHr = d3d->CreateRootSignature(
            0u, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
            __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&rootSig_));
        rsBlob->Release();
        if (errBlob) errBlob->Release();
        if (FAILED(rsHr) || !rootSig_) {
            Shutdown();
            return false;
        }

        const D3D12_INPUT_ELEMENT_DESC inputElems[]{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = rootSig_;
        psoDesc.VS = {kScene3D_VS_DXIL, sizeof(kScene3D_VS_DXIL)};
        psoDesc.PS = {kScene3D_PS_DXIL, sizeof(kScene3D_PS_DXIL)};
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.DepthStencilState.DepthEnable = TRUE;
        psoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        psoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        psoDesc.InputLayout = {inputElems, 4u};
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1u;
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        psoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        psoDesc.SampleDesc.Count = 1u;
        if (FAILED(d3d->CreateGraphicsPipelineState(&psoDesc, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&pso_)))) {
            if (outDiag) *outDiag = "Failed to create D3D12 Scene3D PSO.";
            Shutdown();
            return false;
        }

        // Upload VB, IB, and 3-frame CB upload heap
        std::vector<Vertex3D> verts;
        std::vector<std::uint32_t> indices;
        BuildSceneMesh(verts, indices, ranges_);

        const std::size_t vbBytes = verts.size() * sizeof(Vertex3D);
        const std::size_t ibBytes = indices.size() * sizeof(std::uint32_t);
        auto createUpload = [&](std::size_t bytes, ID3D12Resource** outRes) -> bool {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = bytes;
            rd.Height = 1u;
            rd.DepthOrArraySize = 1u;
            rd.MipLevels = 1u;
            rd.SampleDesc.Count = 1u;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            return SUCCEEDED(d3d->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(outRes)));
        };

        if (!createUpload(vbBytes, &vb_) || !createUpload(ibBytes, &ib_) ||
            !createUpload(3u * kMaxDrawsPerFrame * kCbAlignedBytes, &cbUpload_)) {
            Shutdown();
            return false;
        }
        void* mapped = nullptr;
        if (SUCCEEDED(vb_->Map(0u, nullptr, &mapped)) && mapped) {
            std::memcpy(mapped, verts.data(), vbBytes);
            vb_->Unmap(0u, nullptr);
        }
        if (SUCCEEDED(ib_->Map(0u, nullptr, &mapped)) && mapped) {
            std::memcpy(mapped, indices.data(), ibBytes);
            ib_->Unmap(0u, nullptr);
        }
        if (FAILED(cbUpload_->Map(0u, nullptr, reinterpret_cast<void**>(&cbCpuBase_))) || !cbCpuBase_) {
            Shutdown();
            return false;
        }
        vbView_.BufferLocation = vb_->GetGPUVirtualAddress();
        vbView_.SizeInBytes = static_cast<UINT>(vbBytes);
        vbView_.StrideInBytes = sizeof(Vertex3D);
        ibView_.BufferLocation = ib_->GetGPUVirtualAddress();
        ibView_.SizeInBytes = static_cast<UINT>(ibBytes);
        ibView_.Format = DXGI_FORMAT_R32_UINT;

        aero::RenderTargetDesc rtd{};
        rtd.width = diegW_;
        rtd.height = diegH_;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        rtd.debugName = "DiegeticMonitorRT";
        diegRt_ = dev_->CreateRenderTarget(rtd);
        auto* diegRes = static_cast<ID3D12Resource*>(dev_->GetRenderTargetResource(diegRt_));
        if (!diegRes) {
            Shutdown();
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvd.Texture2D.MipLevels = 1u;
        d3d->CreateShaderResourceView(diegRes, &srvd, srvHeap_->GetCPUDescriptorHandleForHeapStart());

        if (!CreateSceneTargets(width_, height_)) {
            Shutdown();
            return false;
        }
        initialized_ = true;
        diag_ = "D3D12Scene3DRenderer ready.";
        if (outDiag) *outDiag = diag_;
        return true;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    aero::TextureHandle SceneColorTexture() const noexcept override { return sceneColorHandle_; }
    aero::RenderTargetHandle DiegeticRenderTarget() const noexcept override { return diegRt_; }
    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::string_view LastDiagnostics() const noexcept override { return diag_; }

    bool Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return true;
        dev_->WaitForGpuIdle();
        ReleaseSceneTargets();
        width_ = nw;
        height_ = nh;
        return CreateSceneTargets(width_, height_);
    }

    void Render(const aero::NativeCommandContext& cmdCtx, float timeSec, bool) override {
        if (!initialized_ || !dev_) return;
        auto* cl = static_cast<ID3D12GraphicsCommandList*>(
            cmdCtx.commandList ? cmdCtx.commandList : dev_->ActiveCommandList());
        if (!cl) return;

        const std::uint32_t curState = dev_->GetTextureResourceState(sceneColorHandle_);
        if (curState != D3D12_RESOURCE_STATE_RENDER_TARGET) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = sceneColorRes_;
            b.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(curState);
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            cl->ResourceBarrier(1u, &b);
            dev_->SetTextureResourceState(sceneColorHandle_, D3D12_RESOURCE_STATE_RENDER_TARGET);
        }

        const D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
        const D3D12_CPU_DESCRIPTOR_HANDLE dsvCpu = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
        const float clearCol[4]{0.06f, 0.085f, 0.135f, 1.0f};
        cl->ClearRenderTargetView(rtvCpu, clearCol, 0u, nullptr);
        cl->ClearDepthStencilView(dsvCpu, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0u, 0u, nullptr);
        cl->OMSetRenderTargets(1u, &rtvCpu, FALSE, &dsvCpu);

        const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
        const D3D12_RECT sc{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        cl->RSSetViewports(1u, &vp);
        cl->RSSetScissorRects(1u, &sc);

        cl->SetGraphicsRootSignature(rootSig_);
        cl->SetPipelineState(pso_);
        ID3D12DescriptorHeap* heaps[1]{srvHeap_};
        cl->SetDescriptorHeaps(1u, heaps);
        cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cl->IASetVertexBuffers(0u, 1u, &vbView_);
        cl->IASetIndexBuffer(&ibView_);

        BuildDrawList(ranges_, width_, height_, timeSec, false, draws_);
        const std::size_t slot = static_cast<std::size_t>(cmdCtx.frameInFlight % 3u);
        const std::size_t drawCount = std::min(draws_.size(), kMaxDrawsPerFrame);
        const D3D12_GPU_VIRTUAL_ADDRESS cbGpuBase = cbUpload_->GetGPUVirtualAddress();
        const D3D12_GPU_DESCRIPTOR_HANDLE srvGpu = srvHeap_->GetGPUDescriptorHandleForHeapStart();

        for (std::size_t i = 0u; i < drawCount; ++i) {
            const std::size_t byteOff = (slot * kMaxDrawsPerFrame + i) * kCbAlignedBytes;
            std::memcpy(cbCpuBase_ + byteOff, &draws_[i].cb, sizeof(draws_[i].cb));
            cl->SetGraphicsRootConstantBufferView(0u, cbGpuBase + byteOff);
            cl->SetGraphicsRootDescriptorTable(1u, srvGpu);
            cl->DrawIndexedInstanced(draws_[i].indexCount, 1u, draws_[i].indexStart, 0, 0u);
        }

        D3D12_RESOURCE_BARRIER bEnd{};
        bEnd.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bEnd.Transition.pResource = sceneColorRes_;
        bEnd.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        bEnd.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        bEnd.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cl->ResourceBarrier(1u, &bEnd);
        dev_->SetTextureResourceState(sceneColorHandle_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }

    void Shutdown() noexcept override {
        if (!initialized_ && !dev_) {
            return;
        }
        if (dev_) {
            dev_->WaitForGpuIdle();
        }
        ReleaseSceneTargets();
        if (dev_ && diegRt_.IsValid()) {
            dev_->DestroyRenderTarget(diegRt_);
            diegRt_ = aero::RenderTargetHandle::Invalid();
        }
        if (cbUpload_ && cbCpuBase_) {
            cbUpload_->Unmap(0u, nullptr);
            cbCpuBase_ = nullptr;
        }
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(cbUpload_);
        rel(ib_);
        rel(vb_);
        rel(pso_);
        rel(rootSig_);
        rel(srvHeap_);
        rel(dsvHeap_);
        rel(rtvHeap_);
        if (d3d12Module_) {
            FreeLibrary(d3d12Module_);
            d3d12Module_ = nullptr;
        }
        dev_ = nullptr;
        initialized_ = false;
    }

private:
    bool CreateSceneTargets(std::uint32_t w, std::uint32_t h) {
        auto* d3d = static_cast<ID3D12Device*>(dev_->ActiveDevice());
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC crd{};
        crd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        crd.Width = w;
        crd.Height = h;
        crd.DepthOrArraySize = 1u;
        crd.MipLevels = 1u;
        crd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        crd.SampleDesc.Count = 1u;
        crd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE ccv{};
        ccv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        ccv.Color[0] = 0.06f; ccv.Color[1] = 0.085f; ccv.Color[2] = 0.135f; ccv.Color[3] = 1.0f;
        if (FAILED(d3d->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &crd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                &ccv, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&sceneColorRes_)))) {
            return false;
        }
        d3d->CreateRenderTargetView(sceneColorRes_, nullptr, rtvHeap_->GetCPUDescriptorHandleForHeapStart());

        D3D12_RESOURCE_DESC drd = crd;
        drd.Format = DXGI_FORMAT_D32_FLOAT;
        drd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE dcv{};
        dcv.Format = DXGI_FORMAT_D32_FLOAT;
        dcv.DepthStencil.Depth = 1.0f;
        if (FAILED(d3d->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &drd, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                &dcv, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&depthRes_)))) {
            ReleaseSceneTargets();
            return false;
        }
        d3d->CreateDepthStencilView(depthRes_, nullptr, dsvHeap_->GetCPUDescriptorHandleForHeapStart());

        sceneColorHandle_ = dev_->WrapExternalResource(
            sceneColorRes_,
            w,
            h,
            aero::TextureFormat::RGBA8_UNORM,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        return sceneColorHandle_.IsValid();
    }

    void ReleaseSceneTargets() noexcept {
        if (dev_ && sceneColorHandle_.IsValid()) {
            dev_->DestroyTexture(sceneColorHandle_);
            sceneColorHandle_ = aero::TextureHandle::Invalid();
        }
        if (depthRes_) { depthRes_->Release(); depthRes_ = nullptr; }
        if (sceneColorRes_) { sceneColorRes_->Release(); sceneColorRes_ = nullptr; }
    }

    aero::D3D12RenderDevice* dev_ = nullptr;
    HMODULE d3d12Module_ = nullptr;
    std::uint32_t width_ = 0u;
    std::uint32_t height_ = 0u;
    std::uint32_t diegW_ = 512u;
    std::uint32_t diegH_ = 320u;
    bool initialized_ = false;
    std::string diag_;
    SceneMeshRanges ranges_{};
    std::vector<DrawItem> draws_;

    ID3D12DescriptorHeap* rtvHeap_ = nullptr;
    ID3D12DescriptorHeap* dsvHeap_ = nullptr;
    ID3D12DescriptorHeap* srvHeap_ = nullptr;
    ID3D12RootSignature* rootSig_ = nullptr;
    ID3D12PipelineState* pso_ = nullptr;
    ID3D12Resource* vb_ = nullptr;
    ID3D12Resource* ib_ = nullptr;
    ID3D12Resource* cbUpload_ = nullptr;
    std::uint8_t* cbCpuBase_ = nullptr;
    D3D12_VERTEX_BUFFER_VIEW vbView_{};
    D3D12_INDEX_BUFFER_VIEW ibView_{};

    aero::RenderTargetHandle diegRt_{};
    ID3D12Resource* sceneColorRes_ = nullptr;
    ID3D12Resource* depthRes_ = nullptr;
    aero::TextureHandle sceneColorHandle_{};
};
#endif

class VulkanScene3DRenderer final : public IScene3DRenderer {
public:
    static constexpr std::size_t kMaxDrawsPerFrame = 32u;

    explicit VulkanScene3DRenderer(aero::VulkanRenderDevice* dev) : dev_(dev) {}
    ~VulkanScene3DRenderer() override { Shutdown(); }

    bool Init(const Scene3DInitConfig& cfg, std::string* outDiag) {
        using namespace aero::rhi::vk;
        if (!dev_ || !dev_->ActiveDevice() || !dev_->ActivePhysicalDevice() || !dev_->ActiveInstance()) {
            if (outDiag) *outDiag = "VulkanRenderDevice not initialized.";
            return false;
        }
        width_ = std::max<std::uint32_t>(1u, cfg.width);
        height_ = std::max<std::uint32_t>(1u, cfg.height);
        diegW_ = std::max<std::uint32_t>(64u, cfg.diegeticWidth);
        diegH_ = std::max<std::uint32_t>(64u, cfg.diegeticHeight);

        vkInst_ = static_cast<VkInstance>(dev_->ActiveInstance());
        vkPhys_ = static_cast<VkPhysicalDevice>(dev_->ActivePhysicalDevice());
        vkDev_ = static_cast<VkDevice>(dev_->ActiveDevice());

        using PfnGetInstProc = void* (AERO_VKAPI*)(VkInstance, const char*);
        auto pfnGipa = reinterpret_cast<PfnGetInstProc>(dev_->GetInstanceProcAddrPtr());
        if (!pfnGipa) return false;
        auto loadInst = [&](const char* name) { return pfnGipa(vkInst_, name); };
        pfnGetPhysMemProps_ = reinterpret_cast<PfnGetPhysMemProps>(loadInst("vkGetPhysicalDeviceMemoryProperties"));
        pfnGetDevProc_ = reinterpret_cast<PfnGetDevProc>(loadInst("vkGetDeviceProcAddr"));
        if (!pfnGetPhysMemProps_ || !pfnGetDevProc_) return false;
        pfnGetPhysMemProps_(vkPhys_, &memProps_);

        auto loadDev = [&](const char* name) { return pfnGetDevProc_(vkDev_, name); };
        pfnCreateBuffer_ = reinterpret_cast<PfnCreateBuffer>(loadDev("vkCreateBuffer"));
        pfnDestroyBuffer_ = reinterpret_cast<PfnDestroyBuffer>(loadDev("vkDestroyBuffer"));
        pfnGetBufMemReq_ = reinterpret_cast<PfnGetBufMemReq>(loadDev("vkGetBufferMemoryRequirements"));
        pfnBindBufMem_ = reinterpret_cast<PfnBindBufMem>(loadDev("vkBindBufferMemory"));
        pfnAllocMem_ = reinterpret_cast<PfnAllocMem>(loadDev("vkAllocateMemory"));
        pfnFreeMem_ = reinterpret_cast<PfnFreeMem>(loadDev("vkFreeMemory"));
        pfnMapMem_ = reinterpret_cast<PfnMapMem>(loadDev("vkMapMemory"));
        pfnUnmapMem_ = reinterpret_cast<PfnUnmapMem>(loadDev("vkUnmapMemory"));
        pfnCreateImage_ = reinterpret_cast<PfnCreateImage>(loadDev("vkCreateImage"));
        pfnDestroyImage_ = reinterpret_cast<PfnDestroyImage>(loadDev("vkDestroyImage"));
        pfnGetImgMemReq_ = reinterpret_cast<PfnGetImgMemReq>(loadDev("vkGetImageMemoryRequirements"));
        pfnBindImgMem_ = reinterpret_cast<PfnBindImgMem>(loadDev("vkBindImageMemory"));
        pfnCreateImageView_ = reinterpret_cast<PfnCreateImageView>(loadDev("vkCreateImageView"));
        pfnDestroyImageView_ = reinterpret_cast<PfnDestroyImageView>(loadDev("vkDestroyImageView"));
        pfnCreateSampler_ = reinterpret_cast<PfnCreateSampler>(loadDev("vkCreateSampler"));
        pfnDestroySampler_ = reinterpret_cast<PfnDestroySampler>(loadDev("vkDestroySampler"));
        pfnCreateShaderModule_ = reinterpret_cast<PfnCreateShaderModule>(loadDev("vkCreateShaderModule"));
        pfnDestroyShaderModule_ = reinterpret_cast<PfnDestroyShaderModule>(loadDev("vkDestroyShaderModule"));
        pfnCreateDescSetLayout_ = reinterpret_cast<PfnCreateDescSetLayout>(loadDev("vkCreateDescriptorSetLayout"));
        pfnDestroyDescSetLayout_ = reinterpret_cast<PfnDestroyDescSetLayout>(loadDev("vkDestroyDescriptorSetLayout"));
        pfnCreateDescPool_ = reinterpret_cast<PfnCreateDescPool>(loadDev("vkCreateDescriptorPool"));
        pfnDestroyDescPool_ = reinterpret_cast<PfnDestroyDescPool>(loadDev("vkDestroyDescriptorPool"));
        pfnAllocDescSets_ = reinterpret_cast<PfnAllocDescSets>(loadDev("vkAllocateDescriptorSets"));
        pfnUpdateDescSets_ = reinterpret_cast<PfnUpdateDescSets>(loadDev("vkUpdateDescriptorSets"));
        pfnCreatePipeLayout_ = reinterpret_cast<PfnCreatePipeLayout>(loadDev("vkCreatePipelineLayout"));
        pfnDestroyPipeLayout_ = reinterpret_cast<PfnDestroyPipeLayout>(loadDev("vkDestroyPipelineLayout"));
        pfnCreateRenderPass_ = reinterpret_cast<PfnCreateRenderPass>(loadDev("vkCreateRenderPass"));
        pfnDestroyRenderPass_ = reinterpret_cast<PfnDestroyRenderPass>(loadDev("vkDestroyRenderPass"));
        pfnCreateFramebuffer_ = reinterpret_cast<PfnCreateFramebuffer>(loadDev("vkCreateFramebuffer"));
        pfnDestroyFramebuffer_ = reinterpret_cast<PfnDestroyFramebuffer>(loadDev("vkDestroyFramebuffer"));
        pfnCreateGfxPipes_ = reinterpret_cast<PfnCreateGfxPipes>(loadDev("vkCreateGraphicsPipelines"));
        pfnDestroyPipe_ = reinterpret_cast<PfnDestroyPipe>(loadDev("vkDestroyPipeline"));
        pfnCmdBeginRp_ = reinterpret_cast<PfnCmdBeginRp>(loadDev("vkCmdBeginRenderPass"));
        pfnCmdEndRp_ = reinterpret_cast<PfnCmdEndRp>(loadDev("vkCmdEndRenderPass"));
        pfnCmdBindPipe_ = reinterpret_cast<PfnCmdBindPipe>(loadDev("vkCmdBindPipeline"));
        pfnCmdSetVp_ = reinterpret_cast<PfnCmdSetVp>(loadDev("vkCmdSetViewport"));
        pfnCmdSetScissor_ = reinterpret_cast<PfnCmdSetScissor>(loadDev("vkCmdSetScissor"));
        pfnCmdBindDescSets_ = reinterpret_cast<PfnCmdBindDescSets>(loadDev("vkCmdBindDescriptorSets"));
        pfnCmdBindVbs_ = reinterpret_cast<PfnCmdBindVbs>(loadDev("vkCmdBindVertexBuffers"));
        pfnCmdBindIb_ = reinterpret_cast<PfnCmdBindIb>(loadDev("vkCmdBindIndexBuffer"));
        pfnCmdDrawIdx_ = reinterpret_cast<PfnCmdDrawIdx>(loadDev("vkCmdDrawIndexed"));
        pfnCmdPipeBarrier_ = reinterpret_cast<PfnCmdPipeBarrier>(loadDev("vkCmdPipelineBarrier"));

        if (!pfnCreateBuffer_ || !pfnCreateShaderModule_ || !pfnCreateRenderPass_ || !pfnCreateGfxPipes_) {
            Shutdown();
            return false;
        }

        // RenderPass: 0=color (CLEAR->STORE, COLOR_ATTACHMENT_OPTIMAL->SHADER_READ_ONLY_OPTIMAL), 1=depth
        VkAttachmentDescription atts[2]{};
        atts[0].format = VK_FORMAT_R8G8B8A8_UNORM;
        atts[0].samples = 1u;
        atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        atts[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        atts[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        atts[1].format = 126; // VK_FORMAT_D32_SFLOAT
        atts[1].samples = 1u;
        atts[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        atts[1].storeOp = 1u; // VK_ATTACHMENT_STORE_OP_DONT_CARE
        atts[1].initialLayout = 3; // VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
        atts[1].finalLayout = 3;

        VkAttachmentReference colorRef{0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depthRef{1u, 3};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = 0u;
        sub.colorAttachmentCount = 1u;
        sub.pColorAttachments = &colorRef;
        sub.pDepthStencilAttachment = &depthRef;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0u;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | 0x100u;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | 0x100u;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | 0x400u;

        VkRenderPassCreateInfo rpci{};
        rpci.attachmentCount = 2u;
        rpci.pAttachments = atts;
        rpci.subpassCount = 1u;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1u;
        rpci.pDependencies = &dep;
        if (pfnCreateRenderPass_(vkDev_, &rpci, nullptr, &renderPass_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        // Descriptor set layout: 0=UBO, 1=SampledImage, 2=Sampler
        VkDescriptorSetLayoutBinding bindings[3]{};
        bindings[0].binding = 0u;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1u;
        bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[1].binding = 1u;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        bindings[1].descriptorCount = 1u;
        bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[2].binding = 2u;
        bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        bindings[2].descriptorCount = 1u;
        bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.bindingCount = 3u;
        dslci.pBindings = bindings;
        if (pfnCreateDescSetLayout_(vkDev_, &dslci, nullptr, &descLayout_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkPipelineLayoutCreateInfo plci{};
        plci.setLayoutCount = 1u;
        plci.pSetLayouts = &descLayout_;
        if (pfnCreatePipeLayout_(vkDev_, &plci, nullptr, &pipeLayout_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkShaderModuleCreateInfo vsCi{};
        vsCi.codeSize = sizeof(kScene3D_VS_SPIRV);
        vsCi.pCode = reinterpret_cast<const std::uint32_t*>(kScene3D_VS_SPIRV);
        VkShaderModuleCreateInfo psCi{};
        psCi.codeSize = sizeof(kScene3D_PS_SPIRV);
        psCi.pCode = reinterpret_cast<const std::uint32_t*>(kScene3D_PS_SPIRV);
        if (pfnCreateShaderModule_(vkDev_, &vsCi, nullptr, &vsMod_) != VK_SUCCESS ||
            pfnCreateShaderModule_(vkDev_, &psCi, nullptr, &psMod_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vsMod_;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = psMod_;

        VkVertexInputBindingDescription vbind{0u, sizeof(Vertex3D), 0u};
        VkVertexInputAttributeDescription vattrs[4]{
            {0u, 0u, 106 /*R32G32B32_SFLOAT*/, 0u},
            {1u, 0u, 106 /*R32G32B32_SFLOAT*/, 12u},
            {2u, 0u, VK_FORMAT_R32G32_SFLOAT, 24u},
            {3u, 0u, 109 /*R32G32B32A32_SFLOAT*/, 32u},
        };
        VkPipelineVertexInputStateCreateInfo vis{};
        vis.vertexBindingDescriptionCount = 1u;
        vis.pVertexBindingDescriptions = &vbind;
        vis.vertexAttributeDescriptionCount = 4u;
        vis.pVertexAttributeDescriptions = vattrs;

        VkPipelineInputAssemblyStateCreateInfo ias{};
        VkViewport dummyVp{};
        VkRect2D dummySc{};
        VkPipelineViewportStateCreateInfo vps{};
        vps.pViewports = &dummyVp;
        vps.pScissors = &dummySc;
        VkPipelineRasterizationStateCreateInfo ras{};
        VkPipelineMultisampleStateCreateInfo mss{};
        VkPipelineDepthStencilStateCreateInfo dss{};
        dss.depthTestEnable = VK_TRUE;
        dss.depthWriteEnable = VK_TRUE;
        dss.depthCompareOp = 3u; // LESS_OR_EQUAL
        VkPipelineColorBlendAttachmentState cba{};
        VkPipelineColorBlendStateCreateInfo cbs{};
        cbs.attachmentCount = 1u;
        cbs.pAttachments = &cba;
        const std::uint32_t dynStates[2]{0u, 1u};
        VkPipelineDynamicStateCreateInfo dyns{};
        dyns.dynamicStateCount = 2u;
        dyns.pDynamicStates = dynStates;

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.stageCount = 2u;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vis;
        gpci.pInputAssemblyState = &ias;
        gpci.pViewportState = &vps;
        gpci.pRasterizationState = &ras;
        gpci.pMultisampleState = &mss;
        gpci.pDepthStencilState = &dss;
        gpci.pColorBlendState = &cbs;
        gpci.pDynamicState = &dyns;
        gpci.layout = pipeLayout_;
        gpci.renderPass = renderPass_;
        if (pfnCreateGfxPipes_(vkDev_, VK_NULL_HANDLE, 1u, &gpci, nullptr, &pipeline_) != VK_SUCCESS) {
            if (outDiag) *outDiag = "Failed to create Vulkan Scene3D pipeline.";
            Shutdown();
            return false;
        }

        VkSamplerCreateInfo sci{};
        if (pfnCreateSampler_(vkDev_, &sci, nullptr, &sampler_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        // Buffers (host-visible coherent for simplicity & zero-barrier upload)
        std::vector<Vertex3D> verts;
        std::vector<std::uint32_t> indices;
        BuildSceneMesh(verts, indices, ranges_);

        const std::size_t vbBytes = verts.size() * sizeof(Vertex3D);
        const std::size_t ibBytes = indices.size() * sizeof(std::uint32_t);
        const std::size_t uboBytes = 3u * kMaxDrawsPerFrame * kCbAlignedBytes;
        if (!CreateHostBuffer(vbBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vb_, vbMem_, verts.data()) ||
            !CreateHostBuffer(ibBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, ib_, ibMem_, indices.data()) ||
            !CreateHostBuffer(uboBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, ubo_, uboMem_, nullptr)) {
            Shutdown();
            return false;
        }
        if (pfnMapMem_(vkDev_, uboMem_, 0u, uboBytes, 0u, reinterpret_cast<void**>(&uboCpuBase_)) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        // Descriptor pool & sets
        const std::uint32_t totalSets = static_cast<std::uint32_t>(3u * kMaxDrawsPerFrame);
        VkDescriptorPoolSize poolSizes[3]{
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, totalSets},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, totalSets},
            {VK_DESCRIPTOR_TYPE_SAMPLER, totalSets},
        };
        VkDescriptorPoolCreateInfo dpci{};
        dpci.maxSets = totalSets;
        dpci.poolSizeCount = 3u;
        dpci.pPoolSizes = poolSizes;
        if (pfnCreateDescPool_(vkDev_, &dpci, nullptr, &descPool_) != VK_SUCCESS) {
            Shutdown();
            return false;
        }
        std::vector<VkDescriptorSetLayout> layouts(totalSets, descLayout_);
        descSets_.resize(totalSets, VK_NULL_HANDLE);
        VkDescriptorSetAllocateInfo dsai{};
        dsai.descriptorPool = descPool_;
        dsai.descriptorSetCount = totalSets;
        dsai.pSetLayouts = layouts.data();
        if (pfnAllocDescSets_(vkDev_, &dsai, descSets_.data()) != VK_SUCCESS) {
            Shutdown();
            return false;
        }

        aero::RenderTargetDesc rtd{};
        rtd.width = diegW_;
        rtd.height = diegH_;
        rtd.format = aero::TextureFormat::RGBA8_UNORM;
        rtd.debugName = "DiegeticMonitorRT";
        diegRt_ = dev_->CreateRenderTarget(rtd);
        if (!diegRt_.IsValid()) {
            Shutdown();
            return false;
        }

        if (!CreateSceneTargets(width_, height_)) {
            Shutdown();
            return false;
        }
        initialized_ = true;
        diag_ = "VulkanScene3DRenderer ready.";
        if (outDiag) *outDiag = diag_;
        return true;
    }

    bool IsInitialized() const noexcept override { return initialized_; }
    aero::TextureHandle SceneColorTexture() const noexcept override { return sceneColorHandle_; }
    aero::RenderTargetHandle DiegeticRenderTarget() const noexcept override { return diegRt_; }
    std::uint32_t Width() const noexcept override { return width_; }
    std::uint32_t Height() const noexcept override { return height_; }
    std::string_view LastDiagnostics() const noexcept override { return diag_; }

    bool Resize(std::uint32_t width, std::uint32_t height) override {
        const std::uint32_t nw = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nh = std::max<std::uint32_t>(1u, height);
        if (nw == width_ && nh == height_) return true;
        dev_->WaitForGpuIdle();
        ReleaseSceneTargets();
        width_ = nw;
        height_ = nh;
        return CreateSceneTargets(width_, height_);
    }

    void Render(const aero::NativeCommandContext& cmdCtx, float timeSec, bool flipVulkanY) override {
        using namespace aero::rhi::vk;
        if (!initialized_ || !dev_) return;
        auto cb = static_cast<VkCommandBuffer>(
            cmdCtx.commandList ? cmdCtx.commandList : dev_->ActiveCommandBuffer());
        if (!cb) return;

        // Transition sceneColor -> COLOR_ATTACHMENT_OPTIMAL
        const std::uint32_t curLayout = dev_->GetTextureLayout(sceneColorHandle_);
        {
            VkImageMemoryBarrier bar{};
            bar.srcAccessMask = (curLayout == static_cast<std::uint32_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
                ? VK_ACCESS_SHADER_READ_BIT
                : 0u;
            bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            bar.oldLayout = static_cast<VkImageLayout>(curLayout);
            bar.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            bar.image = sceneColorImg_;
            bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
            pfnCmdPipeBarrier_(
                cb,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                0u, 0u, nullptr, 0u, nullptr, 1u, &bar);
        }

        if (depthNeedsInit_) {
            VkImageMemoryBarrier dbar{};
            dbar.dstAccessMask = 0x400u;
            dbar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            dbar.newLayout = 3; // DEPTH_STENCIL_ATTACHMENT_OPTIMAL
            dbar.image = depthImg_;
            dbar.subresourceRange = {0x2u /*DEPTH*/, 0u, 1u, 0u, 1u};
            pfnCmdPipeBarrier_(
                cb,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                0x100u /*EARLY_FRAGMENT_TESTS*/,
                0u, 0u, nullptr, 0u, nullptr, 1u, &dbar);
            depthNeedsInit_ = false;
        }

        VkClearValue clears[2]{};
        clears[0].color.float32[0] = 0.06f;
        clears[0].color.float32[1] = 0.085f;
        clears[0].color.float32[2] = 0.135f;
        clears[0].color.float32[3] = 1.0f;
        clears[1].depthStencil.depth = 1.0f;

        VkRenderPassBeginInfo rpbi{};
        rpbi.renderPass = renderPass_;
        rpbi.framebuffer = framebuffer_;
        rpbi.renderArea = {{0, 0}, {width_, height_}};
        rpbi.clearValueCount = 2u;
        rpbi.pClearValues = clears;
        pfnCmdBeginRp_(cb, &rpbi, 0u /*INLINE*/);

        pfnCmdBindPipe_(cb, 0u, pipeline_);
        const VkViewport vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {width_, height_}};
        pfnCmdSetVp_(cb, 0u, 1u, &vp);
        pfnCmdSetScissor_(cb, 0u, 1u, &sc);

        const VkDeviceSize vbOff = 0u;
        pfnCmdBindVbs_(cb, 0u, 1u, &vb_, &vbOff);
        pfnCmdBindIb_(cb, ib_, 0u, 1u /*UINT32*/);

        const auto diegView = static_cast<VkImageView>(dev_->GetRenderTargetImageView(diegRt_));
        BuildDrawList(ranges_, width_, height_, timeSec, flipVulkanY, draws_);
        const std::size_t slot = static_cast<std::size_t>(cmdCtx.frameInFlight % 3u);
        const std::size_t drawCount = std::min(draws_.size(), kMaxDrawsPerFrame);

        for (std::size_t i = 0u; i < drawCount; ++i) {
            const std::size_t dsIdx = slot * kMaxDrawsPerFrame + i;
            const std::size_t byteOff = dsIdx * kCbAlignedBytes;
            std::memcpy(uboCpuBase_ + byteOff, &draws_[i].cb, sizeof(draws_[i].cb));

            VkDescriptorBufferInfo bi{ubo_, byteOff, sizeof(Scene3DCB)};
            VkDescriptorImageInfo ii{VK_NULL_HANDLE, diegView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo si{sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};

            VkWriteDescriptorSet writes[3]{};
            writes[0].dstSet = descSets_[dsIdx];
            writes[0].dstBinding = 0u;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[0].pBufferInfo = &bi;
            writes[1].dstSet = descSets_[dsIdx];
            writes[1].dstBinding = 1u;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            writes[1].pImageInfo = &ii;
            writes[2].dstSet = descSets_[dsIdx];
            writes[2].dstBinding = 2u;
            writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            writes[2].pImageInfo = &si;
            pfnUpdateDescSets_(vkDev_, 3u, writes, 0u, nullptr);

            pfnCmdBindDescSets_(cb, 0u, pipeLayout_, 0u, 1u, &descSets_[dsIdx], 0u, nullptr);
            pfnCmdDrawIdx_(cb, draws_[i].indexCount, 1u, draws_[i].indexStart, 0, 0u);
        }

        pfnCmdEndRp_(cb);
        dev_->SetTextureLayout(sceneColorHandle_, static_cast<std::uint32_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    }

    void Shutdown() noexcept override {
        using namespace aero::rhi::vk;
        if (!initialized_ && !dev_ && !vkDev_) {
            return;
        }
        if (dev_) {
            dev_->WaitForGpuIdle();
        }
        ReleaseSceneTargets();
        if (dev_ && diegRt_.IsValid()) {
            dev_->DestroyRenderTarget(diegRt_);
            diegRt_ = aero::RenderTargetHandle::Invalid();
        }
        if (vkDev_) {
            if (uboCpuBase_ && uboMem_ && pfnUnmapMem_) {
                pfnUnmapMem_(vkDev_, uboMem_);
                uboCpuBase_ = nullptr;
            }
            if (descPool_ && pfnDestroyDescPool_) { pfnDestroyDescPool_(vkDev_, descPool_, nullptr); descPool_ = VK_NULL_HANDLE; }
            if (ubo_ && pfnDestroyBuffer_) { pfnDestroyBuffer_(vkDev_, ubo_, nullptr); ubo_ = VK_NULL_HANDLE; }
            if (uboMem_ && pfnFreeMem_) { pfnFreeMem_(vkDev_, uboMem_, nullptr); uboMem_ = VK_NULL_HANDLE; }
            if (ib_ && pfnDestroyBuffer_) { pfnDestroyBuffer_(vkDev_, ib_, nullptr); ib_ = VK_NULL_HANDLE; }
            if (ibMem_ && pfnFreeMem_) { pfnFreeMem_(vkDev_, ibMem_, nullptr); ibMem_ = VK_NULL_HANDLE; }
            if (vb_ && pfnDestroyBuffer_) { pfnDestroyBuffer_(vkDev_, vb_, nullptr); vb_ = VK_NULL_HANDLE; }
            if (vbMem_ && pfnFreeMem_) { pfnFreeMem_(vkDev_, vbMem_, nullptr); vbMem_ = VK_NULL_HANDLE; }
            if (sampler_ && pfnDestroySampler_) { pfnDestroySampler_(vkDev_, sampler_, nullptr); sampler_ = VK_NULL_HANDLE; }
            if (pipeline_ && pfnDestroyPipe_) { pfnDestroyPipe_(vkDev_, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
            if (psMod_ && pfnDestroyShaderModule_) { pfnDestroyShaderModule_(vkDev_, psMod_, nullptr); psMod_ = VK_NULL_HANDLE; }
            if (vsMod_ && pfnDestroyShaderModule_) { pfnDestroyShaderModule_(vkDev_, vsMod_, nullptr); vsMod_ = VK_NULL_HANDLE; }
            if (pipeLayout_ && pfnDestroyPipeLayout_) { pfnDestroyPipeLayout_(vkDev_, pipeLayout_, nullptr); pipeLayout_ = VK_NULL_HANDLE; }
            if (descLayout_ && pfnDestroyDescSetLayout_) { pfnDestroyDescSetLayout_(vkDev_, descLayout_, nullptr); descLayout_ = VK_NULL_HANDLE; }
            if (renderPass_ && pfnDestroyRenderPass_) { pfnDestroyRenderPass_(vkDev_, renderPass_, nullptr); renderPass_ = VK_NULL_HANDLE; }
        }
        dev_ = nullptr;
        vkInst_ = nullptr;
        vkPhys_ = nullptr;
        vkDev_ = nullptr;
        initialized_ = false;
    }

private:
    using PfnGetPhysMemProps = void (AERO_VKAPI*)(aero::rhi::vk::VkPhysicalDevice, aero::rhi::vk::VkPhysicalDeviceMemoryProperties*);
    using PfnGetDevProc = void* (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const char*);
    using PfnCreateBuffer = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkBufferCreateInfo*, const void*, aero::rhi::vk::VkBuffer*);
    using PfnDestroyBuffer = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkBuffer, const void*);
    using PfnGetBufMemReq = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkBuffer, aero::rhi::vk::VkMemoryRequirements*);
    using PfnBindBufMem = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkBuffer, aero::rhi::vk::VkDeviceMemory, aero::rhi::vk::VkDeviceSize);
    using PfnAllocMem = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkMemoryAllocateInfo*, const void*, aero::rhi::vk::VkDeviceMemory*);
    using PfnFreeMem = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkDeviceMemory, const void*);
    using PfnMapMem = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkDeviceMemory, aero::rhi::vk::VkDeviceSize, aero::rhi::vk::VkDeviceSize, aero::rhi::vk::VkFlags, void**);
    using PfnUnmapMem = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkDeviceMemory);
    using PfnCreateImage = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkImageCreateInfo*, const void*, aero::rhi::vk::VkImage*);
    using PfnDestroyImage = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkImage, const void*);
    using PfnGetImgMemReq = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkImage, aero::rhi::vk::VkMemoryRequirements*);
    using PfnBindImgMem = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkImage, aero::rhi::vk::VkDeviceMemory, aero::rhi::vk::VkDeviceSize);
    using PfnCreateImageView = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkImageViewCreateInfo*, const void*, aero::rhi::vk::VkImageView*);
    using PfnDestroyImageView = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkImageView, const void*);
    using PfnCreateSampler = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkSamplerCreateInfo*, const void*, aero::rhi::vk::VkSampler*);
    using PfnDestroySampler = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkSampler, const void*);
    using PfnCreateShaderModule = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkShaderModuleCreateInfo*, const void*, aero::rhi::vk::VkShaderModule*);
    using PfnDestroyShaderModule = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkShaderModule, const void*);
    using PfnCreateDescSetLayout = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkDescriptorSetLayoutCreateInfo*, const void*, aero::rhi::vk::VkDescriptorSetLayout*);
    using PfnDestroyDescSetLayout = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkDescriptorSetLayout, const void*);
    using PfnCreateDescPool = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkDescriptorPoolCreateInfo*, const void*, aero::rhi::vk::VkDescriptorPool*);
    using PfnDestroyDescPool = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkDescriptorPool, const void*);
    using PfnAllocDescSets = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkDescriptorSetAllocateInfo*, aero::rhi::vk::VkDescriptorSet*);
    using PfnUpdateDescSets = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, std::uint32_t, const aero::rhi::vk::VkWriteDescriptorSet*, std::uint32_t, const void*);
    using PfnCreatePipeLayout = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkPipelineLayoutCreateInfo*, const void*, aero::rhi::vk::VkPipelineLayout*);
    using PfnDestroyPipeLayout = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkPipelineLayout, const void*);
    using PfnCreateRenderPass = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkRenderPassCreateInfo*, const void*, aero::rhi::vk::VkRenderPass*);
    using PfnDestroyRenderPass = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkRenderPass, const void*);
    using PfnCreateFramebuffer = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, const aero::rhi::vk::VkFramebufferCreateInfo*, const void*, aero::rhi::vk::VkFramebuffer*);
    using PfnDestroyFramebuffer = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkFramebuffer, const void*);
    using PfnCreateGfxPipes = aero::rhi::vk::VkResult (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkPipelineCache, std::uint32_t, const aero::rhi::vk::VkGraphicsPipelineCreateInfo*, const void*, aero::rhi::vk::VkPipeline*);
    using PfnDestroyPipe = void (AERO_VKAPI*)(aero::rhi::vk::VkDevice, aero::rhi::vk::VkPipeline, const void*);
    using PfnCmdBeginRp = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, const aero::rhi::vk::VkRenderPassBeginInfo*, std::uint32_t);
    using PfnCmdEndRp = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer);
    using PfnCmdBindPipe = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, aero::rhi::vk::VkPipeline);
    using PfnCmdSetVp = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, std::uint32_t, const aero::rhi::vk::VkViewport*);
    using PfnCmdSetScissor = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, std::uint32_t, const aero::rhi::vk::VkRect2D*);
    using PfnCmdBindDescSets = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, aero::rhi::vk::VkPipelineLayout, std::uint32_t, std::uint32_t, const aero::rhi::vk::VkDescriptorSet*, std::uint32_t, const std::uint32_t*);
    using PfnCmdBindVbs = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, std::uint32_t, const aero::rhi::vk::VkBuffer*, const aero::rhi::vk::VkDeviceSize*);
    using PfnCmdBindIb = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, aero::rhi::vk::VkBuffer, aero::rhi::vk::VkDeviceSize, std::uint32_t);
    using PfnCmdDrawIdx = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t, std::uint32_t);
    using PfnCmdPipeBarrier = void (AERO_VKAPI*)(aero::rhi::vk::VkCommandBuffer, aero::rhi::vk::VkFlags, aero::rhi::vk::VkFlags, aero::rhi::vk::VkFlags, std::uint32_t, const void*, std::uint32_t, const void*, std::uint32_t, const aero::rhi::vk::VkImageMemoryBarrier*);

    std::uint32_t FindMemType(std::uint32_t typeBits, aero::rhi::vk::VkFlags props) const noexcept {
        for (std::uint32_t i = 0u; i < memProps_.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0u &&
                (memProps_.memoryTypes[i].propertyFlags & props) == props) {
                return i;
            }
        }
        return 0u;
    }

    bool CreateHostBuffer(
        std::size_t bytes,
        aero::rhi::vk::VkFlags usage,
        aero::rhi::vk::VkBuffer& outBuf,
        aero::rhi::vk::VkDeviceMemory& outMem,
        const void* initData) {
        using namespace aero::rhi::vk;
        VkBufferCreateInfo bci{};
        bci.size = bytes;
        bci.usage = usage;
        if (pfnCreateBuffer_(vkDev_, &bci, nullptr, &outBuf) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        pfnGetBufMemReq_(vkDev_, outBuf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = FindMemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (pfnAllocMem_(vkDev_, &mai, nullptr, &outMem) != VK_SUCCESS ||
            pfnBindBufMem_(vkDev_, outBuf, outMem, 0u) != VK_SUCCESS) {
            return false;
        }
        if (initData) {
            void* p = nullptr;
            if (pfnMapMem_(vkDev_, outMem, 0u, bytes, 0u, &p) == VK_SUCCESS && p) {
                std::memcpy(p, initData, bytes);
                pfnUnmapMem_(vkDev_, outMem);
            }
        }
        return true;
    }

    bool CreateSceneTargets(std::uint32_t w, std::uint32_t h) {
        using namespace aero::rhi::vk;
        auto createImg = [&](VkFormat fmt, VkFlags usage, VkFlags aspect, VkImage& outImg, VkDeviceMemory& outMem, VkImageView& outView) -> bool {
            VkImageCreateInfo ici{};
            ici.format = fmt;
            ici.extent = {w, h, 1u};
            ici.usage = usage;
            if (pfnCreateImage_(vkDev_, &ici, nullptr, &outImg) != VK_SUCCESS) return false;
            VkMemoryRequirements mr{};
            pfnGetImgMemReq_(vkDev_, outImg, &mr);
            VkMemoryAllocateInfo mai{};
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = FindMemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (pfnAllocMem_(vkDev_, &mai, nullptr, &outMem) != VK_SUCCESS ||
                pfnBindImgMem_(vkDev_, outImg, outMem, 0u) != VK_SUCCESS) {
                return false;
            }
            VkImageViewCreateInfo ivci{};
            ivci.image = outImg;
            ivci.format = fmt;
            ivci.subresourceRange = {aspect, 0u, 1u, 0u, 1u};
            return pfnCreateImageView_(vkDev_, &ivci, nullptr, &outView) == VK_SUCCESS;
        };

        if (!createImg(
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT,
                sceneColorImg_, sceneColorMem_, sceneColorView_) ||
            !createImg(
                126 /*D32_SFLOAT*/,
                0x20u /*DEPTH_STENCIL_ATTACHMENT_BIT*/,
                0x2u /*DEPTH_BIT*/,
                depthImg_, depthMem_, depthView_)) {
            ReleaseSceneTargets();
            return false;
        }
        depthNeedsInit_ = true;

        VkImageView fbViews[2]{sceneColorView_, depthView_};
        VkFramebufferCreateInfo fbci{};
        fbci.renderPass = renderPass_;
        fbci.attachmentCount = 2u;
        fbci.pAttachments = fbViews;
        fbci.width = w;
        fbci.height = h;
        if (pfnCreateFramebuffer_(vkDev_, &fbci, nullptr, &framebuffer_) != VK_SUCCESS) {
            ReleaseSceneTargets();
            return false;
        }

        sceneColorHandle_ = dev_->WrapExternalImage(
            sceneColorImg_,
            sceneColorView_,
            w,
            h,
            aero::TextureFormat::RGBA8_UNORM,
            static_cast<std::uint32_t>(VK_IMAGE_LAYOUT_UNDEFINED),
            false);
        return sceneColorHandle_.IsValid();
    }

    void ReleaseSceneTargets() noexcept {
        using namespace aero::rhi::vk;
        if (dev_ && sceneColorHandle_.IsValid()) {
            dev_->DestroyTexture(sceneColorHandle_);
            sceneColorHandle_ = aero::TextureHandle::Invalid();
        }
        if (vkDev_) {
            if (framebuffer_ && pfnDestroyFramebuffer_) { pfnDestroyFramebuffer_(vkDev_, framebuffer_, nullptr); framebuffer_ = VK_NULL_HANDLE; }
            if (depthView_ && pfnDestroyImageView_) { pfnDestroyImageView_(vkDev_, depthView_, nullptr); depthView_ = VK_NULL_HANDLE; }
            if (depthImg_ && pfnDestroyImage_) { pfnDestroyImage_(vkDev_, depthImg_, nullptr); depthImg_ = VK_NULL_HANDLE; }
            if (depthMem_ && pfnFreeMem_) { pfnFreeMem_(vkDev_, depthMem_, nullptr); depthMem_ = VK_NULL_HANDLE; }
            if (sceneColorView_ && pfnDestroyImageView_) { pfnDestroyImageView_(vkDev_, sceneColorView_, nullptr); sceneColorView_ = VK_NULL_HANDLE; }
            if (sceneColorImg_ && pfnDestroyImage_) { pfnDestroyImage_(vkDev_, sceneColorImg_, nullptr); sceneColorImg_ = VK_NULL_HANDLE; }
            if (sceneColorMem_ && pfnFreeMem_) { pfnFreeMem_(vkDev_, sceneColorMem_, nullptr); sceneColorMem_ = VK_NULL_HANDLE; }
        }
    }

    aero::VulkanRenderDevice* dev_ = nullptr;
    aero::rhi::vk::VkInstance vkInst_ = nullptr;
    aero::rhi::vk::VkPhysicalDevice vkPhys_ = nullptr;
    aero::rhi::vk::VkDevice vkDev_ = nullptr;
    aero::rhi::vk::VkPhysicalDeviceMemoryProperties memProps_{};

    std::uint32_t width_ = 0u;
    std::uint32_t height_ = 0u;
    std::uint32_t diegW_ = 512u;
    std::uint32_t diegH_ = 320u;
    bool initialized_ = false;
    bool depthNeedsInit_ = true;
    std::string diag_;
    SceneMeshRanges ranges_{};
    std::vector<DrawItem> draws_;

    PfnGetPhysMemProps pfnGetPhysMemProps_ = nullptr;
    PfnGetDevProc pfnGetDevProc_ = nullptr;
    PfnCreateBuffer pfnCreateBuffer_ = nullptr;
    PfnDestroyBuffer pfnDestroyBuffer_ = nullptr;
    PfnGetBufMemReq pfnGetBufMemReq_ = nullptr;
    PfnBindBufMem pfnBindBufMem_ = nullptr;
    PfnAllocMem pfnAllocMem_ = nullptr;
    PfnFreeMem pfnFreeMem_ = nullptr;
    PfnMapMem pfnMapMem_ = nullptr;
    PfnUnmapMem pfnUnmapMem_ = nullptr;
    PfnCreateImage pfnCreateImage_ = nullptr;
    PfnDestroyImage pfnDestroyImage_ = nullptr;
    PfnGetImgMemReq pfnGetImgMemReq_ = nullptr;
    PfnBindImgMem pfnBindImgMem_ = nullptr;
    PfnCreateImageView pfnCreateImageView_ = nullptr;
    PfnDestroyImageView pfnDestroyImageView_ = nullptr;
    PfnCreateSampler pfnCreateSampler_ = nullptr;
    PfnDestroySampler pfnDestroySampler_ = nullptr;
    PfnCreateShaderModule pfnCreateShaderModule_ = nullptr;
    PfnDestroyShaderModule pfnDestroyShaderModule_ = nullptr;
    PfnCreateDescSetLayout pfnCreateDescSetLayout_ = nullptr;
    PfnDestroyDescSetLayout pfnDestroyDescSetLayout_ = nullptr;
    PfnCreateDescPool pfnCreateDescPool_ = nullptr;
    PfnDestroyDescPool pfnDestroyDescPool_ = nullptr;
    PfnAllocDescSets pfnAllocDescSets_ = nullptr;
    PfnUpdateDescSets pfnUpdateDescSets_ = nullptr;
    PfnCreatePipeLayout pfnCreatePipeLayout_ = nullptr;
    PfnDestroyPipeLayout pfnDestroyPipeLayout_ = nullptr;
    PfnCreateRenderPass pfnCreateRenderPass_ = nullptr;
    PfnDestroyRenderPass pfnDestroyRenderPass_ = nullptr;
    PfnCreateFramebuffer pfnCreateFramebuffer_ = nullptr;
    PfnDestroyFramebuffer pfnDestroyFramebuffer_ = nullptr;
    PfnCreateGfxPipes pfnCreateGfxPipes_ = nullptr;
    PfnDestroyPipe pfnDestroyPipe_ = nullptr;
    PfnCmdBeginRp pfnCmdBeginRp_ = nullptr;
    PfnCmdEndRp pfnCmdEndRp_ = nullptr;
    PfnCmdBindPipe pfnCmdBindPipe_ = nullptr;
    PfnCmdSetVp pfnCmdSetVp_ = nullptr;
    PfnCmdSetScissor pfnCmdSetScissor_ = nullptr;
    PfnCmdBindDescSets pfnCmdBindDescSets_ = nullptr;
    PfnCmdBindVbs pfnCmdBindVbs_ = nullptr;
    PfnCmdBindIb pfnCmdBindIb_ = nullptr;
    PfnCmdDrawIdx pfnCmdDrawIdx_ = nullptr;
    PfnCmdPipeBarrier pfnCmdPipeBarrier_ = nullptr;

    aero::rhi::vk::VkRenderPass renderPass_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDescriptorSetLayout descLayout_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkPipelineLayout pipeLayout_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkShaderModule vsMod_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkShaderModule psMod_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkPipeline pipeline_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkSampler sampler_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkBuffer vb_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDeviceMemory vbMem_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkBuffer ib_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDeviceMemory ibMem_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkBuffer ubo_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDeviceMemory uboMem_ = aero::rhi::vk::VK_NULL_HANDLE;
    std::uint8_t* uboCpuBase_ = nullptr;
    aero::rhi::vk::VkDescriptorPool descPool_ = aero::rhi::vk::VK_NULL_HANDLE;
    std::vector<aero::rhi::vk::VkDescriptorSet> descSets_;

    aero::RenderTargetHandle diegRt_{};
    aero::rhi::vk::VkImage sceneColorImg_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDeviceMemory sceneColorMem_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkImageView sceneColorView_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkImage depthImg_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkDeviceMemory depthMem_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkImageView depthView_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::rhi::vk::VkFramebuffer framebuffer_ = aero::rhi::vk::VK_NULL_HANDLE;
    aero::TextureHandle sceneColorHandle_{};
};

} // namespace

void IScene3DRenderer::ComputeEnemyProjections(
    float timeSec,
    std::uint32_t viewportW,
    std::uint32_t viewportH,
    float* outScreenX,
    float* outScreenY,
    float* outBarWidth,
    std::size_t count) {
    if (!outScreenX || !outScreenY || !outBarWidth || count == 0u) return;
    const Mat4 vp = ComputeViewProj(viewportW, viewportH, timeSec, false);
    const float fw = static_cast<float>(std::max<std::uint32_t>(1u, viewportW));
    const float fh = static_cast<float>(std::max<std::uint32_t>(1u, viewportH));

    for (std::size_t i = 0u; i < count; ++i) {
        const float ring = static_cast<float>(i / 24u);
        const float angle = static_cast<float>(i % 24u) * (6.2831853f / 24.0f) + timeSec * (0.25f + 0.05f * ring);
        const float radius = 2.0f + ring * 1.15f;
        const float wx = std::cos(angle) * radius;
        const float wz = std::sin(angle) * radius - 1.0f;
        const float wy = -0.15f + 0.25f * ring + 0.15f * std::sin(timeSec * 2.0f + static_cast<float>(i) * 0.4f);

        const float cx = vp.m[0][0] * wx + vp.m[0][1] * wy + vp.m[0][2] * wz + vp.m[0][3];
        const float cy = vp.m[1][0] * wx + vp.m[1][1] * wy + vp.m[1][2] * wz + vp.m[1][3];
        const float cw = vp.m[3][0] * wx + vp.m[3][1] * wy + vp.m[3][2] * wz + vp.m[3][3];
        if (cw > 0.1f) {
            const float nx = cx / cw;
            const float ny = cy / cw;
            outScreenX[i] = std::clamp((nx * 0.5f + 0.5f) * fw - 16.0f, 4.0f, std::max(4.0f, fw - 36.0f));
            outScreenY[i] = std::clamp((0.5f - ny * 0.5f) * fh, 4.0f, std::max(4.0f, fh - 12.0f));
            const float hp = 0.25f + 0.75f * (0.5f + 0.5f * std::sin(timeSec * 1.2f + static_cast<float>(i) * 0.7f));
            outBarWidth[i] = 32.0f * hp;
        } else {
            outScreenX[i] = -100.0f;
            outScreenY[i] = -100.0f;
            outBarWidth[i] = 0.0f;
        }
    }
}

bool IScene3DRenderer::RaycastMonitorQuad(
    float screenNormX,
    float screenNormY,
    std::uint32_t viewportW,
    std::uint32_t viewportH,
    float timeSec,
    float& outU,
    float& outV) noexcept {
    const Mat4 vp = ComputeViewProj(viewportW, viewportH, timeSec, false);
    const Mat4 mon = MonitorModelMatrix();
    const Mat4 mvp = MatMul(vp, mon);

    auto projLocal = [&](float lx, float ly) -> std::pair<float, float> {
        const float cx = mvp.m[0][0] * lx + mvp.m[0][1] * ly + mvp.m[0][3];
        const float cy = mvp.m[1][0] * lx + mvp.m[1][1] * ly + mvp.m[1][3];
        const float cw = mvp.m[3][0] * lx + mvp.m[3][1] * ly + mvp.m[3][3];
        if (cw <= 1e-4f) return {-1.0f, -1.0f};
        return {cx / cw * 0.5f + 0.5f, 0.5f - cy / cw * 0.5f};
    };

    const auto p00 = projLocal(-1.6f, 1.0f);
    const auto p10 = projLocal(1.6f, 1.0f);
    const auto p01 = projLocal(-1.6f, -1.0f);
    const float ux = p10.first - p00.first;
    const float uy = p10.second - p00.second;
    const float vx = p01.first - p00.first;
    const float vy = p01.second - p00.second;
    const float det = ux * vy - uy * vx;
    if (std::fabs(det) <= 1e-6f) return false;
    const float dx = screenNormX - p00.first;
    const float dy = screenNormY - p00.second;
    const float u = (dx * vy - dy * vx) / det;
    const float v = (ux * dy - uy * dx) / det;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return false;
    outU = u;
    outV = v;
    return true;
}

std::unique_ptr<IScene3DRenderer> CreateScene3DRenderer(
    const Scene3DInitConfig& config,
    std::string* outDiagnostics) {
    if (!config.device) {
        if (outDiagnostics) *outDiagnostics = "Null IRenderDevice.";
        return nullptr;
    }
    switch (config.device->Kind()) {
#if defined(_WIN32)
        case aero::BackendKind::D3D11: {
            auto r = std::make_unique<D3D11Scene3DRenderer>(
                static_cast<aero::D3D11RenderDevice*>(config.device));
            if (r->Init(config, outDiagnostics)) return r;
            return nullptr;
        }
        case aero::BackendKind::D3D12: {
            auto r = std::make_unique<D3D12Scene3DRenderer>(
                static_cast<aero::D3D12RenderDevice*>(config.device));
            if (r->Init(config, outDiagnostics)) return r;
            return nullptr;
        }
#endif
        case aero::BackendKind::Vulkan: {
            auto r = std::make_unique<VulkanScene3DRenderer>(
                static_cast<aero::VulkanRenderDevice*>(config.device));
            if (r->Init(config, outDiagnostics)) return r;
            return nullptr;
        }
        default:
            if (outDiagnostics) *outDiagnostics = "Scene3DRenderer supports D3D11, D3D12, and Vulkan.";
            return nullptr;
    }
}

} // namespace aero_sample_3d
