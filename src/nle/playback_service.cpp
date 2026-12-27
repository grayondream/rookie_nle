#include "nle/services.h"

#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "media/audio_codec_backend.h"
#include "nle/session_impl.h"
#include "ops/audio_playback_node.h"

namespace rookie::nle {
namespace {

struct PreviewHandleSlot {
    std::mutex mutex{};
    RenderHandle handle{};
};

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

std::vector<const Track*> audible_audio_tracks(const Timeline& timeline) {
    struct Candidate {
        const Track* track;
        const Track* parent;
    };
    std::vector<Candidate> candidates;
    for (const Track& track : timeline.tracks) {
        if (track.kind != TrackKind::Audio || !track.enabled) {
            continue;
        }
        const Track* parent = nullptr;
        if (track.parent_id.has_value()) {
            parent = timeline.find_track(*track.parent_id);
            if (parent == nullptr || parent->kind != TrackKind::Video ||
                !parent->enabled) {
                continue;
            }
        }
        candidates.push_back(Candidate{&track, parent});
    }
    bool any_audio_solo = false;
    for (const Candidate& candidate : candidates) {
        if (candidate.track->solo ||
            (candidate.parent != nullptr && candidate.parent->solo)) {
            any_audio_solo = true;
            break;
        }
    }
    std::vector<const Track*> audible;
    audible.reserve(candidates.size());
    for (const Candidate& candidate : candidates) {
        if (candidate.track->muted) {
            continue;
        }
        if (candidate.parent != nullptr && candidate.parent->muted) {
            continue;
        }
        const bool soloed = candidate.track->solo ||
                            (candidate.parent != nullptr && candidate.parent->solo);
        if (any_audio_solo && !soloed) {
            continue;
        }
        audible.push_back(candidate.track);
    }
    return audible;
}

bool has_audio_content(const Timeline& timeline, FrameRange range) {
    for (const Track* track : audible_audio_tracks(timeline)) {
        for (const Clip& clip : track->clips) {
            const MediaRef* media = clip.media_source();
            if (media == nullptr || media->offline || clip.flags.offline) {
                continue;
            }
            if (clip.timeline_range.intersect(range).has_value()) {
                return true;
            }
        }
    }
    return false;
}

void stop_audio(NleSessionImpl& session) {
    if (!session.audio_job_id_.is_nil()) {
        (void)session.scheduler->cancel_operation(session.audio_job_id_);
        session.audio_job_id_ = {};
    }
    if (session.audio_sink_) {
        session.audio_sink_->flush();
    }
    session.audio_node_id_ = {};
    session.playback_clock_.reset();
}

class SessionPreviewSink : public FrameSink {
public:
    SessionPreviewSink(std::weak_ptr<NleSessionImpl> session, std::uint64_t generation,
                       TimelineId timeline_id, TimelineVersion timeline_version,
                       OutputSpec spec)
        : session_(std::move(session)),
          generation_(generation),
          timeline_id_(timeline_id),
          timeline_version_(timeline_version),
          spec_(std::move(spec)) {}

