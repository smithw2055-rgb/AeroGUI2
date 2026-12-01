#include "aero/render/rhi/WebGl2RenderDevice.hpp"
#include "GlRhiCommon.hpp"

#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#endif

namespace aero {

namespace {

#if defined(__EMSCRIPTEN__)
void PopulateEmscriptenGles3Table(GlFunctionTable& t) noexcept {
    t.GenBuffers = [](AeroGLsizei n, AeroGLuint* buffers) { glGenBuffers(n, buffers); };
    t.DeleteBuffers = [](AeroGLsizei n, const AeroGLuint* buffers) { glDeleteBuffers(n, buffers); };
    t.BindBuffer = [](AeroGLenum target, AeroGLuint buffer) { glBindBuffer(target, buffer); };
    t.BufferData = [](AeroGLenum target, AeroGLsizeiptr size, const void* data, AeroGLenum usage) {
        glBufferData(target, size, data, usage);
    };
    t.BufferSubData = [](AeroGLenum target, AeroGLintptr offset, AeroGLsizeiptr size, const void* data) {
        glBufferSubData(target, offset, size, data);
    };
    t.GenVertexArrays = [](AeroGLsizei n, AeroGLuint* arrays) { glGenVertexArrays(n, arrays); };
    t.DeleteVertexArrays = [](AeroGLsizei n, const AeroGLuint* arrays) { glDeleteVertexArrays(n, arrays); };
    t.BindVertexArray = [](AeroGLuint array) { glBindVertexArray(array); };
    t.EnableVertexAttribArray = [](AeroGLuint index) { glEnableVertexAttribArray(index); };
    t.DisableVertexAttribArray = [](AeroGLuint index) { glDisableVertexAttribArray(index); };
    t.VertexAttrib1f = [](AeroGLuint index, AeroGLfloat v0) { glVertexAttrib1f(index, v0); };
    t.VertexAttribPointer = [](AeroGLuint index, AeroGLint size, AeroGLenum type, AeroGLboolean normalized, AeroGLsizei stride, const void* ptr) {
        glVertexAttribPointer(index, size, type, normalized, stride, ptr);
    };
    t.VertexAttribIPointer = [](AeroGLuint index, AeroGLint size, AeroGLenum type, AeroGLsizei stride, const void* ptr) {
        glVertexAttribIPointer(index, size, type, stride, ptr);
    };
    t.Viewport = [](AeroGLint x, AeroGLint y, AeroGLsizei w, AeroGLsizei h) { glViewport(x, y, w, h); };
    t.Enable = [](AeroGLenum cap) { glEnable(cap); };
    t.Disable = [](AeroGLenum cap) { glDisable(cap); };
    t.IsEnabled = [](AeroGLenum cap) -> AeroGLboolean { return glIsEnabled(cap); };
    t.GetIntegerv = [](AeroGLenum pname, AeroGLint* data) { glGetIntegerv(pname, data); };
    t.Scissor = [](AeroGLint x, AeroGLint y, AeroGLsizei w, AeroGLsizei h) { glScissor(x, y, w, h); };
    t.BlendFuncSeparate = [](AeroGLenum srgb, AeroGLenum drgb, AeroGLenum sa, AeroGLenum da) {
        glBlendFuncSeparate(srgb, drgb, sa, da);
    };
    t.BlendEquationSeparate = [](AeroGLenum modeRgb, AeroGLenum modeAlpha) {
        glBlendEquationSeparate(modeRgb, modeAlpha);
    };
    t.ClearColor = [](AeroGLfloat r, AeroGLfloat g, AeroGLfloat b, AeroGLfloat a) { glClearColor(r, g, b, a); };
    t.Clear = [](AeroGLbitfield mask) { glClear(mask); };
    t.CreateShader = [](AeroGLenum type) -> AeroGLuint { return glCreateShader(type); };
    t.DeleteShader = [](AeroGLuint sh) { glDeleteShader(sh); };
    t.ShaderSource = [](AeroGLuint sh, AeroGLsizei cnt, const AeroGLchar* const* str, const AeroGLint* len) {
        glShaderSource(sh, cnt, str, len);
    };
    t.CompileShader = [](AeroGLuint sh) { glCompileShader(sh); };
    t.GetShaderiv = [](AeroGLuint sh, AeroGLenum pname, AeroGLint* params) { glGetShaderiv(sh, pname, params); };
    t.GetShaderInfoLog = [](AeroGLuint sh, AeroGLsizei maxLen, AeroGLsizei* len, AeroGLchar* log) {
        glGetShaderInfoLog(sh, maxLen, len, log);
    };
    t.CreateProgram = []() -> AeroGLuint { return glCreateProgram(); };
    t.DeleteProgram = [](AeroGLuint p) { glDeleteProgram(p); };
    t.AttachShader = [](AeroGLuint p, AeroGLuint sh) { glAttachShader(p, sh); };
    t.LinkProgram = [](AeroGLuint p) { glLinkProgram(p); };
    t.GetProgramiv = [](AeroGLuint p, AeroGLenum pname, AeroGLint* params) { glGetProgramiv(p, pname, params); };
    t.GetProgramInfoLog = [](AeroGLuint p, AeroGLsizei maxLen, AeroGLsizei* len, AeroGLchar* log) {
        glGetProgramInfoLog(p, maxLen, len, log);
    };
    t.UseProgram = [](AeroGLuint p) { glUseProgram(p); };
    t.GetUniformLocation = [](AeroGLuint p, const AeroGLchar* name) -> AeroGLint { return glGetUniformLocation(p, name); };
    t.Uniform1i = [](AeroGLint loc, AeroGLint v0) { glUniform1i(loc, v0); };
    t.Uniform1ui = [](AeroGLint loc, AeroGLuint v0) { glUniform1ui(loc, v0); };
    t.Uniform1f = [](AeroGLint loc, AeroGLfloat v0) { glUniform1f(loc, v0); };
    t.Uniform2f = [](AeroGLint loc, AeroGLfloat v0, AeroGLfloat v1) { glUniform2f(loc, v0, v1); };
    t.Uniform3f = [](AeroGLint loc, AeroGLfloat v0, AeroGLfloat v1, AeroGLfloat v2) { glUniform3f(loc, v0, v1, v2); };
    t.Uniform4f = [](AeroGLint loc, AeroGLfloat v0, AeroGLfloat v1, AeroGLfloat v2, AeroGLfloat v3) {
        glUniform4f(loc, v0, v1, v2, v3);
    };
    t.Uniform1fv = [](AeroGLint loc, AeroGLsizei count, const AeroGLfloat* v) { glUniform1fv(loc, count, v); };
    t.Uniform2fv = [](AeroGLint loc, AeroGLsizei count, const AeroGLfloat* v) { glUniform2fv(loc, count, v); };
    t.Uniform3fv = [](AeroGLint loc, AeroGLsizei count, const AeroGLfloat* v) { glUniform3fv(loc, count, v); };
    t.Uniform4fv = [](AeroGLint loc, AeroGLsizei count, const AeroGLfloat* v) { glUniform4fv(loc, count, v); };
    t.Uniform1iv = [](AeroGLint loc, AeroGLsizei count, const AeroGLint* v) { glUniform1iv(loc, count, v); };
    t.Uniform1uiv = [](AeroGLint loc, AeroGLsizei count, const AeroGLuint* v) { glUniform1uiv(loc, count, v); };
    t.GenTextures = [](AeroGLsizei n, AeroGLuint* textures) { glGenTextures(n, textures); };
    t.DeleteTextures = [](AeroGLsizei n, const AeroGLuint* textures) { glDeleteTextures(n, textures); };
    t.ActiveTexture = [](AeroGLenum texture) { glActiveTexture(texture); };
    t.BindTexture = [](AeroGLenum target, AeroGLuint texture) { glBindTexture(target, texture); };
    t.TexImage2D = [](AeroGLenum target, AeroGLint level, AeroGLint internalFmt, AeroGLsizei w, AeroGLsizei h, AeroGLint border, AeroGLenum fmt, AeroGLenum type, const void* data) {
        glTexImage2D(target, level, internalFmt, w, h, border, fmt, type, data);
    };
    t.TexSubImage2D = [](AeroGLenum target, AeroGLint level, AeroGLint xo, AeroGLint yo, AeroGLsizei w, AeroGLsizei h, AeroGLenum fmt, AeroGLenum type, const void* px) {
        glTexSubImage2D(target, level, xo, yo, w, h, fmt, type, px);
    };
    t.CompressedTexImage2D = [](AeroGLenum target, AeroGLint level, AeroGLenum internalFmt, AeroGLsizei w, AeroGLsizei h, AeroGLint border, AeroGLsizei imgSize, const void* data) {
        glCompressedTexImage2D(target, level, internalFmt, w, h, border, imgSize, data);
    };
    t.TexParameteri = [](AeroGLenum target, AeroGLenum pname, AeroGLint param) { glTexParameteri(target, pname, param); };
    t.PixelStorei = [](AeroGLenum pname, AeroGLint param) { glPixelStorei(pname, param); };
    t.DrawElements = [](AeroGLenum mode, AeroGLsizei count, AeroGLenum type, const void* indices) {
        glDrawElements(mode, count, type, indices);
    };
    t.DrawArrays = [](AeroGLenum mode, AeroGLint first, AeroGLsizei count) {
        glDrawArrays(mode, first, count);
    };
    t.ColorMask = [](AeroGLboolean r, AeroGLboolean g, AeroGLboolean b, AeroGLboolean a) {
        glColorMask(r, g, b, a);
    };
    t.ClearStencil = [](AeroGLint s) { glClearStencil(s); };
    t.StencilFuncSeparate = [](AeroGLenum face, AeroGLenum func, AeroGLint ref, AeroGLuint mask) {
        glStencilFuncSeparate(face, func, ref, mask);
    };
    t.StencilOpSeparate = [](AeroGLenum face, AeroGLenum sfail, AeroGLenum dpfail, AeroGLenum dppass) {
        glStencilOpSeparate(face, sfail, dpfail, dppass);
    };
    t.StencilMaskSeparate = [](AeroGLenum face, AeroGLuint mask) {
        glStencilMaskSeparate(face, mask);
    };
    t.GenRenderbuffers = [](AeroGLsizei n, AeroGLuint* rbos) { glGenRenderbuffers(n, rbos); };
    t.DeleteRenderbuffers = [](AeroGLsizei n, const AeroGLuint* rbos) { glDeleteRenderbuffers(n, rbos); };
    t.BindRenderbuffer = [](AeroGLenum target, AeroGLuint rbo) { glBindRenderbuffer(target, rbo); };
    t.RenderbufferStorage = [](AeroGLenum target, AeroGLenum internalFmt, AeroGLsizei w, AeroGLsizei h) {
        glRenderbufferStorage(target, internalFmt, w, h);
    };
    t.FramebufferRenderbuffer = [](AeroGLenum target, AeroGLenum attachment, AeroGLenum rboTarget, AeroGLuint rbo) {
        glFramebufferRenderbuffer(target, attachment, rboTarget, rbo);
    };
    t.ReadPixels = [](AeroGLint x, AeroGLint y, AeroGLsizei w, AeroGLsizei h, AeroGLenum fmt, AeroGLenum type, void* data) {
        glReadPixels(x, y, w, h, fmt, type, data);
    };
    t.GetError = []() -> AeroGLenum { return glGetError(); };
    t.GetString = [](AeroGLenum name) -> const std::uint8_t* { return glGetString(name); };
    t.GenFramebuffers = [](AeroGLsizei n, AeroGLuint* fbos) { glGenFramebuffers(n, fbos); };
    t.DeleteFramebuffers = [](AeroGLsizei n, const AeroGLuint* fbos) { glDeleteFramebuffers(n, fbos); };
    t.BindFramebuffer = [](AeroGLenum target, AeroGLuint fbo) { glBindFramebuffer(target, fbo); };
    t.FramebufferTexture2D = [](AeroGLenum target, AeroGLenum attachment, AeroGLenum textarget, AeroGLuint tex, AeroGLint level) {
        glFramebufferTexture2D(target, attachment, textarget, tex, level);
    };
    t.CheckFramebufferStatus = [](AeroGLenum target) -> AeroGLenum { return glCheckFramebufferStatus(target); };
    t.BlitFramebuffer = [](AeroGLint sx0, AeroGLint sy0, AeroGLint sx1, AeroGLint sy1, AeroGLint dx0, AeroGLint dy0, AeroGLint dx1, AeroGLint dy1, AeroGLbitfield mask, AeroGLenum filter) {
        glBlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
    };
    t.CopyTexSubImage2D = [](AeroGLenum target, AeroGLint level, AeroGLint xo, AeroGLint yo, AeroGLint x, AeroGLint y, AeroGLsizei w, AeroGLsizei h) {
        glCopyTexSubImage2D(target, level, xo, yo, x, y, w, h);
    };
}
#endif

} // namespace

WebGl2RenderDevice::WebGl2RenderDevice()
    : impl_(std::make_unique<rhi::detail::GlRhiDeviceImpl>(true)) {
#if defined(__EMSCRIPTEN__)
    GlFunctionTable glesTable{};
    PopulateEmscriptenGles3Table(glesTable);
    impl_->SetCustomFunctionTable(glesTable);
#endif
}

WebGl2RenderDevice::WebGl2RenderDevice(const GlFunctionTable& customFunctions)
    : impl_(std::make_unique<rhi::detail::GlRhiDeviceImpl>(true)) {
    impl_->SetCustomFunctionTable(customFunctions);
}

WebGl2RenderDevice::~WebGl2RenderDevice() = default;

void WebGl2RenderDevice::SetCustomFunctionTable(const GlFunctionTable& customFunctions) noexcept {
    impl_->SetCustomFunctionTable(customFunctions);
}

const GlFunctionTable& WebGl2RenderDevice::FunctionTable() const noexcept {
    return impl_->FunctionTable();
}

bool WebGl2RenderDevice::Initialize(const WebGl2RenderDeviceConfig& config) {
    return impl_->Initialize(
        config.saveAndRestoreState,
        config.initialQuadCapacity,
        config.maxTextureSize);
}

void WebGl2RenderDevice::Shutdown() noexcept {
    impl_->Shutdown();
}

bool WebGl2RenderDevice::IsInitialized() const noexcept {
    return impl_->IsInitialized();
}

std::string_view WebGl2RenderDevice::LastDiagnostics() const noexcept {
    return impl_->LastDiagnostics();
}

const DeviceCaps& WebGl2RenderDevice::Caps() const noexcept {
    return impl_->Caps();
}

void WebGl2RenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}

