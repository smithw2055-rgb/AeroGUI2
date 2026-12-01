#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "m3_rhi_iview_host_tests.cpp MUST compile with RTTI disabled (/GR-)"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/app/AeroAppHost.hpp"
#include "aero/foundation/ColorEncoding.hpp"
#include "aero/asset/GradientBrush.hpp"
#include "aero/host/DisplaySurfaceFactory.hpp"
#include "aero/host/IDisplaySurface.hpp"
#include "aero/host/IRenderContext.hpp"
#include "aero/host/NativeWindowHost.hpp"
#include "aero/host/RenderContextFactory.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/GpuBackend.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/rhi/GlRenderDevice.hpp"
#include "aero/render/rhi/WebGl2RenderDevice.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualTree.hpp"

namespace {

#define M3_CHECK(cond)                                                                         \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";          \
            return false;                                                                      \
        }                                                                                      \
    } while (false)

struct SpyGlState {
    aero::AeroGLuint nextBuf = 10u;
    aero::AeroGLuint nextVao = 100u;
    aero::AeroGLuint nextShader = 200u;
    aero::AeroGLuint nextProgram = 300u;
    aero::AeroGLuint nextTex = 400u;
    aero::AeroGLuint nextFbo = 500u;

    aero::AeroGLint curProgram = 99;
    aero::AeroGLint curVao = 77;
    aero::AeroGLint curArrayBuf = 55;
    aero::AeroGLint curElemBuf = 66;
    aero::AeroGLint curActiveTex = 0x84C2; // TEXTURE2
    std::array<aero::AeroGLint, 4> curTex2D{881, 882, 883, 0};
    aero::AeroGLint curViewport[4]{10, 20, 300, 200};
    aero::AeroGLint curScissor[4]{1, 2, 3, 4};
    bool scissorEnabled = true;
    bool blendEnabled = true;
    aero::AeroGLint curFbo = 42;
    aero::AeroGLint curReadFbo = 42;

    std::vector<std::string> shaderSources;
    std::vector<aero::AeroGLuint> fboBindHistory;
    std::vector<aero::AeroGLuint> arrayBufBindHistory;
    std::vector<const void*> attribOffsetHistory;
    std::vector<aero::AeroGLenum> texInternalFormats;
    std::vector<aero::AeroGLenum> texUploadFormats;
    std::vector<std::vector<std::uint8_t>> texUploads;
    std::vector<std::pair<aero::AeroGLenum, aero::AeroGLint>> texParams;
    std::size_t readPixelsCalls = 0u;
    std::size_t blitFramebufferCalls = 0u;
    std::size_t drawElementsCalls = 0u;
    std::size_t uniform4fCalls = 0u;
    std::size_t uniform1fCalls = 0u;

    void Reset() {
        *this = SpyGlState{};
    }
};

SpyGlState gSpy;

aero::GlFunctionTable MakeSpyGlTable() {
    aero::GlFunctionTable t{};
    t.GenBuffers = [](aero::AeroGLsizei n, aero::AeroGLuint* out) {
        for (aero::AeroGLsizei i = 0; i < n; ++i) out[i] = gSpy.nextBuf++;
    };
    t.DeleteBuffers = [](aero::AeroGLsizei, const aero::AeroGLuint*) {};
    t.BindBuffer = [](aero::AeroGLenum target, aero::AeroGLuint b) {
        if (target == 0x8892u) {
            gSpy.curArrayBuf = static_cast<aero::AeroGLint>(b);
            gSpy.arrayBufBindHistory.push_back(b);
        } else if (target == 0x8893u) {
            gSpy.curElemBuf = static_cast<aero::AeroGLint>(b);
        }
    };
    t.BufferData = [](aero::AeroGLenum, aero::AeroGLsizeiptr, const void*, aero::AeroGLenum) {};
    t.BufferSubData = [](aero::AeroGLenum, aero::AeroGLintptr, aero::AeroGLsizeiptr, const void*) {};
    t.GenVertexArrays = [](aero::AeroGLsizei n, aero::AeroGLuint* out) {
        for (aero::AeroGLsizei i = 0; i < n; ++i) out[i] = gSpy.nextVao++;
    };
    t.DeleteVertexArrays = [](aero::AeroGLsizei, const aero::AeroGLuint*) {};
    t.BindVertexArray = [](aero::AeroGLuint v) { gSpy.curVao = static_cast<aero::AeroGLint>(v); };
    t.EnableVertexAttribArray = [](aero::AeroGLuint) {};
    t.DisableVertexAttribArray = [](aero::AeroGLuint) {};
    t.VertexAttrib1f = [](aero::AeroGLuint, aero::AeroGLfloat) {};
    t.VertexAttribPointer = [](aero::AeroGLuint idx, aero::AeroGLint, aero::AeroGLenum, aero::AeroGLboolean, aero::AeroGLsizei, const void* ptr) {
        if (idx == 0u) gSpy.attribOffsetHistory.push_back(ptr);
    };
    t.VertexAttribIPointer = [](aero::AeroGLuint, aero::AeroGLint, aero::AeroGLenum, aero::AeroGLsizei, const void*) {};
    t.Viewport = [](aero::AeroGLint x, aero::AeroGLint y, aero::AeroGLsizei w, aero::AeroGLsizei h) {
        gSpy.curViewport[0] = x; gSpy.curViewport[1] = y; gSpy.curViewport[2] = w; gSpy.curViewport[3] = h;
    };
    t.Enable = [](aero::AeroGLenum cap) {
        if (cap == 0x0C11u) gSpy.scissorEnabled = true;
        if (cap == 0x0BE2u) gSpy.blendEnabled = true;
    };
    t.Disable = [](aero::AeroGLenum cap) {
        if (cap == 0x0C11u) gSpy.scissorEnabled = false;
        if (cap == 0x0BE2u) gSpy.blendEnabled = false;
    };
    t.IsEnabled = [](aero::AeroGLenum cap) -> aero::AeroGLboolean {
        if (cap == 0x0C11u) return gSpy.scissorEnabled ? 1u : 0u;
        if (cap == 0x0BE2u) return gSpy.blendEnabled ? 1u : 0u;
        return 0u;
    };
    t.GetIntegerv = [](aero::AeroGLenum pname, aero::AeroGLint* data) {
        switch (pname) {
            case 0x8B8Du: *data = gSpy.curProgram; break;
            case 0x85B5u: *data = gSpy.curVao; break;
            case 0x8894u: *data = gSpy.curArrayBuf; break;
            case 0x8895u: *data = gSpy.curElemBuf; break;
            case 0x84E0u: *data = gSpy.curActiveTex; break;
            case 0x8069u: {
                const std::size_t u = static_cast<std::size_t>(std::clamp(gSpy.curActiveTex - 0x84C0, 0, 3));
                *data = gSpy.curTex2D[u];
                break;
            }
            case 0x0BA2u: std::memcpy(data, gSpy.curViewport, 16u); break;
            case 0x0C10u: std::memcpy(data, gSpy.curScissor, 16u); break;
            case 0x8CA6u: *data = gSpy.curFbo; break;
            case 0x8CAAu: *data = gSpy.curReadFbo; break;
            default: *data = 1; break;
        }
    };
    t.Scissor = [](aero::AeroGLint x, aero::AeroGLint y, aero::AeroGLsizei w, aero::AeroGLsizei h) {
        gSpy.curScissor[0] = x; gSpy.curScissor[1] = y; gSpy.curScissor[2] = w; gSpy.curScissor[3] = h;
    };
    t.BlendFuncSeparate = [](aero::AeroGLenum, aero::AeroGLenum, aero::AeroGLenum, aero::AeroGLenum) {};
    t.BlendEquationSeparate = [](aero::AeroGLenum, aero::AeroGLenum) {};
    t.ClearColor = [](aero::AeroGLfloat, aero::AeroGLfloat, aero::AeroGLfloat, aero::AeroGLfloat) {};
    t.Clear = [](aero::AeroGLbitfield) {};
    t.CreateShader = [](aero::AeroGLenum) -> aero::AeroGLuint { return gSpy.nextShader++; };
    t.DeleteShader = [](aero::AeroGLuint) {};
    t.ShaderSource = [](aero::AeroGLuint, aero::AeroGLsizei count, const aero::AeroGLchar* const* strs, const aero::AeroGLint* lens) {
        if (count > 0 && strs && strs[0]) {
            const std::size_t n = (lens && lens[0] > 0) ? static_cast<std::size_t>(lens[0]) : std::strlen(strs[0]);
            gSpy.shaderSources.emplace_back(strs[0], n);
        }
    };
    t.CompileShader = [](aero::AeroGLuint) {};
    t.GetShaderiv = [](aero::AeroGLuint, aero::AeroGLenum, aero::AeroGLint* params) { *params = 1; };
    t.GetShaderInfoLog = [](aero::AeroGLuint, aero::AeroGLsizei, aero::AeroGLsizei* len, aero::AeroGLchar*) {
        if (len) *len = 0;
    };
    t.CreateProgram = []() -> aero::AeroGLuint { return gSpy.nextProgram++; };
    t.DeleteProgram = [](aero::AeroGLuint) {};
    t.AttachShader = [](aero::AeroGLuint, aero::AeroGLuint) {};
    t.LinkProgram = [](aero::AeroGLuint) {};
    t.GetProgramiv = [](aero::AeroGLuint, aero::AeroGLenum, aero::AeroGLint* params) { *params = 1; };
    t.GetProgramInfoLog = [](aero::AeroGLuint, aero::AeroGLsizei, aero::AeroGLsizei* len, aero::AeroGLchar*) {
        if (len) *len = 0;
    };
    t.UseProgram = [](aero::AeroGLuint p) { gSpy.curProgram = static_cast<aero::AeroGLint>(p); };
    t.GetUniformLocation = [](aero::AeroGLuint, const aero::AeroGLchar*) -> aero::AeroGLint { return 1; };
    t.Uniform1i = [](aero::AeroGLint, aero::AeroGLint) {};
    t.Uniform1ui = [](aero::AeroGLint, aero::AeroGLuint) {};
    t.Uniform1f = [](aero::AeroGLint, aero::AeroGLfloat) { gSpy.uniform1fCalls += 1u; };
    t.Uniform2f = [](aero::AeroGLint, aero::AeroGLfloat, aero::AeroGLfloat) {};
    t.Uniform3f = [](aero::AeroGLint, aero::AeroGLfloat, aero::AeroGLfloat, aero::AeroGLfloat) {};
    t.Uniform4f = [](aero::AeroGLint, aero::AeroGLfloat, aero::AeroGLfloat, aero::AeroGLfloat, aero::AeroGLfloat) {
        gSpy.uniform4fCalls += 1u;
    };
    t.Uniform4fv = [](aero::AeroGLint, aero::AeroGLsizei, const aero::AeroGLfloat*) {};
    t.GenTextures = [](aero::AeroGLsizei n, aero::AeroGLuint* out) {
        for (aero::AeroGLsizei i = 0; i < n; ++i) out[i] = gSpy.nextTex++;
    };
    t.DeleteTextures = [](aero::AeroGLsizei, const aero::AeroGLuint*) {};
    t.ActiveTexture = [](aero::AeroGLenum tex) { gSpy.curActiveTex = static_cast<aero::AeroGLint>(tex); };
    t.BindTexture = [](aero::AeroGLenum, aero::AeroGLuint tex) {
        const std::size_t u = static_cast<std::size_t>(std::clamp(gSpy.curActiveTex - 0x84C0, 0, 3));
        gSpy.curTex2D[u] = static_cast<aero::AeroGLint>(tex);
    };
    t.TexImage2D = [](aero::AeroGLenum, aero::AeroGLint, aero::AeroGLint intFmt, aero::AeroGLsizei w, aero::AeroGLsizei h, aero::AeroGLint, aero::AeroGLenum fmt, aero::AeroGLenum type, const void* data) {
        gSpy.texInternalFormats.push_back(static_cast<aero::AeroGLenum>(intFmt));
        gSpy.texUploadFormats.push_back(fmt);
        if (data && type == 0x1401u) {
            const std::size_t ch = (fmt == 0x1903u) ? 1u : 4u;
            const auto* b = static_cast<const std::uint8_t*>(data);
            gSpy.texUploads.emplace_back(b, b + static_cast<std::size_t>(w) * h * ch);
        }
    };
    t.TexSubImage2D = [](aero::AeroGLenum, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLsizei, aero::AeroGLsizei, aero::AeroGLenum, aero::AeroGLenum, const void*) {};
    t.TexParameteri = [](aero::AeroGLenum, aero::AeroGLenum pname, aero::AeroGLint param) {
        gSpy.texParams.emplace_back(pname, param);
    };
    t.PixelStorei = [](aero::AeroGLenum, aero::AeroGLint) {};
    t.DrawElements = [](aero::AeroGLenum, aero::AeroGLsizei, aero::AeroGLenum, const void*) {
        gSpy.drawElementsCalls += 1u;
    };
    t.ReadPixels = [](aero::AeroGLint, aero::AeroGLint, aero::AeroGLsizei, aero::AeroGLsizei, aero::AeroGLenum, aero::AeroGLenum, void*) {
        gSpy.readPixelsCalls += 1u;
    };
    t.GetError = []() -> aero::AeroGLenum { return 0u; };
    t.GetString = [](aero::AeroGLenum) -> const std::uint8_t* {
        return reinterpret_cast<const std::uint8_t*>("3.3.0 MockGL");
    };
    t.GenFramebuffers = [](aero::AeroGLsizei n, aero::AeroGLuint* out) {
        for (aero::AeroGLsizei i = 0; i < n; ++i) out[i] = gSpy.nextFbo++;
    };
    t.DeleteFramebuffers = [](aero::AeroGLsizei, const aero::AeroGLuint*) {};
    t.BindFramebuffer = [](aero::AeroGLenum target, aero::AeroGLuint fbo) {
        if (target == 0x8CA8u) {
            gSpy.curReadFbo = static_cast<aero::AeroGLint>(fbo);
        } else {
            gSpy.curFbo = static_cast<aero::AeroGLint>(fbo);
            gSpy.fboBindHistory.push_back(fbo);
        }
    };
    t.FramebufferTexture2D = [](aero::AeroGLenum, aero::AeroGLenum, aero::AeroGLenum, aero::AeroGLuint, aero::AeroGLint) {};
    t.CheckFramebufferStatus = [](aero::AeroGLenum) -> aero::AeroGLenum { return 0x8CD5u; };
    t.BlitFramebuffer = [](aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLint, aero::AeroGLbitfield, aero::AeroGLenum) {
        gSpy.blitFramebufferCalls += 1u;
    };
    return t;
}