    base::Status write(FrameNumber frame, const FrameData& data,
                       const OutputSpec& spec) override {
        (void)spec;
        const auto session = session_.lock();
        if (!session) {
            return base::Status::error(base::ErrorCode::kCancelled, "session closed");
        }
        PreviewFrame preview;
        preview.timeline_id = timeline_id_;
        preview.timeline_version = timeline_version_;
        preview.frame = frame;
        preview.frame_rate = spec_.frame_rate;
        preview.resolution = spec_.resolution;
        preview.pixel_format = spec_.pixel_format;
        preview.image = std::make_shared<const FrameData>(data);
        preview.sequence = session->preview_sequence_.fetch_add(1) + 1;
        const std::weak_ptr<NleSessionImpl> weak = session_;
        const std::uint64_t generation = generation_;
        session->events->post_ui([weak, generation, preview]() {
            const auto locked = weak.lock();
            if (!locked || locked->preview_generation_->load() != generation) {
                return;
            }
            locked->playhead_ = preview.frame;
            if (locked->preview_sink_) {
                try {
                    locked->preview_sink_->on_frame(preview);
                } catch (...) {
                }
            }
            Event event;
            event.kind = EventKind::PlayheadChanged;
            event.timeline_version = preview.timeline_version;
            event.affected = {preview.timeline_id};
            event.message = "playhead moved";
            locked->events->emit_event(std::move(event));
        });
        return base::Status::success();
    }

private:
    std::weak_ptr<NleSessionImpl> session_{};
    std::uint64_t generation_{0};
    TimelineId timeline_id_{};
    TimelineVersion timeline_version_{0};
    OutputSpec spec_{};
};

base::Result<RenderHandle> submit_preview_range(
    NleSessionImpl& session, FrameRange range, bool playback, std::uint64_t generation,
    std::shared_ptr<PlaybackClock> clock = {});

base::Result<RenderHandle> start_playback_range(NleSessionImpl& session, FrameRange range,
                                                std::uint64_t generation) {
    stop_audio(session);
    const Timeline* displayed = session.displayed_timeline();
    if (displayed == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "timeline has no renderable content");
    }
    const OutputSpec spec = session.preview_output_spec();
    std::shared_ptr<PlaybackClock> clock;
    if (session.audio_sink_ && has_audio_decoder_backend(AudioCodecBackendKind::FFmpeg) &&
        has_audio_content(*displayed, range)) {
        auto audio_clock = std::make_shared<AudioPlaybackClock>(
            spec.frame_rate, session.settings.audio_sample_rate, range.start);
        clock = audio_clock;
        auto graph = std::make_shared<OperationGraph>();
        const NodeId node_id =
            derive_uuid(session.project_id, "audio_playback", generation);
        auto node = std::make_shared<AudioPlaybackNode>(
            node_id, *displayed, session.media_root(), range, spec.frame_rate,
            session.settings.audio_sample_rate, session.audio_sink_, audio_clock,
            session.preview_generation_, generation);
        const base::Status added = graph->add_node(std::move(node));
        if (!added.ok()) {
            return added;
        }
        session.audio_node_id_ = node_id;
        const std::weak_ptr<NleSessionImpl> weak_session = session.shared_from_this();
        OperationJobOptions options;
        options.priority = 1;
        options.on_finished = [weak_session, generation](const base::Status& status) {
            if (status.ok() || status.code() == base::ErrorCode::kCancelled) {
                return;
            }
            const auto owner = weak_session.lock();
            if (!owner) {
                return;
            }
            owner->events->post_ui([weak_session, generation, status]() {
                const auto session_ptr = weak_session.lock();
                if (!session_ptr || session_ptr->preview_generation_->load() != generation) {
                    return;
                }
                if (session_ptr->preview_handle_.valid()) {
                    session_ptr->preview_handle_.cancel();
                }
                if (session_ptr->audio_sink_) {
                    session_ptr->audio_sink_->flush();
                }
                session_ptr->playback_clock_.reset();
                session_ptr->audio_job_id_ = {};
                session_ptr->audio_node_id_ = {};
                const bool was_playing = session_ptr->playing_;
                session_ptr->playing_ = false;
                if (was_playing) {
                    Event stopped;
                    stopped.kind = EventKind::PlaybackStateChanged;
                    stopped.timeline_version = session_ptr->edit_session.version();
                    stopped.message = "playback stopped: " + status.message();
                    session_ptr->events->emit_event(std::move(stopped));
                }
                Event error;
                error.kind = EventKind::Error;
                error.timeline_version = session_ptr->edit_session.version();
                error.message = "audio playback failed: " + status.message();
                session_ptr->events->emit_event(std::move(error));
            });
        };
        session.audio_job_id_ = session.scheduler->submit_operation(graph, std::move(options));
    } else {
        clock = std::make_shared<SystemPlaybackClock>(spec.frame_rate, range.start);
        session.playback_clock_ = clock;
    }
    auto handle = submit_preview_range(session, range, true, generation, std::move(clock));
    if (!handle.ok()) {
        stop_audio(session);
    }
    return handle;
}

base::Result<RenderHandle> submit_preview_range(NleSessionImpl& session, FrameRange range,
                                                bool playback, std::uint64_t generation,
                                                std::shared_ptr<PlaybackClock> clock) {
    if (!range.valid() || range.empty()) {
        return invalid("preview frame range is invalid or empty");
    }
    const Timeline* displayed = session.displayed_timeline();
    if (displayed == nullptr || displayed->duration() <= 0) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "timeline has no renderable content");
    }
    const base::Status renderable = session.validate_renderable(*displayed, range);
    if (!renderable.ok()) {
        return renderable;
    }
    const OutputSpec spec = session.preview_output_spec();
    if (!spec.valid()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "preview output spec is invalid");
    }
    const TimelineId timeline_id = displayed->id;
    const TimelineVersion version =
        session.preview_active_ ? session.preview_base_version_ : session.edit_session.version();
    const TimelineVersion render_version =
        session.preview_active_ ? session.preview_registry_version_
                                : session.edit_session.version();
    const std::weak_ptr<NleSessionImpl> weak_session = session.shared_from_this();
    std::shared_ptr<PlaybackClock> playback_clock = std::move(clock);
    if (playback && playback_clock == nullptr) {
        playback_clock = std::make_shared<SystemPlaybackClock>(spec.frame_rate, range.start);
    }
    if (playback) {
        session.playback_clock_ = playback_clock;
    }
    auto sink = std::make_shared<SessionPreviewSink>(weak_session, generation, timeline_id,
                                                     version, spec);
    RenderRequest request;
    request.timeline_version = render_version;
    request.range = range;
    request.output = spec;
    request.mode = RenderMode::Preview;
    request.sink = std::move(sink);
    request.media_root = session.media_root();
    request.request_generation = generation;
    const std::shared_ptr<PreviewHandleSlot> handle_slot = std::make_shared<PreviewHandleSlot>();
    request.on_progress = [weak_session, generation, playback, handle_slot,
                           version](const Progress& progress) {
        if (progress.state == ProgressState::Running ||
            progress.state == ProgressState::Queued ||
            progress.state == ProgressState::Paused) {
            return;
        }
        const auto owner = weak_session.lock();
        if (!owner) {
            return;
        }
        owner->events->post_ui([weak_session, generation, playback, progress, version,
                                handle_slot]() {
            const auto session_ptr = weak_session.lock();
            if (!session_ptr || session_ptr->preview_generation_->load() != generation) {
                return;
            }
            if (playback) {
                if (progress.state == ProgressState::Completed && session_ptr->loop_ &&
                    session_ptr->playing_) {
                    FrameNumber duration = session_ptr->displayed_timeline()->duration();
                    FrameRange range{0, duration};
                    if (session_ptr->playback_end_ > session_ptr->playback_start_) {
                        range = FrameRange{session_ptr->playback_start_,
                                           session_ptr->playback_end_ -
                                               session_ptr->playback_start_};
                    }
                    if (!range.valid() || range.empty()) {
                        return;
                    }
                    const std::uint64_t next_generation =
                        session_ptr->preview_generation_->fetch_add(1) + 1;
                    session_ptr->playhead_ = range.start;
                    auto next = start_playback_range(*session_ptr, range, next_generation);
                    if (next.ok()) {
                        session_ptr->preview_handle_ = next.value();
                    } else {
                        session_ptr->playing_ = false;
                        Event event;
                        event.kind = EventKind::PlaybackStateChanged;
                        event.timeline_version = version;
                        event.message = "playback stopped: " + next.status().message();
                        session_ptr->events->emit_event(std::move(event));
                    }
                    return;
                }
                const bool was_playing = session_ptr->playing_;
                session_ptr->playing_ = false;
                if (was_playing) {
                    Event event;
                    event.kind = EventKind::PlaybackStateChanged;
                    event.timeline_version = version;
                    event.message = progress.state == ProgressState::Completed
                                        ? "playback finished"
                                        : progress.message;
                    session_ptr->events->emit_event(std::move(event));
                }
            }
            if (progress.state == ProgressState::Failed) {
                Event event;
                event.kind = EventKind::Error;
                event.timeline_version = version;
                event.message = "preview render failed: " + progress.message;
                session_ptr->events->emit_event(std::move(event));
            } else if (progress.state == ProgressState::Completed) {
                std::optional<RenderReport> report;
                {
                    const std::lock_guard<std::mutex> lock(handle_slot->mutex);
                    if (handle_slot->handle.valid()) {
                        report = handle_slot->handle.report();
                    }
                }
                if (report.has_value() && !report->errors.empty()) {
                    Event event;
                    event.kind = EventKind::Error;
                    event.timeline_version = version;
                    event.message = "preview render error: " + report->errors.front().message;
                    session_ptr->events->emit_event(std::move(event));
                }
            }
        });
    };
    RenderHandle handle =
        playback ? session.scheduler->start_preview(
                       request, PlaybackContext{playback_clock.get(),
                                                session.settings.audio_sample_rate})
                 : session.scheduler->submit(request);
    {
        const std::lock_guard<std::mutex> lock(handle_slot->mutex);
        handle_slot->handle = handle;
    }
    return handle;
}

}  // namespace

