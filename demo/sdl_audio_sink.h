#pragma once

#include <SDL.h>

#include <chrono>
#include <cstdint>
#include <mutex>

#include "nle/nle.h"

namespace rookie::nle::demo {

// SDL2 queue-based audio sink. If no audio device can be opened it falls back to a wall-clock
// silent sink so video playback still advances in sync.
class SdlAudioSink final : public AudioSink {
public:
    SdlAudioSink() = default;
    ~SdlAudioSink() override;

    SdlAudioSink(const SdlAudioSink&) = delete;
    SdlAudioSink& operator=(const SdlAudioSink&) = delete;

    base::Status submit(const AudioBuffer& buffer) override;
    void flush() override;
    [[nodiscard]] std::int64_t played_samples() const override;
    [[nodiscard]] std::int64_t queued_samples() const override;

private:
    void open_device_locked(int sample_rate, int channels);
    void close_device_locked() noexcept;
    void flush_locked() noexcept;
    [[nodiscard]] std::int64_t played_locked() const;
    [[nodiscard]] std::int64_t queued_locked() const;

    mutable std::mutex mutex_{};
    SDL_AudioDeviceID device_id_{0};
    int device_rate_{0};
    int device_channels_{0};
    std::int64_t submitted_frames_{0};
    bool fallback_{false};
    bool fallback_started_{false};
    std::chrono::steady_clock::time_point fallback_start_{};
};

}  // namespace rookie::nle::demo
