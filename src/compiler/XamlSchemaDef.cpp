#include "aero/compiler/XamlSchemaDef.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <unordered_map>
#include <vector>

#include "aero/core/StringUtils.hpp"
#include "realscript/compiler/PrecompiledModule.h"
#include "realscript/semantic/Semantic.h"

namespace aero {

namespace {

thread_local const XamlSemanticSchema* gActiveSemanticSchema = nullptr;

[[nodiscard]] std::string StripTypeNamespace(std::string_view raw) {
    raw = aero::str::Trim(raw);
    if (const std::size_t colons = raw.rfind("::"); colons != std::string_view::npos) {
        raw = raw.substr(colons + 2u);
    }
    if (const std::size_t dot = raw.rfind('.'); dot != std::string_view::npos) {
        raw = raw.substr(dot + 1u);
    }
    if (const std::size_t colon = raw.rfind(':'); colon != std::string_view::npos) {
        raw = raw.substr(colon + 1u);
    }
    return std::string(aero::str::Trim(raw));
}

[[nodiscard]] XamlSemanticPropKind ClassifyPropKind(
    realscript::semantic::PrimitiveType prim,
    std::string_view rawTypeName,
    const std::unordered_set<std::string>& knownEnums) {
    using PT = realscript::semantic::PrimitiveType;
    if (prim == PT::Float || prim == PT::Double) return XamlSemanticPropKind::Float;
    if (prim == PT::Int || prim == PT::Short || prim == PT::Byte || prim == PT::SByte ||
        prim == PT::Long || prim == PT::UInt || prim == PT::UShort || prim == PT::ULong) {
        return XamlSemanticPropKind::Int;
    }
    if (prim == PT::Bool) return XamlSemanticPropKind::Bool;
    if (prim == PT::String) return XamlSemanticPropKind::String;
    const std::string shortType = StripTypeNamespace(rawTypeName);
    if (prim == PT::Enum || (!shortType.empty() && knownEnums.count(shortType) > 0u)) {
        return XamlSemanticPropKind::Enum;
    }
    if (shortType == "float" || shortType == "double") return XamlSemanticPropKind::Float;
    if (shortType == "int" || shortType == "long" || shortType == "short") return XamlSemanticPropKind::Int;
    if (shortType == "bool") return XamlSemanticPropKind::Bool;
    if (shortType == "string") return XamlSemanticPropKind::String;
    if (shortType == "Brush" || shortType == "SolidColorBrush" ||
        shortType == "LinearGradientBrush" || shortType == "RadialGradientBrush" ||
        shortType == "ImageBrush" || shortType == "VisualBrush") {
        return XamlSemanticPropKind::Brush;
    }
    if (shortType == "Thickness") return XamlSemanticPropKind::Thickness;
    if (shortType == "CornerRadius") return XamlSemanticPropKind::CornerRadius;
    if (shortType == "Visibility" || shortType == "Orientation" ||
        shortType == "HorizontalAlignment" || shortType == "VerticalAlignment" ||
        shortType == "Stretch" || shortType == "StretchDirection" ||
        shortType == "ExpandDirection" || shortType == "Dock" ||
        shortType == "ClickMode" || shortType == "SelectionMode" ||
        shortType == "TabStripPlacement" || shortType == "ScrollBarVisibility" ||
        shortType == "TextWrapping" || shortType == "TextAlignment" ||
        shortType == "TextTrimming" || shortType == "CursorKind") {
        return XamlSemanticPropKind::Enum;
    }
    return XamlSemanticPropKind::Object;
}

} // namespace

ScopedXamlSemanticSchema::ScopedXamlSemanticSchema(const XamlSemanticSchema* schema) noexcept
    : prev_(gActiveSemanticSchema) {
    gActiveSemanticSchema = schema;
}

ScopedXamlSemanticSchema::~ScopedXamlSemanticSchema() noexcept {
    gActiveSemanticSchema = prev_;
}

const XamlSemanticSchema* ActiveXamlSemanticSchema() noexcept {
    return gActiveSemanticSchema;
}

void XamlSemanticSchema::IngestPrecompiledModule(
    const realscript::compiler::PrecompiledModuleFrontend& mod) {
    namespace rs_sem = realscript::semantic;
    finalized_ = false;
    auto registerEnum = [&](const rs_sem::TypeSymbol& ts) {
        if (ts.kind == rs_sem::TypeKind::Enum && !ts.name.empty()) {
            enumTypeNames_.insert(ts.name);
        }
    };
    auto ingestMembers = [&](const rs_sem::TypeSymbol& ts) {
        if (ts.name.empty() || ts.delegateType || ts.interfaceType) {
            return;
        }
        auto& info = types_[ts.name];
        if (!ts.moduleName.empty()) info.moduleName = ts.moduleName;
        else if (!mod.name.empty()) info.moduleName = mod.name;
        info.name = ts.name;
        if (ts.kind == rs_sem::TypeKind::Enum) {
            info.isEnum = true;
            return;
        }
        if (!ts.baseTypeName.empty()) {
            info.baseTypeName = StripTypeNamespace(ts.baseTypeName);
        }
        for (const auto& prop : ts.properties) {
            if (prop.accessibility != rs_sem::Accessibility::Public || prop.staticProperty || prop.name.empty()) {
                continue;
            }
            XamlSemanticPropInfo pi;
            pi.name = prop.name;
            pi.typeName = StripTypeNamespace(prop.typeName);
            pi.kind = ClassifyPropKind(prop.type, prop.typeName, enumTypeNames_);
            pi.readable = prop.getter.has_value();
            pi.writable = prop.setter.has_value();
            info.properties[pi.name] = std::move(pi);
        }
        for (const auto& fld : ts.fields) {
            if (fld.accessibility != rs_sem::Accessibility::Public ||
                fld.synthetic || fld.staticField || fld.constField || fld.name.empty()) {
                continue;
            }
            if (info.properties.count(fld.name) > 0u) continue;
            XamlSemanticPropInfo fi;
            fi.name = fld.name;
            fi.typeName = StripTypeNamespace(fld.typeName);
            fi.kind = ClassifyPropKind(fld.type, fld.typeName, enumTypeNames_);
            fi.readable = true;
            fi.writable = !fld.readonlyField;
            info.properties[fi.name] = std::move(fi);
        }
        for (const auto& ev : ts.events) {
            if (ev.accessibility == rs_sem::Accessibility::Public && !ev.name.empty()) {
                info.events.insert(ev.name);
            }
        }
        for (const auto& fn : ts.methods) {
            if (fn.accessibility == rs_sem::Accessibility::Public &&
                fn.staticMethod && fn.name.size() > 3u &&
                aero::str::StartsWith(fn.name, "Set") && fn.parameters.size() == 2u) {
                const std::string pName = fn.name.substr(3u);
                XamlSemanticAttachedSetterInfo asi;
                asi.propName = pName;
                asi.typeName = StripTypeNamespace(fn.parameters[1].typeName);
                asi.kind = ClassifyPropKind(fn.parameters[1].type, fn.parameters[1].typeName, enumTypeNames_);
                info.attachedSetters[pName] = std::move(asi);
            }
        }
    };
    // A lazy frontend owns the symbols. Keep references across the enum and
    // member passes instead of deep-copying inherited methods and properties.
    if (mod.types.empty() && mod.typeLayer) {
        std::vector<rs_sem::SharedTypeRef> symbols;
        symbols.reserve(mod.typeLayer->entryCount());
        mod.typeLayer->forEachType([&](const rs_sem::SharedTypeRef& ref) {
            if (!ref) return;
            registerEnum(*ref);
            symbols.push_back(ref);
        });
        for (const auto& ref : symbols) ingestMembers(*ref);
    } else {
        for (const auto& type : mod.types) registerEnum(type);
        for (const auto& type : mod.types) ingestMembers(type);
    }

    for (const auto& attr : mod.nativeAttributes) {
        const std::string attrShort = StripTypeNamespace(attr.name);
        if (attrShort == "ContentProperty" || attrShort == "ContentPropertyAttribute") {
            const std::string targetShort = StripTypeNamespace(attr.target);
            if (auto it = types_.find(targetShort); it != types_.end() && !attr.arguments.empty()) {
                it->second.contentProperty = attr.arguments[0].value;
            }
        } else if (attrShort == "DefaultBindingMode" || attrShort == "DefaultBindingModeAttribute" ||
                   attrShort == "TwoWayByDefault" || attrShort == "TwoWayByDefaultAttribute") {
            const std::size_t dot = attr.target.rfind('.');
            if (dot != std::string::npos) {
                const std::string ownerShort = StripTypeNamespace(attr.target.substr(0u, dot));
                const std::string propShort = std::string(aero::str::Trim(attr.target.substr(dot + 1u)));
                if (auto it = types_.find(ownerShort); it != types_.end()) {
                    if (auto pit = it->second.properties.find(propShort); pit != it->second.properties.end()) {
                        if (attrShort.find("TwoWay") != std::string::npos) {
                            pit->second.defaultBindingMode = 1;
                        } else if (!attr.arguments.empty()) {
                            pit->second.defaultBindingMode = MapXamlBindingMode(attr.arguments[0].value);
                        }
                    }
                }
            }
        }
    }
}

void XamlSemanticSchema::IngestPrecompiledPack(
    const realscript::compiler::PrecompiledFrontendPack& pack) {
    for (const auto& mod : pack.modules) {
        IngestPrecompiledModule(mod);
    }
}

void XamlSemanticSchema::IngestRawScriptSource(std::string_view content) {
    finalized_ = false;
    std::string currentModule;
    std::string currentClass;
    std::string pendingContentProp;
    int braceDepth = 0;
    int classBraceDepth = -1;

    std::istringstream iss{std::string(content)};
    std::string line;
    while (std::getline(iss, line)) {
        std::string_view t = aero::str::Trim(line);
        if (const std::size_t cmt = t.find("//"); cmt != std::string_view::npos) {
            t = aero::str::Trim(t.substr(0u, cmt));
        }
        if (t.empty()) continue;

        if (aero::str::StartsWith(t, "module ") && currentClass.empty()) {
            const std::size_t semi = t.find(';');
            if (semi != std::string_view::npos) {
                currentModule = std::string(aero::str::Trim(t.substr(7u, semi - 7u)));
            }
        }
        if (t.front() == '[' && t.find("ContentProperty") != std::string_view::npos) {
            const std::size_t q1 = t.find('"');
            const std::size_t q2 = (q1 != std::string_view::npos) ? t.find('"', q1 + 1u) : std::string_view::npos;
            if (q1 != std::string_view::npos && q2 != std::string_view::npos) {
                pendingContentProp = std::string(t.substr(q1 + 1u, q2 - q1 - 1u));
            }
        }

        if (currentClass.empty()) {
            if (const std::size_t enumPos = t.find("public enum "); enumPos != std::string_view::npos) {
                std::string_view rest = aero::str::Trim(t.substr(enumPos + 12u));
                std::size_t end = 0u;
                while (end < rest.size() && (std::isalnum(static_cast<unsigned char>(rest[end])) || rest[end] == '_')) {
                    ++end;
                }
                if (end > 0u) {
                    const std::string ename(rest.substr(0u, end));
                    enumTypeNames_.insert(ename);
                    auto& ei = types_[ename];
                    ei.moduleName = currentModule;
                    ei.name = ename;
                    ei.isEnum = true;
                }
            } else if (t.find("class ") != std::string_view::npos &&
                       (aero::str::StartsWith(t, "public ") || aero::str::StartsWith(t, "internal "))) {
                const std::size_t clsKw = t.find("class ");
                std::string_view rest = aero::str::Trim(t.substr(clsKw + 6u));
                std::size_t nameEnd = 0u;
                while (nameEnd < rest.size() &&
                       (std::isalnum(static_cast<unsigned char>(rest[nameEnd])) || rest[nameEnd] == '_')) {
                    ++nameEnd;
                }
                if (nameEnd > 0u) {
                    currentClass = std::string(rest.substr(0u, nameEnd));
                    auto& ci = types_[currentClass];
                    if (ci.moduleName.empty()) ci.moduleName = currentModule;
                    ci.name = currentClass;
                    if (!pendingContentProp.empty()) {
                        ci.contentProperty = std::move(pendingContentProp);
                        pendingContentProp.clear();
                    }
                    if (const std::size_t colon = rest.find(':', nameEnd); colon != std::string_view::npos) {
                        std::string_view basePart = aero::str::Trim(rest.substr(colon + 1u));
                        std::size_t bEnd = 0u;
                        while (bEnd < basePart.size() && basePart[bEnd] != '{' && basePart[bEnd] != ',') {
                            ++bEnd;
                        }
                        const std::string baseShort = StripTypeNamespace(basePart.substr(0u, bEnd));
                        if (!baseShort.empty()) {
                            ci.baseTypeName = baseShort;
                        }
                    }
                    classBraceDepth = braceDepth + 1;
                }
            }
        } else if (braceDepth == classBraceDepth && aero::str::StartsWith(t, "public ")) {
            auto& ci = types_[currentClass];
            std::string_view rest = aero::str::Trim(t.substr(7u));
            if (aero::str::StartsWith(rest, "event ")) {
                rest = aero::str::Trim(rest.substr(6u));
                const std::size_t sp = rest.find(' ');
                if (sp != std::string_view::npos) {
                    std::string_view evRest = aero::str::Trim(rest.substr(sp + 1u));
                    std::size_t evEnd = 0u;
                    while (evEnd < evRest.size() &&
                           (std::isalnum(static_cast<unsigned char>(evRest[evEnd])) || evRest[evEnd] == '_')) {
                        ++evEnd;
                    }
                    if (evEnd > 0u) {
                        ci.events.insert(std::string(evRest.substr(0u, evEnd)));
                    }
                }
            } else if (!aero::str::StartsWith(rest, "static ") &&
                       !aero::str::StartsWith(rest, "const ") &&
                       !aero::str::StartsWith(rest, "override ") &&
                       !aero::str::StartsWith(rest, "virtual ") &&
                       rest.find('(') == std::string_view::npos) {
                const std::size_t sp = rest.find(' ');
                if (sp != std::string_view::npos) {
                    const std::string typeTok = StripTypeNamespace(rest.substr(0u, sp));
                    std::string_view namePart = aero::str::Trim(rest.substr(sp + 1u));
                    std::size_t nEnd = 0u;
                    while (nEnd < namePart.size() &&
                           (std::isalnum(static_cast<unsigned char>(namePart[nEnd])) || namePart[nEnd] == '_')) {
                        ++nEnd;
                    }
                    if (nEnd > 0u && typeTok != "class" && typeTok != "enum" && typeTok != "delegate") {
                        const std::string mName(namePart.substr(0u, nEnd));
                        if (mName != currentClass && ci.properties.count(mName) == 0u) {
                            XamlSemanticPropInfo pi;
                            pi.name = mName;
                            pi.typeName = typeTok;
                            pi.kind = ClassifyPropKind(
                                realscript::semantic::PrimitiveType::Error, typeTok, enumTypeNames_);
                            pi.readable = true;
                            pi.writable = true;
                            ci.properties[mName] = std::move(pi);
                        }
                    }
                }
            }
        }

        for (char c : t) {
            if (c == '{') ++braceDepth;
            else if (c == '}') {
                --braceDepth;
                if (!currentClass.empty() && braceDepth < classBraceDepth) {
                    currentClass.clear();
                    classBraceDepth = -1;
                }
            }
        }
    }
}

void XamlSemanticSchema::FinalizeHierarchy() {
    if (finalized_) return;
    // Re-classify any properties whose enum declaration appeared later in the module
    for (auto& [tName, tInfo] : types_) {
        for (auto& [pName, pInfo] : tInfo.properties) {
            if (pInfo.kind == XamlSemanticPropKind::Object &&
                !pInfo.typeName.empty() && enumTypeNames_.count(pInfo.typeName) > 0u) {
                pInfo.kind = XamlSemanticPropKind::Enum;
            }
        }
        for (auto& [pName, aInfo] : tInfo.attachedSetters) {
            if (aInfo.kind == XamlSemanticPropKind::Object &&
                !aInfo.typeName.empty() && enumTypeNames_.count(aInfo.typeName) > 0u) {
                aInfo.kind = XamlSemanticPropKind::Enum;
            }
        }
    }

    auto resolveTypeChain = [&](XamlSemanticTypeInfo& leaf) {
        std::vector<std::string> chain;
        std::unordered_set<std::string> visited;
        std::string cur = leaf.name;
        while (!cur.empty() && visited.insert(cur).second) {
            chain.push_back(cur);
            if (cur == "UIElement" || cur == "FrameworkElement" || cur == "CustomDrawElement" ||
                cur == "Decorator" || cur == "Border" || cur == "TextBlock" || cur == "Image") {
                leaf.isUIElement = true;
            }
            if (cur == "Control") {
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "ContentControl" || cur == "UserControl" || cur == "Page" ||
                cur == "Window" || cur == "ScrollViewer" || cur == "ButtonBase" ||
                cur == "Button" || cur == "ToggleButton" || cur == "Label" || cur == "ToolTip") {
                leaf.isContentControl = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "HeaderedContentControl" || cur == "GroupBox" ||
                cur == "Expander" || cur == "TabItem") {
                leaf.isHeaderedContentControl = true;
                leaf.isContentControl = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "ItemsControl" || cur == "HeaderedItemsControl" ||
                cur == "Selector" || cur == "ListBox" || cur == "ListView" ||
                cur == "ComboBox" || cur == "TabControl" || cur == "TreeView" || cur == "MenuBase") {
                leaf.isItemsControl = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "Panel" || cur == "Grid" || cur == "StackPanel" ||
                cur == "Canvas" || cur == "DockPanel" || cur == "WrapPanel" || cur == "UniformGrid") {
                leaf.isPanel = true;
                leaf.isUIElement = true;
            }
            if (cur == "Shape" || cur == "Path" || cur == "Rectangle" || cur == "Ellipse" || cur == "Line") {
                leaf.isShape = true;
                leaf.isUIElement = true;
            }
            if (cur == "RangeBase" || cur == "Slider" || cur == "ProgressBar" || cur == "ScrollBar") {
                leaf.isRangeBase = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "ToggleButton" || cur == "CheckBox" || cur == "RadioButton") {
                leaf.isToggleButton = true;
                leaf.isContentControl = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "SelectableItem" || cur == "ListBoxItem" ||
                cur == "ComboBoxItem" || cur == "ListViewItem") {
                leaf.isSelectableItem = true;
                leaf.isContentControl = true;
                leaf.isControl = true;
                leaf.isUIElement = true;
            }
            if (cur == "Selector" || cur == "ListBox" || cur == "ListView" ||
                cur == "ComboBox" || cur == "TabControl") {
                leaf.isSelector = true;
            }

            const auto it = types_.find(cur);
            if (it == types_.end() || it->second.baseTypeName.empty()) {
                break;
            }
            cur = it->second.baseTypeName;
        }
        // Inherit base properties, events, and contentProperty from ancestors (without overwriting overrides)
        for (std::size_t i = 1u; i < chain.size(); ++i) {
            const auto ancIt = types_.find(chain[i]);
            if (ancIt == types_.end()) continue;
            const auto& anc = ancIt->second;
            if (leaf.contentProperty.empty() && !anc.contentProperty.empty()) {
                leaf.contentProperty = anc.contentProperty;
            }
            for (const auto& [pn, pv] : anc.properties) {
                leaf.properties.emplace(pn, pv);
            }
            for (const auto& ev : anc.events) {
                leaf.events.insert(ev);
            }
        }
    };

    for (auto& [name, info] : types_) {
        if (!info.isEnum) {
            resolveTypeChain(info);
        }
    }
    finalized_ = true;
}

const XamlSemanticTypeInfo* XamlSemanticSchema::FindType(std::string_view typeName) const noexcept {
    if (typeName.empty()) return nullptr;
    const std::string key = StripTypeNamespace(typeName);
    const auto it = types_.find(key);
    return (it != types_.end()) ? &it->second : nullptr;
}

const XamlSemanticPropInfo* XamlSemanticSchema::FindProperty(
    std::string_view typeName,
    std::string_view propName) const noexcept {
    const auto* ti = FindType(typeName);
    if (!ti) return nullptr;
    const auto pit = ti->properties.find(std::string(propName));
    return (pit != ti->properties.end()) ? &pit->second : nullptr;
}

const XamlSemanticAttachedSetterInfo* XamlSemanticSchema::FindAttachedSetter(
    std::string_view ownerType,
    std::string_view propName) const noexcept {
    const auto* ti = FindType(ownerType);
    if (!ti) return nullptr;
    const auto ait = ti->attachedSetters.find(std::string(propName));
    return (ait != ti->attachedSetters.end()) ? &ait->second : nullptr;
}

bool XamlSemanticSchema::HasEvent(std::string_view typeName, std::string_view eventName) const noexcept {
    const auto* ti = FindType(typeName);
    if (!ti) return false;
    return ti->events.count(std::string(eventName)) > 0u;
}

float ParseXamlDurationSeconds(std::string_view raw) {
    std::string_view s = aero::str::Trim(raw);
    if (s.empty() || aero::str::EqualsIgnoreCase(s, "Automatic") ||
        aero::str::EqualsIgnoreCase(s, "Forever")) {
        return 0.3f;
    }
    if (s.size() >= 2u &&
        (s[s.size() - 2u] == 'm' || s[s.size() - 2u] == 'M') &&
        (s[s.size() - 1u] == 's' || s[s.size() - 1u] == 'S')) {
        float ms = 0.0f;
        if (aero::str::TryParseFloat32(s.substr(0, s.size() - 2u), ms)) {
            return ms * 0.001f;
        }
    }
    if (s.back() == 's' || s.back() == 'S') {
        float sec = 0.0f;
        if (aero::str::TryParseFloat32(s.substr(0, s.size() - 1u), sec)) {
            return sec;
        }
    }
    float daySeconds = 0.0f;
    const std::size_t firstColon = s.find(':');
    if (firstColon != std::string_view::npos) {
        const std::size_t dotBeforeColon = s.substr(0, firstColon).find('.');
        if (dotBeforeColon != std::string_view::npos) {
            float days = 0.0f;
            if (aero::str::TryParseFloat32(s.substr(0, dotBeforeColon), days)) {
                daySeconds = days * 86400.0f;
            }
            s = s.substr(dotBeforeColon + 1u);
        }
    }
    std::vector<float> parts;
    std::size_t start = 0u;
    while (start <= s.size()) {
        std::size_t colon = s.find(':', start);
        if (colon == std::string_view::npos) {
            colon = s.size();
        }
        float v = 0.0f;
        if (!aero::str::TryParseFloat32(s.substr(start, colon - start), v)) {
            return 0.3f;
        }
        parts.push_back(v);
        if (colon == s.size()) {
            break;
        }
        start = colon + 1u;
    }
    if (parts.size() == 1u) return daySeconds + parts[0];
    if (parts.size() == 2u) return daySeconds + parts[0] * 60.0f + parts[1];
    if (parts.size() >= 3u) return daySeconds + parts[0] * 3600.0f + parts[1] * 60.0f + parts[2];
    return 0.3f;
}

std::string NormalizeGradientStopPath(std::string_view s) {
    int stopIdx = -1;
    if (s.find("[0]") != std::string_view::npos) stopIdx = 0;
    else if (s.find("[1]") != std::string_view::npos) stopIdx = 1;
    else if (s.find("[2]") != std::string_view::npos) stopIdx = 2;
    else if (s.find("[3]") != std::string_view::npos) stopIdx = 3;
    if (stopIdx < 0) {
        return "Unsupported.GradientStop";
    }
    const std::string idxStr = std::to_string(stopIdx);
    if (s.find("OpacityMask") != std::string_view::npos) {
        if (s.find("Offset") != std::string_view::npos) {
            return "OpacityMask.Stop" + idxStr + ".Offset";
        }
        return "Unsupported.GradientStop";
    }
    const bool isStroke =
        s.find("Shape.Stroke") != std::string_view::npos ||
        s.find("Stroke.") != std::string_view::npos ||
        s.find("BorderBrush") != std::string_view::npos;
    const std::string prefix = isStroke ? "Stroke.Stop" : "Fill.Stop";
    if (s.find("Color") != std::string_view::npos) {
        return prefix + idxStr + "Color";
    }
    if (s.find("Offset") != std::string_view::npos) {
        return prefix + idxStr + "Offset";
    }
    return "Unsupported.GradientStop";
}

std::string NormalizeAnimationTargetPropertyPath(std::string_view raw) {
    std::string_view s = aero::str::Trim(raw);
    if (s.empty()) { return "Opacity"; }
    if (s == "Opacity" || s == "Width" || s == "Height" || s == "MinWidth" ||
        s == "MinHeight" || s == "Fill.Color" || s == "Stroke.Color" ||
        s == "Background.Color" || s == "Foreground.Color" ||
        s == "Foreground.Opacity" || s == "Fill.Opacity" || s == "Stroke.Opacity") {
        return std::string(s);
    }
    if (s.find("SolidColorBrush.Color") != std::string_view::npos) {
        if (s.find("Fill") != std::string_view::npos) return "Fill.Color";
        if (s.find("Stroke") != std::string_view::npos) return "Stroke.Color";
        if (s.find("Foreground") != std::string_view::npos) return "Foreground.Color";
        if (s.find("BorderBrush") != std::string_view::npos) return "BorderBrush.Color";
        return "Background.Color";
    }
    if (s.find("DropShadowEffect.Opacity") != std::string_view::npos ||
        s.find("Effect.Opacity") != std::string_view::npos ||
        s.find("Effect).(DropShadowEffect.Opacity") != std::string_view::npos ||
        s == "EffectOpacity") {
        return "EffectOpacity";
    }
    if (s.find("Brush.Opacity") != std::string_view::npos || s == "BrushOpacity") {
        if (s.find("Foreground") != std::string_view::npos) {
            return "Foreground.Opacity";
        }
        if (s.find("BorderBrush") != std::string_view::npos) {
            return "BorderBrush.Opacity";
        }
        if (s.find("Shape.Stroke") != std::string_view::npos ||
            s.find("(Stroke)") != std::string_view::npos ||
            s.find("Stroke.") != std::string_view::npos) {
            return "Stroke.Opacity";
        }
        if (s.find("Shape.Fill") != std::string_view::npos ||
            s.find("(Fill)") != std::string_view::npos ||
            s.find("Fill.") != std::string_view::npos) {
            return "Fill.Opacity";
        }
        return "BrushOpacity";
    }
    if (s.find("BlurEffect.Radius") != std::string_view::npos || s == "Radius" || s == "BlurRadius") {
        return "EffectRadius";
    }
    if (s.find("RelativeTransform") != std::string_view::npos) {
        const std::string prefix = (s.find("Fill") != std::string_view::npos)
            ? "Fill."
            : ((s.find("Stroke") != std::string_view::npos)
                ? "Stroke."
                : ((s.find("Foreground") != std::string_view::npos) ? "Foreground." : "Background."));
        if (s.find(".X") != std::string_view::npos || s.find("TranslateX") != std::string_view::npos) {
            return prefix + "RelativeTransform.X";
        }
        if (s.find(".Y") != std::string_view::npos || s.find("TranslateY") != std::string_view::npos) {
            return prefix + "RelativeTransform.Y";
        }
    }
    if (s.find("LayoutTransform") != std::string_view::npos) {
        if (s.find("ScaleX") != std::string_view::npos) return "LayoutTransform.ScaleX";
        if (s.find("ScaleY") != std::string_view::npos) return "LayoutTransform.ScaleY";
        if (s.find("AngleX") != std::string_view::npos || s.find("SkewX") != std::string_view::npos) {
            return "LayoutTransform.SkewX";
        }
        if (s.find("AngleY") != std::string_view::npos || s.find("SkewY") != std::string_view::npos) {
            return "LayoutTransform.SkewY";
        }
        if (s.find("Angle") != std::string_view::npos || s.find("Rotation") != std::string_view::npos) {
            return "LayoutTransform.Angle";
        }
    }
    if (s.find("PlasmaBrush.") != std::string_view::npos) {
        const std::string prefix = (s.find("Background") != std::string_view::npos) ? "Background." : "Fill.";
        if (s.find("PlasmaBrush.Time") != std::string_view::npos) return prefix + "PlasmaTime";
        if (s.find("PlasmaBrush.Seed") != std::string_view::npos) return prefix + "PlasmaSeed";
        if (s.find("PlasmaBrush.Color") != std::string_view::npos) return prefix + "PlasmaColor";
        if (s.find("PlasmaBrush.ScaleX") != std::string_view::npos) return prefix + "PlasmaScaleX";
        if (s.find("PlasmaBrush.ScaleY") != std::string_view::npos) return prefix + "PlasmaScaleY";
    }
    if (s.find("Transform3D") != std::string_view::npos || s.find("CompositeTransform3D") != std::string_view::npos) {
        if (s.find("RotationX") != std::string_view::npos) return "Rot3DX";
        if (s.find("RotationY") != std::string_view::npos) return "Rot3DY";
        if (s.find("RotationZ") != std::string_view::npos) return "Rot3DZ";
        if (s.find("TranslateX") != std::string_view::npos || s.find("Translation3DX") != std::string_view::npos) return "Trans3DX";
        if (s.find("TranslateY") != std::string_view::npos || s.find("Translation3DY") != std::string_view::npos) return "Trans3DY";
        if (s.find("TranslateZ") != std::string_view::npos || s.find("Translation3DZ") != std::string_view::npos) return "Trans3DZ";
        if (s.find("ScaleX") != std::string_view::npos || s.find("Scale3DX") != std::string_view::npos) return "Scale3DX";
        if (s.find("ScaleY") != std::string_view::npos || s.find("Scale3DY") != std::string_view::npos) return "Scale3DY";
        if (s.find("ScaleZ") != std::string_view::npos || s.find("Scale3DZ") != std::string_view::npos) return "Scale3DZ";
        if (s.find("CenterX") != std::string_view::npos) return "Transform3D.CenterX";
        if (s.find("CenterY") != std::string_view::npos) return "Transform3D.CenterY";
        if (s.find("CenterZ") != std::string_view::npos) return "Transform3D.CenterZ";
    }
    if (s.find("ScaleTransform.ScaleX") != std::string_view::npos || s.find("ScaleX") != std::string_view::npos) {
        return "ScaleX";
    }
    if (s.find("ScaleTransform.ScaleY") != std::string_view::npos || s.find("ScaleY") != std::string_view::npos) {
        return "ScaleY";
    }
    if (s.find("RotateTransform.Angle") != std::string_view::npos || s == "Angle") {
        return "Rotation";
    }
    if (s.find("SkewTransform.AngleX") != std::string_view::npos || s.find("AngleX") != std::string_view::npos) {
        return "SkewX";
    }
    if (s.find("SkewTransform.AngleY") != std::string_view::npos || s.find("AngleY") != std::string_view::npos) {
        return "SkewY";
    }
    if (s.find("TranslateTransform.X") != std::string_view::npos || aero::str::EndsWith(s, ".X)")) {
        return "TranslateX";
    }
    if (s.find("TranslateTransform.Y") != std::string_view::npos || aero::str::EndsWith(s, ".Y)")) {
        return "TranslateY";
    }
    if (s.find("PlaneProjection.RotationX") != std::string_view::npos || s.find("RotationX") != std::string_view::npos) {
        return "Rot3DX";
    }
    if (s.find("PlaneProjection.RotationY") != std::string_view::npos || s.find("RotationY") != std::string_view::npos) {
        return "Rot3DY";
    }
    if (s.find("PlaneProjection.RotationZ") != std::string_view::npos || s.find("RotationZ") != std::string_view::npos) {
        return "Rot3DZ";
    }
    if (s.find("GlobalOffsetX") != std::string_view::npos || s.find("LocalOffsetX") != std::string_view::npos ||
        s.find("Translation3DX") != std::string_view::npos) {
        return "Trans3DX";
    }
    if (s.find("GlobalOffsetY") != std::string_view::npos || s.find("LocalOffsetY") != std::string_view::npos ||
        s.find("Translation3DY") != std::string_view::npos) {
        return "Trans3DY";
    }
    if (s.find("GlobalOffsetZ") != std::string_view::npos || s.find("LocalOffsetZ") != std::string_view::npos ||
        s.find("TranslateZ") != std::string_view::npos || s.find("Translation3DZ") != std::string_view::npos) {
        return "Trans3DZ";
    }
    if (s.find("PathFigure.Segments") != std::string_view::npos && s.find(".Point") != std::string_view::npos) {
        int figIdx = 0;
        if (const std::size_t fp = s.find("Figures)["); fp != std::string_view::npos) {
            figIdx = std::max(0, static_cast<int>(std::strtol(std::string(s.substr(fp + 9u)).c_str(), nullptr, 10)));
        }
        int segIdx = 0;
        if (const std::size_t sp = s.find("Segments)["); sp != std::string_view::npos) {
            segIdx = std::max(0, static_cast<int>(std::strtol(std::string(s.substr(sp + 10u)).c_str(), nullptr, 10)));
        }
        return "Data.Fig" + std::to_string(figIdx) + ".Seg" + std::to_string(segIdx) + ".Point";
    }
    if (s.find("GradientStops") != std::string_view::npos ||
        s.find("GradientStop.") != std::string_view::npos ||
        s.find("OpacityMask") != std::string_view::npos) {
        return NormalizeGradientStopPath(s);
    }
    if (s.front() == '(' && s.back() == ')' && s.size() > 2u) {
        std::string_view inner = s.substr(1, s.size() - 2u);
        const std::size_t dot = inner.rfind('.');
        if (dot != std::string_view::npos) {
            return std::string(inner.substr(dot + 1u));
        }
        return std::string(inner);
    }
    return std::string(s);
}

int MapXamlEasingKind(std::string_view name) noexcept {
    if (aero::str::StartsWith(name, "Quadratic")) return 1;
    if (aero::str::StartsWith(name, "Cubic")) return 2;
    if (aero::str::StartsWith(name, "Quartic")) return 3;
    if (aero::str::StartsWith(name, "Quintic")) return 4;
    if (aero::str::StartsWith(name, "Sine")) return 5;
    if (aero::str::StartsWith(name, "Circle")) return 6;
    if (aero::str::StartsWith(name, "Exponential")) return 7;
    if (aero::str::StartsWith(name, "Back")) return 8;
    if (aero::str::StartsWith(name, "Bounce")) return 9;
    if (aero::str::StartsWith(name, "Elastic")) return 10;
    if (aero::str::StartsWith(name, "Power")) return 2;
    return 0;
}

int MapXamlEasingMode(std::string_view mode) noexcept {
    if (aero::str::EqualsIgnoreCase(mode, "EaseIn")) return 1;
    if (aero::str::EqualsIgnoreCase(mode, "EaseInOut")) return 2;
    return 0;
}

int MapXamlBindingMode(std::string_view mode) noexcept {
    if (aero::str::EqualsIgnoreCase(mode, "TwoWay")) return 1;
    if (aero::str::EqualsIgnoreCase(mode, "OneTime")) return 2;
    if (aero::str::EqualsIgnoreCase(mode, "OneWayToSource")) return 3;
    return 0;
}

int ResolveDefaultBindingMode(std::string_view targetType, std::string_view propName) noexcept {
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, propName);
            pi != nullptr && pi->defaultBindingMode >= 0) {
            return pi->defaultBindingMode;
        }
    }
    if ((targetType == "TextBox" && propName == "Text") ||
        (targetType == "PasswordBox" && propName == "Password") ||
        (IsXamlRangeBaseType(targetType) && propName == "Value") ||
        (IsXamlToggleButtonType(targetType) && propName == "IsChecked") ||
        (IsXamlSelectorType(targetType) &&
         (propName == "SelectedItem" || propName == "SelectedIndex" || propName == "SelectedValue"))) {
        return 1;
    }
    return 0;
}

