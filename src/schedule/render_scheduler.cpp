#include "schedule/render_scheduler.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "graph/plan_compiler.h"
#include "graph/render_node_adapter.h"

namespace rookie::nle {
namespace {

struct DedupeKey {
    TimelineVersion version{0};
    FrameRange range{0, 0};
    OutputSpec output{};
    RenderMode mode{RenderMode::Preview};
    std::uint64_t request_generation{0};

    bool operator==(const DedupeKey&) const noexcept = default;
};

struct DedupeKeyHash {
    [[nodiscard]] std::size_t operator()(const DedupeKey& key) const noexcept {
        ContentHasher hasher;
        hasher.add_u64(key.version);
        hasher.add_i64(key.range.start);
        hasher.add_i64(key.range.duration);
        hasher.add_i64(key.output.resolution.width);
        hasher.add_i64(key.output.resolution.height);
        hasher.add_u64(static_cast<std::uint64_t>(key.output.pixel_format));
        hasher.add_i64(key.output.frame_rate.num);
        hasher.add_i64(key.output.frame_rate.den);
        hasher.add_u64(static_cast<std::uint64_t>(key.output.media));
        hasher.add_u64(static_cast<std::uint64_t>(key.mode));
        hasher.add_u64(key.request_generation);
        return static_cast<std::size_t>(hasher.finish().hi);
    }
};

DedupeKey dedupe_key(const RenderRequest& request) {
    return DedupeKey{request.timeline_version, request.range, request.output, request.mode,
                     request.request_generation};
}

std::uint64_t hash_frame(std::uint64_t seed, FrameNumber frame, const FrameData& data) {
    std::uint64_t hash = seed;
    const std::uint64_t frame_bits = static_cast<std::uint64_t>(frame);
    for (std::size_t index = 0; index < 8; ++index) {
        hash ^= static_cast<std::uint8_t>(frame_bits >> (index * 8));
        hash *= 0x100000001b3ULL;
    }
    for (const std::uint8_t byte : data.bytes) {
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

class JobFrameSink : public FrameSink {
   public:
    JobFrameSink(FrameSink* user_sink, RenderReport* report)
        : user_sink_(user_sink), report_(report) {}

    base::Status write(FrameNumber frame, const FrameData& data, const OutputSpec& spec) override {
        if (report_ != nullptr) {
            report_->output_hash = hash_frame(report_->output_hash, frame, data);
        }
        if (user_sink_ != nullptr) {
            return user_sink_->write(frame, data, spec);
        }
        return base::Status::success();
    }

   private:
    FrameSink* user_sink_{nullptr};
    RenderReport* report_{nullptr};
};

class SessionLeaseScope {
   public:
    SessionLeaseScope(DecoderSessionPool* pool, std::vector<DecoderSessionKey> keys)
        : pool_(pool), keys_(std::move(keys)) {}

    ~SessionLeaseScope() {
        release();
    }

    void release() {
        if (pool_ == nullptr) {
            keys_.clear();
            return;
        }
        for (const DecoderSessionKey& key : keys_) {
            pool_->release(key);
        }
        keys_.clear();
    }

    SessionLeaseScope(const SessionLeaseScope&) = delete;
    SessionLeaseScope& operator=(const SessionLeaseScope&) = delete;

   private:
    DecoderSessionPool* pool_{nullptr};
    std::vector<DecoderSessionKey> keys_{};
};

struct OperationJobState {
    UUID128 id{};
    std::shared_ptr<OperationGraph> graph{};
    OperationJobOptions options{};
    int priority{2};
    std::uint64_t sequence{0};
    std::atomic<bool> cancel_requested{false};
    std::atomic<bool> done{false};
    ProgressState state{ProgressState::Queued};
};

struct NextJob {
    std::shared_ptr<RenderJobState> render{};
    std::shared_ptr<OperationJobState> operation{};
};

}  // namespace

struct RenderScheduler::Impl {
    std::shared_ptr<TimelineRegistry> registry;
    PlanCompiler compiler;
    ResourceAdmission admission;
    RenderSchedulerConfig config;
    DecoderSessionPool* session_pool{nullptr};

    mutable std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::condition_variable operation_cv;
    std::vector<std::shared_ptr<RenderJobState>> queue;
    std::unordered_map<DedupeKey, std::shared_ptr<RenderJobState>, DedupeKeyHash> inflight;
    std::shared_ptr<RenderJobState> active_job{};
    std::vector<std::shared_ptr<OperationJobState>> operation_queue{};
    std::unordered_map<UUID128, std::shared_ptr<OperationJobState>, UUID128Hash> operation_jobs{};
    std::shared_ptr<OperationJobState> active_operation{};
    bool stop{false};
    std::uint64_t sequence{0};
    std::thread worker;
    std::thread operation_worker;

    Impl(std::shared_ptr<TimelineRegistry> registry_in, GraphBuilderOptions builder_options,
         RenderSchedulerConfig config_in, DecoderSessionPool* pool)
        : registry(std::move(registry_in)),
          compiler(std::move(builder_options)),
          admission(config_in.admission),
          config(config_in),
          session_pool(pool),
          worker([this]() { worker_loop(); }),
          operation_worker([this]() { operation_worker_loop(); }) {}

    ~Impl() {
        {
            const std::lock_guard<std::mutex> lock(queue_mutex);
            stop = true;
            for (const auto& job : queue) {
                const std::lock_guard<std::mutex> job_lock(job->mutex);
                job->cancel_requested = true;
                job->cv.notify_all();
            }
            if (active_job) {
                const std::lock_guard<std::mutex> job_lock(active_job->mutex);
                active_job->cancel_requested = true;
                active_job->paused = false;
                active_job->cv.notify_all();
            }
            for (const auto& job : operation_queue) {
                job->cancel_requested.store(true);
            }
            if (active_operation) {
                active_operation->cancel_requested.store(true);
            }
        }
        queue_cv.notify_all();
        operation_cv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        if (operation_worker.joinable()) {
            operation_worker.join();
        }
        std::vector<std::shared_ptr<RenderJobState>> remaining;
        std::vector<std::shared_ptr<OperationJobState>> remaining_operations;
        {
            const std::lock_guard<std::mutex> lock(queue_mutex);
            remaining.swap(queue);
            remaining_operations.swap(operation_queue);
            inflight.clear();
            operation_jobs.clear();
            active_operation.reset();
        }
        for (const auto& job : remaining) {
            const std::lock_guard<std::mutex> lock(job->mutex);
            job->done = true;
            job->state = ProgressState::Cancelled;
            job->report.cancelled = true;
            job->cv.notify_all();
        }
        for (const auto& job : remaining_operations) {
            job->done.store(true);
            job->state = ProgressState::Cancelled;
            if (job->options.on_finished) {
                job->options.on_finished(
                    base::Status::error(base::ErrorCode::kCancelled, "scheduler stopped"));
            }
        }
    }

    bool has_higher_priority_waiting(int priority) {
        const std::lock_guard<std::mutex> lock(queue_mutex);
        for (const auto& job : queue) {
            const std::lock_guard<std::mutex> job_lock(job->mutex);
            if (!job->done && !job->cancel_requested && job->priority < priority) {
                return true;
            }
        }
        return false;
    }

    void requeue(const std::shared_ptr<RenderJobState>& job) {
        const std::lock_guard<std::mutex> lock(queue_mutex);
        if (stop) {
            return;
        }
        queue.push_back(job);
        queue_cv.notify_one();
    }

    std::shared_ptr<RenderJobState> pop_next() {
        std::unique_lock<std::mutex> lock(queue_mutex);
        queue_cv.wait(lock, [this]() { return stop || !queue.empty(); });
        if (stop || queue.empty()) {
            return nullptr;
        }
        auto best = queue.begin();
        for (auto iterator = queue.begin(); iterator != queue.end(); ++iterator) {
            const auto& candidate = *iterator;
            const auto& current = *best;
            if (candidate->priority < current->priority ||
                (candidate->priority == current->priority &&
                 candidate->sequence < current->sequence)) {
                best = iterator;
            }
        }
        std::shared_ptr<RenderJobState> job = *best;
        queue.erase(best);
        active_job = job;
        return job;
    }

    std::shared_ptr<OperationJobState> pop_next_operation() {
        std::unique_lock<std::mutex> lock(queue_mutex);
        operation_cv.wait(lock, [this]() { return stop || !operation_queue.empty(); });
        if (stop || operation_queue.empty()) {
            return nullptr;
        }
        auto best = operation_queue.begin();
        for (auto iterator = operation_queue.begin(); iterator != operation_queue.end();
             ++iterator) {
            const auto& candidate = *iterator;
            const auto& current = *best;
            if (candidate->priority < current->priority ||
                (candidate->priority == current->priority &&
                 candidate->sequence < current->sequence)) {
                best = iterator;
            }
        }
        std::shared_ptr<OperationJobState> job = *best;
        operation_queue.erase(best);
        active_operation = job;
        return job;
    }

    void invoke_progress(const ProgressCallback& callback, Progress progress) {
        if (callback) {
            callback(progress);
        }
    }

    void finish_job(const std::shared_ptr<RenderJobState>& job, ProgressState final_state,
                    std::string message) {
        ProgressCallback callback;
        Progress progress;
        {
            const std::lock_guard<std::mutex> lock(job->mutex);
            if (job->done) {
                return;
            }
            job->state = final_state;
            if (final_state == ProgressState::Cancelled) {
                job->report.cancelled = true;
            }
            job->paused = false;
            callback = job->request.on_progress;
            progress.state = final_state;
            progress.frame = job->last_rendered >= 0 ? job->last_rendered : job->range.start;
            progress.total = job->range.duration;
            progress.message = std::move(message);
        }
        invoke_progress(callback, progress);
        {
            const std::lock_guard<std::mutex> lock(job->mutex);
            job->done = true;
            job->cv.notify_all();
        }
        {
            const std::lock_guard<std::mutex> lock(queue_mutex);
            const DedupeKey key = dedupe_key(job->request);
            const auto iterator = inflight.find(key);
            if (iterator != inflight.end() && iterator->second == job) {
                inflight.erase(iterator);
            }
            if (active_job == job) {
                active_job.reset();
            }
        }
        queue_cv.notify_all();
    }

    void fail_job(const std::shared_ptr<RenderJobState>& job, ErrorCategory category,
                  base::ErrorCode code, std::string message) {
        {
            const std::lock_guard<std::mutex> lock(job->mutex);
            job->report.errors.push_back(
                RenderError{category, code, message, job->last_rendered, NodeId{}});
        }
        finish_job(job, ProgressState::Failed, std::move(message));
    }

    void run_operation(const std::shared_ptr<OperationJobState>& job) {
        if (!job->graph) {
            const base::Status status = base::Status::error(base::ErrorCode::kInvalidArgument,
                                                            "operation graph is missing");
            job->state = ProgressState::Failed;
            job->done.store(true);
            if (job->options.on_finished) {
                job->options.on_finished(status);
            }
            return;
        }
        OperationContext context;
        context.cancel_check = [job]() { return job->cancel_requested.load(); };
        context.on_progress = job->options.on_progress;
        job->state = ProgressState::Running;
        context.report(ProgressState::Running, 0, 0, "");
        base::Status status = job->graph->run(context);
        if (status.ok() && job->cancel_requested.load()) {
            status = base::Status::error(base::ErrorCode::kCancelled, "operation cancelled");
        }
        if (status.ok()) {
            job->state = ProgressState::Completed;
        } else if (status.code() == base::ErrorCode::kCancelled) {
            job->state = ProgressState::Cancelled;
        } else {
            job->state = ProgressState::Failed;
        }
        context.report(job->state, 0, 0, status.ok() ? "" : status.message());
        job->done.store(true);
        if (job->options.on_finished) {
            job->options.on_finished(status);
        }
    }

    void worker_loop() {
        while (true) {
            std::shared_ptr<RenderJobState> job = pop_next();
            if (!job) {
                return;
            }
            run_job(job);
            {
                const std::lock_guard<std::mutex> lock(queue_mutex);
                if (active_job == job) {
                    active_job.reset();
                }
            }
        }
    }

    void operation_worker_loop() {
        while (true) {
            std::shared_ptr<OperationJobState> job = pop_next_operation();
            if (!job) {
                return;
            }
            run_operation(job);
            {
                const std::lock_guard<std::mutex> lock(queue_mutex);
                operation_jobs.erase(job->id);
                if (active_operation == job) {
                    active_operation.reset();
                }
            }
        }
    }

    void run_job(const std::shared_ptr<RenderJobState>& job) {
        RenderRequest request;
        std::shared_ptr<const ExecutionPlan> plan;
        bool cancel_before_start = false;
        {
            const std::lock_guard<std::mutex> lock(job->mutex);
            if (job->done) {
                return;
            }
            if (job->cancel_requested) {
                cancel_before_start = true;
            } else {
                request = job->request;
                plan = job->plan;
            }
        }
        if (cancel_before_start) {
            finish_job(job, ProgressState::Cancelled, "cancelled");
            return;
        }

        if (!plan) {
            if (!registry) {
                fail_job(job, ErrorCategory::Fatal, base::ErrorCode::kNotFound,
                         "timeline registry is not configured");
                return;
            }
            auto snapshot = registry->resolve(request.timeline_version);
            if (!snapshot.ok()) {
                fail_job(job, ErrorCategory::Fatal, snapshot.status().code(),
                         snapshot.status().message());
                return;
            }
            base::Result<std::shared_ptr<const ExecutionPlan>> compiled =
                base::Status::error(base::ErrorCode::kInternal, "not compiled");
            const bool custom_compile = !request.encode_output_path.empty() ||
                                        request.media_root != compiler.builder_options().media_root;
            if (!custom_compile) {
                compiled =
                    compiler.compile_cached(*snapshot.value(), request.range, request.output);
            } else {
                GraphBuilderOptions options = compiler.builder_options();
                options.encode_output_path = request.encode_output_path;
                options.encode_options = request.encode_options;
                if (!request.media_root.empty()) {
                    options.media_root = request.media_root;
                }
                PlanCompiler custom(std::move(options));
                auto custom_plan = custom.compile(*snapshot.value(), request.range, request.output);
                if (!custom_plan.ok()) {
                    fail_job(job, ErrorCategory::Fatal, custom_plan.status().code(),
                             custom_plan.status().message());
                    return;
                }
                compiled = std::make_shared<const ExecutionPlan>(std::move(custom_plan).value());
            }
            if (!compiled.ok()) {
                fail_job(job, ErrorCategory::Fatal, compiled.status().code(),
                         compiled.status().message());
                return;
            }
            plan = compiled.value();
            const std::lock_guard<std::mutex> lock(job->mutex);
            job->plan = plan;
            job->range = request.range;
            job->next_frame = request.range.start;
            job->last_rendered = request.range.start - 1;
            job->state = ProgressState::Running;
        }

        std::vector<DecoderSessionKey> acquired_keys;
        if (session_pool != nullptr) {
            acquired_keys.reserve(plan->leases.size());
            for (const ResourceLease& lease : plan->leases) {
                const DecoderSessionKey key = session_key_from_lease(lease);
                (void)session_pool->acquire(key);
                acquired_keys.push_back(key);
            }
        }
        SessionLeaseScope lease_scope(session_pool, std::move(acquired_keys));

        std::uint64_t gpu_bytes = 0;
        for (const ResourceLease& lease : plan->leases) {
            gpu_bytes += lease.estimated_bytes;
        }
        const std::uint64_t cpu_bytes = gpu_bytes / 2;

        bool has_render_adapter = false;
        for (const NodeId& id : plan->order) {
            if (std::dynamic_pointer_cast<RenderNodeAdapter>(plan->graph->find_node(id)) !=
                nullptr) {
                has_render_adapter = true;
                break;
            }
        }
        if (has_render_adapter && request.mode == RenderMode::Export &&
            request.range.duration > 1) {
            FrameRange pending_range = request.range;
            FrameNumber next_frame = request.range.start;
            {
                const std::lock_guard<std::mutex> lock(job->mutex);
                pending_range = job->range;
                next_frame = job->next_frame;
            }
            constexpr FrameNumber kBatchFrames = 64;
            while (next_frame < pending_range.end()) {
                bool cancel_now = false;
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    cancel_now = job->cancel_requested;
                }
                if (cancel_now) {
                    lease_scope.release();
                    finish_job(job, ProgressState::Cancelled, "cancelled");
                    return;
                }
                const FrameNumber count =
                    std::min<FrameNumber>(kBatchFrames, pending_range.end() - next_frame);
                RenderReport frame_report;
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    frame_report.errors = job->report.errors;
                    frame_report.output_hash = job->report.output_hash;
                    frame_report.strict_mode = request.strict_mode;
                }
                JobFrameSink sink(request.sink.get(), &frame_report);
                std::vector<FrameContext> contexts(static_cast<std::size_t>(count));
                for (FrameNumber offset = 0; offset < count; ++offset) {
                    FrameContext& context = contexts[static_cast<std::size_t>(offset)];
                    context.frame = next_frame + offset;
                    context.timebase = request.output.frame_rate;
                    context.mode = request.mode;
                    context.strict_mode = request.strict_mode;
                    context.first_frame = context.frame == pending_range.start;
                    context.final_frame = context.frame + 1 >= pending_range.end();
                    context.output_spec = request.output;
                    context.sink = &sink;
                    context.report = &frame_report;
                }
                const std::size_t errors_before = frame_report.errors.size();
                bool node_failed = false;
                for (const NodeId& id : plan->order) {
                    bool cancelled = false;
                    {
                        const std::lock_guard<std::mutex> lock(job->mutex);
                        cancelled = job->cancel_requested;
                    }
                    if (cancelled) {
                        for (FrameContext& context : contexts) {
                            context.cancelled = true;
                        }
                        break;
                    }
                    const auto node = plan->graph->find_node(id);
                    if (!node) {
                        frame_report.errors.push_back(RenderError{
                            ErrorCategory::Fatal, base::ErrorCode::kInternal,
                            "plan node missing during batch execution", next_frame, id});
                        node_failed = true;
                        break;
                    }
                    if (auto adapter = std::dynamic_pointer_cast<RenderNodeAdapter>(node)) {
                        const base::Status batch_status = adapter->execute_batch(contexts);
                        if (!batch_status.ok()) {
                            node_failed = true;
                            break;
                        }
                    } else {
                        for (FrameContext& context : contexts) {
                            if (context.cancelled) {
                                break;
                            }
                            node->execute(context);
                        }
                    }
                }
                const std::size_t new_errors = frame_report.errors.size() - errors_before;
                const FrameNumber last_frame = next_frame + count - 1;
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    job->report.errors = frame_report.errors;
                    job->report.output_hash = frame_report.output_hash;
                    if (new_errors == 0 && !node_failed) {
                        job->report.completed_frames += count;
                    } else {
                        job->report.skipped_frames += new_errors > 0 ? 1 : count;
                    }
                    job->next_frame = last_frame + 1;
                    job->last_rendered = last_frame;
                }
                if ((new_errors > 0 || node_failed) && request.strict_mode) {
                    lease_scope.release();
                    finish_job(job, ProgressState::Failed, "strict mode stopped on frame error");
                    return;
                }
                Progress progress;
                progress.state = ProgressState::Running;
                progress.frame = last_frame;
                progress.total = pending_range.duration;
                invoke_progress(request.on_progress, progress);
                next_frame = last_frame + 1;
            }
            bool cancelled = false;
            {
                const std::lock_guard<std::mutex> lock(job->mutex);
                cancelled = job->cancel_requested;
            }
            lease_scope.release();
            if (cancelled) {
                finish_job(job, ProgressState::Cancelled, "cancelled");
            } else {
                finish_job(job, ProgressState::Completed, "");
            }
            return;
        }

