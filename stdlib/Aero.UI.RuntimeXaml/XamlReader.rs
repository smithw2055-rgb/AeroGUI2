module Aero.UI;
import Aero.Native;
import RealScript.Math;

// ============================================================================
// XamlReader: AeroBAML Streaming Binary Instruction Executor (Zero Managed DOM)
// ============================================================================

internal class XamlParsedBinding {
    public string Path = "";
    public string ElementName = "";
    public int Mode = 0;
    public bool HasExplicitMode = false;
    public string RelativeSourceMode = "";
    public string AncestorType = "";
    public IValueConverter Converter;
    public string ConverterKey = "";
    public string ConverterParameter = "";
    public string StringFormat = "";
    public DependencyObject ExplicitSourceBox;
    public bool HasFallback = false;
    public DependencyObject FallbackBox;
    public bool HasTargetNull = false;
    public DependencyObject TargetNullBox;
    internal string CachedTargetProp = "";
    internal int CachedTargetPropId = -2;
    internal int CachedSrcPropId = -2;
    internal string[] CachedSegs;
    internal bool CachedSingleHop = true;
    internal bool CachedPrepReady = false;
}

// Optional lazy memoization table ONLY attached to reusable URI-cached or
// sliced Template micro-streams (never allocated for one-shot XamlReader.Parse).
internal class XamlBamlMemo {
    public int StreamId = -1;
    internal string[] Strings;
    internal DependencyObject[] AttrBoxes;
    internal ResourceDictionary[] StaticResFallbacks;
    internal int[] StaticResEpochs;
    internal XamlParsedBinding[] Bindings;

    public XamlBamlMemo(int streamId) {
        StreamId = streamId;
    }

    public string GetStr(int strId) {
        if (strId <= 0) { return ""; }
        if (Strings == null) {
            int cnt = Baml_StreamInfo(StreamId, 2);
            Strings = new string[cnt + 1];
        }
        if (strId < Strings.Length) {
            string hit = Strings[strId];
            if (hit != null) { return hit; }
            string s = Baml_GetString(StreamId, strId);
            Strings[strId] = s;
            return s;
        }
        return Baml_GetString(StreamId, strId);
    }

    public void EnsureAttrBoxArrays() {
        if (AttrBoxes != null) { return; }
        int cnt = Baml_StreamInfo(StreamId, 1);
        AttrBoxes = new DependencyObject[cnt];
    }

    public void EnsureStaticResArrays() {
        EnsureAttrBoxArrays();
        if (StaticResEpochs != null) { return; }
        int cnt = AttrBoxes.Length;
        StaticResFallbacks = new ResourceDictionary[cnt];
        StaticResEpochs = new int[cnt];
        for (int i = 0; i < cnt; i += 1) {
            StaticResEpochs[i] = -1;
        }
    }
}

internal class XamlBuildContext {
    public ResourceDictionary[] Scopes;
    public ResourceDictionary FallbackResources;
    public UIElement TemplatedParent;
    public string BaseUri = "";

    public XamlBuildContext(ResourceDictionary fallback, string baseUri) {
        Scopes = new ResourceDictionary[0];
        FallbackResources = fallback;
        BaseUri = baseUri == null ? "" : baseUri;
        if (fallback != null) { Scopes.Push(fallback); }
    }

    public XamlBuildContext ForkForTemplate(UIElement templatedParent, ResourceDictionary tplRes) {
        var child = new XamlBuildContext(FallbackResources, BaseUri);
        for (int i = 0; i < Scopes.Length; i += 1) {
            if (Scopes[i] != FallbackResources) {
                child.Scopes.Push(Scopes[i]);
            }
        }
        if (tplRes != null) { child.Scopes.Push(tplRes); }
        child.TemplatedParent = templatedParent;
        return child;
    }

    public void PushScope(ResourceDictionary rd) {
        if (rd != null) { Scopes.Push(rd); }
    }

    public void PopScope(ResourceDictionary rd) {
        if (rd == null) { return; }
        for (int i = Scopes.Length - 1; i >= 0; i -= 1) {
            if (Scopes[i] == rd) {
                Scopes.RemoveAt(i);
                return;
            }
        }
    }

    public DependencyObject FindResourceBox(string key, UIElement targetEl = null) {
        if (key == null || key.Length == 0) { return null; }
        for (int i = Scopes.Length - 1; i >= 0; i -= 1) {
            ResourceDictionary rd = Scopes[i];
            if (rd != null) {
                DependencyObject hit = rd.TryGetLocalBox(key);
                if (hit != null) { return hit; }
            }
        }
        if (targetEl != null) {
            DependencyObject local = targetEl.FindResourceBox(key);
            if (local != null) { return local; }
        }
        DependencyObject amb = ResourceDictionary.FindAmbientBox(key);
        if (amb != null) { return amb; }
        ResourceDictionary appRes = ResourceDictionary.GlobalApplicationResources();
        return appRes != null ? appRes.TryGetLocalBox(key) : null;
    }
}

internal static class XamlStr {
    public static bool StartsWith(string s, string prefix) {
        if (s == null || prefix == null) { return false; }
        if (prefix.Length > s.Length) { return false; }
        return s.StartsWith(prefix);
    }

    public static bool EndsWith(string s, string suffix) {
        if (s == null || suffix == null) { return false; }
        if (suffix.Length > s.Length) { return false; }
        return s.EndsWith(suffix);
    }

    public static int FindFrom(string s, string needle, int startIdx) {
        if (s == null || needle == null || needle.Length == 0) { return -1; }
        if (startIdx <= 0) { return s.IndexOf(needle); }
        if (startIdx > s.Length - needle.Length) { return -1; }
        if (!s.Contains(needle)) { return -1; }
        int rel = s.Substring(startIdx).IndexOf(needle);
        return rel >= 0 ? (startIdx + rel) : -1;
    }

    public static int LastIndexOfChar(string s, string ch) {
        if (s == null || ch == null || ch.Length != 1) { return -1; }
        return s.LastIndexOf(ch);
    }

    public static bool IsSpace(string ch) {
        return ch == " " || ch == "\t" || ch == "\r" || ch == "\n";
    }

    public static string StripPrefix(string name) {
        if (name == null || name.Length == 0) { return ""; }
        int colon = LastIndexOfChar(name, ":");
        if (colon >= 0 && colon + 1 < name.Length) {
            return name.Substring(colon + 1);
        }
        return name;
    }

    public static string StripOuterParens(string prop) {
        if (prop == null) { return ""; }
        string s = prop.Trim();
        if (s.Length >= 2 && StartsWith(s, "(") && EndsWith(s, ")")) {
            s = s.Substring(1, s.Length - 2).Trim();
        }
        if (StartsWith(s, "noesis:")) { s = s.Substring(7); }
        else if (StartsWith(s, "b:")) { s = s.Substring(2); }
        else if (StartsWith(s, "local:")) { s = s.Substring(6); }
        if (StartsWith(s, "UIElement.")) { return s.Substring(10); }
        if (StartsWith(s, "FrameworkElement.")) { return s.Substring(17); }
        if (StartsWith(s, "Control.")) { return s.Substring(8); }
        if (StartsWith(s, "Panel.")) { return s.Substring(6); }
        return s;
    }

    public static string NormalizeAnimTargetProp(string rawProp) {
        if (rawProp == null) { return ""; }
        string s = rawProp.Trim();
        if (s.Length == 0) { return ""; }

        if (s == "(Border.Background).(SolidColorBrush.Opacity)" ||
            s == "(Panel.Background).(Brush.Opacity)" ||
            s == "(Panel.Background).(SolidColorBrush.Opacity)" ||
            s == "(Control.Background).(Brush.Opacity)" ||
            s == "(Control.Background).(SolidColorBrush.Opacity)") {
            return "BrushOpacity";
        }
        if (s == "(Shape.Fill).(Brush.Opacity)" || s == "(Shape.Fill).(SolidColorBrush.Opacity)") {
            return "Fill.Opacity";
        }
        if (s == "(Shape.Stroke).(Brush.Opacity)" || s == "(Shape.Stroke).(SolidColorBrush.Opacity)") {
            return "Stroke.Opacity";
        }
        if (s == "(Control.Foreground).(SolidColorBrush.Color)" || s == "(TextBlock.Foreground).(SolidColorBrush.Color)") {
            return "Foreground.Color";
        }
        if (s == "(Border.Background).(SolidColorBrush.Color)" || s == "(Panel.Background).(SolidColorBrush.Color)" ||
            s == "(Control.Background).(SolidColorBrush.Color)") {
            return "Background.Color";
        }
        if (s == "(Border.BorderBrush).(SolidColorBrush.Color)" || s == "(Control.BorderBrush).(SolidColorBrush.Color)") {
            return "BorderBrush.Color";
        }
        if (s == "(Shape.Fill).(SolidColorBrush.Color)") { return "Fill.Color"; }
        if (s == "(Shape.Stroke).(SolidColorBrush.Color)") { return "Stroke.Color"; }
        if (s == "(noesis:Path.TrimStart)") { return "PathTrimStart"; }
        if (s == "(noesis:Path.TrimEnd)") { return "PathTrimEnd"; }

        if (s.Contains("GradientStops") && (s.Contains("Shape.Fill") || s.Contains("Shape.Stroke") || s.Contains("Background"))) {
            string prefix = s.Contains("Shape.Stroke") ? "Stroke" : (s.Contains("Background") ? "Background" : "Fill");
            string suffix = s.Contains("Offset") ? "Offset" : "Color";
            if (s.Contains("[0]")) { return prefix + ".Stop0" + suffix; }
            if (s.Contains("[1]")) { return prefix + ".Stop1" + suffix; }
            if (s.Contains("[2]")) { return prefix + ".Stop2" + suffix; }
            if (s.Contains("[3]")) { return prefix + ".Stop3" + suffix; }
        }
        if (s.Contains("PlasmaBrush.")) {
            string pfx = s.Contains("Background") ? "Background" : "Fill";
            if (s.Contains(".Time")) { return pfx + ".PlasmaTime"; }
            if (s.Contains(".Seed")) { return pfx + ".PlasmaSeed"; }
            if (s.Contains(".ScaleX")) { return pfx + ".PlasmaScaleX"; }
            if (s.Contains(".ScaleY")) { return pfx + ".PlasmaScaleY"; }
            if (s.Contains(".Color")) { return pfx + ".PlasmaColor"; }
        }
        if (s.Contains("Transform3D") || s.Contains("CompositeTransform3D")) {
            if (s.Contains(".RotationX")) { return "Transform3D.RotationX"; }
            if (s.Contains(".RotationY")) { return "Transform3D.RotationY"; }
            if (s.Contains(".RotationZ")) { return "Transform3D.RotationZ"; }
            if (s.Contains(".TranslateX")) { return "Transform3D.TranslateX"; }
            if (s.Contains(".TranslateY")) { return "Transform3D.TranslateY"; }
            if (s.Contains(".TranslateZ")) { return "Transform3D.TranslateZ"; }
            if (s.Contains(".ScaleX")) { return "Transform3D.ScaleX"; }
            if (s.Contains(".ScaleY")) { return "Transform3D.ScaleY"; }
            if (s.Contains(".ScaleZ")) { return "Transform3D.ScaleZ"; }
            if (s.Contains(".CenterX")) { return "Transform3D.CenterX"; }
            if (s.Contains(".CenterY")) { return "Transform3D.CenterY"; }
            if (s.Contains(".CenterZ")) { return "Transform3D.CenterZ"; }
        }
        if (s.Contains("LayoutTransform")) {
            if (s.Contains(".ScaleX")) { return "LayoutTransform.ScaleX"; }
            if (s.Contains(".ScaleY")) { return "LayoutTransform.ScaleY"; }
            if (s.Contains(".AngleX") || s.Contains(".SkewX")) { return "LayoutTransform.SkewX"; }
            if (s.Contains(".AngleY") || s.Contains(".SkewY")) { return "LayoutTransform.SkewY"; }
            if (s.Contains(".Angle") || s.Contains(".Rotation")) { return "LayoutTransform.Angle"; }
        }
        if (s.Contains("RelativeTransform")) {
            string prefix = s.Contains("Fill") ? "Fill." : (s.Contains("Stroke") ? "Stroke." : (s.Contains("Foreground") ? "Foreground." : "Background."));
            if (s.Contains(".X") || s.Contains("TranslateX")) { return prefix + "RelativeTransform.X"; }
            if (s.Contains(".Y") || s.Contains("TranslateY")) { return prefix + "RelativeTransform.Y"; }
        }
        if (s.Contains("RenderTransform")) {
            if (s.Contains(".ScaleX")) { return "RenderTransform.ScaleX"; }
            if (s.Contains(".ScaleY")) { return "RenderTransform.ScaleY"; }
            if (s.Contains(".AngleX")) { return "RenderTransform.AngleX"; }
            if (s.Contains(".AngleY")) { return "RenderTransform.AngleY"; }
            if (s.Contains(".Angle")) { return "RenderTransform.Angle"; }
            if (s.Contains(".X")) { return "RenderTransform.X"; }
            if (s.Contains(".Y")) { return "RenderTransform.Y"; }
        }
        return StripOuterParens(s);
    }

    public static string ExtractDirectoryUri(string uri) {
        if (uri == null || uri.Length == 0) { return ""; }
        string norm = uri.Trim().Replace("\\", "/");
        int slash = LastIndexOfChar(norm, "/");
        if (slash >= 0) {
            return norm.Substring(0, slash + 1);
        }
        return "";
    }

    public static string ResolveUri(string baseUri, string relUri) {
        if (relUri == null) { return ""; }
        string r = relUri.Trim().Replace("\\", "/");
        if (r.Length == 0) { return ""; }
        string low = r.ToLower();
        if (StartsWith(low, "pack://") || StartsWith(low, "file://") || StartsWith(r, "/") || r.Contains(";component/")) {
            return r;
        }
        while (StartsWith(r, "./")) {
            r = r.Substring(2);
        }
        string baseDir = ExtractDirectoryUri(baseUri);
        if (baseDir.Length > 0) {
            return baseDir + r;
        }
        return r;
    }

    public static string[] SplitTopLevelCommas(string text) {
        if (text == null) { return new string[0]; }
        if (!text.Contains(",")) {
            var single = new string[1];
            single[0] = text.Trim();
            return single;
        }
        if (!text.Contains("{") && !text.Contains("'") && !text.Contains("\"")) {
            string[] rawParts = text.Split(",");
            for (int i = 0; i < rawParts.Length; i += 1) {
                rawParts[i] = rawParts[i].Trim();
            }
            return rawParts;
        }
        var res = new string[0];
        int depth = 0;
        string inQuote = "";
        int start = 0;
        for (int i = 0; i < text.Length; i += 1) {
            string ch = text.Substring(i, 1);
            if (inQuote.Length > 0) {
                if (ch == inQuote) { inQuote = ""; }
                continue;
            }
            if (ch == "'" || ch == "\"") {
                inQuote = ch;
            } else if (ch == "{") {
                depth += 1;
            } else if (ch == "}" && depth > 0) {
                depth -= 1;
            } else if (ch == "," && depth == 0) {
                res.Push(text.Substring(start, i - start).Trim());
                start = i + 1;
            }
        }
        if (start <= text.Length) {
            res.Push(text.Substring(start).Trim());
        }
        return res;
    }

    public static int FindTopLevelEquals(string seg) {
        if (seg == null) { return -1; }
        if (!seg.Contains("{") && !seg.Contains("'") && !seg.Contains("\"")) {
            return seg.IndexOf("=");
        }
        int depth = 0;
        string inQuote = "";
        for (int i = 0; i < seg.Length; i += 1) {
            string ch = seg.Substring(i, 1);
            if (inQuote.Length > 0) {
                if (ch == inQuote) { inQuote = ""; }
                continue;
            }
            if (ch == "'" || ch == "\"") {
                inQuote = ch;
            } else if (ch == "{") {
                depth += 1;
            } else if (ch == "}" && depth > 0) {
                depth -= 1;
            } else if (ch == "=" && depth == 0) {
                return i;
            }
        }
        return -1;
    }

    public static string Unquote(string v) {
        if (v == null) { return ""; }
        string t = v.Trim();
        if (t.Length >= 2) {
            string first = t.Substring(0, 1);
            string last = t.Substring(t.Length - 1, 1);
            if ((first == "'" && last == "'") || (first == "\"" && last == "\"")) {
                return t.Substring(1, t.Length - 2);
            }
        }
        return t;
    }

    public static float ParseKeyTimeSec(string raw) {
        if (raw == null) { return 0.0f; }
        string t = raw.Trim();
        if (t.Length == 0 || t == "0") { return 0.0f; }
        if (t.Contains(":")) {
            string[] parts = t.Split(":");
            float sec = 0.0f;
            if (parts.Length == 2) {
                sec = ParseUtil.ParseFloat(parts[0], 0.0f) * 60.0f + ParseUtil.ParseFloat(parts[1], 0.0f);
            } else if (parts.Length >= 3) {
                float days = 0.0f;
                float hours = 0.0f;
                if (parts[0].Contains(".")) {
                    string[] dh = parts[0].Split(".");
                    if (dh.Length >= 2) {
                        days = ParseUtil.ParseFloat(dh[0], 0.0f);
                        hours = ParseUtil.ParseFloat(dh[1], 0.0f);
                    }
                } else {
                    hours = ParseUtil.ParseFloat(parts[0], 0.0f);
                }
                sec = days * 86400.0f +
                      hours * 3600.0f +
                      ParseUtil.ParseFloat(parts[1], 0.0f) * 60.0f +
                      ParseUtil.ParseFloat(parts[2], 0.0f);
            }
            return sec;
        }
        if (EndsWith(t, "ms") || EndsWith(t, "MS")) {
            return ParseUtil.ParseFloat(t.Substring(0, t.Length - 2), 0.0f) * 0.001f;
        }
        if (EndsWith(t, "s") || EndsWith(t, "S")) {
            return ParseUtil.ParseFloat(t.Substring(0, t.Length - 1), 0.0f);
        }
        return ParseUtil.ParseFloat(t, 0.0f);
    }

    public static float ParseDurationSec(string raw, float fallback = 0.25f) {
        if (raw == null || raw.Trim().Length == 0) { return fallback; }
        string t = raw.Trim();
        if (t == "Automatic" || t == "Forever") { return fallback; }
        return ParseKeyTimeSec(t);
    }

    public static int ParseRepeatCount(string raw) {
        if (raw == null || raw.Trim().Length == 0) { return 1; }
        string t = raw.Trim().ToLower();
        if (t == "forever") { return -1; }
        if (EndsWith(t, "x")) {
            return ParseUtil.ParseInt(t.Substring(0, t.Length - 1), 1);
        }
        return ParseUtil.ParseInt(t, 1);
    }

    public static bool LooksLikeMarkupExtension(string v) {
        if (v == null) { return false; }
        string t = v.Trim();
        if (t.Length < 2) { return false; }
        if (StartsWith(t, "{}")) { return false; }
        return StartsWith(t, "{") && EndsWith(t, "}");
    }

    public static string ExtractExtType(string extText) {
        if (extText == null) { return ""; }
        string t = extText.Trim();
        if (t.Length < 2) { return ""; }
        string inner = t.Substring(1, t.Length - 2).Trim();
        if (!inner.Contains("\t") && !inner.Contains("\r") && !inner.Contains("\n")) {
            int spFast = inner.IndexOf(" ");
            return spFast < 0 ? inner : inner.Substring(0, spFast);
        }
        int sp = 0;
        while (sp < inner.Length && !IsSpace(inner.Substring(sp, 1))) { sp += 1; }
        return inner.Substring(0, sp);
    }

    public static string ExtractExtBody(string extText) {
        if (extText == null) { return ""; }
        string t = extText.Trim();
        if (t.Length < 2) { return ""; }
        string inner = t.Substring(1, t.Length - 2).Trim();
        if (!inner.Contains("\t") && !inner.Contains("\r") && !inner.Contains("\n")) {
            int spFast = inner.IndexOf(" ");
            return spFast >= 0 ? inner.Substring(spFast + 1).Trim() : "";
        }
        int sp = 0;
        while (sp < inner.Length && !IsSpace(inner.Substring(sp, 1))) { sp += 1; }
        return sp < inner.Length ? inner.Substring(sp).Trim() : "";
    }
}

public static class XamlReader {
    private static string[] _cachedExtDictUris;
    private static ResourceDictionary[] _cachedExtDicts;

    private static int[] _uriMemoStreamIds;
    private static XamlBamlMemo[] _uriMemos;

    private static string[] _litOpPropNames;

    private static void EnsureLitOpPropNames() {
        if (_litOpPropNames != null) { return; }
        var t = new string[35];
        t[0] = "";
        t[1] = "Margin";
        t[2] = "Padding";
        t[3] = "BorderThickness";
        t[4] = "CornerRadius";
        t[5] = "Width";
        t[6] = "Height";
        t[7] = "MinWidth";
        t[8] = "MinHeight";
        t[9] = "MaxWidth";
        t[10] = "MaxHeight";
        t[11] = ""; // Grid.Row (attached layout prop: not marked local)
        t[12] = ""; // Grid.Column
        t[13] = ""; // Grid.RowSpan
        t[14] = ""; // Grid.ColumnSpan
        t[15] = "HorizontalAlignment";
        t[16] = "VerticalAlignment";
        t[17] = "Visibility";
        t[18] = "Opacity";
        t[19] = "IsHitTestVisible";
        t[20] = "Focusable";
        t[21] = "IsTabStop";
        t[22] = "IsEnabled";
        t[23] = "RenderTransformOrigin";
        t[24] = "Text";
        t[25] = "Background";
        t[26] = "BorderBrush";
        t[27] = "Foreground";
        t[28] = "Fill";
        t[29] = "Stroke";
        t[30] = "FontSize";
        t[31] = "StrokeThickness";
        t[32] = ""; // Canvas.Left
        t[33] = ""; // Canvas.Top
        t[34] = "ZIndex";
        _litOpPropNames = t;
    }

    private static ResourceDictionary TryGetCachedExtDict(string uri) {
        if (uri == null || uri.Length == 0 || _cachedExtDictUris == null) { return null; }
        for (int i = _cachedExtDictUris.Length - 1; i >= 0; i -= 1) {
            if (_cachedExtDictUris[i] == uri) {
                return _cachedExtDicts[i];
            }
        }
        return null;
    }

    private static void StoreCachedExtDict(string uri, ResourceDictionary rd) {
        if (uri == null || uri.Length == 0 || rd == null) { return; }
        rd._isSharedDict = true;
        if (_cachedExtDictUris == null) {
            _cachedExtDictUris = new string[0];
            _cachedExtDicts = new ResourceDictionary[0];
        }
        for (int i = 0; i < _cachedExtDictUris.Length; i += 1) {
            if (_cachedExtDictUris[i] == uri) {
                _cachedExtDicts[i] = rd;
                return;
            }
        }
        if (_cachedExtDictUris.Length >= 64) {
            _cachedExtDictUris.RemoveAt(0);
            _cachedExtDicts.RemoveAt(0);
        }
        _cachedExtDictUris.Push(uri);
        _cachedExtDicts.Push(rd);
    }

    private static XamlBamlMemo GetOrCreateUriMemo(int streamId) {
        if (streamId <= 0) { return null; }
        if (_uriMemoStreamIds == null) {
            _uriMemoStreamIds = new int[0];
            _uriMemos = new XamlBamlMemo[0];
        }
        for (int i = _uriMemoStreamIds.Length - 1; i >= 0; i -= 1) {
            if (_uriMemoStreamIds[i] == streamId) {
                return _uriMemos[i];
            }
        }
        if (_uriMemoStreamIds.Length >= 64) {
            _uriMemoStreamIds.RemoveAt(0);
            _uriMemos.RemoveAt(0);
        }
        var m = new XamlBamlMemo(streamId);
        _uriMemoStreamIds.Push(streamId);
        _uriMemos.Push(m);
        return m;
    }

    public static void ClearDocumentCache() {
        _uriMemoStreamIds = null;
        _uriMemos = null;
        int _ = Baml_ClearUriCache();
    }

    private static bool HasDynRes(UIElement el) {
        return el != null && el._rare != null && el._rare.DynResProps != null && el._rare.DynResProps.Length > 0;
    }

    public static int ActiveBinaryStreamBytes() {
        return Baml_TotalResidentBytes();
    }

    private static int GetOrCompileUriStream(string normUri) {
        int sid = Baml_LookupCachedUri(normUri);
        if (sid > 0) { return sid; }
        string text = Host_ReadTextAsset(normUri);
        if (text == null || text.Trim().Length == 0) { return -1; }
        return Baml_CompileCachedUri(normUri, text);
    }

    private static string StreamStr(int streamId, int strId, XamlBamlMemo memo) {
        if (strId <= 0) { return ""; }
        if (memo != null) { return memo.GetStr(strId); }
        return Baml_GetString(streamId, strId);
    }

    private static string NodeRawName(int streamId, int pc, XamlBamlMemo memo) {
        return StreamStr(streamId, Baml_NodeStrId(streamId, pc, 0), memo);
    }

    private static string NodeLocalName(int streamId, int pc, XamlBamlMemo memo) {
        return StreamStr(streamId, Baml_NodeStrId(streamId, pc, 1), memo);
    }

    private static string NodeText(int streamId, int pc, XamlBamlMemo memo) {
        return StreamStr(streamId, Baml_NodeStrId(streamId, pc, 2), memo);
    }

    private static string NodeKeyAttr(int streamId, int pc, XamlBamlMemo memo) {
        return StreamStr(streamId, Baml_NodeStrId(streamId, pc, 3), memo);
    }

    private static string NodeNameAttr(int streamId, int pc, XamlBamlMemo memo) {
        return StreamStr(streamId, Baml_NodeStrId(streamId, pc, 4), memo);
    }

    private static string NodeAttr(int streamId, int pc, string attrName, XamlBamlMemo memo) {
        int valId = Baml_FindAttrValId(streamId, pc, attrName);
        if (valId < 0) { return null; }
        return StreamStr(streamId, valId, memo);
    }

    public static UIElement LoadUriInto(ContentControl hostContainer, string uri, ResourceDictionary fallbackResources = null) {
        if (uri == null || uri.Trim().Length == 0) { return null; }
        string normUri = uri.Trim();
        UIElement compiledEl = CompiledXamlCatalog.TryLoadUri(normUri, fallbackResources);
        if (compiledEl != null) {
            if (hostContainer != null) {
                hostContainer.Visibility = Visibility.Visible;
                hostContainer.SetContent(compiledEl);
            }
            return compiledEl;
        }
        int sid = GetOrCompileUriStream(normUri);
        if (sid <= 0) { return null; }
        XamlBamlMemo memo = GetOrCreateUriMemo(sid);
        if (hostContainer == null) {
            return ExecuteRootStream(sid, 0, memo, fallbackResources, normUri);
        }
        var ctx = new XamlBuildContext(fallbackResources, normUri);
        int rootHdr = Baml_NodeHeader(sid, 0);
        int rootTagKind = (rootHdr % 2048) - 200;
        if (rootTagKind == -1) {
            ResourceDictionary rd = BuildResourceDictionaryNode(sid, 0, memo, ctx);
            ResourceDictionary.GlobalApplicationResources().Merge(rd);
            return null;
        }
        ResourceDictionary.PushAmbient(fallbackResources);
        UIElement._xamlBuildDepth += 1;
        BindingEngine.BeginBatch();
        DependencyObject obj = BuildObjectNode(sid, 0, memo, ctx, null);
        UIElement._xamlBuildDepth -= 1;
        UIElement el = obj as UIElement;
        if (el == null) {
            ResourceDictionary.PopAmbient(fallbackResources);
            BindingEngine.EndBatch();
            return null;
        }
        el.SetUiFlag(1024, true);
        if (fallbackResources != null && el.AmbientResources == null) {
            el.AmbientResources = fallbackResources;
        }
        hostContainer.Visibility = Visibility.Visible;
        hostContainer.SetContent(el);
        ResourceDictionary.PopAmbient(fallbackResources);
        BindingEngine.EndBatch();
        return el;
    }