const char* LookupXamlEnumType(std::string_view propName) {
    static const std::unordered_map<std::string_view, const char*> kEnumProps = {
        {"Visibility", "Visibility"},
        {"Orientation", "Orientation"},
        {"HorizontalAlignment", "HorizontalAlignment"},
        {"VerticalAlignment", "VerticalAlignment"},
        {"HorizontalContentAlignment", "HorizontalAlignment"},
        {"VerticalContentAlignment", "VerticalAlignment"},
        {"Stretch", "Stretch"},
        {"StretchDirection", "StretchDirection"},
        {"ExpandDirection", "ExpandDirection"},
        {"Dock", "Dock"},
        {"ClickMode", "ClickMode"},
        {"SelectionMode", "SelectionMode"},
        {"TabStripPlacement", "TabStripPlacement"},
        {"HorizontalScrollBarVisibility", "ScrollBarVisibility"},
        {"VerticalScrollBarVisibility", "ScrollBarVisibility"},
        {"TextWrapping", "TextWrapping"},
        {"TextAlignment", "TextAlignment"},
        {"TextTrimming", "TextTrimming"},
        {"Cursor", "CursorKind"}
    };
    const auto it = kEnumProps.find(propName);
    return (it != kEnumProps.end()) ? it->second : nullptr;
}

