module Aero.Samples.CustomControls;
import Aero.UI;
import Aero.Native;
import RealScript.Math;

// ============================================================================
// 1. DateTimeControl, RadialTicks & RadialNeedle (100% RealScript Toolkit)
// ============================================================================

public class DateTimeControl : Control {
    private int _year = 2026;
    private int _month = 11;
    private int _day = 16;
    private int _hour = 12;
    private int _minute = 0;
    private int _second = 0;
    private string _format = "yyyy-MM-dd HH:mm:ss";
    private bool _showDate = true;
    private bool _showTime = true;
    private bool _useSystemTime = false;
    private int _lastSysSec = -1;
    private int _lastSysMsBucket = -1;
    private static DateTimeControl[] _liveClocks;
    private static bool _sysHookInstalled = false;
    private TextBlock _display;

    public event EventHandler DateTimeChanged;

    public DateTimeControl() : base() {
    }

    public override string GetTypeName() { return "DateTimeControl"; }

    protected virtual void OnTimeChanged() {}
    protected virtual void OnLiveSystemTimeSample(int yr, int mo, int dy, int hr, int mn, int sc) {
        SetDateTime(yr, mo, dy, hr, mn, sc);
    }
    protected virtual void OnLiveSystemTimeSampleMs(int yr, int mo, int dy, int hr, int mn, int sc, int ms) {
        OnLiveSystemTimeSample(yr, mo, dy, hr, mn, sc);
    }

    private static void RegisterLiveClock(DateTimeControl clock) {
        if (clock == null) { return; }
        if (_liveClocks == null) { _liveClocks = new DateTimeControl[0]; }
        for (int i = 0; i < _liveClocks.Length; i += 1) {
            if (_liveClocks[i] == clock) { return; }
        }
        _liveClocks.Push(clock);
        if (!_sysHookInstalled) {
            _sysHookInstalled = true;
            BindingEngine.AddPreFlushHook(() => { DateTimeControl.TickLiveClocks(); });
            UIElement.RegisterDisposeHook(() => { DateTimeControl.CleanupDisposed(); });
        }
    }

    public static void CleanupDisposed() {
        if (_liveClocks == null) { return; }
        for (int i = _liveClocks.Length - 1; i >= 0; i -= 1) {
            if (_liveClocks[i] == null || _liveClocks[i].IsDisposed) {
                _liveClocks.RemoveAt(i);
            }
        }
    }

    public static void TickLiveClocks() {
        if (_liveClocks == null || _liveClocks.Length == 0) { return; }
        int w = 0;
        for (int i = 0; i < _liveClocks.Length; i += 1) {
            DateTimeControl dt = _liveClocks[i];
            if (dt == null || dt.IsDisposed) { continue; }
            if (w != i) { _liveClocks[w] = dt; }
            w += 1;
            if (dt._useSystemTime) {
                dt.SyncFromSystemTime();
            }
        }
        while (_liveClocks.Length > w) {
            _liveClocks.RemoveAt(_liveClocks.Length - 1);
        }
    }

    public void SyncFromSystemTime() {
        if (!_useSystemTime || IsDisposed) { return; }
        Host_RequestWakeAfterMs(100);
        int yr = Host_GetLocalTimePart(0);
        int mo = Host_GetLocalTimePart(1);
        int dy = Host_GetLocalTimePart(2);
        int hr = Host_GetLocalTimePart(3);
        int mn = Host_GetLocalTimePart(4);
        int sc = Host_GetLocalTimePart(5);
        int ms = Host_GetLocalTimePart(6);
        int msBucket = ms / 16;
        if (yr <= 0) { return; }
        if (msBucket == _lastSysMsBucket && sc == _lastSysSec &&
            dy == _day && mo == _month && yr == _year &&
            hr == _hour && mn == _minute) {
            return;
        }
        _lastSysSec = sc;
        _lastSysMsBucket = msBucket;
        OnLiveSystemTimeSampleMs(yr, mo, dy, hr, mn, sc, ms);
    }

