#if defined(__cplusplus)
#error "m6_c_api_c99_test.c MUST compile as pure C99/C11, not C++"
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "aero/c_api.h"

#define C_CHECK(cond)                                                                              \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "[M6_C99_FAIL] %s:%d (%s) lastErr=%s\n",                             \
                    __FILE__, __LINE__, #cond, aero_get_last_error());                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct test_telemetry_s {
    int32_t hp;
    float mana;
    uint32_t wave;
} test_telemetry_t;

static uint32_t g_event_cb_count = 0u;
static uint32_t g_last_event_id = 0u;
static void on_bus_event(const aero_bus_event_t* ev, void* user_data) {
    int* flag = (int*)user_data;
    if (flag) *flag += 1;
    if (ev) {
        ++g_event_cb_count;
        g_last_event_id = ev->event_id;
    }
}

static uint32_t g_custom_begin_frames = 0u;
static void custom_begin_frame(void* ud, uint64_t fno, uint32_t slot) {
    (void)ud;
    (void)fno;
    (void)slot;
    ++g_custom_begin_frames;
}

int main(void) {
    C_CHECK(aero_c_api_version() == AERO_C_API_VERSION);

    /* NULL & double-destroy safety */
    aero_device_destroy(NULL);
    aero_view_destroy(NULL);
    aero_frame_packet_destroy(NULL);
    aero_bus_destroy(NULL);
    C_CHECK(aero_device_get_caps(NULL, NULL) == AERO_RESULT_NULL_HANDLE);
    C_CHECK(aero_view_update(NULL, 0.016) == AERO_RESULT_NULL_HANDLE);
    C_CHECK(aero_bus_push_int32(NULL, 1u, 42) == AERO_RESULT_NULL_HANDLE);
    C_CHECK(!aero_view_wants_mouse_capture(NULL));
    C_CHECK(!aero_view_has_text_input_focus(NULL));

    /* Software device + View lifecycle + frame packet + software RT readback */
    aero_device_t dev = aero_device_create_software();
    C_CHECK(dev != NULL);
    aero_device_caps_t caps;
    memset(&caps, 0, sizeof(caps));
    C_CHECK(aero_device_get_caps(dev, &caps) == AERO_RESULT_OK);
    C_CHECK(caps.max_frames_in_flight >= 1u);

    aero_render_target_desc_t rt_desc;
    memset(&rt_desc, 0, sizeof(rt_desc));
    rt_desc.width = 64u;
    rt_desc.height = 48u;
    rt_desc.format = AERO_TEX_RGBA8_UNORM;
    rt_desc.sample_count = 1u;
    rt_desc.output_encoding = AERO_COLOR_GAMMA_SRGB;
    rt_desc.paper_white_nits = 80.0f;
    uint64_t rt_id = 0u;
    C_CHECK(aero_device_create_render_target(dev, &rt_desc, &rt_id) == AERO_RESULT_OK);
    C_CHECK(rt_id != 0u);

    aero_view_config_t vcfg;
    memset(&vcfg, 0, sizeof(vcfg));
    vcfg.device = dev;
    vcfg.viewport_width = 64u;
    vcfg.viewport_height = 48u;
    vcfg.dpi_scale = 1.0f;
    vcfg.output_encoding = AERO_COLOR_GAMMA_SRGB;
    vcfg.paper_white_nits = 80.0f;
    vcfg.clear_color.r = 0.1f;
    vcfg.clear_color.g = 0.2f;
    vcfg.clear_color.b = 0.4f;
    vcfg.clear_color.a = 1.0f;
    vcfg.clear_main_target = true;

    aero_view_t view = aero_view_create(&vcfg);
    C_CHECK(view != NULL);

    /* Invalid UTF-8 & null string safety */
    C_CHECK(aero_view_load_arbc_file(view, NULL, NULL) == AERO_RESULT_INVALID_ARG);
    C_CHECK(aero_view_load_arbc_file(view, "\xFF\xFE" "bad", NULL) == AERO_RESULT_INVALID_UTF8);
    aero_input_dispatch_result_t bad_txt = aero_view_inject_text_input(view, "\xFF\xFE");
    C_CHECK(!bad_txt.consumed);

    C_CHECK(aero_view_update(view, 0.016) == AERO_RESULT_OK);
    aero_frame_packet_t pkt = aero_view_build_frame_packet(view);
    C_CHECK(pkt != NULL);
    aero_frame_packet_destroy(pkt);
    aero_frame_packet_destroy(pkt); /* double destroy safe */

    aero_native_cmd_ctx_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.backend = AERO_BACKEND_SOFTWARE;
    cmd.frame_in_flight = 0u;
    C_CHECK(aero_device_begin_frame(dev, 1u, 0u) == AERO_RESULT_OK);
    if (aero_view_needs_offscreen(view)) {
        C_CHECK(aero_view_render_offscreen(view, &cmd, 0u) == AERO_RESULT_OK);
    }
    C_CHECK(aero_view_render_main_pass(view, &cmd, rt_id) == AERO_RESULT_OK);
    C_CHECK(aero_device_end_frame(dev) == AERO_RESULT_OK);

    uint8_t pixels[64u * 48u * 4u];
    uint32_t out_w = 0u, out_h = 0u;
    C_CHECK(aero_device_readback_software_rt(dev, rt_id, pixels, sizeof(pixels), &out_w, &out_h) == AERO_RESULT_OK);
    C_CHECK(out_w == 64u && out_h == 48u);

    /* World ray UV invalid boundary checks */
    aero_input_dispatch_result_t ray_oob = aero_view_inject_world_ray_uv(
        view, 1.25f, 0.5f, AERO_POINTER_LEFT, true, AERO_KEY_MOD_NONE, 0u, true);
    C_CHECK(!ray_oob.consumed);
    aero_input_dispatch_result_t ray_neg = aero_view_inject_world_ray_uv(
        view, -0.1f, 0.5f, AERO_POINTER_LEFT, true, AERO_KEY_MOD_NONE, 0u, true);
    C_CHECK(!ray_neg.consumed);

    /* UiDataBus C99 tests */
    aero_bus_t bus = aero_bus_create();
    C_CHECK(bus != NULL);
    C_CHECK(aero_view_attach_bus(view, bus) == AERO_RESULT_OK);

    C_CHECK(aero_bus_define_slot(bus, 1u, "\xFF\xFE", AERO_SLOT_INT32, 0u, 0u) == AERO_RESULT_INVALID_UTF8);
    C_CHECK(aero_bus_define_slot(bus, 1u, "hp", AERO_SLOT_INT32, 0u, 0u) == AERO_RESULT_OK);
    C_CHECK(aero_bus_define_slot(bus, 2u, "name", AERO_SLOT_UTF8_STRING, 64u, 0u) == AERO_RESULT_OK);
    C_CHECK(aero_bus_define_slot(bus, 3u, "telem", AERO_SLOT_STRUCT_BYTES, sizeof(test_telemetry_t), 0x1234u) == AERO_RESULT_OK);

    C_CHECK(aero_bus_push_int32(bus, 999u, 10) == AERO_RESULT_NOT_FOUND);
    C_CHECK(aero_bus_push_float(bus, 1u, 1.0f) == AERO_RESULT_TYPE_MISMATCH);
    C_CHECK(aero_bus_push_int32(bus, 1u, 100) == AERO_RESULT_OK);
    C_CHECK(aero_bus_push_string(bus, 2u, "\xFF\xFE") == AERO_RESULT_INVALID_UTF8);
    C_CHECK(aero_bus_push_string(bus, 2u, "Commander") == AERO_RESULT_OK);

    test_telemetry_t t_in = {85, 42.5f, 7u};
    uint8_t wrong_buf[4] = {0};
    C_CHECK(aero_bus_push_struct(bus, 3u, wrong_buf, sizeof(wrong_buf), 0x1234u) == AERO_RESULT_SIZE_MISMATCH);
    C_CHECK(aero_bus_push_struct(bus, 3u, &t_in, sizeof(t_in), 0x9999u) == AERO_RESULT_TYPE_MISMATCH);
    C_CHECK(aero_bus_push_struct(bus, 3u, &t_in, sizeof(t_in), 0x1234u) == AERO_RESULT_OK);

    test_telemetry_t t_out;
    memset(&t_out, 0, sizeof(t_out));
    uint64_t rev = 0u;
    C_CHECK(aero_bus_read_struct(bus, 3u, &t_out, sizeof(t_out), &rev, 0x1234u) == AERO_RESULT_OK);
    C_CHECK(t_out.hp == 85 && t_out.wave == 7u && rev == 1u);

    int cb_hits = 0;
    C_CHECK(aero_bus_set_event_callback(bus, on_bus_event, &cb_hits) == AERO_RESULT_OK);
    C_CHECK(aero_bus_emit_event(bus, 77u, "ui.ready", NULL, 0u) == AERO_RESULT_OK);
    C_CHECK(cb_hits == 1 && g_event_cb_count == 1u && g_last_event_id == 77u);
    aero_bus_event_t polled;
    memset(&polled, 0, sizeof(polled));
    C_CHECK(aero_bus_poll_event(bus, &polled));
    C_CHECK(polled.event_id == 77u && strcmp(polled.name, "ui.ready") == 0);

    /* Custom vtable device */
    aero_render_device_vtable_t vt;
    memset(&vt, 0, sizeof(vt));
    vt.backend = AERO_BACKEND_CUSTOM_ENGINE;
    vt.caps.max_frames_in_flight = 3u;
    vt.caps.max_texture_size = 4096u;
    vt.begin_frame = custom_begin_frame;
    aero_device_t custom_dev = aero_device_create_custom(&vt);
    C_CHECK(custom_dev != NULL);
    C_CHECK(aero_device_begin_frame(custom_dev, 1u, 0u) == AERO_RESULT_OK);
    C_CHECK(g_custom_begin_frames == 1u);

    /* Destroy & double-destroy safety */
    aero_device_destroy(custom_dev);
    aero_device_destroy(custom_dev);
    aero_view_destroy(view);
    aero_view_destroy(view);
    aero_bus_destroy(bus);
    aero_bus_destroy(bus);
    C_CHECK(aero_device_destroy_render_target(dev, rt_id) == AERO_RESULT_OK);
    aero_device_destroy(dev);
    aero_device_destroy(dev);

    printf("[PASS] m6_c_api_c99_test\n");
    return 0;
}