void refresh_preview_frame(NleSessionImpl& session) {
    if (!session.preview_sink_ && !session.preview_handle_.valid()) {
        return;
    }
    const Timeline* displayed = session.displayed_timeline();
    if (displayed == nullptr || displayed->duration() <= 0) {
        return;
    }
    const std::uint64_t generation = session.preview_generation_->fetch_add(1) + 1;
    if (session.preview_handle_.valid()) {
        session.preview_handle_.cancel();
    }
    stop_audio(session);
    auto handle = submit_preview_range(session, FrameRange{session.playhead_, 1}, false,
                                       generation);
    if (handle.ok()) {
        session.preview_handle_ = handle.value();
    }
}

PlaybackService::~PlaybackService() = default;

base::Status PlaybackService::play() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->playing_) {
        return base::Status::success();
    }
    const FrameNumber duration = session_->displayed_timeline()->duration();
    if (duration <= 0) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "timeline has no renderable content");
    }
    FrameRange range{0, duration};
    if (session_->playback_end_ > session_->playback_start_) {
        range = FrameRange{session_->playback_start_,
                           session_->playback_end_ - session_->playback_start_};
    }
    if (session_->playhead_ < range.start || session_->playhead_ >= range.end()) {
        session_->playhead_ = range.start;
    }
    if (session_->playhead_ > range.start) {
        range = FrameRange{session_->playhead_, range.end() - session_->playhead_};
    }
    const base::Status renderable =
        session_->validate_renderable(*session_->displayed_timeline(), range);
    if (!renderable.ok()) {
        return renderable;
    }
    const std::uint64_t generation = session_->preview_generation_->fetch_add(1) + 1;
    if (session_->preview_handle_.valid()) {
        session_->preview_handle_.cancel();
    }
    auto handle = start_playback_range(*session_, range, generation);
    if (!handle.ok()) {
        return handle.status();
    }
    session_->preview_handle_ = handle.value();
    session_->playing_ = true;
    Event event;
    event.kind = EventKind::PlaybackStateChanged;
    event.timeline_version = session_->edit_session.version();
    event.message = "playing";
    session_->events->emit_event(std::move(event));
    return base::Status::success();
}

