#ifndef AERO_MOTION_EDITOR_C_API_H
#define AERO_MOTION_EDITOR_C_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * AeroMotion LiveEdit & Editor C ABI (Pure C99/C11, Zero Core Invasion)
 *
 * Lives in optional standalone library `aerogui_motion_live_edit`
 * (CMake alias: `AeroGUI::MotionLiveEdit`). Release / WASM apps never link it.
 *
 * Designed for AeroStudio Phase 1 (TimelineCanvas / NodeGraphCanvas / Inspector)
 * and external editor hosts (C / C++ / C# P/Invoke / Rust FFI).
 * ============================================================================ */

#define MOTION_EDITOR_C_API_VERSION 0x00010000u
#define MOTION_EDITOR_INVALID_INDEX 0xFFFFFFFFu

typedef struct motion_editor_session_s* motion_editor_session_t;

typedef enum motion_editor_result_e {
    MOTION_EDITOR_OK = 0,
    MOTION_EDITOR_ERR_INVALID_ARG = 1,
    MOTION_EDITOR_ERR_NULL_HANDLE = 2,
    MOTION_EDITOR_ERR_NOT_LOADED = 3,
    MOTION_EDITOR_ERR_OUT_OF_RANGE = 4,
    MOTION_EDITOR_ERR_COMPILE_FAILED = 5,
    MOTION_EDITOR_ERR_IO = 6,
    MOTION_EDITOR_ERR_BUFFER_TOO_SMALL = 7
} motion_editor_result_t;

typedef struct motion_editor_summary_s {
    uint32_t artboard_count;
    uint32_t node_count;
    uint32_t clip_count;
    uint32_t track_count;
    uint32_t keyframe_count;
    uint32_t event_count;
    uint32_t collider_count;
    uint32_t state_machine_count;
    uint32_t input_count;
    uint32_t layer_count;
    uint64_t schema_hash64;
    uint64_t patch_revision;
    uint8_t idle_state;       /* 0=Sleeping, 1=EventIdle, 2=Active */
    uint8_t is_attached_live; /* 1 if attached to external VisualWorld/Runtime */
    uint16_t reserved;
} motion_editor_summary_t;

typedef struct motion_editor_node_info_s {
    uint32_t index;
    uint32_t parent_index;
    uint8_t kind;
    uint8_t hidden;
    uint16_t reserved;
    float x;
    float y;
    float rotation_rad;
    float scale_x;
    float scale_y;
    float opacity;
    char name[64];
} motion_editor_node_info_t;

typedef struct motion_editor_node_pose_s {
    uint32_t node_index;
    float x;
    float y;
    float rotation_rad;
    float scale_x;
    float scale_y;
    float opacity;
    uint8_t hidden;
    uint8_t has_fill_override;
    uint8_t has_stroke_override;
    uint8_t has_stroke_width_override;
    uint32_t fill_color_rgba;
    uint32_t stroke_color_rgba;
    float stroke_width;
} motion_editor_node_pose_t;

typedef struct motion_editor_clip_info_s {
    uint32_t index;
    float duration_sec;
    uint8_t loop_mode; /* 0=OneShot, 1=Loop, 2=PingPong */
    uint8_t reserved0;
    uint16_t reserved1;
    uint32_t track_offset;
    uint32_t track_count;
    uint32_t event_offset;
    uint32_t event_count;
    char name[64];
} motion_editor_clip_info_t;

typedef struct motion_editor_track_info_s {
    uint32_t index;
    uint32_t target_node_index;
    uint16_t prop_target;
    uint8_t value_kind;
    uint8_t reserved;
    uint32_t keyframe_offset;
    uint32_t keyframe_count;
    float spring_stiffness;
    float spring_damping;
    float spring_mass;
} motion_editor_track_info_t;

typedef struct motion_editor_keyframe_s {
    float time_sec;
    float scalar_value;
    uint32_t rgba_or_u32;
    uint8_t interp_kind; /* 0=Linear, 1=Hold, 2=CubicBezier, 3=WpfEasing, 4=Spring */
    uint8_t wpf_ease_kind;
    uint8_t wpf_ease_mode;
    uint8_t ease_param_mask;
    float p0;
    float p1;
    float p2;
    float p3;
} motion_editor_keyframe_t;

typedef struct motion_editor_event_key_s {
    float time_sec;
    int32_t event_id;
    int32_t int_arg;
    float float_arg;
    char name[64];
    char string_arg[64];
} motion_editor_event_key_t;

typedef struct motion_editor_collider_s {
    uint32_t index;
    uint32_t bone_node_index;
    uint8_t shape; /* 0=Aabb, 1=Obb, 2=Circle, 3=Capsule */
    uint8_t role;  /* 0=Hitbox, 1=Hurtbox, 2=Trigger */
    uint16_t layer_mask;
    float offset_x;
    float offset_y;
    float half_w;
    float half_h;
    float rotation_rad;
    char name[64];
} motion_editor_collider_t;

typedef struct motion_editor_world_collider_s {
    uint32_t collider_index;
    uint32_t bone_node_index;
    uint8_t shape;
    uint8_t role;
    uint16_t layer_mask;
    float center_x;
    float center_y;
    float axis_xx;
    float axis_xy;
    float axis_yx;
    float axis_yy;
    float half_w;
    float half_h;
    float aabb_min_x;
    float aabb_min_y;
    float aabb_max_x;
    float aabb_max_y;
    char name[64];
} motion_editor_world_collider_t;

typedef struct motion_editor_layer_state_s {
    uint32_t layer_index;
    uint32_t current_state_index;
    uint32_t previous_state_index;
    uint32_t active_transition_index;
    float state_time_sec;
    float previous_state_time_sec;
    float transition_elapsed_sec;
    float transition_duration_sec;
    float blend_alpha;
    float layer_weight;
    uint8_t state_finished;
    uint8_t reserved[3];
    char layer_name[64];
    char current_state_name[64];
} motion_editor_layer_state_t;

typedef struct motion_editor_input_info_s {
    uint32_t index;
    uint8_t kind; /* 0=Number, 1=Bool, 2=Trigger */
    uint8_t reserved[3];
    float default_value;
    float current_value;
    char name[64];
} motion_editor_input_info_t;

typedef struct motion_editor_transition_patch_s {
    float duration_sec;
    float exit_time;
    uint32_t flags; /* Bit 0=hasExitTime, Bit 1=relative, Bit 2=interruptible */
    uint8_t ease_kind;
    uint8_t wpf_ease_kind;
    uint8_t wpf_ease_mode;
    uint8_t reserved;
} motion_editor_transition_patch_t;

typedef struct motion_editor_diag_s {
    uint8_t severity; /* 0=Info, 1=Warning, 2=Error */
    uint8_t reserved[3];
    uint32_t object_id;
    uint32_t type_key;
    char message[160];
} motion_editor_diag_t;

/* ----------------------------------------------------------------------------
 * Version & Diagnostics
 * ---------------------------------------------------------------------------- */
uint32_t MotionEditor_ApiVersion(void);
const char* MotionEditor_GetLastError(void);

/* ----------------------------------------------------------------------------
 * Session Lifecycle, Loading, Rive Import & AMOB Export
 * ---------------------------------------------------------------------------- */
motion_editor_session_t MotionEditor_CreateSession(void);
void MotionEditor_DestroySession(motion_editor_session_t session);

motion_editor_result_t MotionEditor_LoadAmobBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size,
    uint32_t artboard_idx,
    uint32_t state_machine_idx);