std::uint64_t WebGl2RenderDevice::BeginFrameGeneration() const noexcept {
    return impl_->BeginFrameGeneration();
}

void* WebGl2RenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}

void WebGl2RenderDevice::UnmapVertices() {
    impl_->UnmapVertices();
}

float* WebGl2RenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}

void WebGl2RenderDevice::UnmapClipW() {
    impl_->UnmapClipW();
}

std::uint16_t* WebGl2RenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}

void WebGl2RenderDevice::UnmapDynamicIndices() {
    impl_->UnmapDynamicIndices();
}

void WebGl2RenderDevice::EndFrame() {
    impl_->EndFrame();
}

TextureHandle WebGl2RenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}

void WebGl2RenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}

TextureHandle WebGl2RenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}

void WebGl2RenderDevice::DestroyTexture(TextureHandle tex) noexcept {
    impl_->DestroyTexture(tex);
}

RenderTargetHandle WebGl2RenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}

TextureHandle WebGl2RenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}

void WebGl2RenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept {
    impl_->DestroyRenderTarget(rt);
}

CustomShaderHandle WebGl2RenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}

void WebGl2RenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}

void WebGl2RenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}

void WebGl2RenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}

void WebGl2RenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}

void WebGl2RenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}