        while (true) {
            bool cancelled = false;
            bool completed = false;
            bool paused_waiting = false;
            bool preempt = false;
            FrameRange range;
            FrameNumber frame = 0;
            bool preview_with_clock = false;
            FrameNumber clock_frame = 0;
            {
                std::unique_lock<std::mutex> lock(job->mutex);
                if (job->cancel_requested) {
                    cancelled = true;
                } else if (job->paused) {
                    job->cv.wait(lock, [&job]() { return !job->paused || job->cancel_requested; });
                    paused_waiting = true;
                    cancelled = job->cancel_requested;
                }
                if (!cancelled && !paused_waiting) {
                    range = job->range;
                    preview_with_clock =
                        request.mode == RenderMode::Preview && job->playback.clock != nullptr;
                    if (preview_with_clock) {
                        clock_frame = job->playback.clock->current_frame();
                        if (clock_frame >= range.end()) {
                            completed = true;
                        } else if (clock_frame < range.start || clock_frame <= job->last_rendered) {
                            lock.unlock();
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                            continue;
                        } else {
                            frame = clock_frame;
                            if (job->last_rendered >= range.start &&
                                clock_frame > job->last_rendered + 1) {
                                job->report.skipped_frames += clock_frame - job->last_rendered - 1;
                            }
                        }
                    } else {
                        if (job->next_frame >= range.end()) {
                            completed = true;
                        } else {
                            frame = job->next_frame;
                        }
                    }
                }
                if (!cancelled && !completed && request.mode == RenderMode::Export) {
                    lock.unlock();
                    preempt = has_higher_priority_waiting(job->priority);
                }
            }
            if (paused_waiting && !cancelled) {
                continue;
            }
            if (cancelled) {
                lease_scope.release();
                finish_job(job, ProgressState::Cancelled, "cancelled");
                return;
            }
            if (completed) {
                lease_scope.release();
                finish_job(job, ProgressState::Completed, "");
                return;
            }
            if (preempt) {
                requeue(job);
                return;
            }

            bool admitted = admission.try_admit(gpu_bytes, cpu_bytes).ok();
            if (!admitted) {
                const auto deadline =
                    std::chrono::steady_clock::now() + admission.config().queue_timeout;
                while (!admitted) {
                    if (job->cancel_requested) {
                        break;
                    }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        break;
                    }
                    {
                        std::unique_lock<std::mutex> lock(job->mutex);
                        job->cv.wait_for(lock, std::chrono::milliseconds(1));
                    }
                    admitted = admission.try_admit(gpu_bytes, cpu_bytes).ok();
                }
                if (!admitted) {
                    if (job->cancel_requested) {
                        lease_scope.release();
                        finish_job(job, ProgressState::Cancelled, "cancelled");
                        return;
                    }
                    if (request.mode == RenderMode::Preview) {
                        const std::lock_guard<std::mutex> lock(job->mutex);
                        job->report.skipped_frames += 1;
                        job->last_rendered = frame;
                        job->next_frame = frame + 1;
                        continue;
                    }
                    lease_scope.release();
                    fail_job(job, ErrorCategory::Resource, base::ErrorCode::kTimeout,
                             "ResourceBusy: admission timed out");
                    return;
                }
            }