base::Status PlaybackService::pause() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    session_->preview_generation_->fetch_add(1);
    if (session_->preview_handle_.valid()) {
        session_->preview_handle_.cancel();
    }
    stop_audio(*session_);
    const bool was_playing = session_->playing_;
    session_->playing_ = false;
    if (was_playing) {
        Event event;
        event.kind = EventKind::PlaybackStateChanged;
        event.timeline_version = session_->edit_session.version();
        event.message = "paused";
        session_->events->emit_event(std::move(event));
    }
    return base::Status::success();
}

base::Result<PlaybackSnapshot> PlaybackService::state() const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    PlaybackSnapshot snapshot;
    snapshot.playing = session_->playing_;
    snapshot.current_frame = session_->playhead_;
    if (session_->playback_end_ > session_->playback_start_) {
        snapshot.playback_range = FrameRange{session_->playback_start_,
                                             session_->playback_end_ -
                                                 session_->playback_start_};
    } else {
        snapshot.playback_range =
            FrameRange{0, session_->displayed_timeline()->duration()};
    }
    snapshot.loop = session_->loop_;
    return snapshot;
}

base::Status PlaybackService::seek(FrameNumber frame) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (frame < 0) {
        return invalid("seek frame cannot be negative");
    }
    const base::Status renderable =
        session_->validate_renderable(*session_->displayed_timeline(), FrameRange{frame, 1});
    if (!renderable.ok()) {
        return renderable;
    }
    const std::uint64_t generation = session_->preview_generation_->fetch_add(1) + 1;
    if (session_->preview_handle_.valid()) {
        session_->preview_handle_.cancel();
    }
    stop_audio(*session_);
    const bool was_playing = session_->playing_;
    session_->playing_ = false;
    session_->playhead_ = frame;
    Event playhead_event;
    playhead_event.kind = EventKind::PlayheadChanged;
    playhead_event.timeline_version = session_->displayed_version();
    playhead_event.affected = {session_->displayed_timeline()->id};
    playhead_event.message = "playhead seek";
    session_->events->emit_event(std::move(playhead_event));
    if (was_playing) {
        Event event;
        event.kind = EventKind::PlaybackStateChanged;
        event.timeline_version = session_->edit_session.version();
        event.message = "paused";
        session_->events->emit_event(std::move(event));
    }
    auto handle = submit_preview_range(*session_, FrameRange{frame, 1}, false, generation);
    if (!handle.ok()) {
        return handle.status();
    }
    session_->preview_handle_ = handle.value();
    return base::Status::success();
}

base::Status PlaybackService::step(std::int64_t delta_frames) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const FrameNumber target = session_->playhead_ + delta_frames;
    if (target < 0) {
        return invalid("step target frame cannot be negative");
    }
    return seek(target);
}

base::Status PlaybackService::set_playback_range(FrameRange range, bool loop) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!range.valid() || range.empty()) {
        return invalid("playback range is invalid or empty");
    }
    session_->playback_start_ = range.start;
    session_->playback_end_ = range.end();
    session_->loop_ = loop;
    return base::Status::success();
}

base::Status PlaybackService::set_preview_sink(std::shared_ptr<PreviewSink> sink) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    session_->preview_sink_ = std::move(sink);
    return base::Status::success();
}

base::Status PlaybackService::set_audio_sink(std::shared_ptr<AudioSink> sink) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    session_->audio_sink_ = std::move(sink);
    return base::Status::success();
}

}  // namespace rookie::nle
