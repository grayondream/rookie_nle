#pragma once

#include <filesystem>
#include <memory>

#include "graph/node.h"
#include "media/video_codec.h"
#include "schedule/playback_clock.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct RenderRequest {
    TimelineVersion timeline_version{0};
    FrameRange range{0, 0};
    OutputSpec output{};
    RenderMode mode{RenderMode::Preview};
    bool debug_dump_nodes{false};
    bool strict_mode{false};
    FrameNumber prefetch_frames{4};
    ProgressCallback on_progress{};
    std::shared_ptr<FrameSink> sink{};
    std::filesystem::path encode_output_path{};
    VideoEncodeOptions encode_options{};
    std::filesystem::path media_root{};
    std::uint64_t request_generation{0};
};

struct PlaybackContext {
    PlaybackClock* clock{nullptr};
    int audio_sample_rate{48000};
};

}  // namespace rookie::nle
