#pragma once

#include <vector>

#include "error/result.h"
#include "graph/plan.h"

namespace rookie::nle {

struct GpuWorkBatch {
    std::vector<GpuWorkDesc> passes{};
};

[[nodiscard]] base::Result<GpuWorkBatch> aggregate_gpu_work(const ExecutionPlan& plan);

}  // namespace rookie::nle
