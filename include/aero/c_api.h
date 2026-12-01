#ifndef AERO_C_API_H
#define AERO_C_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AERO_C_API_VERSION 0x00030001u

typedef enum aero_result_e {
    AERO_RESULT_OK = 0,
    AERO_RESULT_INVALID_ARG = 1,
    AERO_RESULT_NULL_HANDLE = 2,
    AERO_RESULT_INVALID_HANDLE = 3,
    AERO_RESULT_INVALID_UTF8 = 4,
    AERO_RESULT_TYPE_MISMATCH = 5,
    AERO_RESULT_SIZE_MISMATCH = 6,
    AERO_RESULT_NOT_FOUND = 7,
    AERO_RESULT_INTERNAL_ERROR = 8
} aero_result_t;

typedef enum aero_backend_kind_e {
    AERO_BACKEND_SOFTWARE = 0,
    AERO_BACKEND_OPENGL = 1,
    AERO_BACKEND_WEBGL2 = 2,
    AERO_BACKEND_WEBGPU = 3,
    AERO_BACKEND_D3D11 = 4,
    AERO_BACKEND_D3D12 = 5,
    AERO_BACKEND_VULKAN = 6,
    AERO_BACKEND_METAL = 7,
    AERO_BACKEND_CUSTOM_ENGINE = 8
} aero_backend_kind_t;

typedef enum aero_color_encoding_e {
    AERO_COLOR_GAMMA_SRGB = 0,
    AERO_COLOR_LINEAR_SRGB = 1,
    AERO_COLOR_HDR_SCRGB = 2,
    AERO_COLOR_HDR_PQ10 = 3
} aero_color_encoding_t;

typedef enum aero_texture_format_e {
    AERO_TEX_UNKNOWN = 0,
    AERO_TEX_RGBA8_UNORM = 1,
    AERO_TEX_RGBA8_SRGB = 2,
    AERO_TEX_BGRA8_UNORM = 3,
    AERO_TEX_BGRA8_SRGB = 4,
    AERO_TEX_R8_UNORM = 5,
    AERO_TEX_RGBA16F = 6,
    AERO_TEX_RGB10A2_UNORM = 7
} aero_texture_format_t;

typedef enum aero_cursor_kind_e {
    AERO_CURSOR_ARROW = 0,
    AERO_CURSOR_IBEAM = 1,
    AERO_CURSOR_HAND = 2,
    AERO_CURSOR_CROSSHAIR = 3,
    AERO_CURSOR_WAIT = 4,
    AERO_CURSOR_SIZE_NS = 5,
    AERO_CURSOR_SIZE_WE = 6,
    AERO_CURSOR_SIZE_NWSE = 7,
    AERO_CURSOR_SIZE_NESW = 8,
    AERO_CURSOR_SIZE_ALL = 9,
    AERO_CURSOR_NO = 10
} aero_cursor_kind_t;

typedef enum aero_pointer_button_e {
    AERO_POINTER_LEFT = 0,
    AERO_POINTER_RIGHT = 1,
    AERO_POINTER_MIDDLE = 2
} aero_pointer_button_t;

typedef enum aero_key_mod_e {
    AERO_KEY_MOD_NONE = 0,
    AERO_KEY_MOD_SHIFT = 1,
    AERO_KEY_MOD_CTRL = 2,
    AERO_KEY_MOD_ALT = 4
} aero_key_mod_t;

typedef enum aero_key_code_e {
    AERO_KEY_NONE = 0,
    AERO_KEY_TAB = 1,
    AERO_KEY_ENTER = 2,
    AERO_KEY_SPACE = 3,
    AERO_KEY_ESCAPE = 4,
    AERO_KEY_BACKSPACE = 5,
    AERO_KEY_DELETE = 6,
    AERO_KEY_LEFT = 7,
    AERO_KEY_RIGHT = 8,
    AERO_KEY_UP = 9,
    AERO_KEY_DOWN = 10,
    AERO_KEY_HOME = 11,
    AERO_KEY_END = 12,
    AERO_KEY_PAGE_UP = 13,
    AERO_KEY_PAGE_DOWN = 14,
    AERO_KEY_A = 15,
    AERO_KEY_D = 18,
    AERO_KEY_S = 33,
    AERO_KEY_W = 37
} aero_key_code_t;

