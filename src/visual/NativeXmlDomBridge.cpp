#include "aero/visual/NativeXmlDomBridge.hpp"

#include "aero/asset/AeroResourcePack.hpp"
#include "aero/asset/AssetUriResolver.hpp"
#include "aero/core/StringUtils.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/visual/VisualTree.hpp"
#include "aero/visual/XamlBinaryStream.hpp"

#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aero {

namespace {

inline constexpr std::size_t kMaxCachedUriBamlStreams = 64u;

enum class BamlStreamLifetime : std::uint8_t {
    Transient = 0,
    UriCached = 1,
    TemplateSlice = 2,
    AssemblyPinned = 3,
};

struct BamlStreamEntry {
    std::int32_t id = 0;
    BamlStreamLifetime lifetime = BamlStreamLifetime::Transient;
    std::string uri;
    const void* ownerTag = nullptr;
    std::shared_ptr<AeroBamlModule> module;
};

class BamlStreamRegistry final {
public:
    [[nodiscard]] std::int32_t CompileTransient(std::string_view xmlOrBaml) {
        auto mod = ParseOrDeserialize(xmlOrBaml, false);
        if (!mod) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const std::int32_t id = NextIdLocked();
        BamlStreamEntry entry{};
        entry.id = id;
        entry.lifetime = BamlStreamLifetime::Transient;
        entry.module = std::move(mod);
        streams_[id] = std::move(entry);
        return id;
    }

    void ReleaseStream(std::int32_t streamId) {
        if (streamId <= 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = streams_.find(streamId);
        if (it == streams_.end()) {
            return;
        }
        // Only transient one-shot streams are freed immediately on ReleaseStream;
        // URI-cached and pinned TemplateSlice streams remain valid until cache clear.
        if (it->second.lifetime == BamlStreamLifetime::Transient) {
            streams_.erase(it);
        }
    }

    [[nodiscard]] std::int32_t LookupCachedUri(std::string_view uri) {
        if (uri.empty()) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t i = uriLruOrder_.size(); i > 0u; --i) {
            const std::int32_t id = uriLruOrder_[i - 1u];
            const auto it = streams_.find(id);
            if (it != streams_.end() && it->second.uri == uri) {
                if (i < uriLruOrder_.size()) {
                    uriLruOrder_.erase(uriLruOrder_.begin() + static_cast<std::ptrdiff_t>(i - 1u));
                    uriLruOrder_.push_back(id);
                }
                return id;
            }
        }
        return -1;
    }

    [[nodiscard]] std::int32_t CompileCachedUri(std::string_view uri, std::string_view xmlOrBaml) {
        auto mod = ParseOrDeserialize(xmlOrBaml, true);
        if (!mod) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        // Replace existing entry if same URI already cached
        for (std::size_t i = 0u; i < uriLruOrder_.size(); ++i) {
            const std::int32_t existingId = uriLruOrder_[i];
            const auto it = streams_.find(existingId);
            if (it != streams_.end() && it->second.uri == uri) {
                it->second.module = std::move(mod);
                uriLruOrder_.erase(uriLruOrder_.begin() + static_cast<std::ptrdiff_t>(i));
                uriLruOrder_.push_back(existingId);
                return existingId;
            }
        }

        while (uriLruOrder_.size() >= kMaxCachedUriBamlStreams) {
            const std::int32_t oldestId = uriLruOrder_.front();
            uriLruOrder_.erase(uriLruOrder_.begin());
            streams_.erase(oldestId);
        }

        const std::int32_t id = NextIdLocked();
        BamlStreamEntry entry{};
        entry.id = id;
        entry.lifetime = BamlStreamLifetime::UriCached;
        entry.uri = std::string(uri);
        entry.module = std::move(mod);
        streams_[id] = std::move(entry);
        uriLruOrder_.push_back(id);
        return id;
    }

    [[nodiscard]] std::int32_t SliceTemplateSubtree(std::int32_t srcStreamId, std::uint32_t rootNodeIdx) {
        std::shared_ptr<const AeroBamlModule> srcMod = FindModule(srcStreamId);
        if (!srcMod) {
            return -1;
        }
        auto sliced = std::make_shared<AeroBamlModule>();
        if (!ExtractBamlSubtree(*srcMod, rootNodeIdx, *sliced)) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const std::int32_t id = NextIdLocked();
        BamlStreamEntry entry{};
        entry.id = id;
        entry.lifetime = BamlStreamLifetime::TemplateSlice;
        entry.module = std::move(sliced);
        streams_[id] = std::move(entry);
        return id;
    }