motion_editor_result_t MotionEditor_LoadAmobFile(
    motion_editor_session_t session,
    const char* file_path,
    uint32_t artboard_idx,
    uint32_t state_machine_idx);

motion_editor_result_t MotionEditor_ImportRiveBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size,
    uint32_t artboard_idx,
    uint32_t state_machine_idx,
    motion_editor_diag_t* out_diags,
    uint32_t max_diags,
    uint32_t* out_diag_count);

motion_editor_result_t MotionEditor_ImportRiveFile(
    motion_editor_session_t session,
    const char* file_path,
    uint32_t artboard_idx,
    uint32_t state_machine_idx,
    motion_editor_diag_t* out_diags,
    uint32_t max_diags,
    uint32_t* out_diag_count);

/* Atomic hot-swap from newly compiled .amob bytes preserving active SM Layer/State/Inputs */
motion_editor_result_t MotionEditor_SwapAmobBytes(
    motion_editor_session_t session,
    const void* data,
    size_t byte_size);

/* Serialize current live-patched document into 64B-aligned .amob bytes.
 * Pass out_buf == NULL to query the exact byte size in *out_written_size. */
motion_editor_result_t MotionEditor_ExportAmobBytes(
    motion_editor_session_t session,
    void* out_buf,
    size_t capacity,
    size_t* out_written_size);

