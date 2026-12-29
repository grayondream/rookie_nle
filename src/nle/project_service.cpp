#include "nle/services.h"

#include <filesystem>
#include <memory>

#include "nle/session_impl.h"
#include "ops/project_nodes.h"

namespace rookie::nle {

ProjectService::~ProjectService() = default;

base::Result<CommandResult> NleSessionImpl::update_project_settings(
    const ProjectSettings& new_settings) {
    if (preview_active_) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "cannot change project settings during preview");
    }
    ProjectSettings normalized = new_settings;
    if (normalized.name.empty()) {
        normalized.name = "Untitled";
    }
    if (!normalized.frame_rate.valid() || normalized.frame_rate.num == 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project frame rate is invalid");
    }
    if (!normalized.resolution.valid()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project resolution is invalid");
    }
    if (normalized.audio_sample_rate <= 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio sample rate is invalid");
    }
    const bool changed = settings.name != normalized.name ||
                         settings.frame_rate != normalized.frame_rate ||
                         settings.resolution != normalized.resolution ||
                         settings.audio_sample_rate != normalized.audio_sample_rate;
    if (!changed) {
        CommandResult result;
        result.version = edit_session.version();
        return result;
    }
    std::vector<PrimitiveEditCommand> primitives;
    if (settings.name != normalized.name) {
        primitives.push_back(make_set_project_name(normalized.name));
    }
    if (settings.frame_rate != normalized.frame_rate) {
        primitives.push_back(make_set_project_frame_rate(normalized.frame_rate));
    }
    if (settings.resolution != normalized.resolution) {
        primitives.push_back(make_set_project_resolution(normalized.resolution));
    }
    if (settings.audio_sample_rate != normalized.audio_sample_rate) {
        primitives.push_back(
            make_set_project_audio_sample_rate(normalized.audio_sample_rate));
    }
    const std::string label = "Project Settings";
    const Timeline before_project = formal_timeline();
    if (edit_session.in_transaction()) {
        for (const PrimitiveEditCommand& primitive : primitives) {
            const base::Status status = edit_session.apply(primitive, label);
            if (!status.ok()) {
                return status;
            }
        }
        transaction_project_changed_ = true;
        sync_settings_from_timeline();
        CommandResult result;
        result.version = edit_session.version();
        result.affected = {project_id};
        return result;
    }
    edit_session.begin_transaction(label);
    for (const PrimitiveEditCommand& primitive : primitives) {
        const base::Status status = edit_session.apply(primitive, label);
        if (!status.ok()) {
            edit_session.rollback_transaction();
            sync_settings_from_timeline();
            return status;
        }
    }
    const base::Status committed = edit_session.commit_transaction();
    if (!committed.ok()) {
        sync_settings_from_timeline();
        return committed;
    }
    publish_formal_snapshot();
    mark_changed();
    sync_settings_from_timeline();
    record_commit(*this, before_project, label);
    Event changed_event;
    changed_event.kind = EventKind::ProjectChanged;
    changed_event.timeline_version = edit_session.version();
    changed_event.affected = {project_id};
    changed_event.message = "project settings changed";
    events->emit_event(changed_event);
    Event timeline_event;
    timeline_event.kind = EventKind::TimelineChanged;
    timeline_event.timeline_version = edit_session.version();
    timeline_event.affected = {formal_timeline().id};
    timeline_event.message = "project settings changed";
    events->emit_event(std::move(timeline_event));
    CommandResult result;
    result.version = edit_session.version();
    result.affected = {project_id};
    return result;
}

base::Result<ProjectSnapshot> ProjectService::snapshot() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    return session_->project_snapshot();
}

base::Result<ProjectSettings> ProjectService::settings() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    return session_->settings;
}

base::Result<CommandResult> ProjectService::set_settings(ProjectSettings settings) {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    return session_->update_project_settings(settings);
}

base::Result<std::vector<CommitSnapshot>> ProjectService::commits() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    std::vector<CommitRecord> records;
    {
        const std::lock_guard<std::mutex> lock(session_->state_mutex);
        records = session_->commit_history_;
    }
    std::vector<CommitSnapshot> result;
    result.reserve(records.size());
    for (std::size_t index = 0; index < records.size(); ++index) {
        const CommitRecord& record = records[index];
        CommitSnapshot snapshot;
        snapshot.hash = record.hash;
        snapshot.full_hash = record.full_hash;
        snapshot.message = record.message;
        snapshot.time = record.time;
        snapshot.author = record.author;
        snapshot.branch = record.branch;
        snapshot.status = index + 1 == records.size() ? "current" : "past";
        snapshot.changes = record.changes;
        snapshot.diff = record.diff;
        snapshot.can_rollback = false;
        result.push_back(std::move(snapshot));
    }
    return result;
}

base::Result<std::vector<BranchSnapshot>> ProjectService::branches() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    std::vector<CommitRecord> records;
    std::string current_branch;
    {
        const std::lock_guard<std::mutex> lock(session_->state_mutex);
        records = session_->commit_history_;
        current_branch = session_->current_branch_;
    }
    BranchSnapshot branch;
    branch.name = current_branch;
    branch.current = true;
    if (!records.empty()) {
        branch.head_hash = records.back().hash;
    }
    return std::vector<BranchSnapshot>{branch};
}

