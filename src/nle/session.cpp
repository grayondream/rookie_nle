#include "nle/session.h"

#include <algorithm>
#include <utility>

#include "algorithm/compositor.h"
#include "algorithm/gpu/rhi_gpu_runtime.h"
#include "algorithm/sticker_renderer.h"
#include "media/audio_codec_backend.h"
#include "media/media_validation.h"
#include "media/video_codec_backend.h"
#include "nle/session_impl.h"
#include "ops/project_nodes.h"
#include "plugin/builtins.h"
#include "plugin/render_builtins.h"

namespace rookie::nle {
namespace {

bool node_type_available(const NodeRegistry& registry, const std::string& type_id) {
    if (type_id.empty()) {
        return true;
    }
    if (registry.descriptor(type_id).ok()) {
        return true;
    }
    const std::string alias = type_id.starts_with("rookie.effect.")
                                  ? builtin_render_effect_type_id(type_id)
                                  : (type_id.starts_with("rookie.transition.")
                                         ? builtin_render_transition_type_id(type_id)
                                         : std::string{});
    return !alias.empty() && registry.descriptor(alias).ok();
}

void collect_missing_plugin_types(const Timeline& timeline, const NodeRegistry& registry,
                                  PluginHost& plugin_host) {
    const auto note_missing = [&](const std::string& type_id) {
        if (node_type_available(registry, type_id)) {
            return;
        }
        PluginDiagnostic diagnostic;
        diagnostic.plugin_id = type_id;
        diagnostic.code = "not_found";
        diagnostic.message = "missing plugin node type: " + type_id;
        plugin_host.add_diagnostic(std::move(diagnostic));
    };
    for (const Track& track : timeline.tracks) {
        for (const Effect& effect : track.effects) {
            note_missing(effect.effective_type_id());
        }
        for (const Clip& clip : track.clips) {
            for (const Effect& effect : clip.effects) {
                note_missing(effect.effective_type_id());
            }
            for (const Transition& transition : clip.transitions) {
                note_missing(transition.type_id.empty() ? legacy_transition_type_id(transition.kind)
                                                        : transition.type_id);
            }
        }
    }
    for (const NodeGroup& group : timeline.node_groups) {
        if (group.asset_id.find('.') != std::string::npos) {
            note_missing(group.asset_id);
        }
        for (const GraphNode& node : group.nodes) {
            if (node.type.empty() || node.type == "effect" || node.type == "modifier" ||
                node.type == "group_input" || node.type == "group_output") {
                continue;
            }
            note_missing(node.type);
        }
    }
}

}  // namespace

EventHub::EventHub(std::shared_ptr<EventDispatcher> dispatcher)
    : dispatcher_(std::move(dispatcher)) {}

std::uint64_t EventHub::add_event_subscriber(EventFilter filter, EventHandler handler) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t id = next_subscriber_id_++;
    event_subscribers_.push_back(EventSubscriber{id, std::move(filter), std::move(handler)});
    return id;
}

std::uint64_t EventHub::add_job_subscriber(JobEventHandler handler) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t id = next_subscriber_id_++;
    job_subscribers_.push_back(JobSubscriber{id, std::move(handler)});
    return id;
}

void EventHub::remove_subscriber(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    event_subscribers_.erase(
        std::remove_if(event_subscribers_.begin(), event_subscribers_.end(),
                       [id](const EventSubscriber& item) { return item.id == id; }),
        event_subscribers_.end());
    job_subscribers_.erase(
        std::remove_if(job_subscribers_.begin(), job_subscribers_.end(),
                       [id](const JobSubscriber& item) { return item.id == id; }),
        job_subscribers_.end());
}

void EventHub::dispatch_event(const Event& event) {
    std::vector<EventHandler> handlers;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const EventSubscriber& subscriber : event_subscribers_) {
            if (subscriber.filter.accepts(event.kind)) {
                handlers.push_back(subscriber.handler);
            }
        }
    }
    for (const EventHandler& handler : handlers) {
        if (handler) {
            try {
                handler(event);
            } catch (...) {
            }
        }
    }
}

void EventHub::dispatch_job(const JobProgressEvent& event) {
    std::vector<JobEventHandler> handlers;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const JobSubscriber& subscriber : job_subscribers_) {
            if (subscriber.handler) {
                handlers.push_back(subscriber.handler);
            }
        }
    }
    for (const JobEventHandler& handler : handlers) {
        try {
            handler(event);
        } catch (...) {
        }
    }
}

