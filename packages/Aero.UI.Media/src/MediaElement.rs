module Aero.UI.Media;
import Aero.UI;
import Aero.Native;
import Aero.UI.Media.Native;

// ============================================================================
// MediaElement — Windows Media Foundation Video & Audio Playback Control
// Supports .webm (VP8/VP9), .mp4 (H.264/HEVC), and other Windows MF formats.
// ============================================================================

public enum MediaState {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
    Ended = 3,
    Failed = 4,
}

public class MediaElement : FrameworkElement {
    private string _source = "";
    private Stretch _stretch = Stretch.Uniform;
    private bool _isLooping = false;
    private bool _autoPlay = true;
    private float _volume = 1.0f;
    private bool _isMuted = false;
    private float _speedRatio = 1.0f;

    private int StretchToInt(Stretch s) {
        if (s == Stretch.None) { return 0; }
        if (s == Stretch.Fill) { return 1; }
        if (s == Stretch.UniformToFill) { return 3; }
        return 2;
    }

    private MediaState IntToMediaState(int v) {
        if (v == 1) { return MediaState.Playing; }
        if (v == 2) { return MediaState.Paused; }
        if (v == 3) { return MediaState.Ended; }
        if (v == 4) { return MediaState.Failed; }
        return MediaState.Stopped;
    }

    public MediaElement() : base(VisualKind.Box) {
        Focusable = false;
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Media_AttachElement(__nativeHandle);
            Media_SetStretch(__nativeHandle, StretchToInt(_stretch));
            Media_SetLooping(__nativeHandle, _isLooping);
            Media_SetAutoPlay(__nativeHandle, _autoPlay);
            Media_SetVolume(__nativeHandle, _volume);
            Media_SetMuted(__nativeHandle, _isMuted);
            Media_SetSpeedRatio(__nativeHandle, _speedRatio);
        }
    }

    public override string GetTypeName() { return "MediaElement"; }

    public string Source {
        get { return _source; }
        set {
            string next = value == null ? "" : value;
            if (_source != next) {
                _source = next;
                if (ParseUtil.IsValidHandle(__nativeHandle)) {
                    Media_SetSource(__nativeHandle, _source);
                }
            }
        }
    }

    public Stretch Stretch {
        get { return _stretch; }
        set {
            if (_stretch != value) {
                _stretch = value;
                if (ParseUtil.IsValidHandle(__nativeHandle)) {
                    Media_SetStretch(__nativeHandle, StretchToInt(_stretch));
                }
            }
        }
    }

    public bool IsLooping {
        get { return _isLooping; }
        set {
            _isLooping = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Media_SetLooping(__nativeHandle, _isLooping);
            }
        }
    }

    public bool AutoPlay {
        get { return _autoPlay; }
        set {
            _autoPlay = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Media_SetAutoPlay(__nativeHandle, _autoPlay);
            }
        }
    }

    public float Volume {
        get { return _volume; }
        set {
            float v = value;
            if (v < 0.0f) { v = 0.0f; }
            if (v > 1.0f) { v = 1.0f; }
            _volume = v;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Media_SetVolume(__nativeHandle, _volume);
            }
        }
    }

    public bool IsMuted {
        get { return _isMuted; }
        set {
            _isMuted = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Media_SetMuted(__nativeHandle, _isMuted);
            }
        }
    }

    public float SpeedRatio {
        get { return _speedRatio; }
        set {
            _speedRatio = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Media_SetSpeedRatio(__nativeHandle, _speedRatio);
            }
        }
    }

    public MediaState State {
        get {
            if (!ParseUtil.IsValidHandle(__nativeHandle)) { return MediaState.Stopped; }
            return IntToMediaState(Media_GetState(__nativeHandle));
        }
    }

    public bool IsPlaying {
        get { return ParseUtil.IsValidHandle(__nativeHandle) && Media_GetState(__nativeHandle) == 1; }
    }

    public bool HasFailed {
        get { return ParseUtil.IsValidHandle(__nativeHandle) && Media_GetState(__nativeHandle) == 4; }
    }

    public float Position {
        get { return ParseUtil.IsValidHandle(__nativeHandle) ? Media_GetPosition(__nativeHandle) : 0.0f; }
    }

    public float NaturalDuration {
        get { return ParseUtil.IsValidHandle(__nativeHandle) ? Media_GetDuration(__nativeHandle) : 0.0f; }
    }

    public int NaturalVideoWidth {
        get { return ParseUtil.IsValidHandle(__nativeHandle) ? Media_GetNaturalWidth(__nativeHandle) : 0; }
    }

    public int NaturalVideoHeight {
        get { return ParseUtil.IsValidHandle(__nativeHandle) ? Media_GetNaturalHeight(__nativeHandle) : 0; }
    }

    public string LastError {
        get { return ParseUtil.IsValidHandle(__nativeHandle) ? Media_GetLastError(__nativeHandle) : ""; }
    }

    public bool HasAudio {
        get { return ParseUtil.IsValidHandle(__nativeHandle) && Media_HasActiveAudio(__nativeHandle); }
    }

    public void Play() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) { Media_Play(__nativeHandle); }
    }

    public void Pause() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) { Media_Pause(__nativeHandle); }
    }

    public void Stop() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) { Media_Stop(__nativeHandle); }
    }

    public void Close() {
        _source = "";
        if (ParseUtil.IsValidHandle(__nativeHandle)) { Media_Close(__nativeHandle); }
    }

    public bool Seek(float seconds) {
        return ParseUtil.IsValidHandle(__nativeHandle) && Media_Seek(__nativeHandle, seconds);
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Source") { Source = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "Stretch") {
            string s = DependencyObject.UnboxString(value, "Uniform");
            if (s == "None") { Stretch = Stretch.None; }
            else if (s == "Fill") { Stretch = Stretch.Fill; }
            else if (s == "UniformToFill") { Stretch = Stretch.UniformToFill; }
            else { Stretch = Stretch.Uniform; }
            return true;
        }
        if (propName == "IsLooping") { IsLooping = DependencyObject.UnboxBool(value, false); return true; }
        if (propName == "AutoPlay") { AutoPlay = DependencyObject.UnboxBool(value, true); return true; }
        if (propName == "IsMuted") { IsMuted = DependencyObject.UnboxBool(value, false); return true; }
        if (propName == "Volume") { Volume = DependencyObject.UnboxFloat(value, 1.0f); return true; }
        if (propName == "SpeedRatio") { SpeedRatio = DependencyObject.UnboxFloat(value, 1.0f); return true; }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "Source") { return DependencyObject.BoxString(_source); }
        if (propName == "IsLooping") { return DependencyObject.BoxBool(_isLooping); }
        if (propName == "AutoPlay") { return DependencyObject.BoxBool(_autoPlay); }
        if (propName == "IsMuted") { return DependencyObject.BoxBool(_isMuted); }
        if (propName == "Volume") { return DependencyObject.BoxFloat(_volume); }
        if (propName == "SpeedRatio") { return DependencyObject.BoxFloat(_speedRatio); }
        if (propName == "Position") { return DependencyObject.BoxFloat(Position); }
        if (propName == "NaturalDuration") { return DependencyObject.BoxFloat(NaturalDuration); }
        if (propName == "LastError") { return DependencyObject.BoxString(LastError); }
        return base.GetPropertyValue(propName);
    }
}
