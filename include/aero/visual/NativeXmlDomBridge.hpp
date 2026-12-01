#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include "aero/core/RsAliases.hpp"
#include "aero/runtime/ScriptBackendFacade.hpp"

namespace aero {

class VisualWorld;

// Registers the AeroBAML streaming compiler, LRU URI binary cache, zero-copy pinned
// ARPK / Assembly .aerors streams, template subtree slicer, and Baml_* cursor intrinsics.
bool RegisterNativeXmlDomBindings(
    BindingRegistry& bindings,
    const ScriptBackendView& backend,
    VisualWorld* world = nullptr);

// Mounts a zero-copy pinned ABML binary image (e.g. from DLL .aerors or mmap ARPK) into
// the global BAML stream registry and returns its permanent streamId (or <= 0 on error).
[[nodiscard]] std::int32_t MountPinnedBamlStream(
    std::string_view canonicalKey,
    const std::uint8_t* data,
    std::size_t size,
    std::shared_ptr<const void> backingPin = nullptr,
    const void* ownerTag = nullptr);

void UnmountPinnedBamlStreamsByOwner(const void* ownerTag) noexcept;

// Diagnostics / test helpers for inspecting live C++ BAML binary stream memory.
[[nodiscard]] std::size_t GetTotalResidentBamlStreamBytes() noexcept;
[[nodiscard]] std::size_t GetTotalMappedBamlStreamBytes() noexcept;
[[nodiscard]] std::size_t GetLiveBamlStreamCount() noexcept;
void ClearAllBamlStreamsForTesting() noexcept;

} // namespace aero
