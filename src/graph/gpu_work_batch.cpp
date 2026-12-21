#include "graph/gpu_work_batch.h"

namespace rookie::nle {

base::Result<GpuWorkBatch> aggregate_gpu_work(const ExecutionPlan& plan) {
    if (!plan.graph) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "execution plan has no graph");
    }
    GpuWorkBatch batch;
    batch.passes.reserve(plan.order.size());
    for (const NodeId& id : plan.order) {
        const auto node = plan.graph->find_node(id);
        if (!node) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "plan node is missing: {}", id.to_string());
        }
        GpuWorkDesc work = node->gpu_work();
        for (const ResourceSlot& slot : work.inputs) {
            if (slot.is_nil()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "node {} declares a nil input slot",
                                            id.to_string());
            }
        }
        for (const ResourceSlot& slot : work.outputs) {
            if (slot.is_nil()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "node {} declares a nil output slot",
                                            id.to_string());
            }
        }
        batch.passes.push_back(std::move(work));
    }
    return batch;
}

}  // namespace rookie::nle