            RenderReport frame_report;
            std::size_t errors_before = 0;
            {
                const std::lock_guard<std::mutex> lock(job->mutex);
                errors_before = job->report.errors.size();
                frame_report.errors = job->report.errors;
                frame_report.output_hash = job->report.output_hash;
                frame_report.strict_mode = request.strict_mode;
            }
            JobFrameSink sink(request.sink.get(), &frame_report);
            FrameContext context;
            context.frame = frame;
            context.timebase = request.output.frame_rate;
            context.mode = request.mode;
            context.strict_mode = request.strict_mode;
            context.first_frame = frame == job->range.start;
            context.final_frame = frame + 1 >= job->range.end();
            context.output_spec = request.output;
            context.sink = &sink;
            context.report = &frame_report;

            bool node_cancelled = false;
            {
                const std::lock_guard<std::mutex> lock(job->mutex);
                node_cancelled = job->cancel_requested;
            }
            context.cancelled = node_cancelled;
            if (!node_cancelled) {
                for (const NodeId& id : plan->order) {
                    if (context.cancelled) {
                        break;
                    }
                    const auto node = plan->graph->find_node(id);
                    if (!node) {
                        context.record_error(ErrorCategory::Fatal, base::ErrorCode::kInternal,
                                             "plan node missing during execution", id);
                        break;
                    }
                    node->execute(context);
                    if (job->cancel_requested) {
                        context.cancelled = true;
                    }
                }
            }
            admission.release(gpu_bytes, cpu_bytes);