/* ----------------------------------------------------------------------------
 * High-Frequency 60fps LivePatch (CoW Numeric Overlay — Preserves SM State)
 * ---------------------------------------------------------------------------- */
motion_editor_result_t MotionEditor_BeginLiveDrag(motion_editor_session_t session);
motion_editor_result_t MotionEditor_EndLiveDrag(motion_editor_session_t session);

motion_editor_result_t MotionEditor_PatchKeyframe(
    motion_editor_session_t session,
    uint32_t keyframe_global_idx,
    const motion_editor_keyframe_t* kf);

motion_editor_result_t MotionEditor_PatchTrackSpring(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    float stiffness,
    float damping,
    float mass);

motion_editor_result_t MotionEditor_PatchNodeRestTransform(
    motion_editor_session_t session,
    uint32_t node_local_idx,
    float x,
    float y,
    float rotation_rad,
    float scale_x,
    float scale_y,
    float opacity,
    bool hidden);

motion_editor_result_t MotionEditor_PatchTransition(
    motion_editor_session_t session,
    uint32_t transition_global_idx,
    const motion_editor_transition_patch_t* patch);

motion_editor_result_t MotionEditor_PatchCollider(
    motion_editor_session_t session,
    uint32_t collider_idx,
    const motion_editor_collider_t* col);

/* ----------------------------------------------------------------------------
 * Structural Topology Edits (Rebuilds & Atomically Swaps Preserving SM State)
 * ---------------------------------------------------------------------------- */
motion_editor_result_t MotionEditor_AddKeyframe(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    const motion_editor_keyframe_t* kf,
    uint32_t* out_keyframe_global_idx);

motion_editor_result_t MotionEditor_RemoveKeyframe(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    uint32_t keyframe_local_idx);

motion_editor_result_t MotionEditor_AddEventKey(
    motion_editor_session_t session,
    uint32_t clip_idx,
    const motion_editor_event_key_t* ev,
    uint32_t* out_event_global_idx);

motion_editor_result_t MotionEditor_RemoveEventKey(
    motion_editor_session_t session,
    uint32_t clip_idx,
    uint32_t event_local_idx);

motion_editor_result_t MotionEditor_AddCollider(
    motion_editor_session_t session,
    const motion_editor_collider_t* col,
    uint32_t* out_collider_idx);

motion_editor_result_t MotionEditor_RemoveCollider(
    motion_editor_session_t session,
    uint32_t collider_idx);

/* ----------------------------------------------------------------------------
 * Playback Transport, StateMachine Control & Deterministic Scrub
 * ---------------------------------------------------------------------------- */
