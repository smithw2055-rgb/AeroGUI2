#pragma once

#include <cstdint>
#include <string_view>

namespace aero {

using AudioVoiceHandle = std::uint64_t;

struct AudioTriggerDesc {
    std::string_view uri;
    float volume = 1.0f;
    float pitch = 1.0f;
    float pan = 0.0f;
    bool loop = false;
    std::uint32_t busId = 0u;
};

class IAudioProvider {
public:
    virtual ~IAudioProvider() = default;

    virtual AudioVoiceHandle PlaySound(const AudioTriggerDesc& desc) noexcept = 0;
    virtual void StopSound(AudioVoiceHandle voice) noexcept = 0;
    virtual void StopAll() noexcept = 0;
    virtual void SetMasterVolume(float volume) noexcept = 0;
};

class NullAudioProvider final : public IAudioProvider {
public:
    [[nodiscard]] static NullAudioProvider& Instance() noexcept;

    AudioVoiceHandle PlaySound(const AudioTriggerDesc& desc) noexcept override;
    void StopSound(AudioVoiceHandle voice) noexcept override;
    void StopAll() noexcept override;
    void SetMasterVolume(float volume) noexcept override;

    [[nodiscard]] std::uint64_t TriggerCount() const noexcept { return triggerCount_; }
    [[nodiscard]] std::uint64_t ActiveVoiceCount() const noexcept { return activeVoiceCount_; }
    [[nodiscard]] float MasterVolume() const noexcept { return masterVolume_; }

private:
    std::uint64_t nextVoiceId_ = 1u;
    std::uint64_t triggerCount_ = 0u;
    std::uint64_t activeVoiceCount_ = 0u;
    float masterVolume_ = 1.0f;
};

} // namespace aero
