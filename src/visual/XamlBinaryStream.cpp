#include "aero/visual/XamlBinaryStream.hpp"

#include "aero/core/StringUtils.hpp"
#include "aero/drawing/Geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace aero {

namespace {

[[nodiscard]] constexpr bool IsXmlSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] constexpr std::string_view TrimXmlView(std::string_view sv) noexcept {
    std::size_t b = 0u;
    std::size_t e = sv.size();
    while (b < e && IsXmlSpace(sv[b])) {
        ++b;
    }
    while (e > b && IsXmlSpace(sv[e - 1u])) {
        --e;
    }
    return sv.substr(b, e - b);
}

[[nodiscard]] constexpr std::string_view StripPrefixView(
    std::string_view sv,
    bool& outHasPrefix) noexcept {
    const std::size_t colon = sv.rfind(':');
    if (colon != std::string_view::npos && colon + 1u < sv.size()) {
        outHasPrefix = true;
        return sv.substr(colon + 1u);
    }
    outHasPrefix = false;
    return sv;
}

[[nodiscard]] constexpr std::string_view StripFirstPrefixView(std::string_view sv) noexcept {
    const std::size_t colon = sv.find(':');
    if (colon != std::string_view::npos && colon + 1u < sv.size()) {
        return sv.substr(colon + 1u);
    }
    return sv;
}

[[nodiscard]] std::string_view StripOuterParensView(std::string_view prop) noexcept {
    std::string_view s = TrimXmlView(prop);
    if (s.size() >= 2u && s.front() == '(' && s.back() == ')') {
        const std::string_view inner = s.substr(1u, s.size() - 2u);
        if (inner.find(')') == std::string_view::npos) {
            s = TrimXmlView(inner);
        }
    }
    if (str::StartsWith(s, "aero:")) s.remove_prefix(5u);
    else if (str::StartsWith(s, "noesis:")) s.remove_prefix(7u);
    else if (str::StartsWith(s, "b:")) s.remove_prefix(2u);
    else if (str::StartsWith(s, "local:")) s.remove_prefix(6u);

    if (str::StartsWith(s, "UIElement.")) return s.substr(10u);
    if (str::StartsWith(s, "FrameworkElement.")) return s.substr(17u);
    if (str::StartsWith(s, "Control.")) return s.substr(8u);
    if (str::StartsWith(s, "Panel.")) return s.substr(6u);
    return s;
}

[[nodiscard]] std::uint32_t FloatToBits(float f) noexcept {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    return bits;
}

[[nodiscard]] std::uint32_t IntToBits(std::int32_t iv) noexcept {
    return static_cast<std::uint32_t>(iv);
}

[[nodiscard]] std::uint64_t HashBytesFnv1a64(const void* data, std::size_t len) noexcept {
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::uint64_t h = 14695981039346656037ULL;
    for (std::size_t i = 0u; i < len; ++i) {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

[[nodiscard]] std::uint32_t ComputeBamlChecksum32(const AeroBamlModule& m) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](const void* ptr, std::size_t bytes) {
        const auto* p = static_cast<const std::uint8_t*>(ptr);
        for (std::size_t i = 0u; i < bytes; ++i) {
            h ^= static_cast<std::uint64_t>(p[i]);
            h *= 1099511628211ULL;
        }
    };
    if (!m.Nodes().empty()) mix(m.Nodes().data(), m.Nodes().size() * sizeof(BamlNodeRecord));
    if (!m.Attrs().empty()) mix(m.Attrs().data(), m.Attrs().size() * sizeof(BamlAttrRecord));
    if (!m.Float4s().empty()) mix(m.Float4s().data(), m.Float4s().size() * sizeof(BamlFloat4));
    if (!m.Bindings().empty()) mix(m.Bindings().data(), m.Bindings().size() * sizeof(BamlBindingRecord));
    if (!m.StringOffsets().empty()) mix(m.StringOffsets().data(), m.StringOffsets().size() * sizeof(std::uint32_t));
    if (!m.StringArena().empty()) mix(m.StringArena().data(), m.StringArena().size());
    return static_cast<std::uint32_t>((h >> 32u) ^ (h & 0xFFFFFFFFULL));
}

// Fast open-addressed string interner referencing AeroBamlModule::stringArena directly
// so zero per-string std::string heap allocations occur during streaming compilation.
class BamlStringInterner final {
public:
    explicit BamlStringInterner(AeroBamlModule& mod, std::size_t reserveStrings = 128u)
        : mod_(mod) {
        mod_.stringOffsets.clear();
        mod_.stringArena.clear();
        mod_.stringOffsets.reserve(reserveStrings + 1u);
        mod_.stringOffsets.push_back(0u);
        mod_.stringOffsets.push_back(0u); // ID 0 == ""
        std::size_t cap = 256u;
        while (cap < reserveStrings * 2u) {
            cap <<= 1u;
        }
        buckets_.assign(cap, 0u);
    }

    [[nodiscard]] std::uint32_t Intern(std::string_view sv) {
        if (sv.empty()) {
            return 0u;
        }
        if ((count_ + 1u) * 10u >= buckets_.size() * 7u) {
            Rehash(buckets_.size() * 2u);
        }
        const std::uint64_t hash = HashBytesFnv1a64(sv.data(), sv.size());
        const std::size_t mask = buckets_.size() - 1u;
        std::size_t slot = static_cast<std::size_t>(hash) & mask;
        while (buckets_[slot] != 0u) {
            const std::uint32_t existingId = buckets_[slot];
            if (OwnedStr(existingId) == sv) {
                return existingId;
            }
            slot = (slot + 1u) & mask;
        }
        const auto newId = static_cast<std::uint32_t>(mod_.stringOffsets.size() - 1u);
        mod_.stringArena.insert(mod_.stringArena.end(), sv.data(), sv.data() + sv.size());
        mod_.stringOffsets.push_back(static_cast<std::uint32_t>(mod_.stringArena.size()));
        buckets_[slot] = newId;
        ++count_;
        if (sv == "x:Key") mod_.strIdXKey = newId;
        else if (sv == "Key") mod_.strIdKey = newId;
        else if (sv == "x:Name") mod_.strIdXName = newId;
        else if (sv == "Name") mod_.strIdName = newId;
        return newId;
    }

    [[nodiscard]] std::uint32_t LookupExisting(std::string_view sv) const noexcept {
        if (sv.empty() || buckets_.empty()) {
            return 0u;
        }
        const std::uint64_t hash = HashBytesFnv1a64(sv.data(), sv.size());
        const std::size_t mask = buckets_.size() - 1u;
        std::size_t slot = static_cast<std::size_t>(hash) & mask;
        while (buckets_[slot] != 0u) {
            const std::uint32_t id = buckets_[slot];
            if (OwnedStr(id) == sv) {
                return id;
            }
            slot = (slot + 1u) & mask;
        }
        return 0u;
    }

private:
    [[nodiscard]] std::string_view OwnedStr(std::uint32_t strId) const noexcept {
        if (strId == 0u || strId + 1u >= mod_.stringOffsets.size()) {
            return {};
        }
        const std::uint32_t beg = mod_.stringOffsets[strId];
        const std::uint32_t end = mod_.stringOffsets[strId + 1u];
        if (end <= beg || end > mod_.stringArena.size()) {
            return {};
        }
        return std::string_view(mod_.stringArena.data() + beg, end - beg);
    }

    void Rehash(std::size_t newCap) {
        buckets_.assign(newCap, 0u);
        const std::size_t mask = newCap - 1u;
        const std::uint32_t total = mod_.stringOffsets.empty()
            ? 0u
            : static_cast<std::uint32_t>(mod_.stringOffsets.size() - 1u);
        for (std::uint32_t id = 1u; id < total; ++id) {
            const std::string_view sv = OwnedStr(id);
            const std::uint64_t hash = HashBytesFnv1a64(sv.data(), sv.size());
            std::size_t slot = static_cast<std::size_t>(hash) & mask;
            while (buckets_[slot] != 0u) {
                slot = (slot + 1u) & mask;
            }
            buckets_[slot] = id;
        }
    }

    AeroBamlModule& mod_;
    std::vector<std::uint32_t> buckets_;
    std::size_t count_ = 0u;
};

void DecodeXmlEntitiesInto(std::string_view raw, std::string& out) {
    out.clear();
    const std::size_t firstAmp = raw.find('&');
    if (firstAmp == std::string_view::npos) {
        out.assign(raw.data(), raw.size());
        return;
    }
    out.reserve(raw.size());
    std::size_t pos = 0u;
    while (pos < raw.size()) {
        const std::size_t amp = raw.find('&', pos);
        if (amp == std::string_view::npos) {
            out.append(raw.data() + pos, raw.size() - pos);
            break;
        }
        out.append(raw.data() + pos, amp - pos);
        const std::size_t semi = raw.find(';', amp + 1u);
        if (semi != std::string_view::npos && semi > amp + 1u && semi - amp <= 12u) {
            const std::string_view ent = raw.substr(amp + 1u, semi - (amp + 1u));
            if (ent == "lt") { out.push_back('<'); pos = semi + 1u; continue; }
            if (ent == "gt") { out.push_back('>'); pos = semi + 1u; continue; }
            if (ent == "quot") { out.push_back('"'); pos = semi + 1u; continue; }
            if (ent == "apos") { out.push_back('\''); pos = semi + 1u; continue; }
            if (ent == "amp") { out.push_back('&'); pos = semi + 1u; continue; }
            if (ent.size() > 1u && ent[0] == '#') {
                std::uint32_t cp = 0u;
                bool valid = true;
                if (ent.size() > 2u && (ent[1] == 'x' || ent[1] == 'X')) {
                    for (std::size_t k = 2u; k < ent.size(); ++k) {
                        const char hc = ent[k];
                        std::uint32_t d = 16u;
                        if (hc >= '0' && hc <= '9') d = static_cast<std::uint32_t>(hc - '0');
                        else if (hc >= 'a' && hc <= 'f') d = static_cast<std::uint32_t>(10 + (hc - 'a'));
                        else if (hc >= 'A' && hc <= 'F') d = static_cast<std::uint32_t>(10 + (hc - 'A'));
                        if (d >= 16u) { valid = false; break; }
                        cp = cp * 16u + d;
                        if (cp > 0x10FFFFu) { valid = false; break; }
                    }
                } else {
                    for (std::size_t k = 1u; k < ent.size(); ++k) {
                        const char dc = ent[k];
                        if (dc < '0' || dc > '9') { valid = false; break; }
                        cp = cp * 10u + static_cast<std::uint32_t>(dc - '0');
                        if (cp > 0x10FFFFu) { valid = false; break; }
                    }
                }
                if (valid && cp > 0u && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                    str::AppendUtf8CodePoint(out, cp);
                    pos = semi + 1u;
                    continue;
                }
            }
        }
        out.push_back('&');
        pos = amp + 1u;
    }
}

