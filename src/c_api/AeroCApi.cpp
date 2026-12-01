#include "aero/c_api.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aero/asset/AeroResourcePack.hpp"
#include "aero/bridge/UiDataBus.hpp"
#include "aero/foundation/IAllocator.hpp"
#include "aero/foundation/IAudioProvider.hpp"
#include "aero/foundation/IFontProvider.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ITextureProvider.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/runtime/AssemblyRuntimeRegistry.hpp"
#include "aero/visual/IView.hpp"

struct aero_device_s {
    std::shared_ptr<aero::IRenderDevice> owned;
    aero::IRenderDevice* ptr = nullptr;
    aero::SoftwareRenderDevice* sw = nullptr;
};

struct aero_view_s {
    std::unique_ptr<aero::IView> view;
    aero_bus_t attachedBus = nullptr;
};

struct aero_frame_packet_s {
    std::shared_ptr<const aero::RenderFramePacket> packet;
};

struct aero_bus_s {
    aero::UiDataBus bus;
};

struct aero_allocator_s : public aero::IAllocator {
    aero_allocator_vtable_t vt{};

    void* Alloc(std::size_t size, std::size_t alignment) noexcept override {
        if (vt.alloc_fn) return vt.alloc_fn(vt.user_data, size, alignment);
        return aero::DefaultAllocator::Instance().Alloc(size, alignment);
    }
    void* Realloc(void* ptr, std::size_t oldSize, std::size_t newSize, std::size_t alignment) noexcept override {
        if (vt.realloc_fn) return vt.realloc_fn(vt.user_data, ptr, oldSize, newSize, alignment);
        return aero::DefaultAllocator::Instance().Realloc(ptr, oldSize, newSize, alignment);
    }
    void Free(void* ptr, std::size_t alignment) noexcept override {
        if (vt.free_fn) {
            vt.free_fn(vt.user_data, ptr, alignment);
            return;
        }
        aero::DefaultAllocator::Instance().Free(ptr, alignment);
    }
};

struct aero_stream_provider_s : public aero::IStreamProvider {
    aero_stream_provider_vtable_t vt{};

    bool Exists(std::string_view uri) const noexcept override {
        if (!vt.exists_fn) return false;
        const std::string s(uri);
        return vt.exists_fn(vt.user_data, s.c_str());
    }
    std::unique_ptr<aero::IReadStream> OpenRead(std::string_view) const override {
        return nullptr;
    }
    bool ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const override {
        if (!vt.read_all_fn) return false;
        const std::string s(uri);
        uint8_t* buf = nullptr;
        size_t sz = 0u;
        if (!vt.read_all_fn(vt.user_data, s.c_str(), &buf, &sz) || !buf) {
            return false;
        }
        outBytes.assign(buf, buf + sz);
        if (vt.free_buffer_fn) {
            vt.free_buffer_fn(vt.user_data, buf);
        }
        return true;
    }
};

struct aero_texture_provider_s : public aero::ITextureProvider {
    aero_texture_provider_vtable_t vt{};

    bool QueryTextureInfo(std::string_view uri, aero::TextureInfo& outInfo) const override {
        if (!vt.query_info_fn) return false;
        const std::string s(uri);
        uint32_t w = 0u;
        uint32_t h = 0u;
        aero_texture_format_t fmt = AERO_TEX_RGBA8_UNORM;
        bool isSrgb = false;
        if (!vt.query_info_fn(vt.user_data, s.c_str(), &w, &h, &fmt, &isSrgb)) {
            return false;
        }
        outInfo.width = w;
        outInfo.height = h;
        outInfo.format = static_cast<aero::TextureFormat>(fmt);
        outInfo.isSrgb = isSrgb;
        return true;
    }
    bool AcquireTexture(
        std::string_view uri,
        aero::TextureLoadResult& outResult,
        const aero::DeviceCaps*) override {
        if (!vt.acquire_native_fn) return false;
        const std::string s(uri);
        aero_native_tex_handle_t nh{};
        if (!vt.acquire_native_fn(vt.user_data, s.c_str(), &nh)) {
            return false;
        }
        outResult.nativeHandle.backend = static_cast<aero::BackendKind>(nh.backend);
        outResult.nativeHandle.primary = nh.primary;
        outResult.nativeHandle.descriptor = nh.descriptor;
        outResult.nativeHandle.format = static_cast<aero::TextureFormat>(nh.format);
        outResult.nativeHandle.width = nh.width;
        outResult.nativeHandle.height = nh.height;
        outResult.nativeHandle.mipLevels = nh.mip_levels;
        outResult.nativeHandle.isSrgb = nh.is_srgb;
        outResult.nativeHandle.isPremultiplied = nh.is_premultiplied;
        outResult.nativeHandle.flipY = nh.flip_y;
        outResult.info.width = nh.width;
        outResult.info.height = nh.height;
        outResult.info.format = outResult.nativeHandle.format;
        outResult.info.isSrgb = nh.is_srgb;
        outResult.info.isPremultiplied = nh.is_premultiplied;
        outResult.info.flipY = nh.flip_y;
        outResult.info.hasNativeHandle = outResult.nativeHandle.IsValid();
        return outResult.info.hasNativeHandle;
    }
    void ReleaseTexture(std::string_view uri) noexcept override {
        if (vt.release_fn) {
            const std::string s(uri);
            vt.release_fn(vt.user_data, s.c_str());
        }
    }
};

struct aero_font_provider_s : public aero::IFontProvider {
    aero_font_provider_vtable_t vt{};

    bool LoadFontBytes(std::string_view uriOrFamily, std::vector<std::uint8_t>& outFontBytes) const override {
        if (!vt.load_font_bytes_fn) return false;
        const std::string s(uriOrFamily);
        uint8_t* buf = nullptr;
        size_t sz = 0u;
        if (!vt.load_font_bytes_fn(vt.user_data, s.c_str(), &buf, &sz) || !buf) {
            return false;
        }
        outFontBytes.assign(buf, buf + sz);
        if (vt.free_buffer_fn) {
            vt.free_buffer_fn(vt.user_data, buf);
        }
        return true;
    }
    bool ResolveSystemFont(const aero::FontRequest& request, aero::FontStreamResult& outResult) const override {
        if (LoadFontBytes(request.familyName, outResult.bytes)) {
            outResult.resolvedFamilyName = std::string(request.familyName);
            outResult.isFallback = false;
            return true;
        }
        return false;
    }
};

