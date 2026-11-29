#pragma once

// NOTE: NEVER #include "realscript/game/ResourceHandle.h", <typeinfo>, or <typeindex>
// in AeroGUI2 headers; all core/bridge targets compile under C++17 /GR- (-fno-rtti).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/bridge/UiDataBus.hpp"
#include "aero/foundation/IStreamProvider.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"
#include "aero/visual/VisualTree.hpp"
#include "realscript/AbiGovernance.h"
#include "realscript/game/GameProductization.h"
#include "realscript/game/GameScripting.h"
#include "realscript/game/GameplayScripting.h"

namespace aero {

struct GamePackBridgeConfig {
    bool autoRouteSimCommands = true;
    bool enableAssetGuidResolution = true;
    bool routeSceneSignalsToUiBus = true;
    std::uint32_t defaultCommandDelayTicks = 1u;
    realscript::game::SceneEntityId defaultCommandTargetEntity = 0u;
    std::string defaultCommandTopic = "ui.sim_command";
};

struct SimCommandRouteStats {
    std::uint64_t forwardedCount = 0u;
    std::uint64_t rejectedCount = 0u;
    std::uint64_t droppedCount = 0u;
};

struct EcsTrackBBindingDesc {
    VisualNodeId nodeId{};
    VisualAnimProp targetProp = VisualAnimProp::TranslateX;
    const float* columnData = nullptr;
    std::size_t rowIndex = 0u;
    std::size_t columnCount = 1u;
};

struct HostResourceBridgeCallbacks {
    void* userData = nullptr;
    std::uint64_t (*acquireByPathOrGuid)(void* userData, const char* pathOrGuid) = nullptr;
    bool (*retainById)(void* userData, std::uint64_t handleId) = nullptr;
    void (*releaseById)(void* userData, std::uint64_t handleId) = nullptr;
    std::uint64_t (*findByGuid)(void* userData, const realscript::game::AssetGuid& guid) = nullptr;
};

class GamePackBridge final {
public:
    GamePackBridge() = default;
    ~GamePackBridge();

    GamePackBridge(const GamePackBridge&) = delete;
    GamePackBridge& operator=(const GamePackBridge&) = delete;

    bool Bind(
        IView& view,
        realscript::game::SceneScriptRuntime& scene,
        std::shared_ptr<realscript::game::GameplayHost> host = nullptr,
        const GamePackBridgeConfig& config = GamePackBridgeConfig{});
    void Unbind() noexcept;

    [[nodiscard]] bool IsBound() const noexcept { return HasLiveView() && scene_ != nullptr; }
    [[nodiscard]] IView* BoundView() const noexcept { return HasLiveView() ? view_ : nullptr; }
    [[nodiscard]] realscript::game::SceneScriptRuntime* BoundScene() const noexcept { return scene_; }
    [[nodiscard]] std::shared_ptr<realscript::game::GameplayHost> GameplayHostPtr() const noexcept {
        return gameplayHost_;
    }

    void AttachUiDataBus(UiDataBus* bus) noexcept { dataBus_ = bus; }
    [[nodiscard]] UiDataBus* AttachedUiDataBus() const noexcept { return dataBus_; }
    void SetHostResourceBridge(const HostResourceBridgeCallbacks& callbacks) noexcept;

    // 1. Zero-copy cross-heap [SimState] read (UI -> Sim read-only)
    [[nodiscard]] std::optional<realscript::runtime::Value> ReadSimStateField(
        realscript::runtime::ObjectRef simObject,
        std::size_t fieldIndex,
        realscript::runtime::RuntimeError* error = nullptr) const noexcept;

    [[nodiscard]] std::optional<realscript::runtime::Value> ReadSimStateProperty(
        realscript::runtime::ObjectRef simObject,
        std::string_view canonicalTypeName,
        std::string_view memberName,
        realscript::runtime::RuntimeError* error = nullptr) const;