    void ClearUriCache() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const std::int32_t id : uriLruOrder_) {
            streams_.erase(id);
        }
        uriLruOrder_.clear();
    }

    void ClearAllForTesting() {
        std::lock_guard<std::mutex> lock(mutex_);
        streams_.clear();
        uriLruOrder_.clear();
        pinnedUriIndex_.clear();
        lastLookupId_ = -1;
        lastLookupMod_.reset();
    }

    [[nodiscard]] std::int32_t MountPinned(
        std::string_view canonicalKey,
        const std::uint8_t* data,
        std::size_t size,
        std::shared_ptr<const void> backingPin,
        const void* ownerTag) {
        if (!data || size == 0u) {
            return -1;
        }
        std::string normKey(canonicalKey);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!normKey.empty()) {
                const auto pit = pinnedUriIndex_.find(normKey);
                if (pit != pinnedUriIndex_.end()) {
                    const auto sit = streams_.find(pit->second);
                    if (sit != streams_.end() && sit->second.module &&
                        sit->second.module->Nodes().data() != nullptr &&
                        sit->second.module->MappedBytes() == size) {
                        return pit->second;
                    }
                }
            }
        }
        auto mod = std::make_shared<AeroBamlModule>();
        if (!MountZeroCopyBaml(data, size, *mod, std::move(backingPin), false)) {
            if (!DeserializeBaml(data, size, *mod)) {
                return -1;
            }
            mod->ShrinkToFit();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!normKey.empty()) {
            const auto pit = pinnedUriIndex_.find(normKey);
            if (pit != pinnedUriIndex_.end()) {
                const std::int32_t existingId = pit->second;
                auto& existing = streams_[existingId];
                existing.lifetime = BamlStreamLifetime::AssemblyPinned;
                existing.ownerTag = ownerTag;
                existing.module = std::move(mod);
                if (lastLookupId_ == existingId) {
                    lastLookupId_ = -1;
                    lastLookupMod_.reset();
                }
                return existingId;
            }
        }
        const std::int32_t id = NextIdLocked();
        BamlStreamEntry entry{};
        entry.id = id;
        entry.lifetime = BamlStreamLifetime::AssemblyPinned;
        entry.uri = normKey;
        entry.ownerTag = ownerTag;
        entry.module = std::move(mod);
        streams_[id] = std::move(entry);
        if (!normKey.empty()) {
            pinnedUriIndex_[normKey] = id;
        }
        return id;
    }

    void UnmountByOwner(const void* ownerTag) noexcept {
        if (!ownerTag) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = streams_.begin(); it != streams_.end();) {
            if (it->second.lifetime == BamlStreamLifetime::AssemblyPinned &&
                it->second.ownerTag == ownerTag) {
                if (!it->second.uri.empty()) {
                    const auto pit = pinnedUriIndex_.find(it->second.uri);
                    if (pit != pinnedUriIndex_.end() && pit->second == it->first) {
                        pinnedUriIndex_.erase(pit);
                    }
                }
                if (lastLookupId_ == it->first) {
                    lastLookupId_ = -1;
                    lastLookupMod_.reset();
                }
                it = streams_.erase(it);
            } else {
                ++it;
            }
        }
    }

    [[nodiscard]] std::int32_t LookupPinned(std::string_view canonicalKey) const {
        if (canonicalKey.empty()) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = pinnedUriIndex_.find(std::string(canonicalKey));
        return (it != pinnedUriIndex_.end()) ? it->second : -1;
    }

    [[nodiscard]] std::shared_ptr<const AeroBamlModule> FindModule(std::int32_t streamId) {
        if (streamId <= 0) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (streamId == lastLookupId_ && lastLookupMod_) {
            return lastLookupMod_;
        }
        const auto it = streams_.find(streamId);
        if (it == streams_.end()) {
            return nullptr;
        }
        lastLookupId_ = streamId;
        lastLookupMod_ = it->second.module;
        return lastLookupMod_;
    }

    [[nodiscard]] std::size_t TotalResidentBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t sum = 0u;
        for (const auto& kv : streams_) {
            if (kv.second.module) {
                sum += kv.second.module->ResidentBytes();
            }
        }
        return sum;
    }

    [[nodiscard]] std::size_t TotalMappedBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t sum = 0u;
        for (const auto& kv : streams_) {
            if (kv.second.module) {
                sum += kv.second.module->MappedBytes();
            }
        }
        return sum;
    }

    [[nodiscard]] std::size_t LiveStreamCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return streams_.size();
    }

    [[nodiscard]] std::size_t CachedUriCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return uriLruOrder_.size();
    }