struct aero_audio_provider_s : public aero::IAudioProvider {
    aero_audio_provider_vtable_t vt{};

    aero::AudioVoiceHandle PlaySound(const aero::AudioTriggerDesc& desc) noexcept override {
        if (!vt.play_sound_fn) return 0u;
        const std::string s(desc.uri);
        return vt.play_sound_fn(vt.user_data, s.c_str(), desc.volume, desc.pitch, desc.pan, desc.loop);
    }
    void StopSound(aero::AudioVoiceHandle voice) noexcept override {
        if (vt.stop_sound_fn) vt.stop_sound_fn(vt.user_data, voice);
    }
    void StopAll() noexcept override {
        if (vt.stop_all_fn) vt.stop_all_fn(vt.user_data);
    }
    void SetMasterVolume(float volume) noexcept override {
        if (vt.set_master_volume_fn) vt.set_master_volume_fn(vt.user_data, volume);
    }
};

namespace {

class CustomRenderDeviceAdapter final : public aero::IRenderDevice {
public:
    explicit CustomRenderDeviceAdapter(const aero_render_device_vtable_t& vt) : vt_(vt) {
        caps_.ndcYUp = vt.caps.ndc_y_up;
        caps_.ndcZZeroToOne = vt.caps.ndc_z_zero_to_one;
        caps_.textureOriginTopLeft = vt.caps.texture_origin_top_left;
        caps_.supportsDynamicRendering = vt.caps.supports_dynamic_rendering;
        caps_.supportsBindless = vt.caps.supports_bindless;
        caps_.supportsHdrScRgb = vt.caps.supports_hdr_scrgb;
        caps_.supportsHdrPq10 = vt.caps.supports_hdr_pq10;
        caps_.supportsPersistentMap = vt.caps.supports_persistent_map;
        caps_.supportsCustomShaders = vt.caps.supports_custom_shaders;
        caps_.maxFramesInFlight = vt.caps.max_frames_in_flight > 0u ? vt.caps.max_frames_in_flight : 3u;
        caps_.maxTextureSize = vt.caps.max_texture_size > 0u ? vt.caps.max_texture_size : 4096u;
    }

    aero::BackendKind Kind() const noexcept override {
        return static_cast<aero::BackendKind>(vt_.backend);
    }
    const aero::DeviceCaps& Caps() const noexcept override { return caps_; }

    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) override {
        ++frameGen_;
        if (vt_.begin_frame) vt_.begin_frame(vt_.user_data, frameNumber, frameInFlightIndex);
    }
    std::uint64_t BeginFrameGeneration() const noexcept override { return frameGen_; }
    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) override {
        outByteOffset = 0u;
        if (!vt_.map_vertices) return nullptr;
        size_t off = 0u;
        void* p = vt_.map_vertices(vt_.user_data, byteCount, &off);
        outByteOffset = off;
        return p;
    }
    void UnmapVertices() override {
        if (vt_.unmap_vertices) vt_.unmap_vertices(vt_.user_data);
    }
    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) override {
        outFloatOffset = 0u;
        if (!vt_.map_clip_w) return nullptr;
        size_t off = 0u;
        float* p = vt_.map_clip_w(vt_.user_data, floatCount, &off);
        outFloatOffset = off;
        return p;
    }
    void UnmapClipW() override {
        if (vt_.unmap_clip_w) vt_.unmap_clip_w(vt_.user_data);
    }
    void EndFrame() override {
        if (vt_.end_frame) vt_.end_frame(vt_.user_data);
    }
    aero::TextureHandle CreateTexture(const aero::TextureDesc& desc, const void* initialData) override {
        if (!vt_.create_texture) return aero::TextureHandle::Invalid();
        aero_texture_desc_t cd{};
        cd.width = desc.width;
        cd.height = desc.height;
        cd.mip_levels = desc.mipLevels;
        cd.format = static_cast<aero_texture_format_t>(desc.format);
        cd.is_dynamic = desc.isDynamic;
        cd.is_srgb = desc.isSrgb;
        cd.debug_name = desc.debugName;
        return aero::TextureHandle{vt_.create_texture(vt_.user_data, &cd, initialData)};
    }
    void UpdateTextureRegion(aero::TextureHandle tex, const aero::RectU32& region, const void* data, std::uint32_t rowPitch) override {
        if (!vt_.update_texture_region) return;
        aero_rect_u32_t cr{region.x, region.y, region.width, region.height};
        vt_.update_texture_region(vt_.user_data, tex.id, &cr, data, rowPitch);
    }
    aero::TextureHandle WrapExternalTexture(const aero::NativeTextureHandle& ext) override {
        if (!vt_.wrap_external_texture) return aero::TextureHandle::Invalid();
        aero_native_tex_handle_t ce{};
        ce.backend = static_cast<aero_backend_kind_t>(ext.backend);
        ce.primary = ext.primary;
        ce.descriptor = ext.descriptor;
        ce.format = static_cast<aero_texture_format_t>(ext.format);
        ce.width = ext.width;
        ce.height = ext.height;
        ce.mip_levels = ext.mipLevels;
        ce.is_srgb = ext.isSrgb;
        ce.is_premultiplied = ext.isPremultiplied;
        ce.flip_y = ext.flipY;
        return aero::TextureHandle{vt_.wrap_external_texture(vt_.user_data, &ce)};
    }
    void DestroyTexture(aero::TextureHandle tex) noexcept override {
        if (vt_.destroy_texture) vt_.destroy_texture(vt_.user_data, tex.id);
    }
    aero::RenderTargetHandle CreateRenderTarget(const aero::RenderTargetDesc& desc) override {
        if (!vt_.create_render_target) return aero::RenderTargetHandle::Invalid();
        aero_render_target_desc_t cd{};
        cd.width = desc.width;
        cd.height = desc.height;
        cd.format = static_cast<aero_texture_format_t>(desc.format);
        cd.sample_count = desc.sampleCount;
        cd.output_encoding = static_cast<aero_color_encoding_t>(desc.outputEncoding);
        cd.paper_white_nits = desc.paperWhiteNits;
        cd.is_external_backbuffer = desc.isExternalBackbuffer;
        cd.native_target_view = desc.nativeTargetView;
        cd.debug_name = desc.debugName;
        return aero::RenderTargetHandle{vt_.create_render_target(vt_.user_data, &cd)};
    }
    aero::TextureHandle GetRenderTargetTexture(aero::RenderTargetHandle rt) const noexcept override {
        if (!vt_.get_render_target_texture) return aero::TextureHandle::Invalid();
        return aero::TextureHandle{vt_.get_render_target_texture(vt_.user_data, rt.id)};
    }
    void DestroyRenderTarget(aero::RenderTargetHandle rt) noexcept override {
        if (vt_.destroy_render_target) vt_.destroy_render_target(vt_.user_data, rt.id);
    }
    aero::CustomShaderHandle RegisterCustomShader(const aero::CustomShaderPackage&) override {
        return aero::CustomShaderHandle::Invalid();
    }
    void UnregisterCustomShader(aero::CustomShaderHandle) noexcept override {}
    void BeginOffscreenPass(const aero::NativeCommandContext& ctx, aero::RenderTargetHandle rt, const aero::ClearDesc& clear) override {
        if (!vt_.begin_offscreen_pass) return;
        aero_native_cmd_ctx_t cc{
            static_cast<aero_backend_kind_t>(ctx.backend),
            ctx.commandList,
            ctx.extraContext,
            ctx.frameInFlight};
        aero_clear_desc_t cl{
            {clear.color.r, clear.color.g, clear.color.b, clear.color.a},
            clear.clearColor};
        vt_.begin_offscreen_pass(vt_.user_data, &cc, rt.id, &cl);
    }
    void EndOffscreenPass(const aero::NativeCommandContext& ctx, aero::RenderTargetHandle rt) override {
        if (!vt_.end_offscreen_pass) return;
        aero_native_cmd_ctx_t cc{
            static_cast<aero_backend_kind_t>(ctx.backend),
            ctx.commandList,
            ctx.extraContext,
            ctx.frameInFlight};
        vt_.end_offscreen_pass(vt_.user_data, &cc, rt.id);
    }
    void CopyBackdropRegion(const aero::NativeCommandContext& ctx, aero::TextureHandle src, const aero::RectU32& rect, aero::RenderTargetHandle dstRt) override {
        if (!vt_.copy_backdrop_region) return;
        aero_native_cmd_ctx_t cc{
            static_cast<aero_backend_kind_t>(ctx.backend),
            ctx.commandList,
            ctx.extraContext,
            ctx.frameInFlight};
        aero_rect_u32_t cr{rect.x, rect.y, rect.width, rect.height};
        vt_.copy_backdrop_region(vt_.user_data, &cc, src.id, &cr, dstRt.id);
    }
    void DrawBatch(const aero::NativeCommandContext&, const aero::RenderBatchCommand&) override {}