std::string LookupXamlEnumTypeFor(std::string_view targetType, std::string_view propName) {
    if (const char* builtin = LookupXamlEnumType(propName)) {
        return std::string(builtin);
    }
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, propName);
            pi != nullptr && pi->kind == XamlSemanticPropKind::Enum && !pi->typeName.empty()) {
            return pi->typeName;
        }
    }
    return {};
}

bool IsXamlFloatProperty(std::string_view prop) {
    static const std::unordered_set<std::string_view> kFloatProps = {
        "Width", "Height", "MinWidth", "MaxWidth", "MinHeight", "MaxHeight",
        "FontSize", "Opacity", "SelectionOpacity", "Spacing", "Minimum", "Maximum", "Value",
        "SmallChange", "LargeChange", "StrokeThickness", "RadiusX", "RadiusY",
        "X1", "Y1", "X2", "Y2", "CenterX", "CenterY", "Radius", "BlurRadius",
        "ShadowDepth", "Direction", "Angle", "AngleX", "AngleY", "ScaleX", "ScaleY",
        "LineHeight", "CharacterSpacing",
        "ViewportSize", "MaxDropDownHeight", "HorizontalOffset", "VerticalOffset",
        "OffsetX", "OffsetY", "Spread", "ItemWidth", "ItemHeight"
    };
    return kFloatProps.count(prop) > 0;
}