    protected override void OnLoaded() {
        base.OnLoaded();
        if (_useSystemTime) {
            SyncFromSystemTime();
        }
    }

    public int Year { get { return _year; } set { _year = value; SyncDisplay(); OnTimeChanged(); } }
    public int Month { get { return _month; } set { _month = ClampRange(value, 1, 12); SyncDisplay(); OnTimeChanged(); } }
    public int Day { get { return _day; } set { _day = ClampRange(value, 1, DaysInMonth(_year, _month)); SyncDisplay(); OnTimeChanged(); } }
    public int Hour { get { return _hour; } set { _hour = ClampRange(value, 0, 23); SyncDisplay(); OnTimeChanged(); } }
    public int Minute { get { return _minute; } set { _minute = ClampRange(value, 0, 59); SyncDisplay(); OnTimeChanged(); } }
    public int Second { get { return _second; } set { _second = ClampRange(value, 0, 59); SyncDisplay(); OnTimeChanged(); } }
    public bool ShowDate { get { return _showDate; } set { _showDate = value; SyncDisplay(); } }
    public bool ShowTime { get { return _showTime; } set { _showTime = value; SyncDisplay(); } }
    public bool UseSystemTime {
        get { return _useSystemTime; }
        set {
            _useSystemTime = value;
            if (value) {
                RegisterLiveClock(this);
                SyncFromSystemTime();
            }
        }
    }
    public string Format {
        get { return _format; }
        set { _format = value == null ? "yyyy-MM-dd HH:mm:ss" : value; SyncDisplay(); }
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Year") { Year = DependencyObject.UnboxInt(value, _year); return true; }
        if (propName == "Month") { Month = DependencyObject.UnboxInt(value, _month); return true; }
        if (propName == "Day") { Day = DependencyObject.UnboxInt(value, _day); return true; }
        if (propName == "Hour") { Hour = DependencyObject.UnboxInt(value, _hour); return true; }
        if (propName == "Minute") { Minute = DependencyObject.UnboxInt(value, _minute); return true; }
        if (propName == "Second") { Second = DependencyObject.UnboxInt(value, _second); return true; }
        if (propName == "Format") { Format = DependencyObject.UnboxString(value, _format); return true; }
        if (propName == "ShowDate") { ShowDate = DependencyObject.UnboxBool(value, _showDate); return true; }
        if (propName == "ShowTime") { ShowTime = DependencyObject.UnboxBool(value, _showTime); return true; }
        if (propName == "UseSystemTime") { UseSystemTime = DependencyObject.UnboxBool(value, false); return true; }
        return base.SetPropertyValue(propName, value);
    }

    public override DependencyObject GetPropertyValue(string propName) {
        if (propName == "Year") { return DependencyObject.BoxInt(_year); }
        if (propName == "Month") { return DependencyObject.BoxInt(_month); }
        if (propName == "Day") { return DependencyObject.BoxInt(_day); }
        if (propName == "Hour") { return DependencyObject.BoxInt(_hour); }
        if (propName == "Minute") { return DependencyObject.BoxInt(_minute); }
        if (propName == "Second") { return DependencyObject.BoxInt(_second); }
        if (propName == "Format") { return DependencyObject.BoxString(_format); }
        if (propName == "ShowDate") { return DependencyObject.BoxBool(_showDate); }
        if (propName == "ShowTime") { return DependencyObject.BoxBool(_showTime); }
        if (propName == "UseSystemTime") { return DependencyObject.BoxBool(UseSystemTime); }
        return base.GetPropertyValue(propName);
    }

    public void SetDateTime(int year, int month, int day, int hour = 0, int minute = 0, int second = 0) {
        _year = year;
        _month = ClampRange(month, 1, 12);
        _day = ClampRange(day, 1, DaysInMonth(_year, _month));
        _hour = ClampRange(hour, 0, 23);
        _minute = ClampRange(minute, 0, 59);
        _second = ClampRange(second, 0, 59);
        SyncDisplay();
        OnTimeChanged();
        DateTimeChanged(this, EventArgs.Empty());
    }

