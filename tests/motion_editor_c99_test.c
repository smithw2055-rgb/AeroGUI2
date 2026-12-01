#if defined(__cplusplus)
#error "motion_editor_c99_test.c MUST compile as pure C99/C11, not C++"
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aero/motion_editor_c_api.h"

#define ME_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "[MOTION_EDITOR_C99_FAIL] %s:%d (%s) lastErr=%s\n",                    \
                    __FILE__, __LINE__, #cond, MotionEditor_GetLastError());                       \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

int main(void) {
    ME_CHECK(MotionEditor_ApiVersion() == MOTION_EDITOR_C_API_VERSION);

    /* 1. NULL-handle & uninitialized safety */
    MotionEditor_DestroySession(NULL);
    {
        motion_editor_summary_t s;
        ME_CHECK(MotionEditor_GetSummary(NULL, &s) == MOTION_EDITOR_ERR_NULL_HANDLE);
    }

    motion_editor_session_t sess = MotionEditor_CreateSession();
    ME_CHECK(sess != NULL);
    {
        motion_editor_summary_t s;
        ME_CHECK(MotionEditor_GetSummary(sess, &s) == MOTION_EDITOR_ERR_NOT_LOADED);
    }

    /* 2. Load real .amob asset (Samples/MotionGameDemo/Data/hero_knight.amob) */
    char heroPath[512];
    snprintf(heroPath, sizeof(heroPath), "%s/MotionGameDemo/Data/hero_knight.amob", AERO_SAMPLES_DIR);
    ME_CHECK(MotionEditor_LoadAmobFile(sess, heroPath, 0u, MOTION_EDITOR_INVALID_INDEX) == MOTION_EDITOR_OK);

    motion_editor_summary_t sum;
    ME_CHECK(MotionEditor_GetSummary(sess, &sum) == MOTION_EDITOR_OK);
    ME_CHECK(sum.artboard_count == 1u);
    ME_CHECK(sum.node_count == 10u);
    ME_CHECK(sum.clip_count == 4u);
    ME_CHECK(sum.collider_count == 2u);
    ME_CHECK(sum.state_machine_count == 1u);
    ME_CHECK(sum.input_count == 3u);
    ME_CHECK(sum.layer_count == 1u);
    ME_CHECK(sum.is_attached_live == 0u);

    motion_editor_node_info_t nodeInfo;
    ME_CHECK(MotionEditor_GetNodeInfo(sess, 7u, &nodeInfo) == MOTION_EDITOR_OK);
    ME_CHECK(strcmp(nodeInfo.name, "SwordArm") == 0);

    motion_editor_clip_info_t slashClip;
    ME_CHECK(MotionEditor_GetClipInfo(sess, 2u, &slashClip) == MOTION_EDITOR_OK);
    ME_CHECK(strcmp(slashClip.name, "Slash") == 0);
    ME_CHECK(slashClip.event_count == 1u);

    /* 3. Non-destructive deterministic ScrubClip does not alter live SM state */
    ME_CHECK(MotionEditor_SetInputFloatByName(sess, "MoveSpeed", 0.65f) == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_Step(sess, 0.05f) == MOTION_EDITOR_OK);

    motion_editor_layer_state_t layerBefore[2];
    uint32_t layerCount = 0u;
    ME_CHECK(MotionEditor_QueryLayerStates(sess, layerBefore, 2u, &layerCount) == MOTION_EDITOR_OK);
    ME_CHECK(layerCount == 1u);
    ME_CHECK(strcmp(layerBefore[0].current_state_name, "Locomotion") == 0);

    motion_editor_node_pose_t scrubPoses[16];
    uint32_t scrubCount = 0u;
    ME_CHECK(MotionEditor_ScrubClip(sess, 2u, 0.15f, scrubPoses, 16u, &scrubCount) == MOTION_EDITOR_OK);
    ME_CHECK(scrubCount == 10u);
    /* In Slash clip at 0.15s, SwordArm (node 7) lunges to X=34.0 */
    ME_CHECK(fabsf(scrubPoses[7].x - 34.0f) < 0.5f);

    motion_editor_layer_state_t layerAfter[2];
    ME_CHECK(MotionEditor_QueryLayerStates(sess, layerAfter, 2u, &layerCount) == MOTION_EDITOR_OK);
    ME_CHECK(layerCount == 1u && layerAfter[0].current_state_index == layerBefore[0].current_state_index);
    ME_CHECK(fabsf(layerAfter[0].state_time_sec - layerBefore[0].state_time_sec) < 1e-5f);

    /* 4. 60fps CoW LivePatch during drag (coalesced revision + preserves MoveSpeed=0.65) */
    uint64_t revBeforeDrag = sum.patch_revision;
    ME_CHECK(MotionEditor_BeginLiveDrag(sess) == MOTION_EDITOR_OK);

    /* Locate SwordArm.X track in Slash clip (track index = slashClip.track_offset + 3) */
    motion_editor_track_info_t armXTrack;
    ME_CHECK(MotionEditor_GetTrackInfo(sess, slashClip.track_offset + 3u, &armXTrack) == MOTION_EDITOR_OK);
    ME_CHECK(armXTrack.target_node_index == 7u && armXTrack.keyframe_count == 4u);

    uint32_t peakKfIdx = armXTrack.keyframe_offset + 2u;
    motion_editor_keyframe_t kf;
    ME_CHECK(MotionEditor_GetKeyframeInfo(sess, peakKfIdx, &kf) == MOTION_EDITOR_OK);
    ME_CHECK(fabsf(kf.scalar_value - 34.0f) < 0.01f);

    /* Simulate rapid 60fps dragging from 34 -> 48 -> 55 -> 62 */
    kf.scalar_value = 48.0f;
    ME_CHECK(MotionEditor_PatchKeyframe(sess, peakKfIdx, &kf) == MOTION_EDITOR_OK);
    kf.scalar_value = 55.0f;
    ME_CHECK(MotionEditor_PatchKeyframe(sess, peakKfIdx, &kf) == MOTION_EDITOR_OK);
    kf.scalar_value = 62.0f;
    ME_CHECK(MotionEditor_PatchKeyframe(sess, peakKfIdx, &kf) == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_EndLiveDrag(sess) == MOTION_EDITOR_OK);

    ME_CHECK(MotionEditor_GetSummary(sess, &sum) == MOTION_EDITOR_OK);
    ME_CHECK(sum.patch_revision == revBeforeDrag + 1u);

    /* Verify live-patched keyframe immediately affects ScrubClip AND preserved MoveSpeed == 0.65 */
    ME_CHECK(MotionEditor_ScrubClip(sess, 2u, 0.15f, scrubPoses, 16u, &scrubCount) == MOTION_EDITOR_OK);
    ME_CHECK(fabsf(scrubPoses[7].x - 62.0f) < 0.5f);

    motion_editor_input_info_t speedIn;
    ME_CHECK(MotionEditor_GetInputInfo(sess, 0u, &speedIn) == MOTION_EDITOR_OK);
    ME_CHECK(fabsf(speedIn.current_value - 0.65f) < 1e-4f);

    /* 5. Patch Collider + QueryWorldColliders + PatchTransition + PatchNodeRestTransform */
    motion_editor_collider_t col;
    ME_CHECK(MotionEditor_GetColliderInfo(sess, 0u, &col) == MOTION_EDITOR_OK);
    ME_CHECK(strcmp(col.name, "SwordHitbox") == 0);
    col.half_w = 50.0f;
    ME_CHECK(MotionEditor_PatchCollider(sess, 0u, &col) == MOTION_EDITOR_OK);

    motion_editor_world_collider_t wcols[4];
    uint32_t wcolCount = 0u;
    ME_CHECK(MotionEditor_QueryWorldColliders(sess, wcols, 4u, &wcolCount) == MOTION_EDITOR_OK);
    ME_CHECK(wcolCount == 2u && fabsf(wcols[0].half_w - 50.0f) < 0.5f);

    motion_editor_transition_patch_t trPatch;
    memset(&trPatch, 0, sizeof(trPatch));
    trPatch.duration_sec = 0.06f;
    trPatch.exit_time = 0.0f;
    trPatch.flags = 0u;
    ME_CHECK(MotionEditor_PatchTransition(sess, 0u, &trPatch) == MOTION_EDITOR_OK);

    ME_CHECK(MotionEditor_PatchNodeRestTransform(sess, 0u, 125.0f, 150.0f, 0.0f, 1.0f, 1.0f, 1.0f, false) == MOTION_EDITOR_OK);

    /* 6. Structural edits: Add/Remove Keyframe, EventKey, Collider */
    {
        uint32_t newKfIdx = 0u;
        motion_editor_keyframe_t addKf;
        memset(&addKf, 0, sizeof(addKf));
        addKf.time_sec = 0.25f;
        addKf.scalar_value = 40.0f;
        addKf.interp_kind = 0u;
        ME_CHECK(MotionEditor_AddKeyframe(sess, slashClip.track_offset + 3u, &addKf, &newKfIdx) == MOTION_EDITOR_OK);
        ME_CHECK(MotionEditor_GetTrackInfo(sess, slashClip.track_offset + 3u, &armXTrack) == MOTION_EDITOR_OK);
        ME_CHECK(armXTrack.keyframe_count == 5u);
        ME_CHECK(MotionEditor_RemoveKeyframe(sess, slashClip.track_offset + 3u, 3u) == MOTION_EDITOR_OK);
        ME_CHECK(MotionEditor_GetTrackInfo(sess, slashClip.track_offset + 3u, &armXTrack) == MOTION_EDITOR_OK);
        ME_CHECK(armXTrack.keyframe_count == 4u);
    }
    {
        uint32_t newEvIdx = 0u;
        motion_editor_event_key_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.time_sec = 0.20f;
        ev.event_id = 303;
        ev.int_arg = 9;
        ev.float_arg = 2.5f;
        snprintf(ev.name, sizeof(ev.name), "Evt_FollowThrough");
        snprintf(ev.string_arg, sizeof(ev.string_arg), "whoosh");
        ME_CHECK(MotionEditor_AddEventKey(sess, 2u, &ev, &newEvIdx) == MOTION_EDITOR_OK);
        ME_CHECK(MotionEditor_GetClipInfo(sess, 2u, &slashClip) == MOTION_EDITOR_OK);
        ME_CHECK(slashClip.event_count == 2u);
        ME_CHECK(MotionEditor_RemoveEventKey(sess, 2u, 1u) == MOTION_EDITOR_OK);
        ME_CHECK(MotionEditor_GetClipInfo(sess, 2u, &slashClip) == MOTION_EDITOR_OK);
        ME_CHECK(slashClip.event_count == 1u);
    }
    {
        uint32_t newColIdx = 0u;
        motion_editor_collider_t addCol;
        memset(&addCol, 0, sizeof(addCol));
        addCol.bone_node_index = 5u;
        addCol.shape = 2u; /* Circle */
        addCol.role = 2u;  /* Trigger */
        addCol.layer_mask = 4u;
        addCol.half_w = 18.0f;
        addCol.half_h = 18.0f;
        snprintf(addCol.name, sizeof(addCol.name), "HeadVision");
        ME_CHECK(MotionEditor_AddCollider(sess, &addCol, &newColIdx) == MOTION_EDITOR_OK);
        ME_CHECK(newColIdx == 2u);
        ME_CHECK(MotionEditor_RemoveCollider(sess, 2u) == MOTION_EDITOR_OK);
    }

    /* 7. Live StateMachine trigger + Event consumption + F-Curve sampler */
    ME_CHECK(MotionEditor_FireTriggerByName(sess, "Trig_Slash") == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_Step(sess, 0.14f) == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_QueryLayerStates(sess, layerAfter, 2u, &layerCount) == MOTION_EDITOR_OK);
    ME_CHECK(layerCount == 1u && strcmp(layerAfter[0].current_state_name, "Slash") == 0);

    motion_editor_event_key_t firedEvs[4];
    uint32_t firedCount = 0u;
    ME_CHECK(MotionEditor_ConsumeEvents(sess, firedEvs, 4u, &firedCount) == MOTION_EDITOR_OK);
    ME_CHECK(firedCount >= 1u && strcmp(firedEvs[0].name, "Evt_SlashImpact") == 0);

    float curveY[5];
    ME_CHECK(MotionEditor_SampleCubicBezier(0.42f, 0.0f, 0.58f, 1.0f, 5u, curveY) == MOTION_EDITOR_OK);
    ME_CHECK(fabsf(curveY[0]) < 1e-4f && fabsf(curveY[4] - 1.0f) < 1e-4f && curveY[2] > 0.3f && curveY[2] < 0.7f);

    /* 8. Export live-patched AMOB bytes and reload into fresh session */
    size_t exportSize = 0u;
    ME_CHECK(MotionEditor_ExportAmobBytes(sess, NULL, 0u, &exportSize) == MOTION_EDITOR_OK);
    ME_CHECK(exportSize >= 64u && (exportSize % 64u) == 0u);
    void* exportBuf = malloc(exportSize);
    ME_CHECK(exportBuf != NULL);
    ME_CHECK(MotionEditor_ExportAmobBytes(sess, exportBuf, exportSize, &exportSize) == MOTION_EDITOR_OK);

    motion_editor_session_t sess2 = MotionEditor_CreateSession();
    ME_CHECK(sess2 != NULL);
    ME_CHECK(MotionEditor_LoadAmobBytes(sess2, exportBuf, exportSize, 0u, MOTION_EDITOR_INVALID_INDEX) == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_GetColliderInfo(sess2, 0u, &col) == MOTION_EDITOR_OK);
    ME_CHECK(fabsf(col.half_w - 50.0f) < 0.01f);
    free(exportBuf);
    MotionEditor_DestroySession(sess2);

    /* 9. Import real .riv file with diagnostics */
    char rivPath[512];
    snprintf(rivPath, sizeof(rivPath), "%s/Rive/Data/logo.riv", AERO_SAMPLES_DIR);
    motion_editor_diag_t diags[16];
    uint32_t diagCount = 0u;
    ME_CHECK(MotionEditor_ImportRiveFile(sess, rivPath, 0u, MOTION_EDITOR_INVALID_INDEX, diags, 16u, &diagCount) == MOTION_EDITOR_OK);
    ME_CHECK(MotionEditor_GetSummary(sess, &sum) == MOTION_EDITOR_OK);
    ME_CHECK(sum.artboard_count >= 1u && sum.node_count >= 1u);

    MotionEditor_DestroySession(sess);
    printf("motion_editor_c99_test PASSED\n");
    return 0;
}