private:
    aero_render_device_vtable_t vt_{};
    aero::DeviceCaps caps_{};
    std::uint64_t frameGen_ = 0u;
};

struct HandleRegistry {
    std::mutex mutex;
    std::unordered_set<aero_device_t> devices;
    std::unordered_set<aero_view_t> views;
    std::unordered_set<aero_frame_packet_t> packets;
    std::unordered_set<aero_bus_t> buses;
    std::unordered_set<aero_allocator_t> allocators;
    std::unordered_set<aero_stream_provider_t> streams;
    std::unordered_set<aero_texture_provider_t> textures;
    std::unordered_set<aero_font_provider_t> fonts;
    std::unordered_set<aero_audio_provider_t> audios;
};

HandleRegistry& Registry() {
    static HandleRegistry reg;
    return reg;
}

thread_local std::string tlsLastError;

aero_result_t SetErr(aero_result_t code, std::string_view msg) {
    tlsLastError.assign(msg);
    return code;
}

aero_result_t FromBusResult(aero::UiBusResult r) {
    switch (r) {
        case aero::UiBusResult::Ok: return AERO_RESULT_OK;
        case aero::UiBusResult::InvalidArg: return SetErr(AERO_RESULT_INVALID_ARG, "Invalid UiDataBus argument");
        case aero::UiBusResult::UnknownSlot: return SetErr(AERO_RESULT_NOT_FOUND, "Unknown UiDataBus slot");
        case aero::UiBusResult::TypeMismatch: return SetErr(AERO_RESULT_TYPE_MISMATCH, "UiDataBus slot type mismatch");
        case aero::UiBusResult::SizeMismatch: return SetErr(AERO_RESULT_SIZE_MISMATCH, "UiDataBus slot size mismatch");
        case aero::UiBusResult::InvalidUtf8: return SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 string");
    }
    return AERO_RESULT_INTERNAL_ERROR;
}

template <typename T>
bool IsLiveHandle(const std::unordered_set<T>& set, T handle) {
    return handle != nullptr && set.find(handle) != set.end();
}

aero_input_dispatch_result_t ToCInputResult(aero::InputDispatchResult r) noexcept {
    aero_input_dispatch_result_t out{};
    out.consumed = r.consumed;
    out.cursor = static_cast<aero_cursor_kind_t>(r.cursor);
    return out;
}

aero::NativeCommandContext ToCppCmdCtx(const aero_native_cmd_ctx_t* c) noexcept {
    aero::NativeCommandContext ctx{};
    if (c) {
        ctx.backend = static_cast<aero::BackendKind>(c->backend);
        ctx.commandList = c->command_list;
        ctx.extraContext = c->extra_context;
        ctx.frameInFlight = c->frame_in_flight;
    }
    return ctx;
}

} // namespace

uint32_t aero_c_api_version(void) {
    return AERO_C_API_VERSION;
}

const char* aero_get_last_error(void) {
    return tlsLastError.c_str();
}

