#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "aero/render/BakedShaders.hpp"
#include "aero/render/GpuBackend.hpp"
#include "aero/render/RenderDevice.hpp"

namespace aero::rhi::detail {

inline constexpr AeroGLenum kGlRgb = 0x1907u;
inline constexpr AeroGLenum kGlRed = 0x1903u;
inline constexpr AeroGLenum kGlRgba8 = 0x8058u;
inline constexpr AeroGLenum kGlSrgb8Alpha8 = 0x8C43u;
inline constexpr AeroGLenum kGlR8 = 0x8229u;
inline constexpr AeroGLenum kGlRgba16f = 0x881Au;
inline constexpr AeroGLenum kGlRgb10A2 = 0x8059u;
inline constexpr AeroGLenum kGlBgra = 0x80E1u;
inline constexpr AeroGLenum kGlHalfFloat = 0x140Bu;
inline constexpr AeroGLenum kGlUnsignedInt2101010Rev = 0x8368u;
inline constexpr AeroGLenum kGlCompressedRgbaBptcUnorm = 0x8E8Cu;
inline constexpr AeroGLenum kGlCompressedRgba8Etc2Eac = 0x9278u;

inline constexpr AeroGLenum kGlTextureSwizzleR = 0x8E42u;
inline constexpr AeroGLenum kGlTextureSwizzleG = 0x8E43u;
inline constexpr AeroGLenum kGlTextureSwizzleB = 0x8E44u;
inline constexpr AeroGLenum kGlTextureSwizzleA = 0x8E45u;
inline constexpr AeroGLenum kGlOneEnum = 1u;

inline constexpr AeroGLenum kGlNearest = 0x2600u;
inline constexpr AeroGLenum kGlLinear = 0x2601u;
inline constexpr AeroGLenum kGlClampToEdge = 0x812Fu;
inline constexpr AeroGLenum kGlRepeat = 0x2901u;
inline constexpr AeroGLenum kGlMirroredRepeat = 0x8370u;

inline constexpr AeroGLenum kGlTextureMinFilter = 0x2801u;
inline constexpr AeroGLenum kGlTextureMagFilter = 0x2800u;
inline constexpr AeroGLenum kGlTextureWrapS = 0x2802u;
inline constexpr AeroGLenum kGlTextureWrapT = 0x2803u;

inline constexpr AeroGLenum kGlArrayBuffer = 0x8892u;
inline constexpr AeroGLenum kGlElementArrayBuffer = 0x8893u;
inline constexpr AeroGLenum kGlDynamicDraw = 0x88E8u;
inline constexpr AeroGLenum kGlStaticDraw = 0x88E4u;
inline constexpr AeroGLenum kGlTriangles = 0x0004u;
inline constexpr AeroGLenum kGlUnsignedShort = 0x1403u;
inline constexpr AeroGLenum kGlUnsignedInt = 0x1405u;
inline constexpr AeroGLenum kGlUnsignedByte = 0x1401u;
inline constexpr AeroGLenum kGlFloat = 0x1406u;
inline constexpr AeroGLenum kGlRgba = 0x1908u;
inline constexpr AeroGLenum kGlUnpackAlignment = 0x0CF5u;
inline constexpr AeroGLenum kGlPackAlignment = 0x0D05u;

inline constexpr AeroGLenum kGlTexture0 = 0x84C0u;
inline constexpr AeroGLenum kGlTexture1 = 0x84C1u;
inline constexpr AeroGLenum kGlTexture2 = 0x84C2u;
inline constexpr AeroGLenum kGlTexture2D = 0x0DE1u;

inline constexpr AeroGLenum kGlBlend = 0x0BE2u;
inline constexpr AeroGLenum kGlScissorTest = 0x0C11u;
inline constexpr AeroGLenum kGlDepthTest = 0x0B71u;
inline constexpr AeroGLenum kGlStencilTest = 0x0B90u;
inline constexpr AeroGLenum kGlCullFace = 0x0B44u;
inline constexpr AeroGLenum kGlColorBufferBit = 0x00004000u;
inline constexpr AeroGLenum kGlStencilBufferBit = 0x00000400u;

inline constexpr AeroGLenum kGlFront = 0x0404u;
inline constexpr AeroGLenum kGlBack = 0x0405u;
inline constexpr AeroGLenum kGlFrontAndBack = 0x0408u;
inline constexpr AeroGLenum kGlEqual = 0x0202u;
inline constexpr AeroGLenum kGlNotequal = 0x0205u;
inline constexpr AeroGLenum kGlAlways = 0x0207u;
inline constexpr AeroGLenum kGlKeep = 0x1E00u;
inline constexpr AeroGLenum kGlReplace = 0x1E01u;
inline constexpr AeroGLenum kGlInvert = 0x150Au;
inline constexpr AeroGLenum kGlIncrWrap = 0x8507u;
inline constexpr AeroGLenum kGlDecrWrap = 0x8508u;

inline constexpr AeroGLenum kGlRenderbuffer = 0x8D41u;
inline constexpr AeroGLenum kGlDepth24Stencil8 = 0x88F0u;
inline constexpr AeroGLenum kGlDepthStencilAttachment = 0x821Au;
inline constexpr AeroGLenum kGlStencilIndex8 = 0x8D48u;
inline constexpr AeroGLenum kGlStencilAttachment = 0x8D20u;

inline constexpr AeroGLenum kGlOne = 1u;
inline constexpr AeroGLenum kGlZero = 0u;
inline constexpr AeroGLenum kGlSrcColor = 0x0300u;
inline constexpr AeroGLenum kGlOneMinusSrcColor = 0x0301u;
inline constexpr AeroGLenum kGlSrcAlpha = 0x0302u;
inline constexpr AeroGLenum kGlOneMinusSrcAlpha = 0x0303u;
inline constexpr AeroGLenum kGlDstColor = 0x0306u;
inline constexpr AeroGLenum kGlOneMinusDstColor = 0x0307u;
inline constexpr AeroGLenum kGlFuncAdd = 0x8006u;
inline constexpr AeroGLenum kGlMin = 0x8007u;
inline constexpr AeroGLenum kGlMax = 0x8008u;

inline constexpr AeroGLenum kGlVertexShader = 0x8B31u;
inline constexpr AeroGLenum kGlFragmentShader = 0x8B30u;
inline constexpr AeroGLenum kGlCompileStatus = 0x8B81u;
inline constexpr AeroGLenum kGlLinkStatus = 0x8B82u;
inline constexpr AeroGLenum kGlInfoLogLength = 0x8B84u;

inline constexpr AeroGLenum kGlFramebuffer = 0x8D40u;
inline constexpr AeroGLenum kGlReadFramebuffer = 0x8CA8u;
inline constexpr AeroGLenum kGlDrawFramebuffer = 0x8CA9u;
inline constexpr AeroGLenum kGlColorAttachment0 = 0x8CE0u;
inline constexpr AeroGLenum kGlFramebufferComplete = 0x8CD5u;

// State query constants
inline constexpr AeroGLenum kGlCurrentProgram = 0x8B8Du;
inline constexpr AeroGLenum kGlVertexArrayBinding = 0x85B5u;
inline constexpr AeroGLenum kGlArrayBufferBinding = 0x8894u;
inline constexpr AeroGLenum kGlElementArrayBufferBinding = 0x8895u;
inline constexpr AeroGLenum kGlActiveTextureEnum = 0x84E0u;
inline constexpr AeroGLenum kGlTextureBinding2D = 0x8069u;
inline constexpr AeroGLenum kGlViewportEnum = 0x0BA2u;
inline constexpr AeroGLenum kGlScissorBox = 0x0C10u;
inline constexpr AeroGLenum kGlBlendSrcRgb = 0x80C9u;
inline constexpr AeroGLenum kGlBlendDstRgb = 0x80C8u;
inline constexpr AeroGLenum kGlBlendSrcAlpha = 0x80CBu;
inline constexpr AeroGLenum kGlBlendDstAlpha = 0x80CAu;
inline constexpr AeroGLenum kGlBlendEquationRgb = 0x8009u;
inline constexpr AeroGLenum kGlBlendEquationAlpha = 0x883Du;
inline constexpr AeroGLenum kGlFramebufferBinding = 0x8CA6u;
inline constexpr AeroGLenum kGlReadFramebufferBinding = 0x8CAAu;
inline constexpr AeroGLenum kGlDrawFramebufferBinding = 0x8CA6u;
inline constexpr AeroGLenum kGlUnpackRowLength = 0x0CF2u;

inline constexpr std::uint32_t kFrameSlotCount = 3u;
inline constexpr std::size_t kVertexStrideBytes = sizeof(AeroVertex);

[[nodiscard]] inline std::uint64_t MakeHandleId(std::uint32_t slotIndex1, std::uint32_t gen) noexcept {
    return (static_cast<std::uint64_t>(gen) << 32u) | static_cast<std::uint64_t>(slotIndex1);
}

[[nodiscard]] inline std::uint32_t HandleSlotIndex(std::uint64_t id) noexcept {
    return static_cast<std::uint32_t>(id & 0xFFFFFFFFULL);
}

[[nodiscard]] inline std::uint32_t HandleGeneration(std::uint64_t id) noexcept {
    return static_cast<std::uint32_t>(id >> 32u);
}

[[nodiscard]] inline AeroGLenum ToGlFilter(TextureFilter f) noexcept {
    return (f == TextureFilter::Nearest) ? kGlNearest : kGlLinear;
}

[[nodiscard]] inline AeroGLenum ToGlWrap(TextureAddressMode m) noexcept {
    switch (m) {
        case TextureAddressMode::Repeat: return kGlRepeat;
        case TextureAddressMode::Mirror: return kGlMirroredRepeat;
        case TextureAddressMode::ClampToEdge:
        default:
            return kGlClampToEdge;
    }
}

struct SavedGlState {
    AeroGLint program = 0;
    AeroGLint vao = 0;
    AeroGLint arrayBuffer = 0;
    AeroGLint elementBuffer = 0;
    AeroGLint activeTexture = static_cast<AeroGLint>(kGlTexture0);
    std::array<AeroGLint, 3> tex2DBindings{0, 0, 0};
    AeroGLint viewport[4]{0, 0, 0, 0};
    AeroGLint scissorBox[4]{0, 0, 0, 0};
    bool scissorEnabled = false;
    bool blendEnabled = false;
    AeroGLint blendSrcRgb = static_cast<AeroGLint>(kGlOne);
    AeroGLint blendDstRgb = static_cast<AeroGLint>(kGlZero);
    AeroGLint blendSrcAlpha = static_cast<AeroGLint>(kGlOne);
    AeroGLint blendDstAlpha = static_cast<AeroGLint>(kGlZero);
    AeroGLint blendEqRgb = static_cast<AeroGLint>(kGlFuncAdd);
    AeroGLint blendEqAlpha = static_cast<AeroGLint>(kGlFuncAdd);
    bool depthTestEnabled = false;
    bool stencilTestEnabled = false;
    bool cullFaceEnabled = false;
    AeroGLint fboBinding = 0;
    AeroGLint readFboBinding = 0;
    bool captured = false;
    bool includesFbo = false;
};

[[nodiscard]] inline SavedGlState CaptureGlState(const GlFunctionTable& gl, bool captureFbo) noexcept {
    SavedGlState s{};
    if (!gl.IsComplete()) {
        return s;
    }
    s.captured = true;
    s.includesFbo = captureFbo;
    if (gl.GetIntegerv) {
        gl.GetIntegerv(kGlCurrentProgram, &s.program);
        gl.GetIntegerv(kGlVertexArrayBinding, &s.vao);
        gl.GetIntegerv(kGlArrayBufferBinding, &s.arrayBuffer);
        gl.GetIntegerv(kGlElementArrayBufferBinding, &s.elementBuffer);
        gl.GetIntegerv(kGlActiveTextureEnum, &s.activeTexture);
        if (s.activeTexture == 0) {
            s.activeTexture = static_cast<AeroGLint>(kGlTexture0);
        }
        for (std::size_t u = 0u; u < 3u; ++u) {
            gl.ActiveTexture(kGlTexture0 + static_cast<AeroGLenum>(u));
            gl.GetIntegerv(kGlTextureBinding2D, &s.tex2DBindings[u]);
        }
        gl.ActiveTexture(static_cast<AeroGLenum>(s.activeTexture));
        gl.GetIntegerv(kGlViewportEnum, s.viewport);
        gl.GetIntegerv(kGlScissorBox, s.scissorBox);
        gl.GetIntegerv(kGlBlendSrcRgb, &s.blendSrcRgb);
        gl.GetIntegerv(kGlBlendDstRgb, &s.blendDstRgb);
        gl.GetIntegerv(kGlBlendSrcAlpha, &s.blendSrcAlpha);
        gl.GetIntegerv(kGlBlendDstAlpha, &s.blendDstAlpha);
        gl.GetIntegerv(kGlBlendEquationRgb, &s.blendEqRgb);
        gl.GetIntegerv(kGlBlendEquationAlpha, &s.blendEqAlpha);
        if (captureFbo) {
            gl.GetIntegerv(kGlFramebufferBinding, &s.fboBinding);
            gl.GetIntegerv(kGlReadFramebufferBinding, &s.readFboBinding);
        }
    }
    if (gl.IsEnabled) {
        s.scissorEnabled = (gl.IsEnabled(kGlScissorTest) != 0u);
        s.blendEnabled = (gl.IsEnabled(kGlBlend) != 0u);
        s.depthTestEnabled = (gl.IsEnabled(kGlDepthTest) != 0u);
        s.stencilTestEnabled = (gl.IsEnabled(kGlStencilTest) != 0u);
        s.cullFaceEnabled = (gl.IsEnabled(kGlCullFace) != 0u);
    }
    return s;
}

inline void RestoreGlState(const GlFunctionTable& gl, const SavedGlState& s) noexcept {
    if (!s.captured || !gl.IsComplete()) {
        return;
    }
    if (s.includesFbo && gl.BindFramebuffer) {
        gl.BindFramebuffer(kGlFramebuffer, static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.fboBinding)));
        if (s.readFboBinding != s.fboBinding && s.readFboBinding >= 0) {
            gl.BindFramebuffer(kGlReadFramebuffer, static_cast<AeroGLuint>(s.readFboBinding));
        }
    }
    if (gl.GetIntegerv) {
        if (s.viewport[2] > 0 && s.viewport[3] > 0) {
            gl.Viewport(s.viewport[0], s.viewport[1], static_cast<AeroGLsizei>(s.viewport[2]), static_cast<AeroGLsizei>(s.viewport[3]));
        }
        if (s.scissorBox[2] >= 0 && s.scissorBox[3] >= 0) {
            gl.Scissor(s.scissorBox[0], s.scissorBox[1], static_cast<AeroGLsizei>(s.scissorBox[2]), static_cast<AeroGLsizei>(s.scissorBox[3]));
        }
        gl.BlendFuncSeparate(
            static_cast<AeroGLenum>(s.blendSrcRgb),
            static_cast<AeroGLenum>(s.blendDstRgb),
            static_cast<AeroGLenum>(s.blendSrcAlpha),
            static_cast<AeroGLenum>(s.blendDstAlpha));
        if (gl.BlendEquationSeparate) {
            gl.BlendEquationSeparate(
                static_cast<AeroGLenum>(s.blendEqRgb),
                static_cast<AeroGLenum>(s.blendEqAlpha));
        }
    }
    if (gl.IsEnabled) {
        if (s.scissorEnabled) gl.Enable(kGlScissorTest); else gl.Disable(kGlScissorTest);
        if (s.blendEnabled) gl.Enable(kGlBlend); else gl.Disable(kGlBlend);
        if (s.depthTestEnabled) gl.Enable(kGlDepthTest); else gl.Disable(kGlDepthTest);
        if (s.stencilTestEnabled) gl.Enable(kGlStencilTest); else gl.Disable(kGlStencilTest);
        if (s.cullFaceEnabled) gl.Enable(kGlCullFace); else gl.Disable(kGlCullFace);
        if (gl.ColorMask) gl.ColorMask(1u, 1u, 1u, 1u);
        if (gl.StencilMaskSeparate) gl.StencilMaskSeparate(kGlFrontAndBack, 0xFFu);
    }
    for (std::size_t u = 0u; u < 3u; ++u) {
        gl.ActiveTexture(kGlTexture0 + static_cast<AeroGLenum>(u));
        gl.BindTexture(kGlTexture2D, static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.tex2DBindings[u])));
    }
    gl.ActiveTexture(static_cast<AeroGLenum>(s.activeTexture));
    gl.BindVertexArray(static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.vao)));
    gl.BindBuffer(kGlArrayBuffer, static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.arrayBuffer)));
    gl.BindBuffer(kGlElementArrayBuffer, static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.elementBuffer)));
    gl.UseProgram(static_cast<AeroGLuint>(std::max<AeroGLint>(0, s.program)));
}