bool IsXamlIntProperty(std::string_view prop) {
    static const std::unordered_set<std::string_view> kIntProps = {
        "ZIndex", "MaxLines", "TabIndex", "SelectedIndex", "Rows", "Columns", "FirstColumn", "MaxLength"
    };
    return kIntProps.count(prop) > 0;
}

bool IsXamlBoolProperty(std::string_view prop) {
    static const std::unordered_set<std::string_view> kBoolProps = {
        "IsEnabled", "IsHitTestVisible", "Focusable", "ClipToBounds", "IsChecked",
        "IsThreeState", "IsExpanded", "IsSelected", "IsReadOnly", "LastChildFill",
        "IsOpen", "IsCheckable", "IsDefault", "IsCancel", "ShowGridLines",
        "StaysOpen", "IsEditable",
        "IsDirectionReversed", "IsTabStop", "IsMouseOver", "IsPressed", "IsDragging",
        "IsFocused", "IsKeyboardFocused", "HasItems", "IsDropDownOpen", "CanContentScroll",
        "Inside", "IsItemsHost"
    };
    return kBoolProps.count(prop) > 0;
}

bool IsXamlThicknessProperty(std::string_view prop) noexcept {
    return prop == "Margin" || prop == "Padding" || prop == "BorderThickness";
}

