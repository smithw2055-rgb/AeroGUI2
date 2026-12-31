module Aero.UI.Motion;
import Aero.UI;
import Aero.Native;

// ============================================================================
// Rive Compatibility Controls (backed by MotionView)
// ============================================================================

public class RiveInput : FrameworkElement {
    private string _inputName = "";
    private DependencyObject _inputValueBox;
    internal RiveControl _ownerRive;

    public RiveInput() : base(VisualKind.Box) {
        Visibility = Visibility.Collapsed;
        IsHitTestVisible = false;
    }
    public RiveInput(string name, object val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxObject(val);
    }
    public RiveInput(string name, bool val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxBool(val);
    }
    public RiveInput(string name, float val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxFloat(val);
    }
    public RiveInput(string name, int val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxInt(val);
    }
    public RiveInput(string name, string val) : this() {
        _inputName = name == null ? "" : name;
        _inputValueBox = DependencyObject.BoxString(val);
    }

    public override string GetTypeName() { return "RiveInput"; }

    public string InputName {
        get { return _inputName; }
        set { _inputName = value == null ? "" : value; NotifyOwnerRive(); }
    }

    public object InputValue {
        get { return DependencyObject.Unbox(_inputValueBox); }
        set { _inputValueBox = DependencyObject.BoxObject(value); NotifyOwnerRive(); }
    }
    public DependencyObject InputValueBox {
        get { return _inputValueBox; }
        set { _inputValueBox = value; NotifyOwnerRive(); }
    }
    public void SetInputValueString(string v) { _inputValueBox = DependencyObject.BoxString(v); NotifyOwnerRive(); }
    public void SetInputValueFloat(float v) { _inputValueBox = DependencyObject.BoxFloat(v); NotifyOwnerRive(); }
    public void SetInputValueBool(bool v) { _inputValueBox = DependencyObject.BoxBool(v); NotifyOwnerRive(); }

    private void NotifyOwnerRive() {
        if (_ownerRive != null) { _ownerRive.OnInputChanged(); }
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

public class RiveControl : Control {
    private string _source = "";
    private string _resolvedAmobSource = "";
    private Stretch _stretch = Stretch.Uniform;
    private RiveInput[] _inputs;
    private MotionView _motionView;

    public RiveControl() : base() {
        _inputs = new RiveInput[0];
        Focusable = false;
        IsTabStop = false;
    }

    public static void TickAll() { }
    public static void TickAll(float dt) { }

    public override string GetTypeName() { return "RiveControl"; }

    private static string ResolveMotionSource(string raw) {
        if (raw == null) { return ""; }
        string clean = raw.Trim();
        if (clean.Length >= 7 && clean.Substring(0, 7) == "rive://") {
            clean = clean.Substring(7);
        }
        int qIdx = clean.IndexOf("?");
        if (qIdx >= 0) {
            clean = clean.Substring(0, qIdx);
        }
        if (clean.Length >= 4) {
            string ext = clean.Substring(clean.Length - 4, 4).ToLower();
            if (ext == ".riv") {
                clean = clean.Substring(0, clean.Length - 4) + ".amob";
            }
        }
        return clean;
    }

    public string Source {
        get { return _source; }
        set {
            string next = value == null ? "" : value;
            if (_source != next) {
                _source = next;
                _resolvedAmobSource = ResolveMotionSource(_source);
            }
            SyncRiveVisual();
        }
    }
    public Stretch Stretch {
        get { return _stretch; }
        set { _stretch = value; SyncRiveVisual(); }
    }

    public RiveInput[] Inputs() { return _inputs; }
    public void AddInput(RiveInput input) {
        if (input != null) {
            input._ownerRive = this;
            _inputs.Push(input);
            AddChild(input);
            OnInputChanged();
        }
    }

    internal void OnInputChanged() {
        SyncRiveVisual();
    }

    public static void SetSource(UIElement el, string src) {
        if (el is RiveControl) { (el as RiveControl).Source = src; }
        else if (el != null) { el.SetPropertyValue("RiveControl.Source", DependencyObject.BoxString(src)); }
    }
    public static string GetSource(UIElement el) {
        if (el is RiveControl) { return (el as RiveControl).Source; }
        if (el != null) { return DependencyObject.UnboxString(el.GetPropertyValue("RiveControl.Source"), ""); }
        return "";
    }

    internal void SyncRiveVisual() {
        if (_motionView == null) { return; }
        _motionView.Visibility = Visibility.Visible;
        _motionView.Stretch = _stretch;
        if (_resolvedAmobSource.Length == 0 && _source.Length > 0) {
            _resolvedAmobSource = ResolveMotionSource(_source);
        }
        if (_motionView.Source != _resolvedAmobSource) {
            _motionView.Source = _resolvedAmobSource;
        }
        if (_inputs != null) {
            for (int mi = 0; mi < _inputs.Length; mi += 1) {
                RiveInput ri = _inputs[mi];
                if (ri != null && ri.InputName.Length > 0 && ri.InputValueBox != null) {
                    if (ri.InputValueBox is BoxedBool) {
                        _motionView.SetBool(ri.InputName, (ri.InputValueBox as BoxedBool).Value);
                    } else {
                        _motionView.SetNumber(ri.InputName, DependencyObject.UnboxFloat(ri.InputValueBox, 0.0f));
                    }
                }
            }
        }
    }

    protected override UIElement CreateDefaultTemplate() {
        var host = new Grid();
        host.HorizontalAlignment = HorizontalAlignment.Stretch;
        host.VerticalAlignment = VerticalAlignment.Stretch;
        _motionView = new MotionView();
        _motionView.HorizontalAlignment = HorizontalAlignment.Stretch;
        _motionView.VerticalAlignment = VerticalAlignment.Stretch;
        host.AddChild(_motionView);
        SyncRiveVisual();
        return host;
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Source" || propName == "RiveControl.Source") { Source = DependencyObject.UnboxString(value, ""); return true; }
        if (propName == "Stretch") {
            if (value is BoxedInt) { Stretch = EnumConvert.ToStretch((value as BoxedInt).Value); return true; }
            string ss = DependencyObject.UnboxString(value, "Uniform");
            if (ss == "Fill") { Stretch = Stretch.Fill; return true; }
            if (ss == "None") { Stretch = Stretch.None; return true; }
            if (ss == "UniformToFill") { Stretch = Stretch.UniformToFill; return true; }
            Stretch = Stretch.Uniform;
            return true;
        }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "Source" || propName == "RiveControl.Source") { return DependencyObject.BoxString(_source); }
        return base.GetPropertyValue(propName);
    }
}