// Exact tag classification matching XamlReader._uiTagKindMap & _nonVisTagKindMap.
[[nodiscard]] std::int16_t ClassifyXamlTagKind(std::string_view localName, std::string_view rawName) noexcept {
    if (localName.empty() || rawName.find('.') != std::string_view::npos) {
        return kBamlTagKind_Unknown;
    }
    // UI tags (1..90)
    switch (localName[0]) {
        case 'A':
            if (localName == "AlternationConverter") return -31;
            break;
        case 'B':
            if (localName == "Border") return 12;
            if (localName == "Button") return 31;
            if (localName == "BoxShadow") return 14;
            if (localName == "BitmapImage") return -13;
            if (localName == "Boolean") return -19;
            if (localName == "BlurEffect") return -26;
            if (localName == "BackdropBlurEffect") return -26;
            if (localName == "BoolToVisibilityConverter" || localName == "BooleanToVisibilityConverter") return -27;
            break;
        case 'C':
            if (localName == "Canvas") return 10;
            if (localName == "ContentControl") return 18;
            if (localName == "ContentPresenter") return 19;
            if (localName == "CheckBox") return 34;
            if (localName == "ComboBox") return 50;
            if (localName == "ComboBoxItem") return 51;
            if (localName == "ContextMenu") return 58;
            if (localName == "CustomDrawElement") return 75;
            if (localName == "ControlTemplate") return -3;
            if (localName == "Color") return -16;
            if (localName == "CornerRadius") return -22;
            if (localName == "CompositeTransform3D") return -24;
            if (localName == "ChromaticAberrationEffect") return -26;
            break;
        case 'D':
            if (localName == "DockPanel") return 6;
            if (localName == "Decorator") return 13;
            if (localName == "DataTemplate") return -5;
            if (localName == "Double") return -17;
            if (localName == "DropShadowEffect") return -26;
            if (localName == "DirectionalBlurEffect") return -26;
            break;
        case 'E':
            if (localName == "Expander") return 23;
            if (localName == "Ellipse") return 69;
            break;
        case 'F':
            if (localName == "FontFamily") return -18;
            break;
        case 'G':
            if (localName == "Grid") return 1;
            if (localName == "GroupBox") return 22;
            if (localName == "GridSplitter") return 43;
            if (localName == "GridViewColumnHeader") return 64;
            if (localName == "GridViewHeaderRowPresenter") return 65;
            if (localName == "GridViewRowPresenter") return 66;
            if (localName == "Geometry") return 72;
            if (localName == "GradientStop") return -14;
            if (localName == "GradientStopCollection") return -15;
            if (localName == "GridView") return -32;
            break;
        case 'H':
            if (localName == "HeaderedContentControl") return 21;
            if (localName == "Hyperlink") return 36;
            if (localName == "HierarchicalDataTemplate") return -4;
            break;
        case 'I':
            if (localName == "ItemsControl") return 44;
            if (localName == "ItemsPresenter") return 45;
            if (localName == "Image") return 67;
            if (localName == "ItemsPanelTemplate") return -6;
            if (localName == "ImageBrush") return -11;
            if (localName == "Int32") return -20;
            if (localName == "InverseBoolConverter") return -28;
            break;
        case 'L':
            if (localName == "Label") return 20;
            if (localName == "ListBox") return 46;
            if (localName == "ListBoxItem") return 47;
            if (localName == "ListView") return 48;
            if (localName == "ListViewItem") return 49;
            if (localName == "Line") return 70;
            if (localName == "LinearGradientBrush") return -9;
            break;
        case 'M':
            if (localName == "Menu") return 56;
            if (localName == "MenuItem") return 57;
            if (localName == "MathConverter") return -30;
            break;
        case 'N':
            if (localName == "NullToVisibilityConverter") return -29;
            break;
        case 'P':
            if (localName == "Panel") return 11;
            if (localName == "Page") return 26;
            if (localName == "PasswordBox") return 30;
            if (localName == "ProgressBar") return 38;
            if (localName == "Popup") return 63;
            if (localName == "Path") return 71;
            if (localName == "Polygon") return 73;
            if (localName == "Polyline") return 74;
            if (localName == "PlaneProjection") return -25;
            if (localName == "PixelateEffect") return -26;
            break;
        case 'R':
            if (localName == "RichText") return 28;
            if (localName == "RepeatButton") return 32;
            if (localName == "RadioButton") return 35;
            if (localName == "Rectangle") return 68;
            if (localName == "ResourceDictionary") return -1;
            if (localName == "RadialGradientBrush") return -10;
            if (localName == "RotateTransform") return -23;
            break;
        case 'S':
            if (localName == "StackPanel") return 2;
            if (localName == "ScrollViewer") return 16;
            if (localName == "ScrollContentPresenter") return 17;
            if (localName == "Separator") return 24;
            if (localName == "Slider") return 37;
            if (localName == "ScrollBar") return 39;
            if (localName == "StatusBar") return 60;
            if (localName == "StatusBarItem") return 61;
            if (localName == "Style") return -2;
            if (localName == "Storyboard") return -7;
            if (localName == "SolidColorBrush") return -8;
            if (localName == "String") return -18;
            if (localName == "ScaleTransform") return -23;
            if (localName == "SkewTransform") return -23;
            if (localName == "SaturationEffect") return -26;
            if (localName == "StaticResource") return -33;
            break;
        case 'T':
            if (localName == "TabPanel") return 4;
            if (localName == "ToolBarPanel") return 5;
            if (localName == "ToolBarOverflowPanel") return 8;
            if (localName == "TransitionContentPresenter") return 19;
            if (localName == "TextBlock") return 28;
            if (localName == "TextBox") return 29;
            if (localName == "ToggleButton") return 33;
            if (localName == "Track") return 40;
            if (localName == "Thumb") return 41;
            if (localName == "TickBar") return 42;
            if (localName == "TabControl") return 52;
            if (localName == "TabItem") return 53;
            if (localName == "TreeView") return 54;
            if (localName == "TreeViewItem") return 55;
            if (localName == "ToolBar") return 59;
            if (localName == "ToolTip") return 62;
            if (localName == "Thickness") return -21;
            if (localName == "TranslateTransform") return -23;
            if (localName == "TransformGroup") return -23;
            if (localName == "TintEffect") return -26;
            break;
        case 'U':
            if (localName == "UniformGrid") return 9;
            if (localName == "UserControl") return 25;
            break;
        case 'V':
            if (localName == "VirtualizingStackPanel") return 3;
            if (localName == "VirtualizingUniformGrid") return 89;
            if (localName == "VirtualizingWrapGrid") return 90;
            if (localName == "Viewbox") return 15;
            if (localName == "VisualBrush") return -12;
            break;
        case 'W':
            if (localName == "WrapPanel") return 7;
            if (localName == "Window") return 27;
            break;
        default:
            break;
    }
    return kBamlTagKind_Unknown;
}

[[nodiscard]] bool IsInlineContainerTag(std::string_view localName) noexcept {
    return localName == "TextBlock" || localName == "Span" || localName == "Bold" ||
           localName == "Italic" || localName == "Underline" || localName == "Hyperlink";
}

[[nodiscard]] bool IsTextItemContainerTag(std::string_view localName) noexcept {
    return localName == "ItemsControl" || localName == "ListBox" ||
           localName == "ListView" || localName == "ComboBox";
}

// Mirrors XamlReader.NormalizeSetterProp(rawProp).
[[nodiscard]] std::string_view NormalizeSetterPropView(std::string_view rawProp) noexcept {
    const std::string_view p = StripOuterParensView(rawProp);
    const std::size_t dot = p.find('.');
    if (dot != std::string_view::npos && dot > 0u && dot + 1u < p.size()) {
        const std::string_view owner = p.substr(0u, dot);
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
            owner.find(':') == std::string_view::npos) {
            return p.substr(dot + 1u);
        }
    }
    return p;
}

[[nodiscard]] bool LooksLikeMarkupExtensionView(std::string_view v) noexcept {
    const std::string_view t = TrimXmlView(v);
    if (t.size() < 2u || t.front() != '{' || t.back() != '}') {
        return false;
    }
    return !str::StartsWith(t, "{}");
}

void ExtractExtTypeAndBody(
    std::string_view extText,
    std::string_view& outType,
    std::string_view& outBody) noexcept {
    const std::string_view t = TrimXmlView(extText);
    if (t.size() < 2u || t.front() != '{' || t.back() != '}') {
        outType = {};
        outBody = {};
        return;
    }
    const std::string_view inner = TrimXmlView(t.substr(1u, t.size() - 2u));
    std::size_t sp = 0u;
    while (sp < inner.size() && !IsXmlSpace(inner[sp])) {
        ++sp;
    }
    outType = inner.substr(0u, sp);
    outBody = sp < inner.size() ? TrimXmlView(inner.substr(sp + 1u)) : std::string_view{};
}