class GlRhiDeviceImpl final {
public:
    explicit GlRhiDeviceImpl(bool isWebGl2)
        : isWebGl2_(isWebGl2)
        , backendKind_(isWebGl2 ? BackendKind::WebGL2 : BackendKind::OpenGL) {
        caps_.ndcYUp = true;
        caps_.ndcZZeroToOne = false;
        caps_.textureOriginTopLeft = false;
        caps_.supportsHdrScRgb = !isWebGl2;
        caps_.supportsCustomShaders = true;
        caps_.requiresGrayscaleSdfText = isWebGl2;
        caps_.maxTextureSize = 4096u;
        caps_.maxFramesInFlight = kFrameSlotCount;
    }

    ~GlRhiDeviceImpl() {
        Shutdown();
    }

    void SetCustomFunctionTable(const GlFunctionTable& customFunctions) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        hasCustomFunctions_ = true;
        customFunctions_ = customFunctions;
    }

    [[nodiscard]] const GlFunctionTable& FunctionTable() const noexcept {
        return hasCustomFunctions_ ? customFunctions_ : gl_;
    }

    bool Initialize(bool saveAndRestoreState, std::uint32_t initialQuadCapacity, std::uint32_t maxTextureSize) {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();

        saveAndRestoreState_ = saveAndRestoreState;
        caps_.maxTextureSize = std::max<std::uint32_t>(256u, maxTextureSize);
        initialQuadCapacity_ = std::max<std::uint32_t>(64u, initialQuadCapacity);

        if (hasCustomFunctions_) {
            gl_ = customFunctions_;
        } else {
            if (!LoadDynamicGlFunctionTable(
                    isWebGl2_,
                    gl_,
                    ownedGlLib_,
                    ownedEglLib_,
                    ownedGlesLib_,
                    diagnostics_)) {
                return false;
            }
        }

        if (!gl_.IsComplete()) {
            diagnostics_ = "GlFunctionTable is incomplete.";
            ShutdownLocked();
            return false;
        }
        caps_.supportsGpuVectorStencil = gl_.HasStencilSupport();

        const SavedGlState savedInit = saveAndRestoreState_ ? CaptureGlState(gl_, true) : SavedGlState{};

        const ShaderTargetFormat fmt = isWebGl2_ ? ShaderTargetFormat::GlslEs300 : ShaderTargetFormat::Glsl330;

        // Compile built-in Uber, Effect, and Plasma programs from baked shader blobs.
        {
            const ShaderBlobView vs = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, fmt, ShaderStage::Vertex);
            const ShaderBlobView ps = GetBuiltinShaderBlob(BuiltinShaderId::UberUi, fmt, ShaderStage::Pixel);
            if (!vs.IsValid() || !ps.IsValid() ||
                !CompileProgramLocked(
                    std::string_view(static_cast<const char*>(vs.data), vs.size),
                    std::string_view(static_cast<const char*>(ps.data), ps.size),
                    "UberUi",
                    uberProg_)) {
                RestoreGlState(gl_, savedInit);
                ShutdownLocked();
                return false;
            }
            uUberViewportSize_ = gl_.GetUniformLocation(uberProg_, "u_ViewportSize");
            uUberQuadHalfExtent_ = gl_.GetUniformLocation(uberProg_, "u_QuadHalfExtent");
            uUberAtlasSampler_ = gl_.GetUniformLocation(uberProg_, "u_GlyphAndUiAtlas");
            uUberImageSampler_ = gl_.GetUniformLocation(uberProg_, "u_ImageAtlas");
            uUberOutputEncoding_ = gl_.GetUniformLocation(uberProg_, "u_OutputEncoding");
            uUberPaperWhiteNits_ = gl_.GetUniformLocation(uberProg_, "u_PaperWhiteNits");
            uUberGlobalFlags_ = gl_.GetUniformLocation(uberProg_, "u_GlobalFlags");
        }

        {
            const ShaderBlobView vs = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, fmt, ShaderStage::Vertex);
            const ShaderBlobView ps = GetBuiltinShaderBlob(BuiltinShaderId::EffectPostProcess, fmt, ShaderStage::Pixel);
            if (!vs.IsValid() || !ps.IsValid() ||
                !CompileProgramLocked(
                    std::string_view(static_cast<const char*>(vs.data), vs.size),
                    std::string_view(static_cast<const char*>(ps.data), ps.size),
                    "EffectPostProcess",
                    effectProg_)) {
                RestoreGlState(gl_, savedInit);
                ShutdownLocked();
                return false;
            }
            uEffectViewportSize_ = gl_.GetUniformLocation(effectProg_, "u_ViewportSize");
            uEffectSrcTex_ = gl_.GetUniformLocation(effectProg_, "u_SrcTex");
            uEffectOrigTex_ = gl_.GetUniformLocation(effectProg_, "u_OrigTex");
            uEffectTexelSize_ = gl_.GetUniformLocation(effectProg_, "u_TexelSize");
            uEffectMode_ = gl_.GetUniformLocation(effectProg_, "u_EffectMode");
            uEffectParams_ = gl_.GetUniformLocation(effectProg_, "u_EffectParams");
            uEffectShadowOffset_ = gl_.GetUniformLocation(effectProg_, "u_ShadowOffsetUv");
            uEffectUvMin_ = gl_.GetUniformLocation(effectProg_, "u_EffectUvMin");
            uEffectUvMax_ = gl_.GetUniformLocation(effectProg_, "u_EffectUvMax");
            uEffectMaskMatRow0_ = gl_.GetUniformLocation(effectProg_, "u_MaskMatRow0");
            uEffectMaskMatRow1_ = gl_.GetUniformLocation(effectProg_, "u_MaskMatRow1");
            uEffectMaskSizeGrad_ = gl_.GetUniformLocation(effectProg_, "u_MaskSizeGrad");
            uEffectMaskGradPts_ = gl_.GetUniformLocation(effectProg_, "u_MaskGradPts");
            uEffectMaskStopOffsets_ = gl_.GetUniformLocation(effectProg_, "u_MaskStopOffsets");
            uEffectMaskStopAlphas_ = gl_.GetUniformLocation(effectProg_, "u_MaskStopAlphas");
            uEffectMaskStopCount_ = gl_.GetUniformLocation(effectProg_, "u_MaskStopCount");
        }

        {
            const ShaderBlobView vs = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, fmt, ShaderStage::Vertex);
            const ShaderBlobView ps = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, fmt, ShaderStage::Pixel);
            if (vs.IsValid() && ps.IsValid()) {
                AeroGLuint prog = 0u;
                if (CompileProgramLocked(
                        std::string_view(static_cast<const char*>(vs.data), vs.size),
                        std::string_view(static_cast<const char*>(ps.data), ps.size),
                        "PlasmaBrush",
                        prog)) {
                    plasmaProg_ = prog;
                }
            }
        }

        gl_.GenVertexArrays(1, &vao_);
        if (vao_ == 0u) {
            diagnostics_ = "glGenVertexArrays failed.";
            RestoreGlState(gl_, savedInit);
            ShutdownLocked();
            return false;
        }

        for (std::uint32_t s = 0u; s < kFrameSlotCount; ++s) {
            gl_.GenBuffers(1, &ringVbos_[s]);
            gl_.GenBuffers(1, &clipWRingVbos_[s]);
            gl_.GenBuffers(1, &dynIdxRingEbos_[s]);
            if (ringVbos_[s] == 0u || clipWRingVbos_[s] == 0u || dynIdxRingEbos_[s] == 0u) {
                diagnostics_ = "glGenBuffers failed for UploadRing slot.";
                RestoreGlState(gl_, savedInit);
                ShutdownLocked();
                return false;
            }
            const std::size_t initVertBytes = static_cast<std::size_t>(initialQuadCapacity_) * 4u * kVertexStrideBytes;
            const std::size_t initClipWBytes = static_cast<std::size_t>(initialQuadCapacity_) * 4u * sizeof(float);
            slots_[s].vertexStaging.resize(initVertBytes, 0u);
            slots_[s].clipWStaging.resize(static_cast<std::size_t>(initialQuadCapacity_) * 4u, 1.0f);
            slots_[s].ringVboBytes = initVertBytes;
            slots_[s].clipWRingVboBytes = initClipWBytes;

            gl_.BindBuffer(kGlArrayBuffer, ringVbos_[s]);
            gl_.BufferData(kGlArrayBuffer, static_cast<AeroGLsizeiptr>(initVertBytes), nullptr, kGlDynamicDraw);
            gl_.BindBuffer(kGlArrayBuffer, clipWRingVbos_[s]);
            gl_.BufferData(kGlArrayBuffer, static_cast<AeroGLsizeiptr>(initClipWBytes), nullptr, kGlDynamicDraw);
        }

        if (!EnsureQuadIndexCapacityLocked(initialQuadCapacity_)) {
            RestoreGlState(gl_, savedInit);
            ShutdownLocked();
            return false;
        }

        // Fallback 1x1 opaque white texture
        gl_.GenTextures(1, &fallbackWhiteTex_);
        if (fallbackWhiteTex_ != 0u) {
            constexpr std::uint8_t kWhite[4]{255u, 255u, 255u, 255u};
            gl_.ActiveTexture(kGlTexture0);
            gl_.BindTexture(kGlTexture2D, fallbackWhiteTex_);
            gl_.PixelStorei(kGlUnpackAlignment, 1);
            gl_.TexParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<AeroGLint>(kGlLinear));
            gl_.TexParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<AeroGLint>(kGlLinear));
            gl_.TexParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<AeroGLint>(kGlClampToEdge));
            gl_.TexParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<AeroGLint>(kGlClampToEdge));
            gl_.TexImage2D(kGlTexture2D, 0, static_cast<AeroGLint>(kGlRgba8), 1, 1, 0, kGlRgba, kGlUnsignedByte, kWhite);
        }

        if (gl_.GenFramebuffers) {
            gl_.GenFramebuffers(1, &copyReadFbo_);
        }

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, savedInit);
        }

        initialized_ = true;
        diagnostics_ = isWebGl2_ ? "WebGl2RenderDevice initialized cleanly." : "GlRenderDevice initialized cleanly.";
        return true;
    }

    void Shutdown() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        ShutdownLocked();
    }

    [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] BackendKind Kind() const noexcept { return backendKind_; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept { return caps_; }

    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
        std::lock_guard<std::mutex> lock(mutex_);
        currentFrameNumber_ = frameNumber;
        beginFrameGeneration_.fetch_add(1u, std::memory_order_acq_rel);
        activeSlot_ = frameInFlightIndex % kFrameSlotCount;
        RingSlotState& slot = slots_[activeSlot_];
        slot.vertexCursorBytes = 0u;
        slot.clipWCursorFloats = 0u;
        slot.dynIdxCursorCount = 0u;
        slot.pendingVertMapBytes = 0u;
        slot.pendingVertMapOffset = 0u;
        slot.pendingClipWMapFloats = 0u;
        slot.pendingClipWMapOffset = 0u;
        slot.pendingDynIdxMapCount = 0u;
        slot.pendingDynIdxMapOffset = 0u;
        slot.vertexMapped = false;
        slot.clipWMapped = false;
        slot.dynIdxMapped = false;
        drawBatchCount_ = 0u;
    }

    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept {
        return beginFrameGeneration_.load(std::memory_order_acquire);
    }

    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outByteOffset = 0u;
        if (!initialized_ || byteCount == 0u) {
            return nullptr;
        }
        RingSlotState& slot = slots_[activeSlot_];
        // Align cursor to vertex stride so vertexByteOffset / sizeof(AeroVertex) is exact.
        const std::size_t rem = slot.vertexCursorBytes % kVertexStrideBytes;
        if (rem != 0u) {
            slot.vertexCursorBytes += (kVertexStrideBytes - rem);
        }
        const std::size_t needed = slot.vertexCursorBytes + byteCount;
        if (needed > slot.vertexStaging.size()) {
            std::size_t nextSize = std::max<std::size_t>(kVertexStrideBytes * 256u, slot.vertexStaging.size() * 2u);
            while (nextSize < needed) {
                nextSize *= 2u;
            }
            slot.vertexStaging.resize(nextSize, 0u);
        }
        outByteOffset = slot.vertexCursorBytes;
        slot.pendingVertMapOffset = outByteOffset;
        slot.pendingVertMapBytes = byteCount;
        slot.vertexMapped = true;
        slot.vertexCursorBytes += byteCount;
        return slot.vertexStaging.data() + outByteOffset;
    }

    void UnmapVertices() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        RingSlotState& slot = slots_[activeSlot_];
        if (!slot.vertexMapped) {
            return;
        }
        slot.vertexMapped = false;
        if (slot.pendingVertMapBytes == 0u) {
            return;
        }
        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};
        gl_.BindBuffer(kGlArrayBuffer, ringVbos_[activeSlot_]);
        if (slot.vertexStaging.size() > slot.ringVboBytes) {
            gl_.BufferData(
                kGlArrayBuffer,
                static_cast<AeroGLsizeiptr>(slot.vertexStaging.size()),
                slot.vertexStaging.data(),
                kGlDynamicDraw);
            slot.ringVboBytes = slot.vertexStaging.size();
        } else {
            gl_.BufferSubData(
                kGlArrayBuffer,
                static_cast<AeroGLintptr>(slot.pendingVertMapOffset),
                static_cast<AeroGLsizeiptr>(slot.pendingVertMapBytes),
                slot.vertexStaging.data() + slot.pendingVertMapOffset);
        }
        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }
        slot.pendingVertMapBytes = 0u;
    }

    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outFloatOffset = 0u;
        if (!initialized_ || floatCount == 0u) {
            return nullptr;
        }
        RingSlotState& slot = slots_[activeSlot_];
        const std::size_t needed = slot.clipWCursorFloats + floatCount;
        if (needed > slot.clipWStaging.size()) {
            std::size_t nextSize = std::max<std::size_t>(256u, slot.clipWStaging.size() * 2u);
            while (nextSize < needed) {
                nextSize *= 2u;
            }
            slot.clipWStaging.resize(nextSize, 1.0f);
        }
        outFloatOffset = slot.clipWCursorFloats;
        slot.pendingClipWMapOffset = outFloatOffset;
        slot.pendingClipWMapFloats = floatCount;
        slot.clipWMapped = true;
        slot.clipWCursorFloats += floatCount;
        return slot.clipWStaging.data() + outFloatOffset;
    }

    void UnmapClipW() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        RingSlotState& slot = slots_[activeSlot_];
        if (!slot.clipWMapped) {
            return;
        }
        slot.clipWMapped = false;
        if (slot.pendingClipWMapFloats == 0u) {
            return;
        }
        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};
        gl_.BindBuffer(kGlArrayBuffer, clipWRingVbos_[activeSlot_]);
        const std::size_t neededBytes = slot.clipWStaging.size() * sizeof(float);
        if (neededBytes > slot.clipWRingVboBytes) {
            gl_.BufferData(
                kGlArrayBuffer,
                static_cast<AeroGLsizeiptr>(neededBytes),
                slot.clipWStaging.data(),
                kGlDynamicDraw);
            slot.clipWRingVboBytes = neededBytes;
        } else {
            gl_.BufferSubData(
                kGlArrayBuffer,
                static_cast<AeroGLintptr>(slot.pendingClipWMapOffset * sizeof(float)),
                static_cast<AeroGLsizeiptr>(slot.pendingClipWMapFloats * sizeof(float)),
                slot.clipWStaging.data() + slot.pendingClipWMapOffset);
        }
        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }
        slot.pendingClipWMapFloats = 0u;
    }

    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        outIndexOffset = 0u;
        if (!initialized_ || indexCount == 0u) {
            return nullptr;
        }
        RingSlotState& slot = slots_[activeSlot_];
        const std::size_t needed = slot.dynIdxCursorCount + indexCount;
        if (needed > slot.dynIdxStaging.size()) {
            std::size_t nextSize = std::max<std::size_t>(4096u, slot.dynIdxStaging.size() * 2u);
            while (nextSize < needed) {
                nextSize *= 2u;
            }
            slot.dynIdxStaging.resize(nextSize, 0u);
        }
        outIndexOffset = slot.dynIdxCursorCount;
        slot.pendingDynIdxMapOffset = outIndexOffset;
        slot.pendingDynIdxMapCount = indexCount;
        slot.dynIdxMapped = true;
        slot.dynIdxCursorCount += indexCount;
        return slot.dynIdxStaging.data() + outIndexOffset;
    }

    void UnmapDynamicIndices() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        RingSlotState& slot = slots_[activeSlot_];
        if (!slot.dynIdxMapped) {
            return;
        }
        slot.dynIdxMapped = false;
        if (slot.pendingDynIdxMapCount == 0u) {
            return;
        }
        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};
        gl_.BindBuffer(kGlElementArrayBuffer, dynIdxRingEbos_[activeSlot_]);
        const std::size_t neededBytes = slot.dynIdxStaging.size() * sizeof(std::uint16_t);
        if (neededBytes > slot.dynIdxRingEboBytes) {
            gl_.BufferData(
                kGlElementArrayBuffer,
                static_cast<AeroGLsizeiptr>(neededBytes),
                slot.dynIdxStaging.data(),
                kGlDynamicDraw);
            slot.dynIdxRingEboBytes = neededBytes;
        } else {
            gl_.BufferSubData(
                kGlElementArrayBuffer,
                static_cast<AeroGLintptr>(slot.pendingDynIdxMapOffset * sizeof(std::uint16_t)),
                static_cast<AeroGLsizeiptr>(slot.pendingDynIdxMapCount * sizeof(std::uint16_t)),
                slot.dynIdxStaging.data() + slot.pendingDynIdxMapOffset);
        }
        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }
        slot.pendingDynIdxMapCount = 0u;
    }

    void EndFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        if (slots_[activeSlot_].vertexMapped) {
            slots_[activeSlot_].vertexMapped = false;
        }
        if (slots_[activeSlot_].clipWMapped) {
            slots_[activeSlot_].clipWMapped = false;
        }
    }

    TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return TextureHandle::Invalid();
        }
        if (desc.format == TextureFormat::RGBA16F && !caps_.supportsHdrScRgb && isWebGl2_) {
            // Allow RGBA16F texture creation even on WebGL2 only if requested explicitly as RT? WebGL2 has EXT_color_buffer_float,
            // keep caps_.supportsHdrScRgb == false as advertised, but allow RGBA16F fallback to RGBA8 or upload.
        }

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};

        AeroGLuint glTex = 0u;
        gl_.GenTextures(1, &glTex);
        if (glTex == 0u) {
            if (saveAndRestoreState_) RestoreGlState(gl_, saved);
            return TextureHandle::Invalid();
        }

        gl_.ActiveTexture(kGlTexture0);
        gl_.BindTexture(kGlTexture2D, glTex);
        gl_.PixelStorei(kGlUnpackAlignment, 1);
        gl_.TexParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<AeroGLint>(ToGlFilter(desc.sampler.minFilter)));
        gl_.TexParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<AeroGLint>(ToGlFilter(desc.sampler.magFilter)));
        gl_.TexParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<AeroGLint>(ToGlWrap(desc.sampler.addressU)));
        gl_.TexParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<AeroGLint>(ToGlWrap(desc.sampler.addressV)));

        const TextureFormat effectiveFmt = (desc.isSrgb && desc.format == TextureFormat::RGBA8_UNORM)
            ? TextureFormat::RGBA8_SRGB
            : desc.format;

        if (effectiveFmt == TextureFormat::R8_UNORM && !isWebGl2_) {
            gl_.TexParameteri(kGlTexture2D, kGlTextureSwizzleR, static_cast<AeroGLint>(kGlOne));
            gl_.TexParameteri(kGlTexture2D, kGlTextureSwizzleG, static_cast<AeroGLint>(kGlOne));
            gl_.TexParameteri(kGlTexture2D, kGlTextureSwizzleB, static_cast<AeroGLint>(kGlOne));
            gl_.TexParameteri(kGlTexture2D, kGlTextureSwizzleA, static_cast<AeroGLint>(kGlRed));
        }

        UploadFullTextureLocked(effectiveFmt, desc.width, desc.height, initialData);

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }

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
        slot.isExternal = false;
        slot.glId = glTex;
        slot.desc = desc;
        slot.desc.format = effectiveFmt;
        return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !data || region.width == 0u || region.height == 0u) {
            return;
        }
        const TextureSlot* slot = FindTextureLocked(tex);
        if (!slot || slot->isExternal || slot->glId == 0u || IsCompressedTextureFormat(slot->desc.format)) {
            return;
        }
        if (region.x >= slot->desc.width || region.y >= slot->desc.height) {
            return;
        }
        const std::uint32_t copyW = std::min(region.width, slot->desc.width - region.x);
        const std::uint32_t copyH = std::min(region.height, slot->desc.height - region.y);

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};
        gl_.ActiveTexture(kGlTexture0);
        gl_.BindTexture(kGlTexture2D, slot->glId);
        gl_.PixelStorei(kGlUnpackAlignment, 1);

        UploadSubTextureLocked(slot->desc.format, region.x, region.y, copyW, copyH, data, rowPitch);

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }
    }

    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !externalTex.IsValid() || externalTex.primary == 0u ||
            externalTex.width == 0u || externalTex.height == 0u) {
            return TextureHandle::Invalid();
        }
        if (externalTex.backend != BackendKind::OpenGL &&
            externalTex.backend != BackendKind::WebGL2 &&
            externalTex.backend != BackendKind::CustomEngine) {
            return TextureHandle::Invalid();
        }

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
        slot.isExternal = true;
        slot.glId = static_cast<AeroGLuint>(externalTex.primary);
        slot.desc = TextureDesc{};
        slot.desc.width = externalTex.width;
        slot.desc.height = externalTex.height;
        slot.desc.format = externalTex.format;
        return TextureHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void DestroyTexture(TextureHandle tex) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        TextureSlot* slot = FindTextureLocked(tex);
        if (!slot) {
            return;
        }
        if (!slot->isExternal && slot->glId != 0u && gl_.DeleteTextures) {
            gl_.DeleteTextures(1, &slot->glId);
        }
        slot->alive = false;
        slot->isExternal = false;
        slot->glId = 0u;
        slot->generation += 1u;
    }

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || desc.width == 0u || desc.height == 0u ||
            desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
            return RenderTargetHandle::Invalid();
        }

        if (desc.isExternalBackbuffer) {
            std::uint32_t slotIdx0 = AllocateRenderTargetSlotLocked();
            RenderTargetSlot& rt = renderTargets_[slotIdx0];
            rt.alive = true;
            rt.isExternalBackbuffer = true;
            rt.desc = desc;
            rt.colorTexture = TextureHandle::Invalid();
            rt.fboId = static_cast<AeroGLuint>(reinterpret_cast<std::uintptr_t>(desc.nativeTargetView));
            return RenderTargetHandle{MakeHandleId(slotIdx0 + 1u, rt.generation)};
        }

        if (!gl_.HasFramebufferSupport()) {
            return RenderTargetHandle::Invalid();
        }

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, true) : SavedGlState{};

        AeroGLuint glTex = 0u;
        gl_.GenTextures(1, &glTex);
        AeroGLuint fboId = 0u;
        gl_.GenFramebuffers(1, &fboId);
        if (glTex == 0u || fboId == 0u) {
            if (glTex != 0u && gl_.DeleteTextures) gl_.DeleteTextures(1, &glTex);
            if (fboId != 0u && gl_.DeleteFramebuffers) gl_.DeleteFramebuffers(1, &fboId);
            if (saveAndRestoreState_) RestoreGlState(gl_, saved);
            return RenderTargetHandle::Invalid();
        }

        gl_.ActiveTexture(kGlTexture0);
        gl_.BindTexture(kGlTexture2D, glTex);
        gl_.TexParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<AeroGLint>(kGlLinear));
        gl_.TexParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<AeroGLint>(kGlLinear));
        gl_.TexParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<AeroGLint>(kGlClampToEdge));
        gl_.TexParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<AeroGLint>(kGlClampToEdge));

        UploadFullTextureLocked(desc.format, desc.width, desc.height, nullptr);

        gl_.BindFramebuffer(kGlFramebuffer, fboId);
        gl_.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, glTex, 0);
        AeroGLuint stencilRboId = 0u;
        if (desc.needStencil &&
            gl_.GenRenderbuffers && gl_.BindRenderbuffer &&
            gl_.RenderbufferStorage && gl_.FramebufferRenderbuffer) {
            gl_.GenRenderbuffers(1, &stencilRboId);
            if (stencilRboId != 0u) {
                gl_.BindRenderbuffer(kGlRenderbuffer, stencilRboId);
                gl_.RenderbufferStorage(
                    kGlRenderbuffer,
                    kGlDepth24Stencil8,
                    static_cast<AeroGLsizei>(desc.width),
                    static_cast<AeroGLsizei>(desc.height));
                gl_.FramebufferRenderbuffer(
                    kGlFramebuffer,
                    kGlDepthStencilAttachment,
                    kGlRenderbuffer,
                    stencilRboId);
                if (gl_.CheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
                    // Fallback to STENCIL_INDEX8 if DEPTH24_STENCIL8 is unsupported on a driver
                    gl_.FramebufferRenderbuffer(kGlFramebuffer, kGlDepthStencilAttachment, kGlRenderbuffer, 0u);
                    gl_.RenderbufferStorage(
                        kGlRenderbuffer,
                        kGlStencilIndex8,
                        static_cast<AeroGLsizei>(desc.width),
                        static_cast<AeroGLsizei>(desc.height));
                    gl_.FramebufferRenderbuffer(
                        kGlFramebuffer,
                        kGlStencilAttachment,
                        kGlRenderbuffer,
                        stencilRboId);
                    if (gl_.CheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
                        gl_.FramebufferRenderbuffer(kGlFramebuffer, kGlStencilAttachment, kGlRenderbuffer, 0u);
                        if (gl_.DeleteRenderbuffers) {
                            gl_.DeleteRenderbuffers(1, &stencilRboId);
                        }
                        stencilRboId = 0u;
                    }
                }
                gl_.BindRenderbuffer(kGlRenderbuffer, 0u);
            }
        }
        const AeroGLenum status = gl_.CheckFramebufferStatus(kGlFramebuffer);
        if (status != kGlFramebufferComplete) {
            if (saveAndRestoreState_) RestoreGlState(gl_, saved);
            else gl_.BindFramebuffer(kGlFramebuffer, 0u);
            if (stencilRboId != 0u && gl_.DeleteRenderbuffers) {
                gl_.DeleteRenderbuffers(1, &stencilRboId);
            }
            gl_.DeleteFramebuffers(1, &fboId);
            gl_.DeleteTextures(1, &glTex);
            return RenderTargetHandle::Invalid();
        }

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        } else {
            gl_.BindFramebuffer(kGlFramebuffer, 0u);
        }

        std::uint32_t texSlot0 = static_cast<std::uint32_t>(textures_.size());
        for (std::uint32_t i = 0u; i < textures_.size(); ++i) {
            if (!textures_[i].alive) {
                texSlot0 = i;
                break;
            }
        }
        if (texSlot0 == textures_.size()) {
            textures_.emplace_back();
        }
        TextureSlot& tSlot = textures_[texSlot0];
        tSlot.alive = true;
        tSlot.isExternal = false;
        tSlot.glId = glTex;
        tSlot.desc = TextureDesc{};
        tSlot.desc.width = desc.width;
        tSlot.desc.height = desc.height;
        tSlot.desc.format = desc.format;
        tSlot.desc.isDynamic = true;
        tSlot.desc.isSrgb = IsSrgbTextureFormat(desc.format);
        const TextureHandle texHandle{MakeHandleId(texSlot0 + 1u, tSlot.generation)};

        const std::uint32_t rtSlot0 = AllocateRenderTargetSlotLocked();
        RenderTargetSlot& rt = renderTargets_[rtSlot0];
        rt.alive = true;
        rt.isExternalBackbuffer = false;
        rt.desc = desc;
        rt.colorTexture = texHandle;
        rt.fboId = fboId;
        rt.stencilRboId = stencilRboId;
        return RenderTargetHandle{MakeHandleId(rtSlot0 + 1u, rt.generation)};
    }

    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
        return slot ? slot->colorTexture : TextureHandle::Invalid();
    }

    void DestroyRenderTarget(RenderTargetHandle rt) noexcept {
        TextureHandle texToDestroy = TextureHandle::Invalid();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            RenderTargetSlot* slot = FindRenderTargetLocked(rt);
            if (!slot) {
                return;
            }
            if (!slot->isExternalBackbuffer && slot->fboId != 0u && gl_.DeleteFramebuffers) {
                gl_.DeleteFramebuffers(1, &slot->fboId);
            }
            if (!slot->isExternalBackbuffer && slot->stencilRboId != 0u && gl_.DeleteRenderbuffers) {
                gl_.DeleteRenderbuffers(1, &slot->stencilRboId);
            }
            texToDestroy = slot->colorTexture;
            slot->alive = false;
            slot->isExternalBackbuffer = false;
            slot->fboId = 0u;
            slot->stencilRboId = 0u;
            slot->colorTexture = TextureHandle::Invalid();
            slot->generation += 1u;
        }
        if (texToDestroy.IsValid()) {
            DestroyTexture(texToDestroy);
        }
    }

    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return CustomShaderHandle::Invalid();
        }
        std::string err;
        if (!ValidateCustomShaderPackage(pkg, &err)) {
            diagnostics_ = err;
            return CustomShaderHandle::Invalid();
        }
        if (pkg.backend != backendKind_) {
            diagnostics_ = "CustomShaderPackage backend does not match RHI device backend.";
            return CustomShaderHandle::Invalid();
        }

        const ShaderTargetFormat fmt = isWebGl2_ ? ShaderTargetFormat::GlslEs300 : ShaderTargetFormat::Glsl330;
        std::string_view vsSrc;
        if (pkg.vertexBytecode != nullptr && pkg.vertexBytecodeSize > 0u) {
            vsSrc = std::string_view(static_cast<const char*>(pkg.vertexBytecode), pkg.vertexBytecodeSize);
        } else {
            const ShaderBlobView builtinVs = GetBuiltinShaderBlob(BuiltinShaderId::PlasmaBrush, fmt, ShaderStage::Vertex);
            vsSrc = std::string_view(static_cast<const char*>(builtinVs.data), builtinVs.size);
        }
        const std::string_view psSrc(static_cast<const char*>(pkg.pixelBytecode), pkg.pixelBytecodeSize);

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};

        AeroGLuint prog = 0u;
        if (!CompileProgramLocked(vsSrc, psSrc, "CustomShader", prog)) {
            if (saveAndRestoreState_) RestoreGlState(gl_, saved);
            return CustomShaderHandle::Invalid();
        }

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
        slot.programId = prog;
        slot.pkg = pkg;
        slot.uViewportSize = gl_.GetUniformLocation(prog, "u_ViewportSize");
        slot.uOutputEncoding = gl_.GetUniformLocation(prog, "u_OutputEncoding");
        slot.uPaperWhiteNits = gl_.GetUniformLocation(prog, "u_PaperWhiteNits");
        slot.uGlobalFlags = gl_.GetUniformLocation(prog, "u_GlobalFlags");
        slot.uCustomTex0 = gl_.GetUniformLocation(prog, "u_CustomTex0");
        slot.uCustomTex1 = gl_.GetUniformLocation(prog, "u_CustomTex1");
        slot.uScaleTimeSeed = gl_.GetUniformLocation(prog, "u_ScaleTimeSeed");
        slot.uBaseColorRgba = gl_.GetUniformLocation(prog, "u_BaseColorRgba");
        slot.uViewportAndMode = gl_.GetUniformLocation(prog, "u_ViewportAndMode");
        slot.uPlasmaUvXform = gl_.GetUniformLocation(prog, "u_PlasmaUvXform");
        slot.uUserParamsArray = gl_.GetUniformLocation(prog, "u_UserParams");
        if (slot.uUserParamsArray < 0) {
            slot.uUserParamsArray = gl_.GetUniformLocation(prog, "u_CustomParams");
        }
        ParseCustomUniformLayout(psSrc, prog, slot);

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }

        return CustomShaderHandle{MakeHandleId(slotIdx0 + 1u, slot.generation)};
    }

    void UnregisterCustomShader(CustomShaderHandle handle) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        CustomShaderSlot* slot = FindCustomShaderLocked(handle);
        if (!slot) {
            return;
        }
        if (slot->programId != 0u && gl_.DeleteProgram) {
            gl_.DeleteProgram(slot->programId);
        }
        slot->alive = false;
        slot->programId = 0u;
        slot->userUniforms.clear();
        slot->samplerUniforms.clear();
        slot->generation += 1u;
    }

    void BeginOffscreenPass(
        const NativeCommandContext&,
        RenderTargetHandle rt,
        const ClearDesc& clear) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        if (saveAndRestoreState_) {
            offscreenPassStack_.push_back(CaptureGlState(gl_, true));
        }
        AeroGLuint fboId = 0u;
        std::uint32_t rtW = 0u;
        std::uint32_t rtH = 0u;
        bool targetHasStencil = true;
        if (const RenderTargetSlot* slot = FindRenderTargetLocked(rt)) {
            fboId = slot->fboId;
            rtW = slot->desc.width;
            rtH = slot->desc.height;
            targetHasStencil = slot->isExternalBackbuffer || (slot->stencilRboId != 0u);
        }
        if (gl_.BindFramebuffer) {
            gl_.BindFramebuffer(kGlFramebuffer, fboId);
        }
        if (rtW > 0u && rtH > 0u) {
            gl_.Viewport(0, 0, static_cast<AeroGLsizei>(rtW), static_cast<AeroGLsizei>(rtH));
        }
        if (clear.clearColor || (clear.clearStencil && targetHasStencil)) {
            gl_.Disable(kGlScissorTest);
            AeroGLbitfield mask = 0u;
            if (clear.clearColor) {
                if (gl_.ColorMask) {
                    gl_.ColorMask(1u, 1u, 1u, 1u);
                }
                gl_.ClearColor(clear.color.r, clear.color.g, clear.color.b, clear.color.a);
                mask |= kGlColorBufferBit;
            }
            if (clear.clearStencil && targetHasStencil && gl_.HasStencilSupport()) {
                gl_.StencilMaskSeparate(kGlFrontAndBack, 0xFFu);
                gl_.ClearStencil(0);
                mask |= kGlStencilBufferBit;
            }
            if (mask != 0u) {
                gl_.Clear(mask);
            }
        }
    }

    void EndOffscreenPass(
        const NativeCommandContext&,
        RenderTargetHandle) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            return;
        }
        if (saveAndRestoreState_ && !offscreenPassStack_.empty()) {
            const SavedGlState saved = offscreenPassStack_.back();
            offscreenPassStack_.pop_back();
            RestoreGlState(gl_, saved);
            stateRestoreCount_ += 1u;
        } else if (gl_.BindFramebuffer) {
            gl_.BindFramebuffer(kGlFramebuffer, 0u);
        }
    }

    void CopyBackdropRegion(
        const NativeCommandContext&,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || srcRect.width == 0u || srcRect.height == 0u) {
            return;
        }
        const TextureSlot* srcSlot = FindTextureLocked(srcSceneOrRt);
        const RenderTargetSlot* dstSlot = FindRenderTargetLocked(dstRt);
        if (!srcSlot || srcSlot->glId == 0u || !dstSlot || dstSlot->desc.width == 0u || dstSlot->desc.height == 0u) {
            return;
        }

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, true) : SavedGlState{};

        const AeroGLint srcH = static_cast<AeroGLint>(srcSlot->desc.height);
        const AeroGLint sx0 = static_cast<AeroGLint>(std::min(srcRect.x, srcSlot->desc.width));
        const AeroGLint sx1 = static_cast<AeroGLint>(std::min(srcRect.x + srcRect.width, srcSlot->desc.width));
        // Convert AeroGUI top-left rect to OpenGL bottom-left FBO coordinates.
        const AeroGLint topClip = static_cast<AeroGLint>(std::min(srcRect.y, srcSlot->desc.height));
        const AeroGLint botClip = static_cast<AeroGLint>(std::min(srcRect.y + srcRect.height, srcSlot->desc.height));
        const AeroGLint sy0 = std::max<AeroGLint>(0, srcH - botClip);
        const AeroGLint sy1 = std::max<AeroGLint>(sy0, srcH - topClip);

        if (gl_.BlitFramebuffer && gl_.BindFramebuffer && gl_.FramebufferTexture2D && copyReadFbo_ != 0u) {
            gl_.BindFramebuffer(kGlReadFramebuffer, copyReadFbo_);
            gl_.FramebufferTexture2D(kGlReadFramebuffer, kGlColorAttachment0, kGlTexture2D, srcSlot->glId, 0);
            gl_.BindFramebuffer(kGlDrawFramebuffer, dstSlot->fboId);
            gl_.Disable(kGlScissorTest);
            gl_.BlitFramebuffer(
                sx0,
                sy0,
                sx1,
                sy1,
                0,
                0,
                static_cast<AeroGLint>(dstSlot->desc.width),
                static_cast<AeroGLint>(dstSlot->desc.height),
                kGlColorBufferBit,
                kGlLinear);
            gl_.FramebufferTexture2D(kGlReadFramebuffer, kGlColorAttachment0, kGlTexture2D, 0u, 0);
        } else if (gl_.CopyTexSubImage2D && gl_.BindFramebuffer && gl_.FramebufferTexture2D && copyReadFbo_ != 0u) {
            if (const TextureSlot* dstTexSlot = FindTextureLocked(dstSlot->colorTexture)) {
                gl_.BindFramebuffer(kGlFramebuffer, copyReadFbo_);
                gl_.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, srcSlot->glId, 0);
                gl_.ActiveTexture(kGlTexture0);
                gl_.BindTexture(kGlTexture2D, dstTexSlot->glId);
                const AeroGLsizei cw = static_cast<AeroGLsizei>(std::min<AeroGLint>(sx1 - sx0, static_cast<AeroGLint>(dstSlot->desc.width)));
                const AeroGLsizei ch = static_cast<AeroGLsizei>(std::min<AeroGLint>(sy1 - sy0, static_cast<AeroGLint>(dstSlot->desc.height)));
                if (cw > 0 && ch > 0) {
                    gl_.CopyTexSubImage2D(kGlTexture2D, 0, 0, 0, sx0, sy0, cw, ch);
                }
                gl_.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, 0u, 0);
            }
        }

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
            stateRestoreCount_ += 1u;
        }
    }

    void DrawBatch(const NativeCommandContext&, const RenderBatchCommand& cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || cmd.vertexCount == 0u || (!cmd.isTriangleList && cmd.indexCount == 0u)) {
            return;
        }
        if (cmd.isTriangleList && !gl_.DrawArrays) {
            return;
        }
        if (!cmd.isTriangleList && !cmd.isIndexedDynamicMesh) {
            const std::size_t requiredQuads = (static_cast<std::size_t>(cmd.indexCount) + 5u) / 6u;
            if (!EnsureQuadIndexCapacityLocked(std::max<std::size_t>(requiredQuads, (cmd.vertexCount + 3u) / 4u))) {
                return;
            }
        }

        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, false) : SavedGlState{};

        gl_.Disable(kGlDepthTest);
        gl_.Disable(kGlCullFace);
        gl_.Enable(kGlBlend);
        ApplyGlBlendModeLocked(cmd.blendMode);

        const bool useStencil = (cmd.stencilMode != StencilBatchMode::None) && gl_.HasStencilSupport();
        if (useStencil) {
            constexpr AeroGLuint kWindMask = 0x1Fu;
            const AeroGLuint clipMask = static_cast<AeroGLuint>(cmd.stencilClipMask & 0xE0u);
            gl_.Enable(kGlStencilTest);
            switch (cmd.stencilMode) {
                case StencilBatchMode::FillNonZero:
                    gl_.ColorMask(0u, 0u, 0u, 0u);
                    if (clipMask != 0u) {
                        gl_.StencilFuncSeparate(kGlFrontAndBack, kGlEqual, static_cast<AeroGLint>(clipMask), clipMask);
                    } else {
                        gl_.StencilFuncSeparate(kGlFrontAndBack, kGlAlways, 0, 0x00u);
                    }
                    gl_.StencilMaskSeparate(kGlFrontAndBack, kWindMask);
                    gl_.StencilOpSeparate(kGlFront, kGlKeep, kGlKeep, kGlIncrWrap);
                    gl_.StencilOpSeparate(kGlBack, kGlKeep, kGlKeep, kGlDecrWrap);
                    break;
                case StencilBatchMode::FillEvenOdd:
                    gl_.ColorMask(0u, 0u, 0u, 0u);
                    if (clipMask != 0u) {
                        gl_.StencilFuncSeparate(kGlFrontAndBack, kGlEqual, static_cast<AeroGLint>(clipMask), clipMask);
                    } else {
                        gl_.StencilFuncSeparate(kGlFrontAndBack, kGlAlways, 0, 0x00u);
                    }
                    gl_.StencilMaskSeparate(kGlFrontAndBack, 0x01u);
                    gl_.StencilOpSeparate(kGlFrontAndBack, kGlKeep, kGlKeep, kGlInvert);
                    break;
                case StencilBatchMode::CoverAndZeroWinding:
                    gl_.ColorMask(1u, 1u, 1u, 1u);
                    gl_.StencilFuncSeparate(kGlFrontAndBack, kGlNotequal, 0, kWindMask);
                    gl_.StencilMaskSeparate(kGlFrontAndBack, kWindMask);
                    gl_.StencilOpSeparate(kGlFrontAndBack, kGlKeep, kGlKeep, kGlZero);
                    break;
                case StencilBatchMode::PromoteWindingToClip:
                    gl_.ColorMask(0u, 0u, 0u, 0u);
                    gl_.StencilFuncSeparate(kGlFrontAndBack, kGlNotequal, static_cast<AeroGLint>(clipMask), kWindMask);
                    gl_.StencilMaskSeparate(kGlFrontAndBack, clipMask | kWindMask);
                    gl_.StencilOpSeparate(kGlFrontAndBack, kGlKeep, kGlKeep, kGlReplace);
                    break;
                case StencilBatchMode::ClearClipBit:
                    gl_.ColorMask(0u, 0u, 0u, 0u);
                    gl_.StencilFuncSeparate(kGlFrontAndBack, kGlAlways, 0, 0x00u);
                    gl_.StencilMaskSeparate(kGlFrontAndBack, clipMask);
                    gl_.StencilOpSeparate(kGlFrontAndBack, kGlZero, kGlZero, kGlZero);
                    break;
                case StencilBatchMode::TestClipOnly:
                    gl_.ColorMask(1u, 1u, 1u, 1u);
                    gl_.StencilFuncSeparate(kGlFrontAndBack, kGlEqual, static_cast<AeroGLint>(clipMask), clipMask);
                    gl_.StencilMaskSeparate(kGlFrontAndBack, 0x00u);
                    gl_.StencilOpSeparate(kGlFrontAndBack, kGlKeep, kGlKeep, kGlKeep);
                    break;
                case StencilBatchMode::None:
                default:
                    break;
            }
        } else if (gl_.HasStencilSupport()) {
            gl_.Disable(kGlStencilTest);
            gl_.ColorMask(1u, 1u, 1u, 1u);
        }

        const std::uint32_t vpW = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportWidth)));
        const std::uint32_t vpH = static_cast<std::uint32_t>(std::max(1.0f, std::round(cmd.viewportHeight)));
        gl_.Viewport(0, 0, static_cast<AeroGLsizei>(vpW), static_cast<AeroGLsizei>(vpH));

        if (cmd.scissorActive) {
            const AeroGLint sx = static_cast<AeroGLint>(cmd.scissorRect.x);
            const AeroGLint sy = static_cast<AeroGLint>(vpH) -
                static_cast<AeroGLint>(cmd.scissorRect.y + cmd.scissorRect.height);
            gl_.Enable(kGlScissorTest);
            gl_.Scissor(
                sx,
                std::max<AeroGLint>(0, sy),
                static_cast<AeroGLsizei>(cmd.scissorRect.width),
                static_cast<AeroGLsizei>(cmd.scissorRect.height));
        } else {
            gl_.Disable(kGlScissorTest);
        }

        BindBatchVertexAttributesLocked(
            cmd.vertexByteOffset,
            cmd.hasPerspective3D,
            cmd.clipWFloatOffset,
            cmd.isIndexedDynamicMesh ? dynIdxRingEbos_[activeSlot_] : quadEbo_);

        const float dpiScale = std::clamp(
            (std::isfinite(cmd.dpiScale) && cmd.dpiScale > 0.0f) ? cmd.dpiScale : 1.0f,
            0.25f,
            8.0f);
        const float logicalVpW = std::max(1.0f, cmd.viewportWidth / dpiScale);
        const float logicalVpH = std::max(1.0f, cmd.viewportHeight / dpiScale);
        const AeroGLuint globalFlagsVal = isWebGl2_ ? 2u : 0u;

        bool validDraw = true;
        if (cmd.pipeline == RenderPipelineKind::UberUi) {
            gl_.UseProgram(uberProg_);
            if (uUberViewportSize_ >= 0) {
                gl_.Uniform2f(uUberViewportSize_, logicalVpW, logicalVpH);
            }
            if (uUberQuadHalfExtent_ >= 0) {
                gl_.Uniform2f(uUberQuadHalfExtent_, 0.0f, 0.0f);
            }
            if (uUberOutputEncoding_ >= 0 && gl_.Uniform1ui) {
                gl_.Uniform1ui(uUberOutputEncoding_, static_cast<AeroGLuint>(cmd.outputEncoding));
            }
            if (uUberPaperWhiteNits_ >= 0 && gl_.Uniform1f) {
                gl_.Uniform1f(uUberPaperWhiteNits_, cmd.paperWhiteNits);
            }
            if (uUberGlobalFlags_ >= 0 && gl_.Uniform1ui) {
                gl_.Uniform1ui(uUberGlobalFlags_, globalFlagsVal);
            }
            const AeroGLuint atlasGl = ResolveTextureGlIdLocked(cmd.uiAtlasTex);
            const AeroGLuint imgGl = ResolveTextureGlIdLocked(cmd.imageTex);
            gl_.ActiveTexture(kGlTexture0);
            gl_.BindTexture(kGlTexture2D, atlasGl);
            if (uUberAtlasSampler_ >= 0) {
                gl_.Uniform1i(uUberAtlasSampler_, 0);
            }
            gl_.ActiveTexture(kGlTexture1);
            gl_.BindTexture(kGlTexture2D, imgGl);
            if (uUberImageSampler_ >= 0) {
                gl_.Uniform1i(uUberImageSampler_, 1);
            }
        } else if (cmd.pipeline == RenderPipelineKind::EffectPostProcess) {
            gl_.UseProgram(effectProg_);
            if (uEffectViewportSize_ >= 0) {
                gl_.Uniform2f(uEffectViewportSize_, static_cast<float>(vpW), static_cast<float>(vpH));
            }
            const AeroGLuint srcGl = ResolveTextureGlIdLocked(cmd.imageTex);
            const AeroGLuint origGl = ResolveTextureGlIdLocked(cmd.auxTex);
            gl_.ActiveTexture(kGlTexture0);
            gl_.BindTexture(kGlTexture2D, srcGl);
            if (uEffectSrcTex_ >= 0) {
                gl_.Uniform1i(uEffectSrcTex_, 0);
            }
            gl_.ActiveTexture(kGlTexture1);
            gl_.BindTexture(kGlTexture2D, origGl);
            if (uEffectOrigTex_ >= 0) {
                gl_.Uniform1i(uEffectOrigTex_, 1);
            }
            const EffectUniformParams& ep = cmd.effectParams;
            if (uEffectMode_ >= 0) {
                gl_.Uniform1i(uEffectMode_, static_cast<AeroGLint>(ep.passMode));
            }
            if (uEffectTexelSize_ >= 0) {
                gl_.Uniform2f(uEffectTexelSize_, ep.texelSizeX, ep.texelSizeY);
            }
            if (uEffectParams_ >= 0) {
                gl_.Uniform2f(uEffectParams_, ep.paramX, ep.paramY);
            }
            if (uEffectShadowOffset_ >= 0) {
                gl_.Uniform2f(uEffectShadowOffset_, ep.shadowOffsetU, ep.shadowOffsetV);
            }
            if (uEffectUvMin_ >= 0) {
                gl_.Uniform2f(uEffectUvMin_, ep.uvMinX, ep.uvMinY);
            }
            if (uEffectUvMax_ >= 0) {
                gl_.Uniform2f(uEffectUvMax_, ep.uvMaxX, ep.uvMaxY);
            }
            if (gl_.Uniform4f) {
                if (uEffectMaskMatRow0_ >= 0) {
                    gl_.Uniform4f(uEffectMaskMatRow0_, ep.maskMatRow0[0], ep.maskMatRow0[1], ep.maskMatRow0[2], ep.maskMatRow0[3]);
                }
                if (uEffectMaskMatRow1_ >= 0) {
                    gl_.Uniform4f(uEffectMaskMatRow1_, ep.maskMatRow1[0], ep.maskMatRow1[1], ep.maskMatRow1[2], ep.maskMatRow1[3]);
                }
                if (uEffectMaskSizeGrad_ >= 0) {
                    gl_.Uniform4f(uEffectMaskSizeGrad_, ep.maskSizeGrad[0], ep.maskSizeGrad[1], ep.maskSizeGrad[2], ep.maskSizeGrad[3]);
                }
                if (uEffectMaskGradPts_ >= 0) {
                    gl_.Uniform4f(uEffectMaskGradPts_, ep.maskGradPts[0], ep.maskGradPts[1], ep.maskGradPts[2], ep.maskGradPts[3]);
                }
                if (uEffectMaskStopOffsets_ >= 0) {
                    gl_.Uniform4f(uEffectMaskStopOffsets_, ep.maskStopOffsets[0], ep.maskStopOffsets[1], ep.maskStopOffsets[2], ep.maskStopOffsets[3]);
                }
                if (uEffectMaskStopAlphas_ >= 0) {
                    gl_.Uniform4f(uEffectMaskStopAlphas_, ep.maskStopAlphas[0], ep.maskStopAlphas[1], ep.maskStopAlphas[2], ep.maskStopAlphas[3]);
                }
            }
            if (uEffectMaskStopCount_ >= 0) {
                gl_.Uniform1i(uEffectMaskStopCount_, ep.maskStopCount);
            }
        } else {
            const CustomShaderSlot* cs = FindCustomShaderLocked(cmd.customShader);
            if (!cs || cs->programId == 0u) {
                validDraw = false;
            } else {
                gl_.UseProgram(cs->programId);
                if (cs->uViewportSize >= 0) {
                    gl_.Uniform2f(cs->uViewportSize, logicalVpW, logicalVpH);
                }
                if (cs->uOutputEncoding >= 0 && gl_.Uniform1ui) {
                    gl_.Uniform1ui(cs->uOutputEncoding, static_cast<AeroGLuint>(cmd.outputEncoding));
                }
                if (cs->uPaperWhiteNits >= 0 && gl_.Uniform1f) {
                    gl_.Uniform1f(cs->uPaperWhiteNits, cmd.paperWhiteNits);
                }
                if (cs->uGlobalFlags >= 0 && gl_.Uniform1ui) {
                    gl_.Uniform1ui(cs->uGlobalFlags, globalFlagsVal);
                }

                const AeroGLuint t0Gl = ResolveTextureGlIdLocked(cmd.imageTex);
                const AeroGLuint t1Gl = ResolveTextureGlIdLocked(cmd.auxTex);
                gl_.ActiveTexture(kGlTexture1);
                gl_.BindTexture(kGlTexture2D, t0Gl);
                if (cs->uCustomTex0 >= 0) {
                    gl_.Uniform1i(cs->uCustomTex0, 1);
                }
                gl_.ActiveTexture(kGlTexture2);
                gl_.BindTexture(kGlTexture2D, t1Gl);
                if (cs->uCustomTex1 >= 0) {
                    gl_.Uniform1i(cs->uCustomTex1, 2);
                }
                for (std::size_t sIdx = 0u; sIdx < cs->samplerUniforms.size() && sIdx < 2u; ++sIdx) {
                    if (cs->samplerUniforms[sIdx] >= 0) {
                        gl_.Uniform1i(cs->samplerUniforms[sIdx], static_cast<AeroGLint>(1u + sIdx));
                    }
                }
                UploadCustomUserParamsLocked(*cs, cmd);
            }
        }

        if (validDraw) {
            if (cmd.isIndexedDynamicMesh) {
                gl_.DrawElements(
                    kGlTriangles,
                    static_cast<AeroGLsizei>(cmd.indexCount),
                    kGlUnsignedShort,
                    reinterpret_cast<const void*>(cmd.dynamicIndexOffset * sizeof(std::uint16_t)));
            } else if (cmd.isTriangleList) {
                gl_.DrawArrays(kGlTriangles, 0, static_cast<AeroGLsizei>(cmd.vertexCount));
            } else {
                gl_.DrawElements(
                    kGlTriangles,
                    static_cast<AeroGLsizei>(cmd.indexCount),
                    kGlUnsignedInt,
                    nullptr);
            }
            drawBatchCount_ += 1u;
        }

        if (useStencil && !saveAndRestoreState_) {
            gl_.Disable(kGlStencilTest);
            gl_.ColorMask(1u, 1u, 1u, 1u);
            gl_.StencilMaskSeparate(kGlFrontAndBack, 0xFFu);
        }

        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
            stateRestoreCount_ += 1u;
        }
    }

    void SetSaveAndRestoreState(bool enabled) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        saveAndRestoreState_ = enabled;
    }

    [[nodiscard]] bool SaveAndRestoreState() const noexcept {
        return saveAndRestoreState_;
    }

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ || !gl_.ReadPixels || width == 0u || height == 0u) {
            return false;
        }
        AeroGLuint fboId = 0u;
        if (rt.IsValid()) {
            const RenderTargetSlot* slot = FindRenderTargetLocked(rt);
            if (!slot) {
                return false;
            }
            fboId = slot->fboId;
        }
        const SavedGlState saved = saveAndRestoreState_ ? CaptureGlState(gl_, true) : SavedGlState{};
        if (gl_.BindFramebuffer) {
            gl_.BindFramebuffer(kGlFramebuffer, fboId);
        }
        const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
        std::vector<std::uint8_t> bottomUp(rowBytes * height, 0u);
        gl_.PixelStorei(kGlPackAlignment, 1);
        gl_.ReadPixels(
            0,
            0,
            static_cast<AeroGLsizei>(width),
            static_cast<AeroGLsizei>(height),
            kGlRgba,
            kGlUnsignedByte,
            bottomUp.data());
        if (saveAndRestoreState_) {
            RestoreGlState(gl_, saved);
        }
        outRgba8.resize(rowBytes * height);
        for (std::uint32_t y = 0u; y < height; ++y) {
            const std::uint32_t srcY = height - 1u - y;
            std::memcpy(
                outRgba8.data() + static_cast<std::size_t>(y) * rowBytes,
                bottomUp.data() + static_cast<std::size_t>(srcY) * rowBytes,
                rowBytes);
        }
        return true;
    }

    [[nodiscard]] AeroGLuint UberProgramHandle() const noexcept { return uberProg_; }
    [[nodiscard]] AeroGLuint EffectProgramHandle() const noexcept { return effectProg_; }
    [[nodiscard]] AeroGLuint PlasmaProgramHandle() const noexcept { return plasmaProg_; }
    [[nodiscard]] AeroGLuint VaoHandle() const noexcept { return vao_; }
    [[nodiscard]] AeroGLuint RingVboHandle(std::uint32_t slotIndex) const noexcept {
        return slotIndex < kFrameSlotCount ? ringVbos_[slotIndex] : 0u;
    }
    [[nodiscard]] AeroGLuint ClipWRingVboHandle(std::uint32_t slotIndex) const noexcept {
        return slotIndex < kFrameSlotCount ? clipWRingVbos_[slotIndex] : 0u;
    }
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept { return activeSlot_; }
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept { return drawBatchCount_; }
    [[nodiscard]] std::size_t StateRestoreCount() const noexcept { return stateRestoreCount_; }