void WebGl2RenderDevice::SetSaveAndRestoreState(bool enabled) noexcept {
    impl_->SetSaveAndRestoreState(enabled);
}

bool WebGl2RenderDevice::SaveAndRestoreState() const noexcept {
    return impl_->SaveAndRestoreState();
}

bool WebGl2RenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}

AeroGLuint WebGl2RenderDevice::UberProgramHandle() const noexcept {
    return impl_->UberProgramHandle();
}

AeroGLuint WebGl2RenderDevice::EffectProgramHandle() const noexcept {
    return impl_->EffectProgramHandle();
}

AeroGLuint WebGl2RenderDevice::PlasmaProgramHandle() const noexcept {
    return impl_->PlasmaProgramHandle();
}

AeroGLuint WebGl2RenderDevice::VaoHandle() const noexcept {
    return impl_->VaoHandle();
}

AeroGLuint WebGl2RenderDevice::RingVboHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingVboHandle(slotIndex);
}

AeroGLuint WebGl2RenderDevice::ClipWRingVboHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->ClipWRingVboHandle(slotIndex);
}

std::uint32_t WebGl2RenderDevice::ActiveFrameSlot() const noexcept {
    return impl_->ActiveFrameSlot();
}

std::size_t WebGl2RenderDevice::DrawBatchCount() const noexcept {
    return impl_->DrawBatchCount();
}

std::size_t WebGl2RenderDevice::StateRestoreCount() const noexcept {
    return impl_->StateRestoreCount();
}

} // namespace aero