bool IsXamlThicknessPropertyFor(std::string_view targetType, std::string_view prop) noexcept {
    if (IsXamlThicknessProperty(prop)) return true;
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::Thickness;
        }
    }
    return false;
}

bool IsXamlCornerRadiusPropertyFor(std::string_view targetType, std::string_view prop) noexcept {
    if (prop == "CornerRadius") return true;
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::CornerRadius;
        }
    }
    return false;
}

bool IsXamlBrushProperty(std::string_view prop) noexcept {
    return prop == "Background" || prop == "Foreground" || prop == "BorderBrush" ||
           prop == "Fill" || prop == "Stroke" || prop == "CaretBrush" ||
           prop == "SelectionBrush" || prop == "Brush" || prop == "OpacityMask";
}

bool IsXamlBrushPropertyFor(std::string_view targetType, std::string_view prop) noexcept {
    if (IsXamlBrushProperty(prop)) return true;
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::Brush;
        }
    }
    return false;
}

bool IsXamlBrushElementTag(std::string_view tagName) noexcept {
    return tagName == "SolidColorBrush" ||
           tagName == "LinearGradientBrush" ||
           tagName == "RadialGradientBrush" ||
           tagName == "ImageBrush" ||
           tagName == "VisualBrush";
}

bool IsXamlEventAttribute(std::string_view prop) {
    static const std::unordered_set<std::string_view> kEvents = {
        "Click", "Loaded", "Unloaded", "Checked", "Unchecked", "Indeterminate",
        "SelectionChanged", "TextChanged", "ValueChanged", "GotFocus", "LostFocus",
        "KeyDown", "KeyUp", "MouseDown", "MouseUp", "MouseEnter", "MouseLeave",
        "MouseLeftButtonDown", "MouseLeftButtonUp", "MouseRightButtonDown",
        "MouseRightButtonUp", "MouseMiddleButtonDown", "MouseMiddleButtonUp",
        "MouseMove", "RequestNavigate", "Expanded",
        "Collapsed", "Opened", "Closed", "DragDelta", "PasswordChanged", "MotionEvent"
    };
    return kEvents.count(prop) > 0;
}

bool IsXamlEventAttributeFor(std::string_view targetType, std::string_view prop) {
    if (IsXamlEventAttribute(prop)) return true;
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        return gActiveSemanticSchema->HasEvent(targetType, prop);
    }
    return false;
}

bool IsXamlDirectUIProperty(std::string_view prop) {
    static const std::unordered_set<std::string_view> kProps = {
        "Width", "Height", "MinWidth", "MaxWidth", "MinHeight", "MaxHeight",
        "Margin", "Padding", "HorizontalAlignment", "VerticalAlignment",
        "HorizontalContentAlignment", "VerticalContentAlignment",
        "Visibility", "Opacity", "IsEnabled", "IsHitTestVisible", "Focusable",
        "ClipToBounds", "ZIndex", "Background", "Foreground", "BorderBrush",
        "BorderThickness", "CornerRadius", "Text", "FontSize", "FontFamily", "FontWeight",
        "TextWrapping", "TextAlignment", "TextTrimming", "Orientation", "Spacing",
        "Stretch", "StretchDirection", "ExpandDirection", "Source", "Data",
        "Fill", "Stroke", "StrokeThickness", "StrokeDashArray", "StrokeDashCap",
        "StrokeStartLineCap", "StrokeEndLineCap", "CaretBrush", "RadiusX", "RadiusY",
        "X1", "Y1", "X2", "Y2", "Minimum", "Maximum", "Value", "SmallChange",
        "LargeChange", "IsChecked", "IsThreeState", "IsExpanded", "IsSelected",
        "IsReadOnly", "LastChildFill", "SelectedIndex", "SelectionMode",
        "Placeholder", "IsCheckable", "TabStripPlacement",
        "HorizontalScrollBarVisibility", "VerticalScrollBarVisibility",
        "RenderTransform", "LayoutTransform", "RenderTransformOrigin", "Effect", "OpacityMask", "Style",
        "ShowGridLines", "Rows", "Columns", "FirstColumn",
        "Password", "PasswordChar",
        "LineHeight", "CharacterSpacing", "MaxLines",
        "IsDirectionReversed", "IsTabStop", "TabIndex", "ViewportSize", "MaxDropDownHeight",
        "FontStyle", "IsItemsHost", "FlowDirection", "ItemWidth", "ItemHeight", "Cursor",
        "Artboard", "StateMachine", "IsPaused", "Speed",
        "TargetNode", "FollowRotation", "FollowScale", "OffsetX", "OffsetY",
        "CameraX", "CameraY", "CameraZoom", "CameraRotation"
    };
    return kProps.count(prop) > 0;
}