    // 2. Deterministic [SimCommand] -> GameplayHost routing
    bool RegisterSimCommandRoute(
        realscript::semantic::SymbolId functionId,
        realscript::game::SceneEntityId targetEntity,
        std::string callbackName);
    bool RegisterSimCommandTopic(
        realscript::semantic::SymbolId functionId,
        std::string topic);

    bool ForwardSimCommand(
        const SimCommandEnvelope& env,
        realscript::game::SceneEntityId targetEntity = 0u,
        std::string_view callbackOrTopic = {});
    std::size_t FlushQueuedSimCommands();
    [[nodiscard]] SimCommandRouteStats CommandStats() const noexcept { return stats_; }

    // 3. Track-B shared ECS column fast-path (zero script-heap allocations)
    template <typename HostStruct>
    bool BindEcsRawColumn(
        const std::string& canonicalTypeName,
        HostStruct* data,
        std::size_t count,
        realscript::runtime::RuntimeError& error,
        bool useInt32ForScriptInt = false) {
        if (!scene_) {
            error.code = realscript::runtime::ErrorCode::InvalidArguments;
            error.message = "GamePackBridge is not bound to a SceneScriptRuntime";
            return false;
        }
        return scene_->runtime().bindEcsRawColumnAuto(
            canonicalTypeName, data, count, error, useInt32ForScriptInt);
    }

    bool BindVisualTrackB(
        VisualNodeId nodeId,
        VisualAnimProp targetProp,
        const float* columnData,
        std::size_t rowIndex,
        std::size_t columnCount);
    bool BindVisualTrackB(const EcsTrackBBindingDesc& desc);
    std::size_t FlushTrackB();

    // 4. AssetGuidRegistry & Host Resource Bridge
    [[nodiscard]] realscript::game::AssetGuidRegistry& GuidRegistry() noexcept { return guidRegistry_; }
    [[nodiscard]] const realscript::game::AssetGuidRegistry& GuidRegistry() const noexcept { return guidRegistry_; }
    [[nodiscard]] std::optional<std::string> ResolveResourceUri(std::string_view uriOrGuid) const;
    [[nodiscard]] std::uint64_t AcquireHostResource(std::string_view uriOrGuid) const;
    bool RetainHostResource(std::uint64_t handleId) const noexcept;
    void ReleaseHostResource(std::uint64_t handleId) const noexcept;

    // 5. ABI Contract Preflight & Hot-Reload Sync
    [[nodiscard]] realscript::AbiCompatibilityReport VerifyPackage(
        const realscript::game::GameProgramPackage& pkg) const;
    [[nodiscard]] realscript::AbiCompatibilityReport PreflightBytecode(
        const std::vector<std::vector<std::uint8_t>>& encodedModules) const;
    [[nodiscard]] realscript::game::SceneHotReloadReport HotReloadScene(
        const realscript::game::GameProgram& newProgram,
        const realscript::game::ScriptMetadataRegistry* metadata = nullptr);

private:
    struct CommandRouteEntry {
        realscript::game::SceneEntityId targetEntity = 0u;
        std::string callbackOrTopic;
        bool isDirect = false;
    };

    [[nodiscard]] bool HasLiveView() const noexcept {
        return view_ != nullptr && !viewLifetimeToken_.expired();
    }

    IView* view_ = nullptr;
    std::weak_ptr<const bool> viewLifetimeToken_;
    realscript::game::SceneScriptRuntime* scene_ = nullptr;
    std::shared_ptr<realscript::game::GameplayHost> gameplayHost_;
    UiDataBus* dataBus_ = nullptr;
    GamePackBridgeConfig config_{};
    HostResourceBridgeCallbacks hostResourceBridge_{};
    realscript::game::AssetGuidRegistry guidRegistry_{};
    std::unordered_map<realscript::semantic::SymbolId, CommandRouteEntry> commandRoutes_;
    SimCommandRouteStats stats_{};
};

} // namespace aero