aero_device_t aero_device_create_software(void) {
    auto sw = std::make_shared<aero::SoftwareRenderDevice>();
    auto* dev = new aero_device_s();
    dev->sw = sw.get();
    dev->ptr = sw.get();
    dev->owned = std::move(sw);
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().devices.insert(dev);
    return dev;
}

aero_device_t aero_device_create_custom(const aero_render_device_vtable_t* vtable) {
    if (!vtable) {
        (void)SetErr(AERO_RESULT_INVALID_ARG, "Null custom device vtable");
        return nullptr;
    }
    auto custom = std::make_shared<CustomRenderDeviceAdapter>(*vtable);
    auto* dev = new aero_device_s();
    dev->ptr = custom.get();
    dev->owned = std::move(custom);
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().devices.insert(dev);
    return dev;
}

aero_device_t aero_device_wrap_cpp(void* cpp_render_device_ptr) {
    if (!cpp_render_device_ptr) {
        (void)SetErr(AERO_RESULT_INVALID_ARG, "Null C++ IRenderDevice pointer");
        return nullptr;
    }
    auto* dev = new aero_device_s();
    dev->ptr = static_cast<aero::IRenderDevice*>(cpp_render_device_ptr);
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().devices.insert(dev);
    return dev;
}

void aero_device_destroy(aero_device_t device) {
    if (!device) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().devices.erase(device) == 0u) return;
    }
    delete device;
}

aero_result_t aero_device_get_caps(aero_device_t device, aero_device_caps_t* out_caps) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    if (!out_caps) return SetErr(AERO_RESULT_INVALID_ARG, "Null out_caps");
    std::lock_guard<std::mutex> lock(Registry().mutex);
    if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
        return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
    }
    const aero::DeviceCaps& c = device->ptr->Caps();
    out_caps->ndc_y_up = c.ndcYUp;
    out_caps->ndc_z_zero_to_one = c.ndcZZeroToOne;
    out_caps->texture_origin_top_left = c.textureOriginTopLeft;
    out_caps->supports_dynamic_rendering = c.supportsDynamicRendering;
    out_caps->supports_bindless = c.supportsBindless;
    out_caps->supports_hdr_scrgb = c.supportsHdrScRgb;
    out_caps->supports_hdr_pq10 = c.supportsHdrPq10;
    out_caps->supports_persistent_map = c.supportsPersistentMap;
    out_caps->supports_custom_shaders = c.supportsCustomShaders;
    out_caps->max_frames_in_flight = c.maxFramesInFlight;
    out_caps->max_texture_size = c.maxTextureSize;
    return AERO_RESULT_OK;
}

aero_result_t aero_device_begin_frame(aero_device_t device, uint64_t frame_number, uint32_t frame_in_flight) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    aero::IRenderDevice* d = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
        }
        d = device->ptr;
    }
    d->BeginFrame(frame_number, frame_in_flight);
    return AERO_RESULT_OK;
}

aero_result_t aero_device_end_frame(aero_device_t device) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    aero::IRenderDevice* d = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
        }
        d = device->ptr;
    }
    d->EndFrame();
    return AERO_RESULT_OK;
}

aero_result_t aero_device_create_render_target(aero_device_t device, const aero_render_target_desc_t* desc, uint64_t* out_rt_id) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    if (!desc || !out_rt_id) return SetErr(AERO_RESULT_INVALID_ARG, "Null arg");
    aero::IRenderDevice* d = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
        }
        d = device->ptr;
    }
    aero::RenderTargetDesc rtd{};
    rtd.width = desc->width;
    rtd.height = desc->height;
    rtd.format = static_cast<aero::TextureFormat>(desc->format);
    rtd.sampleCount = desc->sample_count > 0u ? desc->sample_count : 1u;
    rtd.outputEncoding = static_cast<aero::OutputColorEncoding>(desc->output_encoding);
    rtd.paperWhiteNits = desc->paper_white_nits > 0.0f ? desc->paper_white_nits : 80.0f;
    rtd.isExternalBackbuffer = desc->is_external_backbuffer;
    rtd.nativeTargetView = desc->native_target_view;
    rtd.debugName = desc->debug_name;
    const aero::RenderTargetHandle h = d->CreateRenderTarget(rtd);
    *out_rt_id = h.id;
    return h.IsValid() ? AERO_RESULT_OK : SetErr(AERO_RESULT_INTERNAL_ERROR, "CreateRenderTarget failed");
}

aero_result_t aero_device_get_render_target_texture(aero_device_t device, uint64_t rt_id, uint64_t* out_tex_id) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    if (!out_tex_id) return SetErr(AERO_RESULT_INVALID_ARG, "Null out_tex_id");
    aero::IRenderDevice* d = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
        }
        d = device->ptr;
    }
    const aero::TextureHandle th = d->GetRenderTargetTexture(aero::RenderTargetHandle{rt_id});
    *out_tex_id = th.id;
    return th.IsValid() ? AERO_RESULT_OK : SetErr(AERO_RESULT_NOT_FOUND, "Invalid render target");
}

aero_result_t aero_device_destroy_render_target(aero_device_t device, uint64_t rt_id) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    aero::IRenderDevice* d = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->ptr) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle");
        }
        d = device->ptr;
    }
    d->DestroyRenderTarget(aero::RenderTargetHandle{rt_id});
    return AERO_RESULT_OK;
}

aero_result_t aero_device_readback_software_rt(
    aero_device_t device,
    uint64_t rt_id,
    uint8_t* out_rgba8,
    size_t buffer_bytes,
    uint32_t* out_width,
    uint32_t* out_height) {
    if (!device) return SetErr(AERO_RESULT_NULL_HANDLE, "Null device handle");
    if (!out_rgba8) return SetErr(AERO_RESULT_INVALID_ARG, "Null out_rgba8");
    aero::SoftwareRenderDevice* sw = nullptr;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (!IsLiveHandle(Registry().devices, device) || !device->sw) {
            return SetErr(AERO_RESULT_INVALID_HANDLE, "Not a software device");
        }
        sw = device->sw;
    }
    std::vector<std::uint8_t> pixels;
    std::uint32_t w = 0u;
    std::uint32_t h = 0u;
    if (!sw->ReadbackRenderTargetRgba8(aero::RenderTargetHandle{rt_id}, pixels, w, h)) {
        return SetErr(AERO_RESULT_NOT_FOUND, "Software RT readback failed");
    }
    if (out_width) *out_width = w;
    if (out_height) *out_height = h;
    if (buffer_bytes < pixels.size()) {
        return SetErr(AERO_RESULT_SIZE_MISMATCH, "Output buffer too small");
    }
    std::memcpy(out_rgba8, pixels.data(), pixels.size());
    return AERO_RESULT_OK;
}

