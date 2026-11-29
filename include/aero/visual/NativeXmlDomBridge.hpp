#pragma once

#include <cstddef>

#include "aero/core/RsAliases.hpp"
#include "aero/runtime/ScriptBackendFacade.hpp"

namespace aero {

// Registers the AeroBAML streaming compiler, LRU URI binary cache, template subtree
// slicer, and compact binary instruction cursor intrinsics (Baml_*).
bool RegisterNativeXmlDomBindings(
    BindingRegistry& bindings,
    const ScriptBackendView& backend);

// Diagnostics / test helpers for inspecting live C++ BAML binary stream memory.
[[nodiscard]] std::size_t GetTotalResidentBamlStreamBytes() noexcept;
[[nodiscard]] std::size_t GetLiveBamlStreamCount() noexcept;
void ClearAllBamlStreamsForTesting() noexcept;

} // namespace aero