typedef enum aero_focus_direction_e {
    AERO_FOCUS_NEXT = 0,
    AERO_FOCUS_PREVIOUS = 1,
    AERO_FOCUS_LEFT = 2,
    AERO_FOCUS_RIGHT = 3,
    AERO_FOCUS_UP = 4,
    AERO_FOCUS_DOWN = 5
} aero_focus_direction_t;

typedef enum aero_gamepad_button_e {
    AERO_GAMEPAD_ACCEPT = 0,
    AERO_GAMEPAD_CANCEL = 1,
    AERO_GAMEPAD_MENU = 2,
    AERO_GAMEPAD_VIEW = 3,
    AERO_GAMEPAD_DPAD_UP = 4,
    AERO_GAMEPAD_DPAD_DOWN = 5,
    AERO_GAMEPAD_DPAD_LEFT = 6,
    AERO_GAMEPAD_DPAD_RIGHT = 7,
    AERO_GAMEPAD_LEFT_SHOULDER = 8,
    AERO_GAMEPAD_RIGHT_SHOULDER = 9,
    AERO_GAMEPAD_LEFT_TRIGGER = 10,
    AERO_GAMEPAD_RIGHT_TRIGGER = 11
} aero_gamepad_button_t;

typedef enum aero_data_slot_kind_e {
    AERO_SLOT_BOOL = 0,
    AERO_SLOT_INT32 = 1,
    AERO_SLOT_INT64 = 2,
    AERO_SLOT_FLOAT32 = 3,
    AERO_SLOT_FLOAT64 = 4,
    AERO_SLOT_VEC2 = 5,
    AERO_SLOT_VEC3 = 6,
    AERO_SLOT_VEC4 = 7,
    AERO_SLOT_UTF8_STRING = 8,
    AERO_SLOT_STRUCT_BYTES = 9
} aero_data_slot_kind_t;

typedef struct aero_allocator_s* aero_allocator_t;
typedef struct aero_stream_provider_s* aero_stream_provider_t;
typedef struct aero_texture_provider_s* aero_texture_provider_t;
typedef struct aero_font_provider_s* aero_font_provider_t;
typedef struct aero_audio_provider_s* aero_audio_provider_t;
typedef struct aero_device_s* aero_device_t;
typedef struct aero_view_s* aero_view_t;
typedef struct aero_frame_packet_s* aero_frame_packet_t;
typedef struct aero_bus_s* aero_bus_t;

typedef struct aero_color_s {
    float r;
    float g;
    float b;
    float a;
} aero_color_t;

typedef struct aero_rect_u32_s {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} aero_rect_u32_t;

typedef struct aero_device_caps_s {
    bool ndc_y_up;
    bool ndc_z_zero_to_one;
    bool texture_origin_top_left;
    bool supports_dynamic_rendering;
    bool supports_bindless;
    bool supports_hdr_scrgb;
    bool supports_hdr_pq10;
    bool supports_persistent_map;
    bool supports_custom_shaders;
    uint32_t max_frames_in_flight;
    uint32_t max_texture_size;
} aero_device_caps_t;

typedef struct aero_native_cmd_ctx_s {
    aero_backend_kind_t backend;
    void* command_list;
    void* extra_context;
    uint32_t frame_in_flight;
} aero_native_cmd_ctx_t;

typedef struct aero_native_tex_handle_s {
    aero_backend_kind_t backend;
    uintptr_t primary;
    uint64_t descriptor;
    aero_texture_format_t format;
    uint32_t width;
    uint32_t height;
    uint16_t mip_levels;
    bool is_srgb;
    bool is_premultiplied;
    bool flip_y;
} aero_native_tex_handle_t;

typedef struct aero_texture_desc_s {
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;
    aero_texture_format_t format;
    bool is_dynamic;
    bool is_srgb;
    const char* debug_name;
} aero_texture_desc_t;

typedef struct aero_render_target_desc_s {
    uint32_t width;
    uint32_t height;
    aero_texture_format_t format;
    uint32_t sample_count;
    aero_color_encoding_t output_encoding;
    float paper_white_nits;
    bool is_external_backbuffer;
    void* native_target_view;
    const char* debug_name;
} aero_render_target_desc_t;

typedef struct aero_clear_desc_s {
    aero_color_t color;
    bool clear_color;
} aero_clear_desc_t;

