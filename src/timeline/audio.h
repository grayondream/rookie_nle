#pragma once

#include <cstdint>
#include <limits>

#include "core/frame.h"

namespace rookie::nle {

inline constexpr int kAudioBlockSamples = 1024;

struct AudioWorkDesc {
    enum class Kind {
        Mix,
        Resample,
        TimeStretch,
    };

    Kind kind{Kind::Mix};
    Rational ratio{1, 1};
    int sample_rate{48000};
    int block_samples{kAudioBlockSamples};
};

[[nodiscard]] inline std::int64_t audio_sample_for_frame(FrameNumber frame,
                                                         const Rational& frame_rate,
                                                         int sample_rate) {
    if (frame <= 0 || !frame_rate.valid() || frame_rate.num <= 0 || sample_rate <= 0) {
        return 0;
    }
    using Wide = __int128_t;
    const Wide numerator = static_cast<Wide>(frame) * static_cast<Wide>(sample_rate) *
                           static_cast<Wide>(frame_rate.den);
    return static_cast<std::int64_t>(numerator / static_cast<Wide>(frame_rate.num));
}

[[nodiscard]] inline FrameNumber frame_for_audio_sample(std::int64_t sample,
                                                        const Rational& frame_rate,
                                                        int sample_rate) {
    if (sample <= 0 || !frame_rate.valid() || frame_rate.num <= 0 || sample_rate <= 0) {
        return 0;
    }
    using Wide = __int128_t;
    const Wide numerator = static_cast<Wide>(sample) * static_cast<Wide>(frame_rate.num);
    const Wide denominator = static_cast<Wide>(sample_rate) * static_cast<Wide>(frame_rate.den);
    const Wide frame = numerator / denominator;
    if (frame > std::numeric_limits<FrameNumber>::max()) {
        return std::numeric_limits<FrameNumber>::max();
    }
    return static_cast<FrameNumber>(frame);
}

[[nodiscard]] inline AudioWorkDesc make_audio_work_desc(AudioWorkDesc::Kind kind,
                                                        Rational ratio, int sample_rate) {
    AudioWorkDesc desc;
    desc.kind = kind;
    desc.ratio = ratio;
    desc.sample_rate = sample_rate;
    desc.block_samples = kAudioBlockSamples;
    return desc;
}

}  // namespace rookie::nle
