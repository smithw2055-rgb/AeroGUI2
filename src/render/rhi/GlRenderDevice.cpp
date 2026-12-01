#include "aero/render/rhi/GlRenderDevice.hpp"
#include "GlRhiCommon.hpp"

namespace aero {

GlRenderDevice::GlRenderDevice()
    : impl_(std::make_unique<rhi::detail::GlRhiDeviceImpl>(false)) {}

GlRenderDevice::GlRenderDevice(const GlFunctionTable& customFunctions)
    : impl_(std::make_unique<rhi::detail::GlRhiDeviceImpl>(false)) {
    impl_->SetCustomFunctionTable(customFunctions);
}

GlRenderDevice::~GlRenderDevice() = default;

void GlRenderDevice::SetCustomFunctionTable(const GlFunctionTable& customFunctions) noexcept {
    impl_->SetCustomFunctionTable(customFunctions);
}

const GlFunctionTable& GlRenderDevice::FunctionTable() const noexcept {
    return impl_->FunctionTable();
}

bool GlRenderDevice::Initialize(const GlRenderDeviceConfig& config) {
    return impl_->Initialize(
        config.saveAndRestoreState,
        config.initialQuadCapacity,
        config.maxTextureSize);
}

void GlRenderDevice::Shutdown() noexcept {
    impl_->Shutdown();
}

bool GlRenderDevice::IsInitialized() const noexcept {
    return impl_->IsInitialized();
}

std::string_view GlRenderDevice::LastDiagnostics() const noexcept {
    return impl_->LastDiagnostics();
}

const DeviceCaps& GlRenderDevice::Caps() const noexcept {
    return impl_->Caps();
}

void GlRenderDevice::BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) {
    impl_->BeginFrame(frameNumber, frameInFlightIndex);
}

std::uint64_t GlRenderDevice::BeginFrameGeneration() const noexcept {
    return impl_->BeginFrameGeneration();
}

void* GlRenderDevice::MapVertices(std::size_t byteCount, std::size_t& outByteOffset) {
    return impl_->MapVertices(byteCount, outByteOffset);
}

void GlRenderDevice::UnmapVertices() {
    impl_->UnmapVertices();
}

float* GlRenderDevice::MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) {
    return impl_->MapClipW(floatCount, outFloatOffset);
}

void GlRenderDevice::UnmapClipW() {
    impl_->UnmapClipW();
}

std::uint16_t* GlRenderDevice::MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) {
    return impl_->MapDynamicIndices(indexCount, outIndexOffset);
}

void GlRenderDevice::UnmapDynamicIndices() {
    impl_->UnmapDynamicIndices();
}

void GlRenderDevice::EndFrame() {
    impl_->EndFrame();
}

TextureHandle GlRenderDevice::CreateTexture(const TextureDesc& desc, const void* initialData) {
    return impl_->CreateTexture(desc, initialData);
}

void GlRenderDevice::UpdateTextureRegion(
    TextureHandle tex,
    const RectU32& region,
    const void* data,
    std::uint32_t rowPitch) {
    impl_->UpdateTextureRegion(tex, region, data, rowPitch);
}

TextureHandle GlRenderDevice::WrapExternalTexture(const NativeTextureHandle& externalTex) {
    return impl_->WrapExternalTexture(externalTex);
}

void GlRenderDevice::DestroyTexture(TextureHandle tex) noexcept {
    impl_->DestroyTexture(tex);
}

RenderTargetHandle GlRenderDevice::CreateRenderTarget(const RenderTargetDesc& desc) {
    return impl_->CreateRenderTarget(desc);
}

TextureHandle GlRenderDevice::GetRenderTargetTexture(RenderTargetHandle rt) const noexcept {
    return impl_->GetRenderTargetTexture(rt);
}

void GlRenderDevice::DestroyRenderTarget(RenderTargetHandle rt) noexcept {
    impl_->DestroyRenderTarget(rt);
}

CustomShaderHandle GlRenderDevice::RegisterCustomShader(const CustomShaderPackage& pkg) {
    return impl_->RegisterCustomShader(pkg);
}

void GlRenderDevice::UnregisterCustomShader(CustomShaderHandle handle) noexcept {
    impl_->UnregisterCustomShader(handle);
}

void GlRenderDevice::BeginOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt,
    const ClearDesc& clear) {
    impl_->BeginOffscreenPass(ctx, rt, clear);
}

void GlRenderDevice::EndOffscreenPass(
    const NativeCommandContext& ctx,
    RenderTargetHandle rt) {
    impl_->EndOffscreenPass(ctx, rt);
}

void GlRenderDevice::CopyBackdropRegion(
    const NativeCommandContext& ctx,
    TextureHandle srcSceneOrRt,
    const RectU32& srcRect,
    RenderTargetHandle dstRt) {
    impl_->CopyBackdropRegion(ctx, srcSceneOrRt, srcRect, dstRt);
}

void GlRenderDevice::DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) {
    impl_->DrawBatch(ctx, cmd);
}

void GlRenderDevice::SetSaveAndRestoreState(bool enabled) noexcept {
    impl_->SetSaveAndRestoreState(enabled);
}

bool GlRenderDevice::SaveAndRestoreState() const noexcept {
    return impl_->SaveAndRestoreState();
}

bool GlRenderDevice::ReadbackRenderTargetRgba8(
    RenderTargetHandle rt,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& outRgba8) const {
    return impl_->ReadbackRenderTargetRgba8(rt, width, height, outRgba8);
}

AeroGLuint GlRenderDevice::UberProgramHandle() const noexcept {
    return impl_->UberProgramHandle();
}

AeroGLuint GlRenderDevice::EffectProgramHandle() const noexcept {
    return impl_->EffectProgramHandle();
}

AeroGLuint GlRenderDevice::PlasmaProgramHandle() const noexcept {
    return impl_->PlasmaProgramHandle();
}

AeroGLuint GlRenderDevice::VaoHandle() const noexcept {
    return impl_->VaoHandle();
}

AeroGLuint GlRenderDevice::RingVboHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->RingVboHandle(slotIndex);
}

AeroGLuint GlRenderDevice::ClipWRingVboHandle(std::uint32_t slotIndex) const noexcept {
    return impl_->ClipWRingVboHandle(slotIndex);
}

std::uint32_t GlRenderDevice::ActiveFrameSlot() const noexcept {
    return impl_->ActiveFrameSlot();
}

std::size_t GlRenderDevice::DrawBatchCount() const noexcept {
    return impl_->DrawBatchCount();
}

std::size_t GlRenderDevice::StateRestoreCount() const noexcept {
    return impl_->StateRestoreCount();
}

} // namespace aero
