#include "aero/bridge/GamePackBridge.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace aero {

namespace {

[[nodiscard]] bool ParseGuidUri(std::string_view raw, realscript::game::AssetGuid& outGuid) noexcept {
    constexpr std::string_view kPrefix = "guid://";
    if (raw.size() <= kPrefix.size() || raw.substr(0u, kPrefix.size()) != kPrefix) {
        return false;
    }
    const auto parsed = realscript::game::AssetGuid::parse(raw.substr(kPrefix.size()));
    if (!parsed) {
        return false;
    }
    outGuid = *parsed;
    return true;
}

} // namespace

GamePackBridge::~GamePackBridge() {
    Unbind();
}

bool GamePackBridge::Bind(
    IView& view,
    realscript::game::SceneScriptRuntime& scene,
    std::shared_ptr<realscript::game::GameplayHost> host,
    const GamePackBridgeConfig& config) {
    Unbind();

    auto simHeap = scene.runtime().heap();
    if (!simHeap) {
        return false;
    }
    if (!view.Domains().RebindSimHeap(simHeap, scene.runtime().nativeHandles())) {
        return false;
    }

    view_ = &view;
    viewLifetimeToken_ = view.Domains().LifetimeToken();
    scene_ = &scene;
    gameplayHost_ = std::move(host);
    config_ = config;
    stats_ = SimCommandRouteStats{};

    if (const auto prog = scene.runtime().program()) {
        view.Domains().registerProgramObservableMetadata(*prog);
        if (config_.enableAssetGuidResolution) {
            guidRegistry_.populateFromProgram(*prog);
        }
    }

    if (config_.autoRouteSimCommands) {
        view.Domains().SetSimCommandForwarder([this](const SimCommandEnvelope& env) -> bool {
            return ForwardSimCommand(env);
        });
    }

    if (config_.routeSceneSignalsToUiBus) {
        scene.setSignalTopicPublisher([this](const std::string& topic) {
            if (dataBus_) {
                (void)dataBus_->EmitEvent(0u, topic);
            }
        });
    }

    return true;
}

void GamePackBridge::Unbind() noexcept {
    if (HasLiveView()) {
        view_->Domains().ClearSimCommandForwarder();
    }
    if (scene_ && config_.routeSceneSignalsToUiBus) {
        scene_->setSignalTopicPublisher({});
    }
    view_ = nullptr;
    viewLifetimeToken_.reset();
    scene_ = nullptr;
    gameplayHost_.reset();
    commandRoutes_.clear();
}

void GamePackBridge::SetHostResourceBridge(const HostResourceBridgeCallbacks& callbacks) noexcept {
    hostResourceBridge_ = callbacks;
}

std::optional<realscript::runtime::Value> GamePackBridge::ReadSimStateField(
    realscript::runtime::ObjectRef simObject,
    std::size_t fieldIndex,
    realscript::runtime::RuntimeError* error) const noexcept {
    if (!HasLiveView()) {
        if (error) {
            error->code = realscript::runtime::ErrorCode::InvalidArguments;
            error->message = "GamePackBridge is not bound";
        }
        return std::nullopt;
    }
    return view_->Domains().readCrossHeapFieldFast(simObject, fieldIndex, error);
}

std::optional<realscript::runtime::Value> GamePackBridge::ReadSimStateProperty(
    realscript::runtime::ObjectRef simObject,
    std::string_view canonicalTypeName,
    std::string_view memberName,
    realscript::runtime::RuntimeError* error) const {
    if (!HasLiveView() || !scene_ || !scene_->runtime().program()) {
        if (error) {
            error->code = realscript::runtime::ErrorCode::InvalidArguments;
            error->message = "GamePackBridge is not bound to a valid program";
        }
        return std::nullopt;
    }
    const auto slot = view_->Domains().resolvePropertySlot(
        *scene_->runtime().program(),
        canonicalTypeName,
        memberName);
    if (!slot) {
        if (error) {
            error->code = realscript::runtime::ErrorCode::InvalidArguments;
            error->message = "Property slot not found";
        }
        return std::nullopt;
    }
    return view_->Domains().readPropertySlotFast(
        DomainKind::UiPresentation,
        simObject,
        *slot,
        nullptr,
        error);
}