void EventHub::emit_event(Event event) {
    if (dispatcher_) {
        auto self = shared_from_this();
        dispatcher_->post(
            [self, event = std::move(event)]() mutable { self->dispatch_event(event); });
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_events_.push_back(std::move(event));
}

void EventHub::emit_job(JobProgressEvent event) {
    if (dispatcher_) {
        auto self = shared_from_this();
        dispatcher_->post(
            [self, event = std::move(event)]() mutable { self->dispatch_job(event); });
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_jobs_.push_back(std::move(event));
}

void EventHub::post_ui(std::function<void()> task) {
    if (!task) {
        return;
    }
    if (dispatcher_) {
        dispatcher_->post(std::move(task));
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_ui_.push_back(std::move(task));
}

void EventHub::drain_ui_tasks() {
    std::vector<std::function<void()>> tasks;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        tasks.swap(pending_ui_);
    }
    for (std::function<void()>& task : tasks) {
        if (task) {
            try {
                task();
            } catch (...) {
            }
        }
    }
}

std::vector<Event> EventHub::poll_events() {
    drain_ui_tasks();
    std::vector<Event> events;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        events.swap(pending_events_);
    }
    for (const Event& event : events) {
        dispatch_event(event);
    }
    return events;
}

std::vector<JobProgressEvent> EventHub::poll_job_events() {
    drain_ui_tasks();
    std::vector<JobProgressEvent> jobs;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        jobs.swap(pending_jobs_);
    }
    for (const JobProgressEvent& job : jobs) {
        dispatch_job(job);
    }
    return jobs;
}

Subscription::Subscription() = default;

Subscription::Subscription(std::function<void()> cancel)
    : cancel_(std::move(cancel)), active_(std::make_shared<std::atomic<bool>>(true)) {}

Subscription::~Subscription() {
    cancel();
}

Subscription::Subscription(Subscription&& other) noexcept
    : cancel_(std::move(other.cancel_)), active_(std::move(other.active_)) {}

Subscription& Subscription::operator=(Subscription&& other) noexcept {
    if (this != &other) {
        cancel();
        cancel_ = std::move(other.cancel_);
        active_ = std::move(other.active_);
    }
    return *this;
}

void Subscription::cancel() {
    if (!active_ || !active_->exchange(false)) {
        return;
    }
    if (cancel_) {
        cancel_();
        cancel_ = {};
    }
}

bool Subscription::active() const {
    return active_ && active_->load();
}

std::shared_ptr<EventHub> event_hub_of(NleSessionImpl* session) {
    return session != nullptr ? session->events : nullptr;
}

const Timeline* NleSessionImpl::displayed_timeline() const {
    if (preview_active_ && preview_session_ != nullptr) {
        return &preview_session_->timeline();
    }
    return &edit_session.timeline();
}

TimelineVersion NleSessionImpl::displayed_version() const {
    return preview_active_ ? preview_base_version_ : edit_session.version();
}

void NleSessionImpl::publish_formal_snapshot() {
    if (registry) {
        registry->publish(edit_session.snapshot());
    }
}

void NleSessionImpl::publish_preview_snapshot() {
    if (!registry || !preview_active_ || preview_session_ == nullptr) {
        return;
    }
    Timeline preview = preview_session_->timeline();
    preview_registry_version_ = (1ULL << 63) | (++preview_registry_sequence_);
    preview.version = preview_registry_version_;
    registry->publish(std::make_shared<const Timeline>(std::move(preview)));
}

void NleSessionImpl::sync_settings_from_timeline() {
    const Timeline& timeline = edit_session.timeline();
    settings.name = timeline.project_name.empty() ? "Untitled" : timeline.project_name;
    settings.frame_rate = timeline.project_frame_rate;
    if (timeline.resolution.valid()) {
        settings.resolution = timeline.resolution;
    }
    if (timeline.audio_sample_rate > 0) {
        settings.audio_sample_rate = timeline.audio_sample_rate;
    }
}

std::vector<StoredMediaAsset> NleSessionImpl::media_assets_snapshot() const {
    std::vector<StoredMediaAsset> assets;
    {
        const std::lock_guard<std::mutex> lock(state_mutex);
        assets.reserve(media_library.size());
        for (const auto& [id, asset] : media_library) {
            (void)id;
            assets.push_back(asset);
        }
    }
    std::sort(assets.begin(), assets.end(),
              [](const StoredMediaAsset& lhs, const StoredMediaAsset& rhs) {
                  return lhs.display_name < rhs.display_name;
              });
    return assets;
}