[[nodiscard]] std::string_view NormalizeResourceKeyView(std::string_view raw) noexcept {
    const std::string_view t = TrimXmlView(raw);
    if (str::StartsWith(t, "{x:Type") || str::StartsWith(t, "{Type") ||
        str::StartsWith(t, "{x:Static") || str::StartsWith(t, "{Static")) {
        std::string_view dummyType;
        std::string_view body;
        ExtractExtTypeAndBody(t, dummyType, body);
        const std::size_t colon = body.find(':');
        const std::size_t dot = body.find('.');
        if (colon != std::string_view::npos && colon > 0u && colon + 1u < body.size() &&
            (dot == std::string_view::npos || colon < dot)) {
            return body.substr(colon + 1u);
        }
        return body;
    }
    return t;
}

[[nodiscard]] std::string_view UnquoteView(std::string_view v) noexcept {
    v = TrimXmlView(v);
    if (v.size() >= 2u &&
        ((v.front() == '\'' && v.back() == '\'') || (v.front() == '"' && v.back() == '"'))) {
        return v.substr(1u, v.size() - 2u);
    }
    return v;
}

[[nodiscard]] std::string_view UnwrapTypeSpecView(std::string_view raw) noexcept {
    const std::string_view t = TrimXmlView(raw);
    if (str::StartsWith(t, "{x:Type") || str::StartsWith(t, "{Type")) {
        std::string_view dummyType;
        std::string_view body;
        ExtractExtTypeAndBody(t, dummyType, body);
        return StripFirstPrefixView(body);
    }
    return StripFirstPrefixView(t);
}

[[nodiscard]] std::size_t SplitFloatTokensFixed(std::string_view text, float (&out)[4]) noexcept {
    std::size_t count = 0u;
    std::size_t i = 0u;
    const std::size_t n = text.size();
    while (i < n && count < 4u) {
        while (i < n && (IsXmlSpace(text[i]) || text[i] == ',')) {
            ++i;
        }
        if (i >= n) break;
        const std::size_t start = i;
        while (i < n && !IsXmlSpace(text[i]) && text[i] != ',') {
            ++i;
        }
        out[count++] = str::ParseFloat32Or(text.substr(start, i - start), 0.0f);
    }
    return count;
}

