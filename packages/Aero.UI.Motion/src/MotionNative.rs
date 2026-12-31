module Aero.UI.Motion.Native;

int __rs_native_Motion_AttachScene(handle node) { return 0; }
public void Motion_AttachScene(handle node) { __rs_native_Motion_AttachScene(node); return; }
int __rs_native_Motion_AttachStage(handle node) { return 0; }
public void Motion_AttachStage(handle node) { __rs_native_Motion_AttachStage(node); return; }

public bool Visual_SetMotionSource(handle node, string assetPath, string artboard, string stateMachine) { return false; }
int __rs_native_Visual_SetMotionStretch(handle node, int stretch, int stretchDir, uint tintRgba) { return 0; }
public void Visual_SetMotionStretch(handle node, int stretch, int stretchDir, uint tintRgba) { __rs_native_Visual_SetMotionStretch(node, stretch, stretchDir, tintRgba); return; }
int __rs_native_Visual_SetMotionBool(handle node, string inputName, bool value) { return 0; }
public void Visual_SetMotionBool(handle node, string inputName, bool value) { __rs_native_Visual_SetMotionBool(node, inputName, value); return; }
int __rs_native_Visual_SetMotionNumber(handle node, string inputName, float value) { return 0; }
public void Visual_SetMotionNumber(handle node, string inputName, float value) { __rs_native_Visual_SetMotionNumber(node, inputName, value); return; }
int __rs_native_Visual_FireMotionTrigger(handle node, string triggerName) { return 0; }
public void Visual_FireMotionTrigger(handle node, string triggerName) { __rs_native_Visual_FireMotionTrigger(node, triggerName); return; }
int __rs_native_Visual_PlayMotionClip(handle node, int clipIdx, float startTimeSec) { return 0; }
public void Visual_PlayMotionClip(handle node, int clipIdx, float startTimeSec) { __rs_native_Visual_PlayMotionClip(node, clipIdx, startTimeSec); return; }
int __rs_native_Visual_SetMotionPaused(handle node, bool paused) { return 0; }
public void Visual_SetMotionPaused(handle node, bool paused) { __rs_native_Visual_SetMotionPaused(node, paused); return; }
int __rs_native_Visual_SetMotionSpeed(handle node, float speed) { return 0; }
public void Visual_SetMotionSpeed(handle node, float speed) { __rs_native_Visual_SetMotionSpeed(node, speed); return; }
int __rs_native_Visual_SetMotionNodeTarget(handle node, string nodeName, float x, float y) { return 0; }
public void Visual_SetMotionNodeTarget(handle node, string nodeName, float x, float y) { __rs_native_Visual_SetMotionNodeTarget(node, nodeName, x, y); return; }
int __rs_native_Visual_SetMotionNodeRotation(handle node, string nodeName, float rotDeg) { return 0; }
public void Visual_SetMotionNodeRotation(handle node, string nodeName, float rotDeg) { __rs_native_Visual_SetMotionNodeRotation(node, nodeName, rotDeg); return; }
int __rs_native_Visual_SetMotionNodeScale(handle node, string nodeName, float sx, float sy) { return 0; }
public void Visual_SetMotionNodeScale(handle node, string nodeName, float sx, float sy) { __rs_native_Visual_SetMotionNodeScale(node, nodeName, sx, sy); return; }
int __rs_native_Visual_SetMotionNodeOpacity(handle node, string nodeName, float opacity) { return 0; }
public void Visual_SetMotionNodeOpacity(handle node, string nodeName, float opacity) { __rs_native_Visual_SetMotionNodeOpacity(node, nodeName, opacity); return; }
int __rs_native_Visual_ClearMotionNodeTarget(handle node, string nodeName) { return 0; }
public void Visual_ClearMotionNodeTarget(handle node, string nodeName) { __rs_native_Visual_ClearMotionNodeTarget(node, nodeName); return; }
int __rs_native_Visual_ClearMotionNodeRotation(handle node, string nodeName) { return 0; }
public void Visual_ClearMotionNodeRotation(handle node, string nodeName) { __rs_native_Visual_ClearMotionNodeRotation(node, nodeName); return; }
int __rs_native_Visual_ClearMotionNodeScale(handle node, string nodeName) { return 0; }
public void Visual_ClearMotionNodeScale(handle node, string nodeName) { __rs_native_Visual_ClearMotionNodeScale(node, nodeName); return; }
int __rs_native_Visual_ClearMotionNodeOpacity(handle node, string nodeName) { return 0; }
public void Visual_ClearMotionNodeOpacity(handle node, string nodeName) { __rs_native_Visual_ClearMotionNodeOpacity(node, nodeName); return; }
int __rs_native_Visual_ClearMotionNodeOverrides(handle node, string nodeName) { return 0; }
public void Visual_ClearMotionNodeOverrides(handle node, string nodeName) { __rs_native_Visual_ClearMotionNodeOverrides(node, nodeName); return; }
public float Visual_GetMotionNodeTransform(handle node, string nodeName, int component) { return 0.0f; }
public int Visual_BeginConsumeMotionEvents() { return 0; }
public object Visual_GetMotionEventOwner(int idx) { return null; }
public int Visual_GetMotionEventId(int idx) { return 0; }
public string Visual_GetMotionEventName(int idx) { return ""; }
public int Visual_GetMotionEventInt(int idx) { return 0; }
public float Visual_GetMotionEventFloat(int idx) { return 0.0f; }
public string Visual_GetMotionEventString(int idx) { return ""; }
public int Visual_QueryMotionOverlaps(handle stageNode, int layerMask, int roleA, int roleB) { return 0; }
public object Visual_GetMotionOverlapOwnerA(int idx) { return null; }
public object Visual_GetMotionOverlapOwnerB(int idx) { return null; }
public string Visual_GetMotionOverlapNameA(int idx) { return ""; }
public string Visual_GetMotionOverlapNameB(int idx) { return ""; }
public float Visual_GetMotionOverlapContact(int idx, int axis) { return 0.0f; }
public string Visual_QueryMotionPointHit(handle motionNode, float wx, float wy, int layerMask) { return ""; }
int __rs_native_Visual_SetStageCamera(handle stageNode, float camX, float camY, float zoom, float rotDeg) { return 0; }
public void Visual_SetStageCamera(handle stageNode, float camX, float camY, float zoom, float rotDeg) { __rs_native_Visual_SetStageCamera(stageNode, camX, camY, zoom, rotDeg); return; }
int __rs_native_Visual_SetStageLayerParallax(handle childNode, float parallaxX, float parallaxY) { return 0; }
public void Visual_SetStageLayerParallax(handle childNode, float parallaxX, float parallaxY) { __rs_native_Visual_SetStageLayerParallax(childNode, parallaxX, parallaxY); return; }
public float Visual_StageScreenToWorld(handle stageNode, float sx, float sy, int axis) { return 0.0f; }
public float Visual_StageWorldToScreen(handle stageNode, float wx, float wy, int axis) { return 0.0f; }
