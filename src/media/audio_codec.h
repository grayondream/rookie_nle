#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rookie::nle {

enum class AudioCodecBackendKind {
    Auto,
    FFmpeg,
};

struct AudioStreamInfo {
    int stream_index{-1};
    std::string codec_name{};
    int sample_rate{48000};
    int channels{2};
    std::int64_t duration_ms{0};

    bool operator==(const AudioStreamInfo&) const noexcept = default;
};

struct AudioDecodeOptions {
    // -1 selects the best audio stream in the container.
    int stream_index{-1};
    int target_sample_rate{48000};
    int target_channels{2};
    AudioCodecBackendKind backend{AudioCodecBackendKind::Auto};
};

struct AudioPcmChunk {
    int sample_rate{48000};
    int channels{2};
    // Sample index of the first frame in samples, measured at sample_rate from stream start.
    std::int64_t start_sample{0};
    // Interleaved float32 PCM in [-1, 1].
    std::vector<float> samples{};
};

}  // namespace rookie::nle