[[nodiscard]] BamlFloat4 ParseThicknessFloat4(std::string_view text) noexcept {
    float parts[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const std::size_t n = SplitFloatTokensFixed(text, parts);
    if (n == 1u) return BamlFloat4{{parts[0], parts[0], parts[0], parts[0]}};
    if (n == 2u) return BamlFloat4{{parts[0], parts[1], parts[0], parts[1]}};
    if (n >= 4u) return BamlFloat4{{parts[0], parts[1], parts[2], parts[3]}};
    return BamlFloat4{{0.0f, 0.0f, 0.0f, 0.0f}};
}

[[nodiscard]] BamlFloat4 ParseCornerRadiusFloat4(std::string_view text) noexcept {
    float parts[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const std::size_t n = SplitFloatTokensFixed(text, parts);
    if (n == 1u) return BamlFloat4{{parts[0], parts[0], parts[0], parts[0]}};
    if (n >= 4u) return BamlFloat4{{parts[0], parts[1], parts[2], parts[3]}};
    return BamlFloat4{{0.0f, 0.0f, 0.0f, 0.0f}};
}

[[nodiscard]] BamlFloat4 ParsePointFloat4(std::string_view text) noexcept {
    float parts[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const std::size_t n = SplitFloatTokensFixed(text, parts);
    if (n >= 2u) return BamlFloat4{{parts[0], parts[1], 0.0f, 0.0f}};
    return BamlFloat4{{0.0f, 0.0f, 0.0f, 0.0f}};
}

[[nodiscard]] std::int32_t ParseInt32Or(std::string_view s, std::int32_t fallback) noexcept {
    s = TrimXmlView(s);
    if (s.empty() || s.size() >= 64u) {
        return fallback;
    }
    char buf[64]{};
    std::memcpy(buf, s.data(), s.size());
    char* end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    if (end != buf + s.size()) {
        return fallback;
    }
    return static_cast<std::int32_t>(v);
}

[[nodiscard]] bool ParseBoolOr(std::string_view s, bool fallback) noexcept {
    s = TrimXmlView(s);
    if (str::EqualsIgnoreCase(s, "true") || s == "1") return true;
    if (str::EqualsIgnoreCase(s, "false") || s == "0") return false;
    return fallback;
}

[[nodiscard]] bool LooksLikeValidColorLiteral(std::string_view s) noexcept {
    s = TrimXmlView(s);
    if (s.empty()) return false;
    if (s.front() == '#') {
        const std::size_t hexLen = s.size() - 1u;
        if (hexLen != 3u && hexLen != 4u && hexLen != 6u && hexLen != 8u) {
            return false;
        }
        for (std::size_t i = 1u; i < s.size(); ++i) {
            const char c = s[i];
            const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!ok) return false;
        }
        return true;
    }
    // Alphabetic named color (e.g. White, Transparent, Red, DodgerBlue)
    for (char c : s) {
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!alpha) return false;
    }
    return true;
}

void SplitTopLevelCommasView(std::string_view text, std::vector<std::string_view>& outSegs) {
    outSegs.clear();
    int depth = 0;
    char quote = '\0';
    std::size_t start = 0u;
    for (std::size_t i = 0u; i < text.size(); ++i) {
        const char ch = text[i];
        if (quote != '\0') {
            if (ch == quote) quote = '\0';
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            continue;
        }
        if (ch == '{' || ch == '(') {
            ++depth;
        } else if (ch == '}' || ch == ')') {
            if (depth > 0) --depth;
        } else if (ch == ',' && depth == 0) {
            outSegs.push_back(text.substr(start, i - start));
            start = i + 1u;
        }
    }
    outSegs.push_back(text.substr(start));
}

[[nodiscard]] std::size_t FindTopLevelEqualsView(std::string_view seg) noexcept {
    int depth = 0;
    char quote = '\0';
    for (std::size_t i = 0u; i < seg.size(); ++i) {
        const char ch = seg[i];
        if (quote != '\0') {
            if (ch == quote) quote = '\0';
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            continue;
        }
        if (ch == '{' || ch == '(') ++depth;
        else if (ch == '}' || ch == ')') { if (depth > 0) --depth; }
        else if (ch == '=' && depth == 0) return i;
    }
    return std::string_view::npos;
}

[[nodiscard]] std::uint32_t CompileSimpleBindingRecord(
    std::string_view extKind,
    std::string_view extBody,
    AeroBamlModule& mod,
    BamlStringInterner& interner,
    std::vector<std::string_view>& segScratch,
    std::vector<std::string_view>& relSegScratch) {
    BamlBindingRecord rec{};
    if (extKind == "TemplateBinding") {
        rec.relativeSourceModeId = interner.Intern("TemplatedParent");
        std::string_view path = TrimXmlView(extBody);
        if (path.find(',') != std::string_view::npos) {
            SplitTopLevelCommasView(extBody, segScratch);
            if (!segScratch.empty()) {
                path = TrimXmlView(segScratch[0]);
            }
        }
        rec.pathId = interner.Intern(path);
        const auto idx = static_cast<std::uint32_t>(mod.bindings.size());
        mod.bindings.push_back(rec);
        return idx;
    }

    if (extBody.empty()) {
        rec.pathId = interner.Intern(".");
        const auto idx = static_cast<std::uint32_t>(mod.bindings.size());
        mod.bindings.push_back(rec);
        return idx;
    }

    SplitTopLevelCommasView(extBody, segScratch);
    for (std::size_t i = 0u; i < segScratch.size(); ++i) {
        const std::string_view seg = TrimXmlView(segScratch[i]);
        if (seg.empty()) continue;
        const std::size_t eq = FindTopLevelEqualsView(seg);
        if (eq == std::string_view::npos) {
            if (i == 0u) {
                rec.pathId = interner.Intern(UnquoteView(seg));
            }
            continue;
        }
        const std::string_view k = TrimXmlView(seg.substr(0u, eq));
        const std::string_view v = UnquoteView(TrimXmlView(seg.substr(eq + 1u)));
        if (k == "Path") {
            rec.pathId = interner.Intern(StripOuterParensView(v));
        } else if (k == "ElementName") {
            rec.elementNameId = interner.Intern(v);
        } else if (k == "Mode") {
            rec.bindFlags |= BamlBindFlag_HasExplicitMode;
            if (v == "TwoWay") rec.mode = 1u;
            else if (v == "OneTime") rec.mode = 2u;
            else if (v == "OneWayToSource") rec.mode = 3u;
            else rec.mode = 0u;
        } else if (k == "Converter") {
            rec.converterKeyId = interner.Intern(v);
        } else if (k == "ConverterParameter") {
            rec.converterParamId = interner.Intern(v);
        } else if (k == "StringFormat") {
            std::string_view sf = v;
            if (str::StartsWith(sf, "{}")) sf.remove_prefix(2u);
            rec.stringFormatId = interner.Intern(sf);
        } else if (k == "FallbackValue") {
            rec.bindFlags |= BamlBindFlag_HasFallback;
            rec.fallbackStrId = interner.Intern(v);
        } else if (k == "TargetNullValue") {
            rec.bindFlags |= BamlBindFlag_HasTargetNull;
            rec.targetNullStrId = interner.Intern(v);
        } else if (k == "Source") {
            const std::uint32_t sid = interner.Intern(v);
            if (sid <= 65535u) {
                rec.bindFlags |= BamlBindFlag_HasExplicitSource;
                rec.explicitSourceStrId = static_cast<std::uint16_t>(sid);
            }
        } else if (k == "RelativeSource") {
            std::string_view rt = TrimXmlView(v);
            if (rt.size() >= 2u && rt.front() == '{' && rt.back() == '}') {
                std::string_view dummyT;
                ExtractExtTypeAndBody(rt, dummyT, rt);
            }
            SplitTopLevelCommasView(rt, relSegScratch);
            std::string_view relMode;
            std::string_view ancType;
            for (std::string_view p : relSegScratch) {
                p = TrimXmlView(p);
                if (p.empty()) continue;
                const std::size_t peq = FindTopLevelEqualsView(p);
                if (peq == std::string_view::npos) {
                    if (p == "TemplatedParent" || p == "Self" || p == "FindAncestor") {
                        relMode = p;
                    }
                    continue;
                }
                const std::string_view pk = TrimXmlView(p.substr(0u, peq));
                const std::string_view pv = UnquoteView(TrimXmlView(p.substr(peq + 1u)));
                if (pk == "Mode") {
                    relMode = pv;
                } else if (pk == "AncestorType") {
                    ancType = UnwrapTypeSpecView(pv);
                    if (relMode.empty()) relMode = "FindAncestor";
                }
            }
            if (relMode.empty() && !ancType.empty()) {
                relMode = "FindAncestor";
            }
            rec.relativeSourceModeId = interner.Intern(relMode);
            rec.ancestorTypeId = interner.Intern(ancType);
        }
    }

    const auto idx = static_cast<std::uint32_t>(mod.bindings.size());
    mod.bindings.push_back(rec);
    return idx;
}

void CompileAttrInstruction(
    std::string_view nodeLocalName,
    std::string_view attrName,
    std::string_view decodedVal,
    std::uint32_t& ioNodeFlags,
    AeroBamlModule& mod,
    BamlStringInterner& interner,
    std::vector<std::string_view>& segScratch,
    std::vector<std::string_view>& relSegScratch) {
    if (attrName == "Style") {
        ioNodeFlags |= BamlNodeFlag_HasStyleSpec;
    } else if (attrName == "Text" || attrName == "aero:RichText.Text" || attrName == "noesis:RichText.Text" ||
               attrName == "RichText.Text" || str::EndsWith(attrName, ":RichText.Text")) {
        ioNodeFlags |= BamlNodeFlag_HasTextAttr;
    } else if (attrName == "Data") {
        ioNodeFlags |= BamlNodeFlag_HasDataAttr;
    } else if (attrName == "Content") {
        ioNodeFlags |= BamlNodeFlag_HasContentAttr;
    }

    BamlAttrRecord rec{};
    rec.nameId = interner.Intern(attrName);
    rec.valId = interner.Intern(decodedVal);

    if (attrName == "x:Key" || attrName == "TargetType" || attrName == "DataType" ||
        attrName == "BasedOn" || (attrName == "Source" && nodeLocalName == "ResourceDictionary")) {
        rec.extMode = BamlExtMode_IgnoredOnElement;
        mod.attrs.push_back(rec);
        return;
    }
    if (attrName == "x:Name" || attrName == "Name") {
        rec.extMode = BamlExtMode_Name;
        mod.attrs.push_back(rec);
        return;
    }

    const std::string_view propName = StripOuterParensView(attrName);
    rec.propNameId = (propName == attrName) ? rec.nameId : interner.Intern(propName);

    if (str::StartsWith(propName, "DragDrop.") || propName.find(":DragDrop.") != std::string_view::npos) {
        rec.attrFlags |= BamlAttrFlag_IsDragDropProp;
    }
    const std::string_view normKey = NormalizeSetterPropView(propName);
    if (normKey != "Style" && normKey != "Name" &&
        !str::StartsWith(normKey, "Grid.") &&
        !str::StartsWith(normKey, "Canvas.") &&
        !str::StartsWith(normKey, "DockPanel.")) {
        rec.localKeyId = (normKey == propName) ? rec.propNameId : interner.Intern(normKey);
    }
    if (normKey == "ToolTip" || normKey == "ToolTipService.ToolTip") {
        rec.attrFlags |= BamlAttrFlag_IsToolTipProp;
    }

    if (LooksLikeMarkupExtensionView(decodedVal)) {
        std::string_view extKind;
        std::string_view extBody;
        ExtractExtTypeAndBody(decodedVal, extKind, extBody);
        if (extKind == "DynamicResource") {
            rec.extMode = BamlExtMode_DynamicResource;
            rec.auxId = interner.Intern(NormalizeResourceKeyView(extBody));
        } else if (extKind == "TemplateBinding") {
            rec.extMode = BamlExtMode_SimpleBinding;
            rec.auxId = CompileSimpleBindingRecord(extKind, extBody, mod, interner, segScratch, relSegScratch);
        } else if (extKind == "Binding" &&
                   extBody.find("StaticResource") == std::string_view::npos &&
                   extBody.find("DynamicResource") == std::string_view::npos &&
                   extBody.find("x:Static") == std::string_view::npos &&
                   extBody.find("Static ") == std::string_view::npos &&
                   extBody.find("Source=") == std::string_view::npos) {
            rec.extMode = BamlExtMode_SimpleBinding;
            rec.auxId = CompileSimpleBindingRecord(extKind, extBody, mod, interner, segScratch, relSegScratch);
        } else if (extKind == "StaticResource") {
            rec.extMode = BamlExtMode_StaticResource;
            rec.auxId = interner.Intern(NormalizeResourceKeyView(extBody));
        } else {
            rec.extMode = BamlExtMode_ComplexExtension;
        }
        mod.attrs.push_back(rec);
        return;
    }

    rec.extMode = BamlExtMode_Literal;
    std::string_view cleanVal = decodedVal;
    if (str::StartsWith(cleanVal, "{}")) {
        cleanVal.remove_prefix(2u);
    }

    auto pushFloat4 = [&](const BamlFloat4& f4) -> std::uint32_t {
        const auto idx = static_cast<std::uint32_t>(mod.float4Pool.size());
        mod.float4Pool.push_back(f4);
        return idx;
    };

    if (propName == "Margin") {
        rec.litOp = BamlLitOp_Margin;
        rec.auxId = pushFloat4(ParseThicknessFloat4(cleanVal));
    } else if (propName == "Padding") {
        rec.litOp = BamlLitOp_Padding;
        rec.auxId = pushFloat4(ParseThicknessFloat4(cleanVal));
    } else if (propName == "BorderThickness") {
        rec.litOp = BamlLitOp_BorderThickness;
        rec.auxId = pushFloat4(ParseThicknessFloat4(cleanVal));
    } else if (propName == "CornerRadius") {
        rec.litOp = BamlLitOp_CornerRadius;
        rec.auxId = pushFloat4(ParseCornerRadiusFloat4(cleanVal));
    } else if (propName == "Width" && cleanVal.find('*') == std::string_view::npos) {
        rec.litOp = BamlLitOp_Width;
        const std::string_view t = TrimXmlView(cleanVal);
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float f = (str::EqualsIgnoreCase(t, "auto") || str::EqualsIgnoreCase(t, "nan"))
            ? nanVal
            : str::ParseFloat32Or(t, nanVal);
        rec.immBits = FloatToBits(f);
    } else if (propName == "Height" && cleanVal.find('*') == std::string_view::npos) {
        rec.litOp = BamlLitOp_Height;
        const std::string_view t = TrimXmlView(cleanVal);
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float f = (str::EqualsIgnoreCase(t, "auto") || str::EqualsIgnoreCase(t, "nan"))
            ? nanVal
            : str::ParseFloat32Or(t, nanVal);
        rec.immBits = FloatToBits(f);
    } else if (propName == "MinWidth") {
        rec.litOp = BamlLitOp_MinWidth;
        rec.immBits = FloatToBits(str::ParseFloat32Or(cleanVal, 0.0f));
    } else if (propName == "MinHeight") {
        rec.litOp = BamlLitOp_MinHeight;
        rec.immBits = FloatToBits(str::ParseFloat32Or(cleanVal, 0.0f));
    } else if (propName == "MaxWidth") {
        rec.litOp = BamlLitOp_MaxWidth;
        const std::string_view t = TrimXmlView(cleanVal);
        const float infVal = std::numeric_limits<float>::infinity();
        const float f = (str::EqualsIgnoreCase(t, "infinity") ||
                         str::EqualsIgnoreCase(t, "auto") ||
                         str::EqualsIgnoreCase(t, "nan"))
            ? infVal
            : str::ParseFloat32Or(t, infVal);
        rec.immBits = FloatToBits(f);
    } else if (propName == "MaxHeight") {
        rec.litOp = BamlLitOp_MaxHeight;
        const std::string_view t = TrimXmlView(cleanVal);
        const float infVal = std::numeric_limits<float>::infinity();
        const float f = (str::EqualsIgnoreCase(t, "infinity") ||
                         str::EqualsIgnoreCase(t, "auto") ||
                         str::EqualsIgnoreCase(t, "nan"))
            ? infVal
            : str::ParseFloat32Or(t, infVal);
        rec.immBits = FloatToBits(f);
    } else if (propName == "Grid.Row") {
        rec.litOp = BamlLitOp_GridRow;
        rec.immBits = IntToBits(ParseInt32Or(cleanVal, 0));
    } else if (propName == "Grid.Column") {
        rec.litOp = BamlLitOp_GridColumn;
        rec.immBits = IntToBits(ParseInt32Or(cleanVal, 0));
    } else if (propName == "Grid.RowSpan") {
        rec.litOp = BamlLitOp_GridRowSpan;
        rec.immBits = IntToBits(ParseInt32Or(cleanVal, 1));
    } else if (propName == "Grid.ColumnSpan") {
        rec.litOp = BamlLitOp_GridColumnSpan;
        rec.immBits = IntToBits(ParseInt32Or(cleanVal, 1));
    } else if (propName == "HorizontalAlignment") {
        rec.litOp = BamlLitOp_HorizontalAlignment;
        const std::string_view ha = TrimXmlView(cleanVal);
        const std::int32_t v = (ha == "Left") ? 1 : ((ha == "Center") ? 2 : ((ha == "Right") ? 3 : 0));
        rec.immBits = IntToBits(v);
    } else if (propName == "VerticalAlignment") {
        rec.litOp = BamlLitOp_VerticalAlignment;
        const std::string_view va = TrimXmlView(cleanVal);
        const std::int32_t v = (va == "Top") ? 1 : ((va == "Center") ? 2 : ((va == "Bottom") ? 3 : 0));
        rec.immBits = IntToBits(v);
    } else if (propName == "Visibility") {
        rec.litOp = BamlLitOp_Visibility;
        const std::string_view vs = TrimXmlView(cleanVal);
        const std::int32_t v = (vs == "Collapsed") ? 2 : ((vs == "Hidden") ? 1 : 0);
        rec.immBits = IntToBits(v);
    } else if (propName == "Opacity") {
        rec.litOp = BamlLitOp_Opacity;
        rec.immBits = FloatToBits(str::ParseFloat32Or(cleanVal, 1.0f));
    } else if (propName == "IsHitTestVisible") {
        rec.litOp = BamlLitOp_IsHitTestVisible;
        rec.immBits = IntToBits(ParseBoolOr(cleanVal, true) ? 1 : 0);
    } else if (propName == "Focusable") {
        rec.litOp = BamlLitOp_Focusable;
        rec.immBits = IntToBits(ParseBoolOr(cleanVal, false) ? 1 : 0);
    } else if (propName == "IsTabStop") {
        rec.litOp = BamlLitOp_IsTabStop;
        rec.immBits = IntToBits(ParseBoolOr(cleanVal, true) ? 1 : 0);
    } else if (propName == "IsEnabled") {
        rec.litOp = BamlLitOp_IsEnabled;
        rec.immBits = IntToBits(ParseBoolOr(cleanVal, true) ? 1 : 0);
    } else if (propName == "RenderTransformOrigin") {
        rec.litOp = BamlLitOp_RenderTransformOrigin;
        rec.auxId = pushFloat4(ParsePointFloat4(cleanVal));
    } else if (propName == "Text") {
        rec.litOp = BamlLitOp_Text;
        rec.auxId = (cleanVal.size() == decodedVal.size()) ? rec.valId : interner.Intern(cleanVal);
    } else if (propName == "Background" && LooksLikeValidColorLiteral(cleanVal)) {
        rec.litOp = BamlLitOp_BackgroundColor;
        rec.immBits = ParseColorRgba32(TrimXmlView(cleanVal));
    } else if (propName == "BorderBrush" && LooksLikeValidColorLiteral(cleanVal)) {
        rec.litOp = BamlLitOp_BorderBrushColor;
        rec.immBits = ParseColorRgba32(TrimXmlView(cleanVal));
    } else if ((propName == "Foreground" || propName == "TextBlock.Foreground" || propName == "TextElement.Foreground") &&
               LooksLikeValidColorLiteral(cleanVal)) {
        rec.litOp = BamlLitOp_ForegroundColor;
        rec.immBits = ParseColorRgba32(TrimXmlView(cleanVal));
    } else if (propName == "Fill" && LooksLikeValidColorLiteral(cleanVal)) {
        rec.litOp = BamlLitOp_FillColor;
        rec.immBits = ParseColorRgba32(TrimXmlView(cleanVal));
    } else if (propName == "Stroke" && LooksLikeValidColorLiteral(cleanVal)) {
        rec.litOp = BamlLitOp_StrokeColor;
        rec.immBits = ParseColorRgba32(TrimXmlView(cleanVal));
    } else if (propName == "FontSize" || propName == "TextBlock.FontSize" || propName == "TextElement.FontSize") {
        float fs = 0.0f;
        if (str::TryParseFloat32(cleanVal, fs) && fs > 0.0f) {
            rec.litOp = BamlLitOp_FontSize;
            rec.immBits = FloatToBits(fs);
        }
    } else if (propName == "StrokeThickness") {
        float st = 0.0f;
        if (str::TryParseFloat32(cleanVal, st)) {
            rec.litOp = BamlLitOp_StrokeThickness;
            rec.immBits = FloatToBits(st);
        }
    } else if (propName == "Canvas.Left") {
        rec.litOp = BamlLitOp_CanvasLeft;
        rec.immBits = FloatToBits(str::ParseFloat32Or(cleanVal, 0.0f));
    } else if (propName == "Canvas.Top") {
        rec.litOp = BamlLitOp_CanvasTop;
        rec.immBits = FloatToBits(str::ParseFloat32Or(cleanVal, 0.0f));
    } else if (propName == "Panel.ZIndex" || propName == "Canvas.ZIndex" || propName == "ZIndex") {
        rec.litOp = BamlLitOp_ZIndex;
        rec.immBits = IntToBits(ParseInt32Or(cleanVal, 0));
    }

    mod.attrs.push_back(rec);
}

struct OpenStreamElementFrame {
    std::uint32_t nodeIdx = 0u;
    std::uint32_t rawNameId = 0u;
    std::uint32_t localNameId = 0u;
    std::uint32_t childCount = 0u;
    std::uint32_t nodeFlags = 0u;
    bool isInlineContainer = false;
    bool isTextItemContainer = false;
    bool lastChildIsLineBreak = false;
    std::string accumText;
};

} // namespace