typedef struct aero_render_device_vtable_s {
    void* user_data;
    aero_backend_kind_t backend;
    aero_device_caps_t caps;
    void (*begin_frame)(void* user_data, uint64_t frame_number, uint32_t frame_in_flight);
    void* (*map_vertices)(void* user_data, size_t byte_count, size_t* out_byte_offset);
    void (*unmap_vertices)(void* user_data);
    float* (*map_clip_w)(void* user_data, size_t float_count, size_t* out_float_offset);
    void (*unmap_clip_w)(void* user_data);
    void (*end_frame)(void* user_data);
    uint64_t (*create_texture)(void* user_data, const aero_texture_desc_t* desc, const void* initial_data);
    void (*update_texture_region)(void* user_data, uint64_t tex_id, const aero_rect_u32_t* region, const void* data, uint32_t row_pitch);
    uint64_t (*wrap_external_texture)(void* user_data, const aero_native_tex_handle_t* ext_tex);
    void (*destroy_texture)(void* user_data, uint64_t tex_id);
    uint64_t (*create_render_target)(void* user_data, const aero_render_target_desc_t* desc);
    uint64_t (*get_render_target_texture)(void* user_data, uint64_t rt_id);
    void (*destroy_render_target)(void* user_data, uint64_t rt_id);
    void (*begin_offscreen_pass)(void* user_data, const aero_native_cmd_ctx_t* ctx, uint64_t rt_id, const aero_clear_desc_t* clear_desc);
    void (*end_offscreen_pass)(void* user_data, const aero_native_cmd_ctx_t* ctx, uint64_t rt_id);
    void (*copy_backdrop_region)(void* user_data, const aero_native_cmd_ctx_t* ctx, uint64_t src_tex_id, const aero_rect_u32_t* src_rect, uint64_t dst_rt_id);
} aero_render_device_vtable_t;

typedef struct aero_view_config_s {
    aero_device_t device;
    uint32_t viewport_width;
    uint32_t viewport_height;
    float dpi_scale;
    aero_color_encoding_t output_encoding;
    float paper_white_nits;
    aero_color_t clear_color;
    bool clear_main_target;
    const char* entry_class_name;
    const char* entry_function_name;
} aero_view_config_t;

typedef struct aero_input_dispatch_result_s {
    bool consumed;
    aero_cursor_kind_t cursor;
} aero_input_dispatch_result_t;

typedef struct aero_gamepad_state_s {
    float left_x;
    float left_y;
    float right_x;
    float right_y;
    float dt_seconds;
    uint32_t gamepad_index;
} aero_gamepad_state_t;

typedef struct aero_bus_event_s {
    uint32_t event_id;
    uint32_t payload_size;
    char name[64];
    uint8_t payload[256];
} aero_bus_event_t;

typedef void (*aero_bus_event_callback_fn)(const aero_bus_event_t* ev, void* user_data);

typedef struct aero_allocator_vtable_s {
    void* user_data;
    void* (*alloc_fn)(void* user_data, size_t size, size_t alignment);
    void* (*realloc_fn)(void* user_data, void* ptr, size_t old_size, size_t new_size, size_t alignment);
    void (*free_fn)(void* user_data, void* ptr, size_t alignment);
} aero_allocator_vtable_t;

typedef struct aero_stream_provider_vtable_s {
    void* user_data;
    bool (*exists_fn)(void* user_data, const char* uri);
    bool (*read_all_fn)(void* user_data, const char* uri, uint8_t** out_buf, size_t* out_size);
    void (*free_buffer_fn)(void* user_data, uint8_t* buf);
} aero_stream_provider_vtable_t;

typedef struct aero_texture_provider_vtable_s {
    void* user_data;
    bool (*query_info_fn)(void* user_data, const char* uri, uint32_t* out_w, uint32_t* out_h, aero_texture_format_t* out_fmt, bool* out_is_srgb);
    bool (*acquire_native_fn)(void* user_data, const char* uri, aero_native_tex_handle_t* out_handle);
    void (*release_fn)(void* user_data, const char* uri);
} aero_texture_provider_vtable_t;

typedef struct aero_font_provider_vtable_s {
    void* user_data;
    bool (*load_font_bytes_fn)(void* user_data, const char* uri_or_family, uint8_t** out_buf, size_t* out_size);
    void (*free_buffer_fn)(void* user_data, uint8_t* buf);
} aero_font_provider_vtable_t;