aero_view_t aero_view_create(const aero_view_config_t* config) {
    aero::ViewConfig vc{};
    if (config) {
        if (config->device) {
            std::lock_guard<std::mutex> lock(Registry().mutex);
            if (!IsLiveHandle(Registry().devices, config->device) || !config->device->ptr) {
                (void)SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid device handle in view config");
                return nullptr;
            }
            if (config->device->owned) {
                vc.device = config->device->owned;
            } else {
                vc.nonOwningDevice = config->device->ptr;
            }
        }
        if (config->viewport_width > 0u) vc.viewportWidth = config->viewport_width;
        if (config->viewport_height > 0u) vc.viewportHeight = config->viewport_height;
        if (config->dpi_scale > 0.0f) vc.dpiScale = config->dpi_scale;
        vc.outputEncoding = static_cast<aero::OutputColorEncoding>(config->output_encoding);
        if (config->paper_white_nits > 0.0f) vc.paperWhiteNits = config->paper_white_nits;
        vc.clearColor = aero::Color{
            config->clear_color.r,
            config->clear_color.g,
            config->clear_color.b,
            config->clear_color.a};
        vc.clearMainTarget = config->clear_main_target;
        if (config->entry_class_name) {
            if (!aero::UiDataBus::IsValidUtf8(config->entry_class_name)) {
                (void)SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 entry_class_name");
                return nullptr;
            }
            vc.entryClassName = config->entry_class_name;
        }
        if (config->entry_function_name) {
            if (!aero::UiDataBus::IsValidUtf8(config->entry_function_name)) {
                (void)SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 entry_function_name");
                return nullptr;
            }
            vc.entryFunctionName = config->entry_function_name;
        }
    }
    auto* v = new aero_view_s();
    v->view = aero::CreateView(vc);
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().views.insert(v);
    return v;
}

void aero_view_destroy(aero_view_t view) {
    if (!view) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().views.erase(view) == 0u) return;
    }
    delete view;
}

static aero::IView* LookupView(aero_view_t view, aero_result_t* outErr = nullptr) {
    if (!view) {
        if (outErr) *outErr = SetErr(AERO_RESULT_NULL_HANDLE, "Null view handle");
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(Registry().mutex);
    if (!IsLiveHandle(Registry().views, view) || !view->view) {
        if (outErr) *outErr = SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid view handle");
        return nullptr;
    }
    return view->view.get();
}

aero_result_t aero_view_load_arbc(aero_view_t view, const void* data, size_t size, const char* entry_hint) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    if (!data || size == 0u) return SetErr(AERO_RESULT_INVALID_ARG, "Empty ARBC buffer");
    if (entry_hint && !aero::UiDataBus::IsValidUtf8(entry_hint)) {
        return SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 entry_hint");
    }
    const bool ok = v->LoadArbc(data, size, entry_hint ? std::string_view(entry_hint) : std::string_view{});
    return ok ? AERO_RESULT_OK : SetErr(AERO_RESULT_INTERNAL_ERROR, v->LastError());
}

aero_result_t aero_view_load_arbc_file(aero_view_t view, const char* file_path, const char* entry_hint) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    if (!file_path || file_path[0] == '\0') return SetErr(AERO_RESULT_INVALID_ARG, "Null or empty file_path");
    if (!aero::UiDataBus::IsValidUtf8(file_path)) {
        return SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 file_path");
    }
    if (entry_hint && !aero::UiDataBus::IsValidUtf8(entry_hint)) {
        return SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 entry_hint");
    }
    const bool ok = v->LoadArbcFile(
        std::filesystem::u8path(file_path),
        entry_hint ? std::string_view(entry_hint) : std::string_view{});
    return ok ? AERO_RESULT_OK : SetErr(AERO_RESULT_INTERNAL_ERROR, v->LastError());
}

aero_result_t aero_view_resize(aero_view_t view, uint32_t width, uint32_t height, float dpi_scale) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    if (width == 0u || height == 0u) return SetErr(AERO_RESULT_INVALID_ARG, "Width and height must be > 0");
    v->Resize(width, height, dpi_scale > 0.0f ? dpi_scale : 1.0f);
    return AERO_RESULT_OK;
}

aero_result_t aero_view_set_output_color_encoding(aero_view_t view, aero_color_encoding_t encoding, float paper_white_nits) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    v->SetOutputColorEncoding(static_cast<aero::OutputColorEncoding>(encoding), paper_white_nits > 0.0f ? paper_white_nits : 80.0f);
    return AERO_RESULT_OK;
}

aero_result_t aero_view_set_clear_color(aero_view_t view, aero_color_t color, bool clear_main_target) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    v->SetClearColor(aero::Color{color.r, color.g, color.b, color.a}, clear_main_target);
    return AERO_RESULT_OK;
}

aero_result_t aero_view_update(aero_view_t view, double dt_seconds) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    v->Update(dt_seconds);
    return AERO_RESULT_OK;
}

aero_frame_packet_t aero_view_build_frame_packet(aero_view_t view) {
    aero::IView* v = LookupView(view);
    if (!v) return nullptr;
    auto pkt = v->BuildRenderPacket();
    if (!pkt) return nullptr;
    auto* wrap = new aero_frame_packet_s();
    wrap->packet = std::move(pkt);
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().packets.insert(wrap);
    return wrap;
}

void aero_frame_packet_destroy(aero_frame_packet_t packet) {
    if (!packet) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().packets.erase(packet) == 0u) return;
    }
    delete packet;
}