void AeroBamlModule::Clear() noexcept {
    nodes.clear();
    attrs.clear();
    float4Pool.clear();
    bindings.clear();
    stringOffsets.clear();
    stringArena.clear();
    nodesView = {};
    attrsView = {};
    float4View = {};
    bindingsView = {};
    stringOffsetsView = {};
    stringArenaView = {};
    isZeroCopy = false;
    mappedBytes = 0u;
    backingPin.reset();
    strIdXKey = 0u;
    strIdKey = 0u;
    strIdXName = 0u;
    strIdName = 0u;
}

void AeroBamlModule::ShrinkToFit() {
    if (isZeroCopy) {
        return;
    }
    nodes.shrink_to_fit();
    attrs.shrink_to_fit();
    float4Pool.shrink_to_fit();
    bindings.shrink_to_fit();
    stringOffsets.shrink_to_fit();
    stringArena.shrink_to_fit();
    SyncViewsFromOwned();
}

std::int32_t AeroBamlModule::FindAttrValId(std::uint32_t nodeIdx, std::string_view attrName) const noexcept {
    if (nodeIdx >= nodesView.size() || attrName.empty()) {
        return -1;
    }
    const BamlNodeRecord& n = nodesView[nodeIdx];
    const std::uint32_t end = n.firstAttr + n.attrCount;
    for (std::uint32_t i = n.firstAttr; i < end && i < attrsView.size(); ++i) {
        if (GetString(attrsView[i].nameId) == attrName) {
            return static_cast<std::int32_t>(attrsView[i].valId);
        }
    }
    return -1;
}

std::int32_t AeroBamlModule::GetKeyValId(std::uint32_t nodeIdx) const noexcept {
    if (nodeIdx >= nodesView.size()) {
        return 0;
    }
    const BamlNodeRecord& n = nodesView[nodeIdx];
    const std::uint32_t end = n.firstAttr + n.attrCount;
    if (strIdXKey != 0u) {
        for (std::uint32_t i = n.firstAttr; i < end && i < attrsView.size(); ++i) {
            if (attrsView[i].nameId == strIdXKey && attrsView[i].valId != 0u) {
                return static_cast<std::int32_t>(attrsView[i].valId);
            }
        }
    }
    if (strIdKey != 0u) {
        for (std::uint32_t i = n.firstAttr; i < end && i < attrsView.size(); ++i) {
            if (attrsView[i].nameId == strIdKey && attrsView[i].valId != 0u) {
                return static_cast<std::int32_t>(attrsView[i].valId);
            }
        }
    }
    return 0;
}

std::int32_t AeroBamlModule::GetNameValId(std::uint32_t nodeIdx) const noexcept {
    if (nodeIdx >= nodesView.size()) {
        return 0;
    }
    const BamlNodeRecord& n = nodesView[nodeIdx];
    const std::uint32_t end = n.firstAttr + n.attrCount;
    if (strIdXName != 0u) {
        for (std::uint32_t i = n.firstAttr; i < end && i < attrsView.size(); ++i) {
            if (attrsView[i].nameId == strIdXName && attrsView[i].valId != 0u) {
                return static_cast<std::int32_t>(attrsView[i].valId);
            }
        }
    }
    if (strIdName != 0u) {
        for (std::uint32_t i = n.firstAttr; i < end && i < attrsView.size(); ++i) {
            if (attrsView[i].nameId == strIdName && attrsView[i].valId != 0u) {
                return static_cast<std::int32_t>(attrsView[i].valId);
            }
        }
    }
    return 0;
}

