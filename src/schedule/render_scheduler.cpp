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

namespace rookie::nle {
namespace {

struct DedupeKey {
    TimelineVersion version{0};
    FrameRange range{0, 0};
    OutputSpec output{};
    RenderMode mode{RenderMode::Preview};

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
        return static_cast<std::size_t>(hasher.finish().hi);
    }
};

DedupeKey dedupe_key(const RenderRequest& request) {
    return DedupeKey{request.timeline_version, request.range, request.output, request.mode};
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

    base::Status write(FrameNumber frame, const FrameData& data,
                       const OutputSpec& spec) override {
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

}  // namespace

struct RenderScheduler::Impl {
    std::shared_ptr<TimelineRegistry> registry;
    PlanCompiler compiler;
    ResourceAdmission admission;
    RenderSchedulerConfig config;
    DecoderSessionPool* session_pool{nullptr};

    mutable std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::vector<std::shared_ptr<RenderJobState>> queue;
    std::unordered_map<DedupeKey, std::shared_ptr<RenderJobState>, DedupeKeyHash> inflight;
    std::shared_ptr<RenderJobState> active_job;
    bool stop{false};
    std::uint64_t sequence{0};
    std::thread worker;

    Impl(std::shared_ptr<TimelineRegistry> registry_in, GraphBuilderOptions builder_options,
         RenderSchedulerConfig config_in, DecoderSessionPool* pool)
        : registry(std::move(registry_in)),
          compiler(std::move(builder_options)),
          admission(config_in.admission),
          config(config_in),
          session_pool(pool),
          worker([this]() { worker_loop(); }) {}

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
        }
        queue_cv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        std::vector<std::shared_ptr<RenderJobState>> remaining;
        {
            const std::lock_guard<std::mutex> lock(queue_mutex);
            remaining.swap(queue);
            inflight.clear();
        }
        for (const auto& job : remaining) {
            const std::lock_guard<std::mutex> lock(job->mutex);
            job->done = true;
            job->state = ProgressState::Cancelled;
            job->report.cancelled = true;
            job->cv.notify_all();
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
            progress.frame = job->last_rendered >= 0 ? job->last_rendered
                                                     : job->range.start;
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
            auto compiled = compiler.compile_cached(*snapshot.value(), request.range,
                                                    request.output);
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
                    job->cv.wait(lock, [&job]() {
                        return !job->paused || job->cancel_requested;
                    });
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
                        } else if (clock_frame < range.start ||
                                   clock_frame <= job->last_rendered) {
                            lock.unlock();
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                            continue;
                        } else {
                            frame = clock_frame;
                            if (job->last_rendered >= range.start &&
                                clock_frame > job->last_rendered + 1) {
                                job->report.skipped_frames +=
                                    clock_frame - job->last_rendered - 1;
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
                const auto deadline = std::chrono::steady_clock::now() +
                                      admission.config().queue_timeout;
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
                                 GraphBuilderOptions builder_options,
                                 RenderSchedulerConfig config, DecoderSessionPool* session_pool)
    : impl_(std::make_unique<Impl>(std::move(registry), std::move(builder_options),
                                   std::move(config), session_pool)) {}

RenderScheduler::~RenderScheduler() = default;

RenderHandle RenderScheduler::submit(const RenderRequest& request) {
    return impl_->enqueue(request, PlaybackContext{});
}

RenderHandle RenderScheduler::start_preview(const RenderRequest& request,
                                            PlaybackContext context) {
    RenderRequest preview = request;
    preview.mode = RenderMode::Preview;
    return impl_->enqueue(std::move(preview), context);
}

ResourceAdmission& RenderScheduler::admission() {
    return impl_->admission;
}

const ResourceAdmission& RenderScheduler::admission() const {
    return impl_->admission;
}

}  // namespace rookie::nle