bool aero_view_needs_offscreen(aero_view_t view) {
    aero::IView* v = LookupView(view);
    return v ? v->NeedsOffscreen() : false;
}

aero_result_t aero_view_render_offscreen(aero_view_t view, const aero_native_cmd_ctx_t* cmd_ctx, uint64_t opt_scene_color_tex_id) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    v->RenderOffscreen(ToCppCmdCtx(cmd_ctx), aero::TextureHandle{opt_scene_color_tex_id});
    return AERO_RESULT_OK;
}

aero_result_t aero_view_render_main_pass(aero_view_t view, const aero_native_cmd_ctx_t* cmd_ctx, uint64_t target_rt_id) {
    aero_result_t err = AERO_RESULT_OK;
    aero::IView* v = LookupView(view, &err);
    if (!v) return err;
    v->RenderMainPass(ToCppCmdCtx(cmd_ctx), aero::RenderTargetHandle{target_rt_id});
    return AERO_RESULT_OK;
}

aero_result_t aero_view_attach_bus(aero_view_t view, aero_bus_t bus) {
    if (!view) return SetErr(AERO_RESULT_NULL_HANDLE, "Null view handle");
    std::lock_guard<std::mutex> lock(Registry().mutex);
    if (!IsLiveHandle(Registry().views, view)) return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid view handle");
    if (bus && !IsLiveHandle(Registry().buses, bus)) return SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid bus handle");
    view->attachedBus = bus;
    return AERO_RESULT_OK;
}

aero_input_dispatch_result_t aero_view_inject_pointer_move(
    aero_view_t view, float x, float y, uint8_t modifiers, uint32_t pointer_id) {
    aero::IView* v = LookupView(view);
    if (!v) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectPointerMove(x, y, modifiers, pointer_id));
}

aero_input_dispatch_result_t aero_view_inject_pointer_button(
    aero_view_t view, float x, float y, aero_pointer_button_t button, bool is_down, uint8_t modifiers, uint32_t pointer_id) {
    aero::IView* v = LookupView(view);
    if (!v) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectPointerButton(x, y, static_cast<aero::PointerButton>(button), is_down, modifiers, pointer_id));
}

aero_input_dispatch_result_t aero_view_inject_mouse_wheel(
    aero_view_t view, float x, float y, float delta_x, float delta_y, uint8_t modifiers) {
    aero::IView* v = LookupView(view);
    if (!v) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectMouseWheel(x, y, delta_x, delta_y, modifiers));
}

aero_input_dispatch_result_t aero_view_inject_key(
    aero_view_t view, aero_key_code_t key, bool is_down, uint8_t modifiers) {
    aero::IView* v = LookupView(view);
    if (!v) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectKey(static_cast<aero::KeyCode>(key), is_down, modifiers));
}

aero_input_dispatch_result_t aero_view_inject_text_input(aero_view_t view, const char* utf8_text) {
    aero::IView* v = LookupView(view);
    if (!v || !utf8_text) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    if (!aero::UiDataBus::IsValidUtf8(utf8_text)) {
        (void)SetErr(AERO_RESULT_INVALID_UTF8, "Invalid UTF-8 text input");
        return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    }
    return ToCInputResult(v->InjectTextInput(utf8_text));
}

aero_input_dispatch_result_t aero_view_inject_gamepad_button(
    aero_view_t view, aero_gamepad_button_t button, bool is_down, uint32_t gamepad_index) {
    aero::IView* v = LookupView(view);
    if (!v) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectGamepadButton(static_cast<aero::GamepadButton>(button), is_down, gamepad_index));
}

aero_input_dispatch_result_t aero_view_inject_gamepad_axes(
    aero_view_t view, const aero_gamepad_state_t* state) {
    aero::IView* v = LookupView(view);
    if (!v || !state) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(v->InjectGamepadAxes(
        state->left_x, state->left_y, state->right_x, state->right_y, state->dt_seconds, state->gamepad_index));
}

aero_input_dispatch_result_t aero_view_inject_world_ray_uv(
    aero_view_t view,
    float u,
    float v,
    aero_pointer_button_t button,
    bool is_down,
    uint8_t modifiers,
    uint32_t pointer_id,
    bool is_button_transition) {
    aero::IView* iv = LookupView(view);
    if (!iv) return aero_input_dispatch_result_t{false, AERO_CURSOR_ARROW};
    return ToCInputResult(iv->InjectWorldRayUv(
        u, v, static_cast<aero::PointerButton>(button), is_down, modifiers, pointer_id, is_button_transition));
}

bool aero_view_wants_mouse_capture(aero_view_t view) {
    aero::IView* v = LookupView(view);
    return v ? v->WantsMouseCapture() : false;
}

bool aero_view_has_text_input_focus(aero_view_t view) {
    aero::IView* v = LookupView(view);
    return v ? v->HasTextInputFocus() : false;
}

bool aero_view_move_focus(aero_view_t view, aero_focus_direction_t direction) {
    aero::IView* v = LookupView(view);
    return v ? v->MoveFocus(static_cast<aero::FocusDirection>(direction)) : false;
}

aero_bus_t aero_bus_create(void) {
    auto* b = new aero_bus_s();
    std::lock_guard<std::mutex> lock(Registry().mutex);
    Registry().buses.insert(b);
    return b;
}

void aero_bus_destroy(aero_bus_t bus) {
    if (!bus) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().buses.erase(bus) == 0u) return;
    }
    delete bus;
}

static aero::UiDataBus* LookupBus(aero_bus_t bus, aero_result_t* outErr = nullptr) {
    if (!bus) {
        if (outErr) *outErr = SetErr(AERO_RESULT_NULL_HANDLE, "Null bus handle");
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(Registry().mutex);
    if (!IsLiveHandle(Registry().buses, bus)) {
        if (outErr) *outErr = SetErr(AERO_RESULT_INVALID_HANDLE, "Invalid bus handle");
        return nullptr;
    }
    return &bus->bus;
}

aero_result_t aero_bus_define_slot(
    aero_bus_t bus, uint32_t slot_id, const char* name, aero_data_slot_kind_t kind, size_t struct_bytes, uint64_t type_tag) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    if (!b) return err;
    if (!name) return SetErr(AERO_RESULT_INVALID_ARG, "Null slot name");
    return FromBusResult(b->DefineSlot(slot_id, name, static_cast<aero::UiDataSlotKind>(kind), struct_bytes, type_tag));
}

