#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string_view>
#include <memory>
#include <vector>

#include "nle/commands.h"
#include "nle/types.h"

namespace rookie::nle {

struct NleSessionImpl;

class Subscription {
public:
    Subscription();
    ~Subscription();
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    Subscription(Subscription&&) noexcept;
    Subscription& operator=(Subscription&&) noexcept;

    void cancel();
    [[nodiscard]] bool active() const;

private:
    explicit Subscription(std::function<void()> cancel);
    std::function<void()> cancel_{};
    std::shared_ptr<std::atomic<bool>> active_{};
    friend class EventService;
};

class ProjectService {
public:
    ~ProjectService();
    ProjectService(const ProjectService&) = delete;
    ProjectService& operator=(const ProjectService&) = delete;

    base::Result<JobId> save();
    base::Result<JobId> save_as(const std::filesystem::path& path);
    base::Status close();
    base::Result<ProjectSnapshot> snapshot() const;
    base::Result<ProjectSettings> settings() const;
    base::Result<CommandResult> set_settings(ProjectSettings settings);
    base::Result<std::vector<CommitSnapshot>> commits() const;
    base::Result<std::vector<BranchSnapshot>> branches() const;
    base::Result<CommitSnapshot> preview_commit(std::string_view hash) const;
    base::Result<std::vector<DiffEntry>> compare_commits(std::string_view from_hash,
                                                         std::string_view to_hash) const;

private:
    friend class NleSession;
    explicit ProjectService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class MediaService {
public:
    ~MediaService();
    MediaService(const MediaService&) = delete;
    MediaService& operator=(const MediaService&) = delete;

    base::Status import_media(const std::vector<std::filesystem::path>& paths);
    base::Result<std::vector<MediaAsset>> assets() const;
    base::Result<MediaAsset> asset(MediaId id) const;
    base::Result<std::vector<MediaAsset>> search_assets(const MediaSearchQuery& query) const;
    base::Result<MediaSemanticIndexSnapshot> index_media(MediaId id);
    base::Status remove_media(MediaId id);
    base::Status relink_media(MediaId id, const std::filesystem::path& new_path);
    base::Status refresh_media(MediaId id);
    // Decodes a small preview image for a media asset (first video frame, fitted to max_size).
    base::Result<ThumbnailResult> thumbnail(MediaId id,
                                            Resolution max_size = {320, 180}) const;

private:
    friend class NleSession;
    explicit MediaService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class TimelineService {
public:
    ~TimelineService();
    TimelineService(const TimelineService&) = delete;
    TimelineService& operator=(const TimelineService&) = delete;

    base::Result<TimelineSnapshot> snapshot() const;
    base::Result<TimelineSnapshot> preview_snapshot() const;
    base::Result<TimelineLayout> layout(const LayoutQuery& query = {}) const;
    base::Result<TimelineHierarchySnapshot> hierarchy(
        const HierarchyQuery& query = {}) const;
    base::Result<FrameComposition> query_frame(FrameNumber frame) const;
    base::Result<PipelineSnapshot> pipeline(FrameNumber frame) const;
    base::Result<std::vector<FrameNumber>> snap_points(FrameRange range) const;
    base::Result<NodeGroupSnapshot> node_group(NodeGroupId id) const;
    base::Result<std::vector<NodeGroupSnapshot>> node_groups() const;
    base::Result<std::vector<MediaAttributeDescriptor>> attributes() const;
    // Decodes the requested timeline frames of a media-backed clip for timeline thumbnail strips.
    base::Result<std::vector<ClipThumbnail>> clip_thumbnails(
        const ClipThumbnailRequest& request) const;
    // Returns per-bucket min/max audio peaks for a media-backed clip.
    base::Result<AudioWaveformSnapshot> audio_waveform(const AudioWaveformQuery& query) const;

private:
    friend class NleSession;
    explicit TimelineService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class EditService {
public:
    ~EditService();
    EditService(const EditService&) = delete;
    EditService& operator=(const EditService&) = delete;

    base::Result<CommandResult> submit(const EditCommand& command);

    base::Status begin_transaction(const std::string& label);
    base::Result<CommandResult> commit_transaction();
    base::Status rollback_transaction();

    base::Result<CommandResult> begin_preview(const std::string& label);
    base::Result<CommandResult> update_preview(const EditCommand& command);
    base::Result<CommandResult> commit_preview();
    base::Status cancel_preview();

    base::Status undo();
    base::Status redo();
    [[nodiscard]] bool in_preview() const;
    [[nodiscard]] bool in_transaction() const;

    std::vector<EffectDescriptor> effect_catalog() const;
    std::vector<TransitionDescriptor> transition_catalog() const;
    std::vector<NodeCatalogEntry> node_catalog() const;
    std::vector<FieldNodeDescriptor> field_catalog() const;
    std::vector<PluginDiagnostic> plugin_diagnostics() const;
    base::Result<TimelineSelection> selection() const;
    base::Status set_selection(TimelineSelection selection);
    base::Result<std::map<std::string, std::string>> ui_state() const;
    base::Status set_ui_state(std::map<std::string, std::string> state);

private:
    friend class NleSession;
    explicit EditService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class PlaybackService {
public:
    ~PlaybackService();
    PlaybackService(const PlaybackService&) = delete;
    PlaybackService& operator=(const PlaybackService&) = delete;

    base::Status play();
    base::Status pause();
    base::Result<PlaybackSnapshot> state() const;
    base::Status seek(FrameNumber frame);
    base::Status step(std::int64_t delta_frames);
    base::Status set_playback_range(FrameRange range, bool loop);
    base::Status set_preview_sink(std::shared_ptr<PreviewSink> sink);
    base::Status set_audio_sink(std::shared_ptr<AudioSink> sink);

private:
    friend class NleSession;
    explicit PlaybackService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class ExportService {
public:
    ~ExportService();
    ExportService(const ExportService&) = delete;
    ExportService& operator=(const ExportService&) = delete;

    base::Result<JobId> submit(const ExportRequest& request);
    base::Status cancel(JobId id);
    base::Result<JobSnapshot> job(JobId id) const;
    std::vector<ExportFormatDescriptor> formats() const;

private:
    friend class NleSession;
    explicit ExportService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

class EventService {
public:
    ~EventService();
    EventService(const EventService&) = delete;
    EventService& operator=(const EventService&) = delete;

    Subscription subscribe(EventFilter filter, EventHandler handler);
    Subscription subscribe_jobs(JobEventHandler handler);
    std::vector<Event> poll_events();
    std::vector<JobProgressEvent> poll_job_events();

private:
    friend class NleSession;
    explicit EventService(NleSessionImpl* session) : session_(session) {}
    NleSessionImpl* session_{nullptr};
};

}  // namespace rookie::nle