motion_editor_result_t MotionEditor_Step(motion_editor_session_t session, float dt_sec);
motion_editor_result_t MotionEditor_PlayClip(motion_editor_session_t session, uint32_t clip_idx, float start_time_sec);
motion_editor_result_t MotionEditor_SetPaused(motion_editor_session_t session, bool paused);
motion_editor_result_t MotionEditor_SetSpeed(motion_editor_session_t session, float speed);
motion_editor_result_t MotionEditor_SetInputFloat(motion_editor_session_t session, uint32_t input_idx, float value);
motion_editor_result_t MotionEditor_SetInputFloatByName(motion_editor_session_t session, const char* name, float value);
motion_editor_result_t MotionEditor_FireTrigger(motion_editor_session_t session, uint32_t input_idx);
motion_editor_result_t MotionEditor_FireTriggerByName(motion_editor_session_t session, const char* name);
motion_editor_result_t MotionEditor_ForceStateTransition(
    motion_editor_session_t session,
    uint32_t layer_idx,
    uint32_t target_state_idx,
    float override_blend_sec);

/* Non-destructive deterministic scrub: evaluates clip at exact time_sec without
 * mutating live StateMachine timers or emitting gameplay events. */
motion_editor_result_t MotionEditor_ScrubClip(
    motion_editor_session_t session,
    uint32_t clip_idx,
    float time_sec,
    motion_editor_node_pose_t* out_poses,
    uint32_t max_poses,
    uint32_t* out_count);

/* F-Curve Bezier helper for TimelineCanvas curve rendering */
motion_editor_result_t MotionEditor_SampleCubicBezier(
    float x1,
    float y1,
    float x2,
    float y2,
    uint32_t sample_count,
    float* out_y_samples);

/* ----------------------------------------------------------------------------
 * Readback & Live StateMachine Telemetry Probes
 * ---------------------------------------------------------------------------- */
motion_editor_result_t MotionEditor_GetSummary(
    motion_editor_session_t session,
    motion_editor_summary_t* out_summary);

motion_editor_result_t MotionEditor_GetNodeInfo(
    motion_editor_session_t session,
    uint32_t node_local_idx,
    motion_editor_node_info_t* out_info);

motion_editor_result_t MotionEditor_GetClipInfo(
    motion_editor_session_t session,
    uint32_t clip_idx,
    motion_editor_clip_info_t* out_info);

motion_editor_result_t MotionEditor_GetTrackInfo(
    motion_editor_session_t session,
    uint32_t track_global_idx,
    motion_editor_track_info_t* out_info);

motion_editor_result_t MotionEditor_GetKeyframeInfo(
    motion_editor_session_t session,
    uint32_t keyframe_global_idx,
    motion_editor_keyframe_t* out_kf);

motion_editor_result_t MotionEditor_GetInputInfo(
    motion_editor_session_t session,
    uint32_t input_idx,
    motion_editor_input_info_t* out_info);

motion_editor_result_t MotionEditor_GetColliderInfo(
    motion_editor_session_t session,
    uint32_t collider_idx,
    motion_editor_collider_t* out_col);

motion_editor_result_t MotionEditor_QueryLayerStates(
    motion_editor_session_t session,
    motion_editor_layer_state_t* out_layers,
    uint32_t max_layers,
    uint32_t* out_count);

motion_editor_result_t MotionEditor_GetEvaluatedNodes(
    motion_editor_session_t session,
    motion_editor_node_pose_t* out_poses,
    uint32_t max_poses,
    uint32_t* out_count);

motion_editor_result_t MotionEditor_QueryWorldColliders(
    motion_editor_session_t session,
    motion_editor_world_collider_t* out_colliders,
    uint32_t max_colliders,
    uint32_t* out_count);

motion_editor_result_t MotionEditor_ConsumeEvents(
    motion_editor_session_t session,
    motion_editor_event_key_t* out_events,
    uint32_t max_events,
    uint32_t* out_count);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AERO_MOTION_EDITOR_C_API_H */