bool IsXamlContentControlType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kCC = {
        "ContentControl", "HeaderedContentControl", "Window", "Page",
        "UserControl", "ScrollViewer", "ButtonBase", "Button",
        "RepeatButton", "ToggleButton", "CheckBox", "RadioButton", "GroupBox",
        "Expander", "TabItem", "MenuItem", "ListBoxItem", "ComboBoxItem",
        "ListViewItem", "StatusBarItem", "ToolTip", "Label", "GridViewColumnHeader"
    };
    if (kCC.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isContentControl;
        }
    }
    return false;
}

bool IsXamlItemsControlType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kIC = {
        "ItemsControl", "HeaderedItemsControl", "Selector", "ListBox", "ListView",
        "ComboBox", "TabControl", "Menu", "MenuItem", "ContextMenu",
        "ToolBar", "StatusBar", "TreeView", "TreeViewItem"
    };
    if (kIC.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isItemsControl;
        }
    }
    return false;
}

bool IsXamlPanelType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kPanels = {
        "Panel", "Grid", "StackPanel", "VirtualizingStackPanel", "VirtualizingUniformGrid",
        "VirtualizingWrapGrid", "TabPanel", "ToolBarPanel", "DockPanel", "WrapPanel",
        "ToolBarOverflowPanel", "UniformGrid", "Canvas", "MotionStage"
    };
    if (kPanels.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isPanel;
        }
    }
    return false;
}

bool IsXamlShapeType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kShapes = {
        "Shape", "Rectangle", "Ellipse", "Line", "Path", "Polygon", "Polyline"
    };
    if (kShapes.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isShape;
        }
    }
    return false;
}

bool IsXamlRangeBaseType(std::string_view typeName) noexcept {
    if (typeName == "RangeBase" || typeName == "Slider" ||
        typeName == "ProgressBar" || typeName == "ScrollBar") {
        return true;
    }
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isRangeBase;
        }
    }
    return false;
}

bool IsXamlToggleButtonType(std::string_view typeName) noexcept {
    if (typeName == "ToggleButton" || typeName == "CheckBox" || typeName == "RadioButton") {
        return true;
    }
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isToggleButton;
        }
    }
    return false;
}

bool IsXamlSelectableItemType(std::string_view typeName) noexcept {
    if (typeName == "SelectableItem" || typeName == "ListBoxItem" ||
        typeName == "ComboBoxItem" || typeName == "ListViewItem" ||
        typeName == "TabItem" || typeName == "TreeViewItem") {
        return true;
    }
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isSelectableItem;
        }
    }
    return false;
}

bool IsXamlSelectorType(std::string_view typeName) noexcept {
    if (typeName == "Selector" || typeName == "ListBox" ||
        typeName == "ListView" || typeName == "ComboBox" || typeName == "TabControl") {
        return true;
    }
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isSelector;
        }
    }
    return false;
}

bool IsXamlControlType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kControls = {
        "Control", "ContentControl", "HeaderedContentControl", "GroupBox", "Expander",
        "Label", "ToolTip", "Separator", "UserControl", "Page", "Window", "ScrollViewer",
        "ButtonBase", "Button", "RepeatButton", "Hyperlink", "ToggleButton", "CheckBox",
        "RadioButton", "Thumb", "GridSplitter", "RangeBase", "Slider", "ProgressBar",
        "ScrollBar", "TextBoxBase", "TextBox", "PasswordBox", "ItemsControl",
        "HeaderedItemsControl", "SelectableItem", "ListBoxItem", "ComboBoxItem",
        "ListViewItem", "Selector", "ListBox", "ListView", "ComboBox", "TabControl",
        "TabItem", "MenuBase", "Menu", "ContextMenu", "MenuItem", "ToolBar",
        "StatusBar", "StatusBarItem", "TreeView", "TreeViewItem", "GridViewColumnHeader"
    };
    if (kControls.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isControl;
        }
    }
    return false;
}

bool IsXamlNonUIElementType(std::string_view typeName) {
    static const std::unordered_set<std::string_view> kNonUi = {
        "Inline", "Run", "LineBreak", "GridViewColumn", "GridView",
        "RowDefinition", "ColumnDefinition", "Transform", "TranslateTransform",
        "ScaleTransform", "RotateTransform", "SkewTransform", "TransformGroup",
        "Brush", "SolidColorBrush", "LinearGradientBrush", "RadialGradientBrush",
        "ImageBrush", "VisualBrush", "GradientStop", "Effect", "UIEffect", "BlurEffect",
        "DropShadowEffect", "BackdropBlurEffect", "TintEffect", "PixelateEffect",
        "ChromaticAberrationEffect", "DirectionalBlurEffect"
    };
    return kNonUi.count(typeName) > 0;
}

bool IsXamlKnownUIElementType(std::string_view typeName) {
    if (IsXamlControlType(typeName) || IsXamlPanelType(typeName) || IsXamlShapeType(typeName)) {
        return true;
    }
    static const std::unordered_set<std::string_view> kOtherUi = {
        "UIElement", "FrameworkElement", "Decorator", "Border", "BoxShadow",
        "Viewbox", "LayoutScaler", "TextBlock", "Image", "ContentPresenter",
        "ScrollContentPresenter", "Track", "TickBar", "Popup", "CustomDrawElement",
        "GridViewHeaderRowPresenter", "GridViewRowPresenter",
        "MotionView", "MotionInput", "MotionSlot"
    };
    if (kOtherUi.count(typeName) > 0) return true;
    if (gActiveSemanticSchema != nullptr) {
        if (const auto* ti = gActiveSemanticSchema->FindType(typeName)) {
            return ti->isUIElement;
        }
    }
    return false;
}

bool IsXamlCommonUIElementDirectProperty(std::string_view prop) {
    static const std::unordered_set<std::string_view> kBaseProps = {
        "Width", "Height", "MinWidth", "MaxWidth", "MinHeight", "MaxHeight",
        "Margin", "Padding", "HorizontalAlignment", "VerticalAlignment",
        "Visibility", "Opacity", "IsEnabled", "IsHitTestVisible", "Focusable",
        "ClipToBounds", "ZIndex", "TabIndex", "RenderTransform", "LayoutTransform", "RenderTransformOrigin",
        "Effect", "OpacityMask", "Style", "Background", "BorderBrush",
        "BorderThickness", "CornerRadius", "FlowDirection", "Cursor"
    };
    return kBaseProps.count(prop) > 0;
}

