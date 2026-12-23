#pragma once

#include <chrono>
#include <functional>
#include <memory>

#include "command/timeline_registry.h"
#include "graph/graph_builder.h"
#include "ops/operation.h"
#include "schedule/render_handle.h"
#include "schedule/resource_admission.h"
#include "schedule/session_pool.h"

namespace rookie::nle {

struct RenderSchedulerConfig {
    ResourceAdmissionConfig admission{};
    std::chrono::microseconds frame_delay{0};
};

struct OperationJobOptions {
    int priority{2};
    ProgressCallback on_progress{};
    std::function<void(const base::Status&)> on_finished{};
};

class RenderScheduler {
public:
    explicit RenderScheduler(std::shared_ptr<TimelineRegistry> registry = {},
                             GraphBuilderOptions builder_options = {},
                             RenderSchedulerConfig config = {},
                             DecoderSessionPool* session_pool = nullptr);
    ~RenderScheduler();

    RenderScheduler(const RenderScheduler&) = delete;
    RenderScheduler& operator=(const RenderScheduler&) = delete;

    [[nodiscard]] RenderHandle submit(const RenderRequest& request);
    [[nodiscard]] RenderHandle start_preview(const RenderRequest& request,
                                             PlaybackContext context);

    [[nodiscard]] UUID128 submit_operation(std::shared_ptr<OperationGraph> graph,
                                           OperationJobOptions options = {},
                                           UUID128 job_id = {});
    [[nodiscard]] base::Status cancel_operation(const UUID128& job_id);

    [[nodiscard]] ResourceAdmission& admission();
    [[nodiscard]] const ResourceAdmission& admission() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rookie::nle