bool GamePackBridge::RegisterSimCommandRoute(
    realscript::semantic::SymbolId functionId,
    realscript::game::SceneEntityId targetEntity,
    std::string callbackName) {
    if (functionId == 0u || targetEntity == 0u || callbackName.empty()) {
        return false;
    }
    commandRoutes_[functionId] = CommandRouteEntry{targetEntity, std::move(callbackName), true};
    return true;
}

bool GamePackBridge::RegisterSimCommandTopic(
    realscript::semantic::SymbolId functionId,
    std::string topic) {
    if (functionId == 0u || topic.empty()) {
        return false;
    }
    commandRoutes_[functionId] = CommandRouteEntry{0u, std::move(topic), false};
    return true;
}

bool GamePackBridge::ForwardSimCommand(
    const SimCommandEnvelope& env,
    realscript::game::SceneEntityId targetEntity,
    std::string_view callbackOrTopic) {
    if (!gameplayHost_) {
        ++stats_.droppedCount;
        return false;
    }

    std::vector<realscript::game::GameplayValue> gpArgs;
    gpArgs.reserve(env.payload.size());
    const bool liveView = HasLiveView();
    for (const auto& rv : env.payload) {
        if (const auto* objRef = std::get_if<realscript::runtime::ObjectRef>(&rv)) {
            if (objRef->kind == realscript::runtime::ObjectKind::String && liveView) {
                if (const auto sv = view_->Domains().stringViewAcrossDomains(*objRef)) {
                    gpArgs.emplace_back(std::string(*sv));
                    continue;
                }
            }
            if (liveView && view_->Domains().isUiObject(*objRef)) {
                ++stats_.rejectedCount;
                return false;
            }
        }
        auto gv = realscript::game::toGameplayValue(rv);
        if (!gv) {
            ++stats_.rejectedCount;
            return false;
        }
        gpArgs.push_back(std::move(*gv));
    }

    const realscript::game::GameTick delay =
        std::max<std::uint32_t>(1u, config_.defaultCommandDelayTicks);

    const auto it = commandRoutes_.find(env.commandTypeId);
    if (targetEntity != 0u && !callbackOrTopic.empty()) {
        (void)gameplayHost_->enqueueDirect(
            targetEntity, std::string(callbackOrTopic), std::move(gpArgs), delay);
        ++stats_.forwardedCount;
        return true;
    }
    if (it != commandRoutes_.end()) {
        if (it->second.isDirect && it->second.targetEntity != 0u) {
            (void)gameplayHost_->enqueueDirect(
                it->second.targetEntity, it->second.callbackOrTopic, std::move(gpArgs), delay);
        } else {
            (void)gameplayHost_->publish(it->second.callbackOrTopic, std::move(gpArgs), delay);
        }
        ++stats_.forwardedCount;
        return true;
    }
    if (targetEntity != 0u) {
        (void)gameplayHost_->enqueueDirect(
            targetEntity, config_.defaultCommandTopic, std::move(gpArgs), delay);
        ++stats_.forwardedCount;
        return true;
    }
    if (!callbackOrTopic.empty()) {
        (void)gameplayHost_->publish(std::string(callbackOrTopic), std::move(gpArgs), delay);
        ++stats_.forwardedCount;
        return true;
    }
    if (config_.defaultCommandTargetEntity != 0u) {
        (void)gameplayHost_->enqueueDirect(
            config_.defaultCommandTargetEntity, config_.defaultCommandTopic, std::move(gpArgs), delay);
    } else {
        (void)gameplayHost_->publish(config_.defaultCommandTopic, std::move(gpArgs), delay);
    }
    ++stats_.forwardedCount;
    return true;
}

std::size_t GamePackBridge::FlushQueuedSimCommands() {
    if (!HasLiveView()) {
        return 0u;
    }
    const auto queued = view_->Domains().consumeSimCommands();
    std::size_t count = 0u;
    for (const auto& cmd : queued) {
        if (ForwardSimCommand(cmd)) {
            ++count;
        }
    }
    return count;
}