bool CompileXmlToBaml(std::string_view src, AeroBamlModule& outModule) {
    outModule.Clear();

    if (src.size() >= 3u &&
        static_cast<unsigned char>(src[0]) == 0xEFu &&
        static_cast<unsigned char>(src[1]) == 0xBBu &&
        static_cast<unsigned char>(src[2]) == 0xBFu) {
        src.remove_prefix(3u);
    }
    const std::size_t firstLt = src.find('<');
    if (firstLt == std::string_view::npos) {
        return false;
    }
    src.remove_prefix(firstLt);

    const std::size_t estNodes = std::max<std::size_t>(16u, src.size() / 80u);
    outModule.nodes.reserve(estNodes);
    outModule.attrs.reserve(estNodes * 2u);
    outModule.stringArena.reserve(std::min<std::size_t>(65536u, std::max<std::size_t>(512u, src.size() / 8u)));
    BamlStringInterner interner(outModule, std::min<std::size_t>(4096u, std::max<std::size_t>(64u, estNodes / 2u)));

    // O(depth) open-element stack + reusable single-string decode buffer (zero DOM!)
    std::vector<OpenStreamElementFrame> openStack;
    openStack.reserve(24u);
    std::string decodeScratch;
    decodeScratch.reserve(256u);
    std::vector<std::string_view> segScratch;
    std::vector<std::string_view> relSegScratch;
    segScratch.reserve(8u);
    relSegScratch.reserve(4u);

    std::uint32_t strIdTextTag = 0u;
    std::uint32_t strIdWsTag = 0u;

    auto emitLeafPseudoNode = [&](std::int16_t kind, std::uint32_t tagStrId, std::uint32_t txtId) {
        const auto idx = static_cast<std::uint32_t>(outModule.nodes.size());
        BamlNodeRecord leaf{};
        leaf.subtreeEnd = idx + 1u;
        leaf.childCount = 0u;
        leaf.firstAttr = static_cast<std::uint32_t>(outModule.attrs.size());
        leaf.attrCount = 0u;
        leaf.tagKind = kind;
        leaf.nodeFlags = 0u;
        leaf.rawNameId = tagStrId;
        leaf.localNameId = tagStrId;
        leaf.textId = txtId;
        outModule.nodes.push_back(leaf);
        if (!openStack.empty()) {
            openStack.back().childCount += 1u;
            openStack.back().lastChildIsLineBreak = false;
        }
    };

    auto emitTextSegment = [&](std::string_view rawSeg) {
        if (openStack.empty() || rawSeg.empty()) {
            return;
        }
        DecodeXmlEntitiesInto(rawSeg, decodeScratch);
        if (decodeScratch.empty()) {
            return;
        }
        const std::string_view tr = TrimXmlView(decodeScratch);
        OpenStreamElementFrame& pFrame = openStack.back();
        if (pFrame.isInlineContainer) {
            if (tr.empty()) {
                if (strIdWsTag == 0u) strIdWsTag = interner.Intern("#ws");
                emitLeafPseudoNode(kBamlTagKind_Ws, strIdWsTag, 0u);
            } else {
                const bool hasLead = IsXmlSpace(decodeScratch.front());
                const bool hasTrail = IsXmlSpace(decodeScratch.back());
                if (hasLead && pFrame.childCount > 0u && !pFrame.lastChildIsLineBreak) {
                    if (strIdWsTag == 0u) strIdWsTag = interner.Intern("#ws");
                    emitLeafPseudoNode(kBamlTagKind_Ws, strIdWsTag, 0u);
                }
                if (strIdTextTag == 0u) strIdTextTag = interner.Intern("#text");
                const std::uint32_t trId = interner.Intern(tr);
                emitLeafPseudoNode(kBamlTagKind_Text, strIdTextTag, trId);
                pFrame.accumText.append(decodeScratch);
                if (hasTrail) {
                    if (strIdWsTag == 0u) strIdWsTag = interner.Intern("#ws");
                    emitLeafPseudoNode(kBamlTagKind_Ws, strIdWsTag, 0u);
                }
            }
            return;
        }
        if (!tr.empty()) {
            if (pFrame.isTextItemContainer) {
                if (strIdTextTag == 0u) strIdTextTag = interner.Intern("#text");
                const std::uint32_t trId = interner.Intern(tr);
                emitLeafPseudoNode(kBamlTagKind_Text, strIdTextTag, trId);
            }
            pFrame.accumText.append(decodeScratch);
        }
    };

    auto closeTopFrame = [&]() {
        OpenStreamElementFrame frame = std::move(openStack.back());
        openStack.pop_back();
        BamlNodeRecord& rec = outModule.nodes[frame.nodeIdx];
        rec.subtreeEnd = static_cast<std::uint32_t>(outModule.nodes.size());
        rec.childCount = frame.childCount;
        rec.nodeFlags = frame.nodeFlags;
        if (!frame.accumText.empty()) {
            rec.textId = interner.Intern(frame.accumText);
        }
    };

    std::size_t pos = 0u;
    const std::size_t len = src.size();
    while (pos < len) {
        const std::size_t lt = src.find('<', pos);
        if (lt == std::string_view::npos) {
            if (!openStack.empty() && pos < len) {
                emitTextSegment(src.substr(pos));
            }
            break;
        }
        if (lt > pos && !openStack.empty()) {
            emitTextSegment(src.substr(pos, lt - pos));
        }
        if (lt + 1u >= len) {
            break;
        }

        if (lt + 4u <= len && src.substr(lt, 4u) == "<!--") {
            const std::size_t endCom = src.find("-->", lt + 4u);
            if (endCom == std::string_view::npos) break;
            pos = endCom + 3u;
            continue;
        }
        if (lt + 9u <= len && src.substr(lt, 9u) == "<![CDATA[") {
            const std::size_t endCd = src.find("]]>", lt + 9u);
            if (endCd == std::string_view::npos) break;
            if (!openStack.empty()) {
                openStack.back().accumText.append(src.data() + lt + 9u, endCd - (lt + 9u));
            }
            pos = endCd + 3u;
            continue;
        }
        const char c1 = src[lt + 1u];
        if (c1 == '?' || c1 == '!') {
            const std::size_t gt = src.find('>', lt + 2u);
            if (gt == std::string_view::npos) break;
            pos = gt + 1u;
            continue;
        }

        std::size_t gt = std::string_view::npos;
        char quote = '\0';
        for (std::size_t k = lt + 1u; k < len; ++k) {
            const char ch = src[k];
            if (quote != '\0') {
                if (ch == quote) quote = '\0';
            } else {
                if (ch == '"' || ch == '\'') quote = ch;
                else if (ch == '>') { gt = k; break; }
            }
        }
        if (gt == std::string_view::npos) {
            break;
        }

        std::string_view header = TrimXmlView(src.substr(lt + 1u, gt - (lt + 1u)));
        pos = gt + 1u;
        if (header.empty()) {
            continue;
        }

        if (header.front() == '/') {
            const std::string_view closeRaw = TrimXmlView(header.substr(1u));
            bool dummyPfx = false;
            const std::string_view closeLocal = StripPrefixView(closeRaw, dummyPfx);
            while (!openStack.empty()) {
                const std::string_view topRaw = outModule.GetString(openStack.back().rawNameId);
                const std::string_view topLocal = outModule.GetString(openStack.back().localNameId);
                const bool matches = (topRaw == closeRaw || topLocal == closeLocal);
                closeTopFrame();
                if (matches) {
                    break;
                }
            }
            continue;
        }

        bool selfClosing = false;
        if (!header.empty() && header.back() == '/') {
            selfClosing = true;
            header = TrimXmlView(header.substr(0u, header.size() - 1u));
        }
        std::size_t nameEnd = 0u;
        while (nameEnd < header.size() && !IsXmlSpace(header[nameEnd])) {
            ++nameEnd;
        }
        const std::string_view rawNameSv = header.substr(0u, nameEnd);
        if (rawNameSv.empty()) {
            continue;
        }
        bool hasPfx = false;
        const std::string_view localNameSv = StripPrefixView(rawNameSv, hasPfx);

        std::uint32_t nodeFlags = 0u;
        if (rawNameSv.find('.') != std::string_view::npos) {
            nodeFlags |= BamlNodeFlag_IsPropertyElement;
            if (str::EndsWith(localNameSv, ".Resources")) {
                nodeFlags |= BamlNodeFlag_IsResourcesPropElem;
            }
            if (str::EndsWith(localNameSv, ".Triggers") &&
                rawNameSv.find("Interaction.") == std::string_view::npos) {
                nodeFlags |= BamlNodeFlag_IsDeferredTriggersPropElem;
            }
        }

        if (!openStack.empty()) {
            OpenStreamElementFrame& parentFrame = openStack.back();
            parentFrame.childCount += 1u;
            parentFrame.lastChildIsLineBreak = (localNameSv == "LineBreak");
            if ((nodeFlags & BamlNodeFlag_IsResourcesPropElem) != 0u) {
                parentFrame.nodeFlags |= BamlNodeFlag_HasResourcesChild;
            }
            if ((nodeFlags & BamlNodeFlag_IsDeferredTriggersPropElem) != 0u) {
                parentFrame.nodeFlags |= BamlNodeFlag_HasDeferredTriggersChild;
            }
            if ((nodeFlags & BamlNodeFlag_IsPropertyElement) != 0u &&
                str::EndsWith(localNameSv, ".Style")) {
                parentFrame.nodeFlags |= BamlNodeFlag_HasStyleSpec;
            }
        }

        const std::uint32_t rawNameId = interner.Intern(rawNameSv);
        const std::uint32_t localNameId = hasPfx ? interner.Intern(localNameSv) : rawNameId;
        const auto nodeIdx = static_cast<std::uint32_t>(outModule.nodes.size());
        const auto firstAttr = static_cast<std::uint32_t>(outModule.attrs.size());

        BamlNodeRecord nodeRec{};
        nodeRec.subtreeEnd = nodeIdx + 1u;
        nodeRec.childCount = 0u;
        nodeRec.firstAttr = firstAttr;
        nodeRec.attrCount = 0u;
        nodeRec.tagKind = ClassifyXamlTagKind(localNameSv, rawNameSv);
        nodeRec.nodeFlags = nodeFlags;
        nodeRec.rawNameId = rawNameId;
        nodeRec.localNameId = localNameId;
        nodeRec.textId = 0u;
        outModule.nodes.push_back(nodeRec);

        if (nameEnd < header.size()) {
            const std::string_view attrText = header.substr(nameEnd);
            std::size_t ai = 0u;
            const std::size_t alen = attrText.size();
            while (ai < alen) {
                while (ai < alen && IsXmlSpace(attrText[ai])) ++ai;
                if (ai >= alen) break;
                const std::size_t aStart = ai;
                while (ai < alen && attrText[ai] != '=' && !IsXmlSpace(attrText[ai])) ++ai;
                const std::string_view aName = TrimXmlView(attrText.substr(aStart, ai - aStart));
                const bool dropAttr =
                    aName.empty() ||
                    aName == "xmlns" ||
                    str::StartsWith(aName, "xmlns:") ||
                    str::StartsWith(aName, "mc:") ||
                    str::StartsWith(aName, "d:") ||
                    aName == "x:Class" ||
                    aName == "x:Shared" ||
                    aName == "x:DataType" ||
                    aName == "SnapsToDevicePixels" ||
                    aName == "UseLayoutRounding";

                while (ai < alen && IsXmlSpace(attrText[ai])) ++ai;
                if (ai >= alen || attrText[ai] != '=') {
                    if (!dropAttr && outModule.attrs.size() - firstAttr < 65535u) {
                        CompileAttrInstruction(
                            localNameSv, aName, std::string_view{}, nodeFlags,
                            outModule, interner, segScratch, relSegScratch);
                    }
                    continue;
                }
                ++ai;
                while (ai < alen && IsXmlSpace(attrText[ai])) ++ai;
                if (ai >= alen) break;
                const char aq = attrText[ai];
                if (aq == '"' || aq == '\'') {
                    ++ai;
                    const std::size_t vStart = ai;
                    while (ai < alen && attrText[ai] != aq) ++ai;
                    if (!dropAttr && outModule.attrs.size() - firstAttr < 65535u) {
                        DecodeXmlEntitiesInto(attrText.substr(vStart, ai - vStart), decodeScratch);
                        CompileAttrInstruction(
                            localNameSv, aName, decodeScratch, nodeFlags,
                            outModule, interner, segScratch, relSegScratch);
                    }
                    if (ai < alen) ++ai;
                } else {
                    const std::size_t vStart = ai;
                    while (ai < alen && !IsXmlSpace(attrText[ai])) ++ai;
                    if (!dropAttr && outModule.attrs.size() - firstAttr < 65535u) {
                        DecodeXmlEntitiesInto(attrText.substr(vStart, ai - vStart), decodeScratch);
                        CompileAttrInstruction(
                            localNameSv, aName, decodeScratch, nodeFlags,
                            outModule, interner, segScratch, relSegScratch);
                    }
                }
            }
        }

        const auto emittedAttrs = static_cast<std::uint16_t>(outModule.attrs.size() - firstAttr);
        outModule.nodes[nodeIdx].attrCount = emittedAttrs;
        outModule.nodes[nodeIdx].nodeFlags = nodeFlags;

        if (!selfClosing) {
            OpenStreamElementFrame frame{};
            frame.nodeIdx = nodeIdx;
            frame.rawNameId = rawNameId;
            frame.localNameId = localNameId;
            frame.childCount = 0u;
            frame.nodeFlags = nodeFlags;
            frame.isInlineContainer = IsInlineContainerTag(localNameSv);
            frame.isTextItemContainer = IsTextItemContainerTag(localNameSv);
            frame.lastChildIsLineBreak = false;
            openStack.push_back(std::move(frame));
        }
    }

    while (!openStack.empty()) {
        closeTopFrame();
    }

    if (outModule.nodes.empty()) {
        outModule.Clear();
        return false;
    }
    outModule.SyncViewsFromOwned();
    return true;
}

