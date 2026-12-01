module Aero.UI;
import Aero.Native;

// ============================================================================
// Unified AeroMotion Frontend Controls: MotionInput, MotionSlot, MotionView
// Supports both .amob (AeroMotion binary) and .riv (Rive v7) natively.
// ============================================================================

public class MotionInput : FrameworkElement {
    private string _inputName = "";
    private DependencyObject _inputValueBox;
    internal MotionView _ownerMotion;

    public MotionInput() : base(VisualKind.Box) {
        Visibility = Visibility.Collapsed;
        IsHitTestVisible = false;
    }
    public MotionInput(string name, object val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxObject(val);
    }
    public MotionInput(string name, bool val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxBool(val);
    }
    public MotionInput(string name, float val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxFloat(val);
    }
    public MotionInput(string name, int val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxInt(val);
    }
    public MotionInput(string name, string val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxString(val);
    }

    public override string GetTypeName() { return "MotionInput"; }

    public string InputName {
        get { return _inputName; }
        set { _inputName = value == null ? "" : value; NotifyOwner(); }
    }

    public object InputValue {
        get { return DependencyObject.Unbox(_inputValueBox); }
        set { _inputValueBox = DependencyObject.BoxObject(value); NotifyOwner(); }
    }

    public DependencyObject InputValueBox {
        get { return _inputValueBox; }
        set { _inputValueBox = value; NotifyOwner(); }
    }

    public void SetInputValueString(string v) { _inputValueBox = DependencyObject.BoxString(v); NotifyOwner(); }
    public void SetInputValueFloat(float v) { _inputValueBox = DependencyObject.BoxFloat(v); NotifyOwner(); }
    public void SetInputValueBool(bool v) { _inputValueBox = DependencyObject.BoxBool(v); NotifyOwner(); }

    private void NotifyOwner() {
        if (_ownerMotion != null) { _ownerMotion.ApplySingleInput(this); }
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "InputName") { InputName = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "InputValue") { InputValueBox = value; return true; }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "InputName") { return DependencyObject.BoxString(_inputName); }
        if (propName == "InputValue") { return _inputValueBox; }
        return base.GetPropertyValue(propName);
    }
}

public class MotionSlot : Decorator {
    private string _targetNode = "";
    private bool _followRotation = true;
    private bool _followScale = true;
    private float _offsetX = 0.0f;
    private float _offsetY = 0.0f;
    internal MotionView _ownerMotion;

    public MotionSlot() : base() {
        HorizontalAlignment = HorizontalAlignment.Left;
        VerticalAlignment = VerticalAlignment.Top;
    }

    public override string GetTypeName() { return "MotionSlot"; }

    public string TargetNode {
        get { return _targetNode; }
        set { _targetNode = value == null ? "" : value; SyncFromOwner(); }
    }
    public bool FollowRotation {
        get { return _followRotation; }
        set { _followRotation = value; SyncFromOwner(); }
    }
    public bool FollowScale {
        get { return _followScale; }
        set { _followScale = value; SyncFromOwner(); }
    }
    public float OffsetX {
        get { return _offsetX; }
        set { _offsetX = value; SyncFromOwner(); }
    }
    public float OffsetY {
        get { return _offsetY; }
        set { _offsetY = value; SyncFromOwner(); }
    }

    internal void SyncFromOwner() {
        if (_ownerMotion == null || _targetNode.Length == 0) { return; }
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return; }
        float x = _ownerMotion.GetNodeX(_targetNode) + _offsetX;
        float y = _ownerMotion.GetNodeY(_targetNode) + _offsetY;
        float rot = _followRotation ? _ownerMotion.GetNodeRotationDeg(_targetNode) : 0.0f;
        float sx = _followScale ? _ownerMotion.GetNodeScaleX(_targetNode) : 1.0f;
        float sy = _followScale ? _ownerMotion.GetNodeScaleY(_targetNode) : 1.0f;
        Visual_SetTransform2D(__nativeHandle, x, y, sx, sy, rot, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "TargetNode") { TargetNode = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "FollowRotation") { FollowRotation = DependencyObject.UnboxBool(value, true); return true; }
        if (propName == "FollowScale") { FollowScale = DependencyObject.UnboxBool(value, true); return true; }
        if (propName == "OffsetX") { OffsetX = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "OffsetY") { OffsetY = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "TargetNode") { return DependencyObject.BoxString(_targetNode); }
        if (propName == "FollowRotation") { return DependencyObject.BoxBool(_followRotation); }
        if (propName == "FollowScale") { return DependencyObject.BoxBool(_followScale); }
        if (propName == "OffsetX") { return DependencyObject.BoxFloat(_offsetX); }
        if (propName == "OffsetY") { return DependencyObject.BoxFloat(_offsetY); }
        return base.GetPropertyValue(propName);
    }
}