bool GamePackBridge::BindVisualTrackB(
    VisualNodeId nodeId,
    VisualAnimProp targetProp,
    const float* columnData,
    std::size_t rowIndex,
    std::size_t columnCount) {
    if (!HasLiveView()) {
        return false;
    }
    return view_->BindSimFloatColumn(nodeId, targetProp, columnData, rowIndex, columnCount);
}

bool GamePackBridge::BindVisualTrackB(const EcsTrackBBindingDesc& desc) {
    return BindVisualTrackB(
        desc.nodeId,
        desc.targetProp,
        desc.columnData,
        desc.rowIndex,
        desc.columnCount);
}

std::size_t GamePackBridge::FlushTrackB() {
    if (!HasLiveView()) {
        return 0u;
    }
    return view_->World().FlushTrackB();
}

std::optional<std::string> GamePackBridge::ResolveResourceUri(std::string_view uriOrGuid) const {
    if (uriOrGuid.empty()) {
        return std::nullopt;
    }
    realscript::game::AssetGuid guid{};
    if (ParseGuidUri(uriOrGuid, guid)) {
        if (auto p = guidRegistry_.resolveAssetPath(guid)) {
            return p;
        }
        return guidRegistry_.resolveTypeName(guid);
    }
    return std::string(uriOrGuid);
}

std::uint64_t GamePackBridge::AcquireHostResource(std::string_view uriOrGuid) const {
    if (!hostResourceBridge_.acquireByPathOrGuid || uriOrGuid.empty()) {
        return 0u;
    }
    realscript::game::AssetGuid guid{};
    if (ParseGuidUri(uriOrGuid, guid)) {
        if (hostResourceBridge_.findByGuid) {
            const std::uint64_t existing = hostResourceBridge_.findByGuid(hostResourceBridge_.userData, guid);
            if (existing != 0u) {
                return existing;
            }
        }
        if (const auto resolved = guidRegistry_.resolveAssetPath(guid)) {
            return hostResourceBridge_.acquireByPathOrGuid(
                hostResourceBridge_.userData, resolved->c_str());
        }
    }
    const std::string pathCopy(uriOrGuid);
    return hostResourceBridge_.acquireByPathOrGuid(hostResourceBridge_.userData, pathCopy.c_str());
}

bool GamePackBridge::RetainHostResource(std::uint64_t handleId) const noexcept {
    if (!hostResourceBridge_.retainById || handleId == 0u) {
        return false;
    }
    return hostResourceBridge_.retainById(hostResourceBridge_.userData, handleId);
}

void GamePackBridge::ReleaseHostResource(std::uint64_t handleId) const noexcept {
    if (hostResourceBridge_.releaseById && handleId != 0u) {
        hostResourceBridge_.releaseById(hostResourceBridge_.userData, handleId);
    }
}

realscript::AbiCompatibilityReport GamePackBridge::VerifyPackage(
    const realscript::game::GameProgramPackage& pkg) const {
    return realscript::game::verifyPackageAbiCompatibility(pkg);
}

realscript::AbiCompatibilityReport GamePackBridge::PreflightBytecode(
    const std::vector<std::vector<std::uint8_t>>& encodedModules) const {
    return realscript::game::preflightBytecodePackageHeaders(encodedModules);
}

realscript::game::SceneHotReloadReport GamePackBridge::HotReloadScene(
    const realscript::game::GameProgram& newProgram,
    const realscript::game::ScriptMetadataRegistry* metadata) {
    if (!scene_) {
        realscript::game::SceneHotReloadReport rpt{};
        rpt.succeeded = false;
        return rpt;
    }
    auto report = scene_->hotReload(newProgram, metadata);
    if (report.succeeded && HasLiveView()) {
        if (const auto prog = scene_->runtime().program()) {
            view_->Domains().registerProgramObservableMetadata(*prog);
            if (config_.enableAssetGuidResolution) {
                guidRegistry_.populateFromProgram(*prog);
            }
        }
        view_->ForceSync();
    }
    return report;
}

} // namespace aero
