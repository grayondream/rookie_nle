#include "demo/demo_controller.h"

#include <algorithm>
#include <mutex>
#include <utility>

namespace rookie::nle::demo {
namespace {

class ControllerPreviewSink final : public PreviewSink {
public:
    struct State {
        mutable std::mutex mutex{};
        std::optional<PreviewFrame> latest{};
    };

    explicit ControllerPreviewSink(std::shared_ptr<State> state) : state_(std::move(state)) {}

    void on_frame(const PreviewFrame& frame) override {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        state_->latest = frame;
    }

private:
    std::shared_ptr<State> state_;
};

base::Status not_ready() {
    return base::Status::error(base::ErrorCode::kInvalidArgument,
                               "demo media is not ready yet");
}

}  // namespace

struct DemoController::Impl {
    std::unique_ptr<NleSession> session{};
    std::filesystem::path media_path{};
    std::shared_ptr<ControllerPreviewSink::State> preview_state{
        std::make_shared<ControllerPreviewSink::State>()};
    std::shared_ptr<PreviewSink> preview_sink{};
    std::string media_name{};
    std::string status{"Importing media..."};
    std::string error{};
    bool ready{false};
    bool failed{false};
    bool build_attempted{false};
    bool loop{false};
    FrameNumber duration{0};
    Rational frame_rate{30, 1};
    Resolution resolution{};
    std::optional<PipelineSnapshot> pipeline_snapshot{};
    TimelineVersion pipeline_version{0};
    FrameNumber pipeline_frame{-1};
    bool pipeline_playing{false};
    bool pipeline_valid{false};

    void refresh_pipeline() {
        if (!ready || !session) {
            return;
        }
        const SessionState state = session->state();
        if (pipeline_valid && pipeline_version == state.timeline_version &&
            pipeline_frame == state.playhead && pipeline_playing == state.playing) {
            return;
        }
        auto snapshot = session->timeline().pipeline(state.playhead);
        if (!snapshot.ok()) {
            pipeline_snapshot.reset();
            pipeline_valid = false;
            return;
        }
        pipeline_snapshot = std::move(snapshot).value();
        pipeline_version = state.timeline_version;
        pipeline_frame = state.playhead;
        pipeline_playing = state.playing;
        pipeline_valid = true;
    }

    void fail(std::string message) {
        error = std::move(message);
        status = "Error";
        failed = true;
    }

    void try_build() {
        auto assets = session->media().assets();
        if (!assets.ok()) {
            fail(assets.status().message());
            return;
        }
        if (assets.value().empty()) {
            status = "Importing media...";
            return;
        }
        build_attempted = true;

        const MediaAsset* selected = nullptr;
        for (const MediaAsset& asset : assets.value()) {
            if (!asset.offline && asset.duration > 0 && asset.resolution.valid()) {
                selected = &asset;
                break;
            }
        }
        if (selected == nullptr) {
            fail("media has no usable video stream");
            return;
        }
        const MediaAsset asset = *selected;

        auto current_settings = session->project().settings();
        if (!current_settings.ok()) {
            fail(current_settings.status().message());
            return;
        }
        ProjectSettings settings = current_settings.value();
        settings.name = asset.name.empty() ? media_name : asset.name;
        settings.resolution = asset.resolution;
        if (asset.frame_rate.valid() && asset.frame_rate.num > 0) {
            settings.frame_rate = asset.frame_rate;
        }
        auto configured = session->project().set_settings(settings);
        if (!configured.ok()) {
            fail(configured.status().message());
            return;
        }

        auto track = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
        if (!track.ok()) {
            fail(track.status().message());
            return;
        }
        if (track.value().affected.empty()) {
            fail("track command returned no affected track");
            return;
        }

        InsertClipCommand insert;
        insert.track = track.value().affected.front();
        insert.media = asset.id;
        insert.timeline_range = FrameRange{0, asset.duration};
        insert.source_range = FrameRange{0, asset.duration};
        insert.name = asset.name;
        auto inserted = session->edit().submit(insert);
        if (!inserted.ok()) {
            fail(inserted.status().message());
            return;
        }

        if (asset.sample_rate > 0) {
            auto audio_track =
                session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "A1"});
            if (!audio_track.ok()) {
                fail(audio_track.status().message());
                return;
            }
            if (audio_track.value().affected.empty()) {
                fail("audio track command returned no affected track");
                return;
            }
            InsertClipCommand audio_insert;
            audio_insert.track = audio_track.value().affected.front();
            audio_insert.media = asset.id;
            audio_insert.timeline_range = FrameRange{0, asset.duration};
            audio_insert.source_range = FrameRange{0, asset.duration};
            audio_insert.name = asset.name + " Audio";
            auto audio_inserted = session->edit().submit(audio_insert);
            if (!audio_inserted.ok()) {
                fail(audio_inserted.status().message());
                return;
            }
        }

        auto snapshot = session->timeline().snapshot();
        if (!snapshot.ok()) {
            fail(snapshot.status().message());
            return;
        }
        duration = snapshot.value().duration > 0 ? snapshot.value().duration : asset.duration;
        frame_rate = settings.frame_rate;
        resolution = asset.resolution;

        auto range = session->playback().set_playback_range(FrameRange{0, duration}, loop);
        if (!range.ok()) {
            fail(range.message());
            return;
        }
        auto seek_status = session->playback().seek(0);
        if (!seek_status.ok()) {
            fail(seek_status.message());
            return;
        }
        ready = true;
        status = "Ready";
    }
};