bool TestGlRenderDeviceSpyContracts() {
    gSpy.Reset();
    aero::GlRenderDevice dev(MakeSpyGlTable());
    aero::GlRenderDeviceConfig cfg{};
    cfg.saveAndRestoreState = true;
    M3_CHECK(dev.Initialize(cfg));
    M3_CHECK(dev.Kind() == aero::BackendKind::OpenGL);
    M3_CHECK(dev.Caps().supportsCustomShaders);
    M3_CHECK(!dev.Caps().requiresGrayscaleSdfText);
    M3_CHECK(dev.Caps().supportsHdrScRgb);
    M3_CHECK(dev.Caps().maxFramesInFlight == 3u);

    // Host state saved during Initialize
    M3_CHECK(gSpy.curProgram == 99);
    M3_CHECK(gSpy.curVao == 77);
    M3_CHECK(gSpy.curFbo == 42);
    M3_CHECK(gSpy.curActiveTex == 0x84C2);

    // Verify 3 distinct ring VBOs across 3 frames & vertexByteOffset/clipWFloatOffset bindings
    const aero::AeroGLuint vbo0 = dev.RingVboHandle(0u);
    const aero::AeroGLuint vbo1 = dev.RingVboHandle(1u);
    const aero::AeroGLuint vbo2 = dev.RingVboHandle(2u);
    M3_CHECK(vbo0 != 0u && vbo1 != 0u && vbo2 != 0u);
    M3_CHECK(vbo0 != vbo1 && vbo1 != vbo2 && vbo0 != vbo2);

    // CustomShader > 128B MUST be rejected; <= 128B + t0/t1 MUST register & upload
    const char* customPs =
        "#version 330 core\n"
        "uniform float u_Time;\n"
        "uniform vec4 u_Tint;\n"
        "uniform sampler2D u_CustomTex0;\n"
        "uniform sampler2D u_CustomTex1;\n"
        "in vec2 v_QuadNormUv; out vec4 o_FragColor;\n"
        "void main() { o_FragColor = u_Tint * u_Time; }\n";
    aero::CustomShaderPackage badPkg{};
    badPkg.shaderKey = 0x1111ULL;
    badPkg.backend = aero::BackendKind::OpenGL;
    badPkg.pixelBytecode = customPs;
    badPkg.pixelBytecodeSize = std::strlen(customPs);
    badPkg.userParamBytes = 132u;
    M3_CHECK(!dev.RegisterCustomShader(badPkg).IsValid());

    aero::CustomShaderPackage goodPkg = badPkg;
    goodPkg.userParamBytes = 32u;
    goodPkg.customTextureSlots = 2u;
    const aero::CustomShaderHandle cs = dev.RegisterCustomShader(goodPkg);
    M3_CHECK(cs.IsValid());

    // Formats: R8_UNORM (swizzle), RGBA16F, RGB10A2_UNORM, RGBA8_SRGB
    const std::uint8_t r8[4]{10u, 20u, 30u, 40u};
    const aero::TextureHandle tR8 = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::R8_UNORM}, r8);
    const aero::TextureHandle tF16 = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::RGBA16F}, nullptr);
    const aero::TextureHandle t10 = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::RGB10A2_UNORM}, nullptr);
    const aero::TextureHandle tSrgb = dev.CreateTexture(aero::TextureDesc{2u, 2u, 1u, aero::TextureFormat::RGBA8_SRGB}, nullptr);
    M3_CHECK(tR8.IsValid() && tF16.IsValid() && t10.IsValid() && tSrgb.IsValid());
    M3_CHECK(std::find(gSpy.texInternalFormats.begin(), gSpy.texInternalFormats.end(), 0x8229u) != gSpy.texInternalFormats.end());
    M3_CHECK(std::find(gSpy.texInternalFormats.begin(), gSpy.texInternalFormats.end(), 0x881Au) != gSpy.texInternalFormats.end());
    M3_CHECK(std::find(gSpy.texInternalFormats.begin(), gSpy.texInternalFormats.end(), 0x8059u) != gSpy.texInternalFormats.end());
    M3_CHECK(std::find(gSpy.texInternalFormats.begin(), gSpy.texInternalFormats.end(), 0x8C43u) != gSpy.texInternalFormats.end());
    bool sawSwizzleROne = false;
    bool sawSwizzleARed = false;
    for (const auto& tp : gSpy.texParams) {
        if (tp.first == 0x8E42u && tp.second == 1) sawSwizzleROne = true;
        if (tp.first == 0x8E45u && tp.second == 0x1903) sawSwizzleARed = true;
    }
    M3_CHECK(sawSwizzleROne && sawSwizzleARed);

    // Offscreen pass + GPU-only CopyBackdropRegion + DrawBatch at non-zero byte offset
    const aero::RenderTargetHandle rt = dev.CreateRenderTarget(aero::RenderTargetDesc{64u, 64u, aero::TextureFormat::RGBA8_UNORM});
    M3_CHECK(rt.IsValid());
    aero::NativeCommandContext ctx{aero::BackendKind::OpenGL, nullptr, nullptr};

    dev.BeginFrame(1u, 1u); // slot 1
    std::size_t offA = 0u, offB = 0u;
    void* pA = dev.MapVertices(4u * sizeof(aero::AeroVertex), offA);
    M3_CHECK(pA != nullptr && offA == 0u);
    dev.UnmapVertices();
    void* pB = dev.MapVertices(4u * sizeof(aero::AeroVertex), offB);
    M3_CHECK(pB != nullptr && offB == 4u * sizeof(aero::AeroVertex));
    dev.UnmapVertices();
    std::size_t cwOff = 0u;
    float* pW = dev.MapClipW(4u, cwOff);
    M3_CHECK(pW != nullptr);
    dev.UnmapClipW();

    dev.CopyBackdropRegion(ctx, tSrgb, aero::RectU32{0u, 0u, 2u, 2u}, rt);
    M3_CHECK(gSpy.blitFramebufferCalls == 1u);
    M3_CHECK(gSpy.readPixelsCalls == 0u);

    const std::size_t restoresBefore = dev.StateRestoreCount();
    dev.BeginOffscreenPass(ctx, rt, aero::ClearDesc{});
    aero::RenderBatchCommand bcmd{};
    bcmd.pipeline = aero::RenderPipelineKind::CustomBrush;
    bcmd.customShader = cs;
    bcmd.vertexByteOffset = offB;
    bcmd.vertexCount = 4u;
    bcmd.indexCount = 6u;
    bcmd.hasPerspective3D = true;
    bcmd.clipWFloatOffset = cwOff;
    bcmd.imageTex = tR8;
    bcmd.auxTex = tSrgb;
    bcmd.customUserParamBytes = 32u;
    const float uTime = 2.5f;
    std::memcpy(bcmd.customUserParams.data(), &uTime, sizeof(float));
    dev.DrawBatch(ctx, bcmd);
    dev.EndOffscreenPass(ctx, rt);
    dev.EndFrame();

    M3_CHECK(dev.StateRestoreCount() > restoresBefore);
    M3_CHECK(gSpy.drawElementsCalls == 1u);
    M3_CHECK(gSpy.uniform1fCalls >= 1u);
    M3_CHECK(gSpy.uniform4fCalls >= 1u);
    M3_CHECK(!gSpy.attribOffsetHistory.empty() &&
             gSpy.attribOffsetHistory.back() == reinterpret_cast<const void*>(offB));
    M3_CHECK(gSpy.readPixelsCalls == 0u);
    // Verify external host GL state intact after EndOffscreenPass
    M3_CHECK(gSpy.curProgram == 99);
    M3_CHECK(gSpy.curVao == 77);
    M3_CHECK(gSpy.curFbo == 42);
    M3_CHECK(gSpy.curViewport[2] == 300 && gSpy.curViewport[3] == 200);
    M3_CHECK(gSpy.scissorEnabled && gSpy.blendEnabled);

    dev.UnregisterCustomShader(cs);
    dev.DestroyRenderTarget(rt);
    dev.DestroyTexture(tR8);
    dev.DestroyTexture(tF16);
    dev.DestroyTexture(t10);
    dev.DestroyTexture(tSrgb);
    return true;
}

