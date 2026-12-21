#pragma once

#include <memory>
#include <vector>

#include "graph/edit_graph.h"
#include "graph/resource_lease.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct ExecutionPlan {
    TimelineVersion timeline_version{0};
    FrameRange output_range{0, 0};
    OutputSpec output_spec{};
    std::vector<NodeId> order{};
    std::vector<ResourceLease> leases{};
    std::shared_ptr<const EditGraph> graph{};
    std::uint64_t version{1};
};

}  // namespace rookie::nle
