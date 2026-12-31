module Aero.UI.Motion;
import Aero.UI;
import Aero.Native;
import Aero.UI.Motion.Native;

// ============================================================================
// Unified AeroMotion Frontend Controls:
//   MotionEventArgs, MotionOverlapHit, MotionColliderRole,
//   MotionInput, MotionSlot, MotionView, MotionStage
// Supports both .amob (AeroMotion binary) and .riv (Rive v7) natively.
// ============================================================================

public class MotionEventArgs : EventArgs {
    public int EventId { get; set; } = 0;
    public string Name { get; set; } = "";
    public int IntArg { get; set; } = 0;
    public float FloatArg { get; set; } = 0.0f;
    public string StringArg { get; set; } = "";

    public MotionEventArgs() {}
    public MotionEventArgs(int eventId, string name, int intArg, float floatArg, string stringArg) {
        EventId = eventId;
        Name = name == null ? "" : name;
        IntArg = intArg;
        FloatArg = floatArg;
        StringArg = stringArg == null ? "" : stringArg;
    }
}

public delegate void MotionEventHandler(object sender, MotionEventArgs e);

public static class MotionColliderRole {
    public static int Hitbox() { return 0; }
    public static int Hurtbox() { return 1; }
    public static int Trigger() { return 2; }
    public static int Any() { return 255; }
}

public class MotionOverlapHit : DependencyObject {
    public MotionView OwnerA { get; set; }
    public MotionView OwnerB { get; set; }
    public string ColliderNameA { get; set; } = "";
    public string ColliderNameB { get; set; } = "";
    public float ContactX { get; set; } = 0.0f;
    public float ContactY { get; set; } = 0.0f;
    public float Penetration { get; set; } = 0.0f;

    public MotionOverlapHit() {}
    public MotionOverlapHit(
        MotionView ownerA,
        MotionView ownerB,
        string nameA,
        string nameB,
        float contactX,
        float contactY,
        float penetration) {
        OwnerA = ownerA;
        OwnerB = ownerB;
        ColliderNameA = nameA == null ? "" : nameA;
        ColliderNameB = nameB == null ? "" : nameB;
        ContactX = contactX;
        ContactY = contactY;
        Penetration = penetration;
    }
}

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
    private static MotionView[] _activeViews;
    private static bool _motionHooksInstalled = false;
    internal static bool _pendingCleanup = false;

    public event MotionEventHandler MotionEvent;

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

    public MotionView() : base(VisualKind.Box) {
        _inputs = new MotionInput[0];
        _slots = new MotionSlot[0];
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Motion_AttachScene(__nativeHandle);
        }
        SyncInteractiveFlags();
        RegisterMotionView(this);
    }

    protected override bool IsSelfHitTestSolid() {
        return true;
    }

    private static void EnsureMotionHooks() {
        if (_motionHooksInstalled) { return; }
        _motionHooksInstalled = true;
        BindingEngine.AddPostFlushHook(() => { MotionView.FlushNativeMotionEvents(); });
        BindingEngine.AddFrameTickHook((float dt) => { MotionView.TickActiveMotionViews(); });
        UIElement.RegisterDisposeHook(() => { MotionView._pendingCleanup = true; });
    }

    private static void RegisterMotionView(MotionView view) {
        if (view == null) { return; }
        EnsureMotionHooks();
        if (_activeViews == null) { _activeViews = new MotionView[0]; }
        _activeViews.Push(view);
    }

    private static void CleanupDisposedViews() {
        _pendingCleanup = false;
        if (_activeViews == null || _activeViews.Length == 0) { return; }
        for (int i = _activeViews.Length - 1; i >= 0; i -= 1) {
            MotionView mv = _activeViews[i];
            if (mv == null || mv.IsDisposed || !ParseUtil.IsValidHandle(mv.__nativeHandle)) {
                _activeViews.RemoveAt(i);
            }
        }
    }

    public static void FlushNativeMotionEvents() {
        int count = Visual_BeginConsumeMotionEvents();
        if (count <= 0) { return; }
        for (int i = 0; i < count; i += 1) {
            object ownerObj = Visual_GetMotionEventOwner(i);
            MotionView mv = ownerObj as MotionView;
            if (mv == null || mv.IsDisposed) { continue; }
            var args = new MotionEventArgs(
                Visual_GetMotionEventId(i),
                Visual_GetMotionEventName(i),
                Visual_GetMotionEventInt(i),
                Visual_GetMotionEventFloat(i),
                Visual_GetMotionEventString(i));
            mv.OnNativeMotionEvent(args);
        }
    }

    public static void TickActiveMotionViews() {
        if (_pendingCleanup) { CleanupDisposedViews(); }
        if (_activeViews == null || _activeViews.Length == 0) { return; }
        for (int i = 0; i < _activeViews.Length; i += 1) {
            MotionView mv = _activeViews[i];
            if (mv == null || mv.IsDisposed || !mv._sourceLoaded || mv._isPaused) { continue; }
            if (mv._slots != null && mv._slots.Length > 0) {
                mv.SyncSlots();
            }
        }
    }

    internal void OnNativeMotionEvent(MotionEventArgs args) {
        if (args == null) { return; }
        MotionEvent(this, args);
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

    public void SetNodeTarget(string nodeName, float x, float y) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionNodeTarget(__nativeHandle, nodeName, x, y);
        }
    }

    public void SetNodeRotation(string nodeName, float rotDeg) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionNodeRotation(__nativeHandle, nodeName, rotDeg);
        }
    }

    public void SetNodeScale(string nodeName, float sx, float sy) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionNodeScale(__nativeHandle, nodeName, sx, sy);
        }
    }

    public void SetNodeOpacity(string nodeName, float opacity) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetMotionNodeOpacity(__nativeHandle, nodeName, opacity);
        }
    }

    public void ClearNodeTarget(string nodeName) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_ClearMotionNodeTarget(__nativeHandle, nodeName);
        }
    }

    public void ClearNodeRotation(string nodeName) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_ClearMotionNodeRotation(__nativeHandle, nodeName);
        }
    }

    public void ClearNodeScale(string nodeName) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_ClearMotionNodeScale(__nativeHandle, nodeName);
        }
    }

    public void ClearNodeOpacity(string nodeName) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_ClearMotionNodeOpacity(__nativeHandle, nodeName);
        }
    }

    public void ClearNodeOverrides(string nodeName) {
        if (nodeName == null || nodeName.Length == 0) { return; }
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_ClearMotionNodeOverrides(__nativeHandle, nodeName);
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

    public string QueryPointHit(float worldX, float worldY, int layerMask = 65535) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return ""; }
        return Visual_QueryMotionPointHit(__nativeHandle, worldX, worldY, layerMask);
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

