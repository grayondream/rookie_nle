#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "command/edit_session.h"
#include "nle/session.h"
#include "ops/operation.h"
#include "persist/sqlite_store.h"
#include "plugin/node_registry.h"
#include "plugin/plugin_loader.h"
#include "schedule/render_scheduler.h"

namespace rookie::nle {

struct MediaProbeResult;

class EventHub : public std::enable_shared_from_this<EventHub> {
public:
    explicit EventHub(std::shared_ptr<EventDispatcher> dispatcher);

    std::uint64_t add_event_subscriber(EventFilter filter, EventHandler handler);
    std::uint64_t add_job_subscriber(JobEventHandler handler);
    void remove_subscriber(std::uint64_t id);

    void emit_event(Event event);
    void emit_job(JobProgressEvent event);
    void post_ui(std::function<void()> task);

    std::vector<Event> poll_events();
    std::vector<JobProgressEvent> poll_job_events();

private:
    void dispatch_event(const Event& event);
    void dispatch_job(const JobProgressEvent& event);
    void drain_ui_tasks();

    std::mutex mutex_;
    std::shared_ptr<EventDispatcher> dispatcher_;
    std::vector<Event> pending_events_;
    std::vector<JobProgressEvent> pending_jobs_;
    std::vector<std::function<void()>> pending_ui_;

    struct EventSubscriber {
        std::uint64_t id{0};
        EventFilter filter{};
        EventHandler handler{};
    };
    struct JobSubscriber {
        std::uint64_t id{0};
        JobEventHandler handler{};
    };
    std::vector<EventSubscriber> event_subscribers_;
    std::vector<JobSubscriber> job_subscribers_;
    std::uint64_t next_subscriber_id_{1};
};

struct CommitRecord {
    std::string hash{};
    std::string full_hash{};
    std::string message{};
    std::string time{};
    std::string author{"用户"};
    std::string branch{"main"};
    std::vector<ChangeChip> changes{};
    std::vector<DiffEntry> diff{};
    Timeline snapshot{};
};

struct NleSessionImpl : public std::enable_shared_from_this<NleSessionImpl> {
    ~NleSessionImpl();
    SessionOptions options{};
    std::shared_ptr<EventHub> events{};
    ProjectId project_id{};
    ProjectSettings settings{};
    mutable std::mutex state_mutex{};
    std::filesystem::path project_path{};
    std::shared_ptr<SqliteStore> store{};
    EditSession edit_session{};
    std::shared_ptr<TimelineRegistry> registry{};
    std::shared_ptr<NodeRegistry> node_registry{};
    std::unique_ptr<PluginHost> plugin_host{};
    DecoderSessionPool decoder_pool_{};
    std::unique_ptr<RenderScheduler> scheduler{};

    std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash> media_library{};

    bool preview_active_{false};
    std::unique_ptr<EditSession> preview_session_{};
    std::string preview_label_{};
    std::vector<PrimitiveEditCommand> preview_commands_{};
    std::vector<UUID128> preview_affected_{};
    TimelineVersion preview_base_version_{0};
    TimelineVersion preview_registry_version_{0};
    std::uint64_t preview_registry_sequence_{0};

    std::vector<UUID128> transaction_affected_{};
    TimelineVersion transaction_base_version_{0};
    bool transaction_project_changed_{false};

    TimelineSelection selection_{};
    std::vector<CommitRecord> commit_history_{};
    Timeline transaction_before_{};
    std::string current_branch_{"main"};
    FrameNumber playhead_{0};
    bool playing_{false};
    FrameNumber playback_start_{0};
    FrameNumber playback_end_{-1};
    bool loop_{false};
    std::shared_ptr<std::atomic<std::uint64_t>> preview_generation_{
        std::make_shared<std::atomic<std::uint64_t>>(0)};
    RenderHandle preview_handle_{};
    std::shared_ptr<PreviewSink> preview_sink_{};
    std::shared_ptr<AudioSink> audio_sink_{};
    std::shared_ptr<PlaybackClock> playback_clock_{};
    UUID128 audio_job_id_{};
    UUID128 audio_node_id_{};
    std::atomic<std::uint64_t> preview_sequence_{0};

    std::mutex jobs_mutex_{};
    std::unordered_map<UUID128, JobSnapshot, UUID128Hash> export_jobs_{};
    std::unordered_map<UUID128, RenderHandle, UUID128Hash> export_handles_{};

    std::atomic<std::uint64_t> revision_{0};
    std::atomic<std::uint64_t> saved_revision_{0};
    std::atomic<int> pending_saves_{0};

    base::Status initialize(SessionOptions session_options);
    void publish_formal_snapshot();
    void publish_preview_snapshot();
    void sync_settings_from_timeline();

    [[nodiscard]] std::shared_ptr<const Timeline> formal_snapshot() const {
        return edit_session.snapshot();
    }
    [[nodiscard]] const Timeline& formal_timeline() const {
        return edit_session.timeline();
    }
    [[nodiscard]] const Timeline* displayed_timeline() const;
    [[nodiscard]] TimelineVersion displayed_version() const;
    [[nodiscard]] bool preview_active() const noexcept {
        return preview_active_;
    }

    [[nodiscard]] std::filesystem::path current_project_path() const {
        const std::lock_guard<std::mutex> lock(state_mutex);
        return project_path;
    }
    [[nodiscard]] std::shared_ptr<SqliteStore> current_store() const {
        const std::lock_guard<std::mutex> lock(state_mutex);
        return store;
    }
    [[nodiscard]] std::vector<StoredMediaAsset> media_assets_snapshot() const;
    [[nodiscard]] std::vector<MediaAsset> public_media_assets() const;
    [[nodiscard]] std::optional<MediaAsset> public_media_asset(MediaId id) const;
    base::Status add_probed_asset(const MediaProbeResult& result, bool emit_event,
                                  TimelineVersion timeline_version);

    [[nodiscard]] StoredProjectInfo stored_project_info() const;
    [[nodiscard]] base::Result<ProjectSnapshot> project_snapshot() const;
    [[nodiscard]] OutputSpec preview_output_spec() const;
    [[nodiscard]] std::filesystem::path media_root() const;
    [[nodiscard]] base::Status validate_renderable(const Timeline& timeline,
                                                    FrameRange range) const;
    [[nodiscard]] base::Status translate_command(const Timeline& timeline,
                                                 const EditCommand& command,
                                                 std::vector<PrimitiveEditCommand>& out,
                                                 std::vector<UUID128>& affected) const;
    base::Result<CommandResult> update_project_settings(const ProjectSettings& new_settings);
    void mark_changed() {
        revision_.fetch_add(1);
    }
    [[nodiscard]] bool dirty() const {
        return revision_.load() != saved_revision_.load();
    }
    void note_saved(std::uint64_t saved_revision_value) {
        std::uint64_t current = saved_revision_.load();
        while (current < saved_revision_value &&
               !saved_revision_.compare_exchange_weak(current, saved_revision_value)) {
        }
    }
    [[nodiscard]] SessionState session_state() const;
    [[nodiscard]] Capabilities capabilities() const;
};

std::shared_ptr<EventHub> event_hub_of(NleSessionImpl* session);
void refresh_preview_frame(NleSessionImpl& session);
void record_commit(NleSessionImpl& session, const Timeline& before, const std::string& message);
[[nodiscard]] std::vector<DiffEntry> compute_timeline_diff(const Timeline& before,
                                                           const Timeline& after);
[[nodiscard]] std::vector<ChangeChip> make_change_chips(const std::vector<DiffEntry>& diff);

}  // namespace rookie::nle