    public static UIElement LoadUri(string uri, ResourceDictionary fallbackResources = null) {
        if (uri == null || uri.Trim().Length == 0) { return null; }
        string normUri = uri.Trim();
        UIElement compiledEl = CompiledXamlCatalog.TryLoadUri(normUri, fallbackResources);
        if (compiledEl != null) { return compiledEl; }
        int sid = GetOrCompileUriStream(normUri);
        if (sid <= 0) { return null; }
        XamlBamlMemo memo = GetOrCreateUriMemo(sid);
        return ExecuteRootStream(sid, 0, memo, fallbackResources, normUri);
    }

    public static UIElement Parse(string xamlText, ResourceDictionary fallbackResources = null) {
        return ParseWithUri(xamlText, fallbackResources, "");
    }

    public static ResourceDictionary LoadResourceDictionary(string uri) {
        if (uri == null || uri.Trim().Length == 0) { return null; }
        string normUri = uri.Trim();
        ResourceDictionary compiledDict = CompiledXamlCatalog.TryLoadResourceDictionary(normUri);
        if (compiledDict != null) { return compiledDict; }
        ResourceDictionary cached = TryGetCachedExtDict(normUri);
        if (cached != null) { return cached; }
        string text = Host_ReadTextAsset(normUri);
        if (text == null || text.Trim().Length == 0) { return null; }
        int sid = Baml_CompileTransient(text);
        if (sid <= 0) { return null; }
        var ctx = new XamlBuildContext(null, normUri);
        ResourceDictionary built = BuildResourceDictionaryNode(sid, 0, null, ctx);
        int _rel = Baml_ReleaseStream(sid);
        StoreCachedExtDict(normUri, built);
        return built;
    }

    private static UIElement ParseWithUri(string xamlText, ResourceDictionary fallbackResources, string baseUri) {
        if (xamlText == null || xamlText.Trim().Length == 0) { return null; }
        int sid = Baml_CompileTransient(xamlText);
        if (sid <= 0) { return null; }
        UIElement res = ExecuteRootStream(sid, 0, null, fallbackResources, baseUri);
        int _rel = Baml_ReleaseStream(sid);
        return res;
    }

    private static UIElement ExecuteRootStream(
        int sid, int rootPc, XamlBamlMemo memo, ResourceDictionary fallbackResources, string baseUri) {
        if (sid <= 0) { return null; }
        var ctx = new XamlBuildContext(fallbackResources, baseUri);
        int rootHdr = Baml_NodeHeader(sid, rootPc);
        int rootTagKind = (rootHdr % 2048) - 200;
        if (rootTagKind == -1) {
            ResourceDictionary rd = BuildResourceDictionaryNode(sid, rootPc, memo, ctx);
            ResourceDictionary.GlobalApplicationResources().Merge(rd);
            return null;
        }
        ResourceDictionary.PushAmbient(fallbackResources);
        UIElement._xamlBuildDepth += 1;
        BindingEngine.BeginBatch();
        DependencyObject obj = BuildObjectNode(sid, rootPc, memo, ctx, null);
        UIElement._xamlBuildDepth -= 1;
        ResourceDictionary.PopAmbient(fallbackResources);
        UIElement el = obj as UIElement;
        if (el == null) {
            BindingEngine.EndBatch();
            return null;
        }
        el.SetUiFlag(1024, true);
        if (fallbackResources != null && el.AmbientResources == null) {
            el.AmbientResources = fallbackResources;
        }
        el.ApplyStyleSubtree();
        el.RefreshDynamicResourcesRecursive();
        BindingEngine.EndBatch();
        return el;
    }

    private static string UnwrapTypeSpec(string raw) {
        if (raw == null) { return ""; }
        string t = raw.Trim();
        if (XamlStr.StartsWith(t, "{x:Type") || XamlStr.StartsWith(t, "{Type")) {
            return XamlStr.StripPrefix(XamlStr.ExtractExtBody(t));
        }
        return XamlStr.StripPrefix(t);
    }

    private static string NormalizeResourceKey(string raw) {
        if (raw == null) { return ""; }
        string t = raw.Trim();
        if (XamlStr.StartsWith(t, "{x:Type") || XamlStr.StartsWith(t, "{Type") ||
            XamlStr.StartsWith(t, "{x:Static") || XamlStr.StartsWith(t, "{Static")) {
            string body = XamlStr.ExtractExtBody(t).Trim();
            int colon = body.IndexOf(":");
            int dot = body.IndexOf(".");
            if (colon > 0 && colon + 1 < body.Length && (dot < 0 || colon < dot)) {
                body = body.Substring(colon + 1);
            }
            return body;
        }
        return t;
    }

    private static DependencyObject ResolveStaticConstantBox(string spec) {
        string s = spec == null ? "" : spec.Trim();
        if (s == "Visibility.Visible" || s == "Visible") { return DependencyObject.BoxInt(0); }
        if (s == "Visibility.Hidden" || s == "Hidden") { return DependencyObject.BoxInt(1); }
        if (s == "Visibility.Collapsed" || s == "Collapsed") { return DependencyObject.BoxInt(2); }
        if (s == "Double.NaN" || s == "double.NaN" || s == "sys:Double.NaN") { return DependencyObject.BoxFloat(ParseUtil.NaN()); }
        if (s == "Orientation.Horizontal") { return DependencyObject.BoxInt(0); }
        if (s == "Orientation.Vertical") { return DependencyObject.BoxInt(1); }
        if (s == "Dock.Left") { return DependencyObject.BoxInt(0); }
        if (s == "Dock.Top") { return DependencyObject.BoxInt(1); }
        if (s == "Dock.Right") { return DependencyObject.BoxInt(2); }
        if (s == "Dock.Bottom") { return DependencyObject.BoxInt(3); }
        if (s == "Stretch.None") { return DependencyObject.BoxInt(0); }
        if (s == "Stretch.Fill") { return DependencyObject.BoxInt(1); }
        if (s == "Stretch.Uniform") { return DependencyObject.BoxInt(2); }
        if (s == "Stretch.UniformToFill") { return DependencyObject.BoxInt(3); }
        if (s == "HorizontalAlignment.Stretch") { return DependencyObject.BoxInt(0); }
        if (s == "HorizontalAlignment.Left") { return DependencyObject.BoxInt(1); }
        if (s == "HorizontalAlignment.Center") { return DependencyObject.BoxInt(2); }
        if (s == "HorizontalAlignment.Right") { return DependencyObject.BoxInt(3); }
        if (s == "VerticalAlignment.Stretch") { return DependencyObject.BoxInt(0); }
        if (s == "VerticalAlignment.Top") { return DependencyObject.BoxInt(1); }
        if (s == "VerticalAlignment.Center") { return DependencyObject.BoxInt(2); }
        if (s == "VerticalAlignment.Bottom") { return DependencyObject.BoxInt(3); }
        if (s == "Brushes.Transparent") { return Brushes.Transparent(); }
        if (s == "Brushes.White") { return Brushes.White(); }
        if (s == "Brushes.Black") { return Brushes.Black(); }
        if (s == "Brushes.Red") { return Brushes.Red(); }
        if (s == "Brushes.Green") { return Brushes.Green(); }
        if (s == "Brushes.Blue") { return Brushes.Blue(); }
        if (XamlStr.StartsWith(s, "Brushes.")) {
            uint rgba = ParseUtil.ParseColor(s.Substring(8));
            return new SolidColorBrush(rgba);
        }
        if (XamlStr.StartsWith(s, "Colors.")) {
            uint rgba = ParseUtil.ParseColor(s.Substring(7));
            return DependencyObject.BoxString(ParseUtil.FormatArgbHex(rgba));
        }
        if (s == "ApplicationCommands.Close") { return DependencyObject.BoxObject(ApplicationCommands.Close()); }
        if (s == "ApplicationCommands.Cut") { return DependencyObject.BoxObject(ApplicationCommands.Cut()); }
        if (s == "ApplicationCommands.Copy") { return DependencyObject.BoxObject(ApplicationCommands.Copy()); }
        if (s == "ApplicationCommands.Paste") { return DependencyObject.BoxObject(ApplicationCommands.Paste()); }
        if (s == "ApplicationCommands.Save") { return DependencyObject.BoxObject(ApplicationCommands.Save()); }
        if (s == "ApplicationCommands.Open") { return DependencyObject.BoxObject(ApplicationCommands.Open()); }
        if (s == "ApplicationCommands.New") { return DependencyObject.BoxObject(ApplicationCommands.New()); }
        if (s == "ApplicationCommands.Delete") { return DependencyObject.BoxObject(ApplicationCommands.Delete()); }
        if (s == "ApplicationCommands.SelectAll") { return DependencyObject.BoxObject(ApplicationCommands.SelectAll()); }
        return DependencyObject.BoxString(s);
    }