public class MotionStage : Panel {
    private float _cameraX = 0.0f;
    private float _cameraY = 0.0f;
    private float _cameraZoom = 1.0f;
    private float _cameraRotation = 0.0f;

    public MotionStage() : base() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Motion_AttachStage(__nativeHandle);
        }
        SetNativeLayoutMode(LayoutMode.Canvas, 0.0f, 0.0f, 0, 0);
        ClipToBounds = true;
    }

    public override string GetTypeName() { return "MotionStage"; }

    public float CameraX {
        get { return _cameraX; }
        set {
            if (_cameraX != value) {
                _cameraX = value;
                SyncStageCamera();
            }
        }
    }

    public float CameraY {
        get { return _cameraY; }
        set {
            if (_cameraY != value) {
                _cameraY = value;
                SyncStageCamera();
            }
        }
    }

    public float CameraZoom {
        get { return _cameraZoom; }
        set {
            float z = value < 0.01f ? 0.01f : value;
            if (_cameraZoom != z) {
                _cameraZoom = z;
                SyncStageCamera();
            }
        }
    }

    public float CameraRotation {
        get { return _cameraRotation; }
        set {
            if (_cameraRotation != value) {
                _cameraRotation = value;
                SyncStageCamera();
            }
        }
    }

    public void SetCamera(float x, float y, float zoom, float rotationDeg = 0.0f) {
        _cameraX = x;
        _cameraY = y;
        _cameraZoom = zoom < 0.01f ? 0.01f : zoom;
        _cameraRotation = rotationDeg;
        SyncStageCamera();
    }

    public void SetLayerParallax(UIElement child, float parallaxX, float parallaxY) {
        if (child == null || !ParseUtil.IsValidHandle(child.__nativeHandle)) { return; }
        Visual_SetStageLayerParallax(child.__nativeHandle, parallaxX, parallaxY);
    }

    public float ScreenToWorldX(float screenX, float screenY) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return screenX; }
        return Visual_StageScreenToWorld(__nativeHandle, screenX, screenY, 0);
    }

    public float ScreenToWorldY(float screenX, float screenY) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return screenY; }
        return Visual_StageScreenToWorld(__nativeHandle, screenX, screenY, 1);
    }

    public float WorldToScreenX(float worldX, float worldY) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return worldX; }
        return Visual_StageWorldToScreen(__nativeHandle, worldX, worldY, 0);
    }

    public float WorldToScreenY(float worldX, float worldY) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return worldY; }
        return Visual_StageWorldToScreen(__nativeHandle, worldX, worldY, 1);
    }

    public MotionOverlapHit[] QueryOverlaps(int layerMask = 65535, int roleA = 255, int roleB = 255) {
        if (!ParseUtil.IsValidHandle(__nativeHandle)) { return new MotionOverlapHit[0]; }
        int count = Visual_QueryMotionOverlaps(__nativeHandle, layerMask, roleA, roleB);
        if (count <= 0) { return new MotionOverlapHit[0]; }
        MotionOverlapHit[] hits = new MotionOverlapHit[count];
        for (int i = 0; i < count; i += 1) {
            MotionView a = Visual_GetMotionOverlapOwnerA(i) as MotionView;
            MotionView b = Visual_GetMotionOverlapOwnerB(i) as MotionView;
            string nameA = Visual_GetMotionOverlapNameA(i);
            string nameB = Visual_GetMotionOverlapNameB(i);
            float cx = Visual_GetMotionOverlapContact(i, 0);
            float cy = Visual_GetMotionOverlapContact(i, 1);
            float pen = Visual_GetMotionOverlapContact(i, 2);
            hits[i] = new MotionOverlapHit(a, b, nameA, nameB, cx, cy, pen);
        }
        return hits;
    }

    private void SyncStageCamera() {
        if (ParseUtil.IsValidHandle(__nativeHandle)) {
            Visual_SetStageCamera(__nativeHandle, _cameraX, _cameraY, _cameraZoom, _cameraRotation);
        }
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "CameraX") { CameraX = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "CameraY") { CameraY = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "CameraZoom") { CameraZoom = DependencyObject.UnboxFloat(value, 1.0f); return true; }
        if (propName == "CameraRotation") { CameraRotation = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "CameraX") { return DependencyObject.BoxFloat(_cameraX); }
        if (propName == "CameraY") { return DependencyObject.BoxFloat(_cameraY); }
        if (propName == "CameraZoom") { return DependencyObject.BoxFloat(_cameraZoom); }
        if (propName == "CameraRotation") { return DependencyObject.BoxFloat(_cameraRotation); }
        return base.GetPropertyValue(propName);
    }
}