typedef struct aero_audio_provider_vtable_s {
    void* user_data;
    uint64_t (*play_sound_fn)(void* user_data, const char* uri, float volume, float pitch, float pan, bool loop);
    void (*stop_sound_fn)(void* user_data, uint64_t voice_handle);
    void (*stop_all_fn)(void* user_data);
    void (*set_master_volume_fn)(void* user_data, float volume);
} aero_audio_provider_vtable_t;

/* Version & Diagnostics */
uint32_t aero_c_api_version(void);
const char* aero_get_last_error(void);

/* Render Device Lifecycle & Render Targets */
aero_device_t aero_device_create_software(void);
aero_device_t aero_device_create_custom(const aero_render_device_vtable_t* vtable);
aero_device_t aero_device_wrap_cpp(void* cpp_render_device_ptr);
void aero_device_destroy(aero_device_t device);
aero_result_t aero_device_get_caps(aero_device_t device, aero_device_caps_t* out_caps);
aero_result_t aero_device_begin_frame(aero_device_t device, uint64_t frame_number, uint32_t frame_in_flight);
aero_result_t aero_device_end_frame(aero_device_t device);
aero_result_t aero_device_create_render_target(aero_device_t device, const aero_render_target_desc_t* desc, uint64_t* out_rt_id);
aero_result_t aero_device_get_render_target_texture(aero_device_t device, uint64_t rt_id, uint64_t* out_tex_id);
aero_result_t aero_device_destroy_render_target(aero_device_t device, uint64_t rt_id);
aero_result_t aero_device_readback_software_rt(
    aero_device_t device,
    uint64_t rt_id,
    uint8_t* out_rgba8,
    size_t buffer_bytes,
    uint32_t* out_width,
    uint32_t* out_height);

/* View Lifecycle & Two-Stage Rendering */
aero_view_t aero_view_create(const aero_view_config_t* config);
void aero_view_destroy(aero_view_t view);
aero_result_t aero_view_load_arbc(aero_view_t view, const void* data, size_t size, const char* entry_hint);
aero_result_t aero_view_load_arbc_file(aero_view_t view, const char* file_path, const char* entry_hint);
aero_result_t aero_view_resize(aero_view_t view, uint32_t width, uint32_t height, float dpi_scale);
aero_result_t aero_view_set_output_color_encoding(aero_view_t view, aero_color_encoding_t encoding, float paper_white_nits);
aero_result_t aero_view_set_clear_color(aero_view_t view, aero_color_t color, bool clear_main_target);
aero_result_t aero_view_update(aero_view_t view, double dt_seconds);
aero_frame_packet_t aero_view_build_frame_packet(aero_view_t view);
void aero_frame_packet_destroy(aero_frame_packet_t packet);
bool aero_view_needs_offscreen(aero_view_t view);
aero_result_t aero_view_render_offscreen(aero_view_t view, const aero_native_cmd_ctx_t* cmd_ctx, uint64_t opt_scene_color_tex_id);
aero_result_t aero_view_render_main_pass(aero_view_t view, const aero_native_cmd_ctx_t* cmd_ctx, uint64_t target_rt_id);
aero_result_t aero_view_attach_bus(aero_view_t view, aero_bus_t bus);

/* Input Routing, Gamepad XYFocus, & 3D World-Space Ray UV */
aero_input_dispatch_result_t aero_view_inject_pointer_move(
    aero_view_t view,
    float x,
    float y,
    uint8_t modifiers,
    uint32_t pointer_id);
aero_input_dispatch_result_t aero_view_inject_pointer_button(
    aero_view_t view,
    float x,
    float y,
    aero_pointer_button_t button,
    bool is_down,
    uint8_t modifiers,
    uint32_t pointer_id);
aero_input_dispatch_result_t aero_view_inject_mouse_wheel(
    aero_view_t view,
    float x,
    float y,
    float delta_x,
    float delta_y,
    uint8_t modifiers);
aero_input_dispatch_result_t aero_view_inject_key(
    aero_view_t view,
    aero_key_code_t key,
    bool is_down,
    uint8_t modifiers);
aero_input_dispatch_result_t aero_view_inject_text_input(
    aero_view_t view,
    const char* utf8_text);
aero_input_dispatch_result_t aero_view_inject_gamepad_button(
    aero_view_t view,
    aero_gamepad_button_t button,
    bool is_down,
    uint32_t gamepad_index);
aero_input_dispatch_result_t aero_view_inject_gamepad_axes(
    aero_view_t view,
    const aero_gamepad_state_t* state);