aero_result_t aero_bus_push_bool(aero_bus_t bus, uint32_t slot_id, bool value) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushBool(slot_id, value)) : err;
}

aero_result_t aero_bus_push_int32(aero_bus_t bus, uint32_t slot_id, int32_t value) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushInt32(slot_id, value)) : err;
}

aero_result_t aero_bus_push_int64(aero_bus_t bus, uint32_t slot_id, int64_t value) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushInt64(slot_id, value)) : err;
}

aero_result_t aero_bus_push_float(aero_bus_t bus, uint32_t slot_id, float value) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushFloat(slot_id, value)) : err;
}

aero_result_t aero_bus_push_double(aero_bus_t bus, uint32_t slot_id, double value) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushDouble(slot_id, value)) : err;
}

aero_result_t aero_bus_push_vec2(aero_bus_t bus, uint32_t slot_id, float x, float y) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushVec2(slot_id, x, y)) : err;
}

aero_result_t aero_bus_push_vec3(aero_bus_t bus, uint32_t slot_id, float x, float y, float z) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushVec3(slot_id, x, y, z)) : err;
}

aero_result_t aero_bus_push_vec4(aero_bus_t bus, uint32_t slot_id, float x, float y, float z, float w) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushVec4(slot_id, x, y, z, w)) : err;
}

aero_result_t aero_bus_push_string(aero_bus_t bus, uint32_t slot_id, const char* utf8_str) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    if (!b) return err;
    if (!utf8_str) return SetErr(AERO_RESULT_INVALID_ARG, "Null string");
    return FromBusResult(b->PushString(slot_id, utf8_str));
}

aero_result_t aero_bus_push_struct(
    aero_bus_t bus, uint32_t slot_id, const void* data, size_t byte_size, uint64_t type_tag) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->PushStruct(slot_id, data, byte_size, type_tag)) : err;
}

aero_result_t aero_bus_read_struct(
    aero_bus_t bus, uint32_t slot_id, void* out_data, size_t byte_size, uint64_t* out_revision, uint64_t expected_type_tag) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    return b ? FromBusResult(b->ReadStruct(slot_id, out_data, byte_size, out_revision, expected_type_tag)) : err;
}

aero_result_t aero_bus_set_event_callback(aero_bus_t bus, aero_bus_event_callback_fn callback, void* user_data) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    if (!b) return err;
    if (!callback) {
        b->SetEventCallback({});
        return AERO_RESULT_OK;
    }
    b->SetEventCallback([callback, user_data](const aero::UiBusEvent& cppEv) {
        aero_bus_event_t cEv{};
        cEv.event_id = cppEv.eventId;
        cEv.payload_size = cppEv.payloadSize;
        std::memcpy(cEv.name, cppEv.name.data(), sizeof(cEv.name));
        std::memcpy(cEv.payload, cppEv.payload.data(), sizeof(cEv.payload));
        callback(&cEv, user_data);
    });
    return AERO_RESULT_OK;
}

aero_result_t aero_bus_emit_event(
    aero_bus_t bus, uint32_t event_id, const char* name, const void* payload, size_t payload_size) {
    aero_result_t err = AERO_RESULT_OK;
    aero::UiDataBus* b = LookupBus(bus, &err);
    if (!b) return err;
    if (!name) return SetErr(AERO_RESULT_INVALID_ARG, "Null event name");
    return FromBusResult(b->EmitEvent(event_id, name, payload, payload_size));
}

bool aero_bus_poll_event(aero_bus_t bus, aero_bus_event_t* out_event) {
    aero::UiDataBus* b = LookupBus(bus);
    if (!b || !out_event) return false;
    aero::UiBusEvent cppEv{};
    if (!b->PollEvent(cppEv)) return false;
    out_event->event_id = cppEv.eventId;
    out_event->payload_size = cppEv.payloadSize;
    std::memcpy(out_event->name, cppEv.name.data(), sizeof(out_event->name));
    std::memcpy(out_event->payload, cppEv.payload.data(), sizeof(out_event->payload));
    return true;
}

aero_allocator_t aero_allocator_register(const aero_allocator_vtable_t* vtable) {
    if (!vtable) return nullptr;
    auto* a = new aero_allocator_s();
    a->vt = *vtable;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().allocators.insert(a);
    }
    aero::SetGlobalAllocator(a);
    return a;
}

void aero_allocator_reset_default(aero_allocator_t handle) {
    aero::SetGlobalAllocator(nullptr);
    if (!handle) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().allocators.erase(handle) == 0u) return;
    }
    delete handle;
}

static aero::UIResourceStore* ResolveStore(aero_view_t opt_view) {
    if (opt_view) {
        aero::IView* v = LookupView(opt_view);
        if (v && v->ResourceStore()) return v->ResourceStore();
    }
    return &aero::UIResourceStore::Default();
}

aero_stream_provider_t aero_stream_provider_register(aero_view_t opt_view, const aero_stream_provider_vtable_t* vtable) {
    if (!vtable) return nullptr;
    auto* p = new aero_stream_provider_s();
    p->vt = *vtable;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().streams.insert(p);
    }
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetStreamProvider(p);
    }
    return p;
}

void aero_stream_provider_reset_default(aero_view_t opt_view, aero_stream_provider_t handle) {
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetStreamProvider(&aero::FileStreamProvider::Default());
    }
    if (!handle) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().streams.erase(handle) == 0u) return;
    }
    delete handle;
}

aero_texture_provider_t aero_texture_provider_register(aero_view_t opt_view, const aero_texture_provider_vtable_t* vtable) {
    if (!vtable) return nullptr;
    auto* p = new aero_texture_provider_s();
    p->vt = *vtable;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().textures.insert(p);
    }
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetTextureProvider(p);
    }
    return p;
}