base::Result<CommitSnapshot> ProjectService::preview_commit(std::string_view hash) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    const std::lock_guard<std::mutex> lock(session_->state_mutex);
    for (std::size_t index = 0; index < session_->commit_history_.size(); ++index) {
        const CommitRecord& record = session_->commit_history_[index];
        if (record.hash != hash && record.full_hash != hash) {
            continue;
        }
        CommitSnapshot snapshot;
        snapshot.hash = record.hash;
        snapshot.full_hash = record.full_hash;
        snapshot.message = record.message;
        snapshot.time = record.time;
        snapshot.author = record.author;
        snapshot.branch = record.branch;
        snapshot.status = index + 1 == session_->commit_history_.size() ? "current" : "past";
        snapshot.changes = record.changes;
        snapshot.diff = record.diff;
        snapshot.can_rollback = false;
        return snapshot;
    }
    return base::Status::error(base::ErrorCode::kNotFound, "commit not found");
}

base::Result<std::vector<DiffEntry>> ProjectService::compare_commits(
    std::string_view from_hash, std::string_view to_hash) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    const std::lock_guard<std::mutex> lock(session_->state_mutex);
    const CommitRecord* from = nullptr;
    const CommitRecord* to = nullptr;
    for (const CommitRecord& record : session_->commit_history_) {
        if (record.hash == from_hash || record.full_hash == from_hash) {
            from = &record;
        }
        if (record.hash == to_hash || record.full_hash == to_hash) {
            to = &record;
        }
    }
    if (from == nullptr || to == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound, "commit not found");
    }
    return compute_timeline_diff(from->snapshot, to->snapshot);
}

namespace {

base::Result<JobId> schedule_project_save(
    NleSessionImpl& session, std::shared_ptr<SqliteStore> store,
    std::optional<std::filesystem::path> new_path) {
    const JobId job_id = generate_uuid_v7();
    const std::uint64_t saved_revision = session.revision_.load();
    auto snapshot = session.formal_snapshot();
    const TimelineVersion saved_version = snapshot->version;
    auto graph = std::make_shared<OperationGraph>();
    const NodeId node_id = derive_uuid(job_id, "persist", 0);
    const std::shared_ptr<SqliteStore> staged_store =
        new_path.has_value() ? store : nullptr;
    auto node = std::make_shared<ProjectPersistNode>(
        node_id, store, *snapshot, session.stored_project_info(),
        session.media_assets_snapshot());
    const base::Status add_status = graph->add_node(std::move(node));
    if (!add_status.ok()) {
        return add_status;
    }
    NleSessionImpl* session_ptr = &session;
    session.pending_saves_.fetch_add(1);
    OperationJobOptions options;
    options.priority = 1;
    options.on_progress = [session_ptr, job_id](const Progress& progress) {
        JobProgressEvent event;
        event.job_id = job_id;
        event.kind = JobKind::ProjectSave;
        event.state = progress.state;
        event.frame = progress.frame;
        event.total = progress.total;
        event.message = progress.message;
        session_ptr->events->emit_job(std::move(event));
    };
    options.on_finished = [session_ptr, job_id, saved_revision, saved_version,
                           project_id = session.project_id, new_path,
                           staged_store](const base::Status& status) mutable {
        session_ptr->pending_saves_.fetch_sub(1);
        if (status.ok()) {
            if (new_path.has_value()) {
                const std::lock_guard<std::mutex> lock(session_ptr->state_mutex);
                session_ptr->project_path = *new_path;
                if (staged_store != nullptr) {
                    session_ptr->store = staged_store;
                }
            }
            session_ptr->note_saved(saved_revision);
            Event event;
            event.kind = EventKind::ProjectSaved;
            event.timeline_version = saved_version;
            event.affected = {job_id};
            event.message = "project saved";
            session_ptr->events->emit_event(std::move(event));
        } else {
            Event event;
            event.kind = EventKind::Error;
            event.timeline_version = saved_version;
            event.affected = {project_id};
            event.message = status.message();
            session_ptr->events->emit_event(std::move(event));
        }
    };
    return session.scheduler->submit_operation(std::move(graph), std::move(options), job_id);
}

}  // namespace

base::Result<JobId> ProjectService::save() {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    std::filesystem::path path;
    std::shared_ptr<SqliteStore> store;
    {
        const std::lock_guard<std::mutex> lock(session_->state_mutex);
        path = session_->project_path;
        store = session_->store;
    }
    if (path.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project has no path; use save_as");
    }
    if (store == nullptr) {
        auto opened = SqliteStore::open(path);
        if (!opened.ok()) {
            return opened.status();
        }
        store = std::shared_ptr<SqliteStore>(std::move(opened).value());
        const std::lock_guard<std::mutex> lock(session_->state_mutex);
        session_->store = store;
    }
    return schedule_project_save(*session_, std::move(store), std::nullopt);
}

base::Result<JobId> ProjectService::save_as(const std::filesystem::path& path) {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (path.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project path is empty");
    }
    std::error_code error;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return base::Status::errorf(base::ErrorCode::kIoError,
                                        "failed to create project directory: {}",
                                        error.message());
        }
    }
    auto opened = SqliteStore::open(path);
    if (!opened.ok()) {
        return opened.status();
    }
    auto store = std::shared_ptr<SqliteStore>(std::move(opened).value());
    return schedule_project_save(*session_, std::move(store), path);
}

base::Status ProjectService::close() {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (session_->pending_saves_.load() > 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "cannot close project while save is pending");
    }
    return base::Status::success();
}

}  // namespace rookie::nle
