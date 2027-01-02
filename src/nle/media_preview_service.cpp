#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

#include "media/audio_decoder.h"
#include "media/media_validation.h"
#include "media/video_decoder.h"
#include "nle/services.h"
#include "nle/session_impl.h"
#include "plugin/task_node.h"
#include "timeline/audio.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {
namespace {

base::Status run_preview_task(const NleSessionImpl& session, const std::string& type_id,
                              const std::vector<std::uint8_t>& input) {
    if (session.node_registry == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "session node registry is unavailable");
    }
    auto task = session.node_registry->create_task(type_id);
    if (!task.ok()) {
        return task.status();
    }
    TaskExecutionContext context;
    context.type_id = type_id;
    context.range = FrameRange{0, 1};
    context.inputs.push_back(TaskArtifact{"preview_request", input});
    TaskArtifact output;
    return task.value()->execute(context, output);
}

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

base::Status not_found(std::string message) {
    return base::Status::error(base::ErrorCode::kNotFound, std::move(message));
}

Resolution fit_resolution(Resolution source, int max_width, int max_height) {
    const int limit_width = std::max(1, max_width);
    const int limit_height = std::max(1, max_height);
    if (!source.valid()) {
        return Resolution{limit_width, limit_height};
    }
    const double scale = std::min(static_cast<double>(limit_width) / source.width,
                                  static_cast<double>(limit_height) / source.height);
    if (scale >= 1.0) {
        return source;
    }
    const int width = std::max(2, static_cast<int>(std::lround(source.width * scale)));
    const int height = std::max(2, static_cast<int>(std::lround(source.height * scale)));
    return Resolution{width, height};
}

Resolution fit_request(Resolution source, int width, int height) {
    if (width <= 0 && height <= 0) {
        return fit_resolution(source, 160, 90);
    }
    if (width <= 0) {
        return fit_resolution(source, height * 16, height);
    }
    if (height <= 0) {
        return fit_resolution(source, width, width);
    }
    return fit_resolution(source, width, height);
}

std::filesystem::path resolve_media_path(const NleSessionImpl& session, const MediaRef& media) {
    return resolve_project_path(media.path, session.media_root());
}

}  // namespace

base::Result<ThumbnailResult> MediaService::thumbnail(MediaId id, Resolution max_size) const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const auto asset = session_->public_media_asset(id);
    if (!asset.has_value()) {
        return not_found("media asset not found");
    }
    if (asset->offline) {
        return base::Status::error(base::ErrorCode::kNotFound, "media asset is offline");
    }
    if (asset->type == MediaType::Audio) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "audio assets do not provide video thumbnails");
    }
    const std::filesystem::path path = resolve_project_path(asset->path, session_->media_root());
    const std::string path_text = path.generic_string();
    const auto path_status =
        run_preview_task(*session_, "rookie.task.media_thumbnail",
                         std::vector<std::uint8_t>(path_text.begin(), path_text.end()));
    if (!path_status.ok()) {
        return path_status;
    }
    VideoDecodeOptions options;
    options.target_format = PixelFormat::RGBA8Unorm;
    options.target_resolution =
        fit_resolution(asset->resolution, max_size.width > 0 ? max_size.width : 320,
                       max_size.height > 0 ? max_size.height : 180);
    auto decoder = VideoDecoder::open(path, options);
    if (!decoder.ok()) {
        return decoder.status();
    }
    auto decoded = decoder.value().decode_frame(0);
    if (!decoded.ok()) {
        return decoded.status();
    }
    ThumbnailResult result;
    result.frame = 0;
    result.resolution = decoded.value().desc.resolution;
    if (!result.resolution.valid()) {
        result.resolution = options.target_resolution;
    }
    const std::size_t required =
        static_cast<std::size_t>(result.resolution.width) * result.resolution.height * 4U;
    if (decoded.value().bytes.size() < required) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "decoded thumbnail frame is truncated");
    }
    result.rgba8.assign(decoded.value().bytes.begin(),
                        decoded.value().bytes.begin() + static_cast<std::ptrdiff_t>(required));
    return result;
}

