#include "plugin/plugin_task_node.h"

#include <cstdlib>
#include <vector>

namespace rookie::nle {
namespace {
int32_t task_is_cancelled(void* user) {
    const auto* flag = static_cast<const std::atomic<bool>*>(user);
    return flag != nullptr && flag->load() ? 1 : 0;
}
void task_progress(void* user, int32_t state, int64_t frame, int64_t total, const char* message) {
    auto* callback = static_cast<
        const std::function<void(ProgressState, FrameNumber, FrameNumber, std::string)>*>(user);
    if (callback != nullptr && *callback) {
        std::string text = message != nullptr ? std::string(message) : std::string{};
        (*callback)(static_cast<ProgressState>(state), static_cast<FrameNumber>(frame),
                    static_cast<FrameNumber>(total), std::move(text));
    }
}
}  // namespace

PluginTaskNode::PluginTaskNode(std::string type_id, std::uint32_t type_version, RookieTaskOpsC ops)
    : type_id_(std::move(type_id)), type_version_(type_version), ops_(ops) {}

PluginTaskNode::~PluginTaskNode() {
    if (handle_ != nullptr && ops_.destroy != nullptr) {
        ops_.destroy(handle_);
    }
}

base::Status PluginTaskNode::execute(const TaskExecutionContext& context, TaskArtifact& output) {
    if (cancelled_.load() || (context.cancelled && context.cancelled())) {
        return base::Status::error(base::ErrorCode::kCancelled, "task cancelled");
    }
    if (ops_.execute == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "plugin task ops are incomplete: " + type_id_);
    }
    if (handle_ == nullptr && ops_.create != nullptr) {
        handle_ = ops_.create();
        if (handle_ == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "plugin task create failed: " + type_id_);
        }
    }
    std::vector<RookieArtifactC> inputs;
    inputs.reserve(context.inputs.size());
    for (const TaskArtifact& artifact : context.inputs) {
        RookieArtifactC input{};
        input.schema = artifact.schema.c_str();
        input.bytes = artifact.bytes.empty() ? nullptr : artifact.bytes.data();
        input.size = artifact.bytes.size();
        inputs.push_back(input);
    }
    RookieArtifactC result{};
    RookieTaskExecC exec{};
    exec.range_start = context.range.start;
    exec.range_duration = context.range.duration;
    exec.inputs = inputs.empty() ? nullptr : inputs.data();
    exec.input_count = static_cast<std::uint32_t>(inputs.size());
    exec.output = &result;
    exec.on_progress = &task_progress;
    exec.progress_user =
        context.on_progress
            ? static_cast<void*>(
                  const_cast<
                      std::function<void(ProgressState, FrameNumber, FrameNumber, std::string)>*>(
                      &context.on_progress))
            : nullptr;
    exec.is_cancelled = &task_is_cancelled;
    exec.cancel_user = const_cast<std::atomic<bool>*>(&cancelled_);
    const std::int32_t code = ops_.execute(handle_, &exec);
    const auto release_result = [this, &result]() {
        if (result.bytes != nullptr && ops_.free_buffer != nullptr) {
            ops_.free_buffer(const_cast<std::uint8_t*>(result.bytes));
            result.bytes = nullptr;
            result.size = 0;
        }
    };
    if (code != 0) {
        release_result();
        if (cancelled_.load() || code == 2) {
            return base::Status::error(base::ErrorCode::kCancelled, "task cancelled");
        }
        return base::Status::error(base::ErrorCode::kInternal,
                                   "plugin task execute failed: " + type_id_);
    }
    if (result.schema != nullptr) {
        output.schema = result.schema;
    }
    if (result.bytes != nullptr && result.size > 0) {
        output.bytes.assign(result.bytes, result.bytes + result.size);
    }
    release_result();
    return base::Status::success();
}

void PluginTaskNode::cancel() {
    cancelled_.store(true);
    if (handle_ != nullptr && ops_.cancel != nullptr) {
        ops_.cancel(handle_);
    }
}

}  // namespace rookie::nle