    public void AdvanceSeconds(int deltaSeconds) {
        int total = _hour * 3600 + _minute * 60 + _second + deltaSeconds;
        while (total >= 86400) {
            total -= 86400;
            AdvanceOneDay();
        }
        while (total < 0) {
            total += 86400;
            StepBackOneDay();
        }
        _hour = total / 3600;
        _minute = (total % 3600) / 60;
        _second = total % 60;
        SyncDisplay();
        OnTimeChanged();
        DateTimeChanged(this, EventArgs.Empty());
    }

    private void AdvanceOneDay() {
        _day += 1;
        if (_day > DaysInMonth(_year, _month)) {
            _day = 1;
            _month += 1;
            if (_month > 12) { _month = 1; _year += 1; }
        }
    }

    private void StepBackOneDay() {
        _day -= 1;
        if (_day < 1) {
            _month -= 1;
            if (_month < 1) { _month = 12; _year -= 1; }
            _day = DaysInMonth(_year, _month);
        }
    }

    public static bool IsLeapYear(int y) {
        return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
    }

    public static int DaysInMonth(int y, int m) {
        if (m == 2) { return IsLeapYear(y) ? 29 : 28; }
        if (m == 4 || m == 6 || m == 9 || m == 11) { return 30; }
        return 31;
    }

    // Returns 0=Sunday .. 6=Saturday
    public int DayOfWeek() {
        int y = _year;
        int m = _month;
        if (m < 3) { m += 12; y -= 1; }
        int k = y % 100;
        int j = y / 100;
        int h = (_day + (13 * (m + 1)) / 5 + k + k / 4 + j / 4 + 5 * j) % 7;
        return (h + 6) % 7;
    }

    private static int ClampRange(int v, int lo, int hi) {
        if (v < lo) { return lo; }
        if (v > hi) { return hi; }
        return v;
    }

    private static string Pad2(int v) {
        return v < 10 ? ("0" + v) : ("" + v);
    }

    private static string Pad4(int v) {
        if (v < 10) { return "000" + v; }
        if (v < 100) { return "00" + v; }
        if (v < 1000) { return "0" + v; }
        return "" + v;
    }

    public string FormattedText() {
        if (_format.Length > 0 && _format != "yyyy-MM-dd HH:mm:ss") {
            return _format
                .Replace("yyyy", Pad4(_year))
                .Replace("MM", Pad2(_month))
                .Replace("dd", Pad2(_day))
                .Replace("HH", Pad2(_hour))
                .Replace("mm", Pad2(_minute))
                .Replace("ss", Pad2(_second));
        }
        string d = _showDate ? (Pad4(_year) + "-" + Pad2(_month) + "-" + Pad2(_day)) : "";
        string t = _showTime ? (Pad2(_hour) + ":" + Pad2(_minute) + ":" + Pad2(_second)) : "";
        if (d.Length > 0 && t.Length > 0) { return d + " " + t; }
        return d + t;
    }

    private void SyncDisplay() {
        BumpPropEpoch();
        BindingEngine.MarkFlushDirty();
        if (_display != null) {
            _display.Text = FormattedText();
            _display.Foreground = Foreground;
            _display.FontSize = FontSize;
        }
    }

    protected override UIElement CreateDefaultTemplate() {
        _display = new TextBlock(FormattedText());
        _display.Foreground = Foreground;
        _display.FontSize = FontSize;
        _display.FontFamily = FontFamily;
        _display.VerticalAlignment = VerticalAlignment.Center;
        return _display;
    }
}

public class RadialTicks : CustomDrawElement {
    private int _tickCount = 60;
    private int _majorStep = 5;
    private float _startAngleDeg = -225.0f;
    private float _sweepAngleDeg = 270.0f;
    private float _minorLength = 6.0f;
    private float _majorLength = 13.0f;
    private float _strokeThickness = 1.5f;
    private float _majorThickness = 2.5f;
    private float _inset = 4.0f;
    private Brush _strokeBrush;
    private Brush _majorStrokeBrush;
    private float _minimum = 0.0f;
    private float _maximum = 60.0f;
    private float _spacing = 1.0f;
    private float _minAngle = 0.0f;
    private float _maxAngle = 360.0f;
    private bool _useRangeMode = false;