public class MotionView : FrameworkElement {
    private string _source = "";
    private string _artboard = "";
    private string _stateMachine = "";
    private Stretch _stretch = Stretch.Uniform;
    private StretchDirection _stretchDirection = StretchDirection.Both;
    private uint _tintRgba = 4294967295u;
    private bool _isPaused = false;
    private float _speed = 1.0f;
    private bool _sourceLoaded = false;
    private MotionInput[] _inputs;
    private MotionSlot[] _slots;

    public MotionView() : base(VisualKind.MotionScene) {
        _inputs = new MotionInput[0];
        _slots = new MotionSlot[0];
        SyncInteractiveFlags();
    }

    public override string GetTypeName() { return "MotionView"; }

    public string Source {
        get { return _source; }
        set {
            string next = value == null ? "" : value;
            if (_source != next) {
                _source = next;
                ReloadMotionSource();
            }
        }
    }

    public string Artboard {
        get { return _artboard; }
        set {
            string next = value == null ? "" : value;
            if (_artboard != next) {
                _artboard = next;
                if (_source.Length > 0) { ReloadMotionSource(); }
            }
        }
    }

    public string StateMachine {
        get { return _stateMachine; }
        set {
            string next = value == null ? "" : value;
            if (_stateMachine != next) {
                _stateMachine = next;
                if (_source.Length > 0) { ReloadMotionSource(); }
            }
        }
    }

    public Stretch Stretch {
        get { return _stretch; }
        set {
            if (_stretch != value) {
                _stretch = value;
                SyncStretch();
            }
        }
    }

    public StretchDirection StretchDirection {
        get { return _stretchDirection; }
        set {
            if (_stretchDirection != value) {
                _stretchDirection = value;
                SyncStretch();
            }
        }
    }