            const std::size_t new_errors = frame_report.errors.size() - errors_before;
            ProgressCallback callback;
            Progress progress;
            bool finalize_failed = false;
            if (new_errors > 0 && request.strict_mode) {
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    job->report.errors = frame_report.errors;
                    job->report.output_hash = frame_report.output_hash;
                }
                finalize_failed = true;
            } else if (new_errors > 0) {
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    job->report.errors = frame_report.errors;
                    job->report.output_hash = frame_report.output_hash;
                    job->report.skipped_frames += 1;
                    job->next_frame = frame + 1;
                    if (frame > job->last_rendered) {
                        job->last_rendered = frame;
                    }
                    callback = job->request.on_progress;
                    progress.state = ProgressState::Running;
                    progress.frame = frame;
                    progress.total = job->range.duration;
                }
            } else {
                {
                    const std::lock_guard<std::mutex> lock(job->mutex);
                    job->report.errors = frame_report.errors;
                    job->report.output_hash = frame_report.output_hash;
                    job->report.completed_frames += 1;
                    job->next_frame = frame + 1;
                    if (frame > job->last_rendered) {
                        job->last_rendered = frame;
                    }
                    callback = job->request.on_progress;
                    progress.state = ProgressState::Running;
                    progress.frame = frame;
                    progress.total = job->range.duration;
                }
            }
            if (finalize_failed) {
                lease_scope.release();
                finish_job(job, ProgressState::Failed, "strict mode stopped on frame error");
                return;
            }
            invoke_progress(callback, progress);
            if (config.frame_delay.count() > 0) {
                std::this_thread::sleep_for(config.frame_delay);
            }
        }
    }

    UUID128 submit_operation(std::shared_ptr<OperationGraph> graph, OperationJobOptions options,
                             UUID128 job_id) {
        auto state = std::make_shared<OperationJobState>();
        state->id = job_id.is_nil() ? generate_uuid_v7() : job_id;
        state->graph = std::move(graph);
        state->options = std::move(options);
        state->priority = state->options.priority;
        const std::lock_guard<std::mutex> lock(queue_mutex);
        state->sequence = ++sequence;
        operation_jobs[state->id] = state;
        operation_queue.push_back(state);
        operation_cv.notify_one();
        return state->id;
    }

    base::Status cancel_operation(const UUID128& job_id) {
        const std::lock_guard<std::mutex> lock(queue_mutex);
        const auto iterator = operation_jobs.find(job_id);
        if (iterator == operation_jobs.end()) {
            return base::Status::error(base::ErrorCode::kNotFound, "operation job not found");
        }
        iterator->second->cancel_requested.store(true);
        operation_cv.notify_all();
        return base::Status::success();
    }

    RenderHandle enqueue(RenderRequest request, PlaybackContext playback) {
        const DedupeKey key = dedupe_key(request);
        const std::lock_guard<std::mutex> lock(queue_mutex);
        const auto iterator = inflight.find(key);
        if (iterator != inflight.end()) {
            const auto& existing = iterator->second;
            const std::lock_guard<std::mutex> job_lock(existing->mutex);
            if (!existing->done) {
                return RenderHandle(existing);
            }
        }
        auto state = std::make_shared<RenderJobState>();
        state->request = std::move(request);
        state->playback = playback;
        state->range = state->request.range;
        state->next_frame = state->range.start;
        state->last_rendered = state->range.start - 1;
        state->priority = state->request.mode == RenderMode::Preview ? 0 : 2;
        state->sequence = ++sequence;
        inflight[key] = state;
        queue.push_back(state);
        queue_cv.notify_one();
        return RenderHandle(state);
    }
};