    public RadialTicks() : base() {
        _strokeBrush = new SolidColorBrush("#FF64748B");
        _majorStrokeBrush = new SolidColorBrush("#FFF1F5F9");
    }

    public override string GetTypeName() { return "RadialTicks"; }

    public int TickCount { get { return _tickCount; } set { _tickCount = value > 1 ? value : 2; InvalidateDraw(); } }
    public int MajorStep { get { return _majorStep; } set { _majorStep = value > 0 ? value : 1; InvalidateDraw(); } }
    public float StartAngleDeg { get { return _startAngleDeg; } set { _startAngleDeg = value; InvalidateDraw(); } }
    public float SweepAngleDeg { get { return _sweepAngleDeg; } set { _sweepAngleDeg = value; InvalidateDraw(); } }
    public float MinorLength { get { return _minorLength; } set { _minorLength = value; InvalidateDraw(); } }
    public float MajorLength { get { return _majorLength; } set { _majorLength = value; InvalidateDraw(); } }
    public Brush Stroke { get { return _strokeBrush; } set { _strokeBrush = value; InvalidateDraw(); } }
    public Brush MajorStroke { get { return _majorStrokeBrush; } set { _majorStrokeBrush = value; InvalidateDraw(); } }

    public float Minimum { get { return _minimum; } set { _minimum = value; RecomputeFromRange(); } }
    public float Maximum { get { return _maximum; } set { _maximum = value; RecomputeFromRange(); } }
    public float Spacing { get { return _spacing; } set { _spacing = value > 0.0f ? value : 1.0f; RecomputeFromRange(); } }
    public float MinAngle { get { return _minAngle; } set { _minAngle = value; RecomputeFromAngles(); } }
    public float MaxAngle { get { return _maxAngle; } set { _maxAngle = value; RecomputeFromAngles(); } }
    public float TickLength {
        get { return _minorLength; }
        set { _minorLength = value; _majorLength = value; InvalidateDraw(); }
    }
    public float TickWidth {
        get { return _strokeThickness; }
        set { _strokeThickness = value; _majorThickness = value; InvalidateDraw(); }
    }
    public Brush Brush {
        get { return _strokeBrush; }
        set { _strokeBrush = value; _majorStrokeBrush = value; InvalidateDraw(); }
    }

    private void RecomputeFromRange() {
        _useRangeMode = true;
        float span = Math.Maxf(0.0f, _maximum - _minimum);
        int cnt = (int)(span / Math.Maxf(0.001f, _spacing) + 0.0001f);
        if (_sweepAngleDeg < 359.5f) { cnt = cnt + 1; }
        _tickCount = cnt > 1 ? cnt : 2;
        _majorStep = 1;
        InvalidateDraw();
    }

    private void RecomputeFromAngles() {
        _useRangeMode = true;
        _startAngleDeg = _minAngle - 90.0f;
        _sweepAngleDeg = _maxAngle - _minAngle;
        RecomputeFromRange();
    }

