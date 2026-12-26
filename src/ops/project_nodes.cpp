#include "ops/project_nodes.h"

#include <algorithm>
#include <cctype>
#include <utility>

#include "media/audio_decoder.h"
#include "media/video_decoder.h"

namespace rookie::nle {
namespace {

bool has_audio_extension(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    for (char& character : extension) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    static const std::vector<std::string> audio = {
        ".wav", ".mp3", ".aac", ".m4a", ".flac", ".ogg", ".aiff",
    };
    return std::find(audio.begin(), audio.end(), extension) != audio.end();
}

}  // namespace

ProjectPersistNode::ProjectPersistNode(NodeId id, std::shared_ptr<SqliteStore> store,
                                       Timeline timeline, StoredProjectInfo info,
                                       std::vector<StoredMediaAsset> assets)
    : OperationNode(id),
      store_(std::move(store)),
      timeline_(std::move(timeline)),
      info_(std::move(info)),
      assets_(std::move(assets)) {}

base::Status ProjectPersistNode::execute(OperationContext& context) {
    if (context.cancelled()) {
        return base::Status::error(base::ErrorCode::kCancelled, "project save cancelled");
    }
    if (store_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project has no storage target");
    }
    context.report(ProgressState::Running, 0, 1, "saving project");
    const base::Status status = store_->save_project_bundle(info_, assets_, timeline_);
    if (!status.ok()) {
        return status;
    }
    context.report(ProgressState::Completed, 1, 1, "project saved");
    return base::Status::success();
}

MediaProbeNode::MediaProbeNode(NodeId id, UUID128 media_id, std::filesystem::path path,
                               std::filesystem::path project_dir,
                               std::shared_ptr<MediaProbeResult> result)
    : OperationNode(id),
      media_id_(media_id),
      path_(std::move(path)),
      project_dir_(std::move(project_dir)),
      result_(std::move(result)) {}

base::Status MediaProbeNode::execute(OperationContext& context) {
    if (result_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal, "media probe result is missing");
    }
    result_->attempted = true;
    if (context.cancelled()) {
        result_->status = base::Status::error(base::ErrorCode::kCancelled,
                                               "media import cancelled");
        return result_->status;
    }
    context.report(ProgressState::Running, 0, 2, "probing media");
    auto media = make_media_ref(path_, project_dir_, 0, Resolution{}, PixelFormat::Unknown, 0);
    if (!media.ok()) {
        result_->status = media.status();
        return result_->status;
    }
    VideoDecodeOptions options;
    options.target_format = PixelFormat::RGBA8Unorm;
    auto opened = VideoDecoder::open(path_, options);
    if (!opened.ok()) {
        AudioDecodeOptions audio_options;
        auto audio = AudioDecoder::open(path_, audio_options);
        if (!audio.ok()) {
            result_->status = has_audio_extension(path_) ? audio.status() : opened.status();
            return result_->status;
        }
        const AudioStreamInfo& audio_info = audio.value().info();
        auto audio_media = make_media_ref(path_, project_dir_, audio_info.stream_index,
                                          Resolution{}, PixelFormat::Unknown,
                                          audio_info.sample_rate);
        if (!audio_media.ok()) {
            result_->status = audio_media.status();
            return result_->status;
        }
        StoredMediaAsset asset;
        asset.id = media_id_;
        asset.media = audio_media.value();
        asset.media.media_id = media_id_;
        asset.media.sample_rate = audio_info.sample_rate;
        asset.display_name = path_.stem().string();
        asset.type = MediaType::Audio;
        asset.frame_rate = Rational{30, 1};
        if (audio_info.duration_ms > 0) {
            asset.duration = static_cast<FrameNumber>(
                (audio_info.duration_ms * asset.frame_rate.num) /
                (1000 * asset.frame_rate.den));
        }
        if (asset.duration <= 0) {
            asset.duration = 1;
        }
        asset.sample_rate = audio_info.sample_rate;
        asset.offline = false;
        asset.proxy_mode = ProxyMode::Original;
        result_->asset = std::move(asset);
        result_->status = base::Status::success();
        context.report(ProgressState::Completed, 2, 2, "media probed");
        return base::Status::success();
    }
    const VideoStreamInfo& info = opened.value().info();
    if (!info.resolution.valid()) {
        result_->status = base::Status::error(base::ErrorCode::kInvalidArgument,
                                               "media has no valid video resolution");
        return result_->status;
    }
    int audio_sample_rate = 0;
    {
        AudioDecodeOptions audio_options;
        auto audio = AudioDecoder::open(path_, audio_options);
        if (audio.ok()) {
            audio_sample_rate = audio.value().info().sample_rate;
        }
    }
    StoredMediaAsset asset;
    asset.id = media_id_;
    asset.media = media.value();
    asset.media.media_id = media_id_;
    asset.media.resolution = info.resolution;
    asset.media.pixel_format = info.output_format;
    asset.media.sample_rate = audio_sample_rate;
    asset.display_name = path_.stem().string();
    asset.type = MediaType::Video;
    asset.frame_rate = info.frame_rate.valid() && info.frame_rate.num > 0
                           ? info.frame_rate
                           : Rational{30, 1};
    asset.duration = info.frame_count;
    if (asset.duration <= 0 && info.duration_ms > 0) {
        asset.duration = static_cast<FrameNumber>(
            (static_cast<std::int64_t>(info.duration_ms) * info.frame_rate.num) /
            (1000 * info.frame_rate.den));
    }
    asset.sample_rate = audio_sample_rate;
    asset.offline = false;
    asset.proxy_mode = ProxyMode::Original;
    result_->asset = std::move(asset);
    result_->status = base::Status::success();
    context.report(ProgressState::Completed, 2, 2, "media probed");
    return base::Status::success();
}

}  // namespace rookie::nle