void aero_texture_provider_reset_default(aero_view_t opt_view, aero_texture_provider_t handle) {
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetTextureProvider(&aero::DefaultTextureProvider::Instance());
    }
    if (!handle) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().textures.erase(handle) == 0u) return;
    }
    delete handle;
}

aero_font_provider_t aero_font_provider_register(aero_view_t opt_view, const aero_font_provider_vtable_t* vtable) {
    if (!vtable) return nullptr;
    auto* p = new aero_font_provider_s();
    p->vt = *vtable;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().fonts.insert(p);
    }
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetFontProvider(p);
    }
    return p;
}

void aero_font_provider_reset_default(aero_view_t opt_view, aero_font_provider_t handle) {
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetFontProvider(&aero::DefaultFontProvider::Instance());
    }
    if (!handle) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().fonts.erase(handle) == 0u) return;
    }
    delete handle;
}

aero_audio_provider_t aero_audio_provider_register(aero_view_t opt_view, const aero_audio_provider_vtable_t* vtable) {
    if (!vtable) return nullptr;
    auto* p = new aero_audio_provider_s();
    p->vt = *vtable;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        Registry().audios.insert(p);
    }
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetAudioProvider(p);
    }
    return p;
}

void aero_audio_provider_reset_default(aero_view_t opt_view, aero_audio_provider_t handle) {
    if (aero::UIResourceStore* st = ResolveStore(opt_view)) {
        st->SetAudioProvider(&aero::NullAudioProvider::Instance());
    }
    if (!handle) return;
    {
        std::lock_guard<std::mutex> lock(Registry().mutex);
        if (Registry().audios.erase(handle) == 0u) return;
    }
    delete handle;
}

static void RegisterCApiPackAssets(const aero::AeroResourcePackView& pack, aero::UIResourceStore* st) {
    if (!st) return;
    static aero::PackAwareStreamProvider sGlobalPackStream(
        &aero::AeroResourceRegistry::Global(), &aero::FileStreamProvider::Default());
    if (st->StreamProvider() == nullptr || st->StreamProvider() == &aero::FileStreamProvider::Default()) {
        st->SetStreamProvider(&sGlobalPackStream);
    }
    const std::uint32_t count = pack.EntryCount();
    const aero::AeroResourceEntry* entries = pack.EntriesData();
    for (std::uint32_t i = 0u; entries && i < count; ++i) {
        const aero::AeroResourceEntry& e = entries[i];
        if (e.kind == static_cast<std::uint8_t>(aero::AeroResKind::Font)) {
            const std::uint8_t* ptr = nullptr;
            std::size_t sz = 0u;
            if (pack.TryGetZeroCopyPayload(e, ptr, sz) && ptr && sz > 0u) {
                (void)st->Fonts().LoadTrueTypeFontFromMemory(ptr, sz);
            }
        } else if (e.kind == static_cast<std::uint8_t>(aero::AeroResKind::MtsdfPack)) {
            const std::uint8_t* ptr = nullptr;
            std::size_t sz = 0u;
            if (pack.TryGetZeroCopyPayload(e, ptr, sz) && ptr && sz > 0u) {
                std::vector<aero::AxbMtsdfPathEntry> mtsdf;
                if (aero::DecodeMtsdfPackPayload(ptr, sz, mtsdf)) {
                    for (const auto& me : mtsdf) st->RegisterMtsdfPath(me);
                }
            }
        }
    }
}

aero_result_t aero_view_mount_resource_pack_file(
    aero_view_t opt_view,
    const char* utf8_pack_path,
    const char* opt_assembly_alias,
    bool is_app_primary) {
    if (!utf8_pack_path || utf8_pack_path[0] == '\0') {
        return AERO_RESULT_INVALID_ARG;
    }
    auto view = aero::AeroResourcePackView::MountFromFile(std::filesystem::path(utf8_pack_path));
    if (!view) {
        return AERO_RESULT_NOT_FOUND;
    }
    RegisterCApiPackAssets(*view, ResolveStore(opt_view));
    aero::AeroResourceRegistry::Global().MountPack(
        std::move(view),
        opt_assembly_alias ? std::string_view(opt_assembly_alias) : std::string_view{},
        is_app_primary,
        opt_view);
    return AERO_RESULT_OK;
}

aero_result_t aero_view_mount_resource_pack_memory(
    aero_view_t opt_view,
    const void* arpk_bytes,
    size_t byte_size,
    const char* opt_assembly_alias,
    bool is_app_primary) {
    if (!arpk_bytes || byte_size == 0u) {
        return AERO_RESULT_INVALID_ARG;
    }
    const auto* rawPtr = static_cast<const std::uint8_t*>(arpk_bytes);
    std::shared_ptr<const void> pin;
    if ((reinterpret_cast<std::uintptr_t>(rawPtr) & 3u) != 0u) {
        auto copy = std::make_shared<std::vector<std::uint8_t>>(rawPtr, rawPtr + byte_size);
        rawPtr = copy->data();
        pin = copy;
    }
    auto view = aero::AeroResourcePackView::MountFromMemory(rawPtr, byte_size, std::move(pin));
    if (!view) {
        return AERO_RESULT_INVALID_ARG;
    }
    RegisterCApiPackAssets(*view, ResolveStore(opt_view));
    aero::AeroResourceRegistry::Global().MountPack(
        std::move(view),
        opt_assembly_alias ? std::string_view(opt_assembly_alias) : std::string_view{},
        is_app_primary,
        opt_view);
    return AERO_RESULT_OK;
}

aero_result_t aero_view_load_assembly(
    aero_view_t opt_view,
    const char* utf8_dll_path) {
    if (!utf8_dll_path || utf8_dll_path[0] == '\0') {
        return AERO_RESULT_INVALID_ARG;
    }
    auto loaded = aero::AssemblyRuntimeRegistry::Global().LoadAssemblyDll(std::filesystem::path(utf8_dll_path));
    if (!loaded) {
        return AERO_RESULT_NOT_FOUND;
    }
    if (loaded->resourcePack) {
        RegisterCApiPackAssets(*loaded->resourcePack, ResolveStore(opt_view));
    }
    return AERO_RESULT_OK;
}