std::vector<MediaAsset> NleSessionImpl::public_media_assets() const {
    std::vector<StoredMediaAsset> stored = media_assets_snapshot();
    std::vector<MediaAsset> assets;
    assets.reserve(stored.size());
    for (const StoredMediaAsset& asset : stored) {
        MediaAsset item;
        item.id = asset.id;
        item.path = asset.media.path;
        item.name = asset.display_name;
        item.type = asset.type;
        item.resolution = asset.media.resolution;
        item.frame_rate = asset.frame_rate;
        item.duration = asset.duration;
        item.sample_rate = asset.sample_rate;
        item.offline = asset.offline || asset.media.offline;
        item.proxy_mode = asset.proxy_mode;
        item.tags = asset.tags;
        item.ai_generated = asset.ai_generated;
        item.segments = asset.segments;
        item.semantic_index = asset.semantic_index;
        item.thumbnail_path = asset.thumbnail_path;
        assets.push_back(std::move(item));
    }
    return assets;
}

std::optional<MediaAsset> NleSessionImpl::public_media_asset(MediaId id) const {
    std::optional<StoredMediaAsset> stored;
    {
        const std::lock_guard<std::mutex> lock(state_mutex);
        const auto iterator = media_library.find(id);
        if (iterator != media_library.end()) {
            stored = iterator->second;
        }
    }
    if (!stored.has_value()) {
        return std::nullopt;
    }
    MediaAsset item;
    item.id = stored->id;
    item.path = stored->media.path;
    item.name = stored->display_name;
    item.type = stored->type;
    item.resolution = stored->media.resolution;
    item.frame_rate = stored->frame_rate;
    item.duration = stored->duration;
    item.sample_rate = stored->sample_rate;
    item.offline = stored->offline || stored->media.offline;
    item.proxy_mode = stored->proxy_mode;
    item.tags = stored->tags;
    item.ai_generated = stored->ai_generated;
    item.segments = stored->segments;
    item.semantic_index = stored->semantic_index;
    item.thumbnail_path = stored->thumbnail_path;
    return item;
}

base::Status NleSessionImpl::add_probed_asset(const MediaProbeResult& result, bool emit_event,
                                              TimelineVersion timeline_version) {
    if (!result.status.ok()) {
        return result.status;
    }
    {
        const std::lock_guard<std::mutex> lock(state_mutex);
        media_library[result.asset.id] = result.asset;
    }
    if (emit_event) {
        Event event;
        event.kind = EventKind::MediaLibraryChanged;
        event.timeline_version = timeline_version;
        event.affected = {result.asset.id};
        event.message = "media imported";
        events->emit_event(std::move(event));
    }
    return base::Status::success();
}

StoredProjectInfo NleSessionImpl::stored_project_info() const {
    StoredProjectInfo info;
    info.project_id = project_id;
    info.timeline_id = formal_timeline().id;
    info.name = settings.name;
    info.frame_rate = settings.frame_rate;
    info.resolution = settings.resolution;
    info.audio_sample_rate = settings.audio_sample_rate;
    return info;
}

base::Result<ProjectSnapshot> NleSessionImpl::project_snapshot() const {
    ProjectSnapshot snapshot;
    snapshot.id = project_id;
    snapshot.name = settings.name;
    snapshot.settings = settings;
    snapshot.dirty = dirty();
    snapshot.can_undo = edit_session.can_undo() || preview_active_;
    snapshot.can_redo = edit_session.can_redo();
    snapshot.undo_label = edit_session.undo_label();
    snapshot.redo_label = edit_session.redo_label();
    return snapshot;
}

OutputSpec NleSessionImpl::preview_output_spec() const {
    OutputSpec spec;
    spec.resolution = settings.resolution;
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = settings.frame_rate;
    spec.media = MediaType::Video;
    return spec;
}

std::filesystem::path NleSessionImpl::media_root() const {
    const std::filesystem::path project = current_project_path();
    if (!project.empty()) {
        return project.parent_path().empty() ? std::filesystem::path{"."} : project.parent_path();
    }
    std::error_code error;
    const auto cwd = std::filesystem::current_path(error);
    return error ? std::filesystem::path{"."} : cwd;
}

