#include "schedule/playback_clock.h"

#include <algorithm>
#include <limits>

namespace rookie::nle {
namespace {

using Wide = __int128_t;

FrameNumber frame_from_samples(std::int64_t samples, const Rational& rate, int sample_rate,
                               FrameNumber start_frame) {
    if (samples <= 0 || !rate.valid() || rate.num <= 0 || sample_rate <= 0) {
        return start_frame;
    }
    const Wide numerator = static_cast<Wide>(samples) * static_cast<Wide>(rate.num);
    const Wide denominator =
        static_cast<Wide>(rate.den) * static_cast<Wide>(sample_rate);
    const Wide frame = numerator / denominator;
    const Wide result = static_cast<Wide>(start_frame) + frame;
    if (result > std::numeric_limits<FrameNumber>::max()) {
        return std::numeric_limits<FrameNumber>::max();
    }
    return static_cast<FrameNumber>(result);
}

}  // namespace

AudioPlaybackClock::AudioPlaybackClock(Rational project_frame_rate, int sample_rate,
                                       FrameNumber start_frame)
    : project_frame_rate_(project_frame_rate),
      sample_rate_(sample_rate),
      start_frame_(start_frame) {}

bool AudioPlaybackClock::valid() const noexcept {
    return project_frame_rate_.valid() && project_frame_rate_.num > 0 && sample_rate_ > 0;
}

FrameNumber AudioPlaybackClock::current_frame() const {
    if (!valid()) {
        return start_frame_;
    }
    return frame_from_samples(played_samples_.load(), project_frame_rate_, sample_rate_,
                              start_frame_);
}

void AudioPlaybackClock::set_played_samples(std::int64_t samples) {
    played_samples_.store(std::max<std::int64_t>(0, samples));
}

void AudioPlaybackClock::add_played_samples(std::int64_t samples) {
    std::int64_t current = played_samples_.load();
    while (true) {
        const std::int64_t next = std::max<std::int64_t>(0, current + samples);
        if (played_samples_.compare_exchange_weak(current, next)) {
            return;
        }
    }
}

void AudioPlaybackClock::reset() {
    played_samples_.store(0);
}

std::int64_t AudioPlaybackClock::played_samples() const noexcept {
    return played_samples_.load();
}

SystemPlaybackClock::SystemPlaybackClock(Rational project_frame_rate, FrameNumber start_frame)
    : project_frame_rate_(project_frame_rate),
      start_frame_(start_frame),
      start_time_(std::chrono::steady_clock::now()) {}

FrameNumber SystemPlaybackClock::current_frame() const {
    if (!project_frame_rate_.valid() || project_frame_rate_.num <= 0) {
        return start_frame_;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start_time_;
    const std::int64_t elapsed_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    if (elapsed_ns <= 0) {
        return start_frame_;
    }
    const Wide numerator = static_cast<Wide>(elapsed_ns) *
                           static_cast<Wide>(project_frame_rate_.num);
    const Wide denominator =
        static_cast<Wide>(1000000000LL) * static_cast<Wide>(project_frame_rate_.den);
    const Wide result = static_cast<Wide>(start_frame_) + numerator / denominator;
    if (result > std::numeric_limits<FrameNumber>::max()) {
        return std::numeric_limits<FrameNumber>::max();
    }
    return static_cast<FrameNumber>(result);
}

}  // namespace rookie::nle
