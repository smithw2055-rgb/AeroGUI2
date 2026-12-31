#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "aero/visual/VisualExtension.hpp"
#include "aero/visual/VisualTree.hpp"

namespace aero {
class PagedRenderTree;
class UIResourceStore;
} // namespace aero

namespace aero::media {

inline constexpr std::string_view kMediaExtensionId = "aero.media";
inline constexpr std::uint8_t kMediaRoleElement = 1u;

enum class MediaState : std::uint8_t {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
    Ended = 3,
    Failed = 4,
};

struct MediaElementState {
    std::string source;
    Stretch stretch = Stretch::Uniform;
    bool autoPlay = true;
    bool isLooping = false;
    bool isMuted = false;
    float volume = 1.0f;
    float speedRatio = 1.0f;
    std::uint32_t textureId = 0u;
    std::uint32_t naturalWidth = 0u;
    std::uint32_t naturalHeight = 0u;
    double durationSeconds = 0.0;
    double positionSeconds = 0.0;
    MediaState state = MediaState::Stopped;
    bool hasAudio = false;
    std::string lastError;
};

class MediaFoundationDecoder;

// ============================================================================
// MediaVisualExtension — Windows Media Foundation MediaElement Extension
// ============================================================================
// Plays .webm (VP8/VP9), .mp4 (H.264/HEVC), .wmv, etc. via Windows built-in
// Media Foundation (IMFSourceReader + optional waveOut PCM audio).
// Compiled under C++17 /GR- (no RTTI). Windows-only target (AeroGUI::Media).

class MediaVisualExtension final : public IVisualExtension {
public:
    MediaVisualExtension();
    ~MediaVisualExtension() override;

    [[nodiscard]] std::string_view ExtensionId() const noexcept override { return kMediaExtensionId; }

    void OnNodeDestroyed(VisualWorld& world, VisualNode& node) noexcept override;
    void OnWorldCleared(VisualWorld& world) noexcept override;

    [[nodiscard]] bool HandlesMeasure(const VisualWorld& world, const VisualNode& node) const noexcept override;
    [[nodiscard]] Size MeasureNode(
        const VisualWorld& world,
        const VisualNode& node,
        float innerAvailW,
        float innerAvailH) const override;

    [[nodiscard]] bool HandlesRender(const VisualWorld& world, const VisualNode& node) const noexcept override;
    std::size_t EmitRenderNodes(
        PagedRenderTree& outTree,
        const VisualWorld& world,
        const VisualNode& node,
        const Rect& rect,
        float effOpacity,
        const Matrix2D& world2D,
        const Matrix4x4& world3D,
        bool has3D,
        BlendingMode blend) const override;

    void SetWakeCallback(void (*wakeFn)(void*) noexcept, void* userData) noexcept override;
    bool Step(VisualWorld& world, float dtSeconds, bool& outRequestScriptSync) override;
    [[nodiscard]] bool HasActiveWork(const VisualWorld& world) const noexcept override;

    bool RegisterHostBindings(
        BindingRegistry& bindings,
        VisualWorld& world,
        ExecutionDomainContext& domains) override;

    // Public C++ API
    [[nodiscard]] bool IsOwnedMediaNode(const VisualNode& node) const noexcept {
        return node.extensionOwnerTag == OwnerTag() && node.extensionRole == kMediaRoleElement;
    }

    bool AttachMediaRole(VisualWorld& world, VisualNodeId id) noexcept;
    bool SetSource(VisualWorld& world, VisualNodeId id, std::string_view uri);
    bool SetSourceMemory(VisualWorld& world, VisualNodeId id, std::string_view debugUri, const std::uint8_t* bytes, std::size_t byteSize);
    bool SetStretch(VisualWorld& world, VisualNodeId id, Stretch stretch);
    bool SetLooping(VisualWorld& world, VisualNodeId id, bool looping);
    bool SetAutoPlay(VisualWorld& world, VisualNodeId id, bool autoPlay);
    bool SetVolume(VisualWorld& world, VisualNodeId id, float volume);
    bool SetMuted(VisualWorld& world, VisualNodeId id, bool muted);
    bool SetSpeedRatio(VisualWorld& world, VisualNodeId id, float speedRatio);

    bool Play(VisualWorld& world, VisualNodeId id);
    bool Pause(VisualWorld& world, VisualNodeId id);
    bool Stop(VisualWorld& world, VisualNodeId id);
    bool Close(VisualWorld& world, VisualNodeId id);
    bool Seek(VisualWorld& world, VisualNodeId id, double seconds);

    void AddSearchDirectory(std::string_view dir);
    void ClearSearchDirectories() noexcept;

    [[nodiscard]] const MediaElementState* GetState(VisualNodeId id) const noexcept;

private:
    struct Entry {
        VisualNodeId nodeId{};
        MediaElementState state{};
        std::unique_ptr<MediaFoundationDecoder> decoder;
        bool openPending = false;
        bool firstFrameReady = false;
    };

    Entry* FindEntry(VisualNodeId id) noexcept;
    const Entry* FindEntry(VisualNodeId id) const noexcept;
    Entry& EnsureEntry(VisualWorld& world, VisualNodeId id);
    void ReleaseEntryResources(Entry& entry) noexcept;
    bool OpenEntryFromResolvedSource(VisualWorld& world, Entry& entry);
    void RequestWake() const noexcept;

    std::unordered_map<std::uint32_t, Entry> entries_;
    std::vector<std::string> searchDirs_;
    void (*wakeFn_)(void*) noexcept = nullptr;
    void* wakeUserData_ = nullptr;
};

void RegisterMediaExtension();
void UnregisterMediaExtension();
MediaVisualExtension* EnsureMediaExtension(VisualWorld& world);
MediaVisualExtension* GetMediaExtension(VisualWorld& world) noexcept;
const MediaVisualExtension* GetMediaExtension(const VisualWorld& world) noexcept;
VisualNodeId CreateMediaElementNode(VisualWorld& world);

} // namespace aero::media