aero_input_dispatch_result_t aero_view_inject_world_ray_uv(
    aero_view_t view,
    float u,
    float v,
    aero_pointer_button_t button,
    bool is_down,
    uint8_t modifiers,
    uint32_t pointer_id,
    bool is_button_transition);
bool aero_view_wants_mouse_capture(aero_view_t view);
bool aero_view_has_text_input_focus(aero_view_t view);
bool aero_view_move_focus(aero_view_t view, aero_focus_direction_t direction);

/* UiDataBus C99 ABI */
aero_bus_t aero_bus_create(void);
void aero_bus_destroy(aero_bus_t bus);
aero_result_t aero_bus_define_slot(
    aero_bus_t bus,
    uint32_t slot_id,
    const char* name,
    aero_data_slot_kind_t kind,
    size_t struct_bytes,
    uint64_t type_tag);
aero_result_t aero_bus_push_bool(aero_bus_t bus, uint32_t slot_id, bool value);
aero_result_t aero_bus_push_int32(aero_bus_t bus, uint32_t slot_id, int32_t value);
aero_result_t aero_bus_push_int64(aero_bus_t bus, uint32_t slot_id, int64_t value);
aero_result_t aero_bus_push_float(aero_bus_t bus, uint32_t slot_id, float value);
aero_result_t aero_bus_push_double(aero_bus_t bus, uint32_t slot_id, double value);
aero_result_t aero_bus_push_vec2(aero_bus_t bus, uint32_t slot_id, float x, float y);
aero_result_t aero_bus_push_vec3(aero_bus_t bus, uint32_t slot_id, float x, float y, float z);
aero_result_t aero_bus_push_vec4(aero_bus_t bus, uint32_t slot_id, float x, float y, float z, float w);
aero_result_t aero_bus_push_string(aero_bus_t bus, uint32_t slot_id, const char* utf8_str);
aero_result_t aero_bus_push_struct(
    aero_bus_t bus,
    uint32_t slot_id,
    const void* data,
    size_t byte_size,
    uint64_t type_tag);
aero_result_t aero_bus_read_struct(
    aero_bus_t bus,
    uint32_t slot_id,
    void* out_data,
    size_t byte_size,
    uint64_t* out_revision,
    uint64_t expected_type_tag);
aero_result_t aero_bus_set_event_callback(
    aero_bus_t bus,
    aero_bus_event_callback_fn callback,
    void* user_data);
aero_result_t aero_bus_emit_event(
    aero_bus_t bus,
    uint32_t event_id,
    const char* name,
    const void* payload,
    size_t payload_size);
bool aero_bus_poll_event(aero_bus_t bus, aero_bus_event_t* out_event);

/* Host Provider Hooks */
aero_allocator_t aero_allocator_register(const aero_allocator_vtable_t* vtable);
void aero_allocator_reset_default(aero_allocator_t handle);

aero_stream_provider_t aero_stream_provider_register(aero_view_t opt_view, const aero_stream_provider_vtable_t* vtable);
void aero_stream_provider_reset_default(aero_view_t opt_view, aero_stream_provider_t handle);

aero_texture_provider_t aero_texture_provider_register(aero_view_t opt_view, const aero_texture_provider_vtable_t* vtable);
void aero_texture_provider_reset_default(aero_view_t opt_view, aero_texture_provider_t handle);

aero_font_provider_t aero_font_provider_register(aero_view_t opt_view, const aero_font_provider_vtable_t* vtable);
void aero_font_provider_reset_default(aero_view_t opt_view, aero_font_provider_t handle);

aero_audio_provider_t aero_audio_provider_register(aero_view_t opt_view, const aero_audio_provider_vtable_t* vtable);
void aero_audio_provider_reset_default(aero_view_t opt_view, aero_audio_provider_t handle);

/* Precompiled ARPK Resource Packs & Extension Assembly (.aerors) Integration */
aero_result_t aero_view_mount_resource_pack_file(
    aero_view_t opt_view,
    const char* utf8_pack_path,
    const char* opt_assembly_alias,
    bool is_app_primary);

aero_result_t aero_view_mount_resource_pack_memory(
    aero_view_t opt_view,
    const void* arpk_bytes,
    size_t byte_size,
    const char* opt_assembly_alias,
    bool is_app_primary);

aero_result_t aero_view_load_assembly(
    aero_view_t opt_view,
    const char* utf8_dll_path);

#ifdef __cplusplus
}
#endif

#endif /* AERO_C_API_H */