private:
    [[nodiscard]] static std::shared_ptr<AeroBamlModule> ParseOrDeserialize(
        std::string_view input,
        bool shrinkToFit) {
        if (input.empty()) {
            return nullptr;
        }
        auto mod = std::make_shared<AeroBamlModule>();
        if (HasAeroBamlMagic(input.data(), input.size())) {
            if (!DeserializeBaml(
                    reinterpret_cast<const std::uint8_t*>(input.data()),
                    input.size(),
                    *mod)) {
                return nullptr;
            }
        } else {
            if (!CompileXmlToBaml(input, *mod)) {
                return nullptr;
            }
        }
        if (shrinkToFit) {
            mod->ShrinkToFit();
        }
        return mod;
    }

    [[nodiscard]] std::int32_t NextIdLocked() noexcept {
        if (nextStreamId_ >= 2147483000) {
            nextStreamId_ = 1;
        }
        while (streams_.find(nextStreamId_) != streams_.end()) {
            ++nextStreamId_;
        }
        return nextStreamId_++;
    }

    mutable std::mutex mutex_;
    std::int32_t nextStreamId_ = 1;
    std::unordered_map<std::int32_t, BamlStreamEntry> streams_;
    std::vector<std::int32_t> uriLruOrder_;
    std::unordered_map<std::string, std::int32_t> pinnedUriIndex_;
    std::int32_t lastLookupId_ = -1;
    std::shared_ptr<const AeroBamlModule> lastLookupMod_;
};

[[nodiscard]] BamlStreamRegistry& GlobalBamlRegistry() noexcept {
    static BamlStreamRegistry registry;
    return registry;
}

// Per-thread 1-slot hot cache so consecutive cursor operations on the same streamId
// during BuildObjectNode pay zero mutex lock overhead!
struct ThreadHotBamlSlot {
    std::int32_t streamId = -1;
    std::shared_ptr<const AeroBamlModule> mod;
};

[[nodiscard]] ThreadHotBamlSlot& ThreadHotBaml() noexcept {
    static thread_local ThreadHotBamlSlot tlsSlot;
    return tlsSlot;
}

[[nodiscard]] const AeroBamlModule* ResolveBamlFast(std::int32_t streamId) noexcept {
    if (streamId <= 0) {
        return nullptr;
    }
    auto& hot = ThreadHotBaml();
    if (hot.streamId == streamId && hot.mod) {
        return hot.mod.get();
    }
    auto found = GlobalBamlRegistry().FindModule(streamId);
    if (!found) {
        return nullptr;
    }
    hot.streamId = streamId;
    hot.mod = std::move(found);
    return hot.mod.get();
}

void InvalidateThreadHotBaml(std::int32_t streamId = -1) noexcept {
    auto& hot = ThreadHotBaml();
    if (streamId < 0 || hot.streamId == streamId) {
        hot.streamId = -1;
        hot.mod.reset();
    }
}

[[nodiscard]] std::int64_t ArgBamlInt(ValueSpan args, std::size_t idx) noexcept {
    if (idx >= args.size()) {
        return 0;
    }
    std::int64_t iv = 0;
    if (args[idx].tryGetInt64(iv)) {
        return iv;
    }
    EnumValue ev{};
    if (args[idx].tryGetEnum(ev)) {
        return ev.value;
    }
    return 0;
}

[[nodiscard]] float BitsToFloat(std::uint32_t bits) noexcept {
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

} // namespace