    public override void OnRender(DrawingContext dc) {
        float w = ActualWidth > 0.0f ? ActualWidth : (ParseUtil.IsFinite(Width) ? Width : 180.0f);
        float h = ActualHeight > 0.0f ? ActualHeight : (ParseUtil.IsFinite(Height) ? Height : 180.0f);
        float cx = w * 0.5f;
        float cy = h * 0.5f;
        float inset = Math.Maxf(_inset, Padding.Left);
        float outerR = Math.Maxf(8.0f, Math.Minf(cx, cy) - inset);
        float degToRad = 0.0174532925f;

        uint minorCol = _strokeBrush != null ? _strokeBrush.ResolveRgba() : ParseUtil.PackArgb(255u, 100u, 116u, 139u);
        uint majorCol = _majorStrokeBrush != null ? _majorStrokeBrush.ResolveRgba() : ParseUtil.PackArgb(255u, 241u, 245u, 249u);

        int denom = (_useRangeMode && Math.Absf(_sweepAngleDeg) >= 359.5f)
            ? (_tickCount > 0 ? _tickCount : 1)
            : (_tickCount > 1 ? (_tickCount - 1) : 1);
        for (int i = 0; i < _tickCount; i += 1) {
            bool isMajor = (i % _majorStep) == 0;
            float t = (float)i / (float)denom;
            float rad = (_startAngleDeg + t * _sweepAngleDeg) * degToRad;
            float dx = Math.Cosf(rad);
            float dy = Math.Sinf(rad);
            float innerR = Math.Maxf(2.0f, outerR - (isMajor ? _majorLength : _minorLength));
            dc.DrawLine(
                cx + dx * innerR, cy + dy * innerR,
                cx + dx * outerR, cy + dy * outerR,
                isMajor ? majorCol : minorCol,
                isMajor ? _majorThickness : _strokeThickness);
        }
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Minimum") { Minimum = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "Maximum") { Maximum = DependencyObject.UnboxFloat(value, 60.0f); return true; }
        if (propName == "Spacing") { Spacing = DependencyObject.UnboxFloat(value, 1.0f); return true; }
        if (propName == "MinAngle") { MinAngle = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "MaxAngle") { MaxAngle = DependencyObject.UnboxFloat(value, 360.0f); return true; }
        if (propName == "TickLength") { TickLength = DependencyObject.UnboxFloat(value, 10.0f); return true; }
        if (propName == "TickWidth") { TickWidth = DependencyObject.UnboxFloat(value, 2.0f); return true; }
        if (propName == "Brush" || propName == "Stroke") { Brush = UIElement.CoerceBrush(value); return true; }
        return base.SetPropertyValue(propName, value);
    }
}

public class RadialNeedle : CustomDrawElement {
    private float _minimum = 0.0f;
    private float _maximum = 100.0f;
    private float _value = 0.0f;
    private float _startAngleDeg = -225.0f;
    private float _sweepAngleDeg = 270.0f;
    private float _minAngle = 0.0f;
    private float _maxAngle = 360.0f;
    private bool _useClockOrigin = false;
    private float _needleLengthRatio = 0.78f;
    private float _needleWidth = 3.0f;
    private float _tailLength = 14.0f;
    private float _pivotRadius = 6.0f;
    private Brush _fill;
    private bool _childHostConfigured = false;

    public RadialNeedle() : base() {
        _fill = new SolidColorBrush("#FFEF4444");
    }

    public override string GetTypeName() { return "RadialNeedle"; }

    public float Minimum { get { return _minimum; } set { _minimum = value; SyncRotationOrDraw(); } }
    public float Maximum { get { return _maximum; } set { _maximum = value; SyncRotationOrDraw(); } }
    public float Value { get { return _value; } set { _value = value; SyncRotationOrDraw(); } }
    public float StartAngleDeg { get { return _startAngleDeg; } set { _startAngleDeg = value; SyncRotationOrDraw(); } }
    public float SweepAngleDeg { get { return _sweepAngleDeg; } set { _sweepAngleDeg = value; SyncRotationOrDraw(); } }
    public float MinAngle {
        get { return _minAngle; }
        set { _minAngle = value; _useClockOrigin = true; _startAngleDeg = _minAngle; _sweepAngleDeg = _maxAngle - _minAngle; SyncRotationOrDraw(); }
    }
    public float MaxAngle {
        get { return _maxAngle; }
        set { _maxAngle = value; _useClockOrigin = true; _startAngleDeg = _minAngle; _sweepAngleDeg = _maxAngle - _minAngle; SyncRotationOrDraw(); }
    }
    public float NeedleLengthRatio { get { return _needleLengthRatio; } set { _needleLengthRatio = value; InvalidateDraw(); } }
    public float NeedleWidth { get { return _needleWidth; } set { _needleWidth = value; InvalidateDraw(); } }
    public float PivotRadius { get { return _pivotRadius; } set { _pivotRadius = value; InvalidateDraw(); } }
    public Brush Fill { get { return _fill; } set { _fill = value; InvalidateDraw(); } }