    public bool IsPaused {
        get { return _isPaused; }
        set {
            _isPaused = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Visual_SetMotionPaused(__nativeHandle, _isPaused);
            }
        }
    }

    public float Speed {
        get { return _speed; }
        set {
            _speed = value;
            if (ParseUtil.IsValidHandle(__nativeHandle)) {
                Visual_SetMotionSpeed(__nativeHandle, _speed);
            }
        }
    }

    public bool IsSourceLoaded { get { return _sourceLoaded; } }

    public MotionInput[] Inputs() { return _inputs; }
    public MotionSlot[] Slots() { return _slots; }

    public void AddInput(MotionInput input) {
        if (input == null) { return; }
        input._ownerMotion = this;
        _inputs.Push(input);
        AddChild(input);
        ApplySingleInput(input);
    }

    public void AddSlot(MotionSlot slot) {
        if (slot == null) { return; }
        slot._ownerMotion = this;
        _slots.Push(slot);
        AddChild(slot);
        slot.SyncFromOwner();
    }

    public void SetBool(string name, bool value) {
        if (name == null || name.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionBool(__nativeHandle, name, value);
        }
    }

    public void SetNumber(string name, float value) {
        if (name == null || name.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionNumber(__nativeHandle, name, value);
        }
    }

    public void FireTrigger(string name) {
        if (name == null || name.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_FireMotionTrigger(__nativeHandle, name);
        }
    }

    public void PlayClip(int clipIdx, float startTimeSec) {
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_PlayMotionClip(__nativeHandle, clipIdx, startTimeSec);
        }
    }

    public float GetNodeX(string nodeName) {
        if (!ParseUtil.IsValidHandle(__nativeHandle) || nodeName == null) { return 0.0f; }
        return Visual_GetMotionNodeTransform(__nativeHandle, nodeName, 0);
    }
    public float GetNodeY(string nodeName) {
        if (!ParseUtil.IsValidHandle(__nativeHandle) || nodeName == null) { return 0.0f; }
        return Visual_GetMotionNodeTransform(__nativeHandle, nodeName, 1);
    }
    public float GetNodeRotationDeg(string nodeName) {
        if (!ParseUtil.IsValidHandle(__nativeHandle) || nodeName == null) { return 0.0f; }
        return Visual_GetMotionNodeTransform(__nativeHandle, nodeName, 2);
    }
    public float GetNodeScaleX(string nodeName) {
        if (!ParseUtil.IsValidHandle(__nativeHandle) || nodeName == null) { return 1.0f; }
        return Visual_GetMotionNodeTransform(__nativeHandle, nodeName, 3);
    }
    public float GetNodeScaleY(string nodeName) {
        if (!ParseUtil.IsValidHandle(__nativeHandle) || nodeName == null) { return 1.0f; }
        return Visual_GetMotionNodeTransform(__nativeHandle, nodeName, 4);
    }

    public void SyncSlots() {
        if (_slots == null) { return; }
        for (int i = 0; i < _slots.Length; i += 1) {
            if (_slots[i] != null) { _slots[i].SyncFromOwner(); }
        }
    }

    internal void ApplySingleInput(MotionInput mi) {
        if (mi == null || mi.InputName.Length == 0 || mi.InputValueBox == null) { return; }
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return; }
        DependencyObject box = mi.InputValueBox;
        if (box is BoxedBool) {
            Visual_SetMotionBool(__nativeHandle, mi.InputName, (box as BoxedBool).Value);
        } else {
            float fv = DependencyObject.UnboxFloat(box, 0.0f);
            Visual_SetMotionNumber(__nativeHandle, mi.InputName, fv);
        }
    }

    private void SyncStretch() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionStretch(
                __nativeHandle,
                EnumConvert.ToInt(_stretch),
                EnumConvert.ToInt(_stretchDirection),
                _tintRgba);
        }
    }

    private void ReloadMotionSource() {
        _sourceLoaded = false;
        if (!ParseUtil.IsValidHandle(__nativeHandle) || _source.Length == 0) {
            return;
        }
        _sourceLoaded = Visual_SetMotionSource(__nativeHandle, _source, _artboard, _stateMachine);
        SyncStretch();
        if (_isPaused) { Visual_SetMotionPaused(__nativeHandle, true); }
        if (_speed != 1.0f) { Visual_SetMotionSpeed(__nativeHandle, _speed); }
        if (_inputs != null) {
            for (int i = 0; i < _inputs.Length; i += 1) {
                ApplySingleInput(_inputs[i]);
            }
        }
        SyncSlots();
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Source") { Source = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "Artboard") { Artboard = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "StateMachine") { StateMachine = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "IsPaused") { IsPaused = DependencyObject.UnboxBool(value, false); return true; }
        if (propName == "Speed") { Speed = DependencyObject.UnboxFloat(value, 1.0f); return true; }
        if (propName == "Stretch") {
            if (value is BoxedInt) { Stretch = EnumConvert.ToStretch((value as BoxedInt).Value); return true; }
            string ss = DependencyObject.UnboxString(value, "Uniform");
            if (ss == "Fill") { Stretch = Stretch.Fill; return true; }
            if (ss == "None") { Stretch = Stretch.None; return true; }
            if (ss == "UniformToFill") { Stretch = Stretch.UniformToFill; return true; }
            Stretch = Stretch.Uniform;
            return true;
        }
        if (propName == "StretchDirection") {
            if (value is BoxedInt) { StretchDirection = EnumConvert.ToStretchDirection((value as BoxedInt).Value); return true; }
            string sd = DependencyObject.UnboxString(value, "Both");
            if (sd == "UpOnly") { StretchDirection = StretchDirection.UpOnly; return true; }
            if (sd == "DownOnly") { StretchDirection = StretchDirection.DownOnly; return true; }
            StretchDirection = StretchDirection.Both;
            return true;
        }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "Source") { return DependencyObject.BoxString(_source); }
        if (propName == "Artboard") { return DependencyObject.BoxString(_artboard); }
        if (propName == "StateMachine") { return DependencyObject.BoxString(_stateMachine); }
        if (propName == "IsPaused") { return DependencyObject.BoxBool(_isPaused); }
        if (propName == "Speed") { return DependencyObject.BoxFloat(_speed); }
        return base.GetPropertyValue(propName);
    }
}