bool TestWebGl2RenderDeviceContracts() {
    gSpy.Reset();
    aero::WebGl2RenderDevice dev(MakeSpyGlTable());
    M3_CHECK(dev.Initialize());
    M3_CHECK(dev.Kind() == aero::BackendKind::WebGL2);
    M3_CHECK(dev.Caps().requiresGrayscaleSdfText);
    M3_CHECK(dev.Caps().supportsCustomShaders);
    M3_CHECK(!dev.Caps().supportsHdrScRgb);

    // Built-in shaders compiled for GlslEs300
    bool sawEs300 = false;
    for (const std::string& src : gSpy.shaderSources) {
        if (src.find("#version 300 es") != std::string::npos) {
            sawEs300 = true;
            break;
        }
    }
    M3_CHECK(sawEs300);

    // R8_UNORM must expand to straight-alpha RGBA8 (255, 255, 255, r), matching D3D11/D3D12/Vulkan/GL (1,1,1,R)
    gSpy.texUploads.clear();
    gSpy.texInternalFormats.clear();
    const std::uint8_t r8[2]{0x12u, 0xABu};
    const aero::TextureHandle tR8 = dev.CreateTexture(aero::TextureDesc{2u, 1u, 1u, aero::TextureFormat::R8_UNORM}, r8);
    M3_CHECK(tR8.IsValid());
    M3_CHECK(!gSpy.texUploads.empty() && gSpy.texUploads.back().size() == 8u);
    M3_CHECK(gSpy.texUploads.back()[0] == 255u && gSpy.texUploads.back()[1] == 255u &&
             gSpy.texUploads.back()[2] == 255u && gSpy.texUploads.back()[3] == 0x12u);
    M3_CHECK(gSpy.texUploads.back()[4] == 255u && gSpy.texUploads.back()[5] == 255u &&
             gSpy.texUploads.back()[6] == 255u && gSpy.texUploads.back()[7] == 0xABu);

    // BGRA8_UNORM must swizzle B<->R into RGBA8
    gSpy.texUploads.clear();
    const std::uint8_t bgra[4]{10u, 20u, 30u, 255u};
    const aero::TextureHandle tBgra = dev.CreateTexture(aero::TextureDesc{1u, 1u, 1u, aero::TextureFormat::BGRA8_UNORM}, bgra);
    M3_CHECK(tBgra.IsValid());
    M3_CHECK(!gSpy.texUploads.empty() && gSpy.texUploads.back().size() == 4u);
    M3_CHECK(gSpy.texUploads.back()[0] == 30u && gSpy.texUploads.back()[1] == 20u &&
             gSpy.texUploads.back()[2] == 10u && gSpy.texUploads.back()[3] == 255u);
    M3_CHECK(gSpy.readPixelsCalls == 0u);

    dev.DestroyTexture(tR8);
    dev.DestroyTexture(tBgra);
    return true;
}

bool TestMultiInstanceIViewAndTwoStageRendering() {
    auto sharedDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto sharedStore = std::make_shared<aero::UIResourceStore>();

    auto makeView = [&](std::uint32_t w, std::uint32_t h, aero::OutputColorEncoding enc) {
        aero::ViewConfig vc{};
        vc.device = sharedDev;
        vc.resourceStore = sharedStore;
        vc.viewportWidth = w;
        vc.viewportHeight = h;
        vc.outputEncoding = enc;
        vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        vc.standaloneSelfBackdropCapture = false;
        return aero::CreateView(vc);
    };

    auto v1 = makeView(128u, 96u, aero::OutputColorEncoding::GammaSRGB);
    auto v2 = makeView(128u, 96u, aero::OutputColorEncoding::LinearSRGB);
    auto v3 = makeView(96u, 64u, aero::OutputColorEncoding::GammaSRGB);

    // View 1: BackdropBlur card (tests engine mode fallback vs scene color CopyBackdropRegion pyramid)
    aero::VisualWorld w1(nullptr, sharedStore.get());
    const aero::VisualNodeId r1 = w1.CreateNode(aero::VisualKind::Box);
    w1.SetRoot(r1);
    w1.SetSize(r1, 128.0f, 96.0f);
    const aero::VisualNodeId blurCard = w1.CreateNode(aero::VisualKind::Box);
    w1.AddChild(r1, blurCard);
    w1.SetSize(blurCard, 80.0f, 60.0f);
    w1.SetMargin(blurCard, 24.0f, 18.0f, 0.0f, 0.0f);
    w1.SetBoxStyle(blurCard, 0x80204080u, 8u, 0, 0, 0, 0, 0, 0, 0, 0);
    w1.SetEffect(blurCard, aero::UIEffectKind::BackdropBlur, 12.0f, 0.0f, 0.0f, 0x80204080u, 1.0f);
    v1->AttachVisualWorld(&w1);
    v1->Update(0.016);
    M3_CHECK(v1->NeedsOffscreen());
    M3_CHECK(v1->LatestPacket() != nullptr);

    // View 2: Blur subtree effect
    aero::VisualWorld w2(nullptr, sharedStore.get());
    const aero::VisualNodeId r2 = w2.CreateNode(aero::VisualKind::Box);
    w2.SetRoot(r2);
    w2.SetSize(r2, 128.0f, 96.0f);
    w2.SetBoxStyle(r2, 0xFF00AA44u, 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w2.SetEffect(r2, aero::UIEffectKind::Blur, 6.0f, 0.0f, 0.0f, 0u, 1.0f);
    v2->AttachVisualWorld(&w2);
    v2->Update(0.016);
    M3_CHECK(v2->NeedsOffscreen());

    // View 3: Plain interactive box + focusable controls (no offscreen pass needed)
    aero::VisualWorld w3(nullptr, sharedStore.get());
    const aero::VisualNodeId r3 = w3.CreateNode(aero::VisualKind::Box);
    w3.SetRoot(r3);
    w3.SetSize(r3, 96.0f, 64.0f);
    w3.SetBoxStyle(r3, 0xFF102030u, 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    const aero::VisualNodeId btnA = w3.CreateNode(aero::VisualKind::Box);
    w3.AddChild(r3, btnA);
    w3.SetSize(btnA, 40.0f, 20.0f);
    w3.SetAlignment(btnA, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w3.SetBoxStyle(btnA, aero::ParseColorRgba32("#FFFF0000"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w3.SetInteractiveFlags(btnA, true, true, true);
    const aero::VisualNodeId btnB = w3.CreateNode(aero::VisualKind::Box);
    w3.AddChild(r3, btnB);
    w3.SetSize(btnB, 40.0f, 20.0f);
    w3.SetAlignment(btnB, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w3.SetMargin(btnB, 48.0f, 0.0f, 0.0f, 0.0f);
    w3.SetInteractiveFlags(btnB, true, true, true);
    v3->AttachVisualWorld(&w3);
    v3->Update(0.016);
    M3_CHECK(!v3->NeedsOffscreen());

    // Input & focus routing on IView
    M3_CHECK(!v3->WantsMouseCapture());
    (void)v3->InjectPointerMove(10.0f, 10.0f);
    M3_CHECK(v3->InputRouter().HoveredNode() == btnA);
    M3_CHECK(v3->WantsMouseCapture());
    M3_CHECK(v3->SetFocus(btnA));
    M3_CHECK(v3->MoveFocus(aero::FocusDirection::Next));
    M3_CHECK(v3->InputRouter().FocusedNode() == btnB);
    M3_CHECK(!v3->HasTextInputFocus());
    v3->InputRouter().SyncImeCaretRect(aero::Rect{48.0f, 0.0f, 2.0f, 16.0f}, true);
    M3_CHECK(v3->HasTextInputFocus());

    // Create 3 target RTs + 1 scene color texture on shared device
    const aero::RenderTargetHandle rt1 = sharedDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::RenderTargetHandle rt2 = sharedDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::RenderTargetHandle rt3 = sharedDev->CreateRenderTarget(aero::RenderTargetDesc{96u, 64u});
    std::vector<std::uint8_t> scenePx(128u * 96u * 4u);
    for (std::uint32_t y = 0u; y < 96u; ++y) {
        for (std::uint32_t x = 0u; x < 128u; ++x) {
            const std::size_t o = (static_cast<std::size_t>(y) * 128u + x) * 4u;
            const bool hi = (((x / 8u) + (y / 8u)) % 2u) == 0u;
            scenePx[o + 0u] = hi ? 240u : 20u;
            scenePx[o + 1u] = hi ? 200u : 220u;
            scenePx[o + 2u] = 40u;
            scenePx[o + 3u] = 255u;
        }
    }
    const aero::TextureHandle sceneTex = sharedDev->CreateTexture(aero::TextureDesc{128u, 96u}, scenePx.data());
    aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};

    // Frame 1: v1 frosted-tint fallback (no sceneTex) + v2 + v3 simultaneously
    sharedDev->BeginFrame(1u, 0u);
    v1->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    v2->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    v1->RenderMainPass(ctx, rt1);
    v2->RenderMainPass(ctx, rt2);
    v3->RenderMainPass(ctx, rt3);
    sharedDev->EndFrame();

    std::vector<std::uint8_t> out1Fallback, out2, out3;
    std::uint32_t ow = 0u, oh = 0u;
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, out1Fallback, ow, oh));
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt2, out2, ow, oh));
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt3, out3, ow, oh));
    // Verify v1 frosted tint rendered center pixel non-black & v3 rendered red at (10,10)
    const std::size_t mid1 = (48u * 128u + 64u) * 4u;
    M3_CHECK(out1Fallback[mid1 + 2u] > 20u);
    const std::size_t px3 = (10u * 96u + 10u) * 4u;
    M3_CHECK(out3[px3 + 0u] > 200u && out3[px3 + 1u] < 20u);

    // Frame 2: v1 WITH sceneTex (real GPU/pyramid backdrop blur!) must differ from frosted-tint fallback
    sharedDev->BeginFrame(2u, 1u);
    v1->RenderOffscreen(ctx, sceneTex);
    v1->RenderMainPass(ctx, rt1);
    sharedDev->EndFrame();
    std::vector<std::uint8_t> out1Scene;
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, out1Scene, ow, oh));
    M3_CHECK(out1Scene[mid1 + 1u] > out1Fallback[mid1 + 1u] + 40u);

    // Destroy v2 mid-session; v1 & v3 must continue cleanly
    v2.reset();
    v3->Resize(120u, 80u, 1.0f);
    v3->SetOutputColorEncoding(aero::OutputColorEncoding::LinearSRGB, 120.0f);
    v3->Update(0.016);
    sharedDev->BeginFrame(3u, 2u);
    v1->RenderOffscreen(ctx, sceneTex);
    v1->RenderMainPass(ctx, rt1);
    v3->RenderMainPass(ctx, rt3);
    sharedDev->EndFrame();

    // Verify invalid LoadArbc fails gracefully
    const std::uint8_t badArbc[8]{'B', 'A', 'D', '!', 0, 0, 0, 0};
    M3_CHECK(!v3->LoadArbc(badArbc, sizeof(badArbc)));

    // Verify IView RenderMainPass on Spy GlRenderDevice: ZERO mid-pass FBO switches & ZERO glReadPixels!
    gSpy.Reset();
    auto spyGlDev = std::make_shared<aero::GlRenderDevice>(MakeSpyGlTable());
    M3_CHECK(spyGlDev->Initialize());
    auto vGl = aero::CreateView(aero::ViewConfig{spyGlDev, nullptr, sharedStore, 128u, 96u});
    vGl->AttachVisualWorld(&w1);
    vGl->Update(0.016);
    const aero::RenderTargetHandle glRt = spyGlDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::TextureHandle glScene = spyGlDev->CreateTexture(aero::TextureDesc{128u, 96u}, scenePx.data());
    aero::NativeCommandContext glCtx{aero::BackendKind::OpenGL, nullptr, nullptr};
    spyGlDev->BeginFrame(1u, 0u);
    vGl->RenderOffscreen(glCtx, glScene);
    gSpy.fboBindHistory.clear();
    vGl->RenderMainPass(glCtx, glRt);
    spyGlDev->EndFrame();
    // BeginOffscreenPass binds glRt once, EndOffscreenPass restores host FBO once => <= 2 binds, ZERO mid-pass switches!
    M3_CHECK(gSpy.fboBindHistory.size() <= 2u);
    M3_CHECK(gSpy.readPixelsCalls == 0u);

    vGl.reset();
    v1.reset();
    v3.reset();
    sharedDev->DestroyTexture(sceneTex);
    sharedDev->DestroyRenderTarget(rt1);
    sharedDev->DestroyRenderTarget(rt2);
    sharedDev->DestroyRenderTarget(rt3);
    return true;
}