DemoController::DemoController(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
DemoController::~DemoController() = default;

base::Result<std::unique_ptr<DemoController>> DemoController::create(
    std::filesystem::path media_path, std::shared_ptr<AudioSink> audio_sink) {
    if (media_path.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "demo media path is empty");
    }
    std::error_code file_error;
    if (!std::filesystem::exists(media_path, file_error) || file_error) {
        return base::Status::errorf(base::ErrorCode::kNotFound,
                                    "demo media file does not exist: {}",
                                    media_path.string());
    }
    if (!std::filesystem::is_regular_file(media_path, file_error) || file_error) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "demo media path is not a file: {}",
                                    media_path.string());
    }

    auto opened = NleSession::open(SessionOptions{});
    if (!opened.ok()) {
        return opened.status();
    }

    auto impl = std::make_unique<Impl>();
    impl->media_path = std::move(media_path);
    impl->media_name = impl->media_path.stem().string();
    impl->session = std::move(opened).value();
    if (audio_sink) {
        const base::Status audio_status =
            impl->session->playback().set_audio_sink(std::move(audio_sink));
        if (!audio_status.ok()) {
            return audio_status;
        }
    }
    impl->preview_sink = std::make_shared<ControllerPreviewSink>(impl->preview_state);
    const base::Status sink_status =
        impl->session->playback().set_preview_sink(impl->preview_sink);
    if (!sink_status.ok()) {
        return sink_status;
    }
    const base::Status import_status =
        impl->session->media().import_media({impl->media_path});
    if (!import_status.ok()) {
        return import_status;
    }
    return std::unique_ptr<DemoController>(
        new DemoController(std::move(impl)));
}

void DemoController::poll() {
    if (!impl_ || !impl_->session) {
        return;
    }
    const std::vector<Event> events = impl_->session->events().poll_events();
    for (const Event& event : events) {
        if (event.kind == EventKind::Error) {
            impl_->fail(event.message);
        } else if (event.kind == EventKind::MediaImportProgress && !impl_->ready) {
            if (!event.message.empty()) {
                impl_->status = event.message;
            }
        } else if (event.kind == EventKind::PlaybackStateChanged && impl_->ready) {
            if (!event.message.empty()) {
                impl_->status = event.message;
            }
        }
    }
    impl_->session->events().poll_job_events();
    if (!impl_->ready && !impl_->failed && !impl_->build_attempted) {
        impl_->try_build();
    }
    impl_->refresh_pipeline();
}

bool DemoController::loading() const noexcept {
    return impl_ && !impl_->ready && !impl_->failed;
}
bool DemoController::ready() const noexcept {
    return impl_ && impl_->ready;
}
bool DemoController::failed() const noexcept {
    return impl_ && impl_->failed;
}
const std::string& DemoController::status() const noexcept {
    static const std::string empty{};
    return impl_ ? impl_->status : empty;
}
const std::string& DemoController::error() const noexcept {
    static const std::string empty{};
    return impl_ ? impl_->error : empty;
}

std::optional<PreviewFrame> DemoController::latest_frame() const {
    if (!impl_) {
        return std::nullopt;
    }
    const std::lock_guard<std::mutex> lock(impl_->preview_state->mutex);
    return impl_->preview_state->latest;
}

FrameNumber DemoController::current_frame() const noexcept {
    return impl_ && impl_->session ? impl_->session->state().playhead : 0;
}
FrameNumber DemoController::duration() const noexcept {
    return impl_ ? impl_->duration : 0;
}
Rational DemoController::frame_rate() const noexcept {
    return impl_ ? impl_->frame_rate : Rational{30, 1};
}
Resolution DemoController::resolution() const noexcept {
    return impl_ ? impl_->resolution : Resolution{};
}
bool DemoController::playing() const noexcept {
    return impl_ && impl_->session && impl_->session->state().playing;
}
bool DemoController::loop() const noexcept {
    return impl_ ? impl_->loop : false;
}
std::optional<PipelineSnapshot> DemoController::pipeline_snapshot() const {
    return impl_ ? impl_->pipeline_snapshot : std::nullopt;
}

base::Status DemoController::toggle_playback() {
    return playing() ? pause() : play();
}

base::Status DemoController::play() {
    if (!impl_ || !impl_->session || !impl_->ready) {
        return not_ready();
    }
    return impl_->session->playback().play();
}

base::Status DemoController::pause() {
    if (!impl_ || !impl_->session || !impl_->ready) {
        return not_ready();
    }
    return impl_->session->playback().pause();
}

base::Status DemoController::seek(FrameNumber frame) {
    if (!impl_ || !impl_->session || !impl_->ready) {
        return not_ready();
    }
    const FrameNumber last_frame = std::max<FrameNumber>(0, impl_->duration - 1);
    frame = std::clamp<FrameNumber>(frame, 0, last_frame);
    return impl_->session->playback().seek(frame);
}

base::Status DemoController::step(std::int64_t delta_frames) {
    if (!impl_ || !impl_->session || !impl_->ready) {
        return not_ready();
    }
    return seek(current_frame() + delta_frames);
}

base::Status DemoController::set_loop(bool loop) {
    if (!impl_ || !impl_->session || !impl_->ready) {
        return not_ready();
    }
    const base::Status status =
        impl_->session->playback().set_playback_range(FrameRange{0, impl_->duration}, loop);
    if (status.ok()) {
        impl_->loop = loop;
    }
    return status;
}

}  // namespace rookie::nle::demo