    public float CurrentAngleDeg() {
        float span = _maximum - _minimum;
        float frac = span > 0.0001f ? Math.Clampf((_value - _minimum) / span, 0.0f, 1.0f) : 0.0f;
        return _startAngleDeg + frac * _sweepAngleDeg;
    }

    private void SyncRotationOrDraw() {
        if (ChildCount() > 0) {
            RenderTransformOrigin = new Point(0.5f, 0.5f);
            RenderTransform = new RotateTransform(CurrentAngleDeg());
        }
        InvalidateDraw();
    }

    private void ConfigureNeedleChild(UIElement child) {
        if (child == null) { return; }
        if (!_childHostConfigured && ParseUtil.IsValidHandle(__nativeHandle)) {
            _childHostConfigured = true;
            UpdateCallbackMask(VisualCallbacks.StandardInput());
            Visual_SetLayoutMode(__nativeHandle, EnumConvert.ToInt(LayoutMode.Grid), 0.0f, 0.0f, 0, 0);
            Visual_GridClearDefs(__nativeHandle);
            Visual_GridAddRowDef(__nativeHandle, EnumConvert.ToInt(GridUnitType.Star), 1.0f);
            Visual_GridAddRowDef(__nativeHandle, EnumConvert.ToInt(GridUnitType.Star), 1.0f);
        }
        UIElement.SetGridRow(child, 0);
        child.VerticalAlignment = VerticalAlignment.Bottom;
    }

    public override void AddChild(UIElement child) {
        base.AddChild(child);
        ConfigureNeedleChild(child);
        SyncRotationOrDraw();
    }

    public override void InsertChild(int index, UIElement child) {
        base.InsertChild(index, child);
        ConfigureNeedleChild(child);
        SyncRotationOrDraw();
    }

    public override void OnRender(DrawingContext dc) {
        if (ChildCount() > 0) { return; }
        float w = ActualWidth > 0.0f ? ActualWidth : (ParseUtil.IsFinite(Width) ? Width : 180.0f);
        float h = ActualHeight > 0.0f ? ActualHeight : (ParseUtil.IsFinite(Height) ? Height : 180.0f);
        float cx = w * 0.5f;
        float cy = h * 0.5f;
        float radLen = Math.Maxf(8.0f, Math.Minf(cx, cy) * _needleLengthRatio);
        float ang = _useClockOrigin ? (CurrentAngleDeg() - 90.0f) : CurrentAngleDeg();
        float rad = ang * 0.0174532925f;
        float dx = Math.Cosf(rad);
        float dy = Math.Sinf(rad);
        uint col = _fill != null ? _fill.ResolveRgba() : ParseUtil.PackArgb(255u, 239u, 68u, 68u);

        dc.DrawLine(cx - dx * _tailLength, cy - dy * _tailLength, cx + dx * radLen, cy + dy * radLen, col, _needleWidth);
        dc.FillEllipse(cx, cy, _pivotRadius, _pivotRadius, col, -1);
    }

    public override bool SetPropertyValue(string propName, DependencyObject value) {
        if (propName == "Value") { Value = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "Minimum") { Minimum = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "Maximum") { Maximum = DependencyObject.UnboxFloat(value, 100.0f); return true; }
        if (propName == "MinAngle") { MinAngle = DependencyObject.UnboxFloat(value, 0.0f); return true; }
        if (propName == "MaxAngle") { MaxAngle = DependencyObject.UnboxFloat(value, 360.0f); return true; }
        if (propName == "Fill") { Fill = UIElement.CoerceBrush(value); return true; }
        return base.SetPropertyValue(propName, value);
    }
}