bool TestDisplaySurfaceAndRenderContextFactory() {
    aero::RequestedBackend parsed = aero::RequestedBackend::Auto;
    M3_CHECK(aero::ParseBackendName("auto", parsed) && parsed == aero::RequestedBackend::Auto);
    M3_CHECK(aero::ParseBackendName("d3d11", parsed) && parsed == aero::RequestedBackend::D3D11);
    M3_CHECK(aero::ParseBackendName("d3d12", parsed) && parsed == aero::RequestedBackend::D3D12);
    M3_CHECK(aero::ParseBackendName("vk", parsed) && parsed == aero::RequestedBackend::Vulkan);
    M3_CHECK(aero::ParseBackendName("mtl", parsed) && parsed == aero::RequestedBackend::Metal);
    M3_CHECK(aero::ParseBackendName("gl", parsed) && parsed == aero::RequestedBackend::OpenGL);
    M3_CHECK(aero::ParseBackendName("webgl2", parsed) && parsed == aero::RequestedBackend::WebGL2);
    M3_CHECK(aero::ParseBackendName("wgpu", parsed) && parsed == aero::RequestedBackend::WebGPU);
    M3_CHECK(aero::ParseBackendName("sw", parsed) && parsed == aero::RequestedBackend::Software);
    M3_CHECK(!aero::ParseBackendName("not_a_backend", parsed));

    // Headless IDisplaySurface
    aero::DisplaySurfaceConfig surfCfg{};
    surfCfg.width = 320u;
    surfCfg.height = 240u;
    surfCfg.headless = true;
    std::string diag;
    auto surface = aero::DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M3_CHECK(surface != nullptr && surface->IsInitialized());
    M3_CHECK(surface->Kind() == aero::DisplaySurfaceKind::Headless);
    surface->SetClipboardText("M3_Clipboard_Check");
    M3_CHECK(surface->GetClipboardText() == "M3_Clipboard_Check");
    surface->Wake();
    M3_CHECK(surface->PumpEvents(0, false));

    // Explicit unregistered backend (Metal on non-Apple in M4) MUST fail clearly
    aero::RenderContextConfig badCfg{};
    badCfg.requestedBackend = aero::RequestedBackend::Metal;
    badCfg.surface = surface.get();
    badCfg.width = 320u;
    badCfg.height = 240u;
    std::string badDiag;
    auto badCtx = aero::RenderContextFactory::CreateRenderContext(badCfg, &badDiag);
    M3_CHECK(badCtx == nullptr && !badDiag.empty());

    // Software context succeeds cleanly
    aero::RenderContextConfig swCfg{};
    swCfg.requestedBackend = aero::RequestedBackend::Software;
    swCfg.surface = surface.get();
    swCfg.width = 160u;
    swCfg.height = 120u;
    auto swCtx = aero::RenderContextFactory::CreateRenderContext(swCfg, &diag);
    M3_CHECK(swCtx != nullptr && swCtx->IsInitialized() && swCtx->Kind() == aero::BackendKind::Software);
    const aero::RenderTargetHandle rt = swCtx->AcquireNextFrame();
    M3_CHECK(rt.IsValid());
    swCtx->Present(rt);

    // Optional real OpenGL 3.3 Core WGL test if supported on host GPU
    aero::RenderContextConfig glCfg{};
    glCfg.requestedBackend = aero::RequestedBackend::OpenGL;
    glCfg.surface = surface.get();
    glCfg.width = 128u;
    glCfg.height = 96u;
    std::string glDiag;
    if (auto glCtx = aero::RenderContextFactory::CreateRenderContext(glCfg, &glDiag)) {
        M3_CHECK(glCtx->IsInitialized() && glCtx->Kind() == aero::BackendKind::OpenGL);
        auto view = aero::CreateView(aero::ViewConfig{glCtx->SharedDevice(), nullptr, nullptr, 128u, 96u});
        aero::VisualWorld w(nullptr, view->ResourceStore());
        const auto root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 128.0f, 96.0f);
        w.SetBoxStyle(root, aero::ParseColorRgba32("#FF224488"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        const auto redPatch = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, redPatch);
        w.SetSize(redPatch, 40.0f, 28.0f);
        w.SetMargin(redPatch, 44.0f, 34.0f, 0.0f, 0.0f);
        w.SetBoxStyle(redPatch, aero::ParseColorRgba32("#FFFF2211"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        const auto blurBox = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, blurBox);
        w.SetSize(blurBox, 64.0f, 48.0f);
        w.SetMargin(blurBox, 32.0f, 24.0f, 0.0f, 0.0f);
        w.SetBoxStyle(blurBox, aero::ParseColorRgba32("#40FFFFFF"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        w.SetEffect(blurBox, aero::UIEffectKind::BackdropBlur, 8.0f, 0.0f, 0.0f, 0x80FFFFFFu, 1.0f);
        view->SetStandaloneSelfBackdropCapture(true);
        view->AttachVisualWorld(&w);
        view->Update(0.016);
        const aero::RenderTargetHandle glRt = glCtx->AcquireNextFrame();
        aero::NativeCommandContext cmdCtx{aero::BackendKind::OpenGL, nullptr, nullptr};
        view->RenderOffscreen(cmdCtx, aero::TextureHandle::Invalid());
        view->RenderMainPass(cmdCtx, glRt);
        glCtx->Present(glRt);
        std::vector<std::uint8_t> cap;
        std::uint32_t cw = 0u, ch = 0u;
        M3_CHECK(glCtx->CaptureBackbufferRgba8(cap, cw, ch));
        M3_CHECK(cw == 128u && ch == 96u && cap.size() == 128u * 96u * 4u);
        const std::size_t edgePx = (4u * 128u + 4u) * 4u;
        const std::size_t midPx = (48u * 128u + 64u) * 4u;
        M3_CHECK(cap[edgePx + 2u] > 100u && cap[midPx + 0u] > cap[edgePx + 0u] + 20u);
        view.reset();
        glCtx->Shutdown();

        // Verify NativeWindowHost::Mode() reports HeadlessOpenGL (and IsHeadless() == true) under --backend gl --headless
        aero::NativeWindowHost headlessGlHost;
        aero::NativeWindowConfig hglCfg{};
        hglCfg.width = 64u;
        hglCfg.height = 64u;
        hglCfg.forceHeadless = true;
        hglCfg.requestedBackend = aero::RequestedBackend::OpenGL;
        M3_CHECK(headlessGlHost.Initialize(hglCfg));
        M3_CHECK(headlessGlHost.Mode() == aero::NativeWindowMode::HeadlessOpenGL);
        M3_CHECK(headlessGlHost.ModeName() == "HeadlessOpenGL");
        M3_CHECK(headlessGlHost.IsHeadless());
        headlessGlHost.Shutdown();
    } else {
        std::cout << "[INFO] Real WGL GL3.3 skipped on this environment: " << glDiag << "\n";
    }

    swCtx->Shutdown();
    surface->Shutdown();
    return true;
}

bool TestIdleIViewAndMultiViewRingWraparound() {
    auto sharedDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto sharedStore = std::make_shared<aero::UIResourceStore>();

    auto makeSolidView = [&](aero::VisualWorld& w, std::uint32_t rgba) {
        const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 128.0f, 96.0f);
        w.SetBoxStyle(root, rgba, 0u, 0, 0, 0, 0, 0, 0, 0, 0);

        aero::ViewConfig vc{};
        vc.device = sharedDev;
        vc.resourceStore = sharedStore;
        vc.viewportWidth = 128u;
        vc.viewportHeight = 96u;
        vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        auto view = aero::CreateView(vc);
        view->AttachVisualWorld(&w);
        view->Update(0.016);
        return view;
    };

    // (a) Single idle IView without NeedsOffscreen() across Frame 1 -> 2 -> 3 without rebuilding packet
    aero::VisualWorld wBlue(nullptr, sharedStore.get());
    auto v1 = makeSolidView(wBlue, aero::ParseColorRgba32("#FF0022FF")); // blue
    M3_CHECK(!v1->NeedsOffscreen());
    const aero::RenderTargetHandle rt1 = sharedDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::NativeCommandContext swCtx{aero::BackendKind::Software, nullptr, nullptr};

    std::vector<std::uint8_t> f1Px, f2Px, f3Px;
    std::uint32_t ow = 0u, oh = 0u;
    sharedDev->BeginFrame(1u, 0u);
    v1->RenderMainPass(swCtx, rt1);
    sharedDev->EndFrame();
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, f1Px, ow, oh));

    sharedDev->BeginFrame(2u, 1u);
    v1->RenderMainPass(swCtx, rt1);
    sharedDev->EndFrame();
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, f2Px, ow, oh));

    sharedDev->BeginFrame(3u, 2u);
    v1->RenderMainPass(swCtx, rt1);
    sharedDev->EndFrame();
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, f3Px, ow, oh));

    const std::size_t mid = (48u * 128u + 64u) * 4u;
    M3_CHECK(f1Px == f2Px && f2Px == f3Px);
    M3_CHECK(f3Px[mid + 0u] < 10u && f3Px[mid + 1u] < 50u && f3Px[mid + 2u] > 240u && f3Px[mid + 3u] == 255u);

    // (b) Two IViews (v1 blue, v2 green) sharing SoftwareRenderDevice: v2 updates & renders first on Frame 4
    aero::VisualWorld wGreen(nullptr, sharedStore.get());
    auto v2 = makeSolidView(wGreen, aero::ParseColorRgba32("#FF00FF22")); // green
    const aero::RenderTargetHandle rt2 = sharedDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});

    sharedDev->BeginFrame(4u, 0u);
    v2->ForceSync();
    v2->Update(0.016);
    v2->RenderMainPass(swCtx, rt2);
    v1->RenderMainPass(swCtx, rt1); // idle v1 must NOT alias v2's green geometry!
    sharedDev->EndFrame();

    std::vector<std::uint8_t> out1, out2;
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, out1, ow, oh));
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt2, out2, ow, oh));
    M3_CHECK(out2[mid + 0u] < 10u && out2[mid + 1u] > 240u && out2[mid + 2u] < 50u);
    M3_CHECK(out1[mid + 0u] < 10u && out1[mid + 1u] < 50u && out1[mid + 2u] > 240u);

    // Fallback check for custom spy IRenderDevice wrappers that do not override BeginFrameGeneration() (returns 0)
    class ZeroGenSpyDevice final : public aero::IRenderDevice {
    public:
        explicit ZeroGenSpyDevice(aero::SoftwareRenderDevice& inner) : inner_(inner) {}
        aero::BackendKind Kind() const noexcept override { return inner_.Kind(); }
        const aero::DeviceCaps& Caps() const noexcept override { return inner_.Caps(); }
        void BeginFrame(std::uint64_t f, std::uint32_t s) override { inner_.BeginFrame(f, s); }
        void* MapVertices(std::size_t b, std::size_t& o) override { return inner_.MapVertices(b, o); }
        void UnmapVertices() override { inner_.UnmapVertices(); }
        float* MapClipW(std::size_t c, std::size_t& o) override { return inner_.MapClipW(c, o); }
        void UnmapClipW() override { inner_.UnmapClipW(); }
        void EndFrame() override { inner_.EndFrame(); }
        aero::TextureHandle CreateTexture(const aero::TextureDesc& d, const void* p) override { return inner_.CreateTexture(d, p); }
        void UpdateTextureRegion(aero::TextureHandle t, const aero::RectU32& r, const void* d, std::uint32_t p) override { inner_.UpdateTextureRegion(t, r, d, p); }
        aero::TextureHandle WrapExternalTexture(const aero::NativeTextureHandle& e) override { return inner_.WrapExternalTexture(e); }
        void DestroyTexture(aero::TextureHandle t) noexcept override { inner_.DestroyTexture(t); }
        aero::RenderTargetHandle CreateRenderTarget(const aero::RenderTargetDesc& d) override { return inner_.CreateRenderTarget(d); }
        aero::TextureHandle GetRenderTargetTexture(aero::RenderTargetHandle rt) const noexcept override { return inner_.GetRenderTargetTexture(rt); }
        void DestroyRenderTarget(aero::RenderTargetHandle rt) noexcept override { inner_.DestroyRenderTarget(rt); }
        aero::CustomShaderHandle RegisterCustomShader(const aero::CustomShaderPackage& pkg) override { return inner_.RegisterCustomShader(pkg); }
        void UnregisterCustomShader(aero::CustomShaderHandle h) noexcept override { inner_.UnregisterCustomShader(h); }
        void BeginOffscreenPass(const aero::NativeCommandContext& c, aero::RenderTargetHandle rt, const aero::ClearDesc& cl) override { inner_.BeginOffscreenPass(c, rt, cl); }
        void EndOffscreenPass(const aero::NativeCommandContext& c, aero::RenderTargetHandle rt) override { inner_.EndOffscreenPass(c, rt); }
        void CopyBackdropRegion(const aero::NativeCommandContext& c, aero::TextureHandle s, const aero::RectU32& r, aero::RenderTargetHandle d) override { inner_.CopyBackdropRegion(c, s, r, d); }
        void DrawBatch(const aero::NativeCommandContext& c, const aero::RenderBatchCommand& cmd) override { inner_.DrawBatch(c, cmd); }
    private:
        aero::SoftwareRenderDevice& inner_;
    };
    ZeroGenSpyDevice zeroGenDev(*sharedDev);
    M3_CHECK(zeroGenDev.BeginFrameGeneration() == 0u);
    v1->SetRenderDevice(nullptr, &zeroGenDev);
    sharedDev->BeginFrame(5u, 1u);
    v1->RenderMainPass(swCtx, rt1);
    sharedDev->EndFrame();
    sharedDev->BeginFrame(6u, 2u);
    v1->RenderMainPass(swCtx, rt1);
    sharedDev->EndFrame();
    std::vector<std::uint8_t> outZeroGen;
    M3_CHECK(sharedDev->ReadbackRenderTargetRgba8(rt1, outZeroGen, ow, oh));
    M3_CHECK(outZeroGen[mid + 0u] < 10u && outZeroGen[mid + 1u] < 50u && outZeroGen[mid + 2u] > 240u);

    v1.reset();
    v2.reset();
    sharedDev->DestroyRenderTarget(rt1);
    sharedDev->DestroyRenderTarget(rt2);

    // (b2) Real WGL GlRenderDevice multi-view ring wraparound + (d) Spy GL zero-mid-pass-RT-switch invariant
    gSpy.Reset();
    auto spyGlDev = std::make_shared<aero::GlRenderDevice>(MakeSpyGlTable());
    M3_CHECK(spyGlDev->Initialize());
    auto vSpy = aero::CreateView(aero::ViewConfig{spyGlDev, nullptr, sharedStore, 128u, 96u});
    vSpy->AttachVisualWorld(&wBlue);
    vSpy->Update(0.016);
    const aero::RenderTargetHandle spyRt = spyGlDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::NativeCommandContext glCtxCmd{aero::BackendKind::OpenGL, nullptr, nullptr};
    spyGlDev->BeginFrame(1u, 0u);
    vSpy->RenderOffscreen(glCtxCmd, aero::TextureHandle::Invalid());
    gSpy.fboBindHistory.clear();
    vSpy->RenderMainPass(glCtxCmd, spyRt);
    spyGlDev->EndFrame();
    M3_CHECK(gSpy.fboBindHistory.size() <= 2u && gSpy.readPixelsCalls == 0u);
    spyGlDev->BeginFrame(2u, 1u);
    gSpy.fboBindHistory.clear();
    const std::size_t prevDraws = gSpy.drawElementsCalls;
    vSpy->RenderMainPass(glCtxCmd, spyRt);
    spyGlDev->EndFrame();
    M3_CHECK(gSpy.fboBindHistory.size() <= 2u && gSpy.readPixelsCalls == 0u && gSpy.drawElementsCalls > prevDraws);
    vSpy.reset();
    spyGlDev->DestroyRenderTarget(spyRt);

    aero::DisplaySurfaceConfig surfCfg{};
    surfCfg.width = 128u;
    surfCfg.height = 96u;
    surfCfg.headless = true;
    std::string diag;
    auto surface = aero::DisplaySurfaceFactory::CreateDisplaySurface(surfCfg, aero::DisplaySurfaceCallbacks{}, &diag);
    M3_CHECK(surface != nullptr && surface->IsInitialized());

    aero::RenderContextConfig glCfg{};
    glCfg.requestedBackend = aero::RequestedBackend::OpenGL;
    glCfg.surface = surface.get();
    glCfg.width = 128u;
    glCfg.height = 96u;
    std::string glDiag;
    if (auto glCtx = aero::RenderContextFactory::CreateRenderContext(glCfg, &glDiag)) {
        auto* glDev = static_cast<aero::GlRenderDevice*>(glCtx->Device());
        M3_CHECK(glDev != nullptr);
        auto gv1 = aero::CreateView(aero::ViewConfig{glCtx->SharedDevice(), nullptr, sharedStore, 128u, 96u});
        auto gv2 = aero::CreateView(aero::ViewConfig{glCtx->SharedDevice(), nullptr, sharedStore, 128u, 96u});
        gv1->AttachVisualWorld(&wBlue);
        gv2->AttachVisualWorld(&wGreen);
        gv1->Update(0.016);
        gv2->Update(0.016);

        const aero::RenderTargetHandle glRt1 = glDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
        const aero::RenderTargetHandle glRt2 = glDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});

        glDev->BeginFrame(1u, 0u);
        gv1->RenderMainPass(glCtxCmd, glRt1);
        gv2->RenderMainPass(glCtxCmd, glRt2);
        glDev->EndFrame();

        glDev->BeginFrame(4u, 0u);
        gv2->ForceSync();
        gv2->Update(0.016);
        gv2->RenderMainPass(glCtxCmd, glRt2);
        gv1->RenderMainPass(glCtxCmd, glRt1); // idle gv1 must NOT draw gv2's green geometry!
        glDev->EndFrame();

        std::vector<std::uint8_t> gPx1, gPx2;
        M3_CHECK(glDev->ReadbackRenderTargetRgba8(glRt1, 128u, 96u, gPx1));
        M3_CHECK(glDev->ReadbackRenderTargetRgba8(glRt2, 128u, 96u, gPx2));
        M3_CHECK(gPx2[mid + 0u] < 20u && gPx2[mid + 1u] > 230u && gPx2[mid + 2u] < 50u);
        M3_CHECK(gPx1[mid + 0u] < 20u && gPx1[mid + 1u] < 50u && gPx1[mid + 2u] > 230u);

        gv1.reset();
        gv2.reset();
        glDev->DestroyRenderTarget(glRt1);
        glDev->DestroyRenderTarget(glRt2);
        glCtx->Shutdown();
    } else {
        std::cout << "[INFO] Real WGL multi-view test skipped: " << glDiag << "\n";
    }
    surface->Shutdown();
    return true;
}

