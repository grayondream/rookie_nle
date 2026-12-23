#include "ops/analysis_nodes.h"

#include <filesystem>
#include <utility>
#include <vector>

#include "media/video_decoder.h"

namespace rookie::nle {

MotionTrackNode::MotionTrackNode(NodeId id, std::filesystem::path media_path, FrameRange range,
                                 VideoDecodeOptions decode_options, std::string output_key)
    : OperationNode(id),
      media_path_(std::move(media_path)),
      range_(range),
      decode_options_(std::move(decode_options)),
      output_key_(std::move(output_key)) {}

base::Status MotionTrackNode::execute(OperationContext& context) {
    if (media_path_.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "motion track media path is empty");
    }
    if (!range_.valid() || range_.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "motion track frame range is invalid or empty");
    }
    if (context.cancelled()) {
        return base::Status::error(base::ErrorCode::kCancelled, "motion track cancelled");
    }
    context.report(ProgressState::Running, 0, range_.duration, "opening media");
    VideoDecodeOptions options = decode_options_;
    options.stream_index = decode_options_.stream_index;
    options.target_format = PixelFormat::RGBA8Unorm;
    auto decoder = VideoDecoder::open(media_path_, options);
    if (!decoder.ok()) {
        return decoder.status();
    }
    if (range_.start > 0) {
        const base::Status seek = decoder.value().seek(range_.start);
        if (!seek.ok()) {
            return seek;
        }
    }
    std::vector<FrameData> frames;
    frames.reserve(static_cast<std::size_t>(range_.duration));
    for (FrameNumber index = 0; index < range_.duration; ++index) {
        if (context.cancelled()) {
            return base::Status::error(base::ErrorCode::kCancelled, "motion track cancelled");
        }
        auto decoded = decoder.value().decode_next();
        if (!decoded.ok()) {
            return decoded.status();
        }
        if (!decoded.value().has_value()) {
            break;
        }
        frames.push_back(std::move(*decoded.value()));
        context.report(ProgressState::Running, index + 1, range_.duration, "decoding");
    }
    if (frames.empty()) {
        return base::Status::error(base::ErrorCode::kOutOfRange,
                                   "motion track decoded no frames");
    }
    auto tracker = MotionTracker::create();
    if (!tracker.ok()) {
        return tracker.status();
    }
    context.report(ProgressState::Running, range_.duration, range_.duration, "tracking");
    TrackData data;
    const base::Status tracked = tracker.value().track(frames, data);
    if (!tracked.ok()) {
        return tracked;
    }
    context.outputs[output_key_] = std::move(data);
    context.report(ProgressState::Completed, range_.duration, range_.duration, "tracked");
    return base::Status::success();
}

}  // namespace rookie::nle