    private static XamlParsedBinding MaterializeBamlBinding(int sid, int bindIdx, XamlBamlMemo memo) {
        if (memo != null) {
            if (memo.Bindings == null) {
                int bCnt = Baml_StreamInfo(sid, 3);
                memo.Bindings = new XamlParsedBinding[bCnt];
            }
            if (bindIdx >= 0 && bindIdx < memo.Bindings.Length && memo.Bindings[bindIdx] != null) {
                return memo.Bindings[bindIdx];
            }
        }
        var b = new XamlParsedBinding();
        int meta = Baml_BindingMeta(sid, bindIdx);
        b.Mode = meta % 4;
        int flags = meta / 4;
        b.HasExplicitMode = ((flags % 2) != 0);
        b.HasFallback = (((flags / 2) % 2) != 0);
        b.HasTargetNull = (((flags / 4) % 2) != 0);
        bool hasExpSrc = (((flags / 8) % 2) != 0);

        b.Path = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 0), memo);
        b.ElementName = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 1), memo);
        b.ConverterKey = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 2), memo);
        b.ConverterParameter = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 3), memo);
        b.StringFormat = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 4), memo);
        b.RelativeSourceMode = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 5), memo);
        b.AncestorType = StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 6), memo);
        if (b.HasFallback) {
            b.FallbackBox = DependencyObject.BoxString(StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 7), memo));
        }
        if (b.HasTargetNull) {
            b.TargetNullBox = DependencyObject.BoxString(StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 8), memo));
        }
        if (hasExpSrc) {
            b.ExplicitSourceBox = DependencyObject.BoxString(StreamStr(sid, Baml_BindingStrId(sid, bindIdx, 9), memo));
        }

        if (memo != null && bindIdx >= 0 && bindIdx < memo.Bindings.Length) {
            memo.Bindings[bindIdx] = b;
        }
        return b;
    }

    private static XamlParsedBinding ParseBindingSpec(string rawExt, XamlBuildContext ctx) {
        var b = new XamlParsedBinding();
        string kind = XamlStr.ExtractExtType(rawExt);
        string body = XamlStr.ExtractExtBody(rawExt);
        if (kind == "TemplateBinding") {
            b.RelativeSourceMode = "TemplatedParent";
            b.Path = body.Trim();
            if (b.Path.Contains(",")) {
                string[] parts = XamlStr.SplitTopLevelCommas(body);
                if (parts.Length > 0) { b.Path = parts[0].Trim(); }
            }
            return b;
        }
        if (body.Length == 0) {
            b.Path = ".";
            return b;
        }
        string[] segs = XamlStr.SplitTopLevelCommas(body);
        for (int i = 0; i < segs.Length; i += 1) {
            string seg = segs[i].Trim();
            if (seg.Length == 0) { continue; }
            int eq = XamlStr.FindTopLevelEquals(seg);
            if (eq < 0) {
                if (i == 0) { b.Path = XamlStr.Unquote(seg); }
                continue;
            }
            string k = seg.Substring(0, eq).Trim();
            string v = XamlStr.Unquote(seg.Substring(eq + 1).Trim());
            if (k == "Path") {
                b.Path = XamlStr.StripOuterParens(v);
            } else if (k == "ElementName") {
                b.ElementName = v;
            } else if (k == "Mode") {
                b.HasExplicitMode = true;
                if (v == "TwoWay") { b.Mode = 1; }
                else if (v == "OneTime") { b.Mode = 2; }
                else if (v == "OneWayToSource") { b.Mode = 3; }
                else { b.Mode = 0; }
            } else if (k == "Converter") {
                if (XamlStr.LooksLikeMarkupExtension(v)) {
                    DependencyObject cBox = ResolveMarkupValue(v, ctx, null);
                    if (cBox is IValueConverter) {
                        b.Converter = cBox as IValueConverter;
                    } else if (cBox != null && DependencyObject.Unbox(cBox) is IValueConverter) {
                        b.Converter = DependencyObject.Unbox(cBox) as IValueConverter;
                    }
                    if (b.Converter == null && XamlStr.StartsWith(v.Trim(), "{StaticResource")) {
                        b.ConverterKey = XamlStr.ExtractExtBody(v).Trim();
                    }
                } else {
                    b.ConverterKey = v;
                }
            } else if (k == "ConverterParameter") {
                if (XamlStr.LooksLikeMarkupExtension(v)) {
                    b.ConverterParameter = DependencyObject.UnboxString(ResolveMarkupValue(v, ctx, null), v);
                } else {
                    b.ConverterParameter = v;
                }
            } else if (k == "StringFormat") {
                if (XamlStr.StartsWith(v, "{}")) { v = v.Substring(2); }
                b.StringFormat = v;
            } else if (k == "FallbackValue") {
                b.HasFallback = true;
                b.FallbackBox = XamlStr.LooksLikeMarkupExtension(v)
                    ? ResolveMarkupValue(v, ctx, null)
                    : DependencyObject.BoxString(v);
            } else if (k == "TargetNullValue") {
                b.HasTargetNull = true;
                b.TargetNullBox = XamlStr.LooksLikeMarkupExtension(v)
                    ? ResolveMarkupValue(v, ctx, null)
                    : DependencyObject.BoxString(v);
            } else if (k == "Source") {
                if (XamlStr.LooksLikeMarkupExtension(v)) {
                    b.ExplicitSourceBox = ResolveMarkupValue(v, ctx, null);
                } else {
                    b.ExplicitSourceBox = DependencyObject.BoxString(v);
                }
            } else if (k == "RelativeSource") {
                ParseRelativeSourceClause(v, b);
            }
        }
        return b;
    }

    private static void ParseRelativeSourceClause(string raw, XamlParsedBinding b) {
        if (raw == null || raw.Length == 0) { return; }
        string t = raw.Trim();
        if (XamlStr.StartsWith(t, "{") && XamlStr.EndsWith(t, "}")) {
            t = XamlStr.ExtractExtBody(t);
        }
        string[] parts = XamlStr.SplitTopLevelCommas(t);
        for (int i = 0; i < parts.Length; i += 1) {
            string p = parts[i].Trim();
            if (p.Length == 0) { continue; }
            int eq = XamlStr.FindTopLevelEquals(p);
            if (eq < 0) {
                if (p == "TemplatedParent" || p == "Self" || p == "FindAncestor") {
                    b.RelativeSourceMode = p;
                }
                continue;
            }
            string pk = p.Substring(0, eq).Trim();
            string pv = XamlStr.Unquote(p.Substring(eq + 1).Trim());
            if (pk == "Mode") {
                b.RelativeSourceMode = pv;
            } else if (pk == "AncestorType") {
                b.AncestorType = UnwrapTypeSpec(pv);
                if (b.RelativeSourceMode.Length == 0) { b.RelativeSourceMode = "FindAncestor"; }
            }
        }
        if (b.RelativeSourceMode.Length == 0 && b.AncestorType.Length > 0) {
            b.RelativeSourceMode = "FindAncestor";
        }
    }

    private static DependencyObject ResolveMarkupValue(string rawExt, XamlBuildContext ctx, UIElement targetEl) {
        string kind = XamlStr.ExtractExtType(rawExt);
        string body = XamlStr.ExtractExtBody(rawExt);
        if (kind == "x:Null" || kind == "Null") { return null; }
        if (kind == "x:Static" || kind == "Static") { return ResolveStaticConstantBox(body); }
        if (kind == "x:Type" || kind == "Type") { return DependencyObject.BoxString(UnwrapTypeSpec(rawExt)); }
        if (kind == "StaticResource" || kind == "DynamicResource") {
            string key = NormalizeResourceKey(body);
            return ctx != null ? ctx.FindResourceBox(key, targetEl) : null;
        }
        return DependencyObject.BoxString(rawExt);
    }

    private static Binding ToBindingObject(XamlParsedBinding pb) {
        var b = new Binding();
        b.Path = pb.Path;
        b.ElementName = pb.ElementName;
        b.Mode = pb.Mode == 1 ? BindingMode.TwoWay : (pb.Mode == 2 ? BindingMode.OneTime : BindingMode.OneWay);
        b.Converter = pb.Converter;
        b.ConverterKey = pb.ConverterKey;
        b.ConverterParameter = pb.ConverterParameter;
        b.StringFormat = pb.StringFormat;
        b.RelativeSourceMode = pb.RelativeSourceMode;
        b.RelativeSourceAncestorType = pb.AncestorType;
        if (pb.ExplicitSourceBox != null) { b.SourceBox = pb.ExplicitSourceBox; }
        if (pb.HasFallback) { b.FallbackBox = pb.FallbackBox; }
        if (pb.HasTargetNull) { b.TargetNullBox = pb.TargetNullBox; }
        return b;
    }

    private static int InferDefaultBindingMode(UIElement target, string targetProp) {
        if (target == null || targetProp == null) { return 0; }
        if (target is TextBox && targetProp == "Text") { return 1; }
        if (target is Slider && targetProp == "Value") { return 1; }
        if (target is ToggleButton && targetProp == "IsChecked") { return 1; }
        if (target is Selector &&
            (targetProp == "SelectedItem" || targetProp == "SelectedIndex" || targetProp == "SelectedValue")) {
            return 1;
        }
        return 0;
    }

    private static void BindElementFromSpec(UIElement target, string targetProp, XamlParsedBinding pb, XamlBuildContext ctx) {
        if (target == null || targetProp.Length == 0 || pb == null) { return; }
        if (!pb.CachedPrepReady) {
            pb.CachedPrepReady = true;
            pb.CachedSrcPropId = pb.Path.Length > 0 ? AeroPropId.Resolve(pb.Path) : 0;
            pb.CachedSegs = BindingEngine.PreparePathSegments(pb.Path);
            pb.CachedSingleHop = (pb.CachedSegs == null || pb.CachedSegs.Length == 1);
        }
        int tPropId = -2;
        if (pb.CachedTargetProp == targetProp && pb.CachedTargetPropId != -2) {
            tPropId = pb.CachedTargetPropId;
        } else {
            tPropId = AeroPropId.Resolve(targetProp);
            pb.CachedTargetProp = targetProp;
            pb.CachedTargetPropId = tPropId;
        }
        int effMode = pb.Mode;
        if (!pb.HasExplicitMode && pb.RelativeSourceMode != "TemplatedParent") {
            effMode = InferDefaultBindingMode(target, targetProp);
        }
        if (pb.RelativeSourceMode == "TemplatedParent") {
            UIElement tp = ctx != null ? ctx.TemplatedParent : target.TemplatedParent;
            BindingEngine.BindTemplateParentPrepared(
                target, tPropId, targetProp, tp as Control,
                pb.CachedSrcPropId, pb.Path, pb.CachedSegs, pb.CachedSingleHop,
                pb.Converter, pb.ConverterKey, pb.ConverterParameter, pb.StringFormat,
                pb.HasFallback, pb.FallbackBox, pb.HasTargetNull, pb.TargetNullBox, effMode);
            return;
        }
        if (pb.ElementName.Length > 0) {
            BindingEngine.BindElementPrepared(
                target, tPropId, targetProp, pb.ElementName,
                pb.CachedSrcPropId, pb.Path, pb.CachedSegs, pb.CachedSingleHop, effMode,
                pb.Converter, pb.ConverterKey, pb.ConverterParameter, pb.StringFormat,
                pb.HasFallback, pb.FallbackBox, pb.HasTargetNull, pb.TargetNullBox);
            return;
        }
        BindingEngine.BindPathPrepared(
            target, tPropId, targetProp, pb.ExplicitSourceBox,
            pb.CachedSrcPropId, pb.Path, pb.CachedSegs, pb.CachedSingleHop, effMode,
            pb.Converter, pb.ConverterKey, pb.ConverterParameter, pb.StringFormat,
            pb.HasFallback, pb.FallbackBox, pb.HasTargetNull, pb.TargetNullBox,
            pb.RelativeSourceMode, pb.AncestorType);
    }

    private static bool IsBrushPropertyName(string prop) {
        return prop == "Background" || prop == "Foreground" || prop == "BorderBrush" ||
               prop == "Fill" || prop == "Stroke" || prop == "OpacityMask" ||
               prop == "TextBlock.Foreground" || prop == "TextElement.Foreground";
    }

    private static SolidColorBrush MakeFastSolidBrush(uint rgba) {
        if (rgba == 0u) { return Brushes.Transparent(); }
        if (rgba == 4278190080u) { return Brushes.Black(); }
        if (rgba == 4294967295u) { return Brushes.White(); }
        return new SolidColorBrush(rgba);
    }

    private static DependencyObject CoerceLiteralForProperty(string propName, string rawVal) {
        if (rawVal == null) { return null; }
        string val = rawVal;
        if (XamlStr.StartsWith(val, "{}")) { val = val.Substring(2); }
        string p = propName == null ? "" : propName;
        if (IsBrushPropertyName(p)) {
            return new SolidColorBrush(val.Trim());
        }
        if (p == "Margin" || p == "Padding" || p == "BorderThickness") {
            return Thickness.Parse(val);
        }
        if (p == "CornerRadius") {
            return CornerRadius.Parse(val);
        }
        if (p == "RenderTransformOrigin" || p == "StartPoint" || p == "EndPoint" ||
            p == "Center" || p == "GradientOrigin") {
            return Point.Parse(val);
        }
        if (p == "Width" || p == "Height" || p == "MinWidth" || p == "MinHeight" ||
            p == "MaxWidth" || p == "MaxHeight") {
            string trimmed = val.Trim();
            string low = trimmed.ToLower();
            if ((p == "Width" || p == "Height") && trimmed.Contains("*")) {
                return GridLength.Parse(trimmed);
            }
            if (low == "auto" || low == "nan") { return DependencyObject.BoxFloat(ParseUtil.NaN()); }
            return DependencyObject.BoxFloat(ParseUtil.ParseFloat(val, ParseUtil.NaN()));
        }
        if (p == "DragDrop.MatchKind" || p == "DragDrop.IsOverlayHost" ||
            p == "DragDrop.AutoTransfer" || p == "DragDrop.IsContentEmpty" ||
            p == "DragDrop.IsDropCompatible") {
            return DependencyObject.BoxBool(ParseUtil.ParseBool(val, false));
        }
        if (p == "ToolTipService.InitialShowDelay" || p == "ToolTipService.BetweenShowDelay" ||
            p == "ToolTipService.ShowDuration") {
            return DependencyObject.BoxInt(ParseUtil.ParseInt(val, 0));
        }
        if (p == "Opacity" || p == "SelectionOpacity") {
            return DependencyObject.BoxFloat(ParseUtil.ParseFloat(val, 1.0f));
        }
        if (XamlStr.StartsWith(p, "Custom.") && XamlStr.EndsWith(p, "_Single")) {
            return DependencyObject.BoxFloat(ParseUtil.ParseFloat(val, 0.0f));
        }
        return DependencyObject.BoxString(val);
    }

    private static Thickness GetBamlThickness(int sid, int aIdx, XamlBamlMemo memo) {
        if (memo != null) {
            memo.EnsureAttrBoxArrays();
            if (aIdx >= 0 && aIdx < memo.AttrBoxes.Length && memo.AttrBoxes[aIdx] is Thickness) {
                return memo.AttrBoxes[aIdx] as Thickness;
            }
        }
        int f4Idx = Baml_AttrStrId(sid, aIdx, 4);
        float l = Baml_Float4Comp(sid, f4Idx, 0);
        float t = Baml_Float4Comp(sid, f4Idx, 1);
        float r = Baml_Float4Comp(sid, f4Idx, 2);
        float b = Baml_Float4Comp(sid, f4Idx, 3);
        Thickness th = (l == 0.0f && t == 0.0f && r == 0.0f && b == 0.0f)
            ? Thickness.SharedZero()
            : new Thickness(l, t, r, b);
        if (memo != null && aIdx >= 0 && aIdx < memo.AttrBoxes.Length) {
            memo.AttrBoxes[aIdx] = th;
        }
        return th;
    }

    private static CornerRadius GetBamlCornerRadius(int sid, int aIdx, XamlBamlMemo memo) {
        if (memo != null) {
            memo.EnsureAttrBoxArrays();
            if (aIdx >= 0 && aIdx < memo.AttrBoxes.Length && memo.AttrBoxes[aIdx] is CornerRadius) {
                return memo.AttrBoxes[aIdx] as CornerRadius;
            }
        }
        int f4Idx = Baml_AttrStrId(sid, aIdx, 4);
        float tl = Baml_Float4Comp(sid, f4Idx, 0);
        float tr = Baml_Float4Comp(sid, f4Idx, 1);
        float br = Baml_Float4Comp(sid, f4Idx, 2);
        float bl = Baml_Float4Comp(sid, f4Idx, 3);
        CornerRadius cr = (tl == 0.0f && tr == 0.0f && br == 0.0f && bl == 0.0f)
            ? CornerRadius.SharedZero()
            : new CornerRadius(tl, tr, br, bl);
        if (memo != null && aIdx >= 0 && aIdx < memo.AttrBoxes.Length) {
            memo.AttrBoxes[aIdx] = cr;
        }
        return cr;
    }

    private static Point GetBamlPoint(int sid, int aIdx, XamlBamlMemo memo) {
        if (memo != null) {
            memo.EnsureAttrBoxArrays();
            if (aIdx >= 0 && aIdx < memo.AttrBoxes.Length && memo.AttrBoxes[aIdx] is Point) {
                return memo.AttrBoxes[aIdx] as Point;
            }
        }
        int f4Idx = Baml_AttrStrId(sid, aIdx, 4);
        float x = Baml_Float4Comp(sid, f4Idx, 0);
        float y = Baml_Float4Comp(sid, f4Idx, 1);
        Point pt = (x == 0.5f && y == 0.5f) ? Point.SharedCenter() : new Point(x, y);
        if (memo != null && aIdx >= 0 && aIdx < memo.AttrBoxes.Length) {
            memo.AttrBoxes[aIdx] = pt;
        }
        return pt;
    }

    private static SolidColorBrush GetBamlSolidBrush(int sid, int aIdx, XamlBamlMemo memo) {
        if (memo != null) {
            memo.EnsureAttrBoxArrays();
            if (aIdx >= 0 && aIdx < memo.AttrBoxes.Length && memo.AttrBoxes[aIdx] is SolidColorBrush) {
                return memo.AttrBoxes[aIdx] as SolidColorBrush;
            }
        }
        uint rgba = Baml_AttrUInt(sid, aIdx);
        SolidColorBrush br = MakeFastSolidBrush(rgba);
        if (memo != null && aIdx >= 0 && aIdx < memo.AttrBoxes.Length) {
            memo.AttrBoxes[aIdx] = br;
        }
        return br;
    }

    private static bool TryApplyBamlLitOp(
        UIElement el, int sid, int aIdx, int litOp, bool hasInlineInt, int inlineInt, XamlBamlMemo memo) {
        switch (litOp) {
            case 1: el.Margin = GetBamlThickness(sid, aIdx, memo); return true;
            case 2: el.Padding = GetBamlThickness(sid, aIdx, memo); return true;
            case 3: el.BorderThickness = GetBamlThickness(sid, aIdx, memo); return true;
            case 4: el.CornerRadius = GetBamlCornerRadius(sid, aIdx, memo); return true;
            case 5: el.Width = Baml_AttrFloat(sid, aIdx); return true;
            case 6: el.Height = Baml_AttrFloat(sid, aIdx); return true;
            case 7: el.MinWidth = Baml_AttrFloat(sid, aIdx); return true;
            case 8: el.MinHeight = Baml_AttrFloat(sid, aIdx); return true;
            case 9: el.MaxWidth = Baml_AttrFloat(sid, aIdx); return true;
            case 10: el.MaxHeight = Baml_AttrFloat(sid, aIdx); return true;
            case 11: UIElement.SetGridRow(el, hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)); return true;
            case 12: UIElement.SetGridColumn(el, hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)); return true;
            case 13: UIElement.SetGridRowSpan(el, hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)); return true;
            case 14: UIElement.SetGridColumnSpan(el, hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)); return true;
            case 15: {
                int ha = hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx);
                el.HorizontalAlignment = ha == 1 ? HorizontalAlignment.Left
                    : (ha == 2 ? HorizontalAlignment.Center
                    : (ha == 3 ? HorizontalAlignment.Right : HorizontalAlignment.Stretch));
                return true;
            }
            case 16: {
                int va = hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx);
                el.VerticalAlignment = va == 1 ? VerticalAlignment.Top
                    : (va == 2 ? VerticalAlignment.Center
                    : (va == 3 ? VerticalAlignment.Bottom : VerticalAlignment.Stretch));
                return true;
            }
            case 17: {
                int vs = hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx);
                el.Visibility = vs == 2 ? Visibility.Collapsed
                    : (vs == 1 ? Visibility.Hidden : Visibility.Visible);
                return true;
            }
            case 18: el.Opacity = Baml_AttrFloat(sid, aIdx); return true;
            case 19: el.IsHitTestVisible = ((hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)) != 0); return true;
            case 20: el.Focusable = ((hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)) != 0); return true;
            case 21: {
                if (el is Control) {
                    (el as Control).IsTabStop = ((hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)) != 0);
                    return true;
                }
                return false;
            }
            case 22: el.IsEnabled = ((hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)) != 0); return true;
            case 23: el.RenderTransformOrigin = GetBamlPoint(sid, aIdx, memo); return true;
            case 24: {
                if (el is TextBlock) {
                    (el as TextBlock).Text = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 4), memo);
                    return true;
                }
                return false;
            }
            case 25: {
                if (!(el is Shape)) {
                    el.Background = GetBamlSolidBrush(sid, aIdx, memo);
                    return true;
                }
                return false;
            }
            case 26: el.BorderBrush = GetBamlSolidBrush(sid, aIdx, memo); return true;
            case 27: {
                if (el is Control) { (el as Control).Foreground = GetBamlSolidBrush(sid, aIdx, memo); return true; }
                if (el is TextBlock) { (el as TextBlock).Foreground = GetBamlSolidBrush(sid, aIdx, memo); return true; }
                return false;
            }
            case 28: {
                if (el is Shape) { (el as Shape).Fill = GetBamlSolidBrush(sid, aIdx, memo); return true; }
                return false;
            }
            case 29: {
                if (el is Shape) { (el as Shape).Stroke = GetBamlSolidBrush(sid, aIdx, memo); return true; }
                if (el is TextBlock) { (el as TextBlock).Stroke = GetBamlSolidBrush(sid, aIdx, memo); return true; }
                return false;
            }
            case 30: {
                if (el is Control) { (el as Control).FontSize = Baml_AttrFloat(sid, aIdx); return true; }
                if (el is TextBlock) { (el as TextBlock).FontSize = Baml_AttrFloat(sid, aIdx); return true; }
                return false;
            }
            case 31: {
                if (el is Shape) { (el as Shape).StrokeThickness = Baml_AttrFloat(sid, aIdx); return true; }
                if (el is TextBlock) { (el as TextBlock).StrokeThickness = Baml_AttrFloat(sid, aIdx); return true; }
                return false;
            }
            case 32: UIElement.SetCanvasLeft(el, Baml_AttrFloat(sid, aIdx)); return true;
            case 33: UIElement.SetCanvasTop(el, Baml_AttrFloat(sid, aIdx)); return true;
            case 34: UIElement.SetZIndex(el, hasInlineInt ? inlineInt : Baml_AttrInt(sid, aIdx)); return true;
            default: return false;
        }
    }

    private static void ApplyBamlAttr(
        UIElement el, int sid, int aIdx, XamlBamlMemo memo, XamlBuildContext ctx, bool markLocal) {
        int hdr = Baml_AttrHeader(sid, aIdx);
        int extMode = (hdr % 8) - 2;
        if (extMode == -1) { return; }
        if (extMode == -2) {
            string nm = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
            el.Name = nm;
            if (el is UserControl || el is Page) { el._internalRootName = nm; }
            return;
        }

        int litOp = (hdr / 8) % 64;
        int attrFlags = (hdr / 512) % 4;
        bool hasLocalKey = ((hdr / 2048) % 2) != 0;

        if ((attrFlags % 2) != 0) {
            DragDrop.EnsureInstalled();
        }
        if (((attrFlags / 2) % 2) != 0) {
            ToolTipService.EnsureInstalled();
        }

        if (extMode == 0 && litOp > 0) {
            if (markLocal && hasLocalKey) {
                EnsureLitOpPropNames();
                string fastKey = litOp < _litOpPropNames.Length ? _litOpPropNames[litOp] : "";
                if (fastKey.Length > 0) {
                    el.MarkLocalProperty(fastKey);
                } else {
                    el.MarkLocalProperty(StreamStr(sid, Baml_AttrStrId(sid, aIdx, 3), memo));
                }
            }
            if (HasDynRes(el)) {
                el.ClearResourceReference(StreamStr(sid, Baml_AttrStrId(sid, aIdx, 2), memo));
            }
            bool hasInlineInt = ((hdr / 4096) % 2) != 0;
            int inlineInt = hasInlineInt ? ((hdr / 8192) % 65536) : 0;
            if (TryApplyBamlLitOp(el, sid, aIdx, litOp, hasInlineInt, inlineInt, memo)) {
                return;
            }
            string fbProp = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 2), memo);
            string fbVal = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
            ApplyLiteralProperty(el, fbProp, fbVal, ctx);
            return;
        }

        string propName = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 2), memo);
        if (propName.Length == 0) { return; }
        if (markLocal && hasLocalKey) {
            int localId = Baml_AttrStrId(sid, aIdx, 3);
            int propId = Baml_AttrStrId(sid, aIdx, 2);
            el.MarkLocalProperty(localId == propId ? propName : StreamStr(sid, localId, memo));
        }

        if (extMode == 0) {
            if (HasDynRes(el)) { el.ClearResourceReference(propName); }
            string val = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
            ApplyLiteralProperty(el, propName, val, ctx);
            return;
        }
        if (extMode == 1) {
            string dynKey = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 4), memo);
            el.SetResourceReference(propName, dynKey);
            return;
        }
        if (extMode == 2) {
            if (HasDynRes(el)) { el.ClearResourceReference(propName); }
            int bindIdx = Baml_AttrStrId(sid, aIdx, 4);
            XamlParsedBinding pb = MaterializeBamlBinding(sid, bindIdx, memo);
            BindElementFromSpec(el, propName, pb, ctx);
            return;
        }
        if (extMode == 3) {
            if (HasDynRes(el)) { el.ClearResourceReference(propName); }
            string srKey = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 4), memo);
            DependencyObject resBox = null;
            bool canCacheSr = memo != null && ctx != null && ctx.Scopes.Length <= 1 && ResourceDictionary.CurrentAmbientDepth() <= 1;
            int mutEp = ResourceDictionary._globalMutationEpoch;
            if (canCacheSr) {
                memo.EnsureStaticResArrays();
                if (aIdx >= 0 && aIdx < memo.AttrBoxes.Length &&
                    memo.AttrBoxes[aIdx] != null &&
                    memo.StaticResEpochs[aIdx] == mutEp &&
                    memo.StaticResFallbacks[aIdx] == ctx.FallbackResources) {
                    resBox = memo.AttrBoxes[aIdx];
                }
            }
            if (resBox == null) {
                resBox = ctx != null ? ctx.FindResourceBox(srKey, el) : el.FindResourceBox(srKey);
                if (canCacheSr && resBox != null && aIdx >= 0 && aIdx < memo.AttrBoxes.Length) {
                    memo.AttrBoxes[aIdx] = resBox;
                    memo.StaticResFallbacks[aIdx] = ctx.FallbackResources;
                    memo.StaticResEpochs[aIdx] = mutEp;
                }
            }
            if (resBox != null) {
                ApplyResolvedPropertyBox(el, propName, resBox, ctx);
            }
            return;
        }

        string rawName = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 0), memo);
        string rawVal = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
        ApplyPropertyValueOrExt(el, rawName, rawVal, ctx);
    }

    private static void ApplyPropertyValueOrExt(
        UIElement el, string rawPropName, string rawVal, XamlBuildContext ctx) {
        if (el == null || rawPropName == null || rawPropName.Length == 0) { return; }
        string propName = XamlStr.StripOuterParens(rawPropName);
        el.MarkLocalProperty(NormalizeSetterProp(propName));
        if (XamlStr.StartsWith(propName, "DragDrop.") || propName.Contains(":DragDrop.")) {
            DragDrop.EnsureInstalled();
        }

        if (XamlStr.LooksLikeMarkupExtension(rawVal)) {
            string kind = XamlStr.ExtractExtType(rawVal);
            string body = XamlStr.ExtractExtBody(rawVal);
            if (kind == "DynamicResource") {
                el.SetResourceReference(propName, NormalizeResourceKey(body));
                return;
            }
            if (HasDynRes(el)) { el.ClearResourceReference(propName); }
            if (kind == "Binding" || kind == "TemplateBinding") {
                XamlParsedBinding pb = ParseBindingSpec(rawVal, ctx);
                BindElementFromSpec(el, propName, pb, ctx);
                return;
            }
            if (kind == "StaticResource") {
                DependencyObject resBox = ResolveMarkupValue(rawVal, ctx, el);
                if (resBox != null) {
                    ApplyResolvedPropertyBox(el, propName, resBox, ctx);
                }
                return;
            }
            DependencyObject mBox = ResolveMarkupValue(rawVal, ctx, el);
            ApplyResolvedPropertyBox(el, propName, mBox, ctx);
            return;
        }

        if (HasDynRes(el)) { el.ClearResourceReference(propName); }
        ApplyLiteralProperty(el, propName, rawVal, ctx);
    }

    private static void ApplyLiteralProperty(
        UIElement el, string propName, string rawVal, XamlBuildContext ctx) {
        string val = rawVal == null ? "" : rawVal;
        if (XamlStr.StartsWith(val, "{}")) { val = val.Substring(2); }

        if (propName == "Text" && el is TextBlock) {
            (el as TextBlock).Text = val;
            return;
        }
        if (propName == "Margin") {
            el.Margin = Thickness.Parse(val);
            return;
        }
        if (propName == "Padding") {
            el.Padding = Thickness.Parse(val);
            return;
        }
        if (propName == "Width" && !val.Contains("*")) {
            string lowW = val.Trim().ToLower();
            el.Width = (lowW == "auto" || lowW == "nan") ? ParseUtil.NaN() : ParseUtil.ParseFloat(val, ParseUtil.NaN());
            return;
        }
        if (propName == "Height" && !val.Contains("*")) {
            string lowH = val.Trim().ToLower();
            el.Height = (lowH == "auto" || lowH == "nan") ? ParseUtil.NaN() : ParseUtil.ParseFloat(val, ParseUtil.NaN());
            return;
        }
        if (propName == "Grid.Row") {
            UIElement.SetGridRow(el, ParseUtil.ParseInt(val, 0));
            return;
        }
        if (propName == "Grid.Column") {
            UIElement.SetGridColumn(el, ParseUtil.ParseInt(val, 0));
            return;
        }
        if (propName == "HorizontalAlignment") {
            string ha = val.Trim();
            if (ha == "Left") { el.HorizontalAlignment = HorizontalAlignment.Left; }
            else if (ha == "Center") { el.HorizontalAlignment = HorizontalAlignment.Center; }
            else if (ha == "Right") { el.HorizontalAlignment = HorizontalAlignment.Right; }
            else { el.HorizontalAlignment = HorizontalAlignment.Stretch; }
            return;
        }
        if (propName == "VerticalAlignment") {
            string va = val.Trim();
            if (va == "Top") { el.VerticalAlignment = VerticalAlignment.Top; }
            else if (va == "Center") { el.VerticalAlignment = VerticalAlignment.Center; }
            else if (va == "Bottom") { el.VerticalAlignment = VerticalAlignment.Bottom; }
            else { el.VerticalAlignment = VerticalAlignment.Stretch; }
            return;
        }
        if (propName == "Visibility") {
            string vs = val.Trim();
            if (vs == "Collapsed") { el.Visibility = Visibility.Collapsed; }
            else if (vs == "Hidden") { el.Visibility = Visibility.Hidden; }
            else { el.Visibility = Visibility.Visible; }
            return;
        }
        if (propName == "Orientation" && el is StackPanel) {
            (el as StackPanel).Orientation = val.Trim() == "Horizontal" ? Orientation.Horizontal : Orientation.Vertical;
            return;
        }
        if (propName == "Content" && el is ContentControl) {
            (el as ContentControl).SetContent(val);
            return;
        }
        if (propName == "Header" && el is HeaderedContentControl) {
            (el as HeaderedContentControl).SetHeader(val);
            return;
        }
        if (propName == "Background" && !(el is Shape)) {
            el.Background = new SolidColorBrush(val.Trim());
            return;
        }

        if (propName == "TransitionContentPresenter.Enter") {
            TransitionContentPresenter.SetEnterKey(el, val.Trim());
            return;
        }
        if (propName == "TransitionContentPresenter.Exit") {
            TransitionContentPresenter.SetExitKey(el, val.Trim());
            return;
        }
        if (propName == "RichText.Text") {
            RichText.Register();
            if (el is TextBlock) { RichText.Apply(el as TextBlock, val); }
            return;
        }
        if (propName == "DockPanel.Dock" || propName == "Dock") {
            string d = val.Trim();
            if (d == "Top") { UIElement.SetDock(el, Dock.Top); }
            else if (d == "Right") { UIElement.SetDock(el, Dock.Right); }
            else if (d == "Bottom") { UIElement.SetDock(el, Dock.Bottom); }
            else { UIElement.SetDock(el, Dock.Left); }
            return;
        }
        if (el is Grid) {
            Grid g = el as Grid;
            if (propName == "RowSpacing") { g.RowSpacing = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "ColumnSpacing") { g.ColumnSpacing = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "RowDefinitions") { g.SetRowDefinitions(val); return; }
            if (propName == "ColumnDefinitions") { g.SetColumnDefinitions(val); return; }
        }
        if (el is DockPanel && propName == "LastChildFill") {
            (el as DockPanel).LastChildFill = ParseUtil.ParseBool(val, true);
            return;
        }
        if (el is WrapPanel) {
            WrapPanel wp = el as WrapPanel;
            if (propName == "ItemWidth") { wp.ItemWidth = ParseUtil.ParseFloat(val, ParseUtil.NaN()); return; }
            if (propName == "ItemHeight") { wp.ItemHeight = ParseUtil.ParseFloat(val, ParseUtil.NaN()); return; }
            if (propName == "Orientation") {
                wp.Orientation = val.Trim() == "Vertical" ? Orientation.Vertical : Orientation.Horizontal;
                return;
            }
        }
        if (el is UniformGrid) {
            UniformGrid ug = el as UniformGrid;
            if (propName == "Rows") { ug.Rows = ParseUtil.ParseInt(val, 0); return; }
            if (propName == "Columns") { ug.Columns = ParseUtil.ParseInt(val, 0); return; }
            if (propName == "FirstColumn") { ug.FirstColumn = ParseUtil.ParseInt(val, 0); return; }
        }
        if (el is Slider) {
            Slider sl = el as Slider;
            if (propName == "IsSnapToTickEnabled") { sl.IsSnapToTickEnabled = ParseUtil.ParseBool(val, false); return; }
            if (propName == "IsMoveToPointEnabled") { sl.IsMoveToPointEnabled = ParseUtil.ParseBool(val, false); return; }
            if (propName == "Ticks") { sl.Ticks = val; return; }
            if (propName == "SmallChange") { sl.SmallChange = ParseUtil.ParseFloat(val, 0.1f); return; }
            if (propName == "LargeChange") { sl.LargeChange = ParseUtil.ParseFloat(val, 1.0f); return; }
        }
        if (el is ProgressBar && propName == "IsIndeterminate") {
            (el as ProgressBar).IsIndeterminate = ParseUtil.ParseBool(val, false);
            return;
        }
        if (el is TabControl && propName == "TabStripPlacement") {
            TabControl tc = el as TabControl;
            string t = val.Trim();
            if (t == "Bottom") { tc.TabStripPlacement = TabStripPlacement.Bottom; }
            else if (t == "Left") { tc.TabStripPlacement = TabStripPlacement.Left; }
            else if (t == "Right") { tc.TabStripPlacement = TabStripPlacement.Right; }
            else { tc.TabStripPlacement = TabStripPlacement.Top; }
            return;
        }
        if (el is ListBox && propName == "SelectionMode") {
            ListBox lb = el as ListBox;
            string sm = val.Trim();
            if (sm == "Multiple") { lb.SelectionMode = SelectionMode.Multiple; }
            else if (sm == "Extended") { lb.SelectionMode = SelectionMode.Extended; }
            else { lb.SelectionMode = SelectionMode.Single; }
            return;
        }
        if (el is TextBox) {
            TextBox tb = el as TextBox;
            if (propName == "IsReadOnly") { tb.IsReadOnly = ParseUtil.ParseBool(val, false); return; }
            if (propName == "AcceptsReturn") { tb.AcceptsReturn = ParseUtil.ParseBool(val, false); return; }
            if (propName == "Placeholder" || propName == "Watermark") { tb.Placeholder = val; return; }
            if (propName == "TextWrapping") {
                string tw = val.Trim();
                tb.TextWrapping = tw == "Wrap" ? TextWrapping.Wrap : (tw == "WrapWithOverflow" ? TextWrapping.WrapWithOverflow : TextWrapping.NoWrap);
                return;
            }
        }
        if (el is PasswordBox && propName == "PasswordChar") {
            (el as PasswordBox).PasswordChar = val;
            return;
        }
        if (el is TextBlock && (propName == "TextDecorations" || propName == "Decorations")) {
            (el as TextBlock).TextDecorations = val.Trim() == "Underline" ? 1 : ParseUtil.ParseInt(val, 0);
            return;
        }
        if (el is Popup) {
            Popup pop = el as Popup;
            if (propName == "Placement") { pop.Placement = val.Trim(); return; }
            if (propName == "StaysOpen") { pop.StaysOpen = ParseUtil.ParseBool(val, false); return; }
            if (propName == "IsOpen") { pop.IsOpen = ParseUtil.ParseBool(val, false); return; }
            if (propName == "HorizontalOffset") { pop.HorizontalOffset = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "VerticalOffset") { pop.VerticalOffset = ParseUtil.ParseFloat(val, 0.0f); return; }
        }
        if (el is PolyShapeBase && propName == "Points") {
            (el as PolyShapeBase).Points = val;
            return;
        }
        if (el is Line) {
            Line ln = el as Line;
            if (propName == "X1") { ln.X1 = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "Y1") { ln.Y1 = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "X2") { ln.X2 = ParseUtil.ParseFloat(val, 0.0f); return; }
            if (propName == "Y2") { ln.Y2 = ParseUtil.ParseFloat(val, 0.0f); return; }
        }
        if ((propName == "ImageSource" || propName == "Source") && el is Image) {
            string imgUri = (ctx != null && ctx.BaseUri.Length > 0) ? XamlStr.ResolveUri(ctx.BaseUri, val) : val.Trim();
            (el as Image).Source = imgUri;
            return;
        }
        if (propName == "RenderTransform") {
            if (val.Contains(",")) {
                string[] nums = val.Split(",");
                if (nums.Length >= 6) {
                    el.RenderTransform = new TranslateTransform(
                        ParseUtil.ParseFloat(nums[4], 0.0f),
                        ParseUtil.ParseFloat(nums[5], 0.0f));
                }
            }
            return;
        }
        if (propName == "LayoutTransform") {
            if (val.Contains(",")) {
                string[] nums = val.Split(",");
                if (nums.Length >= 4) {
                    el.LayoutTransform = new ScaleTransform(
                        ParseUtil.ParseFloat(nums[0], 1.0f),
                        ParseUtil.ParseFloat(nums[3], 1.0f));
                }
            }
            return;
        }
        if (propName == "DataContext") {
            el.DataContextBox = DependencyObject.BoxString(val);
            return;
        }

        DependencyObject boxed = CoerceLiteralForProperty(propName, val);
        el.SetPropertyValue(propName, boxed);
    }

    private static void ApplyResolvedPropertyBox(
        UIElement el, string propName, DependencyObject valBox, XamlBuildContext ctx) {
        if (el == null) { return; }
        if (propName == "DockPanel.Dock" || propName == "Dock") {
            int di = DependencyObject.UnboxInt(valBox, 0);
            UIElement.SetDock(el, EnumConvert.ToDock(di));
            return;
        }
        if (propName == "TransitionContentPresenter.Enter") {
            TransitionContentPresenter.SetEnterKey(el, DependencyObject.UnboxString(valBox, ""));
            return;
        }
        if (propName == "TransitionContentPresenter.Exit") {
            TransitionContentPresenter.SetExitKey(el, DependencyObject.UnboxString(valBox, ""));
            return;
        }
        if (propName == "DataContext") {
            el.DataContextBox = valBox;
            return;
        }
        if (el is ItemsControl && propName == "ItemTemplate" && valBox is DataTemplate) {
            (el as ItemsControl).ItemTemplate = valBox as DataTemplate;
            return;
        }
        if (el is ItemsControl && propName == "ItemContainerStyle" && valBox is Style) {
            (el as ItemsControl).ItemContainerStyle = valBox as Style;
            return;
        }
        if (el is ItemsControl && propName == "ItemsPanel" && valBox is ItemsPanelTemplate) {
            (el as ItemsControl).ItemsPanel = (valBox as ItemsPanelTemplate).GetFactory();
            return;
        }
        if (el is ContentControl && propName == "ContentTemplate" && valBox is DataTemplate) {
            (el as ContentControl).ContentTemplate = valBox as DataTemplate;
            return;
        }
        if (el is HeaderedContentControl && propName == "HeaderTemplate" && valBox is DataTemplate) {
            (el as HeaderedContentControl).HeaderTemplate = valBox as DataTemplate;
            return;
        }
        if (el is HeaderedItemsControl && propName == "HeaderTemplate" && valBox is DataTemplate) {
            (el as HeaderedItemsControl).HeaderTemplate = valBox as DataTemplate;
            return;
        }
        if (el is ListView && propName == "View" && valBox is GridView) {
            (el as ListView).View = valBox as GridView;
            return;
        }
        el.SetPropertyValue(propName, valBox);
    }

    private static UIElement CreateUIElementByKind(int kind, int sid, int pc, XamlBamlMemo memo) {
        switch (kind) {
            case 1: return new Grid();
            case 2: return new StackPanel();
            case 3: return new VirtualizingStackPanel();
            case 4: return new TabPanel();
            case 5: return new ToolBarPanel();
            case 6: return new DockPanel();
            case 7: return new WrapPanel();
            case 8: return new ToolBarOverflowPanel();
            case 9: return new UniformGrid();
            case 89: return new VirtualizingUniformGrid();
            case 90: return new VirtualizingWrapGrid();
            case 10: return new Canvas();
            case 11: return new Panel();
            case 12: return new Border();
            case 13: return new Decorator();
            case 14: return new BoxShadow();
            case 15: return new Viewbox();
            case 16: return new ScrollViewer();
            case 17: return new ScrollContentPresenter();
            case 18: return new ContentControl();
            case 19: return new ContentPresenter();
            case 20: return new Label();
            case 21: return new HeaderedContentControl();
            case 22: return new GroupBox();
            case 23: return new Expander();
            case 24: return new Separator();
            case 25: return new UserControl();
            case 26: return new Page();
            case 27: return new Window();
            case 28: return new TextBlock();
            case 29: return new TextBox();
            case 30: return new PasswordBox();
            case 31: return new Button();
            case 32: return new RepeatButton();
            case 33: return new ToggleButton();
            case 34: return new CheckBox();
            case 35: return new RadioButton();
            case 36: return new Hyperlink();
            case 37: return new Slider();
            case 38: return new ProgressBar();
            case 39: return new ScrollBar();
            case 40: return new Track();
            case 41: return new Thumb();
            case 42: return new TickBar();
            case 43: return new GridSplitter();
            case 44: return new ItemsControl();
            case 45: return new ItemsPresenter();
            case 46: return new ListBox();
            case 47: return new ListBoxItem();
            case 48: return new ListView();
            case 49: return new ListViewItem();
            case 50: return new ComboBox();
            case 51: return new ComboBoxItem();
            case 52: return new TabControl();
            case 53: return new TabItem();
            case 54: return new TreeView();
            case 55: return new TreeViewItem();
            case 56: return new Menu();
            case 57: return new MenuItem();
            case 58: return new ContextMenu();
            case 59: return new ToolBar();
            case 60: return new StatusBar();
            case 61: return new StatusBarItem();
            case 62: return new ToolTip();
            case 63: return new Popup();
            case 64: return new GridViewColumnHeader();
            case 65: return new GridViewHeaderRowPresenter();
            case 66: return new GridViewRowPresenter();
            case 67: return new Image();
            case 68: return new Rectangle();
            case 69: return new Ellipse();
            case 70: return new Line();
            case 71: return new Path();
            case 72: return new Geometry();
            case 73: return new Polygon();
            case 74: return new Polyline();
            case 75: return new CustomDrawElement();
            case 76: return new RiveControl();
            case 77: return new RiveInput();
            default: {
                string localName = NodeLocalName(sid, pc, memo);
                if (localName == "LayoutScaler") { return new LayoutScaler(); }
                if (localName == "RadialTicks") { return new RadialTicks(); }
                if (localName == "RadialNeedle") { return new RadialNeedle(); }
                DependencyObject dynFallback = XamlElementFactoryRegistry.TryCreate(localName);
                if (dynFallback is UIElement) { return dynFallback as UIElement; }
                return null;
            }
        }
    }

    private static DependencyObject BuildNonVisualObjectNode(
        int sid, int pc, int negKind, XamlBamlMemo memo, XamlBuildContext ctx, UIElement contextHost) {
        int kind = -negKind;
        if (kind == 1) { return BuildResourceDictionaryNode(sid, pc, memo, ctx); }
        if (kind == 2) { return BuildStyleNode(sid, pc, memo, ctx); }
        if (kind == 3) { return BuildControlTemplateNode(sid, pc, memo, ctx); }
        if (kind == 4) { return BuildHierarchicalDataTemplateNode(sid, pc, memo, ctx); }
        if (kind == 5) { return BuildDataTemplateNode(sid, pc, memo, ctx); }
        if (kind == 6) { return BuildItemsPanelTemplateNode(sid, pc, memo, ctx); }
        if (kind == 7) { return BuildStoryboardNode(sid, pc, memo, ctx); }
        if (kind == 8) { return BuildSolidColorBrushNode(sid, pc, memo, ctx); }
        if (kind == 9) { return BuildLinearGradientBrushNode(sid, pc, memo, ctx); }
        if (kind == 10) { return BuildRadialGradientBrushNode(sid, pc, memo, ctx); }
        if (kind == 11) { return BuildImageBrushNode(sid, pc, memo, ctx); }
        if (kind == 12) { return BuildVisualBrushNode(sid, pc, memo, ctx, contextHost); }
        if (kind == 13) {
            string uriSrc = NodeAttr(sid, pc, "UriSource", memo);
            if (uriSrc == null) { uriSrc = NodeText(sid, pc, memo).Trim(); }
            string resolved = (ctx != null && ctx.BaseUri.Length > 0) ? XamlStr.ResolveUri(ctx.BaseUri, uriSrc) : uriSrc;
            return DependencyObject.BoxString(resolved);
        }
        if (kind == 14) {
            string cAttr = NodeAttr(sid, pc, "Color", memo);
            string col = "#FF000000";
            if (cAttr != null) {
                if (XamlStr.LooksLikeMarkupExtension(cAttr)) {
                    string ck = XamlStr.ExtractExtType(cAttr);
                    if (ck != "Binding" && ck != "TemplateBinding") {
                        col = DependencyObject.UnboxString(ResolveMarkupValue(cAttr, ctx, null), "#FF000000");
                    }
                } else if (cAttr.Trim().Length > 0) {
                    col = cAttr.Trim();
                }
            }
            string oAttr = NodeAttr(sid, pc, "Offset", memo);
            float off = 0.0f;
            if (oAttr != null) {
                if (XamlStr.LooksLikeMarkupExtension(oAttr)) {
                    string ok = XamlStr.ExtractExtType(oAttr);
                    if (ok != "Binding" && ok != "TemplateBinding") {
                        off = DependencyObject.UnboxFloat(ResolveMarkupValue(oAttr, ctx, null), 0.0f);
                    }
                } else {
                    off = ParseUtil.ParseFloat(oAttr, 0.0f);
                }
            }
            return new GradientStop(col, off);
        }
        if (kind == 15) {
            var gsc = new ArrayCollectionBox();
            int ch = pc + 1;
            int endPc = Baml_NodeSubtreeEnd(sid, pc);
            while (ch < endPc) {
                int chHdr = Baml_NodeHeader(sid, ch);
                int chKind = (chHdr % 2048) - 200;
                if (chKind < 0 && chKind >= -33) {
                    DependencyObject sub = BuildNonVisualObjectNode(sid, ch, chKind, memo, ctx, contextHost);
                    if (sub != null) { gsc.AddBox(sub); }
                }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return gsc;
        }
        if (kind == 16) {
            string c = NodeText(sid, pc, memo).Trim();
            if (c.Length == 0) { c = "#00000000"; }
            return DependencyObject.BoxString(ParseUtil.FormatArgbHex(ParseUtil.ParseColor(c)));
        }
        if (kind == 17) {
            return DependencyObject.BoxFloat(ParseUtil.ParseFloat(NodeText(sid, pc, memo).Trim(), 0.0f));
        }
        if (kind == 18) {
            return DependencyObject.BoxString(NodeText(sid, pc, memo).Trim());
        }
        if (kind == 19) {
            return DependencyObject.BoxBool(ParseUtil.ParseBool(NodeText(sid, pc, memo).Trim(), false));
        }
        if (kind == 20) {
            return DependencyObject.BoxInt(ParseUtil.ParseInt(NodeText(sid, pc, memo).Trim(), 0));
        }
        if (kind == 21) {
            string ts = NodeText(sid, pc, memo).Trim();
            if (ts.Length == 0) {
                string l = NodeAttr(sid, pc, "Left", memo);
                if (l != null) {
                    return new Thickness(
                        ParseUtil.ParseFloat(l, 0.0f),
                        ParseUtil.ParseFloat(NodeAttr(sid, pc, "Top", memo), 0.0f),
                        ParseUtil.ParseFloat(NodeAttr(sid, pc, "Right", memo), 0.0f),
                        ParseUtil.ParseFloat(NodeAttr(sid, pc, "Bottom", memo), 0.0f));
                }
            }
            return Thickness.Parse(ts);
        }
        if (kind == 22) {
            return CornerRadius.Parse(NodeText(sid, pc, memo).Trim());
        }
        if (kind == 23) {
            return BuildTransformNode(sid, pc, memo, ctx);
        }
        if (kind == 24) {
            return BuildCompositeTransform3DNode(sid, pc, memo);
        }
        if (kind == 25) {
            return BuildPlaneProjectionNode(sid, pc, memo);
        }
        if (kind == 26) {
            return BuildEffectNode(sid, pc, memo, ctx, contextHost);
        }
        if (kind == 27) { return new BoolToVisibilityConverter(); }
        if (kind == 28) { return new InverseBoolConverter(); }
        if (kind == 29) { return new NullToVisibilityConverter(); }
        if (kind == 30) {
            var mc = new MathConverter();
            string expr = NodeAttr(sid, pc, "Expression", memo);
            if (expr != null) { mc.Expression = expr; }
            return mc;
        }
        if (kind == 31) {
            var ac = new AlternationConverter();
            int ch = pc + 1;
            int endPc = Baml_NodeSubtreeEnd(sid, pc);
            while (ch < endPc) {
                DependencyObject item = BuildObjectNode(sid, ch, memo, ctx, contextHost);
                if (item != null) { ac.AddValue(item); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return ac;
        }
        if (kind == 32) {
            var gv = new GridView();
            string acr = NodeAttr(sid, pc, "AllowsColumnReorder", memo);
            if (acr != null) { gv.AllowsColumnReorder = ParseUtil.ParseBool(acr, true); }
            string chsAttr = NodeAttr(sid, pc, "ColumnHeaderContainerStyle", memo);
            if (chsAttr != null && XamlStr.LooksLikeMarkupExtension(chsAttr)) {
                DependencyObject stBox = ResolveMarkupValue(chsAttr, ctx, contextHost);
                if (stBox is Style) { gv.ColumnHeaderContainerStyle = stBox as Style; }
            }
            string chtAttr = NodeAttr(sid, pc, "ColumnHeaderTemplate", memo);
            if (chtAttr != null && XamlStr.LooksLikeMarkupExtension(chtAttr)) {
                DependencyObject dtBox = ResolveMarkupValue(chtAttr, ctx, contextHost);
                if (dtBox is DataTemplate) { gv.ColumnHeaderTemplate = dtBox as DataTemplate; }
            }
            int ch = pc + 1;
            int endPc = Baml_NodeSubtreeEnd(sid, pc);
            while (ch < endPc) {
                string chLocal = NodeLocalName(sid, ch, memo);
                if (chLocal == "GridViewColumn") {
                    GridViewColumn col = BuildGridViewColumnNode(sid, ch, memo, ctx, contextHost);
                    if (col != null) { gv.AddColumn(col); }
                } else if (chLocal == "GridView.Columns") {
                    int sub = ch + 1;
                    int subEnd = Baml_NodeSubtreeEnd(sid, ch);
                    while (sub < subEnd) {
                        if (NodeLocalName(sid, sub, memo) == "GridViewColumn") {
                            GridViewColumn col = BuildGridViewColumnNode(sid, sub, memo, ctx, contextHost);
                            if (col != null) { gv.AddColumn(col); }
                        }
                        sub = Baml_NodeSubtreeEnd(sid, sub);
                    }
                }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return gv;
        }
        if (kind == 33) {
            string rk = NodeAttr(sid, pc, "ResourceKey", memo);
            if (rk == null) { rk = NodeText(sid, pc, memo).Trim(); }
            return ctx != null ? ctx.FindResourceBox(NormalizeResourceKey(rk), contextHost) : null;
        }
        return null;
    }

    private static GridViewColumn BuildGridViewColumnNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement contextHost) {
        var col = new GridViewColumn();
        string hdr = NodeAttr(sid, pc, "Header", memo);
        if (hdr != null) {
            if (XamlStr.LooksLikeMarkupExtension(hdr)) {
                col.Header = DependencyObject.UnboxString(ResolveMarkupValue(hdr, ctx, contextHost), hdr);
            } else {
                col.Header = hdr;
            }
        }
        string w = NodeAttr(sid, pc, "Width", memo);
        if (w != null) { col.Width = ParseUtil.ParseFloat(w, 120.0f); }
        string hcs = NodeAttr(sid, pc, "HeaderContainerStyle", memo);
        if (hcs != null && XamlStr.LooksLikeMarkupExtension(hcs)) {
            DependencyObject hcsBox = ResolveMarkupValue(hcs, ctx, contextHost);
            if (hcsBox is Style) { col.HeaderContainerStyle = hcsBox as Style; }
        }
        string htpl = NodeAttr(sid, pc, "HeaderTemplate", memo);
        if (htpl != null && XamlStr.LooksLikeMarkupExtension(htpl)) {
            DependencyObject htBox = ResolveMarkupValue(htpl, ctx, contextHost);
            if (htBox is DataTemplate) { col.HeaderTemplate = htBox as DataTemplate; }
        }
        string ctpl = NodeAttr(sid, pc, "CellTemplate", memo);
        if (ctpl != null && XamlStr.LooksLikeMarkupExtension(ctpl)) {
            DependencyObject ctBox = ResolveMarkupValue(ctpl, ctx, contextHost);
            if (ctBox is DataTemplate) { col.CellTemplate = ctBox as DataTemplate; }
        }
        string dmb = NodeAttr(sid, pc, "DisplayMemberBinding", memo);
        if (dmb != null && XamlStr.LooksLikeMarkupExtension(dmb)) {
            col.DisplayMemberBinding = ToBindingObject(ParseBindingSpec(dmb, ctx));
        }
        int subCh = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (subCh < endPc) {
            string subLocal = NodeLocalName(sid, subCh, memo);
            int subChildren = Baml_NodeChildCount(sid, subCh);
            if (subLocal == "GridViewColumn.CellTemplate" && subChildren > 0) {
                DependencyObject ctObj = BuildObjectNode(sid, subCh + 1, memo, ctx, contextHost);
                if (ctObj is DataTemplate) { col.CellTemplate = ctObj as DataTemplate; }
            } else if (subLocal == "GridViewColumn.HeaderContainerStyle" && subChildren > 0) {
                DependencyObject stObj = BuildObjectNode(sid, subCh + 1, memo, ctx, contextHost);
                if (stObj is Style) { col.HeaderContainerStyle = stObj as Style; }
            } else if (subLocal == "GridViewColumn.HeaderTemplate" && subChildren > 0) {
                DependencyObject htObj = BuildObjectNode(sid, subCh + 1, memo, ctx, contextHost);
                if (htObj is DataTemplate) { col.HeaderTemplate = htObj as DataTemplate; }
            } else if (subLocal == "GridViewColumn.Header") {
                string htTxt = NodeText(sid, subCh, memo).Trim();
                if (htTxt.Length > 0) { col.Header = htTxt; }
            }
            subCh = Baml_NodeSubtreeEnd(sid, subCh);
        }
        return col;
    }

    private static DependencyObject BuildObjectNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement contextHost) {
        int hdr = Baml_NodeHeader(sid, pc);
        int tk = (hdr % 2048) - 200;
        if (tk < 0) {
            if (tk >= -33) {
                return BuildNonVisualObjectNode(sid, pc, tk, memo, ctx, contextHost);
            }
            return null;
        }
        UIElement el = CreateUIElementByKind(tk, sid, pc, memo);
        if (el == null) { return null; }
        if (ctx != null && ctx.TemplatedParent != null) {
            el.SetTemplatedParentDirect(ctx.TemplatedParent);
        }

        int nodeFlags = (hdr / 2048) % 512;
        bool hasAttrs = ((hdr / 1048576) % 2) != 0;
        bool hasChildren = ((hdr / 2097152) % 2) != 0;
        bool hasText = ((hdr / 4194304) % 2) != 0;

        bool hasResChild = ((nodeFlags / 2) % 2) != 0;
        bool hasDefTriggers = ((nodeFlags / 4) % 2) != 0;
        bool hasStyleSpec = ((nodeFlags / 8) % 2) != 0;
        bool hasTextAttr = ((nodeFlags / 64) % 2) != 0;
        bool hasDataAttr = ((nodeFlags / 128) % 2) != 0;
        bool hasContentAttr = ((nodeFlags / 256) % 2) != 0;

        int endPc = hasChildren ? Baml_NodeSubtreeEnd(sid, pc) : (pc + 1);
        int pushedResCount = 0;

        if (hasResChild) {
            int rch = pc + 1;
            while (rch < endPc) {
                int rFlags = (Baml_NodeHeader(sid, rch) / 2048) % 512;
                if (((rFlags / 16) % 2) != 0) {
                    ctx.PushScope(el.Resources);
                    pushedResCount += 1;
                    PopulateResourceDictionaryFromChildren(sid, rch, memo, el.Resources, ctx);
                }
                rch = Baml_NodeSubtreeEnd(sid, rch);
            }
        }

        if (hasAttrs) {
            bool markLocal = (el is Control) || hasStyleSpec ||
                             ResourceDictionary.MayHaveStyleKey(NodeLocalName(sid, pc, memo));
            int firstAttr = Baml_NodeFirstAttr(sid, pc);
            int attrCnt = Baml_NodeAttrCount(sid, pc);
            int attrEnd = firstAttr + attrCnt;
            for (int aIdx = firstAttr; aIdx < attrEnd; aIdx += 1) {
                ApplyBamlAttr(el, sid, aIdx, memo, ctx, markLocal);
            }
        }

        bool isTb = (tk == 28) || (el is TextBlock);
        if (hasChildren) {
            Inline[] textBlockInlines = null;
            bool[] textBlockSpaced = null;
            bool hasRealInlineTag = false;
            bool pendingInlineWs = false;
            int[] deferredTriggerPcs = null;

            int ch = pc + 1;
            while (ch < endPc) {
                int chHdr = Baml_NodeHeader(sid, ch);
                int chKind = (chHdr % 2048) - 200;
                int chFlags = (chHdr / 2048) % 512;
                int nextCh = Baml_NodeSubtreeEnd(sid, ch);

                if (hasResChild && (((chFlags / 16) % 2) != 0)) {
                    ch = nextCh;
                    continue;
                }
                if ((chFlags % 2) != 0) { // IsPropertyElement
                    if (hasDefTriggers && (((chFlags / 32) % 2) != 0)) {
                        if (deferredTriggerPcs == null) { deferredTriggerPcs = new int[0]; }
                        deferredTriggerPcs.Push(ch);
                        ch = nextCh;
                        continue;
                    }
                    ApplyPropertyElement(el, sid, ch, memo, ctx);
                    ch = nextCh;
                    continue;
                }
                if (isTb) {
                    if (chKind == -101) { // #ws
                        if (textBlockInlines != null && textBlockInlines.Length > 0) { pendingInlineWs = true; }
                        ch = nextCh;
                        continue;
                    }
                    if (chKind == -100) { // #text
                        string tSeg = NodeText(sid, ch, memo);
                        if (tSeg.Length > 0) {
                            if (textBlockInlines == null) {
                                textBlockInlines = new Inline[0];
                                textBlockSpaced = new bool[0];
                            }
                            textBlockInlines.Push(new Run(tSeg));
                            textBlockSpaced.Push(textBlockInlines.Length > 1 && pendingInlineWs);
                        }
                        pendingInlineWs = false;
                        ch = nextCh;
                        continue;
                    }
                    string tbChLocal = (chKind == 36) ? "Hyperlink" : (chKind == 999 ? NodeLocalName(sid, ch, memo) : "");
                    if (tbChLocal == "Run" || tbChLocal == "LineBreak" ||
                        tbChLocal == "Bold" || tbChLocal == "Italic" ||
                        tbChLocal == "Underline" || tbChLocal == "Span" ||
                        tbChLocal == "Hyperlink") {
                        hasRealInlineTag = true;
                        if (textBlockInlines == null) {
                            textBlockInlines = new Inline[0];
                            textBlockSpaced = new bool[0];
                        }
                        pendingInlineWs = AppendInlineNode(
                            sid, ch, tbChLocal, memo, textBlockInlines, textBlockSpaced, pendingInlineWs,
                            null, null, null, el as TextBlock, ctx);
                        ch = nextCh;
                        continue;
                    }
                }
                if (chKind == -100 && el is ItemsControl) {
                    string itemTxt = NodeText(sid, ch, memo).Trim();
                    if (itemTxt.Length > 0) {
                        (el as ItemsControl).AddItem(itemTxt);
                    }
                    ch = nextCh;
                    continue;
                }
                if (chKind == -100 || chKind == -101) {
                    ch = nextCh;
                    continue;
                }
                DependencyObject childObj = BuildObjectNode(sid, ch, memo, ctx, el);
                AttachChildObject(el, childObj);
                ch = nextCh;
            }

            if (isTb) {
                TextBlock tb = el as TextBlock;
                if (hasRealInlineTag && textBlockInlines != null && textBlockInlines.Length > 0) {
                    for (int i = 0; i < textBlockInlines.Length; i += 1) {
                        Inline inl = textBlockInlines[i];
                        if (inl is Run) {
                            if (i < textBlockSpaced.Length && textBlockSpaced[i]) {
                                tb.AddRunSpaced(inl as Run);
                            } else {
                                tb.AddRun(inl as Run);
                            }
                        } else {
                            tb.AddInline(inl);
                        }
                    }
                } else if (hasText && tb.Text.Length == 0 && !hasTextAttr) {
                    tb.Text = NodeText(sid, pc, memo).Trim();
                }
            } else if (hasText) {
                if (el is Path && (el as Path).Data.Length == 0 && !hasDataAttr) {
                    (el as Path).Data = NodeText(sid, pc, memo).Trim();
                } else if (el is ContentControl && (el as ContentControl).ContentBox == null && !hasContentAttr) {
                    (el as ContentControl).SetContentBox(DependencyObject.BoxString(NodeText(sid, pc, memo).Trim()));
                } else if (el is TextBox && (el as TextBox).Text.Length == 0 && !hasTextAttr) {
                    (el as TextBox).Text = NodeText(sid, pc, memo).Trim();
                }
            }

            if (deferredTriggerPcs != null) {
                for (int ti = 0; ti < deferredTriggerPcs.Length; ti += 1) {
                    int trigPropPc = deferredTriggerPcs[ti];
                    int tCh = trigPropPc + 1;
                    int tEnd = Baml_NodeSubtreeEnd(sid, trigPropPc);
                    while (tCh < tEnd) {
                        TriggerBase etrig = BuildTriggerNode(sid, tCh, memo, ctx);
                        if (etrig != null) {
                            etrig.Attach(el);
                        }
                        tCh = Baml_NodeSubtreeEnd(sid, tCh);
                    }
                }
            }
            for (int p = 0; p < pushedResCount; p += 1) {
                ctx.PopScope(el.Resources);
            }
        } else if (hasText) {
            if (isTb) {
                TextBlock tb = el as TextBlock;
                if (tb.Text.Length == 0 && !hasTextAttr) {
                    tb.Text = NodeText(sid, pc, memo).Trim();
                }
            } else if (el is Path && (el as Path).Data.Length == 0 && !hasDataAttr) {
                (el as Path).Data = NodeText(sid, pc, memo).Trim();
            } else if (el is ContentControl && (el as ContentControl).ContentBox == null && !hasContentAttr) {
                (el as ContentControl).SetContentBox(DependencyObject.BoxString(NodeText(sid, pc, memo).Trim()));
            } else if (el is TextBox && (el as TextBox).Text.Length == 0 && !hasTextAttr) {
                (el as TextBox).Text = NodeText(sid, pc, memo).Trim();
            }
        }
        return el;
    }

    private static void AttachChildObject(UIElement parent, DependencyObject childObj) {
        if (parent == null || childObj == null) { return; }
        if (parent is RiveControl && childObj is RiveInput) {
            (parent as RiveControl).AddInput(childObj as RiveInput);
            return;
        }
        UIElement childEl = childObj as UIElement;
        if (parent is ItemsControl) {
            (parent as ItemsControl).AddItemBox(childObj);
            return;
        }
        if (parent is Decorator && childEl != null) {
            (parent as Decorator).Child = childEl;
            return;
        }
        if (parent is Popup && childEl != null) {
            (parent as Popup).Child = childEl;
            return;
        }
        if (parent is ContentControl) {
            (parent as ContentControl).SetContentBox(childObj);
            return;
        }
        if (parent is ContentPresenter) {
            (parent as ContentPresenter).SetContentBox(childObj);
            return;
        }
        if (childEl != null) {
            parent.AddChild(childEl);
        }
    }

    private static void CopyInlineStyle(Inline src, Inline dst) {
        if (src == null || dst == null) { return; }
        if (src.Foreground != null && dst.Foreground == null) { dst.Foreground = src.Foreground; }
        if (src.FontFamily.Length > 0 && dst.FontFamily.Length == 0) { dst.FontFamily = src.FontFamily; }
        if (src.FontWeight.Length > 0 && dst.FontWeight.Length == 0) { dst.FontWeight = src.FontWeight; }
        if (src.FontStyle.Length > 0 && dst.FontStyle.Length == 0) { dst.FontStyle = src.FontStyle; }
        if (src.FontSize > 0.0f && dst.FontSize <= 0.0f) { dst.FontSize = src.FontSize; }
        if (src.Decorations != 0 && dst.Decorations == 0) { dst.Decorations = src.Decorations; }
    }

    private static void CopyInlineBindings(string[] props, XamlParsedBinding[] specs, Inline dst) {
        if (props == null || specs == null || dst == null) { return; }
        for (int i = 0; i < props.Length; i += 1) {
            XamlParsedBinding pb = specs[i];
            if (pb == null) { continue; }
            BindingEngine.BindInlineEx(
                dst, props[i], pb.Path, pb.ElementName, pb.Mode,
                pb.Converter, pb.ConverterKey, pb.ConverterParameter, pb.StringFormat,
                pb.HasFallback, pb.FallbackBox, pb.HasTargetNull, pb.TargetNullBox,
                pb.RelativeSourceMode, pb.AncestorType);
        }
    }

    private static bool AppendInlineNode(
        int sid, int pc, string tag, XamlBamlMemo memo,
        Inline[] list, bool[] spacedList, bool leadingSpace,
        Inline inheritedStyle, string[] inhBindProps, XamlParsedBinding[] inhBindSpecs,
        TextBlock ownerTb, XamlBuildContext ctx) {
        if (tag == "LineBreak") {
            list.Push(new LineBreak());
            spacedList.Push(false);
            return false;
        }
        var styleHolder = new Run("");
        if (inheritedStyle != null) { CopyInlineStyle(inheritedStyle, styleHolder); }
        if (tag == "Bold") { styleHolder.FontWeight = "Bold"; }
        else if (tag == "Italic") { styleHolder.FontStyle = "Italic"; }
        else if (tag == "Underline") { styleHolder.Decorations = 1; }
        else if (tag == "Hyperlink") {
            DependencyObject hlBox = ResolveMarkupValue("{DynamicResource Brush.Hyperlink.Normal}", ctx, ownerTb);
            Brush hlBrush = UIElement.CoerceBrush(hlBox);
            styleHolder.Foreground = hlBrush != null ? hlBrush : new SolidColorBrush("#FF1098DF");
        }

        var localBindProps = new string[0];
        var localBindSpecs = new XamlParsedBinding[0];
        if (inhBindProps != null && inhBindSpecs != null) {
            for (int b = 0; b < inhBindProps.Length; b += 1) {
                localBindProps.Push(inhBindProps[b]);
                localBindSpecs.Push(inhBindSpecs[b]);
            }
        }

        bool hasExplicitTextAttr = false;
        int firstAttr = Baml_NodeFirstAttr(sid, pc);
        int attrCnt = Baml_NodeAttrCount(sid, pc);
        for (int i = 0; i < attrCnt; i += 1) {
            int aIdx = firstAttr + i;
            int aHdr = Baml_AttrHeader(sid, aIdx);
            int extMode = (aHdr % 8) - 2;
            if (extMode == -1) { continue; }
            string aName = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 0), memo);
            if (aName == "Text" || aName == "Foreground" || aName == "FontSize" ||
                aName == "FontFamily" || aName == "FontWeight" || aName == "FontStyle" ||
                aName == "TextDecorations") {
                if (aName == "Text") { hasExplicitTextAttr = true; }
                string aVal = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
                if (XamlStr.LooksLikeMarkupExtension(aVal)) {
                    string kind = XamlStr.ExtractExtType(aVal);
                    if (kind == "Binding") {
                        XamlParsedBinding pb = ParseBindingSpec(aVal, ctx);
                        localBindProps.Push(aName);
                        localBindSpecs.Push(pb);
                    } else {
                        DependencyObject box = ResolveMarkupValue(aVal, ctx, ownerTb);
                        styleHolder.SetPropertyValue(aName, box);
                    }
                } else {
                    if (aName == "Foreground") { styleHolder.Foreground = new SolidColorBrush(aVal); }
                    else { styleHolder.SetPropertyValue(aName, DependencyObject.BoxString(aVal)); }
                }
            }
        }

        int childCnt = Baml_NodeChildCount(sid, pc);
        if (childCnt > 0 && tag != "Run") {
            bool pendingWs = leadingSpace;
            int ch = pc + 1;
            int endPc = Baml_NodeSubtreeEnd(sid, pc);
            while (ch < endPc) {
                int chKind = (Baml_NodeHeader(sid, ch) % 2048) - 200;
                int nextCh = Baml_NodeSubtreeEnd(sid, ch);
                if (chKind == -101) { // #ws
                    if (list.Length > 0) { pendingWs = true; }
                    ch = nextCh;
                    continue;
                }
                if (chKind == -100) { // #text
                    string subTxt = NodeText(sid, ch, memo);
                    if (subTxt.Length > 0) {
                        var subRun = new Run(subTxt);
                        CopyInlineStyle(styleHolder, subRun);
                        CopyInlineBindings(localBindProps, localBindSpecs, subRun);
                        list.Push(subRun);
                        spacedList.Push(list.Length > 1 && pendingWs);
                    }
                    pendingWs = false;
                    ch = nextCh;
                    continue;
                }
                string subLocal = NodeLocalName(sid, ch, memo);
                pendingWs = AppendInlineNode(
                    sid, ch, subLocal, memo, list, spacedList, pendingWs,
                    styleHolder, localBindProps, localBindSpecs, ownerTb, ctx);
                ch = nextCh;
            }
            return pendingWs;
        }

        if (!hasExplicitTextAttr) {
            styleHolder.Text = NodeText(sid, pc, memo);
        }
        CopyInlineBindings(localBindProps, localBindSpecs, styleHolder);
        list.Push(styleHolder);
        spacedList.Push(list.Length > 1 && leadingSpace);
        return false;
    }

    private static void BindPlasmaAttrIfExt(UIElement el, string targetProp, string attrVal, XamlBuildContext ctx) {
        if (el == null || attrVal == null || !XamlStr.LooksLikeMarkupExtension(attrVal)) { return; }
        string kind = XamlStr.ExtractExtType(attrVal);
        if (kind == "Binding" || kind == "TemplateBinding") {
            BindElementFromSpec(el, targetProp, ParseBindingSpec(attrVal, ctx), ctx);
        }
    }

    private static XamlParsedBinding ParseBindingSpecFromElementNode(
        int sid, int bPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var pb = new XamlParsedBinding();
        string pathAttr = NodeAttr(sid, bPc, "Path", memo);
        if (pathAttr != null) { pb.Path = XamlStr.StripOuterParens(pathAttr); }
        string elName = NodeAttr(sid, bPc, "ElementName", memo);
        if (elName != null) { pb.ElementName = elName; }
        string modeAttr = NodeAttr(sid, bPc, "Mode", memo);
        if (modeAttr != null && modeAttr.Length > 0) { pb.HasExplicitMode = true; }
        if (modeAttr == "TwoWay") { pb.Mode = 1; }
        else if (modeAttr == "OneTime") { pb.Mode = 2; }
        else if (modeAttr == "OneWayToSource") { pb.Mode = 3; }
        string convAttr = NodeAttr(sid, bPc, "Converter", memo);
        if (convAttr != null) {
            if (XamlStr.LooksLikeMarkupExtension(convAttr)) {
                DependencyObject cBox = ResolveMarkupValue(convAttr, ctx, null);
                if (cBox is IValueConverter) { pb.Converter = cBox as IValueConverter; }
                else if (cBox != null && DependencyObject.Unbox(cBox) is IValueConverter) {
                    pb.Converter = DependencyObject.Unbox(cBox) as IValueConverter;
                }
                if (pb.Converter == null && XamlStr.StartsWith(convAttr.Trim(), "{StaticResource")) {
                    pb.ConverterKey = XamlStr.ExtractExtBody(convAttr).Trim();
                }
            } else {
                pb.ConverterKey = convAttr;
            }
        }
        string cpAttr = NodeAttr(sid, bPc, "ConverterParameter", memo);
        if (cpAttr != null) { pb.ConverterParameter = cpAttr; }
        string sfAttr = NodeAttr(sid, bPc, "StringFormat", memo);
        if (sfAttr != null) {
            if (XamlStr.StartsWith(sfAttr, "{}")) { sfAttr = sfAttr.Substring(2); }
            pb.StringFormat = sfAttr;
        }
        string rsAttr = NodeAttr(sid, bPc, "RelativeSource", memo);
        if (rsAttr != null) { ParseRelativeSourceClause(rsAttr, pb); }
        return pb;
    }

    private static Binding ParseBindingElementNode(
        int sid, int bPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        return ToBindingObject(ParseBindingSpecFromElementNode(sid, bPc, memo, ctx));
    }

    private static MultiBinding BuildMultiBindingNode(
        int sid, int mbPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var mb = new MultiBinding();
        string sf = NodeAttr(sid, mbPc, "StringFormat", memo);
        if (sf != null) {
            if (XamlStr.StartsWith(sf, "{}")) { sf = sf.Substring(2); }
            mb.StringFormat = sf;
        }
        string cp = NodeAttr(sid, mbPc, "ConverterParameter", memo);
        if (cp != null) { mb.ConverterParameter = cp; }
        string convAttr = NodeAttr(sid, mbPc, "Converter", memo);
        if (convAttr != null && XamlStr.LooksLikeMarkupExtension(convAttr)) {
            DependencyObject cBox = ResolveMarkupValue(convAttr, ctx, null);
            if (cBox is IMultiValueConverter) { mb.Converter = cBox as IMultiValueConverter; }
            else if (cBox != null && DependencyObject.Unbox(cBox) is IMultiValueConverter) {
                mb.Converter = DependencyObject.Unbox(cBox) as IMultiValueConverter;
            }
        }
        int ch = mbPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, mbPc);
        while (ch < endPc) {
            string chLocal = NodeLocalName(sid, ch, memo);
            if (chLocal == "MultiBinding.Converter" && Baml_NodeChildCount(sid, ch) > 0) {
                DependencyObject cObj = BuildObjectNode(sid, ch + 1, memo, ctx, null);
                if (cObj is IMultiValueConverter) { mb.Converter = cObj as IMultiValueConverter; }
                else if (cObj != null && DependencyObject.Unbox(cObj) is IMultiValueConverter) {
                    mb.Converter = DependencyObject.Unbox(cObj) as IMultiValueConverter;
                }
            } else if (chLocal == "Binding") {
                mb.AddBinding(ParseBindingElementNode(sid, ch, memo, ctx));
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        return mb;
    }

    private static void ApplyPropertyElement(
        UIElement el, int sid, int propPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string raw = NodeRawName(sid, propPc, memo);
        string local = NodeLocalName(sid, propPc, memo);
        int dot = XamlStr.LastIndexOfChar(local, ".");
        string propName = dot >= 0 ? local.Substring(dot + 1) : local;
        string cleanRawProp = XamlStr.StripOuterParens(raw);
        string effectiveProp = (XamlStr.StartsWith(cleanRawProp, "Custom.") ||
                                XamlStr.StartsWith(cleanRawProp, "DragDrop.") ||
                                XamlStr.StartsWith(cleanRawProp, "ToolTipService."))
            ? cleanRawProp
            : propName;

        int endPc = Baml_NodeSubtreeEnd(sid, propPc);
        int propChildCnt = Baml_NodeChildCount(sid, propPc);

        if (raw == "b:Interaction.Triggers" || raw == "Interaction.Triggers" || (propName == "Triggers" && raw.Contains("Interaction."))) {
            int ch = propPc + 1;
            while (ch < endPc) {
                BehaviorTriggerBase trig = BuildBehaviorTriggerNode(sid, ch, memo, ctx, el);
                if (trig != null) { Interaction.AddTrigger(el, trig); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return;
        }
        if (raw == "b:Interaction.Behaviors" || raw == "Interaction.Behaviors" || (propName == "Behaviors" && raw.Contains("Interaction."))) {
            int ch = propPc + 1;
            while (ch < endPc) {
                BehaviorBase beh = BuildBehaviorNode(sid, ch, memo, ctx, el);
                if (beh != null) { Interaction.AddBehavior(el, beh); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return;
        }
        if (propName == "VisualStateGroups" || local == "VisualStateManager.VisualStateGroups") {
            var groups = BuildVisualStateGroupsList(sid, propPc, memo, ctx);
            if (groups.Length > 0) {
                VisualStateManager.SetVisualStateGroups(el, groups);
            }
            return;
        }
        if (propName == "Triggers") {
            int ch = propPc + 1;
            while (ch < endPc) {
                TriggerBase tr = BuildTriggerNode(sid, ch, memo, ctx);
                if (tr != null) { tr.Attach(el); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return;
        }
        if (propName == "RowDefinitions" && el is Grid) {
            Grid g = el as Grid;
            RowDefinitionCollection rDefs = g.RowDefinitions;
            int rd = propPc + 1;
            while (rd < endPc) {
                if (NodeLocalName(sid, rd, memo) == "RowDefinition") {
                    GridLength gl = ResolveGridLength(NodeAttr(sid, rd, "Height", memo), ctx, el);
                    var rDef = new RowDefinition(gl);
                    string rName = NodeNameAttr(sid, rd, memo);
                    if (rName.Length > 0) { rDef.Name = rName; }
                    rDefs.AddNoSync(rDef);
                }
                rd = Baml_NodeSubtreeEnd(sid, rd);
            }
            g.SyncGridTracks();
            return;
        }
        if (propName == "ColumnDefinitions" && el is Grid) {
            Grid g = el as Grid;
            ColumnDefinitionCollection cDefs = g.ColumnDefinitions;
            int cd = propPc + 1;
            while (cd < endPc) {
                if (NodeLocalName(sid, cd, memo) == "ColumnDefinition") {
                    GridLength gl = ResolveGridLength(NodeAttr(sid, cd, "Width", memo), ctx, el);
                    var cDef = new ColumnDefinition(gl);
                    string cName = NodeNameAttr(sid, cd, memo);
                    if (cName.Length > 0) { cDef.Name = cName; }
                    cDefs.AddNoSync(cDef);
                }
                cd = Baml_NodeSubtreeEnd(sid, cd);
            }
            g.SyncGridTracks();
            return;
        }
        if (propName == "InputBindings") {
            int kbPc = propPc + 1;
            while (kbPc < endPc) {
                if (NodeLocalName(sid, kbPc, memo) == "KeyBinding") {
                    KeyCode kc = EnumConvert.ParseKeyCode(NodeAttr(sid, kbPc, "Key", memo));
                    int mods = KeyModifiers.Parse(NodeAttr(sid, kbPc, "Modifiers", memo));
                    var kb = new KeyBinding(null, kc, mods);
                    string cmdAttr = NodeAttr(sid, kbPc, "Command", memo);
                    if (cmdAttr != null) {
                        if (XamlStr.LooksLikeMarkupExtension(cmdAttr)) {
                            string kind = XamlStr.ExtractExtType(cmdAttr);
                            if (kind == "Binding") {
                                kb.CommandPath = ParseBindingSpec(cmdAttr, ctx).Path;
                            } else {
                                DependencyObject cb = ResolveMarkupValue(cmdAttr, ctx, el);
                                kb.Command = DependencyObject.Unbox(cb) as ICommand;
                            }
                        } else {
                            kb.CommandPath = cmdAttr;
                        }
                    }
                    el.AddInputBinding(kb);
                }
                kbPc = Baml_NodeSubtreeEnd(sid, kbPc);
            }
            return;
        }
        if (propName == "CommandBindings") {
            return;
        }
        if (propName == "DecreaseRepeatButton" && el is Track && propChildCnt > 0) {
            UIElement ch = BuildObjectNode(sid, propPc + 1, memo, ctx, el) as UIElement;
            if (ch != null) { (el as Track).DecreaseRepeatButton = ch; }
            return;
        }
        if (propName == "IncreaseRepeatButton" && el is Track && propChildCnt > 0) {
            UIElement ch = BuildObjectNode(sid, propPc + 1, memo, ctx, el) as UIElement;
            if (ch != null) { (el as Track).IncreaseRepeatButton = ch; }
            return;
        }
        if (propName == "Thumb" && el is Track && propChildCnt > 0) {
            UIElement ch = BuildObjectNode(sid, propPc + 1, memo, ctx, el) as UIElement;
            if (ch is Thumb) { (el as Track).Thumb = ch as Thumb; }
            return;
        }
        if (propName == "Header") {
            DependencyObject hdrBox = null;
            if (propChildCnt == 1) {
                hdrBox = BuildObjectNode(sid, propPc + 1, memo, ctx, el);
            } else if (propChildCnt > 1) {
                var sp = new StackPanel(Orientation.Vertical, 4.0f);
                int ch = propPc + 1;
                while (ch < endPc) {
                    UIElement c = BuildObjectNode(sid, ch, memo, ctx, el) as UIElement;
                    if (c != null) { sp.AddChild(c); }
                    ch = Baml_NodeSubtreeEnd(sid, ch);
                }
                hdrBox = sp;
            } else {
                string ht = NodeText(sid, propPc, memo).Trim();
                if (ht.Length > 0) { hdrBox = DependencyObject.BoxString(ht); }
            }
            if (el is HeaderedContentControl) { (el as HeaderedContentControl).SetHeaderBox(hdrBox); }
            else if (el is HeaderedItemsControl) { (el as HeaderedItemsControl).SetHeaderBox(hdrBox); }
            return;
        }
        if (propName == "Icon" && el is MenuItem && propChildCnt > 0) {
            DependencyObject ico = BuildObjectNode(sid, propPc + 1, memo, ctx, el);
            (el as MenuItem).Icon = DependencyObject.Unbox(ico);
            return;
        }
        if (propName == "ToolTip" && propChildCnt > 0) {
            ToolTipService.EnsureInstalled();
            DependencyObject tt = BuildObjectNode(sid, propPc + 1, memo, ctx, el);
            el.ToolTipBox = tt;
            return;
        }
        if (propName == "ContextMenu" && propChildCnt > 0) {
            DependencyObject cm = BuildObjectNode(sid, propPc + 1, memo, ctx, el);
            if (cm is ContextMenu) {
                el.ContextMenu = cm as ContextMenu;
            }
            return;
        }
        if (propName == "Data" && el is Path) {
            string pTxt = NodeText(sid, propPc, memo).Trim();
            if (pTxt.Length > 0) {
                (el as Path).Data = pTxt;
            } else if (propChildCnt > 0) {
                string dAttr = NodeAttr(sid, propPc + 1, "Figures", memo);
                if (dAttr != null && dAttr.Length > 0) { (el as Path).Data = dAttr; }
            }
            return;
        }
        if (propName == "Inputs" && el is RiveControl) {
            int ch = propPc + 1;
            while (ch < endPc) {
                DependencyObject rCh = BuildObjectNode(sid, ch, memo, ctx, el);
                if (rCh is RiveInput) { (el as RiveControl).AddInput(rCh as RiveInput); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return;
        }
        el.MarkLocalProperty(NormalizeSetterProp(effectiveProp));
        if (HasDynRes(el)) { el.ClearResourceReference(effectiveProp); }
        if (propChildCnt == 1) {
            int childPc = propPc + 1;
            string childLocal = NodeLocalName(sid, childPc, memo);
            if (childLocal == "MultiBinding") {
                BindingEngine.BindMultiBinding(el, effectiveProp, BuildMultiBindingNode(sid, childPc, memo, ctx));
                return;
            }
            if (childLocal == "Binding") {
                BindElementFromSpec(el, effectiveProp, ParseBindingSpecFromElementNode(sid, childPc, memo, ctx), ctx);
                return;
            }
            DependencyObject valBox = BuildObjectNode(sid, childPc, memo, ctx, el);
            ApplyResolvedPropertyBox(el, effectiveProp, valBox, ctx);
            if (childLocal == "CompositeTransform3D") {
                BindPlasmaAttrIfExt(el, "Transform3D.RotationX", NodeAttr(sid, childPc, "RotationX", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.RotationY", NodeAttr(sid, childPc, "RotationY", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.RotationZ", NodeAttr(sid, childPc, "RotationZ", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.TranslateX", NodeAttr(sid, childPc, "TranslateX", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.TranslateY", NodeAttr(sid, childPc, "TranslateY", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.TranslateZ", NodeAttr(sid, childPc, "TranslateZ", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.ScaleX", NodeAttr(sid, childPc, "ScaleX", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.ScaleY", NodeAttr(sid, childPc, "ScaleY", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.ScaleZ", NodeAttr(sid, childPc, "ScaleZ", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.CenterX", NodeAttr(sid, childPc, "CenterX", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.CenterY", NodeAttr(sid, childPc, "CenterY", memo), ctx);
                BindPlasmaAttrIfExt(el, "Transform3D.CenterZ", NodeAttr(sid, childPc, "CenterZ", memo), ctx);
            } else if ((childLocal == "LinearGradientBrush" || childLocal == "RadialGradientBrush") &&
                       (propName == "Fill" || propName == "Stroke" || propName == "Background")) {
                BindGradientStopsIfExt(el, propName, sid, childPc, memo, ctx);
            } else if (childLocal == "SolidColorBrush" && IsBrushPropertyName(effectiveProp)) {
                string colAttr = NodeAttr(sid, childPc, "Color", memo);
                if (colAttr != null && XamlStr.LooksLikeMarkupExtension(colAttr)) {
                    string cKind = XamlStr.ExtractExtType(colAttr);
                    if (cKind == "Binding" || cKind == "TemplateBinding") {
                        BindElementFromSpec(el, propName + ".Color", ParseBindingSpec(colAttr, ctx), ctx);
                    }
                }
            } else if (childLocal == "ImageBrush" && (propName == "Fill" || propName == "Background")) {
                string srcAttr = NodeAttr(sid, childPc, "ImageSource", memo);
                if (srcAttr != null && XamlStr.LooksLikeMarkupExtension(srcAttr)) {
                    string sKind = XamlStr.ExtractExtType(srcAttr);
                    if (sKind == "Binding" || sKind == "TemplateBinding") {
                        BindElementFromSpec(el, propName + ".ImageSource", ParseBindingSpec(srcAttr, ctx), ctx);
                    }
                }
                int shProp = childPc + 1;
                int childEnd = Baml_NodeSubtreeEnd(sid, childPc);
                while (shProp < childEnd) {
                    if (XamlStr.EndsWith(NodeLocalName(sid, shProp, memo), ".Shader") && Baml_NodeChildCount(sid, shProp) > 0) {
                        int sh = shProp + 1;
                        if (NodeLocalName(sid, sh, memo) == "PlasmaBrush") {
                            string shName = NodeNameAttr(sid, sh, memo).Trim();
                            if (shName.Length > 0 && el._internalRootName.Length == 0) {
                                el._internalRootName = shName;
                                if (el.Name.Length == 0) { el.Name = shName; }
                            }
                            BindPlasmaAttrIfExt(el, propName + ".PlasmaSeed", NodeAttr(sid, sh, "Seed", memo), ctx);
                            BindPlasmaAttrIfExt(el, propName + ".PlasmaColor", NodeAttr(sid, sh, "Color", memo), ctx);
                            BindPlasmaAttrIfExt(el, propName + ".PlasmaTime", NodeAttr(sid, sh, "Time", memo), ctx);
                            BindPlasmaAttrIfExt(el, propName + ".PlasmaScaleX", NodeAttr(sid, sh, "ScaleX", memo), ctx);
                            BindPlasmaAttrIfExt(el, propName + ".PlasmaScaleY", NodeAttr(sid, sh, "ScaleY", memo), ctx);
                        }
                    }
                    shProp = Baml_NodeSubtreeEnd(sid, shProp);
                }
            }
            return;
        }
        string rawPropTxt = NodeText(sid, propPc, memo).Trim();
        if (rawPropTxt.Length > 0) {
            ApplyPropertyValueOrExt(el, effectiveProp, rawPropTxt, ctx);
        }
    }

    private static GridLength ResolveGridLength(string raw, XamlBuildContext ctx, UIElement scope) {
        if (raw == null || raw.Trim().Length == 0) { return GridLength.FromStar(1.0f); }
        string t = raw.Trim();
        if (XamlStr.LooksLikeMarkupExtension(t)) {
            DependencyObject box = ResolveMarkupValue(t, ctx, scope);
            if (box is GridLength) { return box as GridLength; }
            if (box is BoxedFloat) { return GridLength.FromPixel((box as BoxedFloat).Value); }
            t = DependencyObject.UnboxString(box, "1*");
        }
        return GridLength.Parse(t);
    }

    // ---- ResourceDictionaries & MergedDictionaries ----
    private static ResourceDictionary BuildResourceDictionaryNode(
        int sid, int rootPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var rd = new ResourceDictionary();
        ctx.PushScope(rd);
        PopulateResourceDictionaryFromChildren(sid, rootPc, memo, rd, ctx);
        ctx.PopScope(rd);
        return rd;
    }

    private static void PopulateResourceDictionaryFromChildren(
        int sid, int containerPc, XamlBamlMemo memo, ResourceDictionary rd, XamlBuildContext ctx) {
        if (sid <= 0 || rd == null) { return; }
        int ch = containerPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, containerPc);
        while (ch < endPc) {
            int chKind = (Baml_NodeHeader(sid, ch) % 2048) - 200;
            int nextCh = Baml_NodeSubtreeEnd(sid, ch);
            string chLocal = chKind == -1 ? "ResourceDictionary" : NodeLocalName(sid, ch, memo);
            if (chLocal == "ResourceDictionary.MergedDictionaries") {
                int mPc = ch + 1;
                while (mPc < nextCh) {
                    int mKind = (Baml_NodeHeader(sid, mPc) % 2048) - 200;
                    if (mKind == -1 || NodeLocalName(sid, mPc, memo) == "ResourceDictionary") {
                        string srcAttr = NodeAttr(sid, mPc, "Source", memo);
                        if (srcAttr != null && srcAttr.Trim().Length > 0) {
                            string resolvedUri = XamlStr.ResolveUri(ctx.BaseUri, srcAttr);
                            ResourceDictionary cachedSub = ctx.Scopes.Length <= 2 ? TryGetCachedExtDict(resolvedUri) : null;
                            if (cachedSub == null && ctx.Scopes.Length <= 2) {
                                cachedSub = TryGetCachedExtDict(srcAttr.Trim());
                            }
                            if (cachedSub != null) {
                                rd.Merge(cachedSub);
                            } else {
                                string text = Host_ReadTextAsset(resolvedUri);
                                if (text == null || text.Trim().Length == 0) {
                                    resolvedUri = srcAttr.Trim();
                                    text = Host_ReadTextAsset(resolvedUri);
                                }
                                if (text != null && text.Trim().Length > 0) {
                                    int subSid = Baml_CompileTransient(text);
                                    if (subSid > 0) {
                                        var subCtx = new XamlBuildContext(ctx.FallbackResources, resolvedUri);
                                        for (int s = 0; s < ctx.Scopes.Length; s += 1) {
                                            subCtx.PushScope(ctx.Scopes[s]);
                                        }
                                        ResourceDictionary subDict = BuildResourceDictionaryNode(subSid, 0, null, subCtx);
                                        int _rel = Baml_ReleaseStream(subSid);
                                        if (ctx.Scopes.Length <= 2 && subDict != null) {
                                            StoreCachedExtDict(resolvedUri, subDict);
                                        }
                                        rd.Merge(subDict);
                                    }
                                }
                            }
                        } else {
                            ResourceDictionary inlineDict = BuildResourceDictionaryNode(sid, mPc, memo, ctx);
                            rd.Merge(inlineDict);
                        }
                    }
                    mPc = Baml_NodeSubtreeEnd(sid, mPc);
                }
                ch = nextCh;
                continue;
            }
            if (chKind == -1 || chLocal == "ResourceDictionary") {
                ResourceDictionary subInline = BuildResourceDictionaryNode(sid, ch, memo, ctx);
                rd.Merge(subInline);
                ch = nextCh;
                continue;
            }
            string key = NormalizeResourceKey(NodeKeyAttr(sid, ch, memo));
            DependencyObject val = BuildObjectNode(sid, ch, memo, ctx, null);
            if (key.Length == 0) {
                if (val is Style) {
                    key = (val as Style).TargetType;
                } else if (val is DataTemplate) {
                    key = (val as DataTemplate).DataType;
                }
            }
            if (key.Length > 0 && val != null) {
                rd.SetBox(key, val);
            }
            ch = nextCh;
        }
    }

    // ---- Brushes & Transforms & Effects ----
    private static SolidColorBrush BuildSolidColorBrushNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string colAttr = NodeAttr(sid, pc, "Color", memo);
        string col = "#00000000";
        if (colAttr != null) {
            if (XamlStr.LooksLikeMarkupExtension(colAttr)) {
                string cKind = XamlStr.ExtractExtType(colAttr);
                if (cKind != "Binding" && cKind != "TemplateBinding") {
                    DependencyObject cBox = ResolveMarkupValue(colAttr, ctx, null);
                    col = DependencyObject.UnboxString(cBox, "#00000000");
                }
            } else {
                col = colAttr.Trim();
            }
        } else {
            string txt = NodeText(sid, pc, memo).Trim();
            col = txt.Length > 0 ? txt : "#FF000000";
        }
        var br = new SolidColorBrush(col);
        string opAttr = NodeAttr(sid, pc, "Opacity", memo);
        if (opAttr != null) {
            if (XamlStr.LooksLikeMarkupExtension(opAttr)) {
                br.Opacity = DependencyObject.UnboxFloat(ResolveMarkupValue(opAttr, ctx, null), 1.0f);
            } else {
                br.Opacity = ParseUtil.ParseFloat(opAttr, 1.0f);
            }
        }
        return br;
    }

    private static void BindGradientStopsRecursive(
        UIElement el, string propPrefix, int sid, int containerPc, XamlBamlMemo memo, int[] slotCounter, XamlBuildContext ctx) {
        int ch = containerPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, containerPc);
        while (ch < endPc) {
            string chLocal = NodeLocalName(sid, ch, memo);
            if (chLocal == "GradientStop") {
                int idx = slotCounter[0];
                slotCounter[0] = idx + 1;
                string cAttr = NodeAttr(sid, ch, "Color", memo);
                if (cAttr != null && XamlStr.LooksLikeMarkupExtension(cAttr)) {
                    string ck = XamlStr.ExtractExtType(cAttr);
                    if (ck == "Binding" || ck == "TemplateBinding") {
                        BindElementFromSpec(el, propPrefix + ".Stop" + idx + "Color", ParseBindingSpec(cAttr, ctx), ctx);
                    }
                }
                string oAttr = NodeAttr(sid, ch, "Offset", memo);
                if (oAttr != null && XamlStr.LooksLikeMarkupExtension(oAttr)) {
                    string ok = XamlStr.ExtractExtType(oAttr);
                    if (ok == "Binding" || ok == "TemplateBinding") {
                        BindElementFromSpec(el, propPrefix + ".Stop" + idx + "Offset", ParseBindingSpec(oAttr, ctx), ctx);
                    }
                }
            } else if (chLocal == "GradientStopCollection" || XamlStr.EndsWith(chLocal, ".GradientStops")) {
                BindGradientStopsRecursive(el, propPrefix, sid, ch, memo, slotCounter, ctx);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static void BindGradientStopsIfExt(
        UIElement el, string propPrefix, int sid, int brushPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        if (el == null || sid <= 0) { return; }
        var counter = new int[1];
        counter[0] = 0;
        BindGradientStopsRecursive(el, propPrefix, sid, brushPc, memo, counter, ctx);
        int ch = brushPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, brushPc);
        while (ch < endPc) {
            if (XamlStr.EndsWith(NodeLocalName(sid, ch, memo), ".RelativeTransform") && Baml_NodeChildCount(sid, ch) > 0) {
                int tr = ch + 1;
                if (NodeLocalName(sid, tr, memo) == "TranslateTransform") {
                    string xa = NodeAttr(sid, tr, "X", memo);
                    if (xa != null && XamlStr.LooksLikeMarkupExtension(xa)) {
                        string xk = XamlStr.ExtractExtType(xa);
                        if (xk == "Binding" || xk == "TemplateBinding") {
                            BindElementFromSpec(el, propPrefix + ".RelativeTransform.X", ParseBindingSpec(xa, ctx), ctx);
                        }
                    }
                    string ya = NodeAttr(sid, tr, "Y", memo);
                    if (ya != null && XamlStr.LooksLikeMarkupExtension(ya)) {
                        string yk = XamlStr.ExtractExtType(ya);
                        if (yk == "Binding" || yk == "TemplateBinding") {
                            BindElementFromSpec(el, propPrefix + ".RelativeTransform.Y", ParseBindingSpec(ya, ctx), ctx);
                        }
                    }
                }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static void ParseGradientStopsInto(
        GradientBrush gb, int sid, int nodePc, XamlBamlMemo memo, XamlBuildContext ctx) {
        int ch = nodePc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, nodePc);
        while (ch < endPc) {
            string chLocal = NodeLocalName(sid, ch, memo);
            if (chLocal == "GradientStop") {
                string cAttr = NodeAttr(sid, ch, "Color", memo);
                string oAttr = NodeAttr(sid, ch, "Offset", memo);
                string col = "#FF000000";
                if (cAttr != null) {
                    if (XamlStr.LooksLikeMarkupExtension(cAttr)) {
                        string ck = XamlStr.ExtractExtType(cAttr);
                        if (ck != "Binding" && ck != "TemplateBinding") {
                            col = DependencyObject.UnboxString(ResolveMarkupValue(cAttr, ctx, null), "#FF000000");
                        }
                    } else {
                        col = cAttr.Trim();
                    }
                }
                float off = 0.0f;
                if (oAttr != null) {
                    if (XamlStr.LooksLikeMarkupExtension(oAttr)) {
                        string ok = XamlStr.ExtractExtType(oAttr);
                        if (ok != "Binding" && ok != "TemplateBinding") {
                            off = DependencyObject.UnboxFloat(ResolveMarkupValue(oAttr, ctx, null), 0.0f);
                        }
                    } else {
                        off = ParseUtil.ParseFloat(oAttr, 0.0f);
                    }
                }
                gb.AddStop(col, off);
            } else if (chLocal == "GradientStopCollection" || XamlStr.EndsWith(chLocal, ".GradientStops")) {
                ParseGradientStopsInto(gb, sid, ch, memo, ctx);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static void ApplyCommonGradientAttrs(GradientBrush gb, int sid, int pc, XamlBamlMemo memo) {
        string op = NodeAttr(sid, pc, "Opacity", memo);
        if (op != null) { gb.Opacity = ParseUtil.ParseFloat(op, 1.0f); }
        string sm = NodeAttr(sid, pc, "SpreadMethod", memo);
        if (sm != null) {
            string sml = sm.Trim().ToLower();
            gb.SpreadMethod = sml == "reflect" ? 1 : (sml == "repeat" ? 2 : 0);
        }
        string mm = NodeAttr(sid, pc, "MappingMode", memo);
        if (mm != null) {
            gb.MappingMode = mm.Trim().ToLower() == "absolute" ? 1 : 0;
        }
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            if (XamlStr.EndsWith(NodeLocalName(sid, ch, memo), ".RelativeTransform") && Baml_NodeChildCount(sid, ch) > 0) {
                int tr = ch + 1;
                if (NodeLocalName(sid, tr, memo) == "TranslateTransform") {
                    string xa = NodeAttr(sid, tr, "X", memo);
                    if (xa != null && !XamlStr.LooksLikeMarkupExtension(xa)) {
                        gb.RelativeTranslateX = ParseUtil.ParseFloat(xa, 0.0f);
                    }
                    string ya = NodeAttr(sid, tr, "Y", memo);
                    if (ya != null && !XamlStr.LooksLikeMarkupExtension(ya)) {
                        gb.RelativeTranslateY = ParseUtil.ParseFloat(ya, 0.0f);
                    }
                }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static LinearGradientBrush BuildLinearGradientBrushNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        Point sp = new Point(0.0f, 0.0f);
        Point ep = new Point(1.0f, 1.0f);
        string spAttr = NodeAttr(sid, pc, "StartPoint", memo);
        if (spAttr != null) { sp = Point.Parse(spAttr); }
        string epAttr = NodeAttr(sid, pc, "EndPoint", memo);
        if (epAttr != null) { ep = Point.Parse(epAttr); }
        var lgb = new LinearGradientBrush(sp, ep);
        ApplyCommonGradientAttrs(lgb, sid, pc, memo);
        ParseGradientStopsInto(lgb, sid, pc, memo, ctx);
        return lgb;
    }

    private static RadialGradientBrush BuildRadialGradientBrushNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        Point ctr = new Point(0.5f, 0.5f);
        Point org = new Point(0.5f, 0.5f);
        string ctrAttr = NodeAttr(sid, pc, "Center", memo);
        if (ctrAttr != null) { ctr = Point.Parse(ctrAttr); }
        string orgAttr = NodeAttr(sid, pc, "GradientOrigin", memo);
        if (orgAttr != null) { org = Point.Parse(orgAttr); } else { org = ctr; }
        float rx = ParseUtil.ParseFloat(NodeAttr(sid, pc, "RadiusX", memo), 0.5f);
        float ry = ParseUtil.ParseFloat(NodeAttr(sid, pc, "RadiusY", memo), 0.5f);
        var rgb = new RadialGradientBrush(ctr.X, ctr.Y, org.X, org.Y, rx, ry);
        ApplyCommonGradientAttrs(rgb, sid, pc, memo);
        ParseGradientStopsInto(rgb, sid, pc, memo, ctx);
        return rgb;
    }

    private static VisualBrush BuildVisualBrushNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement contextHost) {
        var vb = new VisualBrush();
        string st = NodeAttr(sid, pc, "Stretch", memo);
        if (st != null) {
            string sl = st.Trim();
            if (sl == "None") { vb.Stretch = Stretch.None; }
            else if (sl == "Fill") { vb.Stretch = Stretch.Fill; }
            else if (sl == "UniformToFill") { vb.Stretch = Stretch.UniformToFill; }
            else { vb.Stretch = Stretch.Uniform; }
        }
        string tm = NodeAttr(sid, pc, "TileMode", memo);
        if (tm != null && tm.Trim().Length > 0) { vb.TileMode = tm.Trim(); }
        string vbx = NodeAttr(sid, pc, "Viewbox", memo);
        if (vbx != null) { vb.Viewbox = vbx; }
        string vp = NodeAttr(sid, pc, "Viewport", memo);
        if (vp != null) { vb.Viewport = vp; }
        string vpu = NodeAttr(sid, pc, "ViewportUnits", memo);
        if (vpu != null) { vb.ViewportUnits = vpu; }
        string ax = NodeAttr(sid, pc, "AlignmentX", memo);
        if (ax != null) { vb.AlignmentX = ax; }
        string ay = NodeAttr(sid, pc, "AlignmentY", memo);
        if (ay != null) { vb.AlignmentY = ay; }
        string op = NodeAttr(sid, pc, "Opacity", memo);
        if (op != null) { vb.Opacity = ParseUtil.ParseFloat(op, 1.0f); }
        string visAttr = NodeAttr(sid, pc, "Visual", memo);
        if (visAttr != null && XamlStr.LooksLikeMarkupExtension(visAttr)) {
            string vKind = XamlStr.ExtractExtType(visAttr);
            if (vKind == "Binding") {
                XamlParsedBinding pb = ParseBindingSpec(visAttr, ctx);
                if (pb.ElementName.Length > 0) {
                    vb.VisualElementName = pb.ElementName;
                    if (contextHost != null) { vb.ResolveVisual(contextHost); }
                }
            } else {
                DependencyObject resolved = ResolveMarkupValue(visAttr, ctx, contextHost);
                if (resolved is UIElement) { vb.Visual = resolved as UIElement; }
            }
        }
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            if (XamlStr.EndsWith(NodeLocalName(sid, ch, memo), ".Visual") && Baml_NodeChildCount(sid, ch) > 0) {
                UIElement childVis = BuildObjectNode(sid, ch + 1, memo, ctx, contextHost) as UIElement;
                if (childVis != null) { vb.Visual = childVis; }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        return vb;
    }

    private static Brush BuildImageBrushNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string src = NodeAttr(sid, pc, "ImageSource", memo);
        if (src == null) { src = ""; }
        string resolvedSrc = (src.Length > 0 && !XamlStr.LooksLikeMarkupExtension(src) && ctx != null && ctx.BaseUri.Length > 0)
            ? XamlStr.ResolveUri(ctx.BaseUri, src)
            : src;
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            if (XamlStr.EndsWith(NodeLocalName(sid, ch, memo), ".Shader") && Baml_NodeChildCount(sid, ch) > 0) {
                int sh = ch + 1;
                string shaderKind = NodeLocalName(sid, sh, memo);
                if (shaderKind == "PlasmaBrush") {
                    float sx = ParseUtil.ParseFloat(NodeAttr(sid, sh, "ScaleX", memo), 64.0f);
                    float sy = ParseUtil.ParseFloat(NodeAttr(sid, sh, "ScaleY", memo), 64.0f);
                    float tm = ParseUtil.ParseFloat(NodeAttr(sid, sh, "Time", memo), 0.0f);
                    string seedAttr = NodeAttr(sid, sh, "Seed", memo);
                    float seed = (seedAttr != null && !XamlStr.LooksLikeMarkupExtension(seedAttr))
                        ? ParseUtil.ParseFloat(seedAttr, 100.0f) : 100.0f;
                    string colAttr = NodeAttr(sid, sh, "Color", memo);
                    string col = "#FF01BCFF";
                    if (colAttr != null && colAttr.Length > 0 && !XamlStr.LooksLikeMarkupExtension(colAttr)) {
                        col = ParseUtil.FormatArgbHex(ParseUtil.ParseColor(colAttr));
                    }
                    float vw = 240.0f;
                    float vh = 160.0f;
                    string vpAttr = NodeAttr(sid, pc, "Viewport", memo);
                    if (vpAttr != null && vpAttr.Trim().Length > 0) {
                        string[] parts = vpAttr.Trim().Replace(",", " ").Split(" ");
                        var nums = new float[0];
                        for (int p = 0; p < parts.Length; p += 1) {
                            string pt = parts[p].Trim();
                            if (pt.Length > 0) { nums.Push(ParseUtil.ParseFloat(pt, 0.0f)); }
                        }
                        if (nums.Length >= 4) {
                            vw = nums[2];
                            vh = nums[3];
                        }
                    }
                    var pib = new ImageBrush("shader://plasma");
                    string pst = NodeAttr(sid, pc, "Stretch", memo);
                    if (pst != null) {
                        string sl = pst.Trim();
                        if (sl == "None") { pib.Stretch = Stretch.None; }
                        else if (sl == "Fill") { pib.Stretch = Stretch.Fill; }
                        else if (sl == "UniformToFill") { pib.Stretch = Stretch.UniformToFill; }
                        else { pib.Stretch = Stretch.Uniform; }
                    }
                    string ptm = NodeAttr(sid, pc, "TileMode", memo);
                    if (ptm != null && ptm.Trim().Length > 0) { pib.TileMode = ptm.Trim(); }
                    string pvb = NodeAttr(sid, pc, "Viewbox", memo);
                    if (pvb != null) { pib.Viewbox = pvb; }
                    if (vpAttr != null) { pib.Viewport = vpAttr; }
                    string pvpu = NodeAttr(sid, pc, "ViewportUnits", memo);
                    if (pvpu != null) { pib.ViewportUnits = pvpu; }
                    string pop = NodeAttr(sid, pc, "Opacity", memo);
                    if (pop != null) { pib.Opacity = ParseUtil.ParseFloat(pop, 1.0f); }
                    pib.EnablePlasmaShader(sx, sy, tm, seed, col, vw, vh);
                    return pib;
                }
                if (shaderKind == "ConicGradientBrush") {
                    var cg = new ConicGradientBrush();
                    ApplyCommonGradientAttrs(cg, sid, pc, memo);
                    ParseGradientStopsInto(cg, sid, sh, memo, ctx);
                    if (cg.StopCount() == 0) {
                        cg.AddStop("#FFFF0000", 0.0f);
                        cg.AddStop("#FFFFFF00", 0.25f);
                        cg.AddStop("#FFADFF2F", 0.5f);
                        cg.AddStop("#FF1E90FF", 0.75f);
                        cg.AddStop("#FF800080", 1.0f);
                    }
                    return cg;
                }
                if (shaderKind == "SaturationBrush") {
                    if (resolvedSrc.Length == 0) {
                        var fb = new LinearGradientBrush(0.0f, 0.0f, 1.0f, 1.0f);
                        fb.AddStop("#FF64748B", 0.0f);
                        fb.AddStop("#FF94A3B8", 0.5f);
                        fb.AddStop("#FFCBD5E1", 1.0f);
                        string sopFb = NodeAttr(sid, pc, "Opacity", memo);
                        if (sopFb != null) { fb.Opacity = ParseUtil.ParseFloat(sopFb, 1.0f); }
                        return fb;
                    }
                    float satFactor = ParseUtil.ParseFloat(NodeAttr(sid, sh, "Saturation", memo), 1.0f);
                    var sib = new ImageBrush("shader://saturation?sat=" + satFactor + "&src=" + resolvedSrc);
                    string sst = NodeAttr(sid, pc, "Stretch", memo);
                    if (sst != null) {
                        string sl = sst.Trim();
                        if (sl == "None") { sib.Stretch = Stretch.None; }
                        else if (sl == "Fill") { sib.Stretch = Stretch.Fill; }
                        else if (sl == "UniformToFill") { sib.Stretch = Stretch.UniformToFill; }
                        else { sib.Stretch = Stretch.Uniform; }
                    }
                    string stm = NodeAttr(sid, pc, "TileMode", memo);
                    if (stm != null && stm.Trim().Length > 0) { sib.TileMode = stm.Trim(); }
                    string svb = NodeAttr(sid, pc, "Viewbox", memo);
                    if (svb != null) { sib.Viewbox = svb; }
                    string svp = NodeAttr(sid, pc, "Viewport", memo);
                    if (svp != null) { sib.Viewport = svp; }
                    string svpu = NodeAttr(sid, pc, "ViewportUnits", memo);
                    if (svpu != null) { sib.ViewportUnits = svpu; }
                    string sop = NodeAttr(sid, pc, "Opacity", memo);
                    if (sop != null) { sib.Opacity = ParseUtil.ParseFloat(sop, 1.0f); }
                    return sib;
                }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        var ib = new ImageBrush(resolvedSrc);
        string st = NodeAttr(sid, pc, "Stretch", memo);
        if (st != null) {
            string sl = st.Trim();
            if (sl == "None") { ib.Stretch = Stretch.None; }
            else if (sl == "Fill") { ib.Stretch = Stretch.Fill; }
            else if (sl == "UniformToFill") { ib.Stretch = Stretch.UniformToFill; }
            else { ib.Stretch = Stretch.Uniform; }
        }
        string tmMode = NodeAttr(sid, pc, "TileMode", memo);
        if (tmMode != null && tmMode.Trim().Length > 0) { ib.TileMode = tmMode.Trim(); }
        string vb = NodeAttr(sid, pc, "Viewbox", memo);
        if (vb != null) { ib.Viewbox = vb; }
        string vp2 = NodeAttr(sid, pc, "Viewport", memo);
        if (vp2 != null) { ib.Viewport = vp2; }
        string vpu2 = NodeAttr(sid, pc, "ViewportUnits", memo);
        if (vpu2 != null) { ib.ViewportUnits = vpu2; }
        string op = NodeAttr(sid, pc, "Opacity", memo);
        if (op != null) { ib.Opacity = ParseUtil.ParseFloat(op, 1.0f); }
        return ib;
    }

    private static void AttachTransformExtraAttrs(
        Transform tr, int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        if (tr == null) { return; }
        int firstAttr = Baml_NodeFirstAttr(sid, pc);
        int attrCnt = Baml_NodeAttrCount(sid, pc);
        for (int i = 0; i < attrCnt; i += 1) {
            int aIdx = firstAttr + i;
            string aName = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 0), memo);
            if (aName.Contains(".")) {
                string aVal = StreamStr(sid, Baml_AttrStrId(sid, aIdx, 1), memo);
                DependencyObject valBox = XamlStr.LooksLikeMarkupExtension(aVal)
                    ? ResolveMarkupValue(aVal, ctx, null)
                    : CoerceLiteralForProperty(aName, aVal);
                tr.SetAttachedValue(aName, valBox);
                string stripped = XamlStr.StripPrefix(aName);
                if (stripped != aName) { tr.SetAttachedValue(stripped, valBox); }
            }
        }
    }

    private static Transform BuildTransformNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string tag = NodeLocalName(sid, pc, memo);
        Transform res = null;
        if (tag == "TranslateTransform") {
            res = new TranslateTransform(
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "X", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "Y", memo), 0.0f));
        } else if (tag == "ScaleTransform") {
            res = new ScaleTransform(
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "ScaleX", memo), 1.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "ScaleY", memo), 1.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterX", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterY", memo), 0.0f));
        } else if (tag == "RotateTransform") {
            res = new RotateTransform(
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "Angle", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterX", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterY", memo), 0.0f));
        } else if (tag == "SkewTransform") {
            res = new SkewTransform(
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "AngleX", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "AngleY", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterX", memo), 0.0f),
                ParseUtil.ParseFloat(NodeAttr(sid, pc, "CenterY", memo), 0.0f));
        } else {
            var tg = new TransformGroup();
            int ch = pc + 1;
            int endPc = Baml_NodeSubtreeEnd(sid, pc);
            while (ch < endPc) {
                Transform sub = BuildTransformNode(sid, ch, memo, ctx);
                if (sub != null) { tg.Add(sub); }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            res = tg;
        }
        AttachTransformExtraAttrs(res, sid, pc, memo, ctx);
        return res;
    }

    private static CompositeTransform3D BuildCompositeTransform3DNode(int sid, int pc, XamlBamlMemo memo) {
        var t3 = new CompositeTransform3D();
        if (Baml_NodeAttrCount(sid, pc) == 0) { return t3; }
        string rx = NodeAttr(sid, pc, "RotationX", memo);
        if (rx != null && !XamlStr.LooksLikeMarkupExtension(rx)) { t3.RotationX = ParseUtil.ParseFloat(rx, 0.0f); }
        string ry = NodeAttr(sid, pc, "RotationY", memo);
        if (ry != null && !XamlStr.LooksLikeMarkupExtension(ry)) { t3.RotationY = ParseUtil.ParseFloat(ry, 0.0f); }
        string rz = NodeAttr(sid, pc, "RotationZ", memo);
        if (rz != null && !XamlStr.LooksLikeMarkupExtension(rz)) { t3.RotationZ = ParseUtil.ParseFloat(rz, 0.0f); }
        string tx = NodeAttr(sid, pc, "TranslateX", memo);
        if (tx != null && !XamlStr.LooksLikeMarkupExtension(tx)) { t3.TranslateX = ParseUtil.ParseFloat(tx, 0.0f); }
        string ty = NodeAttr(sid, pc, "TranslateY", memo);
        if (ty != null && !XamlStr.LooksLikeMarkupExtension(ty)) { t3.TranslateY = ParseUtil.ParseFloat(ty, 0.0f); }
        string tz = NodeAttr(sid, pc, "TranslateZ", memo);
        if (tz != null && !XamlStr.LooksLikeMarkupExtension(tz)) { t3.TranslateZ = ParseUtil.ParseFloat(tz, 0.0f); }
        string sx = NodeAttr(sid, pc, "ScaleX", memo);
        if (sx != null && !XamlStr.LooksLikeMarkupExtension(sx)) { t3.ScaleX = ParseUtil.ParseFloat(sx, 1.0f); }
        string sy = NodeAttr(sid, pc, "ScaleY", memo);
        if (sy != null && !XamlStr.LooksLikeMarkupExtension(sy)) { t3.ScaleY = ParseUtil.ParseFloat(sy, 1.0f); }
        string sz = NodeAttr(sid, pc, "ScaleZ", memo);
        if (sz != null && !XamlStr.LooksLikeMarkupExtension(sz)) { t3.ScaleZ = ParseUtil.ParseFloat(sz, 1.0f); }
        string cx = NodeAttr(sid, pc, "CenterX", memo);
        if (cx != null && !XamlStr.LooksLikeMarkupExtension(cx)) { t3.CenterX = ParseUtil.ParseFloat(cx, 0.0f); }
        string cy = NodeAttr(sid, pc, "CenterY", memo);
        if (cy != null && !XamlStr.LooksLikeMarkupExtension(cy)) { t3.CenterY = ParseUtil.ParseFloat(cy, 0.0f); }
        string cz = NodeAttr(sid, pc, "CenterZ", memo);
        if (cz != null && !XamlStr.LooksLikeMarkupExtension(cz)) { t3.CenterZ = ParseUtil.ParseFloat(cz, 0.0f); }
        return t3;
    }

    private static PlaneProjection BuildPlaneProjectionNode(int sid, int pc, XamlBamlMemo memo) {
        var pp = new PlaneProjection();
        if (Baml_NodeAttrCount(sid, pc) == 0) { return pp; }
        string rx = NodeAttr(sid, pc, "RotationX", memo);
        if (rx != null && !XamlStr.LooksLikeMarkupExtension(rx)) { pp.RotationX = ParseUtil.ParseFloat(rx, 0.0f); }
        string ry = NodeAttr(sid, pc, "RotationY", memo);
        if (ry != null && !XamlStr.LooksLikeMarkupExtension(ry)) { pp.RotationY = ParseUtil.ParseFloat(ry, 0.0f); }
        string rz = NodeAttr(sid, pc, "RotationZ", memo);
        if (rz != null && !XamlStr.LooksLikeMarkupExtension(rz)) { pp.RotationZ = ParseUtil.ParseFloat(rz, 0.0f); }
        string lx = NodeAttr(sid, pc, "LocalOffsetX", memo);
        if (lx != null && !XamlStr.LooksLikeMarkupExtension(lx)) { pp.LocalOffsetX = ParseUtil.ParseFloat(lx, 0.0f); }
        string ly = NodeAttr(sid, pc, "LocalOffsetY", memo);
        if (ly != null && !XamlStr.LooksLikeMarkupExtension(ly)) { pp.LocalOffsetY = ParseUtil.ParseFloat(ly, 0.0f); }
        string lz = NodeAttr(sid, pc, "LocalOffsetZ", memo);
        if (lz != null && !XamlStr.LooksLikeMarkupExtension(lz)) { pp.LocalOffsetZ = ParseUtil.ParseFloat(lz, 0.0f); }
        string gx = NodeAttr(sid, pc, "GlobalOffsetX", memo);
        if (gx != null && !XamlStr.LooksLikeMarkupExtension(gx)) { pp.GlobalOffsetX = ParseUtil.ParseFloat(gx, 0.0f); }
        string gy = NodeAttr(sid, pc, "GlobalOffsetY", memo);
        if (gy != null && !XamlStr.LooksLikeMarkupExtension(gy)) { pp.GlobalOffsetY = ParseUtil.ParseFloat(gy, 0.0f); }
        string gz = NodeAttr(sid, pc, "GlobalOffsetZ", memo);
        if (gz != null && !XamlStr.LooksLikeMarkupExtension(gz)) { pp.GlobalOffsetZ = ParseUtil.ParseFloat(gz, 0.0f); }
        string cx = NodeAttr(sid, pc, "CenterOfRotationX", memo);
        if (cx != null && !XamlStr.LooksLikeMarkupExtension(cx)) { pp.CenterOfRotationX = ParseUtil.ParseFloat(cx, 0.5f); }
        string cy = NodeAttr(sid, pc, "CenterOfRotationY", memo);
        if (cy != null && !XamlStr.LooksLikeMarkupExtension(cy)) { pp.CenterOfRotationY = ParseUtil.ParseFloat(cy, 0.5f); }
        string cz = NodeAttr(sid, pc, "CenterOfRotationZ", memo);
        if (cz != null && !XamlStr.LooksLikeMarkupExtension(cz)) { pp.CenterOfRotationZ = ParseUtil.ParseFloat(cz, 0.0f); }
        return pp;
    }

    private static void ApplyOrBindEffectFloat(
        Effect eff, string targetProp, string rawAttr, float defaultVal, XamlBuildContext ctx, UIElement contextHost) {
        if (eff == null) { return; }
        if (rawAttr == null) {
            eff.SetPropertyValue(targetProp, DependencyObject.BoxFloat(defaultVal));
            return;
        }
        if (XamlStr.LooksLikeMarkupExtension(rawAttr)) {
            string kind = XamlStr.ExtractExtType(rawAttr);
            if (kind == "Binding" || kind == "TemplateBinding") {
                eff.SetPropertyValue(targetProp, DependencyObject.BoxFloat(defaultVal));
                BindingEngine.BindEffect(eff, contextHost, targetProp, ToBindingObject(ParseBindingSpec(rawAttr, ctx)));
            } else {
                float resolved = DependencyObject.UnboxFloat(ResolveMarkupValue(rawAttr, ctx, contextHost), defaultVal);
                eff.SetPropertyValue(targetProp, DependencyObject.BoxFloat(resolved));
            }
        } else {
            eff.SetPropertyValue(targetProp, DependencyObject.BoxFloat(ParseUtil.ParseFloat(rawAttr, defaultVal)));
        }
    }

    private static void ApplyOrBindEffectColor(
        Effect eff, string rawAttr, string defaultHex, XamlBuildContext ctx, UIElement contextHost) {
        if (eff == null) { return; }
        if (rawAttr == null) {
            eff.Color = defaultHex;
            return;
        }
        if (XamlStr.LooksLikeMarkupExtension(rawAttr)) {
            string kind = XamlStr.ExtractExtType(rawAttr);
            if (kind == "Binding" || kind == "TemplateBinding") {
                eff.Color = defaultHex;
                BindingEngine.BindEffect(eff, contextHost, "Color", ToBindingObject(ParseBindingSpec(rawAttr, ctx)));
            } else {
                eff.Color = DependencyObject.UnboxString(ResolveMarkupValue(rawAttr, ctx, contextHost), defaultHex);
            }
        } else {
            eff.Color = rawAttr.Trim();
        }
    }

    private static Effect BuildEffectNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement contextHost) {
        string tag = NodeLocalName(sid, pc, memo);
        if (tag == "BlurEffect") {
            var b = new BlurEffect();
            ApplyOrBindEffectFloat(b, "Radius", NodeAttr(sid, pc, "Radius", memo), 8.0f, ctx, contextHost);
            return b;
        }
        if (tag == "BackdropBlurEffect") {
            var bb = new BackdropBlurEffect(16.0f);
            ApplyOrBindEffectFloat(bb, "Radius", NodeAttr(sid, pc, "Radius", memo), 16.0f, ctx, contextHost);
            return bb;
        }
        if (tag == "DropShadowEffect") {
            var ds = new DropShadowEffect(5.0f, 5.0f, 315.0f, "#FF000000", 1.0f);
            ApplyOrBindEffectFloat(ds, "BlurRadius", NodeAttr(sid, pc, "BlurRadius", memo), 5.0f, ctx, contextHost);
            ApplyOrBindEffectFloat(ds, "ShadowDepth", NodeAttr(sid, pc, "ShadowDepth", memo), 5.0f, ctx, contextHost);
            ApplyOrBindEffectFloat(ds, "Direction", NodeAttr(sid, pc, "Direction", memo), 315.0f, ctx, contextHost);
            ApplyOrBindEffectFloat(ds, "Opacity", NodeAttr(sid, pc, "Opacity", memo), 1.0f, ctx, contextHost);
            ApplyOrBindEffectColor(ds, NodeAttr(sid, pc, "Color", memo), "#FF000000", ctx, contextHost);
            return ds;
        }
        if (tag == "TintEffect") {
            var te = new TintEffect("#FF2266FF", 0.5f);
            ApplyOrBindEffectColor(te, NodeAttr(sid, pc, "Color", memo), "#FF2266FF", ctx, contextHost);
            ApplyOrBindEffectFloat(te, "Opacity", NodeAttr(sid, pc, "Opacity", memo), 0.5f, ctx, contextHost);
            return te;
        }
        if (tag == "PixelateEffect") {
            var pe = new PixelateEffect(6.0f);
            string sz = NodeAttr(sid, pc, "Size", memo);
            if (sz == null) { sz = NodeAttr(sid, pc, "PixelSize", memo); }
            ApplyOrBindEffectFloat(pe, "Size", sz, 6.0f, ctx, contextHost);
            return pe;
        }
        if (tag == "ChromaticAberrationEffect") {
            var cae = new ChromaticAberrationEffect(3.0f);
            ApplyOrBindEffectFloat(cae, "Intensity", NodeAttr(sid, pc, "Intensity", memo), 3.0f, ctx, contextHost);
            return cae;
        }
        if (tag == "DirectionalBlurEffect") {
            var dbe = new DirectionalBlurEffect(8.0f, 0.0f);
            string ang = NodeAttr(sid, pc, "Angle", memo);
            if (ang == null) { ang = NodeAttr(sid, pc, "Direction", memo); }
            ApplyOrBindEffectFloat(dbe, "Radius", NodeAttr(sid, pc, "Radius", memo), 8.0f, ctx, contextHost);
            ApplyOrBindEffectFloat(dbe, "Angle", ang, 0.0f, ctx, contextHost);
            return dbe;
        }
        if (tag == "SaturationEffect") {
            var se = new SaturationEffect(1.0f);
            ApplyOrBindEffectFloat(se, "Factor", NodeAttr(sid, pc, "Factor", memo), 1.0f, ctx, contextHost);
            return se;
        }
        return null;
    }

    // ---- Styles, Setters, Triggers, Templates ----
    private static string NormalizeSetterProp(string rawProp) {
        string p = XamlStr.StripOuterParens(rawProp);
        int dot = XamlStr.FindFrom(p, ".", 0);
        if (dot > 0 && dot + 1 < p.Length) {
            string owner = p.Substring(0, dot);
            if (owner != "Grid" && owner != "Canvas" && owner != "DockPanel" &&
                owner != "ScrollViewer" && owner != "ToolTipService" &&
                owner != "DragDrop" && owner != "Custom" &&
                owner != "Element" && owner != "Transform3D" && owner != "Projection3D" &&
                owner != "RenderOptions" && owner != "TextOptions" &&
                owner != "VirtualizingStackPanel" && owner != "RiveControl" &&
                owner != "Storyboard" && owner != "Loc" &&
                owner != "Background" && owner != "Foreground" && owner != "BorderBrush" &&
                owner != "Fill" && owner != "Stroke" &&
                owner != "RenderTransform" && owner != "LayoutTransform" &&
                owner != "Effect" && owner != "Data" && owner != "OpacityMask" &&
                !owner.Contains(":")) {
                return p.Substring(dot + 1);
            }
        }
        return p;
    }

    private static Setter BuildSetterNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string prop = NormalizeSetterProp(NodeAttr(sid, pc, "Property", memo));
        if (prop.Length == 0) { return null; }
        if (XamlStr.StartsWith(prop, "DragDrop.")) { DragDrop.EnsureInstalled(); }
        if (prop == "ToolTip" || prop == "ToolTipService.ToolTip") { ToolTipService.EnsureInstalled(); }
        string targetName = NodeAttr(sid, pc, "TargetName", memo);
        if (targetName == null) { targetName = ""; }

        string valAttr = NodeAttr(sid, pc, "Value", memo);
        if (valAttr != null) {
            if (XamlStr.LooksLikeMarkupExtension(valAttr)) {
                string kind = XamlStr.ExtractExtType(valAttr);
                string body = XamlStr.ExtractExtBody(valAttr);
                if (kind == "DynamicResource") {
                    var s = new Setter();
                    s.Property = prop;
                    s.TargetName = targetName;
                    s.DynamicResourceKey = NormalizeResourceKey(body);
                    return s;
                }
                if (kind == "Binding" || kind == "TemplateBinding") {
                    XamlParsedBinding pb = ParseBindingSpec(valAttr, ctx);
                    Setter sb = Setter.FromBinding(
                        prop, pb.Path, pb.Converter, pb.ConverterKey, pb.ConverterParameter,
                        pb.StringFormat, pb.Mode, pb.ElementName, pb.RelativeSourceMode,
                        pb.AncestorType, targetName);
                    if (pb.HasFallback) { sb.SetBindingFallback(pb.FallbackBox); }
                    return sb;
                }
                DependencyObject box = ResolveMarkupValue(valAttr, ctx, null);
                if (box is BoxedString && IsBrushPropertyName(prop)) {
                    box = new SolidColorBrush((box as BoxedString).Value);
                }
                return Setter.FromBox(prop, box, targetName);
            }
            return Setter.FromBox(prop, CoerceLiteralForProperty(prop, valAttr), targetName);
        }

        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            if (NodeLocalName(sid, ch, memo) == "Setter.Value" && Baml_NodeChildCount(sid, ch) > 0) {
                DependencyObject valBox = BuildObjectNode(sid, ch + 1, memo, ctx, null);
                return Setter.FromBox(prop, valBox, targetName);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        return null;
    }

    private static TriggerBase BuildTriggerNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string tag = NodeLocalName(sid, pc, memo);
        TriggerBase trig = null;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);

        if (tag == "Trigger") {
            string prop = NormalizeSetterProp(NodeAttr(sid, pc, "Property", memo));
            string val = NodeAttr(sid, pc, "Value", memo);
            string srcName = NodeAttr(sid, pc, "SourceName", memo);
            DependencyObject valBox = val != null
                ? (XamlStr.LooksLikeMarkupExtension(val) ? ResolveMarkupValue(val, ctx, null) : DependencyObject.BoxString(val))
                : DependencyObject.BoxBool(true);
            var tr = new Trigger(prop, valBox);
            if (srcName != null) { tr.SourceName = srcName; }
            trig = tr;
        } else if (tag == "DataTrigger") {
            string bindAttr = NodeAttr(sid, pc, "Binding", memo);
            string val = NodeAttr(sid, pc, "Value", memo);
            DependencyObject valBox = val != null
                ? (XamlStr.LooksLikeMarkupExtension(val) ? ResolveMarkupValue(val, ctx, null) : DependencyObject.BoxString(val))
                : DependencyObject.BoxBool(true);
            var dt = new DataTrigger("", valBox);
            if (bindAttr != null && XamlStr.LooksLikeMarkupExtension(bindAttr)) {
                XamlParsedBinding pb = ParseBindingSpec(bindAttr, ctx);
                dt.BindingPath = pb.Path;
                dt.ElementName = pb.ElementName;
                dt.RelativeSourceMode = pb.RelativeSourceMode;
                dt.RelativeSourceAncestorType = pb.AncestorType;
            }
            int ch = pc + 1;
            while (ch < endPc) {
                if (NodeLocalName(sid, ch, memo) == "DataTrigger.Binding" && Baml_NodeChildCount(sid, ch) > 0) {
                    int bChild = ch + 1;
                    string bLocal = NodeLocalName(sid, bChild, memo);
                    if (bLocal == "MultiBinding") {
                        dt.SetMultiBinding(BuildMultiBindingNode(sid, bChild, memo, ctx));
                    } else if (bLocal == "Binding") {
                        dt.SetDynamicBinding(ParseBindingElementNode(sid, bChild, memo, ctx));
                    }
                }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            trig = dt;
        } else if (tag == "MultiTrigger" || tag == "MultiDataTrigger") {
            var mdt = new MultiDataTrigger();
            bool isPropertyMulti = tag == "MultiTrigger";
            int ch = pc + 1;
            while (ch < endPc) {
                if (XamlStr.EndsWith(NodeLocalName(sid, ch, memo), ".Conditions")) {
                    int cond = ch + 1;
                    int cEnd = Baml_NodeSubtreeEnd(sid, ch);
                    while (cond < cEnd) {
                        if (NodeLocalName(sid, cond, memo) == "Condition") {
                            string cv = NodeAttr(sid, cond, "Value", memo);
                            DependencyObject cvBox = cv != null
                                ? (XamlStr.LooksLikeMarkupExtension(cv) ? ResolveMarkupValue(cv, ctx, null) : DependencyObject.BoxString(cv))
                                : DependencyObject.BoxBool(true);
                            if (isPropertyMulti) {
                                string cp = NormalizeSetterProp(NodeAttr(sid, cond, "Property", memo));
                                string sn = NodeAttr(sid, cond, "SourceName", memo);
                                mdt.AddCondition(cp, cvBox, sn == null ? "" : sn, "Self", "");
                            } else {
                                string cb = NodeAttr(sid, cond, "Binding", memo);
                                if (cb != null && XamlStr.LooksLikeMarkupExtension(cb)) {
                                    XamlParsedBinding pb = ParseBindingSpec(cb, ctx);
                                    mdt.AddCondition(pb.Path, cvBox, pb.ElementName, pb.RelativeSourceMode, pb.AncestorType);
                                }
                            }
                        }
                        cond = Baml_NodeSubtreeEnd(sid, cond);
                    }
                }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            trig = mdt;
        } else if (tag == "EventTrigger") {
            string evName = NodeAttr(sid, pc, "RoutedEvent", memo);
            var et = new EventTrigger(evName == null ? "Loaded" : XamlStr.StripPrefix(evName));
            string sn = NodeAttr(sid, pc, "SourceName", memo);
            if (sn != null) { et.SourceName = sn; }
            int ch = pc + 1;
            while (ch < endPc) {
                string chLocal = NodeLocalName(sid, ch, memo);
                if (chLocal == "BeginStoryboard") {
                    AttachBeginStoryboardAction(sid, ch, memo, et, true, ctx);
                } else if (XamlStr.EndsWith(chLocal, ".Actions")) {
                    int a = ch + 1;
                    int aEnd = Baml_NodeSubtreeEnd(sid, ch);
                    while (a < aEnd) {
                        if (NodeLocalName(sid, a, memo) == "BeginStoryboard") {
                            AttachBeginStoryboardAction(sid, a, memo, et, true, ctx);
                        }
                        a = Baml_NodeSubtreeEnd(sid, a);
                    }
                }
                ch = Baml_NodeSubtreeEnd(sid, ch);
            }
            return et;
        }

        if (trig == null) { return null; }

        int sCh = pc + 1;
        while (sCh < endPc) {
            string sLocal = NodeLocalName(sid, sCh, memo);
            int sEnd = Baml_NodeSubtreeEnd(sid, sCh);
            if (sLocal == "Setter") {
                Setter s = BuildSetterNode(sid, sCh, memo, ctx);
                if (s != null) { trig.AddSetter(s); }
            } else if (XamlStr.EndsWith(sLocal, ".Setters")) {
                int k = sCh + 1;
                while (k < sEnd) {
                    Setter s = BuildSetterNode(sid, k, memo, ctx);
                    if (s != null) { trig.AddSetter(s); }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            } else if (XamlStr.EndsWith(sLocal, ".EnterActions")) {
                int k = sCh + 1;
                while (k < sEnd) {
                    if (NodeLocalName(sid, k, memo) == "BeginStoryboard") {
                        AttachBeginStoryboardAction(sid, k, memo, trig, true, ctx);
                    }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            } else if (XamlStr.EndsWith(sLocal, ".ExitActions")) {
                int k = sCh + 1;
                while (k < sEnd) {
                    if (NodeLocalName(sid, k, memo) == "BeginStoryboard") {
                        AttachBeginStoryboardAction(sid, k, memo, trig, false, ctx);
                    }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            }
            sCh = sEnd;
        }
        return trig;
    }

    private static void AttachBeginStoryboardAction(
        int sid, int beginPc, XamlBamlMemo memo, TriggerBase trig, bool isEnter, XamlBuildContext ctx) {
        string sbAttr = NodeAttr(sid, beginPc, "Storyboard", memo);
        if (sbAttr != null && XamlStr.LooksLikeMarkupExtension(sbAttr)) {
            string kind = XamlStr.ExtractExtType(sbAttr);
            string body = XamlStr.ExtractExtBody(sbAttr);
            if (kind == "StaticResource") {
                string sbKey = body.Trim();
                DependencyObject sbBox = ctx != null ? ctx.FindResourceBox(sbKey, null) : null;
                if (sbBox is Storyboard) {
                    if (isEnter) { trig.AddEnterAction(sbBox as Storyboard); }
                    else { trig.AddExitAction(sbBox as Storyboard); }
                    return;
                }
                if (isEnter) { trig.AddEnterActionKey(sbKey); }
                else { trig.AddExitActionKey(sbKey); }
                return;
            }
        }
        int ch = beginPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, beginPc);
        while (ch < endPc) {
            if (NodeLocalName(sid, ch, memo) == "Storyboard") {
                Storyboard sb = BuildStoryboardNode(sid, ch, memo, ctx);
                if (sb != null) {
                    if (isEnter) { trig.AddEnterAction(sb); }
                    else { trig.AddExitAction(sb); }
                }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static Style BuildStyleNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string tt = UnwrapTypeSpec(NodeAttr(sid, pc, "TargetType", memo));
        Style basedOn = null;
        string boAttr = NodeAttr(sid, pc, "BasedOn", memo);
        if (boAttr != null && XamlStr.LooksLikeMarkupExtension(boAttr)) {
            DependencyObject boBox = ResolveMarkupValue(boAttr, ctx, null);
            if (boBox is Style) { basedOn = boBox as Style; }
        }
        var st = new Style(tt, basedOn);
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        int pushedRes = 0;

        int ch = pc + 1;
        while (ch < endPc) {
            if (NodeLocalName(sid, ch, memo) == "Style.Resources") {
                ctx.PushScope(st.Resources);
                pushedRes += 1;
                PopulateResourceDictionaryFromChildren(sid, ch, memo, st.Resources, ctx);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }

        ch = pc + 1;
        while (ch < endPc) {
            string chLocal = NodeLocalName(sid, ch, memo);
            int chEnd = Baml_NodeSubtreeEnd(sid, ch);
            if (chLocal == "Setter") {
                Setter s = BuildSetterNode(sid, ch, memo, ctx);
                if (s != null) { st.AddSetter(s); }
            } else if (chLocal == "Style.Setters") {
                int k = ch + 1;
                while (k < chEnd) {
                    Setter s = BuildSetterNode(sid, k, memo, ctx);
                    if (s != null) { st.AddSetter(s); }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            } else if (chLocal == "Style.Triggers") {
                int k = ch + 1;
                while (k < chEnd) {
                    TriggerBase tr = BuildTriggerNode(sid, k, memo, ctx);
                    if (tr != null) { st.AddTrigger(tr); }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            } else if (chLocal == "StyleInteraction.Triggers") {
                int k = ch + 1;
                while (k < chEnd) {
                    BehaviorTriggerBase btr = BuildBehaviorTriggerNode(sid, k, memo, ctx, null);
                    if (btr != null) { st.AddBehaviorTrigger(btr); }
                    k = Baml_NodeSubtreeEnd(sid, k);
                }
            }
            ch = chEnd;
        }

        for (int p = 0; p < pushedRes; p += 1) {
            ctx.PopScope(st.Resources);
        }
        return st;
    }

    private static ResourceDictionary[] SnapshotScopes(XamlBuildContext ctx) {
        var snap = new ResourceDictionary[ctx.Scopes.Length];
        for (int i = 0; i < ctx.Scopes.Length; i += 1) {
            snap[i] = ctx.Scopes[i];
        }
        return snap;
    }

    internal static UIElement InstantiateTemplateStream(
        int tplStreamId, XamlBamlMemo tplMemo, XamlBuildContext baseCtx, UIElement templatedParent,
        object dataContext, ResourceDictionary templateRes,
        VisualStateGroup[] vsgList) {
        XamlBuildContext tplCtx = baseCtx.ForkForTemplate(templatedParent, templateRes);
        DependencyObject obj = BuildObjectNode(tplStreamId, 0, tplMemo, tplCtx, templatedParent);
        UIElement root = obj as UIElement;
        if (root != null) {
            if (templatedParent != null && root.TemplatedParent != templatedParent) {
                PropagateTemplatedParent(root, templatedParent);
            }
            if (dataContext != null) {
                root.DataContextBox = DependencyObject.BoxObject(dataContext);
            }
            if (vsgList != null && vsgList.Length > 0) {
                VisualStateManager.SetVisualStateGroups(root, vsgList);
            }
        }
        return root;
    }

    private static void PropagateTemplatedParent(UIElement root, UIElement tp) {
        if (root == null || tp == null) { return; }
        var q = new UIElement[0];
        q.Push(root);
        int idx = 0;
        while (idx < q.Length) {
            UIElement cur = q[idx];
            idx += 1;
            if (cur == null) { continue; }
            if (cur.TemplatedParent == null) { cur.SetTemplatedParentDirect(tp); }
            for (int i = 0; i < cur.ChildCount(); i += 1) {
                q.Push(cur.ChildAt(i));
            }
            if (cur is Popup && (cur as Popup).Child != null) {
                q.Push((cur as Popup).Child);
            }
            if (cur is ContentControl) {
                object c = (cur as ContentControl).Content;
                if (c is UIElement) { q.Push(c as UIElement); }
            }
        }
    }

    private static ControlTemplate BuildControlTemplateNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        string tt = UnwrapTypeSpec(NodeAttr(sid, pc, "TargetType", memo));
        var ct = new ControlTemplate();
        ct.TargetType = tt;

        int visualChildPc = -1;
        VisualStateGroup[] vsg = new VisualStateGroup[0];
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        int pushedRes = 0;

        int ch = pc + 1;
        while (ch < endPc) {
            if (NodeLocalName(sid, ch, memo) == "ControlTemplate.Resources") {
                ctx.PushScope(ct.Resources);
                pushedRes += 1;
                PopulateResourceDictionaryFromChildren(sid, ch, memo, ct.Resources, ctx);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }

        ch = pc + 1;
        while (ch < endPc) {
            int chFlags = (Baml_NodeHeader(sid, ch) / 2048) % 512;
            bool isProp = (chFlags % 2) != 0;
            string chLocal = isProp ? NodeLocalName(sid, ch, memo) : "";
            int chEnd = Baml_NodeSubtreeEnd(sid, ch);
            if (chLocal == "ControlTemplate.Resources") {
                ch = chEnd;
                continue;
            }
            if (chLocal == "ControlTemplate.Triggers") {
                int t = ch + 1;
                while (t < chEnd) {
                    TriggerBase tr = BuildTriggerNode(sid, t, memo, ctx);
                    if (tr != null) { ct.AddTrigger(tr); }
                    t = Baml_NodeSubtreeEnd(sid, t);
                }
                ch = chEnd;
                continue;
            }
            if (!isProp && visualChildPc < 0) {
                int chKind = (Baml_NodeHeader(sid, ch) % 2048) - 200;
                if (chKind > -100) {
                    visualChildPc = ch;
                }
            }
            ch = chEnd;
        }

        for (int p = 0; p < pushedRes; p += 1) {
            ctx.PopScope(ct.Resources);
        }

        if (visualChildPc >= 0) {
            int vCh = visualChildPc + 1;
            int vEnd = Baml_NodeSubtreeEnd(sid, visualChildPc);
            while (vCh < vEnd) {
                int vFlags = (Baml_NodeHeader(sid, vCh) / 2048) % 512;
                if ((vFlags % 2) != 0 && NodeLocalName(sid, vCh, memo) == "VisualStateManager.VisualStateGroups") {
                    vsg = BuildVisualStateGroupsList(sid, vCh, memo, ctx);
                    break;
                }
                vCh = Baml_NodeSubtreeEnd(sid, vCh);
            }
            ct._knownVsmState = vsg.Length > 0 ? 1 : 0;
            int tplStreamId = Baml_SliceSubtree(sid, visualChildPc);
            if (tplStreamId > 0) {
                var tplMemo = new XamlBamlMemo(tplStreamId);
                var capturedScopes = SnapshotScopes(ctx);
                var capturedBaseUri = ctx.BaseUri;
                var capturedFallback = ctx.FallbackResources;
                var capturedRes = ct.RawResourcesOrNull();
                var capturedVsg = vsg;
                ct.Factory = (Control owner) => {
                    var c = new XamlBuildContext(capturedFallback, capturedBaseUri);
                    c.Scopes = capturedScopes;
                    UIElement tpEl = owner;
                    object noDc = null;
                    return XamlReader.InstantiateTemplateStream(tplStreamId, tplMemo, c, tpEl, noDc, capturedRes, capturedVsg);
                };
            }
        }
        return ct;
    }

    private static DataTemplate BuildDataTemplateNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var dt = new DataTemplate();
        dt.DataType = UnwrapTypeSpec(NodeAttr(sid, pc, "DataType", memo));
        PopulateDataTemplateCommon(dt, sid, pc, memo, ctx);
        return dt;
    }

    private static HierarchicalDataTemplate BuildHierarchicalDataTemplateNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var hdt = new HierarchicalDataTemplate();
        hdt.DataType = UnwrapTypeSpec(NodeAttr(sid, pc, "DataType", memo));
        string isAttr = NodeAttr(sid, pc, "ItemsSource", memo);
        if (isAttr != null && XamlStr.LooksLikeMarkupExtension(isAttr)) {
            XamlParsedBinding isPb = ParseBindingSpec(isAttr, ctx);
            hdt.ItemsSourcePath = isPb.Path;
        }
        string itAttr = NodeAttr(sid, pc, "ItemTemplate", memo);
        if (itAttr != null && XamlStr.LooksLikeMarkupExtension(itAttr)) {
            string kind = XamlStr.ExtractExtType(itAttr);
            string body = XamlStr.ExtractExtBody(itAttr);
            if (kind == "StaticResource") {
                hdt.ItemTemplateKey = body.Trim();
                DependencyObject resolved = ctx.FindResourceBox(hdt.ItemTemplateKey, null);
                if (resolved is DataTemplate) { hdt.ItemTemplate = resolved as DataTemplate; }
            }
        }
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            if (NodeLocalName(sid, ch, memo) == "HierarchicalDataTemplate.ItemTemplate" && Baml_NodeChildCount(sid, ch) > 0) {
                DependencyObject subDt = BuildObjectNode(sid, ch + 1, memo, ctx, null);
                if (subDt is DataTemplate) { hdt.ItemTemplate = subDt as DataTemplate; }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        PopulateDataTemplateCommon(hdt, sid, pc, memo, ctx);
        return hdt;
    }

    private static void PopulateDataTemplateCommon(
        DataTemplate dt, int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        int visualChildPc = -1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        int pushedRes = 0;

        int ch = pc + 1;
        while (ch < endPc) {
            int chFlags = (Baml_NodeHeader(sid, ch) / 2048) % 512;
            if (((chFlags / 16) % 2) != 0) {
                ctx.PushScope(dt.Resources);
                pushedRes += 1;
                PopulateResourceDictionaryFromChildren(sid, ch, memo, dt.Resources, ctx);
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }

        ch = pc + 1;
        while (ch < endPc) {
            int chHdr = Baml_NodeHeader(sid, ch);
            int chKind = (chHdr % 2048) - 200;
            int chFlags = (chHdr / 2048) % 512;
            bool isProp = (chFlags % 2) != 0;
            int chEnd = Baml_NodeSubtreeEnd(sid, ch);
            if (isProp) {
                string chLocal = NodeLocalName(sid, ch, memo);
                if (XamlStr.EndsWith(chLocal, ".Resources") ||
                    XamlStr.EndsWith(chLocal, ".ItemTemplate")) {
                    ch = chEnd;
                    continue;
                }
                if (XamlStr.EndsWith(chLocal, ".Triggers")) {
                    int t = ch + 1;
                    while (t < chEnd) {
                        TriggerBase tr = BuildTriggerNode(sid, t, memo, ctx);
                        if (tr != null) { dt.AddTrigger(tr); }
                        t = Baml_NodeSubtreeEnd(sid, t);
                    }
                }
                ch = chEnd;
                continue;
            }
            if (visualChildPc < 0 && chKind > -100) {
                visualChildPc = ch;
            }
            ch = chEnd;
        }

        for (int p = 0; p < pushedRes; p += 1) {
            ctx.PopScope(dt.Resources);
        }

        if (visualChildPc >= 0) {
            int tplStreamId = Baml_SliceSubtree(sid, visualChildPc);
            if (tplStreamId > 0) {
                var tplMemo = new XamlBamlMemo(tplStreamId);
                var capturedScopes = SnapshotScopes(ctx);
                var capturedBaseUri = ctx.BaseUri;
                var capturedFallback = ctx.FallbackResources;
                var capturedRes = dt.RawResourcesOrNull();
                dt.Factory = (object dc) => {
                    var c = new XamlBuildContext(capturedFallback, capturedBaseUri);
                    c.Scopes = capturedScopes;
                    UIElement noTp = null;
                    VisualStateGroup[] noVsg = null;
                    return XamlReader.InstantiateTemplateStream(tplStreamId, tplMemo, c, noTp, dc, capturedRes, noVsg);
                };
            }
        }
    }

    private static ItemsPanelTemplate BuildItemsPanelTemplateNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        int panelPc = -1;
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            int chHdr = Baml_NodeHeader(sid, ch);
            int chKind = (chHdr % 2048) - 200;
            int chFlags = (chHdr / 2048) % 512;
            if ((chFlags % 2) == 0 && chKind > -100) {
                panelPc = ch;
                break;
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
        if (panelPc < 0) { return new ItemsPanelTemplate(); }
        int tplStreamId = Baml_SliceSubtree(sid, panelPc);
        if (tplStreamId <= 0) { return new ItemsPanelTemplate(); }
        var tplMemo = new XamlBamlMemo(tplStreamId);
        var capturedScopes = SnapshotScopes(ctx);
        var capturedBaseUri = ctx.BaseUri;
        var capturedFallback = ctx.FallbackResources;
        return new ItemsPanelTemplate(() => {
            var c = new XamlBuildContext(capturedFallback, capturedBaseUri);
            c.Scopes = capturedScopes;
            UIElement noTp = null;
            object noDc = null;
            ResourceDictionary noRes = null;
            VisualStateGroup[] noVsg = null;
            return XamlReader.InstantiateTemplateStream(tplStreamId, tplMemo, c, noTp, noDc, noRes, noVsg) as Panel;
        });
    }

    // ---- VisualStates & Storyboards ----
    private static EasingFunctionKind ParseEasingKind(int sid, int easePc, XamlBamlMemo memo, EasingFunctionKind fallback) {
        if (easePc < 0) { return fallback; }
        string t = NodeLocalName(sid, easePc, memo);
        if (t == "QuadraticEase") { return EasingFunctionKind.Quadratic; }
        if (t == "CubicEase" || t == "PowerEase") { return EasingFunctionKind.Cubic; }
        if (t == "QuarticEase") { return EasingFunctionKind.Quartic; }
        if (t == "QuinticEase") { return EasingFunctionKind.Quintic; }
        if (t == "SineEase") { return EasingFunctionKind.Sine; }
        if (t == "CircleEase") { return EasingFunctionKind.Circle; }
        if (t == "ExponentialEase") { return EasingFunctionKind.Exponential; }
        if (t == "BackEase") { return EasingFunctionKind.Back; }
        if (t == "BounceEase") { return EasingFunctionKind.Bounce; }
        if (t == "ElasticEase") { return EasingFunctionKind.Elastic; }
        return fallback;
    }

    private static EasingMode ParseEasingMode(int sid, int easePc, XamlBamlMemo memo, EasingMode fallback) {
        if (easePc < 0) { return fallback; }
        string m = NodeAttr(sid, easePc, "EasingMode", memo);
        if (m == "EaseIn") { return EasingMode.EaseIn; }
        if (m == "EaseInOut") { return EasingMode.EaseInOut; }
        if (m == "EaseOut") { return EasingMode.EaseOut; }
        return fallback;
    }

    private static float ParseEasingParam0(int sid, int easePc, XamlBamlMemo memo) {
        if (easePc < 0) { return 0.0f; }
        string t = NodeLocalName(sid, easePc, memo);
        string attrName = "";
        if (t == "BounceEase") { attrName = "Bounces"; }
        else if (t == "ElasticEase") { attrName = "Oscillations"; }
        else if (t == "BackEase") { attrName = "Amplitude"; }
        else if (t == "ExponentialEase") { attrName = "Exponent"; }
        if (attrName.Length == 0) { return 0.0f; }
        string v = NodeAttr(sid, easePc, attrName, memo);
        return v != null ? ParseUtil.ParseFloat(v, 0.0f) : 0.0f;
    }

    private static float ParseEasingParam1(int sid, int easePc, XamlBamlMemo memo) {
        if (easePc < 0) { return 0.0f; }
        string t = NodeLocalName(sid, easePc, memo);
        string attrName = "";
        if (t == "BounceEase") { attrName = "Bounciness"; }
        else if (t == "ElasticEase") { attrName = "Springiness"; }
        if (attrName.Length == 0) { return 0.0f; }
        string v = NodeAttr(sid, easePc, attrName, memo);
        return v != null ? ParseUtil.ParseFloat(v, 0.0f) : 0.0f;
    }

    private static int ParseEasingParamMask(int sid, int easePc, XamlBamlMemo memo) {
        if (easePc < 0) { return 0; }
        string t = NodeLocalName(sid, easePc, memo);
        int mask = 0;
        if (t == "BounceEase") {
            if (NodeAttr(sid, easePc, "Bounces", memo) != null) { mask = mask + 1; }
            if (NodeAttr(sid, easePc, "Bounciness", memo) != null) { mask = mask + 2; }
        } else if (t == "ElasticEase") {
            if (NodeAttr(sid, easePc, "Oscillations", memo) != null) { mask = mask + 1; }
            if (NodeAttr(sid, easePc, "Springiness", memo) != null) { mask = mask + 2; }
        } else if (t == "BackEase") {
            if (NodeAttr(sid, easePc, "Amplitude", memo) != null) { mask = mask + 1; }
        } else if (t == "ExponentialEase") {
            if (NodeAttr(sid, easePc, "Exponent", memo) != null) { mask = mask + 1; }
        }
        return mask;
    }

    private static VisualStateGroup[] BuildVisualStateGroupsList(
        int sid, int vsgContainerPc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var groups = new VisualStateGroup[0];
        int gPc = vsgContainerPc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, vsgContainerPc);
        while (gPc < endPc) {
            int gEnd = Baml_NodeSubtreeEnd(sid, gPc);
            if (NodeLocalName(sid, gPc, memo) != "VisualStateGroup") {
                gPc = gEnd;
                continue;
            }
            var vsg = new VisualStateGroup();
            string gName = NodeNameAttr(sid, gPc, memo);
            if (gName.Length > 0) { vsg.Name = gName; }
            int ch = gPc + 1;
            while (ch < gEnd) {
                string chLocal = NodeLocalName(sid, ch, memo);
                int chEnd = Baml_NodeSubtreeEnd(sid, ch);
                if (chLocal == "VisualState") {
                    var vs = new VisualState(NodeNameAttr(sid, ch, memo));
                    int sc = ch + 1;
                    while (sc < chEnd) {
                        if (NodeLocalName(sid, sc, memo) == "Storyboard") {
                            vs.Storyboard = BuildStoryboardNode(sid, sc, memo, ctx);
                        }
                        sc = Baml_NodeSubtreeEnd(sid, sc);
                    }
                    vsg.AddState(vs);
                } else if (chLocal == "VisualStateGroup.Transitions") {
                    int tPc = ch + 1;
                    while (tPc < chEnd) {
                        int tEnd = Baml_NodeSubtreeEnd(sid, tPc);
                        if (NodeLocalName(sid, tPc, memo) == "VisualTransition") {
                            var vt = new VisualTransition();
                            string fr = NodeAttr(sid, tPc, "From", memo);
                            string to = NodeAttr(sid, tPc, "To", memo);
                            string dur = NodeAttr(sid, tPc, "GeneratedDuration", memo);
                            if (fr != null) { vt.From = fr; }
                            if (to != null) { vt.To = to; }
                            if (dur != null) { vt.GeneratedDurationSec = XamlStr.ParseDurationSec(dur, 0.0f); }
                            int tch = tPc + 1;
                            while (tch < tEnd) {
                                string tLocal = NodeLocalName(sid, tch, memo);
                                if (tLocal == "Storyboard") {
                                    vt.Storyboard = BuildStoryboardNode(sid, tch, memo, ctx);
                                } else if (tLocal == "VisualTransition.GeneratedEasingFunction" && Baml_NodeChildCount(sid, tch) > 0) {
                                    int easePc = tch + 1;
                                    vt.EasingKind = ParseEasingKind(sid, easePc, memo, EasingFunctionKind.Linear);
                                    vt.EasingMode = ParseEasingMode(sid, easePc, memo, EasingMode.EaseOut);
                                    int vtMask = ParseEasingParamMask(sid, easePc, memo);
                                    if (vtMask != 0) {
                                        vt.SetEasingParams(ParseEasingParam0(sid, easePc, memo), ParseEasingParam1(sid, easePc, memo), vtMask);
                                    }
                                }
                                tch = Baml_NodeSubtreeEnd(sid, tch);
                            }
                            vsg.AddTransition(vt);
                        }
                        tPc = tEnd;
                    }
                }
                ch = chEnd;
            }
            groups.Push(vsg);
            gPc = gEnd;
        }
        return groups;
    }

    private static Storyboard BuildStoryboardNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        var sb = new Storyboard();
        string tn = NodeAttr(sid, pc, "Storyboard.TargetName", memo);
        if (tn != null) { sb.TargetName = tn; }
        string sr = NodeAttr(sid, pc, "SpeedRatio", memo);
        if (sr != null) { sb.SpeedRatio = ParseUtil.ParseFloat(sr, 1.0f); }
        string sbBt = NodeAttr(sid, pc, "BeginTime", memo);
        if (sbBt != null) { sb.BeginTimeSec = XamlStr.ParseDurationSec(sbBt, 0.0f); }
        string sbDur = NodeAttr(sid, pc, "Duration", memo);
        if (sbDur != null) { sb.ExplicitDurationSec = XamlStr.ParseDurationSec(sbDur, 0.0f); }
        string rb = NodeAttr(sid, pc, "RepeatBehavior", memo);
        if (rb != null && rb.Trim().ToLower() == "forever") { sb.RepeatForever = true; }

        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            int chEnd = Baml_NodeSubtreeEnd(sid, ch);
            string tag = NodeLocalName(sid, ch, memo);
            string animTn = NodeAttr(sid, ch, "Storyboard.TargetName", memo);
            if (animTn == null) { animTn = sb.TargetName; }
            string animTp = XamlStr.NormalizeAnimTargetProp(NodeAttr(sid, ch, "Storyboard.TargetProperty", memo));

            if (tag == "DoubleAnimation") {
                var da = new DoubleAnimation();
                da.TargetName = animTn;
                da.TargetProperty = animTp.Length > 0 ? animTp : "Opacity";
                string fAttr = NodeAttr(sid, ch, "From", memo);
                if (fAttr != null) { da.FromFloat = ParseUtil.ParseFloat(fAttr, 0.0f); da.HasFrom = true; }
                string tAttr = NodeAttr(sid, ch, "To", memo);
                if (tAttr != null) { da.ToFloat = ParseUtil.ParseFloat(tAttr, 1.0f); da.HasTo = true; }
                else { da.HasTo = false; }
                da.DurationSec = XamlStr.ParseDurationSec(NodeAttr(sid, ch, "Duration", memo), 0.25f);
                da.DelaySec = XamlStr.ParseDurationSec(NodeAttr(sid, ch, "BeginTime", memo), 0.0f);
                da.AutoReverse = ParseUtil.ParseBool(NodeAttr(sid, ch, "AutoReverse", memo), false);
                da.RepeatCount = XamlStr.ParseRepeatCount(NodeAttr(sid, ch, "RepeatBehavior", memo));
                int e = ch + 1;
                while (e < chEnd) {
                    if (XamlStr.EndsWith(NodeLocalName(sid, e, memo), ".EasingFunction") && Baml_NodeChildCount(sid, e) > 0) {
                        int easePc = e + 1;
                        da.EasingKind = ParseEasingKind(sid, easePc, memo, da.EasingKind);
                        da.EasingMode = ParseEasingMode(sid, easePc, memo, da.EasingMode);
                        da.EaseParam0 = ParseEasingParam0(sid, easePc, memo);
                        da.EaseParam1 = ParseEasingParam1(sid, easePc, memo);
                        da.EaseParamMask = ParseEasingParamMask(sid, easePc, memo);
                    }
                    e = Baml_NodeSubtreeEnd(sid, e);
                }
                sb.Add(da);
            } else if (tag == "ColorAnimation") {
                var ca = new ColorAnimation();
                ca.TargetName = animTn;
                ca.TargetProperty = animTp;
                string fAttr = NodeAttr(sid, ch, "From", memo);
                if (fAttr != null) {
                    ca.HasFrom = true;
                    ca.FromColor = XamlStr.LooksLikeMarkupExtension(fAttr)
                        ? DependencyObject.UnboxString(ResolveMarkupValue(fAttr, ctx, null), "#00000000")
                        : fAttr.Trim();
                }
                string tAttr = NodeAttr(sid, ch, "To", memo);
                if (tAttr != null) {
                    ca.ToColor = XamlStr.LooksLikeMarkupExtension(tAttr)
                        ? DependencyObject.UnboxString(ResolveMarkupValue(tAttr, ctx, null), "#FFFFFFFF")
                        : tAttr.Trim();
                }
                ca.DurationSec = XamlStr.ParseDurationSec(NodeAttr(sid, ch, "Duration", memo), 0.25f);
                ca.DelaySec = XamlStr.ParseDurationSec(NodeAttr(sid, ch, "BeginTime", memo), 0.0f);
                ca.AutoReverse = ParseUtil.ParseBool(NodeAttr(sid, ch, "AutoReverse", memo), false);
                ca.RepeatCount = XamlStr.ParseRepeatCount(NodeAttr(sid, ch, "RepeatBehavior", memo));
                sb.Add(ca);
            } else if (tag == "DoubleAnimationUsingKeyFrames") {
                var dakf = new DoubleAnimationUsingKeyFrames();
                dakf.TargetName = animTn;
                dakf.TargetProperty = animTp.Length > 0 ? animTp : "Opacity";
                dakf.DelaySec = XamlStr.ParseDurationSec(NodeAttr(sid, ch, "BeginTime", memo), 0.0f);
                dakf.AutoReverse = ParseUtil.ParseBool(NodeAttr(sid, ch, "AutoReverse", memo), false);
                dakf.RepeatCount = XamlStr.ParseRepeatCount(NodeAttr(sid, ch, "RepeatBehavior", memo));
                int kf = ch + 1;
                while (kf < chEnd) {
                    int kfEnd = Baml_NodeSubtreeEnd(sid, kf);
                    string kfLocal = NodeLocalName(sid, kf, memo);
                    float kt = XamlStr.ParseKeyTimeSec(NodeAttr(sid, kf, "KeyTime", memo));
                    string valAttr = NodeAttr(sid, kf, "Value", memo);
                    float kv = 0.0f;
                    Binding valBind = null;
                    if (valAttr != null) {
                        if (XamlStr.LooksLikeMarkupExtension(valAttr)) {
                            string vKind = XamlStr.ExtractExtType(valAttr);
                            if (vKind == "Binding" || vKind == "TemplateBinding") {
                                valBind = ToBindingObject(ParseBindingSpec(valAttr, ctx));
                            } else {
                                kv = DependencyObject.UnboxFloat(ResolveMarkupValue(valAttr, ctx, null), 0.0f);
                            }
                        } else {
                            kv = ParseUtil.ParseFloat(valAttr, 0.0f);
                        }
                    }
                    EasingFunctionKind ek = EasingFunctionKind.Linear;
                    EasingMode em = EasingMode.EaseOut;
                    float kfP0 = 0.0f;
                    float kfP1 = 0.0f;
                    int kfMask = 0;
                    int e = kf + 1;
                    while (e < kfEnd) {
                        if (XamlStr.EndsWith(NodeLocalName(sid, e, memo), ".EasingFunction") && Baml_NodeChildCount(sid, e) > 0) {
                            int easePc = e + 1;
                            ek = ParseEasingKind(sid, easePc, memo, ek);
                            em = ParseEasingMode(sid, easePc, memo, em);
                            kfP0 = ParseEasingParam0(sid, easePc, memo);
                            kfP1 = ParseEasingParam1(sid, easePc, memo);
                            kfMask = ParseEasingParamMask(sid, easePc, memo);
                        }
                        e = Baml_NodeSubtreeEnd(sid, e);
                    }
                    if (kfLocal == "SplineDoubleKeyFrame") {
                        ek = EasingFunctionKind.Spline;
                        string ksAttr = NodeAttr(sid, kf, "KeySpline", memo);
                        if (ksAttr != null && ksAttr.Trim().Length > 0) {
                            string[] ksParts = ksAttr.Trim().Replace(",", " ").Split(" ");
                            var ksNums = new float[0];
                            for (int sp = 0; sp < ksParts.Length; sp += 1) {
                                string spt = ksParts[sp].Trim();
                                if (spt.Length > 0) { ksNums.Push(ParseUtil.ParseFloat(spt, 0.0f)); }
                            }
                            if (ksNums.Length >= 4) {
                                float qx1 = (float)((int)(Math.Clampf(ksNums[0], 0.0f, 1.0f) * 4000.0f + 0.5f));
                                float qy1 = (float)((int)(Math.Clampf(ksNums[1], 0.0f, 1.0f) * 4000.0f + 0.5f));
                                float qx2 = (float)((int)(Math.Clampf(ksNums[2], 0.0f, 1.0f) * 4000.0f + 0.5f));
                                float qy2 = (float)((int)(Math.Clampf(ksNums[3], 0.0f, 1.0f) * 4000.0f + 0.5f));
                                kfP0 = qx1 * 4096.0f + qy1;
                                kfP1 = qx2 * 4096.0f + qy2;
                                kfMask = 16;
                            }
                        }
                    }
                    var edkf = new EasingDoubleKeyFrame(kv, kt, ek, em);
                    edkf.IsDiscrete = (kfLocal == "DiscreteDoubleKeyFrame");
                    edkf.EaseParam0 = kfP0;
                    edkf.EaseParam1 = kfP1;
                    edkf.EaseParamMask = kfMask;
                    if (valBind != null) { edkf.ValueBinding = valBind; }
                    dakf.AddKeyFrame(edkf);
                    kf = kfEnd;
                }
                sb.Add(dakf);
            } else if (tag == "ColorAnimationUsingKeyFrames") {
                string prevCol = "";
                float prevTime = 0.0f;
                int kfCount = Baml_NodeChildCount(sid, ch);
                int kfIdx = 0;
                int kf = ch + 1;
                while (kf < chEnd) {
                    int kfEnd = Baml_NodeSubtreeEnd(sid, kf);
                    float kt = XamlStr.ParseKeyTimeSec(NodeAttr(sid, kf, "KeyTime", memo));
                    string valAttr = NodeAttr(sid, kf, "Value", memo);
                    string col = valAttr == null ? "#FF000000" : (XamlStr.LooksLikeMarkupExtension(valAttr)
                        ? DependencyObject.UnboxString(ResolveMarkupValue(valAttr, ctx, null), "#FF000000")
                        : valAttr.Trim());
                    if (kfIdx == 0 && kt <= 0.0005f) {
                        if (kfCount == 1) {
                            var caZero = new ColorAnimation();
                            caZero.TargetName = animTn;
                            caZero.TargetProperty = animTp;
                            caZero.DelaySec = 0.0f;
                            caZero.DurationSec = 0.0f;
                            caZero.ToColor = col;
                            sb.Add(caZero);
                            break;
                        }
                        prevCol = col;
                        prevTime = kt;
                        kfIdx += 1;
                        kf = kfEnd;
                        continue;
                    }
                    var caSeg = new ColorAnimation();
                    caSeg.TargetName = animTn;
                    caSeg.TargetProperty = animTp;
                    caSeg.DelaySec = prevTime;
                    caSeg.DurationSec = Math.Maxf(0.001f, kt - prevTime);
                    caSeg.ToColor = col;
                    if (prevCol.Length > 0) { caSeg.FromColor = prevCol; caSeg.HasFrom = true; }
                    sb.Add(caSeg);
                    prevCol = col;
                    prevTime = kt;
                    kfIdx += 1;
                    kf = kfEnd;
                }
            } else if (tag == "ObjectAnimationUsingKeyFrames" || tag == "BooleanAnimationUsingKeyFrames") {
                int kf = ch + 1;
                while (kf < chEnd) {
                    int kfEnd = Baml_NodeSubtreeEnd(sid, kf);
                    string kfLocal = NodeLocalName(sid, kf, memo);
                    if (kfLocal == "DiscreteObjectKeyFrame" || kfLocal == "DiscreteBooleanKeyFrame") {
                        float kt = XamlStr.ParseKeyTimeSec(NodeAttr(sid, kf, "KeyTime", memo));
                        string vAttr = NodeAttr(sid, kf, "Value", memo);
                        DependencyObject vBox = null;
                        if (vAttr != null) {
                            vBox = XamlStr.LooksLikeMarkupExtension(vAttr)
                                ? ResolveMarkupValue(vAttr, ctx, null)
                                : CoerceLiteralForProperty(animTp, vAttr);
                        } else if (Baml_NodeChildCount(sid, kf) > 0) {
                            vBox = BuildObjectNode(sid, kf + 1, memo, ctx, null);
                        }
                        sb.AddDiscreteKeyFrame(animTn, animTp, kt, vBox);
                    }
                    kf = kfEnd;
                }
            } else if (tag == "StaticResource") {
                string rk = NodeAttr(sid, ch, "ResourceKey", memo);
                if (rk != null) {
                    DependencyObject resBox = ctx != null ? ctx.FindResourceBox(rk.Trim()) : null;
                    if (resBox is Storyboard) {
                        sb.MergeFrom(resBox as Storyboard);
                    }
                }
            }
            ch = chEnd;
        }
        return sb;
    }

    // ---- Behaviors & Interaction Triggers ----
    private static BehaviorTriggerBase BuildBehaviorTriggerNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement host) {
        string tag = NodeLocalName(sid, pc, memo);
        if (tag == "StyleTriggerCollection") {
            int sub = pc + 1;
            int subEnd = Baml_NodeSubtreeEnd(sid, pc);
            if (sub < subEnd) {
                return BuildBehaviorTriggerNode(sid, sub, memo, ctx, host);
            }
            return null;
        }
        BehaviorTriggerBase trig = null;

        if (tag == "EventTrigger") {
            var bet = new BehaviorEventTrigger(NodeAttr(sid, pc, "EventName", memo));
            string sn = NodeAttr(sid, pc, "SourceName", memo);
            if (sn != null) { bet.SourceName = sn; }
            string so = NodeAttr(sid, pc, "SourceObject", memo);
            if (so != null && XamlStr.LooksLikeMarkupExtension(so)) {
                string kind = XamlStr.ExtractExtType(so);
                if (kind == "Binding") {
                    XamlParsedBinding pb = ParseBindingSpec(so, ctx);
                    if (pb.ElementName.Length > 0) { bet.SourceName = pb.ElementName; }
                }
            }
            trig = bet;
        } else if (tag == "DataTrigger") {
            var bdt = new BehaviorDataTrigger();
            string bindAttr = NodeAttr(sid, pc, "Binding", memo);
            if (bindAttr != null && XamlStr.LooksLikeMarkupExtension(bindAttr)) {
                XamlParsedBinding pb = ParseBindingSpec(bindAttr, ctx);
                bdt.BindingPath = pb.Path;
                bdt.ElementName = pb.ElementName;
                bdt.RelativeSourceMode = pb.RelativeSourceMode;
                bdt.RelativeSourceAncestorType = pb.AncestorType;
            }
            string cmp = NodeAttr(sid, pc, "Comparison", memo);
            if (cmp != null) { bdt.Comparison = cmp; }
            string v = NodeAttr(sid, pc, "Value", memo);
            if (v != null) {
                if (XamlStr.LooksLikeMarkupExtension(v)) {
                    string vKind = XamlStr.ExtractExtType(v);
                    if (vKind == "Binding" || vKind == "TemplateBinding") {
                        bdt.ValueBinding = ToBindingObject(ParseBindingSpec(v, ctx));
                    } else {
                        bdt.SetValueBox(ResolveMarkupValue(v, ctx, host));
                    }
                } else {
                    bdt.SetValueBox(DependencyObject.BoxString(v));
                }
            }
            trig = bdt;
        } else if (tag == "PropertyChangedTrigger") {
            var pct = new PropertyChangedTrigger();
            string bindAttr = NodeAttr(sid, pc, "Binding", memo);
            if (bindAttr != null && XamlStr.LooksLikeMarkupExtension(bindAttr)) {
                pct.Binding = ToBindingObject(ParseBindingSpec(bindAttr, ctx));
            }
            trig = pct;
        } else if (tag == "KeyTrigger") {
            var kt = new KeyTrigger();
            string keyAttr = NodeAttr(sid, pc, "Key", memo);
            if (keyAttr != null) { kt.Key = EnumConvert.ParseKeyCode(keyAttr); }
            string modAttr = NodeAttr(sid, pc, "Modifiers", memo);
            if (modAttr != null) { kt.Modifiers = KeyModifiers.Parse(modAttr); }
            trig = kt;
        } else if (tag == "StoryboardCompletedTrigger") {
            var sct = new StoryboardCompletedTrigger();
            string sbAttr = NodeAttr(sid, pc, "Storyboard", memo);
            if (sbAttr != null && XamlStr.LooksLikeMarkupExtension(sbAttr)) {
                DependencyObject sbBox = ResolveMarkupValue(sbAttr, ctx, host);
                if (sbBox is Storyboard) { sct.Storyboard = sbBox as Storyboard; }
            }
            trig = sct;
        }

        if (trig == null) { return null; }
        int actPc = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (actPc < endPc) {
            int actEnd = Baml_NodeSubtreeEnd(sid, actPc);
            string actLocal = NodeLocalName(sid, actPc, memo);
            if (actLocal == "DataTrigger.Value" && trig is BehaviorDataTrigger) {
                if (Baml_NodeChildCount(sid, actPc) > 0) {
                    int valChild = actPc + 1;
                    if (NodeLocalName(sid, valChild, memo) == "Binding") {
                        (trig as BehaviorDataTrigger).ValueBinding = ParseBindingElementNode(sid, valChild, memo, ctx);
                    } else {
                        (trig as BehaviorDataTrigger).SetValueBox(BuildObjectNode(sid, valChild, memo, ctx, host));
                    }
                } else {
                    string dvTxt = NodeText(sid, actPc, memo).Trim();
                    if (dvTxt.Length > 0) {
                        (trig as BehaviorDataTrigger).SetValueBox(DependencyObject.BoxString(dvTxt));
                    }
                }
                actPc = actEnd;
                continue;
            }
            if (actLocal == "Interaction.Behaviors" || XamlStr.EndsWith(actLocal, ".Behaviors")) {
                int b = actPc + 1;
                while (b < actEnd) {
                    if (NodeLocalName(sid, b, memo) == "ConditionBehavior") {
                        AddConditionsFromBehaviorNode(sid, b, memo, trig, ctx, host);
                    }
                    b = Baml_NodeSubtreeEnd(sid, b);
                }
                actPc = actEnd;
                continue;
            }
            TriggerAction act = BuildTriggerActionNode(sid, actPc, memo, ctx, host);
            if (act != null) { trig.AddAction(act); }
            actPc = actEnd;
        }
        return trig;
    }

    private static void AddConditionsFromBehaviorNode(
        int sid, int pc, XamlBamlMemo memo, BehaviorTriggerBase trig, XamlBuildContext ctx, UIElement host) {
        if (trig == null) { return; }
        int ch = pc + 1;
        int endPc = Baml_NodeSubtreeEnd(sid, pc);
        while (ch < endPc) {
            string chLocal = NodeLocalName(sid, ch, memo);
            if (chLocal == "ConditionalExpression" || XamlStr.EndsWith(chLocal, ".Condition")) {
                int exprPc = chLocal == "ConditionalExpression"
                    ? ch
                    : (Baml_NodeChildCount(sid, ch) > 0 ? (ch + 1) : -1);
                if (exprPc >= 0) {
                    int ccPc = exprPc + 1;
                    int exprEnd = Baml_NodeSubtreeEnd(sid, exprPc);
                    while (ccPc < exprEnd) {
                        if (NodeLocalName(sid, ccPc, memo) == "ComparisonCondition") {
                            string leftAttr = NodeAttr(sid, ccPc, "LeftOperand", memo);
                            string opAttr = NodeAttr(sid, ccPc, "Operator", memo);
                            string rightAttr = NodeAttr(sid, ccPc, "RightOperand", memo);
                            string path = leftAttr == null ? "" : leftAttr;
                            string elemName = "";
                            if (leftAttr != null && XamlStr.LooksLikeMarkupExtension(leftAttr)) {
                                XamlParsedBinding spec = ParseBindingSpec(leftAttr, ctx);
                                path = spec.Path;
                                elemName = spec.ElementName;
                            }
                            DependencyObject rBox = rightAttr != null
                                ? (XamlStr.LooksLikeMarkupExtension(rightAttr) ? ResolveMarkupValue(rightAttr, ctx, host) : DependencyObject.BoxString(rightAttr))
                                : null;
                            trig.AddCondition(new ComparisonCondition(path, opAttr == null ? "Equal" : opAttr, rBox, elemName));
                        }
                        ccPc = Baml_NodeSubtreeEnd(sid, ccPc);
                    }
                }
            }
            ch = Baml_NodeSubtreeEnd(sid, ch);
        }
    }

    private static void ApplyActionTargetAttrs(
        TriggerAction act, int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx) {
        if (act == null) { return; }
        string tn = NodeAttr(sid, pc, "TargetName", memo);
        if (tn != null) { act.TargetName = tn; }
        string toAttr = NodeAttr(sid, pc, "TargetObject", memo);
        if (toAttr != null && XamlStr.LooksLikeMarkupExtension(toAttr)) {
            string kind = XamlStr.ExtractExtType(toAttr);
            if (kind == "Binding" || kind == "TemplateBinding") {
                XamlParsedBinding pb = ParseBindingSpec(toAttr, ctx);
                string effPath = pb.Path.Length > 0 ? pb.Path : ".";
                act.SetTargetObjectBinding(effPath, pb.RelativeSourceMode, pb.AncestorType, pb.ElementName);
            }
        }
    }

    private static TriggerAction BuildTriggerActionNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement host) {
        string tag = NodeLocalName(sid, pc, memo);
        if (tag == "ChangePropertyAction") {
            var act = new ChangePropertyAction();
            string pn = NodeAttr(sid, pc, "PropertyName", memo);
            if (pn != null) { act.PropertyName = XamlStr.StripOuterParens(pn); }
            ApplyActionTargetAttrs(act, sid, pc, memo, ctx);
            string an = NodeNameAttr(sid, pc, memo);
            if (an.Length > 0) { act.ActionName = an; }
            string valAttr = NodeAttr(sid, pc, "Value", memo);
            if (valAttr != null) {
                if (XamlStr.LooksLikeMarkupExtension(valAttr)) {
                    string kind = XamlStr.ExtractExtType(valAttr);
                    if (kind == "Binding" || kind == "TemplateBinding") {
                        act.ValueBinding = ToBindingObject(ParseBindingSpec(valAttr, ctx));
                    } else {
                        act.SetValueBox(ResolveMarkupValue(valAttr, ctx, host));
                    }
                } else {
                    act.SetValueBox(DependencyObject.BoxString(valAttr));
                }
            }
            return act;
        }
        if (tag == "ControlStoryboardAction") {
            var csa = new ControlStoryboardAction();
            string sbAttr = NodeAttr(sid, pc, "Storyboard", memo);
            if (sbAttr != null && XamlStr.LooksLikeMarkupExtension(sbAttr)) {
                DependencyObject sbBox = ResolveMarkupValue(sbAttr, ctx, host);
                if (sbBox is Storyboard) { csa.Storyboard = sbBox as Storyboard; }
            }
            string opt = NodeAttr(sid, pc, "ControlStoryboardOption", memo);
            if (opt != null) { csa.ControlStoryboardOption = opt; }
            return csa;
        }
        if (tag == "InvokeCommandAction") {
            var ica = new InvokeCommandAction();
            ApplyActionTargetAttrs(ica, sid, pc, memo, ctx);
            string cmdAttr = NodeAttr(sid, pc, "Command", memo);
            if (cmdAttr != null && XamlStr.LooksLikeMarkupExtension(cmdAttr)) {
                XamlParsedBinding cpb = ParseBindingSpec(cmdAttr, ctx);
                ica.CommandPath = cpb.Path;
            }
            string cpAttr = NodeAttr(sid, pc, "CommandParameter", memo);
            if (cpAttr != null) {
                if (XamlStr.LooksLikeMarkupExtension(cpAttr)) {
                    string cpKind = XamlStr.ExtractExtType(cpAttr);
                    if (cpKind == "Binding" || cpKind == "TemplateBinding") {
                        XamlParsedBinding ppb = ParseBindingSpec(cpAttr, ctx);
                        ica.CommandParameterPath = ppb.Path.Length > 0 ? ppb.Path : ".";
                        ica.CommandParameterElementName = ppb.ElementName;
                        ica.CommandParameterRelativeMode = ppb.RelativeSourceMode;
                        ica.CommandParameterAncestorType = ppb.AncestorType;
                    } else {
                        ica.SetCommandParameterBox(ResolveMarkupValue(cpAttr, ctx, host));
                    }
                } else {
                    ica.SetCommandParameter(cpAttr);
                }
            }
            string pea = NodeAttr(sid, pc, "PassEventArgsToCommand", memo);
            if (pea != null) { ica.PassEventArgsToCommand = ParseUtil.ParseBool(pea, false); }
            return ica;
        }
        if (tag == "PlaySoundAction") {
            var psa = new PlaySoundAction();
            string srcAttr = NodeAttr(sid, pc, "Source", memo);
            if (srcAttr != null) { psa.Source = srcAttr; }
            string volAttr = NodeAttr(sid, pc, "Volume", memo);
            if (volAttr != null) { psa.Volume = ParseUtil.ParseFloat(volAttr, 1.0f); }
            return psa;
        }
        if (tag == "RemoveElementAction") {
            var rea = new RemoveElementAction();
            ApplyActionTargetAttrs(rea, sid, pc, memo, ctx);
            return rea;
        }
        if (tag == "GoToStateAction") {
            var gts = new GoToStateAction();
            string sn = NodeAttr(sid, pc, "StateName", memo);
            if (sn != null) { gts.StateName = sn; }
            ApplyActionTargetAttrs(gts, sid, pc, memo, ctx);
            string ut = NodeAttr(sid, pc, "UseTransitions", memo);
            if (ut != null) { gts.UseTransitions = ParseUtil.ParseBool(ut, true); }
            return gts;
        }
        if (tag == "SetFocusAction") {
            var sfa = new SetFocusAction();
            ApplyActionTargetAttrs(sfa, sid, pc, memo, ctx);
            return sfa;
        }
        return null;
    }

    private static BehaviorBase BuildBehaviorNode(
        int sid, int pc, XamlBamlMemo memo, XamlBuildContext ctx, UIElement host) {
        string tag = NodeLocalName(sid, pc, memo);
        if (tag == "MouseDragElementBehavior") {
            var mdb = new MouseDragElementBehavior();
            string c = NodeAttr(sid, pc, "ConstrainToParentBounds", memo);
            if (c != null) { mdb.ConstrainToParentBounds = ParseUtil.ParseBool(c, false); }
            return mdb;
        }
        if (tag == "TranslateZoomRotateBehavior") {
            var tzb = new TranslateZoomRotateBehavior();
            string sg = NodeAttr(sid, pc, "SupportedGestures", memo);
            if (sg != null) { tzb.SupportedGestures = sg; }
            return tzb;
        }
        if (tag == "BackgroundEffectBehavior") {
            var beb = new BackgroundEffectBehavior();
            if (Baml_NodeChildCount(sid, pc) > 0) {
                DependencyObject effBox = BuildObjectNode(sid, pc + 1, memo, ctx, host);
                if (effBox is Effect) { beb.Effect = effBox as Effect; }
            }
            return beb;
        }
        return null;
    }
}