bool IsXamlDirectUIPropertyFor(std::string_view targetType, std::string_view prop) {
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            if (pi->writable &&
                (pi->kind == XamlSemanticPropKind::Float ||
                 pi->kind == XamlSemanticPropKind::Int ||
                 pi->kind == XamlSemanticPropKind::Bool ||
                 pi->kind == XamlSemanticPropKind::String ||
                 pi->kind == XamlSemanticPropKind::Brush ||
                 pi->kind == XamlSemanticPropKind::Thickness ||
                 pi->kind == XamlSemanticPropKind::CornerRadius ||
                 pi->kind == XamlSemanticPropKind::Enum)) {
                return true;
            }
        }
    }
    if (!IsXamlDirectUIProperty(prop)) {
        return false;
    }
    if (IsXamlNonUIElementType(targetType)) {
        if (targetType == "Inline" || targetType == "Run" || targetType == "LineBreak") {
            return prop == "Text" || prop == "Foreground" || prop == "FontFamily" ||
                   prop == "FontSize" || prop == "FontWeight" || prop == "FontStyle";
        }
        if (targetType == "GridViewColumn") {
            return prop == "Width";
        }
        return false;
    }
    if (IsXamlCommonUIElementDirectProperty(prop)) {
        return true;
    }
    if (targetType.empty() || !IsXamlKnownUIElementType(targetType)) {
        return false;
    }

    if (prop == "Foreground" || prop == "FontFamily" || prop == "FontSize" || prop == "FontWeight") {
        return IsXamlControlType(targetType) || targetType == "TextBlock" ||
               targetType == "ContentPresenter" || targetType == "ScrollContentPresenter";
    }
    if (prop == "FontStyle") {
        return IsXamlControlType(targetType) || targetType == "TextBlock";
    }
    if (prop == "HorizontalContentAlignment" || prop == "VerticalContentAlignment" ||
        prop == "IsTabStop") {
        return IsXamlControlType(targetType);
    }
    if (prop == "IsItemsHost") return IsXamlPanelType(targetType);
    if (prop == "ShowGridLines") return targetType == "Grid";
    if (prop == "Orientation") {
        return targetType == "StackPanel" || targetType == "VirtualizingStackPanel" ||
               targetType == "VirtualizingWrapGrid" ||
               targetType == "TabPanel" || targetType == "ToolBarPanel" ||
               targetType == "WrapPanel" || targetType == "ToolBarOverflowPanel" ||
               targetType == "ToolBar" || targetType == "Slider" ||
               targetType == "ScrollBar" || targetType == "ProgressBar" ||
               targetType == "Track";
    }
    if (prop == "Spacing") {
        return targetType == "StackPanel" || targetType == "VirtualizingStackPanel" ||
               targetType == "VirtualizingUniformGrid" || targetType == "VirtualizingWrapGrid" ||
               targetType == "TabPanel" || targetType == "ToolBarPanel" ||
               targetType == "WrapPanel" || targetType == "ToolBarOverflowPanel" ||
               targetType == "UniformGrid";
    }
    if (prop == "LastChildFill") return targetType == "DockPanel";
    if (prop == "Rows" || prop == "Columns" || prop == "FirstColumn") {
        return targetType == "UniformGrid" || targetType == "VirtualizingUniformGrid";
    }
    if (prop == "ItemWidth" || prop == "ItemHeight") {
        return targetType == "WrapPanel" || targetType == "VirtualizingWrapGrid";
    }
    if (prop == "Stretch") {
        return targetType == "Viewbox" || targetType == "LayoutScaler" ||
               targetType == "Image" || targetType == "MotionView" || IsXamlShapeType(targetType);
    }
    if (prop == "StretchDirection") {
        return targetType == "Viewbox" || targetType == "LayoutScaler" ||
               targetType == "Image" || targetType == "MotionView";
    }
    if (prop == "Text" || prop == "TextWrapping" || prop == "TextAlignment" || prop == "MaxLines") {
        return targetType == "TextBlock" || targetType == "TextBox";
    }
    if (prop == "TextTrimming" || prop == "LineHeight" || prop == "CharacterSpacing") {
        return targetType == "TextBlock";
    }
    if (prop == "IsReadOnly" || prop == "SelectionOpacity") {
        return targetType == "TextBoxBase" || targetType == "TextBox" || targetType == "PasswordBox";
    }
    if (prop == "Placeholder") {
        return targetType == "TextBoxBase" || targetType == "TextBox" ||
               targetType == "PasswordBox" || targetType == "ComboBox";
    }
    if (prop == "Password" || prop == "PasswordChar") return targetType == "PasswordBox";
    if (prop == "Source") {
        return targetType == "Image" || targetType == "MotionView";
    }
    if (prop == "Artboard" || prop == "StateMachine" || prop == "IsPaused" || prop == "Speed") {
        return targetType == "MotionView";
    }
    if (prop == "TargetNode" || prop == "FollowRotation" || prop == "FollowScale" ||
        prop == "OffsetX" || prop == "OffsetY") {
        return targetType == "MotionSlot";
    }
    if (prop == "CameraX" || prop == "CameraY" || prop == "CameraZoom" || prop == "CameraRotation") {
        return targetType == "MotionStage";
    }
    if (prop == "Data") return targetType == "Path";
    if (prop == "Fill") {
        return IsXamlShapeType(targetType) || targetType == "TickBar";
    }
    if (prop == "Stroke") {
        return IsXamlShapeType(targetType) || targetType == "TextBlock";
    }
    if (prop == "StrokeThickness") {
        return IsXamlShapeType(targetType) || targetType == "TextBlock";
    }
    if (prop == "StrokeDashArray" || prop == "StrokeDashCap" ||
        prop == "StrokeStartLineCap" || prop == "StrokeEndLineCap") {
        return IsXamlShapeType(targetType);
    }
    if (prop == "CaretBrush") {
        return targetType == "TextBoxBase" || targetType == "TextBox" || targetType == "PasswordBox";
    }
    if (prop == "RadiusX" || prop == "RadiusY") return targetType == "Rectangle";
    if (prop == "X1" || prop == "Y1" || prop == "X2" || prop == "Y2") return targetType == "Line";
    if (prop == "Minimum" || prop == "Maximum") {
        return IsXamlRangeBaseType(targetType) || targetType == "Track" || targetType == "TickBar";
    }
    if (prop == "Value") {
        return IsXamlRangeBaseType(targetType) || targetType == "Track";
    }
    if (prop == "SmallChange" || prop == "LargeChange") return IsXamlRangeBaseType(targetType);
    if (prop == "IsDirectionReversed") {
        return targetType == "Slider" || targetType == "ScrollBar" ||
               targetType == "Track" || targetType == "TickBar";
    }
    if (prop == "ViewportSize") return targetType == "ScrollBar" || targetType == "Track";
    if (prop == "IsChecked") return IsXamlToggleButtonType(targetType) || targetType == "MenuItem";
    if (prop == "IsThreeState") return IsXamlToggleButtonType(targetType);
    if (prop == "IsExpanded") return targetType == "Expander" || targetType == "TreeViewItem";
    if (prop == "ExpandDirection") return targetType == "Expander";
    if (prop == "IsSelected") return IsXamlSelectableItemType(targetType);
    if (prop == "SelectedIndex" || prop == "SelectionMode") return IsXamlSelectorType(targetType);
    if (prop == "TabStripPlacement") return targetType == "TabControl";
    if (prop == "HorizontalScrollBarVisibility" || prop == "VerticalScrollBarVisibility") {
        return targetType == "ScrollViewer";
    }
    if (prop == "IsCheckable") return targetType == "MenuItem";
    if (prop == "MaxDropDownHeight") return targetType == "ComboBox";
    return false;
}

bool IsXamlFloatPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal) {
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::Float;
        }
    }
    if (!IsXamlFloatProperty(prop)) {
        return false;
    }
    if (!targetType.empty() && (IsXamlKnownUIElementType(targetType) || IsXamlNonUIElementType(targetType))) {
        if (IsXamlNonUIElementType(targetType)) {
            if (targetType == "Inline" || targetType == "Run" || targetType == "LineBreak") {
                return prop == "FontSize";
            }
            if (targetType == "GridViewColumn") return prop == "Width";
            if (targetType == "RowDefinition") return prop == "MinHeight" || prop == "MaxHeight";
            if (targetType == "ColumnDefinition") return prop == "MinWidth" || prop == "MaxWidth";
            if (targetType == "TranslateTransform") return false;
            if (targetType == "ScaleTransform") {
                return prop == "ScaleX" || prop == "ScaleY" || prop == "CenterX" || prop == "CenterY";
            }
            if (targetType == "RotateTransform") {
                return prop == "Angle" || prop == "CenterX" || prop == "CenterY";
            }
            if (targetType == "SkewTransform") {
                return prop == "AngleX" || prop == "AngleY" || prop == "CenterX" || prop == "CenterY";
            }
            if (targetType == "Effect" || targetType == "BlurEffect" ||
                targetType == "DropShadowEffect" || targetType == "BackdropBlurEffect" ||
                targetType == "TintEffect" || targetType == "PixelateEffect" ||
                targetType == "ChromaticAberrationEffect" || targetType == "DirectionalBlurEffect") {
                return prop == "Radius" || prop == "Direction" || prop == "Opacity" ||
                       prop == "BlurRadius" || prop == "ShadowDepth";
            }
            if (targetType == "RadialGradientBrush") {
                return prop == "CenterX" || prop == "CenterY" || prop == "RadiusX" ||
                       prop == "RadiusY" || prop == "Opacity";
            }
            return prop == "Opacity";
        }
        if (prop == "Width" || prop == "Height" || prop == "MinWidth" ||
            prop == "MaxWidth" || prop == "MinHeight" || prop == "MaxHeight" || prop == "Opacity") {
            return true;
        }
        if (prop == "FontSize") {
            return IsXamlControlType(targetType) || targetType == "TextBlock" ||
                   targetType == "ContentPresenter" || targetType == "ScrollContentPresenter";
        }
        if (prop == "Spacing") {
            return targetType == "StackPanel" || targetType == "VirtualizingStackPanel" ||
                   targetType == "VirtualizingUniformGrid" || targetType == "VirtualizingWrapGrid" ||
                   targetType == "TabPanel" || targetType == "ToolBarPanel" ||
                   targetType == "WrapPanel" || targetType == "ToolBarOverflowPanel" ||
                   targetType == "UniformGrid";
        }
        if (prop == "ItemWidth" || prop == "ItemHeight") {
            return targetType == "WrapPanel" || targetType == "VirtualizingWrapGrid";
        }
        if (prop == "Minimum" || prop == "Maximum") {
            return IsXamlRangeBaseType(targetType) || targetType == "Track" || targetType == "TickBar";
        }
        if (prop == "Value") {
            return IsXamlRangeBaseType(targetType) || targetType == "Track";
        }
        if (prop == "SmallChange" || prop == "LargeChange") return IsXamlRangeBaseType(targetType);
        if (prop == "StrokeThickness") return IsXamlShapeType(targetType) || targetType == "TextBlock";
        if (prop == "RadiusX" || prop == "RadiusY") return targetType == "Rectangle";
        if (prop == "X1" || prop == "Y1" || prop == "X2" || prop == "Y2") return targetType == "Line";
        if (prop == "LineHeight" || prop == "CharacterSpacing") return targetType == "TextBlock";
        if (prop == "ViewportSize") return targetType == "ScrollBar" || targetType == "Track";
        if (prop == "MaxDropDownHeight") return targetType == "ComboBox";
        if (prop == "HorizontalOffset" || prop == "VerticalOffset") {
            return targetType == "Popup" || targetType == "ScrollViewer";
        }
        if (prop == "BlurRadius" || prop == "ShadowDepth" || prop == "Direction" ||
            prop == "OffsetX" || prop == "OffsetY" || prop == "Spread") {
            return targetType == "BoxShadow";
        }
        return false;
    }

    if (prop == "Value" || prop == "Direction" || prop == "Radius" ||
        prop == "Angle" || prop == "Spacing") {
        if (!rawVal.empty()) {
            float parsed = 0.0f;
            return aero::str::TryParseFloat32(rawVal, parsed);
        }
        return false;
    }
    return true;
}