private:
    struct RingSlotState {
        std::vector<std::uint8_t> vertexStaging;
        std::vector<float> clipWStaging;
        std::vector<std::uint16_t> dynIdxStaging;
        std::size_t ringVboBytes = 0u;
        std::size_t clipWRingVboBytes = 0u;
        std::size_t dynIdxRingEboBytes = 0u;
        std::size_t vertexCursorBytes = 0u;
        std::size_t clipWCursorFloats = 0u;
        std::size_t dynIdxCursorCount = 0u;
        std::size_t pendingVertMapOffset = 0u;
        std::size_t pendingVertMapBytes = 0u;
        std::size_t pendingClipWMapOffset = 0u;
        std::size_t pendingClipWMapFloats = 0u;
        std::size_t pendingDynIdxMapOffset = 0u;
        std::size_t pendingDynIdxMapCount = 0u;
        bool vertexMapped = false;
        bool clipWMapped = false;
        bool dynIdxMapped = false;
    };

    struct TextureSlot {
        bool alive = false;
        bool isExternal = false;
        std::uint32_t generation = 1u;
        AeroGLuint glId = 0u;
        TextureDesc desc{};
    };

    struct RenderTargetSlot {
        bool alive = false;
        bool isExternalBackbuffer = false;
        std::uint32_t generation = 1u;
        AeroGLuint fboId = 0u;
        AeroGLuint stencilRboId = 0u;
        TextureHandle colorTexture{};
        RenderTargetDesc desc{};
    };

    enum class UserUniformKind : std::uint8_t {
        Float1 = 0,
        Float2 = 1,
        Float3 = 2,
        Float4 = 3,
        Int1 = 4,
        Uint1 = 5,
    };

    struct UserUniformBinding {
        AeroGLint location = -1;
        UserUniformKind kind = UserUniformKind::Float4;
        std::size_t byteOffset = 0u;
        std::uint32_t arrayCount = 1u;
    };

    struct CustomShaderSlot {
        bool alive = false;
        std::uint32_t generation = 1u;
        AeroGLuint programId = 0u;
        CustomShaderPackage pkg{};
        AeroGLint uViewportSize = -1;
        AeroGLint uOutputEncoding = -1;
        AeroGLint uPaperWhiteNits = -1;
        AeroGLint uGlobalFlags = -1;
        AeroGLint uCustomTex0 = -1;
        AeroGLint uCustomTex1 = -1;
        AeroGLint uScaleTimeSeed = -1;
        AeroGLint uBaseColorRgba = -1;
        AeroGLint uViewportAndMode = -1;
        AeroGLint uPlasmaUvXform = -1;
        AeroGLint uUserParamsArray = -1;
        std::vector<UserUniformBinding> userUniforms;
        std::vector<AeroGLint> samplerUniforms;
    };

    void ShutdownLocked() noexcept {
        offscreenPassStack_.clear();
        if (gl_.IsComplete()) {
            for (const TextureSlot& t : textures_) {
                if (t.alive && !t.isExternal && t.glId != 0u && gl_.DeleteTextures) {
                    gl_.DeleteTextures(1, &t.glId);
                }
            }
            for (const RenderTargetSlot& rt : renderTargets_) {
                if (rt.alive && !rt.isExternalBackbuffer && rt.fboId != 0u && gl_.DeleteFramebuffers) {
                    gl_.DeleteFramebuffers(1, &rt.fboId);
                }
                if (rt.alive && !rt.isExternalBackbuffer && rt.stencilRboId != 0u && gl_.DeleteRenderbuffers) {
                    gl_.DeleteRenderbuffers(1, &rt.stencilRboId);
                }
            }
            for (const CustomShaderSlot& cs : customShaders_) {
                if (cs.alive && cs.programId != 0u && gl_.DeleteProgram) {
                    gl_.DeleteProgram(cs.programId);
                }
            }
            if (copyReadFbo_ != 0u && gl_.DeleteFramebuffers) {
                gl_.DeleteFramebuffers(1, &copyReadFbo_);
            }
            if (fallbackWhiteTex_ != 0u) {
                gl_.DeleteTextures(1, &fallbackWhiteTex_);
            }
            for (AeroGLuint& b : ringVbos_) {
                if (b != 0u) {
                    gl_.DeleteBuffers(1, &b);
                    b = 0u;
                }
            }
            for (AeroGLuint& b : clipWRingVbos_) {
                if (b != 0u) {
                    gl_.DeleteBuffers(1, &b);
                    b = 0u;
                }
            }
            for (AeroGLuint& b : dynIdxRingEbos_) {
                if (b != 0u) {
                    gl_.DeleteBuffers(1, &b);
                    b = 0u;
                }
            }
            if (quadEbo_ != 0u) {
                gl_.DeleteBuffers(1, &quadEbo_);
            }
            if (vao_ != 0u) {
                gl_.DeleteVertexArrays(1, &vao_);
            }
            if (uberProg_ != 0u) gl_.DeleteProgram(uberProg_);
            if (effectProg_ != 0u) gl_.DeleteProgram(effectProg_);
            if (plasmaProg_ != 0u) gl_.DeleteProgram(plasmaProg_);
        }
        textures_.clear();
        renderTargets_.clear();
        customShaders_.clear();
        copyReadFbo_ = 0u;
        fallbackWhiteTex_ = 0u;
        quadEbo_ = 0u;
        quadCapacity_ = 0u;
        vao_ = 0u;
        uberProg_ = 0u;
        effectProg_ = 0u;
        plasmaProg_ = 0u;
        initialized_ = false;
        UnloadDynamicGlLibraryHandles(ownedGlLib_, ownedEglLib_, ownedGlesLib_);
        if (!hasCustomFunctions_) {
            gl_ = GlFunctionTable{};
        }
    }

    bool CompileProgramLocked(
        std::string_view vsSrc,
        std::string_view psSrc,
        const char* label,
        AeroGLuint& outProgram) {
        outProgram = 0u;
        auto compileStage = [&](AeroGLenum stage, std::string_view src, const char* suffix, AeroGLuint& outSh) -> bool {
            const AeroGLuint sh = gl_.CreateShader(stage);
            if (sh == 0u) {
                diagnostics_ = std::string(label) + suffix + ": glCreateShader returned 0.";
                return false;
            }
            const AeroGLchar* ptr = src.data();
            const auto len = static_cast<AeroGLint>(src.size());
            gl_.ShaderSource(sh, 1, &ptr, &len);
            gl_.CompileShader(sh);
            AeroGLint ok = 0;
            gl_.GetShaderiv(sh, kGlCompileStatus, &ok);
            if (ok == 0) {
                AeroGLint logLen = 0;
                gl_.GetShaderiv(sh, kGlInfoLogLength, &logLen);
                std::string log(static_cast<std::size_t>(std::max<AeroGLint>(logLen, 256)), '\0');
                AeroGLsizei written = 0;
                gl_.GetShaderInfoLog(sh, static_cast<AeroGLsizei>(log.size()), &written, log.data());
                log.resize(static_cast<std::size_t>(std::max<AeroGLsizei>(0, written)));
                diagnostics_ = std::string(label) + suffix + " compile error: " + log;
                gl_.DeleteShader(sh);
                return false;
            }
            outSh = sh;
            return true;
        };

        AeroGLuint vs = 0u;
        if (!compileStage(kGlVertexShader, vsSrc, ".VS", vs)) {
            return false;
        }
        AeroGLuint fs = 0u;
        if (!compileStage(kGlFragmentShader, psSrc, ".PS", fs)) {
            gl_.DeleteShader(vs);
            return false;
        }
        const AeroGLuint prog = gl_.CreateProgram();
        if (prog == 0u) {
            gl_.DeleteShader(vs);
            gl_.DeleteShader(fs);
            diagnostics_ = std::string(label) + ": glCreateProgram returned 0.";
            return false;
        }
        gl_.AttachShader(prog, vs);
        gl_.AttachShader(prog, fs);
        gl_.LinkProgram(prog);
        gl_.DeleteShader(vs);
        gl_.DeleteShader(fs);

        AeroGLint linked = 0;
        gl_.GetProgramiv(prog, kGlLinkStatus, &linked);
        if (linked == 0) {
            AeroGLint logLen = 0;
            gl_.GetProgramiv(prog, kGlInfoLogLength, &logLen);
            std::string log(static_cast<std::size_t>(std::max<AeroGLint>(logLen, 256)), '\0');
            AeroGLsizei written = 0;
            gl_.GetProgramInfoLog(prog, static_cast<AeroGLsizei>(log.size()), &written, log.data());
            log.resize(static_cast<std::size_t>(std::max<AeroGLsizei>(0, written)));
            diagnostics_ = std::string(label) + " link error: " + log;
            gl_.DeleteProgram(prog);
            return false;
        }
        outProgram = prog;
        return true;
    }

    bool EnsureQuadIndexCapacityLocked(std::size_t requiredQuads) {
        if (requiredQuads <= quadCapacity_ && quadEbo_ != 0u) {
            return true;
        }
        std::size_t nextCap = std::max<std::size_t>(64u, quadCapacity_);
        while (nextCap < requiredQuads) {
            nextCap *= 2u;
        }
        std::vector<std::uint32_t> indices;
        BuildStaticQuadIndexBuffer(nextCap, indices);
        if (quadEbo_ == 0u) {
            gl_.GenBuffers(1, &quadEbo_);
            if (quadEbo_ == 0u) {
                return false;
            }
        }
        gl_.BindVertexArray(vao_);
        gl_.BindBuffer(kGlElementArrayBuffer, quadEbo_);
        gl_.BufferData(
            kGlElementArrayBuffer,
            static_cast<AeroGLsizeiptr>(indices.size() * sizeof(std::uint32_t)),
            indices.data(),
            kGlStaticDraw);
        quadCapacity_ = nextCap;
        return true;
    }

    void BindBatchVertexAttributesLocked(
        std::size_t vertexByteOffset,
        bool hasPerspective3D,
        std::size_t clipWFloatOffset,
        AeroGLuint eboToBind = 0u) noexcept {
        gl_.BindVertexArray(vao_);
        gl_.BindBuffer(kGlArrayBuffer, ringVbos_[activeSlot_]);
        gl_.BindBuffer(kGlElementArrayBuffer, (eboToBind != 0u) ? eboToBind : quadEbo_);

        constexpr auto kStride = static_cast<AeroGLsizei>(kVertexStrideBytes);
        gl_.EnableVertexAttribArray(0u);
        gl_.VertexAttribPointer(0u, 2, kGlFloat, 0u, kStride, reinterpret_cast<const void*>(vertexByteOffset + 0u));
        gl_.EnableVertexAttribArray(1u);
        gl_.VertexAttribPointer(1u, 2, kGlFloat, 0u, kStride, reinterpret_cast<const void*>(vertexByteOffset + 8u));
        gl_.EnableVertexAttribArray(2u);
        gl_.VertexAttribIPointer(2u, 1, kGlUnsignedInt, kStride, reinterpret_cast<const void*>(vertexByteOffset + 16u));
        gl_.EnableVertexAttribArray(3u);
        gl_.VertexAttribIPointer(3u, 1, kGlUnsignedInt, kStride, reinterpret_cast<const void*>(vertexByteOffset + 20u));

        if (hasPerspective3D && clipWRingVbos_[activeSlot_] != 0u) {
            gl_.BindBuffer(kGlArrayBuffer, clipWRingVbos_[activeSlot_]);
            gl_.EnableVertexAttribArray(4u);
            gl_.VertexAttribPointer(
                4u,
                1,
                kGlFloat,
                0u,
                static_cast<AeroGLsizei>(sizeof(float)),
                reinterpret_cast<const void*>(clipWFloatOffset * sizeof(float)));
            gl_.BindBuffer(kGlArrayBuffer, ringVbos_[activeSlot_]);
        } else if (gl_.DisableVertexAttribArray && gl_.VertexAttrib1f) {
            gl_.DisableVertexAttribArray(4u);
            gl_.VertexAttrib1f(4u, 1.0f);
        }
    }

    void ApplyGlBlendModeLocked(BlendingMode mode) noexcept {
        if (gl_.BlendEquationSeparate) {
            gl_.BlendEquationSeparate(kGlFuncAdd, kGlFuncAdd);
        }
        switch (mode) {
            case BlendingMode::Additive:
                gl_.BlendFuncSeparate(kGlOne, kGlOne, kGlOne, kGlOne);
                break;
            case BlendingMode::Multiply:
                gl_.BlendFuncSeparate(kGlDstColor, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
                break;
            case BlendingMode::Screen:
                gl_.BlendFuncSeparate(kGlOne, kGlOneMinusSrcColor, kGlOne, kGlOneMinusSrcAlpha);
                break;
            case BlendingMode::Normal:
            default:
                gl_.BlendFuncSeparate(kGlOne, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
                break;
        }
    }

    void UploadFullTextureLocked(
        TextureFormat fmt,
        std::uint32_t width,
        std::uint32_t height,
        const void* initialData) {
        const AeroGLsizei w = static_cast<AeroGLsizei>(width);
        const AeroGLsizei h = static_cast<AeroGLsizei>(height);
        switch (fmt) {
            case TextureFormat::R8_UNORM: {
                if (isWebGl2_) {
                    const void* uploadPtr = nullptr;
                    if (initialData != nullptr) {
                        const auto* src = static_cast<const std::uint8_t*>(initialData);
                        const std::size_t pxCount = static_cast<std::size_t>(width) * height;
                        uploadScratch_.resize(pxCount * 4u);
                        std::uint8_t* dst = uploadScratch_.data();
                        for (std::size_t i = 0u; i < pxCount; ++i) {
                            const std::uint8_t v = src[i];
                            dst[i * 4u + 0u] = 255u;
                            dst[i * 4u + 1u] = 255u;
                            dst[i * 4u + 2u] = 255u;
                            dst[i * 4u + 3u] = v;
                        }
                        uploadPtr = dst;
                    }
                    gl_.TexImage2D(
                        kGlTexture2D,
                        0,
                        static_cast<AeroGLint>(kGlRgba8),
                        w,
                        h,
                        0,
                        kGlRgba,
                        kGlUnsignedByte,
                        uploadPtr);
                } else {
                    gl_.TexImage2D(
                        kGlTexture2D,
                        0,
                        static_cast<AeroGLint>(kGlR8),
                        w,
                        h,
                        0,
                        kGlRed,
                        kGlUnsignedByte,
                        initialData);
                }
                break;
            }
            case TextureFormat::BGRA8_UNORM:
            case TextureFormat::BGRA8_SRGB: {
                const AeroGLint internalFmt = static_cast<AeroGLint>(
                    (fmt == TextureFormat::BGRA8_SRGB) ? kGlSrgb8Alpha8 : kGlRgba8);
                if (isWebGl2_) {
                    std::vector<std::uint8_t> swizzled;
                    if (initialData != nullptr) {
                        const auto* src = static_cast<const std::uint8_t*>(initialData);
                        const std::size_t pxCount = static_cast<std::size_t>(width) * height;
                        swizzled.resize(pxCount * 4u);
                        for (std::size_t i = 0u; i < pxCount; ++i) {
                            swizzled[i * 4u + 0u] = src[i * 4u + 2u];
                            swizzled[i * 4u + 1u] = src[i * 4u + 1u];
                            swizzled[i * 4u + 2u] = src[i * 4u + 0u];
                            swizzled[i * 4u + 3u] = src[i * 4u + 3u];
                        }
                    }
                    gl_.TexImage2D(
                        kGlTexture2D,
                        0,
                        internalFmt,
                        w,
                        h,
                        0,
                        kGlRgba,
                        kGlUnsignedByte,
                        initialData ? swizzled.data() : nullptr);
                } else {
                    gl_.TexImage2D(
                        kGlTexture2D,
                        0,
                        internalFmt,
                        w,
                        h,
                        0,
                        kGlBgra,
                        kGlUnsignedByte,
                        initialData);
                }
                break;
            }
            case TextureFormat::RGBA16F: {
                gl_.TexImage2D(
                    kGlTexture2D,
                    0,
                    static_cast<AeroGLint>(kGlRgba16f),
                    w,
                    h,
                    0,
                    kGlRgba,
                    kGlHalfFloat,
                    initialData);
                break;
            }
            case TextureFormat::RGB10A2_UNORM: {
                gl_.TexImage2D(
                    kGlTexture2D,
                    0,
                    static_cast<AeroGLint>(kGlRgb10A2),
                    w,
                    h,
                    0,
                    kGlRgba,
                    kGlUnsignedInt2101010Rev,
                    initialData);
                break;
            }
            case TextureFormat::BC7_UNORM:
            case TextureFormat::BC7_SRGB: {
                const AeroGLenum cmpFmt = (fmt == TextureFormat::BC7_SRGB) ? 0x8E8Du : kGlCompressedRgbaBptcUnorm;
                const std::size_t bx = (static_cast<std::size_t>(width) + 3u) / 4u;
                const std::size_t by = (static_cast<std::size_t>(height) + 3u) / 4u;
                const auto imgBytes = static_cast<AeroGLsizei>(bx * by * 16u);
                if (gl_.CompressedTexImage2D) {
                    gl_.CompressedTexImage2D(kGlTexture2D, 0, cmpFmt, w, h, 0, imgBytes, initialData);
                }
                break;
            }
            case TextureFormat::RGBA8_SRGB: {
                gl_.TexImage2D(
                    kGlTexture2D,
                    0,
                    static_cast<AeroGLint>(kGlSrgb8Alpha8),
                    w,
                    h,
                    0,
                    kGlRgba,
                    kGlUnsignedByte,
                    initialData);
                break;
            }
            case TextureFormat::RGBA8_UNORM:
            default: {
                gl_.TexImage2D(
                    kGlTexture2D,
                    0,
                    static_cast<AeroGLint>(kGlRgba8),
                    w,
                    h,
                    0,
                    kGlRgba,
                    kGlUnsignedByte,
                    initialData);
                break;
            }
        }
    }

    void UploadSubTextureLocked(
        TextureFormat fmt,
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t w,
        std::uint32_t h,
        const void* data,
        std::uint32_t rowPitch) {
        const std::uint32_t bpp = TextureFormatBytesPerPixelOrBlock(fmt);
        const std::size_t srcPitch = (rowPitch > 0u) ? rowPitch : (static_cast<std::size_t>(w) * bpp);
        const auto* src = static_cast<const std::uint8_t*>(data);

        if (fmt == TextureFormat::R8_UNORM && isWebGl2_) {
            uploadScratch_.resize(static_cast<std::size_t>(w) * h * 4u);
            std::uint8_t* dstBase = uploadScratch_.data();
            for (std::uint32_t row = 0u; row < h; ++row) {
                const std::uint8_t* srcRow = src + static_cast<std::size_t>(row) * srcPitch;
                std::uint8_t* dstRow = dstBase + static_cast<std::size_t>(row) * w * 4u;
                for (std::uint32_t col = 0u; col < w; ++col) {
                    const std::uint8_t v = srcRow[col];
                    dstRow[col * 4u + 0u] = 255u;
                    dstRow[col * 4u + 1u] = 255u;
                    dstRow[col * 4u + 2u] = 255u;
                    dstRow[col * 4u + 3u] = v;
                }
            }
            gl_.TexSubImage2D(
                kGlTexture2D,
                0,
                static_cast<AeroGLint>(x),
                static_cast<AeroGLint>(y),
                static_cast<AeroGLsizei>(w),
                static_cast<AeroGLsizei>(h),
                kGlRgba,
                kGlUnsignedByte,
                dstBase);
            return;
        }

        if ((fmt == TextureFormat::BGRA8_UNORM || fmt == TextureFormat::BGRA8_SRGB) && isWebGl2_) {
            uploadScratch_.resize(static_cast<std::size_t>(w) * h * 4u);
            std::uint8_t* dstBase = uploadScratch_.data();
            for (std::uint32_t row = 0u; row < h; ++row) {
                const std::uint8_t* srcRow = src + static_cast<std::size_t>(row) * srcPitch;
                std::uint8_t* dstRow = dstBase + static_cast<std::size_t>(row) * w * 4u;
                for (std::uint32_t col = 0u; col < w; ++col) {
                    dstRow[col * 4u + 0u] = srcRow[col * 4u + 2u];
                    dstRow[col * 4u + 1u] = srcRow[col * 4u + 1u];
                    dstRow[col * 4u + 2u] = srcRow[col * 4u + 0u];
                    dstRow[col * 4u + 3u] = srcRow[col * 4u + 3u];
                }
            }
            gl_.TexSubImage2D(
                kGlTexture2D,
                0,
                static_cast<AeroGLint>(x),
                static_cast<AeroGLint>(y),
                static_cast<AeroGLsizei>(w),
                static_cast<AeroGLsizei>(h),
                kGlRgba,
                kGlUnsignedByte,
                dstBase);
            return;
        }

        std::vector<std::uint8_t> tightBuf;
        const void* uploadPtr = data;
        const std::size_t tightRowBytes = static_cast<std::size_t>(w) * bpp;
        if (srcPitch != tightRowBytes) {
            tightBuf.resize(tightRowBytes * h);
            for (std::uint32_t row = 0u; row < h; ++row) {
                std::memcpy(
                    tightBuf.data() + static_cast<std::size_t>(row) * tightRowBytes,
                    src + static_cast<std::size_t>(row) * srcPitch,
                    tightRowBytes);
            }
            uploadPtr = tightBuf.data();
        }

        AeroGLenum glFmt = kGlRgba;
        AeroGLenum glType = kGlUnsignedByte;
        if (fmt == TextureFormat::R8_UNORM) {
            glFmt = kGlRed;
        } else if (fmt == TextureFormat::BGRA8_UNORM || fmt == TextureFormat::BGRA8_SRGB) {
            glFmt = kGlBgra;
        } else if (fmt == TextureFormat::RGBA16F) {
            glType = kGlHalfFloat;
        } else if (fmt == TextureFormat::RGB10A2_UNORM) {
            glType = kGlUnsignedInt2101010Rev;
        }
        gl_.TexSubImage2D(
            kGlTexture2D,
            0,
            static_cast<AeroGLint>(x),
            static_cast<AeroGLint>(y),
            static_cast<AeroGLsizei>(w),
            static_cast<AeroGLsizei>(h),
            glFmt,
            glType,
            uploadPtr);
    }

    void ParseCustomUniformLayout(std::string_view psSrc, AeroGLuint prog, CustomShaderSlot& slot) const {
        // Scan GLSL uniform declarations to map b1 (up to 128 bytes) and custom sampler2D slots cleanly.
        std::size_t pos = 0u;
        std::size_t byteCursor = 0u;
        while (pos < psSrc.size()) {
            const std::size_t lineEnd = psSrc.find('\n', pos);
            std::string_view line = (lineEnd == std::string_view::npos)
                ? psSrc.substr(pos)
                : psSrc.substr(pos, lineEnd - pos);
            pos = (lineEnd == std::string_view::npos) ? psSrc.size() : (lineEnd + 1u);

            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) {
                line.remove_prefix(1u);
            }
            if (line.rfind("uniform ", 0u) != 0u) {
                continue;
            }
            const std::size_t semi = line.find(';');
            if (semi == std::string_view::npos) {
                continue;
            }
            line = line.substr(8u, semi - 8u);
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) {
                line.remove_prefix(1u);
            }
            const std::size_t sp = line.find_first_of(" \t");
            if (sp == std::string_view::npos) {
                continue;
            }
            const std::string_view typeTok = line.substr(0u, sp);
            std::string_view nameTok = line.substr(sp + 1u);
            while (!nameTok.empty() && std::isspace(static_cast<unsigned char>(nameTok.front()))) {
                nameTok.remove_prefix(1u);
            }
            while (!nameTok.empty() && std::isspace(static_cast<unsigned char>(nameTok.back()))) {
                nameTok.remove_suffix(1u);
            }

            std::uint32_t arrayCount = 1u;
            const std::size_t brk = nameTok.find('[');
            if (brk != std::string_view::npos) {
                const std::size_t brkEnd = nameTok.find(']', brk);
                if (brkEnd != std::string_view::npos) {
                    const std::string cntStr(nameTok.substr(brk + 1u, brkEnd - brk - 1u));
                    const int parsed = std::atoi(cntStr.c_str());
                    if (parsed > 0 && parsed <= 32) {
                        arrayCount = static_cast<std::uint32_t>(parsed);
                    }
                }
                nameTok = nameTok.substr(0u, brk);
            }

            if (nameTok == "u_ViewportSize" || nameTok == "u_OutputEncoding" ||
                nameTok == "u_PaperWhiteNits" || nameTok == "u_GlobalFlags" ||
                nameTok == "u_CustomTex0" || nameTok == "u_CustomTex1" ||
                nameTok == "u_UserParams" || nameTok == "u_CustomParams") {
                continue;
            }

            const std::string nameStr(nameTok);
            const AeroGLint loc = gl_.GetUniformLocation(prog, nameStr.c_str());
            if (typeTok == "sampler2D") {
                slot.samplerUniforms.push_back(loc);
                continue;
            }

            UserUniformKind kind = UserUniformKind::Float4;
            std::size_t elemBytes = 16u;
            if (typeTok == "float") {
                kind = UserUniformKind::Float1;
                elemBytes = 4u;
            } else if (typeTok == "vec2") {
                kind = UserUniformKind::Float2;
                elemBytes = 8u;
            } else if (typeTok == "vec3") {
                kind = UserUniformKind::Float3;
                elemBytes = 12u;
            } else if (typeTok == "vec4") {
                kind = UserUniformKind::Float4;
                elemBytes = 16u;
            } else if (typeTok == "int") {
                kind = UserUniformKind::Int1;
                elemBytes = 4u;
            } else if (typeTok == "uint") {
                kind = UserUniformKind::Uint1;
                elemBytes = 4u;
            } else {
                continue;
            }

            // HLSL cbuffer packing: keep scalar/vec within 16-byte row if it fits, else align to 16B boundary.
            if (arrayCount > 1u || elemBytes == 16u || ((byteCursor / 16u) != ((byteCursor + elemBytes - 1u) / 16u))) {
                const std::size_t rem = byteCursor % 16u;
                if (rem != 0u) {
                    byteCursor += (16u - rem);
                }
            }
            if (byteCursor + elemBytes * arrayCount <= kMaxCustomShaderUserParamBytes) {
                UserUniformBinding ub{};
                ub.location = loc;
                ub.kind = kind;
                ub.byteOffset = byteCursor;
                ub.arrayCount = arrayCount;
                slot.userUniforms.push_back(ub);
            }
            byteCursor += ((arrayCount > 1u) ? 16u * arrayCount : elemBytes);
        }
    }

    void UploadCustomUserParamsLocked(const CustomShaderSlot& cs, const RenderBatchCommand& cmd) noexcept {
        if (cmd.customUserParamBytes == 0u) {
            return;
        }
        std::array<std::uint8_t, kMaxCustomShaderUserParamBytes> padded{};
        const std::size_t copyBytes = std::min<std::size_t>(cmd.customUserParamBytes, kMaxCustomShaderUserParamBytes);
        std::memcpy(padded.data(), cmd.customUserParams.data(), copyBytes);

        if (cs.uUserParamsArray >= 0 && gl_.Uniform4fv) {
            const AeroGLsizei vec4Count = static_cast<AeroGLsizei>((copyBytes + 15u) / 16u);
            gl_.Uniform4fv(
                cs.uUserParamsArray,
                std::max<AeroGLsizei>(1, vec4Count),
                reinterpret_cast<const AeroGLfloat*>(padded.data()));
        }

        if (cs.pkg.shaderKey == kBuiltinPlasmaShaderKey && gl_.Uniform4f) {
            float p[16]{};
            std::memcpy(p, padded.data(), sizeof(p));
            if (cs.uScaleTimeSeed >= 0) gl_.Uniform4f(cs.uScaleTimeSeed, p[0], p[1], p[2], p[3]);
            if (cs.uBaseColorRgba >= 0) gl_.Uniform4f(cs.uBaseColorRgba, p[4], p[5], p[6], p[7]);
            if (cs.uViewportAndMode >= 0) gl_.Uniform4f(cs.uViewportAndMode, p[8], p[9], p[10], p[11]);
            if (cs.uPlasmaUvXform >= 0) gl_.Uniform4f(cs.uPlasmaUvXform, p[12], p[13], p[14], p[15]);
            return;
        }

        for (const UserUniformBinding& ub : cs.userUniforms) {
            if (ub.location < 0 || ub.byteOffset >= kMaxCustomShaderUserParamBytes) {
                continue;
            }
            const auto* ptr = padded.data() + ub.byteOffset;
            switch (ub.kind) {
                case UserUniformKind::Float1:
                    if (ub.arrayCount > 1u && gl_.Uniform1fv) {
                        gl_.Uniform1fv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLfloat*>(ptr));
                    } else if (gl_.Uniform1f) {
                        float v = 0.0f;
                        std::memcpy(&v, ptr, sizeof(float));
                        gl_.Uniform1f(ub.location, v);
                    }
                    break;
                case UserUniformKind::Float2:
                    if (ub.arrayCount > 1u && gl_.Uniform2fv) {
                        gl_.Uniform2fv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLfloat*>(ptr));
                    } else {
                        float v[2]{};
                        std::memcpy(v, ptr, sizeof(v));
                        gl_.Uniform2f(ub.location, v[0], v[1]);
                    }
                    break;
                case UserUniformKind::Float3:
                    if (ub.arrayCount > 1u && gl_.Uniform3fv) {
                        gl_.Uniform3fv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLfloat*>(ptr));
                    } else if (gl_.Uniform3f) {
                        float v[3]{};
                        std::memcpy(v, ptr, sizeof(v));
                        gl_.Uniform3f(ub.location, v[0], v[1], v[2]);
                    }
                    break;
                case UserUniformKind::Float4:
                    if (ub.arrayCount > 1u && gl_.Uniform4fv) {
                        gl_.Uniform4fv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLfloat*>(ptr));
                    } else if (gl_.Uniform4f) {
                        float v[4]{};
                        std::memcpy(v, ptr, sizeof(v));
                        gl_.Uniform4f(ub.location, v[0], v[1], v[2], v[3]);
                    }
                    break;
                case UserUniformKind::Int1:
                    if (ub.arrayCount > 1u && gl_.Uniform1iv) {
                        gl_.Uniform1iv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLint*>(ptr));
                    } else {
                        AeroGLint v = 0;
                        std::memcpy(&v, ptr, sizeof(AeroGLint));
                        gl_.Uniform1i(ub.location, v);
                    }
                    break;
                case UserUniformKind::Uint1:
                    if (ub.arrayCount > 1u && gl_.Uniform1uiv) {
                        gl_.Uniform1uiv(ub.location, static_cast<AeroGLsizei>(ub.arrayCount), reinterpret_cast<const AeroGLuint*>(ptr));
                    } else if (gl_.Uniform1ui) {
                        AeroGLuint v = 0u;
                        std::memcpy(&v, ptr, sizeof(AeroGLuint));
                        gl_.Uniform1ui(ub.location, v);
                    }
                    break;
            }
        }
    }

    [[nodiscard]] TextureSlot* FindTextureLocked(TextureHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > textures_.size()) return nullptr;
        TextureSlot& s = textures_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] const TextureSlot* FindTextureLocked(TextureHandle h) const noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > textures_.size()) return nullptr;
        const TextureSlot& s = textures_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] std::uint32_t AllocateRenderTargetSlotLocked() {
        for (std::uint32_t i = 0u; i < renderTargets_.size(); ++i) {
            if (!renderTargets_[i].alive) {
                return i;
            }
        }
        renderTargets_.emplace_back();
        return static_cast<std::uint32_t>(renderTargets_.size() - 1u);
    }

    [[nodiscard]] RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > renderTargets_.size()) return nullptr;
        RenderTargetSlot& s = renderTargets_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] const RenderTargetSlot* FindRenderTargetLocked(RenderTargetHandle h) const noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > renderTargets_.size()) return nullptr;
        const RenderTargetSlot& s = renderTargets_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] CustomShaderSlot* FindCustomShaderLocked(CustomShaderHandle h) noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > customShaders_.size()) return nullptr;
        CustomShaderSlot& s = customShaders_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] const CustomShaderSlot* FindCustomShaderLocked(CustomShaderHandle h) const noexcept {
        if (!h.IsValid()) return nullptr;
        const std::uint32_t idx1 = HandleSlotIndex(h.id);
        const std::uint32_t gen = HandleGeneration(h.id);
        if (idx1 == 0u || idx1 > customShaders_.size()) return nullptr;
        const CustomShaderSlot& s = customShaders_[idx1 - 1u];
        return (s.alive && s.generation == gen) ? &s : nullptr;
    }

    [[nodiscard]] AeroGLuint ResolveTextureGlIdLocked(TextureHandle h) const noexcept {
        if (const TextureSlot* s = FindTextureLocked(h)) {
            if (s->glId != 0u) {
                return s->glId;
            }
        }
        return fallbackWhiteTex_;
    }

    mutable std::mutex mutex_;
    bool isWebGl2_ = false;
    BackendKind backendKind_ = BackendKind::OpenGL;
    bool initialized_ = false;
    bool saveAndRestoreState_ = true;
    bool hasCustomFunctions_ = false;
    DeviceCaps caps_{};
    GlFunctionTable customFunctions_{};
    GlFunctionTable gl_{};
    void* ownedGlLib_ = nullptr;
    void* ownedEglLib_ = nullptr;
    void* ownedGlesLib_ = nullptr;
    std::string diagnostics_;

    std::uint32_t initialQuadCapacity_ = 4096u;
    std::uint64_t currentFrameNumber_ = 0u;
    std::atomic<std::uint64_t> beginFrameGeneration_{0u};
    std::uint32_t activeSlot_ = 0u;
    std::size_t drawBatchCount_ = 0u;
    std::size_t stateRestoreCount_ = 0u;

    AeroGLuint uberProg_ = 0u;
    AeroGLint uUberViewportSize_ = -1;
    AeroGLint uUberQuadHalfExtent_ = -1;
    AeroGLint uUberAtlasSampler_ = -1;
    AeroGLint uUberImageSampler_ = -1;
    AeroGLint uUberOutputEncoding_ = -1;
    AeroGLint uUberPaperWhiteNits_ = -1;
    AeroGLint uUberGlobalFlags_ = -1;

    AeroGLuint effectProg_ = 0u;
    AeroGLint uEffectViewportSize_ = -1;
    AeroGLint uEffectSrcTex_ = -1;
    AeroGLint uEffectOrigTex_ = -1;
    AeroGLint uEffectTexelSize_ = -1;
    AeroGLint uEffectMode_ = -1;
    AeroGLint uEffectParams_ = -1;
    AeroGLint uEffectShadowOffset_ = -1;
    AeroGLint uEffectUvMin_ = -1;
    AeroGLint uEffectUvMax_ = -1;
    AeroGLint uEffectMaskMatRow0_ = -1;
    AeroGLint uEffectMaskMatRow1_ = -1;
    AeroGLint uEffectMaskSizeGrad_ = -1;
    AeroGLint uEffectMaskGradPts_ = -1;
    AeroGLint uEffectMaskStopOffsets_ = -1;
    AeroGLint uEffectMaskStopAlphas_ = -1;
    AeroGLint uEffectMaskStopCount_ = -1;

    AeroGLuint plasmaProg_ = 0u;
    AeroGLuint vao_ = 0u;
    AeroGLuint quadEbo_ = 0u;
    std::size_t quadCapacity_ = 0u;
    AeroGLuint fallbackWhiteTex_ = 0u;
    AeroGLuint copyReadFbo_ = 0u;
    std::array<AeroGLuint, kFrameSlotCount> ringVbos_{0u, 0u, 0u};
    std::array<AeroGLuint, kFrameSlotCount> clipWRingVbos_{0u, 0u, 0u};
    std::array<AeroGLuint, kFrameSlotCount> dynIdxRingEbos_{0u, 0u, 0u};
    std::array<RingSlotState, kFrameSlotCount> slots_{};

    std::vector<TextureSlot> textures_;
    std::vector<RenderTargetSlot> renderTargets_;
    std::vector<CustomShaderSlot> customShaders_;
    std::vector<SavedGlState> offscreenPassStack_;
    std::vector<std::uint8_t> uploadScratch_;
};

} // namespace aero::rhi::detail
