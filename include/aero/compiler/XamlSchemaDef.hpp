#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace realscript::compiler {
struct PrecompiledModuleFrontend;
struct PrecompiledFrontendPack;
} // namespace realscript::compiler

namespace aero {

enum class XamlSemanticPropKind : std::uint8_t {
    Unknown = 0u,
    Float,
    Int,
    Bool,
    String,
    Brush,
    Thickness,
    CornerRadius,
    Enum,
    Object,
};

struct XamlSemanticPropInfo final {
    std::string name;
    XamlSemanticPropKind kind = XamlSemanticPropKind::Unknown;
    std::string typeName;
    bool writable = true;
    bool readable = true;
    int defaultBindingMode = -1;
};

struct XamlSemanticAttachedSetterInfo final {
    std::string propName;
    XamlSemanticPropKind kind = XamlSemanticPropKind::Unknown;
    std::string typeName;
};

struct XamlSemanticTypeInfo final {
    std::string moduleName;
    std::string name;
    std::string baseTypeName;
    std::string contentProperty;
    bool isEnum = false;
    bool isUIElement = false;
    bool isControl = false;
    bool isContentControl = false;
    bool isHeaderedContentControl = false;
    bool isItemsControl = false;
    bool isPanel = false;
    bool isShape = false;
    bool isRangeBase = false;
    bool isToggleButton = false;
    bool isSelectableItem = false;
    bool isSelector = false;
    std::unordered_map<std::string, XamlSemanticPropInfo> properties;
    std::unordered_set<std::string> events;
    std::unordered_map<std::string, XamlSemanticAttachedSetterInfo> attachedSetters;
};

class XamlSemanticSchema final {
public:
    void IngestPrecompiledModule(const realscript::compiler::PrecompiledModuleFrontend& mod);
    void IngestPrecompiledPack(const realscript::compiler::PrecompiledFrontendPack& pack);
    void IngestRawScriptSource(std::string_view content);
    void FinalizeHierarchy();

    [[nodiscard]] const XamlSemanticTypeInfo* FindType(std::string_view typeName) const noexcept;
    [[nodiscard]] const XamlSemanticPropInfo* FindProperty(
        std::string_view typeName,
        std::string_view propName) const noexcept;
    [[nodiscard]] const XamlSemanticAttachedSetterInfo* FindAttachedSetter(
        std::string_view ownerType,
        std::string_view propName) const noexcept;
    [[nodiscard]] bool HasEvent(std::string_view typeName, std::string_view eventName) const noexcept;

private:
    std::unordered_map<std::string, XamlSemanticTypeInfo> types_;
    std::unordered_set<std::string> enumTypeNames_;
    bool finalized_ = false;
};

class ScopedXamlSemanticSchema final {
public:
    explicit ScopedXamlSemanticSchema(const XamlSemanticSchema* schema) noexcept;
    ~ScopedXamlSemanticSchema() noexcept;
    ScopedXamlSemanticSchema(const ScopedXamlSemanticSchema&) = delete;
    ScopedXamlSemanticSchema& operator=(const ScopedXamlSemanticSchema&) = delete;

private:
    const XamlSemanticSchema* prev_ = nullptr;
};

[[nodiscard]] const XamlSemanticSchema* ActiveXamlSemanticSchema() noexcept;

[[nodiscard]] float ParseXamlDurationSeconds(std::string_view raw);
[[nodiscard]] std::string NormalizeGradientStopPath(std::string_view raw);
[[nodiscard]] std::string NormalizeAnimationTargetPropertyPath(std::string_view raw);

[[nodiscard]] int MapXamlEasingKind(std::string_view name) noexcept;
[[nodiscard]] int MapXamlEasingMode(std::string_view mode) noexcept;
[[nodiscard]] int MapXamlBindingMode(std::string_view mode) noexcept;
[[nodiscard]] int ResolveDefaultBindingMode(
    std::string_view targetType,
    std::string_view propName) noexcept;

[[nodiscard]] const char* LookupXamlEnumType(std::string_view propName);
[[nodiscard]] std::string LookupXamlEnumTypeFor(
    std::string_view targetType,
    std::string_view propName);
[[nodiscard]] bool IsXamlFloatProperty(std::string_view prop);
[[nodiscard]] bool IsXamlIntProperty(std::string_view prop);
[[nodiscard]] bool IsXamlBoolProperty(std::string_view prop);
[[nodiscard]] bool IsXamlThicknessProperty(std::string_view prop) noexcept;
[[nodiscard]] bool IsXamlThicknessPropertyFor(
    std::string_view targetType,
    std::string_view prop) noexcept;
[[nodiscard]] bool IsXamlCornerRadiusPropertyFor(
    std::string_view targetType,
    std::string_view prop) noexcept;
[[nodiscard]] bool IsXamlBrushProperty(std::string_view prop) noexcept;
[[nodiscard]] bool IsXamlBrushPropertyFor(
    std::string_view targetType,
    std::string_view prop) noexcept;
[[nodiscard]] bool IsXamlBrushElementTag(std::string_view tagName) noexcept;
[[nodiscard]] bool IsXamlEventAttribute(std::string_view prop);
[[nodiscard]] bool IsXamlEventAttributeFor(
    std::string_view targetType,
    std::string_view prop);
[[nodiscard]] bool IsXamlDirectUIProperty(std::string_view prop);

[[nodiscard]] bool IsXamlContentControlType(std::string_view typeName);
[[nodiscard]] bool IsXamlItemsControlType(std::string_view typeName);
[[nodiscard]] bool IsXamlPanelType(std::string_view typeName);
[[nodiscard]] bool IsXamlShapeType(std::string_view typeName);
[[nodiscard]] bool IsXamlRangeBaseType(std::string_view typeName) noexcept;
[[nodiscard]] bool IsXamlToggleButtonType(std::string_view typeName) noexcept;
[[nodiscard]] bool IsXamlSelectableItemType(std::string_view typeName) noexcept;
[[nodiscard]] bool IsXamlSelectorType(std::string_view typeName) noexcept;
[[nodiscard]] bool IsXamlControlType(std::string_view typeName);
[[nodiscard]] bool IsXamlNonUIElementType(std::string_view typeName);
[[nodiscard]] bool IsXamlKnownUIElementType(std::string_view typeName);
[[nodiscard]] bool IsXamlCommonUIElementDirectProperty(std::string_view prop);

[[nodiscard]] bool IsXamlDirectUIPropertyFor(std::string_view targetType, std::string_view prop);
[[nodiscard]] bool IsXamlFloatPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal = {});
[[nodiscard]] bool IsXamlIntPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal = {});
[[nodiscard]] bool IsXamlBoolPropertyFor(
    std::string_view targetType,
    std::string_view prop,
    std::string_view rawVal = {});

void ExpandXamlControlHierarchy(std::unordered_set<std::string>& usedTypes);

} // namespace aero
