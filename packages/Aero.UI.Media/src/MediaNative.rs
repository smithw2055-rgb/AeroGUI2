module Aero.UI.Media.Native;

int __rs_native_Media_AttachElement(handle node) { return 0; }
public void Media_AttachElement(handle node) { __rs_native_Media_AttachElement(node); return; }

public bool Media_SetSource(handle node, string uri) { return false; }

int __rs_native_Media_SetStretch(handle node, int stretch) { return 0; }
public void Media_SetStretch(handle node, int stretch) { __rs_native_Media_SetStretch(node, stretch); return; }

int __rs_native_Media_SetLooping(handle node, bool looping) { return 0; }
public void Media_SetLooping(handle node, bool looping) { __rs_native_Media_SetLooping(node, looping); return; }

int __rs_native_Media_SetAutoPlay(handle node, bool autoPlay) { return 0; }
public void Media_SetAutoPlay(handle node, bool autoPlay) { __rs_native_Media_SetAutoPlay(node, autoPlay); return; }

int __rs_native_Media_SetVolume(handle node, float volume) { return 0; }
public void Media_SetVolume(handle node, float volume) { __rs_native_Media_SetVolume(node, volume); return; }

int __rs_native_Media_SetMuted(handle node, bool muted) { return 0; }
public void Media_SetMuted(handle node, bool muted) { __rs_native_Media_SetMuted(node, muted); return; }

int __rs_native_Media_SetSpeedRatio(handle node, float speed) { return 0; }
public void Media_SetSpeedRatio(handle node, float speed) { __rs_native_Media_SetSpeedRatio(node, speed); return; }

int __rs_native_Media_Play(handle node) { return 0; }
public void Media_Play(handle node) { __rs_native_Media_Play(node); return; }

int __rs_native_Media_Pause(handle node) { return 0; }
public void Media_Pause(handle node) { __rs_native_Media_Pause(node); return; }

int __rs_native_Media_Stop(handle node) { return 0; }
public void Media_Stop(handle node) { __rs_native_Media_Stop(node); return; }

int __rs_native_Media_Close(handle node) { return 0; }
public void Media_Close(handle node) { __rs_native_Media_Close(node); return; }

public bool Media_Seek(handle node, float seconds) { return false; }

public int Media_GetState(handle node) { return 0; }
public float Media_GetPosition(handle node) { return 0.0f; }
public float Media_GetDuration(handle node) { return 0.0f; }
public int Media_GetNaturalWidth(handle node) { return 0; }
public int Media_GetNaturalHeight(handle node) { return 0; }
public string Media_GetLastError(handle node) { return ""; }
public bool Media_HasActiveAudio(handle node) { return false; }