bool IsXamlIntPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal) {
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::Int;
        }
    }
    if (!IsXamlIntProperty(prop)) {
        return false;
    }
    if (!targetType.empty() && (IsXamlKnownUIElementType(targetType) || IsXamlNonUIElementType(targetType))) {
        if (prop == "ZIndex") return !IsXamlNonUIElementType(targetType);
        if (prop == "Rows" || prop == "Columns" || prop == "FirstColumn") {
            return targetType == "UniformGrid" || targetType == "VirtualizingUniformGrid";
        }
        if (prop == "MaxLines") return targetType == "TextBlock" || targetType == "TextBox";
        if (prop == "MaxLength") {
            return targetType == "TextBoxBase" || targetType == "TextBox" || targetType == "PasswordBox";
        }
        if (prop == "TabIndex") return !IsXamlNonUIElementType(targetType);
        if (prop == "SelectedIndex") return IsXamlSelectorType(targetType);
        return false;
    }
    if ((prop == "Rows" || prop == "Columns" || prop == "FirstColumn") && !rawVal.empty()) {
        const std::string_view s = aero::str::Trim(rawVal);
        if (s.empty()) return false;
        std::size_t idx = (s.front() == '-') ? 1u : 0u;
        if (idx >= s.size()) return false;
        for (; idx < s.size(); ++idx) {
            if (!std::isdigit(static_cast<unsigned char>(s[idx]))) return false;
        }
    }
    return true;
}

bool IsXamlBoolPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal) {
    if (gActiveSemanticSchema != nullptr && !targetType.empty()) {
        if (const auto* pi = gActiveSemanticSchema->FindProperty(targetType, prop)) {
            return pi->kind == XamlSemanticPropKind::Bool;
        }
    }
    if (!IsXamlBoolProperty(prop)) {
        return false;
    }
    if (!targetType.empty() && (IsXamlKnownUIElementType(targetType) || IsXamlNonUIElementType(targetType))) {
        if (IsXamlNonUIElementType(targetType)) return false;
        if (prop == "IsEnabled" || prop == "IsHitTestVisible" || prop == "Focusable" ||
            prop == "ClipToBounds" || prop == "IsMouseOver" || prop == "IsPressed" ||
            prop == "IsFocused" || prop == "IsKeyboardFocused") {
            return true;
        }
        if (prop == "IsChecked") return IsXamlToggleButtonType(targetType) || targetType == "MenuItem";
        if (prop == "IsThreeState") return IsXamlToggleButtonType(targetType);
        if (prop == "IsExpanded") return targetType == "Expander" || targetType == "TreeViewItem";
        if (prop == "IsSelected") return IsXamlSelectableItemType(targetType);
        if (prop == "IsReadOnly") {
            return targetType == "TextBoxBase" || targetType == "TextBox" || targetType == "PasswordBox";
        }
        if (prop == "LastChildFill") return targetType == "DockPanel";
        if (prop == "IsOpen") return targetType == "Popup" || targetType == "ContextMenu";
        if (prop == "StaysOpen") return targetType == "Popup";
        if (prop == "IsCheckable") return targetType == "MenuItem";
        if (prop == "IsDefault" || prop == "IsCancel") {
            return targetType == "Button" || targetType == "RepeatButton";
        }
        if (prop == "ShowGridLines") return targetType == "Grid";
        if (prop == "IsEditable" || prop == "IsDropDownOpen") return targetType == "ComboBox";
        if (prop == "IsDirectionReversed") {
            return targetType == "Slider" || targetType == "ScrollBar" ||
                   targetType == "Track" || targetType == "TickBar";
        }
        if (prop == "IsTabStop") return IsXamlControlType(targetType);
        if (prop == "IsDragging") return targetType == "Thumb" || targetType == "GridSplitter";
        if (prop == "HasItems") return IsXamlItemsControlType(targetType);
        if (prop == "CanContentScroll") {
            return targetType == "ScrollViewer" || targetType == "ScrollContentPresenter";
        }
        if (prop == "Inside") return targetType == "BoxShadow";
        if (prop == "IsItemsHost") return IsXamlPanelType(targetType);
        return false;
    }
    if (!rawVal.empty()) {
        const std::string_view s = aero::str::Trim(rawVal);
        return aero::str::EqualsIgnoreCase(s, "True") || aero::str::EqualsIgnoreCase(s, "False");
    }
    return true;
}

void ExpandXamlControlHierarchy(std::unordered_set<std::string>& usedTypes) {
    auto add = [&](std::string_view name) -> bool {
        return usedTypes.emplace(name).second;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        if (gActiveSemanticSchema != nullptr) {
            std::vector<std::string> snapshot(usedTypes.begin(), usedTypes.end());
            for (const auto& tn : snapshot) {
                if (const auto* ti = gActiveSemanticSchema->FindType(tn);
                    ti != nullptr && !ti->baseTypeName.empty()) {
                    changed |= add(ti->baseTypeName);
                }
            }
        }
        const auto has = [&](std::string_view n) -> bool {
            return usedTypes.count(std::string(n)) > 0u;
        };
        if (has("Button") || has("RepeatButton") || has("ToggleButton") ||
            has("CheckBox") || has("RadioButton")) {
            changed |= add("ButtonBase");
        }
        if (has("Window") || has("Page") || has("UserControl") || has("ButtonBase") ||
            has("Label") || has("ToolTip") || has("ScrollViewer") || has("Frame") ||
            has("ListBoxItem") || has("ListViewItem") || has("ComboBoxItem") ||
            has("TabItem") || has("StatusBarItem") || has("GridViewColumnHeader")) {
            changed |= add("ContentControl");
        }
        if (has("GroupBox") || has("Expander")) {
            changed |= add("HeaderedContentControl");
            changed |= add("ContentControl");
        }
        if (has("TreeViewItem") || has("MenuItem") || has("ToolBar")) {
            changed |= add("HeaderedItemsControl");
            changed |= add("ItemsControl");
        }
        if (has("ListBox") || has("ListView") || has("ComboBox") || has("TabControl")) {
            changed |= add("Selector");
            changed |= add("ItemsControl");
        }
        if (has("TreeView") || has("Menu") || has("ContextMenu") || has("StatusBar")) {
            changed |= add("ItemsControl");
        }
        if (has("Slider") || has("ProgressBar") || has("ScrollBar")) {
            changed |= add("RangeBase");
            changed |= add("Control");
        }
        if (has("TextBox") || has("RichTextBox") || has("PasswordBox")) {
            changed |= add("TextBoxBase");
            changed |= add("Control");
        }
        if (has("ContentControl") || has("ItemsControl") || has("Thumb") || has("Separator")) {
            changed |= add("Control");
            changed |= add("FrameworkElement");
            changed |= add("UIElement");
        }
        if (has("Expander")) {
            changed |= add("ToggleButton");
        }
        if (has("ListBox")) {
            changed |= add("ListBoxItem");
            changed |= add("ScrollViewer");
        }
        if (has("ListView")) {
            changed |= add("ListBoxItem");
            changed |= add("ListViewItem");
            changed |= add("ScrollViewer");
            changed |= add("GridViewColumnHeader");
            changed |= add("Thumb");
        }
        if (has("ComboBox")) {
            changed |= add("ComboBoxItem");
            changed |= add("ToggleButton");
            changed |= add("Popup");
            changed |= add("ScrollViewer");
            changed |= add("TextBox");
        }
        if (has("TreeView")) {
            changed |= add("TreeViewItem");
            changed |= add("ScrollViewer");
            changed |= add("ToggleButton");
        }
        if (has("TabControl")) {
            changed |= add("TabItem");
        }
        if (has("Menu") || has("ContextMenu")) {
            changed |= add("MenuItem");
            changed |= add("Separator");
            changed |= add("Popup");
        }
        if (has("ToolBar")) {
            changed |= add("ToggleButton");
            changed |= add("Button");
            changed |= add("Separator");
            changed |= add("Thumb");
        }
        if (has("StatusBar")) {
            changed |= add("StatusBarItem");
            changed |= add("Separator");
        }
        if (has("ScrollViewer") || has("TextBox") || has("PasswordBox")) {
            changed |= add("ScrollViewer");
            changed |= add("ScrollBar");
            changed |= add("Thumb");
            changed |= add("RepeatButton");
        }
        if (has("Slider") || has("ScrollBar")) {
            changed |= add("Thumb");
            changed |= add("RepeatButton");
        }
    }
}

} // namespace aero