bool ExtractBamlSubtree(
    const AeroBamlModule& src,
    std::uint32_t rootNodeIdx,
    AeroBamlModule& out) {
    out.Clear();
    const auto& srcNodes = src.Nodes();
    const auto& srcAttrs = src.Attrs();
    const auto& srcBindings = src.Bindings();
    const auto& srcFloat4s = src.Float4s();
    if (rootNodeIdx >= srcNodes.size()) {
        return false;
    }
    const std::uint32_t endNodeIdx = srcNodes[rootNodeIdx].subtreeEnd;
    if (endNodeIdx <= rootNodeIdx || endNodeIdx > srcNodes.size()) {
        return false;
    }

    const std::uint32_t sliceNodeCount = endNodeIdx - rootNodeIdx;
    out.nodes.reserve(sliceNodeCount);
    BamlStringInterner interner(out, std::max<std::size_t>(16u, sliceNodeCount));

    auto mapStr = [&](std::uint32_t oldId) -> std::uint32_t {
        if (oldId == 0u) return 0u;
        return interner.Intern(src.GetString(oldId));
    };

    for (std::uint32_t i = rootNodeIdx; i < endNodeIdx; ++i) {
        BamlNodeRecord n = srcNodes[i];
        n.subtreeEnd = n.subtreeEnd - rootNodeIdx;
        n.rawNameId = mapStr(n.rawNameId);
        n.localNameId = (srcNodes[i].localNameId == srcNodes[i].rawNameId)
            ? n.rawNameId
            : mapStr(n.localNameId);
        n.textId = mapStr(n.textId);

        const std::uint32_t oldFirstAttr = srcNodes[i].firstAttr;
        const std::uint16_t oldAttrCount = srcNodes[i].attrCount;
        n.firstAttr = static_cast<std::uint32_t>(out.attrs.size());

        for (std::uint32_t a = 0u; a < oldAttrCount; ++a) {
            BamlAttrRecord ar = srcAttrs[oldFirstAttr + a];
            ar.nameId = mapStr(ar.nameId);
            ar.valId = mapStr(ar.valId);
            ar.propNameId = mapStr(ar.propNameId);
            ar.localKeyId = mapStr(ar.localKeyId);

            if (ar.extMode == BamlExtMode_DynamicResource ||
                ar.extMode == BamlExtMode_StaticResource) {
                ar.auxId = mapStr(ar.auxId);
            } else if (ar.extMode == BamlExtMode_SimpleBinding && ar.auxId < srcBindings.size()) {
                BamlBindingRecord br = srcBindings[ar.auxId];
                br.pathId = mapStr(br.pathId);
                br.elementNameId = mapStr(br.elementNameId);
                br.converterKeyId = mapStr(br.converterKeyId);
                br.converterParamId = mapStr(br.converterParamId);
                br.stringFormatId = mapStr(br.stringFormatId);
                br.relativeSourceModeId = mapStr(br.relativeSourceModeId);
                br.ancestorTypeId = mapStr(br.ancestorTypeId);
                br.fallbackStrId = mapStr(br.fallbackStrId);
                br.targetNullStrId = mapStr(br.targetNullStrId);
                if ((br.bindFlags & BamlBindFlag_HasExplicitSource) != 0u) {
                    const std::uint32_t ns = mapStr(br.explicitSourceStrId);
                    br.explicitSourceStrId = ns <= 65535u ? static_cast<std::uint16_t>(ns) : 0u;
                }
                ar.auxId = static_cast<std::uint32_t>(out.bindings.size());
                out.bindings.push_back(br);
            } else if (ar.extMode == BamlExtMode_Literal) {
                if (ar.litOp == BamlLitOp_Margin ||
                    ar.litOp == BamlLitOp_Padding ||
                    ar.litOp == BamlLitOp_BorderThickness ||
                    ar.litOp == BamlLitOp_CornerRadius ||
                    ar.litOp == BamlLitOp_RenderTransformOrigin) {
                    if (ar.auxId < srcFloat4s.size()) {
                        const auto newF4 = static_cast<std::uint32_t>(out.float4Pool.size());
                        out.float4Pool.push_back(srcFloat4s[ar.auxId]);
                        ar.auxId = newF4;
                    }
                } else if (ar.litOp == BamlLitOp_Text) {
                    ar.auxId = mapStr(ar.auxId);
                }
            }
            out.attrs.push_back(ar);
        }
        out.nodes.push_back(n);
    }

    out.ShrinkToFit();
    return !out.Nodes().empty();
}

void SerializeBaml(
    const AeroBamlModule& module,
    std::vector<std::uint8_t>& outBytes,
    std::uint32_t extraFlags) {
    AeroBamlFileHeader hdr{};
    hdr.magic = kAeroBamlMagic;
    hdr.version = kAeroBamlVersion;
    hdr.flags = BamlHeaderFlag_HasWellKnownIds | extraFlags;
    hdr.nodeCount = static_cast<std::uint32_t>(module.Nodes().size());
    hdr.attrCount = static_cast<std::uint32_t>(module.Attrs().size());
    hdr.float4Count = static_cast<std::uint32_t>(module.Float4s().size());
    hdr.bindingCount = static_cast<std::uint32_t>(module.Bindings().size());
    hdr.stringCount = static_cast<std::uint32_t>(module.StringCount());
    hdr.stringArenaBytes = static_cast<std::uint32_t>(module.StringArena().size());
    hdr.checksum32 = ComputeBamlChecksum32(module);

    AeroBamlWellKnownIds wellKnown{};
    wellKnown.strIdXKey = module.strIdXKey;
    wellKnown.strIdKey = module.strIdKey;
    wellKnown.strIdXName = module.strIdXName;
    wellKnown.strIdName = module.strIdName;

    outBytes.clear();
    outBytes.reserve(module.CompactPayloadBytes(true));

    auto appendRaw = [&](const void* ptr, std::size_t bytes) {
        if (bytes == 0u) return;
        const auto* p = static_cast<const std::uint8_t*>(ptr);
        outBytes.insert(outBytes.end(), p, p + bytes);
    };

    appendRaw(&hdr, sizeof(hdr));
    appendRaw(&wellKnown, sizeof(wellKnown));
    appendRaw(module.Nodes().data(), module.Nodes().size() * sizeof(BamlNodeRecord));
    appendRaw(module.Attrs().data(), module.Attrs().size() * sizeof(BamlAttrRecord));
    appendRaw(module.Float4s().data(), module.Float4s().size() * sizeof(BamlFloat4));
    appendRaw(module.Bindings().data(), module.Bindings().size() * sizeof(BamlBindingRecord));
    appendRaw(module.StringOffsets().data(), module.StringOffsets().size() * sizeof(std::uint32_t));
    appendRaw(module.StringArena().data(), module.StringArena().size());
}