base::Status NleSessionImpl::validate_renderable(const Timeline& timeline, FrameRange range) const {
    if (!range.valid() || range.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render range is invalid or empty");
    }
    const std::filesystem::path root = media_root();
    bool has_active_video = false;
    for (const Track& track : timeline.tracks) {
        if (!track.enabled || track.kind != TrackKind::Video) {
            continue;
        }
        for (const Clip& clip : track.clips) {
            if (!clip.timeline_range.intersect(range).has_value()) {
                continue;
            }
            has_active_video = true;
            const MediaRef* media = clip.media_source();
            if (media == nullptr) {
                continue;
            }
            if (media->offline || clip.flags.offline) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "clip media is offline: {}", media->path);
            }
            if (!media->media_id.is_nil()) {
                const std::lock_guard<std::mutex> lock(state_mutex);
                const auto iterator = media_library.find(media->media_id);
                if (iterator != media_library.end() &&
                    (iterator->second.offline || iterator->second.media.offline)) {
                    return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                                "media asset is offline: {}", media->path);
                }
            }
            const std::filesystem::path resolved = resolve_project_path(media->path, root);
            std::error_code error;
            if (!std::filesystem::exists(resolved, error) || error) {
                return base::Status::errorf(base::ErrorCode::kNotFound, "media file is missing: {}",
                                            media->path);
            }
        }
    }
    if (!has_active_video) {
        return base::Status::error(base::ErrorCode::kNotFound, "no renderable video clip in range");
    }
    return base::Status::success();
}

SessionState NleSessionImpl::session_state() const {
    SessionState state;
    state.active_timeline = formal_timeline().id;
    state.timeline_version = edit_session.version();
    state.playhead = playhead_;
    state.selection = selection_;
    state.playing = playing_;
    state.playing_preview = playing_;
    return state;
}

Capabilities NleSessionImpl::capabilities() const {
    Capabilities result;
    if (has_video_decoder_backend(VideoCodecBackendKind::FFmpeg)) {
        result.video_decoders.push_back(
            CodecCapability{"video", VideoCodecBackendKind::FFmpeg, false});
        for (const std::string& device : available_video_hardware_decode_devices()) {
            result.video_decoders.push_back(
                CodecCapability{device, VideoCodecBackendKind::FFmpeg, true});
        }
    }
    if (has_video_encoder_backend(VideoCodecBackendKind::FFmpeg)) {
        result.video_encoders.push_back(
            CodecCapability{"mpeg4", VideoCodecBackendKind::FFmpeg, false});
    }
    result.audio_playback = has_audio_decoder_backend(AudioCodecBackendKind::FFmpeg);
    result.audio_export = false;
    result.gpu_preview = gpu_runtime_available() && has_compositor_backend() &&
                         has_transition_renderer_backend() && has_sticker_renderer_backend();
    result.ai_effects = false;
    return result;
}