std::int32_t MountPinnedBamlStream(
    std::string_view canonicalKey,
    const std::uint8_t* data,
    std::size_t size,
    std::shared_ptr<const void> backingPin,
    const void* ownerTag) {
    InvalidateThreadHotBaml(-1);
    return GlobalBamlRegistry().MountPinned(canonicalKey, data, size, std::move(backingPin), ownerTag);
}

void UnmountPinnedBamlStreamsByOwner(const void* ownerTag) noexcept {
    InvalidateThreadHotBaml(-1);
    GlobalBamlRegistry().UnmountByOwner(ownerTag);
}

std::size_t GetTotalResidentBamlStreamBytes() noexcept {
    return GlobalBamlRegistry().TotalResidentBytes();
}

std::size_t GetTotalMappedBamlStreamBytes() noexcept {
    return GlobalBamlRegistry().TotalMappedBytes();
}

std::size_t GetLiveBamlStreamCount() noexcept {
    return GlobalBamlRegistry().LiveStreamCount();
}

void ClearAllBamlStreamsForTesting() noexcept {
    InvalidateThreadHotBaml(-1);
    GlobalBamlRegistry().ClearAllForTesting();
}

bool RegisterNativeXmlDomBindings(
    BindingRegistry& bindings,
    const ScriptBackendView& backend,
    VisualWorld* world) {
    auto bindVal = [&](const char* name, auto fn) -> bool {
        const std::string bare(name);
        const std::string canon = "Aero.Native::" + bare;
        return bindings.bind(canon, fn, rs_rt::BindingDeterminism::NonDeterministic) &&
               bindings.bind(bare, std::move(fn), rs_rt::BindingDeterminism::NonDeterministic);
    };
    auto bindVoid = [&](const char* name, auto fn) -> bool {
        const std::string bare(name);
        const std::string canon = "Aero.Native::" + bare;
        const std::string natBare = "__rs_native_" + bare;
        const std::string natCanon = "Aero.Native::__rs_native_" + bare;
        return bindings.bind(canon, fn, rs_rt::BindingDeterminism::NonDeterministic) &&
               bindings.bind(natCanon, fn, rs_rt::BindingDeterminism::NonDeterministic) &&
               bindings.bind(natBare, fn, rs_rt::BindingDeterminism::NonDeterministic) &&
               bindings.bind(bare, std::move(fn), rs_rt::BindingDeterminism::NonDeterministic);
    };

    bool ok = true;

    ok &= bindVal("Baml_CompileTransient", [backend](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        std::string scratch;
        const std::string_view xmlView = ExtractStringArgView(backend, args, 0u, scratch);
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().CompileTransient(xmlView))};
    });

    ok &= bindVoid("Baml_ReleaseStream", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto sid = static_cast<std::int32_t>(ArgBamlInt(args, 0u));
        InvalidateThreadHotBaml(sid);
        GlobalBamlRegistry().ReleaseStream(sid);
        return UnifiedValue{std::int64_t{0}};
    });

    ok &= bindVal("Baml_LookupCachedUri", [backend](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        std::string scratch;
        const std::string_view uriView = ExtractStringArgView(backend, args, 0u, scratch);
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().LookupCachedUri(uriView))};
    });

    ok &= bindVal("Baml_OpenUriStream", [backend, world](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        std::string uriScratch;
        const std::string_view rawUri = ExtractStringArgView(backend, args, 0u, uriScratch);
        const std::int64_t cachePolicy = ArgBamlInt(args, 1u); // 0 = transient/dict, 1 = keep in URI LRU
        if (rawUri.empty()) {
            return UnifiedValue{std::int64_t{-1}};
        }

        // 1. Zero-copy mounted ARPK / Assembly .aerors lookup (O(1) hash probe, 0 heap copy)
        {
            const std::uint8_t* zcPtr = nullptr;
            std::size_t zcSize = 0u;
            std::shared_ptr<const void> zcPin;
            std::vector<std::uint8_t> decompFallback;
            std::string canonKey;
            if (AeroResourceRegistry::Global().ResolveBamlBytes(
                    rawUri, {}, zcPtr, zcSize, zcPin, decompFallback, canonKey)) {
                if (zcPtr != nullptr && zcSize > 0u) {
                    const void* ownerTag = zcPin.get();
                    return UnifiedValue{static_cast<std::int64_t>(
                        MountPinnedBamlStream(canonKey, zcPtr, zcSize, std::move(zcPin), ownerTag))};
                }
                if (!decompFallback.empty()) {
                    const std::string_view blobView(
                        reinterpret_cast<const char*>(decompFallback.data()), decompFallback.size());
                    const std::int32_t sid = (cachePolicy != 0)
                        ? GlobalBamlRegistry().CompileCachedUri(rawUri, blobView)
                        : GlobalBamlRegistry().CompileTransient(blobView);
                    return UnifiedValue{static_cast<std::int64_t>(sid)};
                }
            }
        }

        // 2. Existing dynamic URI LRU cache
        if (cachePolicy != 0) {
            const std::int32_t cachedSid = GlobalBamlRegistry().LookupCachedUri(rawUri);
            if (cachedSid > 0) {
                return UnifiedValue{static_cast<std::int64_t>(cachedSid)};
            }
        }

        // 3. Collect search directories from UIResourceStore
        std::vector<std::string> searchDirs;
        std::vector<std::string> fallbackBaseDirs;
        if (world != nullptr) {
            if (const UIResourceStore* store = world->ResourceStore()) {
                searchDirs = store->AssetSearchDirectoriesSnapshot();
                if (const ImageAtlas* storeAtlas = store->TryImages()) {
                    fallbackBaseDirs.push_back(storeAtlas->GetBaseDirectory());
                }
            }
        }
        fallbackBaseDirs.push_back(ImageAtlas::Instance().GetBaseDirectory());

        // 4. Probe precompiled standalone .abml file on disk via OS mmap before raw .xaml fallback
        {
            std::string relAbml = NormalizeAssetUriPath(rawUri);
            while (!relAbml.empty() && relAbml.front() == '/') {
                relAbml.erase(0u, 1u);
            }
            const std::size_t dot = relAbml.rfind('.');
            if (dot != std::string::npos) {
                const std::string_view ext = std::string_view(relAbml).substr(dot);
                if (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml")) {
                    relAbml = relAbml.substr(0u, dot) + ".abml";
                }
            }
            if (str::EndsWith(relAbml, ".abml") || str::EndsWith(relAbml, ".ABML")) {
                auto tryMapAbml = [&](const std::filesystem::path& cand) -> std::int32_t {
                    std::error_code ec;
                    if (!std::filesystem::is_regular_file(cand, ec)) {
                        return -1;
                    }
                    auto mapped = MappedReadOnlyFile::Open(cand);
                    if (!mapped || !HasAeroBamlMagic(mapped->Data(), mapped->Size())) {
                        return -1;
                    }
                    const std::string canon = cand.lexically_normal().generic_string();
                    const std::uint8_t* ptr = mapped->Data();
                    const std::size_t sz = mapped->Size();
                    const void* owner = mapped.get();
                    return MountPinnedBamlStream(canon, ptr, sz, std::move(mapped), owner);
                };

                std::int32_t abmlSid = tryMapAbml(std::filesystem::path(relAbml));
                for (std::size_t i = 0u; abmlSid <= 0 && i < searchDirs.size(); ++i) {
                    if (!searchDirs[i].empty()) {
                        abmlSid = tryMapAbml(std::filesystem::path(searchDirs[i]) / relAbml);
                    }
                }
                if (abmlSid > 0) {
                    return UnifiedValue{static_cast<std::int64_t>(abmlSid)};
                }
            }
        }

        // 5. Fallback to disk .xaml / .abml bytes via ReadTextAssetWithProbes
        std::string loadedParentDir;
        const std::string text = ReadTextAssetWithProbes(rawUri, searchDirs, fallbackBaseDirs, &loadedParentDir);
        if (text.empty()) {
            return UnifiedValue{std::int64_t{-1}};
        }
        if (!loadedParentDir.empty()) {
            if (world != nullptr && world->ResourceStore() != nullptr) {
                UIResourceStore* mutStore = world->ResourceStore();
                mutStore->AddAssetSearchDirectory(loadedParentDir);
                mutStore->Images().AddSearchDirectory(loadedParentDir);
            } else {
                ImageAtlas::Instance().AddSearchDirectory(loadedParentDir);
            }
        }
        if (cachePolicy != 0) {
            InvalidateThreadHotBaml(-1);
            return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().CompileCachedUri(rawUri, text))};
        }
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().CompileTransient(text))};
    });

    ok &= bindVal("Baml_CompileCachedUri", [backend](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        std::string uriScratch;
        std::string xmlScratch;
        const std::string_view uriView = ExtractStringArgView(backend, args, 0u, uriScratch);
        const std::string_view xmlView = ExtractStringArgView(backend, args, 1u, xmlScratch);
        InvalidateThreadHotBaml(-1);
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().CompileCachedUri(uriView, xmlView))};
    });

    ok &= bindVal("Baml_SliceSubtree", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto sid = static_cast<std::int32_t>(ArgBamlInt(args, 0u));
        const auto rootIdx = static_cast<std::uint32_t>(ArgBamlInt(args, 1u));
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().SliceTemplateSubtree(sid, rootIdx))};
    });

    ok &= bindVoid("Baml_ClearUriCache", [](const rs_bc::FunctionReference&, ValueSpan, RuntimeError&) -> std::optional<UnifiedValue> {
        InvalidateThreadHotBaml(-1);
        GlobalBamlRegistry().ClearUriCache();
        return UnifiedValue{std::int64_t{0}};
    });

    ok &= bindVal("Baml_StreamCompactBytes", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        return UnifiedValue{static_cast<std::int64_t>(mod ? mod->CompactPayloadBytes() : 0u)};
    });

    ok &= bindVal("Baml_StreamInfo", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto which = ArgBamlInt(args, 1u);
        if (!mod) {
            return UnifiedValue{std::int64_t{0}};
        }
        switch (which) {
            case 0: return UnifiedValue{static_cast<std::int64_t>(mod->Nodes().size())};
            case 1: return UnifiedValue{static_cast<std::int64_t>(mod->Attrs().size())};
            case 2: return UnifiedValue{static_cast<std::int64_t>(mod->StringCount())};
            case 3: return UnifiedValue{static_cast<std::int64_t>(mod->Bindings().size())};
            case 4: return UnifiedValue{static_cast<std::int64_t>(mod->CompactPayloadBytes())};
            default: return UnifiedValue{std::int64_t{0}};
        }
    });

    ok &= bindVal("Baml_TotalResidentBytes", [](const rs_bc::FunctionReference&, ValueSpan, RuntimeError&) -> std::optional<UnifiedValue> {
        return UnifiedValue{static_cast<std::int64_t>(GlobalBamlRegistry().TotalResidentBytes())};
    });

    ok &= bindVal("Baml_NodeHeader", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const BamlNodeRecord& n = mod->Nodes()[static_cast<std::size_t>(nIdx)];
        const std::int64_t tagEnc = static_cast<std::int64_t>(n.tagKind + 200) & 0x7FFLL;
        const std::int64_t flagsEnc = (static_cast<std::int64_t>(n.nodeFlags) & 0x1FFLL) << 11u;
        const std::int64_t hasAttrs = (n.attrCount > 0u ? 1LL : 0LL) << 20u;
        const std::int64_t hasChildren = (n.childCount > 0u ? 1LL : 0LL) << 21u;
        const std::int64_t hasText = (n.textId != 0u ? 1LL : 0LL) << 22u;
        return UnifiedValue{tagEnc | flagsEnc | hasAttrs | hasChildren | hasText};
    });

    ok &= bindVal("Baml_NodeSubtreeEnd", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        return UnifiedValue{static_cast<std::int64_t>(mod->Nodes()[static_cast<std::size_t>(nIdx)].subtreeEnd)};
    });

    ok &= bindVal("Baml_NodeChildCount", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        return UnifiedValue{static_cast<std::int64_t>(mod->Nodes()[static_cast<std::size_t>(nIdx)].childCount)};
    });

    ok &= bindVal("Baml_NodeFirstAttr", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        return UnifiedValue{static_cast<std::int64_t>(mod->Nodes()[static_cast<std::size_t>(nIdx)].firstAttr)};
    });

    ok &= bindVal("Baml_NodeAttrCount", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        return UnifiedValue{static_cast<std::int64_t>(mod->Nodes()[static_cast<std::size_t>(nIdx)].attrCount)};
    });

    ok &= bindVal("Baml_NodeStrId", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        const auto which = ArgBamlInt(args, 2u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const auto uIdx = static_cast<std::uint32_t>(nIdx);
        const BamlNodeRecord& n = mod->Nodes()[uIdx];
        switch (which) {
            case 0: return UnifiedValue{static_cast<std::int64_t>(n.rawNameId)};
            case 1: return UnifiedValue{static_cast<std::int64_t>(n.localNameId)};
            case 2: return UnifiedValue{static_cast<std::int64_t>(n.textId)};
            case 3: return UnifiedValue{static_cast<std::int64_t>(mod->GetKeyValId(uIdx))};
            case 4: return UnifiedValue{static_cast<std::int64_t>(mod->GetNameValId(uIdx))};
            default: return UnifiedValue{std::int64_t{0}};
        }
    });

    ok &= bindVal("Baml_FindAttrValId", [backend](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto nIdx = ArgBamlInt(args, 1u);
        if (!mod || nIdx < 0 || static_cast<std::size_t>(nIdx) >= mod->Nodes().size()) {
            return UnifiedValue{std::int64_t{-1}};
        }
        std::string scratch;
        const std::string_view attrName = ExtractStringArgView(backend, args, 2u, scratch);
        return UnifiedValue{static_cast<std::int64_t>(mod->FindAttrValId(static_cast<std::uint32_t>(nIdx), attrName))};
    });

    ok &= bindVal("Baml_AttrHeader", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto aIdx = ArgBamlInt(args, 1u);
        if (!mod || aIdx < 0 || static_cast<std::size_t>(aIdx) >= mod->Attrs().size()) {
            return UnifiedValue{std::int64_t{1}}; // extMode = -1 (Ignored)
        }
        const BamlAttrRecord& a = mod->Attrs()[static_cast<std::size_t>(aIdx)];
        const std::int64_t modeEnc = static_cast<std::int64_t>(static_cast<int>(a.extMode) + 2) & 0x7LL;
        const std::int64_t litEnc = (static_cast<std::int64_t>(a.litOp) & 0x3FLL) << 3u;
        const std::int64_t flagsEnc = (static_cast<std::int64_t>(a.attrFlags) & 0x3LL) << 9u;
        const std::int64_t hasLocal = (a.localKeyId != 0u ? 1LL : 0LL) << 11u;
        const auto iv = static_cast<std::int32_t>(a.immBits);
        std::int64_t immInline = 0LL;
        if (iv >= 0 && iv < 65536) {
            immInline = (1LL << 12u) | (static_cast<std::int64_t>(iv) << 13u);
        }
        return UnifiedValue{modeEnc | litEnc | flagsEnc | hasLocal | immInline};
    });

    ok &= bindVal("Baml_AttrStrId", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto aIdx = ArgBamlInt(args, 1u);
        const auto which = ArgBamlInt(args, 2u);
        if (!mod || aIdx < 0 || static_cast<std::size_t>(aIdx) >= mod->Attrs().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const BamlAttrRecord& a = mod->Attrs()[static_cast<std::size_t>(aIdx)];
        switch (which) {
            case 0: return UnifiedValue{static_cast<std::int64_t>(a.nameId)};
            case 1: return UnifiedValue{static_cast<std::int64_t>(a.valId)};
            case 2: return UnifiedValue{static_cast<std::int64_t>(a.propNameId)};
            case 3: return UnifiedValue{static_cast<std::int64_t>(a.localKeyId)};
            case 4: return UnifiedValue{static_cast<std::int64_t>(a.auxId)};
            default: return UnifiedValue{std::int64_t{0}};
        }
    });

    ok &= bindVal("Baml_AttrInt", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto aIdx = ArgBamlInt(args, 1u);
        if (!mod || aIdx < 0 || static_cast<std::size_t>(aIdx) >= mod->Attrs().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const auto iv = static_cast<std::int32_t>(mod->Attrs()[static_cast<std::size_t>(aIdx)].immBits);
        return UnifiedValue{static_cast<std::int64_t>(iv)};
    });

    ok &= bindVal("Baml_AttrUInt", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto aIdx = ArgBamlInt(args, 1u);
        if (!mod || aIdx < 0 || static_cast<std::size_t>(aIdx) >= mod->Attrs().size()) {
            return UnifiedValue{rs_rt::UIntValue{0u}};
        }
        return UnifiedValue{rs_rt::UIntValue{mod->Attrs()[static_cast<std::size_t>(aIdx)].immBits}};
    });

    ok &= bindVal("Baml_AttrFloat", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto aIdx = ArgBamlInt(args, 1u);
        if (!mod || aIdx < 0 || static_cast<std::size_t>(aIdx) >= mod->Attrs().size()) {
            return UnifiedValue{FloatValue{0.0f}};
        }
        return UnifiedValue{FloatValue{BitsToFloat(mod->Attrs()[static_cast<std::size_t>(aIdx)].immBits)}};
    });

    ok &= bindVal("Baml_Float4Comp", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto fIdx = ArgBamlInt(args, 1u);
        const auto comp = ArgBamlInt(args, 2u);
        if (!mod || fIdx < 0 || static_cast<std::size_t>(fIdx) >= mod->Float4s().size() || comp < 0 || comp > 3) {
            return UnifiedValue{FloatValue{0.0f}};
        }
        return UnifiedValue{FloatValue{mod->Float4s()[static_cast<std::size_t>(fIdx)].v[comp]}};
    });

    ok &= bindVal("Baml_BindingMeta", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto bIdx = ArgBamlInt(args, 1u);
        if (!mod || bIdx < 0 || static_cast<std::size_t>(bIdx) >= mod->Bindings().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const BamlBindingRecord& b = mod->Bindings()[static_cast<std::size_t>(bIdx)];
        const std::int64_t packed =
            (static_cast<std::int64_t>(b.mode) & 0x3LL) |
            ((static_cast<std::int64_t>(b.bindFlags) & 0xFFLL) << 2u);
        return UnifiedValue{packed};
    });

    ok &= bindVal("Baml_BindingStrId", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto bIdx = ArgBamlInt(args, 1u);
        const auto field = ArgBamlInt(args, 2u);
        if (!mod || bIdx < 0 || static_cast<std::size_t>(bIdx) >= mod->Bindings().size()) {
            return UnifiedValue{std::int64_t{0}};
        }
        const BamlBindingRecord& b = mod->Bindings()[static_cast<std::size_t>(bIdx)];
        switch (field) {
            case 0: return UnifiedValue{static_cast<std::int64_t>(b.pathId)};
            case 1: return UnifiedValue{static_cast<std::int64_t>(b.elementNameId)};
            case 2: return UnifiedValue{static_cast<std::int64_t>(b.converterKeyId)};
            case 3: return UnifiedValue{static_cast<std::int64_t>(b.converterParamId)};
            case 4: return UnifiedValue{static_cast<std::int64_t>(b.stringFormatId)};
            case 5: return UnifiedValue{static_cast<std::int64_t>(b.relativeSourceModeId)};
            case 6: return UnifiedValue{static_cast<std::int64_t>(b.ancestorTypeId)};
            case 7: return UnifiedValue{static_cast<std::int64_t>(b.fallbackStrId)};
            case 8: return UnifiedValue{static_cast<std::int64_t>(b.targetNullStrId)};
            case 9: return UnifiedValue{static_cast<std::int64_t>(b.explicitSourceStrId)};
            default: return UnifiedValue{std::int64_t{0}};
        }
    });

    ok &= bindVal("Baml_GetString", [](const rs_bc::FunctionReference&, ValueSpan args, RuntimeError&) -> std::optional<UnifiedValue> {
        const auto* mod = ResolveBamlFast(static_cast<std::int32_t>(ArgBamlInt(args, 0u)));
        const auto strId = ArgBamlInt(args, 1u);
        if (!mod || strId <= 0) {
            return UnifiedValue{StringValue{std::string{}}};
        }
        const std::string_view sv = mod->GetString(static_cast<std::uint32_t>(strId));
        return UnifiedValue{StringValue{std::string(sv)}};
    });

    return ok;
}

} // namespace aero