bool DeserializeBaml(
    const std::uint8_t* data,
    std::size_t size,
    AeroBamlModule& outModule) {
    outModule.Clear();
    if (data == nullptr || size < sizeof(AeroBamlFileHeader)) {
        return false;
    }
    AeroBamlFileHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kAeroBamlMagic || hdr.version != kAeroBamlVersion) {
        return false;
    }

    const bool hasWellKnownIds = (hdr.flags & BamlHeaderFlag_HasWellKnownIds) != 0u;
    const std::size_t headerBytes =
        sizeof(AeroBamlFileHeader) + (hasWellKnownIds ? sizeof(AeroBamlWellKnownIds) : 0u);
    if (size < headerBytes) {
        return false;
    }

    const std::uint64_t expectedOffsetsCount = static_cast<std::uint64_t>(hdr.stringCount) + 1ULL;
    const std::uint64_t totalBytes =
        headerBytes +
        static_cast<std::uint64_t>(hdr.nodeCount) * sizeof(BamlNodeRecord) +
        static_cast<std::uint64_t>(hdr.attrCount) * sizeof(BamlAttrRecord) +
        static_cast<std::uint64_t>(hdr.float4Count) * sizeof(BamlFloat4) +
        static_cast<std::uint64_t>(hdr.bindingCount) * sizeof(BamlBindingRecord) +
        expectedOffsetsCount * sizeof(std::uint32_t) +
        static_cast<std::uint64_t>(hdr.stringArenaBytes);

    if (totalBytes != size || hdr.nodeCount == 0u) {
        return false;
    }

    AeroBamlWellKnownIds wellKnown{};
    std::size_t cursor = sizeof(AeroBamlFileHeader);
    if (hasWellKnownIds) {
        std::memcpy(&wellKnown, data + cursor, sizeof(wellKnown));
        cursor += sizeof(wellKnown);
    }

    auto readTable = [&](auto& vec, std::uint32_t count) {
        using Elem = typename std::decay_t<decltype(vec)>::value_type;
        vec.resize(count);
        if (count > 0u) {
            std::memcpy(vec.data(), data + cursor, static_cast<std::size_t>(count) * sizeof(Elem));
            cursor += static_cast<std::size_t>(count) * sizeof(Elem);
        }
    };

    readTable(outModule.nodes, hdr.nodeCount);
    readTable(outModule.attrs, hdr.attrCount);
    readTable(outModule.float4Pool, hdr.float4Count);
    readTable(outModule.bindings, hdr.bindingCount);
    readTable(outModule.stringOffsets, static_cast<std::uint32_t>(expectedOffsetsCount));
    readTable(outModule.stringArena, hdr.stringArenaBytes);
    outModule.SyncViewsFromOwned();

    if (outModule.stringOffsets.front() != 0u ||
        outModule.stringOffsets.back() != hdr.stringArenaBytes ||
        ComputeBamlChecksum32(outModule) != hdr.checksum32) {
        outModule.Clear();
        return false;
    }

    if (hasWellKnownIds) {
        for (std::uint32_t id = 1u; id <= hdr.stringCount; ++id) {
            if (outModule.stringOffsets[id] < outModule.stringOffsets[id - 1u]) {
                outModule.Clear();
                return false;
            }
        }
        outModule.strIdXKey = wellKnown.strIdXKey <= hdr.stringCount ? wellKnown.strIdXKey : 0u;
        outModule.strIdKey = wellKnown.strIdKey <= hdr.stringCount ? wellKnown.strIdKey : 0u;
        outModule.strIdXName = wellKnown.strIdXName <= hdr.stringCount ? wellKnown.strIdXName : 0u;
        outModule.strIdName = wellKnown.strIdName <= hdr.stringCount ? wellKnown.strIdName : 0u;
    } else {
        for (std::uint32_t id = 1u; id <= hdr.stringCount; ++id) {
            if (outModule.stringOffsets[id] < outModule.stringOffsets[id - 1u]) {
                outModule.Clear();
                return false;
            }
            const std::string_view sv = outModule.GetString(id);
            if (sv == "x:Key") outModule.strIdXKey = id;
            else if (sv == "Key") outModule.strIdKey = id;
            else if (sv == "x:Name") outModule.strIdXName = id;
            else if (sv == "Name") outModule.strIdName = id;
        }
    }
    return true;
}

bool MountZeroCopyBaml(
    const std::uint8_t* data,
    std::size_t size,
    AeroBamlModule& outModule,
    std::shared_ptr<const void> backingPin,
    bool forceChecksumVerify) {
    outModule.Clear();
    if (data == nullptr || size < sizeof(AeroBamlFileHeader) ||
        (reinterpret_cast<std::uintptr_t>(data) & 3u) != 0u) {
        return false;
    }
    AeroBamlFileHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kAeroBamlMagic || hdr.version != kAeroBamlVersion) {
        return false;
    }

    const bool hasWellKnownIds = (hdr.flags & BamlHeaderFlag_HasWellKnownIds) != 0u;
    const std::size_t headerBytes =
        sizeof(AeroBamlFileHeader) + (hasWellKnownIds ? sizeof(AeroBamlWellKnownIds) : 0u);
    if (size < headerBytes) {
        return false;
    }

    const std::uint64_t expectedOffsetsCount = static_cast<std::uint64_t>(hdr.stringCount) + 1ULL;
    const std::uint64_t totalBytes =
        headerBytes +
        static_cast<std::uint64_t>(hdr.nodeCount) * sizeof(BamlNodeRecord) +
        static_cast<std::uint64_t>(hdr.attrCount) * sizeof(BamlAttrRecord) +
        static_cast<std::uint64_t>(hdr.float4Count) * sizeof(BamlFloat4) +
        static_cast<std::uint64_t>(hdr.bindingCount) * sizeof(BamlBindingRecord) +
        expectedOffsetsCount * sizeof(std::uint32_t) +
        static_cast<std::uint64_t>(hdr.stringArenaBytes);

    if (totalBytes != size || hdr.nodeCount == 0u) {
        return false;
    }

    AeroBamlWellKnownIds wellKnown{};
    std::size_t cursor = sizeof(AeroBamlFileHeader);
    if (hasWellKnownIds) {
        std::memcpy(&wellKnown, data + cursor, sizeof(wellKnown));
        cursor += sizeof(wellKnown);
    }

    outModule.nodesView = BamlSpan<BamlNodeRecord>{
        reinterpret_cast<const BamlNodeRecord*>(data + cursor), hdr.nodeCount};
    cursor += static_cast<std::size_t>(hdr.nodeCount) * sizeof(BamlNodeRecord);

    outModule.attrsView = BamlSpan<BamlAttrRecord>{
        reinterpret_cast<const BamlAttrRecord*>(data + cursor), hdr.attrCount};
    cursor += static_cast<std::size_t>(hdr.attrCount) * sizeof(BamlAttrRecord);

    outModule.float4View = BamlSpan<BamlFloat4>{
        reinterpret_cast<const BamlFloat4*>(data + cursor), hdr.float4Count};
    cursor += static_cast<std::size_t>(hdr.float4Count) * sizeof(BamlFloat4);

    outModule.bindingsView = BamlSpan<BamlBindingRecord>{
        reinterpret_cast<const BamlBindingRecord*>(data + cursor), hdr.bindingCount};
    cursor += static_cast<std::size_t>(hdr.bindingCount) * sizeof(BamlBindingRecord);

    outModule.stringOffsetsView = BamlSpan<std::uint32_t>{
        reinterpret_cast<const std::uint32_t*>(data + cursor),
        static_cast<std::size_t>(expectedOffsetsCount)};
    cursor += static_cast<std::size_t>(expectedOffsetsCount) * sizeof(std::uint32_t);

    outModule.stringArenaView = BamlSpan<char>{
        reinterpret_cast<const char*>(data + cursor), hdr.stringArenaBytes};

    if (outModule.stringOffsetsView.front() != 0u ||
        outModule.stringOffsetsView.back() != hdr.stringArenaBytes) {
        outModule.Clear();
        return false;
    }

    const bool skipChecksum =
        (hdr.flags & BamlHeaderFlag_TrustedContainer) != 0u && !forceChecksumVerify;
    if (!skipChecksum && ComputeBamlChecksum32(outModule) != hdr.checksum32) {
        outModule.Clear();
        return false;
    }

    if (hasWellKnownIds) {
        outModule.strIdXKey = wellKnown.strIdXKey <= hdr.stringCount ? wellKnown.strIdXKey : 0u;
        outModule.strIdKey = wellKnown.strIdKey <= hdr.stringCount ? wellKnown.strIdKey : 0u;
        outModule.strIdXName = wellKnown.strIdXName <= hdr.stringCount ? wellKnown.strIdXName : 0u;
        outModule.strIdName = wellKnown.strIdName <= hdr.stringCount ? wellKnown.strIdName : 0u;
    } else {
        for (std::uint32_t id = 1u; id <= hdr.stringCount; ++id) {
            if (outModule.stringOffsetsView[id] < outModule.stringOffsetsView[id - 1u]) {
                outModule.Clear();
                return false;
            }
            const std::string_view sv = outModule.GetString(id);
            if (sv == "x:Key") outModule.strIdXKey = id;
            else if (sv == "Key") outModule.strIdKey = id;
            else if (sv == "x:Name") outModule.strIdXName = id;
            else if (sv == "Name") outModule.strIdName = id;
        }
    }

    outModule.isZeroCopy = true;
    outModule.mappedBytes = size;
    outModule.backingPin = std::move(backingPin);
    return true;
}

} // namespace aero
