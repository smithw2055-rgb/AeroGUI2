#pragma once

#include "aero/motion/MotionDocumentView.hpp"

namespace aero::motion {

// Optional VM/VMFD/BIND profile for host-provided, one-way state-machine inputs.
// Field indices are model-local; the target machine is global and its input local.
inline constexpr std::string_view kMotionHostProfileName = "Host";
inline constexpr std::uint8_t kMotionHostStateMachineDomain = 1u;

[[nodiscard]] inline constexpr std::uint8_t MotionHostFieldKind(MotionSmInputKind kind) noexcept {
    switch (kind) {
    case MotionSmInputKind::Number: return 0u;
    case MotionSmInputKind::Bool: return 2u;
    case MotionSmInputKind::Trigger: return 5u;
    }
    return 255u;
}

[[nodiscard]] inline constexpr bool IsMotionHostAlias(std::string_view name) noexcept {
    if (name.empty() || name.size() > 128u) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
            (i != 0u && c >= '0' && c <= '9')) continue;
        return false;
    }
    return true;
}

[[nodiscard]] inline std::uint32_t FindMotionHostProfile(const MotionDocumentView& doc) noexcept {
    std::uint32_t index = kMotionInvalidIndex;
    for (std::uint32_t i = 0; i < doc.viewModels.size(); ++i) {
        if (doc.ResolveString(doc.viewModels[i].name) != kMotionHostProfileName) continue;
        if (index != kMotionInvalidIndex) return kMotionInvalidIndex;
        index = i;
    }
    return index;
}

[[nodiscard]] inline const MotionViewModelFieldDef* ResolveMotionHostField(
    const MotionDocumentView& doc, const MotionBindingDef& row) noexcept {
    if (row.viewModelIdx >= doc.viewModels.size()) return nullptr;
    const auto r = doc.viewModels[row.viewModelIdx].fieldsRange;
    if (row.fieldIdx >= r.count || r.offset > doc.vmFields.size() ||
        row.fieldIdx >= doc.vmFields.size() - r.offset) return nullptr;
    return &doc.vmFields[r.offset + row.fieldIdx];
}

[[nodiscard]] inline const MotionSmInputDef* ResolveMotionHostInput(
    const MotionDocumentView& doc, std::uint32_t machine, std::uint32_t input) noexcept {
    if (machine >= doc.stateMachines.size()) return nullptr;
    const auto r = doc.stateMachines[machine].inputsRange;
    if (input >= r.count || r.offset > doc.smInputs.size() ||
        input >= doc.smInputs.size() - r.offset) return nullptr;
    return &doc.smInputs[r.offset + input];
}

[[nodiscard]] inline std::uint32_t FindMotionHostInput(
    const MotionDocumentView& doc, std::uint32_t machine, std::string_view alias, MotionSmInputKind kind) noexcept {
    if (!IsMotionHostAlias(alias)) return kMotionInvalidIndex;
    const auto model = FindMotionHostProfile(doc);
    if (model == kMotionInvalidIndex) return kMotionInvalidIndex;
    std::uint32_t found = kMotionInvalidIndex;
    for (const auto& row : doc.bindings) {
        if (row.targetDomain != kMotionHostStateMachineDomain || row.flags != 0u ||
            row.viewModelIdx != model || row.targetNodeOrSmIdx != machine) continue;
        const auto* field = ResolveMotionHostField(doc, row);
        if (!field || doc.ResolveString(field->name) != alias) continue;
        const auto* target = ResolveMotionHostInput(doc, machine, row.targetPropOrInput);
        if (!target || target->kind != kind || field->fieldKind != MotionHostFieldKind(kind) ||
            found != kMotionInvalidIndex) return kMotionInvalidIndex;
        found = row.targetPropOrInput;
    }
    return found;
}

} // namespace aero::motion