bool TestStackedOffscreenBeforeStandaloneBackdropBlur() {
    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto store = std::make_shared<aero::UIResourceStore>();

    aero::ViewConfig vc{};
    vc.device = swDev;
    vc.resourceStore = store;
    vc.viewportWidth = 128u;
    vc.viewportHeight = 96u;
    vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
    vc.standaloneSelfBackdropCapture = true;
    auto view = aero::CreateView(vc);

    aero::VisualWorld w(nullptr, store.get());
    const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 128.0f, 96.0f);
    w.SetBoxStyle(root, aero::ParseColorRgba32("#FF000000"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    // Preceding offscreen Blur box on left half [16..56, 16..80] (bright red, NOT in mainBatches!)
    const aero::VisualNodeId blurBox = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(root, blurBox);
    w.SetAlignment(blurBox, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetMargin(blurBox, 16.0f, 16.0f, 0.0f, 0.0f);
    w.SetSize(blurBox, 40.0f, 64.0f);
    w.SetBoxStyle(blurBox, aero::ParseColorRgba32("#FFFF0000"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w.SetEffect(blurBox, aero::UIEffectKind::Blur, 4.0f, 0.0f, 0.0f, 0u, 1.0f);

    // Subsequent BackdropBlur panel [40..96, 16..80] with zero tint (0x00000000):
    // Red blurred light at (70, 48) can ONLY arrive if blurBox's CompositeOffscreenPass was
    // rendered into standaloneSceneRt_ before BackdropBlur sampled it.
    const aero::VisualNodeId backdropPanel = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(root, backdropPanel);
    w.SetAlignment(backdropPanel, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetMargin(backdropPanel, 40.0f, 16.0f, 0.0f, 0.0f);
    w.SetSize(backdropPanel, 56.0f, 64.0f);
    w.SetEffect(backdropPanel, aero::UIEffectKind::BackdropBlur, 24.0f, 0.0f, 0.0f, 0x00000000u, 1.0f);

    view->AttachVisualWorld(&w);
    view->Update(0.016);
    const auto pkt = view->LatestPacket();
    M3_CHECK(pkt != nullptr);
    M3_CHECK(pkt->offscreenPasses.size() == 2u);
    M3_CHECK(view->NeedsOffscreen());

    const aero::RenderTargetHandle rt = swDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};
    swDev->BeginFrame(1u, 0u);
    view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    view->RenderMainPass(ctx, rt);
    swDev->EndFrame();

    std::vector<std::uint8_t> pixels;
    std::uint32_t ow = 0u, oh = 0u;
    M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, pixels, ow, oh));
    M3_CHECK(ow == 128u && oh == 96u);
    const std::size_t insideOverlap = (48u * 128u + 48u) * 4u;
    const std::size_t outsideBlurBoxInsideBackdrop = (48u * 128u + 58u) * 4u;
    const std::size_t farOutside = (48u * 128u + 116u) * 4u;
    M3_CHECK(pkt->mainPassItems.size() == 3u);
    M3_CHECK(pixels[insideOverlap + 0u] > 100u);
    M3_CHECK(pixels[insideOverlap + 1u] < 10u);
    M3_CHECK(pixels[outsideBlurBoxInsideBackdrop + 0u] > 20u);
    M3_CHECK(pixels[outsideBlurBoxInsideBackdrop + 1u] < 10u);
    M3_CHECK(pixels[farOutside + 0u] < 5u);

    view.reset();
    swDev->DestroyRenderTarget(rt);
    return true;
}

bool TestSetRenderDeviceAtlasAndTextureResync() {
    auto devA = std::make_shared<aero::SoftwareRenderDevice>();
    auto devB = std::make_shared<aero::SoftwareRenderDevice>();
    auto store = std::make_shared<aero::UIResourceStore>();

    aero::GradientBrushDesc gradDesc{};
    gradDesc.kind = aero::GradientBrushKind::Linear;
    gradDesc.startPoint = aero::Point{0.0f, 0.0f};
    gradDesc.endPoint = aero::Point{1.0f, 0.0f};
    gradDesc.stops = {
        aero::GradientStop{0.0f, aero::Color{1.0f, 0.0f, 0.0f, 1.0f}},
        aero::GradientStop{1.0f, aero::Color{0.0f, 0.0f, 1.0f, 1.0f}},
    };
    const std::uint32_t gradId = store->GradientBrushes().RegisterBrush(std::move(gradDesc));
    M3_CHECK(gradId > 0u);

    aero::DecodedImage img{};
    img.width = 16u;
    img.height = 16u;
    img.format = aero::ImageFormat::RawRgba8;
    img.rgbaPixels.resize(16u * 16u * 4u);
    for (std::uint32_t y = 0u; y < 16u; ++y) {
        for (std::uint32_t x = 0u; x < 16u; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 16u + x) * 4u;
            const bool alt = (((x / 4u) + (y / 4u)) % 2u) == 0u;
            img.rgbaPixels[off + 0u] = alt ? 0u : 255u;
            img.rgbaPixels[off + 1u] = alt ? 255u : 220u;
            img.rgbaPixels[off + 2u] = alt ? 64u : 0u;
            img.rgbaPixels[off + 3u] = 255u;
        }
    }
    const aero::ImageAtlasEntry* imgEntry = store->Images().RegisterDecodedImage("test://resync_img", std::move(img), true);
    M3_CHECK(imgEntry != nullptr && imgEntry->textureId > 0u);

    aero::ViewConfig vc{};
    vc.nonOwningDevice = devA.get();
    vc.resourceStore = store;
    vc.viewportWidth = 256u;
    vc.viewportHeight = 128u;
    vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
    auto view = aero::CreateView(vc);

    aero::VisualWorld w(nullptr, store.get());
    const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 256.0f, 128.0f);
    w.SetBoxStyle(root, aero::ParseColorRgba32("#FF000000"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    const aero::VisualNodeId gradBox = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(root, gradBox);
    w.SetAlignment(gradBox, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetSize(gradBox, 80.0f, 128.0f);
    w.SetBoxGradients(gradBox, static_cast<std::int32_t>(gradId), -1);

    const aero::VisualNodeId imgNode = w.CreateNode(aero::VisualKind::Image);
    w.AddChild(root, imgNode);
    w.SetAlignment(imgNode, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetMargin(imgNode, 88.0f, 16.0f, 0.0f, 0.0f);
    w.SetSize(imgNode, 64.0f, 64.0f);
    w.SetImage(imgNode, "test://resync_img", aero::Stretch::Fill, aero::StretchDirection::Both, 0xFFFFFFFFu);

    const aero::VisualNodeId txtNode = w.CreateNode(aero::VisualKind::Text);
    w.AddChild(root, txtNode);
    w.SetAlignment(txtNode, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetMargin(txtNode, 160.0f, 24.0f, 0.0f, 0.0f);
    w.SetSize(txtNode, 88.0f, 72.0f);
    w.SetText(
        txtNode,
        "M3",
        "Segoe UI",
        40.0f,
        0xFFFFFFFFu,
        aero::TextWrapping::NoWrap,
        aero::TextAlignment::Left,
        aero::TextTrimming::None);

    view->AttachVisualWorld(&w);
    view->Update(0.016);
    view->Update(0.016); // settled view: no dirty flags remain

    const aero::RenderTargetHandle rtA = devA->CreateRenderTarget(aero::RenderTargetDesc{256u, 128u});
    const aero::RenderTargetHandle rtB = devB->CreateRenderTarget(aero::RenderTargetDesc{256u, 128u});
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};

    devA->BeginFrame(1u, 0u);
    if (view->NeedsOffscreen()) {
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    }
    view->RenderMainPass(ctx, rtA);
    devA->EndFrame();

    std::vector<std::uint8_t> pxA;
    std::uint32_t ow = 0u, oh = 0u;
    M3_CHECK(devA->ReadbackRenderTargetRgba8(rtA, pxA, ow, oh));
    M3_CHECK(ow == 256u && oh == 128u);

    // Sanity check devA actually rendered gradient, standalone image, and white glyph pixels
    const std::size_t gradLeft = (64u * 256u + 8u) * 4u;
    const std::size_t gradRight = (64u * 256u + 72u) * 4u;
    const std::size_t imgMid = (48u * 256u + 120u) * 4u;
    M3_CHECK(pxA[gradLeft + 0u] > 200u && pxA[gradLeft + 2u] < 50u);
    M3_CHECK(pxA[gradRight + 2u] > 200u && pxA[gradRight + 0u] < 50u);
    M3_CHECK(pxA[imgMid + 1u] > 180u);
    bool hasBrightGlyph = false;
    for (std::uint32_t y = 24u; y < 96u && !hasBrightGlyph; ++y) {
        for (std::uint32_t x = 160u; x < 248u; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * 256u + x) * 4u;
            if (pxA[off + 0u] > 200u && pxA[off + 1u] > 200u && pxA[off + 2u] > 200u) {
                hasBrightGlyph = true;
                break;
            }
        }
    }
    M3_CHECK(hasBrightGlyph);

    // Switch device WITHOUT calling Update(): glyphs, gradient, and image must all survive on devB
    view->SetRenderDevice(nullptr, devB.get());
    devB->BeginFrame(1u, 0u);
    if (view->NeedsOffscreen()) {
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    }
    view->RenderMainPass(ctx, rtB);
    devB->EndFrame();

    std::vector<std::uint8_t> pxB1;
    M3_CHECK(devB->ReadbackRenderTargetRgba8(rtB, pxB1, ow, oh));
    M3_CHECK(pxB1 == pxA);

    // Also render after calling Update(0.016) on settled view on devB
    view->Update(0.016);
    devB->BeginFrame(2u, 1u);
    if (view->NeedsOffscreen()) {
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    }
    view->RenderMainPass(ctx, rtB);
    devB->EndFrame();

    std::vector<std::uint8_t> pxB2;
    M3_CHECK(devB->ReadbackRenderTargetRgba8(rtB, pxB2, ow, oh));
    M3_CHECK(pxB2 == pxA);

    view.reset();
    devA->DestroyRenderTarget(rtA);
    devB->DestroyRenderTarget(rtB);
    return true;
}

bool TestOrphanedRenderOffscreenZeroGenSpyDevice() {
    class ZeroGenCounterDevice final : public aero::IRenderDevice {
    public:
        explicit ZeroGenCounterDevice(aero::SoftwareRenderDevice& inner) : inner_(inner) {}
        aero::BackendKind Kind() const noexcept override { return inner_.Kind(); }
        const aero::DeviceCaps& Caps() const noexcept override { return inner_.Caps(); }
        void BeginFrame(std::uint64_t f, std::uint32_t s) override { inner_.BeginFrame(f, s); }
        void* MapVertices(std::size_t b, std::size_t& o) override {
            ++mapVerticesCalls;
            return inner_.MapVertices(b, o);
        }
        void UnmapVertices() override { inner_.UnmapVertices(); }
        float* MapClipW(std::size_t c, std::size_t& o) override { return inner_.MapClipW(c, o); }
        void UnmapClipW() override { inner_.UnmapClipW(); }
        void EndFrame() override { inner_.EndFrame(); }
        aero::TextureHandle CreateTexture(const aero::TextureDesc& d, const void* p) override { return inner_.CreateTexture(d, p); }
        void UpdateTextureRegion(aero::TextureHandle t, const aero::RectU32& r, const void* d, std::uint32_t p) override { inner_.UpdateTextureRegion(t, r, d, p); }
        aero::TextureHandle WrapExternalTexture(const aero::NativeTextureHandle& e) override { return inner_.WrapExternalTexture(e); }
        void DestroyTexture(aero::TextureHandle t) noexcept override { inner_.DestroyTexture(t); }
        aero::RenderTargetHandle CreateRenderTarget(const aero::RenderTargetDesc& d) override { return inner_.CreateRenderTarget(d); }
        aero::TextureHandle GetRenderTargetTexture(aero::RenderTargetHandle rt) const noexcept override { return inner_.GetRenderTargetTexture(rt); }
        void DestroyRenderTarget(aero::RenderTargetHandle rt) noexcept override { inner_.DestroyRenderTarget(rt); }
        aero::CustomShaderHandle RegisterCustomShader(const aero::CustomShaderPackage& pkg) override { return inner_.RegisterCustomShader(pkg); }
        void UnregisterCustomShader(aero::CustomShaderHandle h) noexcept override { inner_.UnregisterCustomShader(h); }
        void BeginOffscreenPass(const aero::NativeCommandContext& c, aero::RenderTargetHandle rt, const aero::ClearDesc& cl) override { inner_.BeginOffscreenPass(c, rt, cl); }
        void EndOffscreenPass(const aero::NativeCommandContext& c, aero::RenderTargetHandle rt) override { inner_.EndOffscreenPass(c, rt); }
        void CopyBackdropRegion(const aero::NativeCommandContext& c, aero::TextureHandle s, const aero::RectU32& r, aero::RenderTargetHandle d) override { inner_.CopyBackdropRegion(c, s, r, d); }
        void DrawBatch(const aero::NativeCommandContext& c, const aero::RenderBatchCommand& cmd) override { inner_.DrawBatch(c, cmd); }

        std::size_t mapVerticesCalls = 0u;
    private:
        aero::SoftwareRenderDevice& inner_;
    };

    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    ZeroGenCounterDevice spyDev(*swDev);
    M3_CHECK(spyDev.BeginFrameGeneration() == 0u);
    auto store = std::make_shared<aero::UIResourceStore>();

    const aero::RenderTargetHandle rt = swDev->CreateRenderTarget(aero::RenderTargetDesc{128u, 96u});
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};
    const std::size_t mid = (48u * 128u + 64u) * 4u;

    // 1. With offscreenPasses.empty(): RenderOffscreen must NOT upload geometry
    {
        aero::VisualWorld w(nullptr, store.get());
        const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 128.0f, 96.0f);
        w.SetBoxStyle(root, aero::ParseColorRgba32("#FFFF2211"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

        aero::ViewConfig vc{};
        vc.nonOwningDevice = &spyDev;
        vc.resourceStore = store;
        vc.viewportWidth = 128u;
        vc.viewportHeight = 96u;
        vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        auto view = aero::CreateView(vc);
        view->AttachVisualWorld(&w);
        view->Update(0.016);
        M3_CHECK(!view->NeedsOffscreen());

        swDev->BeginFrame(1u, 0u);
        const std::size_t beforeMap = spyDev.mapVerticesCalls;
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
        M3_CHECK(spyDev.mapVerticesCalls == beforeMap);
        view->RenderMainPass(ctx, rt);
        M3_CHECK(spyDev.mapVerticesCalls == beforeMap + 1u);
        swDev->EndFrame();

        std::vector<std::uint8_t> px;
        std::uint32_t ow = 0u, oh = 0u;
        M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, px, ow, oh));
        M3_CHECK(px[mid + 0u] > 240u && px[mid + 1u] < 50u && px[mid + 2u] < 30u);
    }

    // 2. With NeedsOffscreen() (Blur): orphaned RenderOffscreen on Frame 4 must NOT suppress Frame 5 RenderMainPass upload
    {
        aero::VisualWorld w(nullptr, store.get());
        const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 128.0f, 96.0f);
        w.SetBoxStyle(root, aero::ParseColorRgba32("#FFFF2211"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        w.SetEffect(root, aero::UIEffectKind::Blur, 4.0f, 0.0f, 0.0f, 0u, 1.0f);

        aero::ViewConfig vc{};
        vc.nonOwningDevice = &spyDev;
        vc.resourceStore = store;
        vc.viewportWidth = 128u;
        vc.viewportHeight = 96u;
        vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        auto view = aero::CreateView(vc);
        view->AttachVisualWorld(&w);
        view->Update(0.016);
        M3_CHECK(view->NeedsOffscreen());

        swDev->BeginFrame(4u, 0u);
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
        swDev->EndFrame(); // orphaned: no RenderMainPass in Frame 4

        swDev->BeginFrame(5u, 1u);
        view->RenderMainPass(ctx, rt);
        swDev->EndFrame();

        std::vector<std::uint8_t> px;
        std::uint32_t ow = 0u, oh = 0u;
        M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, px, ow, oh));
        M3_CHECK(px[mid + 0u] > 200u && px[mid + 1u] < 50u && px[mid + 2u] < 30u);
    }

    swDev->DestroyRenderTarget(rt);
    return true;
}

