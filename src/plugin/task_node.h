#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "error/result.h"
#include "nle/types.h"
#include "timeline/effect.h"

namespace rookie::nle {

struct TaskArtifact {
    std::string schema{};
    std::vector<std::uint8_t> bytes{};
};

struct TaskExecutionContext {
    NodeId id{};
    std::string type_id{};
    std::uint32_t type_version{1};
    ParamSet params{};
    FrameRange range{};
    std::vector<TaskArtifact> inputs{};
    std::function<void(ProgressState, FrameNumber, FrameNumber, std::string)> on_progress{};
    std::function<bool()> cancelled{};
};

class TaskNode {
   public:
    virtual ~TaskNode() = default;
    virtual base::Status execute(const TaskExecutionContext& context, TaskArtifact& output) = 0;
    virtual void cancel() {}
};

}  // namespace rookie::nle
