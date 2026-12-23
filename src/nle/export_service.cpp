#include "nle/services.h"

#include <algorithm>
#include <string>
#include <utility>

#include "media/video_codec_backend.h"
#include "nle/session_impl.h"

namespace rookie::nle {
namespace {

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

bool terminal_state(ProgressState state) {
    return state == ProgressState::Completed || state == ProgressState::Cancelled ||
           state == ProgressState::Failed;
}

}  // namespace

ExportService::~ExportService() = default;

std::vector<ExportFormatDescriptor> ExportService::formats() const {
    std::vector<ExportFormatDescriptor> result;
    if (!has_video_encoder_backend(VideoCodecBackendKind::FFmpeg)) {
        return result;
    }
    ExportFormatDescriptor descriptor;
    descriptor.container = "mp4";
    descriptor.display_name = "MPEG-4";
    descriptor.video_codecs = {"mpeg4"};
    descriptor.audio_codecs = {};
    descriptor.hardware_accelerated = false;
    result.push_back(std::move(descriptor));
    return result;
}

base::Result<JobId> ExportService::submit(const ExportRequest& request) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!request.range.valid() || request.range.empty()) {
        return invalid("export range is invalid or empty");
    }
    if (request.output_path.empty()) {
        return invalid("export output path is empty");
    }
    if (!request.output.valid()) {
        return invalid("export output spec is invalid");
    }
    const base::Status renderable =
        session_->validate_renderable(session_->formal_timeline(), request.range);
    if (!renderable.ok()) {
        return renderable;
    }
    const std::string container = request.container.empty() ? "mp4" : request.container;
    if (container != "mp4") {
        return base::Status::errorf(base::ErrorCode::kNotSupported,
                                    "export container '{}' is not supported", container);
    }
    const std::string codec = request.video_codec.empty() ? "mpeg4" : request.video_codec;
    if (codec != "mpeg4") {
        return base::Status::errorf(base::ErrorCode::kNotSupported,
                                    "export video codec '{}' is not supported", codec);
    }
    if (!request.audio_codec.empty() && request.audio_codec != "none") {
        return base::Status::errorf(base::ErrorCode::kNotSupported,
                                    "export audio codec '{}' is not supported",
                                    request.audio_codec);
    }

    const JobId job_id = generate_uuid_v7();
    JobSnapshot initial;
    initial.id = job_id;
    initial.state = ProgressState::Queued;
    initial.completed = 0;
    initial.total = request.range.duration;
    initial.message = "queued";
    initial.output_path = request.output_path;
    {
        const std::lock_guard<std::mutex> lock(session_->jobs_mutex_);
        session_->export_jobs_[job_id] = initial;
    }

    RenderRequest render_request;
    render_request.timeline_version = session_->edit_session.version();
    render_request.range = request.range;
    render_request.output = request.output;
    render_request.mode = RenderMode::Export;
    render_request.strict_mode = true;
    render_request.media_root = session_->media_root();
    render_request.encode_output_path = request.output_path;
    render_request.encode_options.resolution = request.output.resolution;
    render_request.encode_options.frame_rate = request.output.frame_rate;
    render_request.encode_options.input_format = request.output.pixel_format;
    render_request.encode_options.codec = codec;
    render_request.encode_options.bitrate =
        static_cast<std::int64_t>(request.video_bitrate.value_or(2'000'000));

    const FrameNumber range_start = request.range.start;
    const FrameNumber range_total = request.range.duration;
    const TimelineVersion timeline_version = session_->edit_session.version();
    render_request.on_progress = [session = session_, job_id, range_start, range_total,
                                  output_path = request.output_path,
                                  timeline_version](const Progress& progress) {
        JobSnapshot snapshot;
        {
            const std::lock_guard<std::mutex> lock(session->jobs_mutex_);
            auto iterator = session->export_jobs_.find(job_id);
            if (iterator == session->export_jobs_.end()) {
                snapshot.id = job_id;
            } else {
                snapshot = iterator->second;
            }
            snapshot.state = progress.state;
            if (progress.state == ProgressState::Completed) {
                snapshot.completed = range_total;
            } else {
                const FrameNumber completed =
                    progress.frame >= range_start ? progress.frame - range_start + 1 : 0;
                snapshot.completed = std::clamp<FrameNumber>(completed, 0, range_total);
            }
            snapshot.total = range_total;
            snapshot.message = progress.message;
            snapshot.output_path = output_path;
            session->export_jobs_[job_id] = snapshot;
        }
        JobProgressEvent job_event;
        job_event.job_id = job_id;
        job_event.kind = JobKind::Export;
        job_event.state = snapshot.state;
        job_event.frame = snapshot.completed;
        job_event.total = snapshot.total;
        job_event.message = snapshot.message;
        session->events->emit_job(std::move(job_event));
        const bool final = terminal_state(progress.state);
        if (!final) {
            Event progress_event;
            progress_event.kind = EventKind::ExportProgress;
            progress_event.timeline_version = timeline_version;
            progress_event.affected = {job_id};
            progress_event.message = snapshot.message;
            session->events->emit_event(std::move(progress_event));
            return;
        }
        Event event;
        event.kind = EventKind::ExportFinished;
        event.timeline_version = timeline_version;
        event.affected = {job_id};
        event.message = snapshot.message;
        session->events->emit_event(std::move(event));
        if (snapshot.state == ProgressState::Failed) {
            Event error;
            error.kind = EventKind::Error;
            error.timeline_version = timeline_version;
            error.affected = {job_id};
            error.message = snapshot.message;
            session->events->emit_event(std::move(error));
        }
    };

    RenderHandle handle = session_->scheduler->submit(render_request);
    {
        const std::lock_guard<std::mutex> lock(session_->jobs_mutex_);
        session_->export_handles_[job_id] = handle;
    }
    return job_id;
}

base::Status ExportService::cancel(JobId id) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    RenderHandle handle;
    JobSnapshot snapshot;
    bool found = false;
    {
        const std::lock_guard<std::mutex> lock(session_->jobs_mutex_);
        const auto iterator = session_->export_handles_.find(id);
        if (iterator != session_->export_handles_.end()) {
            handle = iterator->second;
        }
        const auto job_iterator = session_->export_jobs_.find(id);
        if (job_iterator != session_->export_jobs_.end()) {
            snapshot = job_iterator->second;
            found = true;
        }
    }
    if (!found) {
        return base::Status::error(base::ErrorCode::kNotFound, "export job not found");
    }
    if (terminal_state(snapshot.state)) {
        return invalid("export job is already finished");
    }
    if (!handle.valid()) {
        return invalid("export job handle is unavailable");
    }
    handle.cancel();
    return base::Status::success();
}

base::Result<JobSnapshot> ExportService::job(JobId id) const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const std::lock_guard<std::mutex> lock(session_->jobs_mutex_);
    const auto iterator = session_->export_jobs_.find(id);
    if (iterator == session_->export_jobs_.end()) {
        return base::Status::error(base::ErrorCode::kNotFound, "export job not found");
    }
    return iterator->second;
}

}  // namespace rookie::nle