bool TestHighDpiScissorClipPreservesPages() {
    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto store = std::make_shared<aero::UIResourceStore>();

    // Logical viewport 400x300 rendered at 2.0x DPI -> 800x600 physical.
    // A clipToBounds container at logical (100, 120, 200x160) has physical scissor Y=240..560.
    // A top-row child at logical (100, 120, 200x40) has logical bottom Y=160 < physical scissor top 240;
    // RenderFramePacketBuilder must scale logical pageBounds by dpiScale before intersecting scissorRectPx.
    aero::VisualWorld w(nullptr, store.get());
    const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 400.0f, 300.0f);

    const aero::VisualNodeId clipHost = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(root, clipHost);
    w.SetMargin(clipHost, 100.0f, 120.0f, 0.0f, 0.0f);
    w.SetSize(clipHost, 200.0f, 160.0f);
    w.SetAlignment(clipHost, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetClipToBounds(clipHost, true);
    w.SetBoxStyle(clipHost, aero::ParseColorRgba32("#FF101824"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    const aero::VisualNodeId topRow = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(clipHost, topRow);
    w.SetSize(topRow, 200.0f, 40.0f);
    w.SetAlignment(topRow, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetBoxStyle(topRow, aero::ParseColorRgba32("#FFFF2211"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    aero::ViewConfig vc{};
    vc.device = swDev;
    vc.resourceStore = store;
    vc.viewportWidth = 800u;
    vc.viewportHeight = 600u;
    vc.dpiScale = 2.0f;
    vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
    auto view = aero::CreateView(vc);
    view->AttachVisualWorld(&w);
    view->Update(0.016);

    const auto pkt = view->LatestPacket();
    M3_CHECK(pkt != nullptr);
    bool foundScissorBatch = false;
    for (const auto& b : pkt->mainBatches) {
        if (b.scissorActive && b.vertexCount > 0u) {
            foundScissorBatch = true;
            M3_CHECK(b.scissorRectPx.x == 200u && b.scissorRectPx.y == 240u);
            M3_CHECK(b.scissorRectPx.width == 400u && b.scissorRectPx.height == 320u);
        }
    }
    M3_CHECK(foundScissorBatch);

    const aero::RenderTargetHandle rt = swDev->CreateRenderTarget(aero::RenderTargetDesc{800u, 600u});
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};
    swDev->BeginFrame(1u, 0u);
    view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    view->RenderMainPass(ctx, rt);
    swDev->EndFrame();

    std::vector<std::uint8_t> px;
    std::uint32_t ow = 0u, oh = 0u;
    M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, px, ow, oh));
    M3_CHECK(ow == 800u && oh == 600u);
    // Physical (300, 280) corresponds to logical (150, 140), centered inside topRow.
    const std::size_t idx = (280u * 800u + 300u) * 4u;
    M3_CHECK(px[idx + 0u] > 230u && px[idx + 1u] < 50u && px[idx + 2u] < 35u);

    swDev->DestroyRenderTarget(rt);
    return true;
}

bool TestBlurSpanCoalesceBarrierAndAncestorClip() {
    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto store = std::make_shared<aero::UIResourceStore>();

    // Mirrors QuestLog: inside a clipToBounds ScrollViewer, a blurred badge is immediately
    // followed by a crisp foreground badge and a sibling bar sharing textureId=0.
    // The BlurLayerSpan page barrier must prevent siblings from coalescing into the blur pass,
    // and the blur pass clipRectPx must use the ancestor clip (not the unblurred badge bounds).
    aero::VisualWorld w(nullptr, store.get());
    const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 400.0f, 200.0f);

    const aero::VisualNodeId scroller = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(root, scroller);
    w.SetMargin(scroller, 20.0f, 20.0f, 0.0f, 0.0f);
    w.SetSize(scroller, 360.0f, 160.0f);
    w.SetAlignment(scroller, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetClipToBounds(scroller, true);

    const aero::VisualNodeId blurBadge = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(scroller, blurBadge);
    w.SetMargin(blurBadge, 40.0f, 60.0f, 0.0f, 0.0f);
    w.SetSize(blurBadge, 24.0f, 24.0f);
    w.SetAlignment(blurBadge, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetBoxStyle(blurBadge, aero::ParseColorRgba32("#FF00E0FF"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w.SetEffect(blurBadge, aero::UIEffectKind::Blur, 16.0f, 0.0f, 0.0f, 0u, 1.0f);

    const aero::VisualNodeId crispOverlay = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(scroller, crispOverlay);
    w.SetMargin(crispOverlay, 44.0f, 64.0f, 0.0f, 0.0f);
    w.SetSize(crispOverlay, 16.0f, 16.0f);
    w.SetAlignment(crispOverlay, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetBoxStyle(crispOverlay, aero::ParseColorRgba32("#FFFF2020"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    const aero::VisualNodeId siblingTitle = w.CreateNode(aero::VisualKind::Box);
    w.AddChild(scroller, siblingTitle);
    w.SetMargin(siblingTitle, 120.0f, 60.0f, 0.0f, 0.0f);
    w.SetSize(siblingTitle, 140.0f, 24.0f);
    w.SetAlignment(siblingTitle, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
    w.SetBoxStyle(siblingTitle, aero::ParseColorRgba32("#FF20FF40"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

    aero::ViewConfig vc{};
    vc.device = swDev;
    vc.resourceStore = store;
    vc.viewportWidth = 400u;
    vc.viewportHeight = 200u;
    vc.dpiScale = 1.0f;
    vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
    auto view = aero::CreateView(vc);
    view->AttachVisualWorld(&w);
    view->Update(0.016);

    const auto pkt = view->LatestPacket();
    M3_CHECK(pkt != nullptr);
    M3_CHECK(pkt->offscreenPasses.size() == 1u);
    // Blur pass clip must be the scroller ancestor clip (360x160), not shrunk to blurBadge (24x24).
    M3_CHECK(pkt->offscreenPasses[0].clipActive);
    M3_CHECK(pkt->offscreenPasses[0].clipRectPx.width == 360u && pkt->offscreenPasses[0].clipRectPx.height == 160u);

    const aero::RenderTargetHandle rt = swDev->CreateRenderTarget(aero::RenderTargetDesc{400u, 200u});
    const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};
    swDev->BeginFrame(1u, 0u);
    view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
    view->RenderMainPass(ctx, rt);
    swDev->EndFrame();

    std::vector<std::uint8_t> px;
    std::uint32_t ow = 0u, oh = 0u;
    M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, px, ow, oh));
    M3_CHECK(ow == 400u && oh == 200u);

    // 1. Crisp red foreground overlay at (72, 92) = scroller(20,20) + margin(44,64) + center(8,8)
    const std::size_t redIdx = (92u * 400u + 72u) * 4u;
    M3_CHECK(px[redIdx + 0u] > 235u && px[redIdx + 1u] < 50u && px[redIdx + 2u] < 50u);

    // 2. Sibling green bar at (200, 92) = scroller(20,20) + margin(120,60) + (60,12)
    const std::size_t greenIdx = (92u * 400u + 200u) * 4u;
    M3_CHECK(px[greenIdx + 0u] < 50u && px[greenIdx + 1u] > 235u && px[greenIdx + 2u] < 80u);

    // 3. Cyan blur halo must extend outside blurBadge's right edge (x = 20+40+24 = 84 -> sample at x=88, y=92)
    const std::size_t haloIdx = (92u * 400u + 88u) * 4u;
    M3_CHECK(px[haloIdx + 2u] > 15u);

    swDev->DestroyRenderTarget(rt);
    return true;
}

bool TestBackgroundBlurPreOrderParentAndProgressiveRadius() {
    auto swDev = std::make_shared<aero::SoftwareRenderDevice>();
    auto store = std::make_shared<aero::UIResourceStore>();

    auto renderAtRadius = [&](float radius, std::vector<std::uint8_t>& outPx, bool checkPacket) -> bool {
        aero::VisualWorld w(nullptr, store.get());
        const aero::VisualNodeId root = w.CreateNode(aero::VisualKind::Box);
        w.SetRoot(root);
        w.SetSize(root, 200.0f, 160.0f);
        w.SetBoxStyle(root, aero::ParseColorRgba32("#FF102030"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

        // High-contrast vertical half-step behind the backdrop panel (left dark, right bright)
        const aero::VisualNodeId rightHalf = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, rightHalf);
        w.SetAlignment(rightHalf, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        w.SetMargin(rightHalf, 100.0f, 0.0f, 0.0f, 0.0f);
        w.SetSize(rightHalf, 100.0f, 160.0f);
        w.SetBoxStyle(rightHalf, aero::ParseColorRgba32("#FFF8F8F8"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);

        // Empty BackdropBlur node immediately followed by a DropShadow sibling (BackgroundBlur sample pattern)
        const aero::VisualNodeId backdropNode = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, backdropNode);
        w.SetAlignment(backdropNode, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        w.SetMargin(backdropNode, 20.0f, 20.0f, 0.0f, 0.0f);
        w.SetSize(backdropNode, 160.0f, 120.0f);
        w.SetEffect(backdropNode, aero::UIEffectKind::BackdropBlur, radius, 0.0f, 0.0f, 0x00000000u, 1.0f);

        const aero::VisualNodeId shadowSibling = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, shadowSibling);
        w.SetAlignment(shadowSibling, aero::HorizontalAlignment::Left, aero::VerticalAlignment::Top);
        w.SetMargin(shadowSibling, 20.0f, 20.0f, 0.0f, 0.0f);
        w.SetSize(shadowSibling, 160.0f, 120.0f);
        w.SetOpacity(shadowSibling, 0.5f);
        w.SetBoxStyle(shadowSibling, aero::ParseColorRgba32("#40FFFFFF"), 0u, 0, 0, 0, 0, 0, 0, 0, 0);
        w.SetEffect(shadowSibling, aero::UIEffectKind::DropShadow, 6.0f, 4.0f, 270.0f, 0x80000000u, 0.5f);

        aero::ViewConfig vc{};
        vc.device = swDev;
        vc.resourceStore = store;
        vc.viewportWidth = 200u;
        vc.viewportHeight = 160u;
        vc.dpiScale = 1.0f;
        vc.clearColor = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        vc.standaloneSelfBackdropCapture = true;
        auto view = aero::CreateView(vc);
        view->AttachVisualWorld(&w);
        view->Update(0.016);

        const auto pkt = view->LatestPacket();
        M3_CHECK(pkt != nullptr);
        if (checkPacket) {
            M3_CHECK(pkt->offscreenPasses.size() >= 2u);
            // The empty BackdropBlur span must remain top-level (not parented by the later DropShadow span)
            bool foundTopLevelBackdrop = false;
            for (std::size_t idx = 0u; idx < pkt->offscreenPasses.size(); ++idx) {
                if (pkt->offscreenPasses[idx].effectKind == aero::UIEffectKind::BackdropBlur) {
                    M3_CHECK(pkt->offscreenPasses[idx].parentPassIndex == -1);
                    foundTopLevelBackdrop = true;
                }
            }
            M3_CHECK(foundTopLevelBackdrop);
        }

        const aero::RenderTargetHandle rt = swDev->CreateRenderTarget(aero::RenderTargetDesc{200u, 160u});
        const aero::NativeCommandContext ctx{aero::BackendKind::Software, nullptr, nullptr};
        swDev->BeginFrame(1u, 0u);
        view->RenderOffscreen(ctx, aero::TextureHandle::Invalid());
        view->RenderMainPass(ctx, rt);
        swDev->EndFrame();

        std::uint32_t ow = 0u, oh = 0u;
        M3_CHECK(swDev->ReadbackRenderTargetRgba8(rt, outPx, ow, oh));
        M3_CHECK(ow == 200u && oh == 160u);
        swDev->DestroyRenderTarget(rt);
        return true;
    };

    std::vector<std::uint8_t> px0, px10, px40;
    if (!renderAtRadius(0.0f, px0, false)) return false;
    if (!renderAtRadius(10.0f, px10, true)) return false;
    if (!renderAtRadius(40.0f, px40, true)) return false;

    auto maxEdgeStep = [](const std::vector<std::uint8_t>& px) -> double {
        double maxDiff = 0.0;
        for (int x = 50; x < 150; ++x) {
            const std::size_t a = (80u * 200u + static_cast<std::size_t>(x)) * 4u;
            const std::size_t b = a + 4u;
            maxDiff = std::max(maxDiff, std::fabs(static_cast<double>(px[b]) - static_cast<double>(px[a])));
        }
        return maxDiff;
    };
    const double s0 = maxEdgeStep(px0);
    const double s10 = maxEdgeStep(px10);
    const double s40 = maxEdgeStep(px40);
    M3_CHECK(s0 > 100.0);
    M3_CHECK(s10 < s0 * 0.5);
    M3_CHECK(s40 < s10 * 0.5);
    // Ensure BackdropBlur preserves bright backdrop luminance (never overwritten with opaque black tint)
    const std::size_t brightRightIdx = (80u * 200u + 155u) * 4u;
    M3_CHECK(px10[brightRightIdx] > 180u && px40[brightRightIdx] > 160u);
    return true;
}

} // namespace

int main() {
    struct Case {
        const char* name;
        bool (*fn)();
    };
    const std::array<Case, 11> cases{{
        {"GlRenderDeviceSpyContracts", &TestGlRenderDeviceSpyContracts},
        {"WebGl2RenderDeviceContracts", &TestWebGl2RenderDeviceContracts},
        {"MultiInstanceIViewAndTwoStageRendering", &TestMultiInstanceIViewAndTwoStageRendering},
        {"DisplaySurfaceAndRenderContextFactory", &TestDisplaySurfaceAndRenderContextFactory},
        {"IdleIViewAndMultiViewRingWraparound", &TestIdleIViewAndMultiViewRingWraparound},
        {"StackedOffscreenBeforeStandaloneBackdropBlur", &TestStackedOffscreenBeforeStandaloneBackdropBlur},
        {"SetRenderDeviceAtlasAndTextureResync", &TestSetRenderDeviceAtlasAndTextureResync},
        {"OrphanedRenderOffscreenZeroGenSpyDevice", &TestOrphanedRenderOffscreenZeroGenSpyDevice},
        {"HighDpiScissorClipPreservesPages", &TestHighDpiScissorClipPreservesPages},
        {"BlurSpanCoalesceBarrierAndAncestorClip", &TestBlurSpanCoalesceBarrierAndAncestorClip},
        {"BackgroundBlurPreOrderParentAndProgressiveRadius", &TestBackgroundBlurPreOrderParentAndProgressiveRadius},
    }};
    int passed = 0;
    for (const Case& c : cases) {
        if (!c.fn()) {
            std::cerr << "[M3 FAILED] " << c.name << "\n";
            return 1;
        }
        ++passed;
        std::cout << "[M3 PASS] " << c.name << "\n";
    }
    std::cout << "m3_rhi_iview_host_tests: " << passed << "/" << cases.size() << " passed\n";
    return 0;
}