RenderScheduler::RenderScheduler(std::shared_ptr<TimelineRegistry> registry,
                                 GraphBuilderOptions builder_options, RenderSchedulerConfig config,
                                 DecoderSessionPool* session_pool)
    : impl_(std::make_unique<Impl>(std::move(registry), std::move(builder_options),
                                   std::move(config), session_pool)) {}

RenderScheduler::~RenderScheduler() = default;

RenderHandle RenderScheduler::submit(const RenderRequest& request) {
    return impl_->enqueue(request, PlaybackContext{});
}

RenderHandle RenderScheduler::start_preview(const RenderRequest& request, PlaybackContext context) {
    RenderRequest preview = request;
    preview.mode = RenderMode::Preview;
    return impl_->enqueue(std::move(preview), context);
}

UUID128 RenderScheduler::submit_operation(std::shared_ptr<OperationGraph> graph,
                                          OperationJobOptions options, UUID128 job_id) {
    return impl_->submit_operation(std::move(graph), std::move(options), job_id);
}

base::Status RenderScheduler::cancel_operation(const UUID128& job_id) {
    return impl_->cancel_operation(job_id);
}

ResourceAdmission& RenderScheduler::admission() {
    return impl_->admission;
}

const ResourceAdmission& RenderScheduler::admission() const {
    return impl_->admission;
}

}  // namespace rookie::nle