base::Result<std::vector<ClipThumbnail>> TimelineService::clip_thumbnails(
    const ClipThumbnailRequest& request) const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (request.timeline_frames.empty()) {
        return invalid("clip thumbnail frame list is empty");
    }
    const Timeline* timeline = session_->displayed_timeline();
    if (timeline == nullptr) {
        return not_found("timeline is not available");
    }
    const Clip* clip = timeline->find_clip(request.clip_id);
    if (clip == nullptr) {
        return not_found("clip not found");
    }
    const MediaRef* media = clip->media_source();
    if (media == nullptr) {
        return invalid("clip is not backed by a media source");
    }
    if (media->offline || clip->flags.offline) {
        return base::Status::error(base::ErrorCode::kNotFound, "clip media is offline");
    }
    const std::string media_path = resolve_media_path(*session_, *media).generic_string();
    const auto task_status =
        run_preview_task(*session_, "rookie.task.clip_thumbnails",
                         std::vector<std::uint8_t>(media_path.begin(), media_path.end()));
    if (!task_status.ok()) {
        return task_status;
    }
    VideoDecodeOptions options;
    options.stream_index = media->stream_index >= 0 ? media->stream_index : -1;
    options.target_format = PixelFormat::RGBA8Unorm;
    options.target_resolution = fit_request(media->resolution, request.width, request.height);
    auto decoder = VideoDecoder::open(resolve_media_path(*session_, *media), options);
    if (!decoder.ok()) {
        return decoder.status();
    }
    std::vector<ClipThumbnail> thumbnails;
    thumbnails.reserve(request.timeline_frames.size());
    for (const FrameNumber timeline_frame : request.timeline_frames) {
        FrameNumber source_frame =
            map_clip_frame(*clip, timeline->project_frame_rate, timeline_frame);
        if (clip->source_range.valid() && !clip->source_range.empty()) {
            source_frame =
                std::clamp(source_frame, clip->source_range.start, clip->source_range.end() - 1);
        }
        auto decoded = decoder.value().decode_frame(source_frame);
        if (!decoded.ok()) {
            continue;
        }
        ClipThumbnail item;
        item.timeline_frame = timeline_frame;
        item.source_frame = source_frame;
        item.resolution = decoded.value().desc.resolution;
        if (!item.resolution.valid()) {
            item.resolution = options.target_resolution;
        }
        const std::size_t required =
            static_cast<std::size_t>(item.resolution.width) * item.resolution.height * 4U;
        if (decoded.value().bytes.size() < required) {
            continue;
        }
        item.rgba8.assign(decoded.value().bytes.begin(),
                          decoded.value().bytes.begin() + static_cast<std::ptrdiff_t>(required));
        thumbnails.push_back(std::move(item));
    }
    if (thumbnails.empty()) {
        return base::Status::error(base::ErrorCode::kOutOfRange,
                                   "no clip thumbnails could be decoded");
    }
    return thumbnails;
}