base::Status NleSessionImpl::initialize(SessionOptions session_options) {
    options = std::move(session_options);
    events = std::make_shared<EventHub>(options.dispatcher);
    registry = std::make_shared<TimelineRegistry>();
    node_registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*node_registry);
    plugin_host = std::make_unique<PluginHost>(node_registry);
    (void)plugin_host->load_directories(options.plugin_dirs);

    std::filesystem::path project_file;
    std::shared_ptr<SqliteStore> loaded_store;
    std::optional<StoredProjectInfo> stored;
    Timeline timeline;
    std::string project_name = "Untitled";

    const bool has_path = !options.project_path.empty();
    if (has_path) {
        project_file = options.project_path;
        std::error_code error;
        const bool exists = std::filesystem::exists(project_file, error) && !error;
        if (!exists && !options.create_if_missing) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "project file does not exist: {}", project_file.string());
        }
        auto opened_store = SqliteStore::open(project_file);
        if (!opened_store.ok()) {
            return opened_store.status();
        }
        loaded_store = std::shared_ptr<SqliteStore>(std::move(opened_store).value());
        auto info = loaded_store->load_project_info();
        if (!info.ok()) {
            return info.status();
        }
        stored = info.value();
        project_name = project_file.stem().string();
    }

    if (stored.has_value()) {
        project_id = stored->project_id;
        project_name = stored->name;
        settings.name = stored->name;
        settings.frame_rate = stored->frame_rate;
        settings.resolution = stored->resolution;
        settings.audio_sample_rate = stored->audio_sample_rate;
        auto loaded_timeline = loaded_store->load_snapshot(stored->timeline_id);
        if (loaded_timeline.ok()) {
            timeline = *loaded_timeline.value();
        } else if (loaded_timeline.status().code() != base::ErrorCode::kNotFound) {
            return loaded_timeline.status();
        } else {
            timeline.id = stored->timeline_id;
            timeline.project_frame_rate = settings.frame_rate;
        }
        auto assets = loaded_store->load_media_assets();
        if (!assets.ok()) {
            return assets.status();
        }
        for (const StoredMediaAsset& asset : assets.value()) {
            media_library[asset.id] = asset;
        }
    } else {
        project_id = generate_uuid_v7();
        timeline.id = generate_uuid_v7();
        timeline.project_frame_rate = settings.frame_rate;
    }

    settings.name = project_name;
    if (timeline.project_frame_rate.valid() && timeline.project_frame_rate.num > 0) {
        settings.frame_rate = timeline.project_frame_rate;
    } else {
        timeline.project_frame_rate = settings.frame_rate;
    }
    if (!settings.resolution.valid()) {
        settings.resolution = {1920, 1080};
    }
    if (settings.audio_sample_rate <= 0) {
        settings.audio_sample_rate = 48000;
    }
    timeline.project_name = settings.name;
    timeline.project_frame_rate = settings.frame_rate;
    timeline.resolution = settings.resolution;
    timeline.audio_sample_rate = settings.audio_sample_rate;

    edit_session = EditSession(timeline);
    {
        const std::lock_guard<std::mutex> lock(state_mutex);
        project_path = project_file;
        store = loaded_store;
    }
    if (commit_history_.empty()) {
        const UUID128 initial_id = generate_uuid_v7();
        std::string full = initial_id.to_string();
        full.erase(std::remove(full.begin(), full.end(), '-'), full.end());
        CommitRecord initial;
        initial.full_hash = full;
        initial.hash = "0000001";
        initial.message = "初始版本";
        initial.time = "2026-01-01T00:00:00Z";
        initial.branch = current_branch_;
        initial.snapshot = edit_session.timeline();
        initial.changes.push_back(ChangeChip{"0 轨道", "track"});
        commit_history_.push_back(std::move(initial));
    }
    if (plugin_host != nullptr && node_registry != nullptr) {
        collect_missing_plugin_types(timeline, *node_registry, *plugin_host);
    }
    // Do not attach the SQLite store to EditSession: persistence is executed by operations.
    GraphBuilderOptions builder_options;
    builder_options.media_root = media_root();
    builder_options.registry = node_registry;
    scheduler = std::make_unique<RenderScheduler>(registry, builder_options,
                                                  RenderSchedulerConfig{}, &decoder_pool_);
    publish_formal_snapshot();
    revision_.store(0);
    saved_revision_.store(0);
    return base::Status::success();
}

NleSessionImpl::~NleSessionImpl() {
    if (scheduler) {
        scheduler.reset();
    }
}

struct NleSession::Impl : NleSessionImpl {};

NleSession::NleSession(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)),
      project_(impl_.get()),
      media_(impl_.get()),
      timeline_(impl_.get()),
      edit_(impl_.get()),
      playback_(impl_.get()),
      export_jobs_(impl_.get()),
      events_(impl_.get()) {}

NleSession::~NleSession() = default;

base::Result<std::unique_ptr<NleSession>> NleSession::open(SessionOptions options) {
    auto impl = std::make_shared<NleSession::Impl>();
    const base::Status status = impl->initialize(std::move(options));
    if (!status.ok()) {
        return status;
    }
    return std::unique_ptr<NleSession>(new NleSession(std::move(impl)));
}

ProjectService& NleSession::project() {
    return project_;
}

MediaService& NleSession::media() {
    return media_;
}

TimelineService& NleSession::timeline() {
    return timeline_;
}

EditService& NleSession::edit() {
    return edit_;
}

PlaybackService& NleSession::playback() {
    return playback_;
}

ExportService& NleSession::export_jobs() {
    return export_jobs_;
}

EventService& NleSession::events() {
    return events_;
}

SessionState NleSession::state() const {
    return impl_->session_state();
}

Capabilities NleSession::capabilities() const {
    return impl_->capabilities();
}

}  // namespace rookie::nle
