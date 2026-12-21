#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include "core/frame.h"

namespace rookie::nle {

class PlaybackClock {
public:
    virtual ~PlaybackClock() = default;
    [[nodiscard]] virtual FrameNumber current_frame() const = 0;
    [[nodiscard]] virtual bool is_audio_driven() const = 0;
};

class AudioPlaybackClock : public PlaybackClock {
public:
    AudioPlaybackClock(Rational project_frame_rate, int sample_rate,
                       FrameNumber start_frame = 0);

    [[nodiscard]] FrameNumber current_frame() const override;
    [[nodiscard]] bool is_audio_driven() const override {
        return true;
    }
    [[nodiscard]] bool valid() const noexcept;

    void set_played_samples(std::int64_t samples);
    void add_played_samples(std::int64_t samples);
    void reset();
    [[nodiscard]] std::int64_t played_samples() const noexcept;
    [[nodiscard]] int sample_rate() const noexcept {
        return sample_rate_;
    }
    [[nodiscard]] const Rational& project_frame_rate() const noexcept {
        return project_frame_rate_;
    }

private:
    Rational project_frame_rate_{30, 1};
    int sample_rate_{48000};
    FrameNumber start_frame_{0};
    std::atomic<std::int64_t> played_samples_{0};
};

class SystemPlaybackClock : public PlaybackClock {
public:
    SystemPlaybackClock(Rational project_frame_rate, FrameNumber start_frame = 0);

    [[nodiscard]] FrameNumber current_frame() const override;
    [[nodiscard]] bool is_audio_driven() const override {
        return false;
    }

private:
    Rational project_frame_rate_{30, 1};
    FrameNumber start_frame_{0};
    std::chrono::steady_clock::time_point start_time_{};
};

}  // namespace rookie::nle
