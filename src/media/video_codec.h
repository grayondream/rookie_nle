#pragma once

#include <cstdint>
#include <string>

#include "core/codec_value.h"
#include "core/frame.h"
#include "core/media_value.h"

namespace rookie::nle {

struct VideoStreamInfo {
    int stream_index{-1};
    std::string codec_name{};
    Resolution resolution{};
    Rational frame_rate{30, 1};
    FrameNumber frame_count{0};
    std::int64_t duration_ms{0};
    PixelFormat output_format{PixelFormat::RGBA8Unorm};
    bool hardware_decode{false};
    std::string hardware_device{};

    bool operator==(const VideoStreamInfo&) const noexcept = default;
};

struct VideoDecodeOptions {
    // -1 selects the first video stream in the container.
    int stream_index{-1};
    // Invalid resolution keeps the source resolution.
    Resolution target_resolution{};
    PixelFormat target_format{PixelFormat::RGBA8Unorm};
    VideoCodecBackendKind backend{VideoCodecBackendKind::Auto};
    // Automatically detects FFmpeg hardware decoders and keeps software decode as a fallback.
    bool prefer_hardware{true};
};

struct VideoEncodeOptions {
    Resolution resolution{};
    Rational frame_rate{30, 1};
    PixelFormat input_format{PixelFormat::RGBA8Unorm};
    std::string codec{"mpeg4"};
    std::int64_t bitrate{2'000'000};
    int gop_size{12};
    VideoCodecBackendKind backend{VideoCodecBackendKind::Auto};
};

}  // namespace rookie::nle
