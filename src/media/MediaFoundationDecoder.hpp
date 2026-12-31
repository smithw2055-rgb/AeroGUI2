#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aero/media/MediaVisualExtension.hpp"

namespace aero::media {

class MediaFoundationDecoder final {
public:
    MediaFoundationDecoder();
    ~MediaFoundationDecoder();

    MediaFoundationDecoder(const MediaFoundationDecoder&) = delete;
    MediaFoundationDecoder& operator=(const MediaFoundationDecoder&) = delete;

    bool OpenFile(std::string_view utf8Path);
    bool OpenMemory(const std::uint8_t* bytes, std::size_t byteSize, std::string_view debugName = {});
    void Close() noexcept;

    void Play() noexcept;
    void Pause() noexcept;
    void Stop() noexcept;
    bool Seek(double seconds) noexcept;

    void SetLooping(bool looping) noexcept;
    void SetVolume(float volume) noexcept;
    void SetMuted(bool muted) noexcept;
    void SetSpeedRatio(float speedRatio) noexcept;
    // Cap decoded RGBA upload resolution to avoid wasting CPU/bandwidth when
    // displaying 1080p video inside smaller HUD/cutscene rectangles.
    // NaturalWidth()/NaturalHeight() continue reporting the original codec size.
    void SetMaxOutputSize(std::uint32_t maxWidth, std::uint32_t maxHeight) noexcept;

    // Non-blocking poll on the UI/render thread: copies out the latest frame
    // produced by the background Media Foundation decode thread.
    // Returns true if a new video frame is ready to be consumed.
    bool Step(double dtSeconds);

    [[nodiscard]] bool ConsumeFrame(
        std::uint32_t& outWidth,
        std::uint32_t& outHeight,
        std::vector<std::uint8_t>& outRgba) noexcept;

    // Return a previously consumed RGBA buffer so the decoder can reuse its
    // allocation without heap churn on every video frame.
    void RecycleFrameBuffer(std::vector<std::uint8_t>&& buffer) noexcept;

    [[nodiscard]] MediaState State() const noexcept;
    [[nodiscard]] std::uint32_t NaturalWidth() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t NaturalHeight() const noexcept { return height_; }
    [[nodiscard]] double DurationSeconds() const noexcept { return durationSec_; }
    [[nodiscard]] double PositionSeconds() const noexcept;
    [[nodiscard]] bool HasAudio() const noexcept { return hasAudio_; }
    [[nodiscard]] const std::string& LastError() const noexcept { return lastError_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::uint32_t width_ = 0u;
    std::uint32_t height_ = 0u;
    std::uint32_t maxOutWidth_ = 960u;
    std::uint32_t maxOutHeight_ = 540u;
    double durationSec_ = 0.0;
    bool hasAudio_ = false;
    bool looping_ = false;
    bool muted_ = false;
    float volume_ = 1.0f;
    float speedRatio_ = 1.0f;
    MediaState openState_ = MediaState::Stopped;
    std::string lastError_;
};

} // namespace aero::media