base::Result<AudioWaveformSnapshot> TimelineService::audio_waveform(
    const AudioWaveformQuery& query) const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const Timeline* timeline = session_->displayed_timeline();
    if (timeline == nullptr) {
        return not_found("timeline is not available");
    }
    const Clip* clip = timeline->find_clip(query.clip_id);
    if (clip == nullptr) {
        return not_found("clip not found");
    }
    const MediaRef* media = clip->media_source();
    if (media == nullptr) {
        return invalid("clip is not backed by a media source");
    }
    if (media->offline || clip->flags.offline) {
        return base::Status::error(base::ErrorCode::kNotFound, "clip media is offline");
    }
    if (!timeline->project_frame_rate.valid() || timeline->project_frame_rate.num <= 0) {
        return invalid("timeline frame rate is invalid");
    }
    const int buckets = std::clamp(query.buckets, 1, 4096);
    const int sample_rate = timeline->audio_sample_rate > 0 ? timeline->audio_sample_rate : 48000;
    const std::int64_t timeline_samples = audio_sample_for_frame(
        clip->timeline_range.duration, timeline->project_frame_rate, sample_rate);
    const std::int64_t source_start =
        audio_sample_for_frame(clip->source_range.start, clip->source_frame_rate, sample_rate);
    const std::int64_t source_duration =
        audio_sample_for_frame(clip->source_range.duration, clip->source_frame_rate, sample_rate);
    if (timeline_samples <= 0 || source_duration <= 0) {
        return invalid("clip has no audible duration");
    }
    const std::string audio_path = resolve_media_path(*session_, *media).generic_string();
    const auto waveform_task_status =
        run_preview_task(*session_, "rookie.task.audio_waveform",
                         std::vector<std::uint8_t>(audio_path.begin(), audio_path.end()));
    if (!waveform_task_status.ok()) {
        return waveform_task_status;
    }
    AudioDecodeOptions options;
    options.stream_index = -1;
    options.target_sample_rate = sample_rate;
    options.target_channels = 2;
    auto decoder = AudioDecoder::open(resolve_media_path(*session_, *media), options);
    if (!decoder.ok()) {
        return decoder.status();
    }
    const base::Status seek = decoder.value().seek_sample(source_start);
    if (!seek.ok()) {
        return seek;
    }
    AudioWaveformSnapshot snapshot;
    snapshot.clip_id = query.clip_id;
    snapshot.buckets = buckets;
    snapshot.min_peaks.assign(static_cast<std::size_t>(buckets), 0.0F);
    snapshot.max_peaks.assign(static_cast<std::size_t>(buckets), 0.0F);

    const double speed =
        (clip->speed.valid() && clip->speed.num > 0 && clip->speed.den > 0)
            ? static_cast<double>(clip->speed.num) / static_cast<double>(clip->speed.den)
            : 1.0;
    const std::int64_t expected_source_samples = std::max<std::int64_t>(
        1, static_cast<std::int64_t>(std::llround(static_cast<double>(timeline_samples) * speed)));
    const std::int64_t source_limit =
        source_start + std::min(source_duration, expected_source_samples);
    std::int64_t cursor = source_start;
    while (cursor < source_limit) {
        auto decoded = decoder.value().decode_next();
        if (!decoded.ok()) {
            return decoded.status();
        }
        if (!decoded.value().has_value()) {
            break;
        }
        const AudioPcmChunk& chunk = *decoded.value();
        if (chunk.channels <= 0 || chunk.samples.empty()) {
            continue;
        }
        const std::int64_t chunk_frames =
            static_cast<std::int64_t>(chunk.samples.size()) / chunk.channels;
        for (std::int64_t frame = 0; frame < chunk_frames; ++frame) {
            const std::int64_t absolute = chunk.start_sample + frame;
            if (absolute < source_start) {
                continue;
            }
            if (absolute >= source_limit) {
                cursor = source_limit;
                break;
            }
            float sum = 0.0F;
            for (int channel = 0; channel < chunk.channels; ++channel) {
                sum += chunk.samples[static_cast<std::size_t>(frame) *
                                         static_cast<std::size_t>(chunk.channels) +
                                     static_cast<std::size_t>(channel)];
            }
            const float value = std::clamp(sum / static_cast<float>(chunk.channels), -1.0F, 1.0F);
            const double timeline_progress = static_cast<double>(absolute - source_start) / speed;
            const int bucket = std::clamp(
                static_cast<int>(timeline_progress / static_cast<double>(timeline_samples) *
                                 static_cast<double>(buckets)),
                0, buckets - 1);
            snapshot.min_peaks[static_cast<std::size_t>(bucket)] =
                std::min(snapshot.min_peaks[static_cast<std::size_t>(bucket)], value);
            snapshot.max_peaks[static_cast<std::size_t>(bucket)] =
                std::max(snapshot.max_peaks[static_cast<std::size_t>(bucket)], value);
            cursor = absolute + 1;
        }
    }
    snapshot.available = true;
    return snapshot;
}

}  // namespace rookie::nle
