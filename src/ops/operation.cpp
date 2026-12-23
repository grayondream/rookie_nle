#include "ops/operation.h"

#include <algorithm>
#include <queue>
#include <unordered_set>

namespace rookie::nle {
namespace {

struct UUID128Less {
    bool operator()(const UUID128& lhs, const UUID128& rhs) const noexcept {
        return lhs.hi != rhs.hi ? lhs.hi < rhs.hi : lhs.lo < rhs.lo;
    }
};

}  // namespace

base::Status OperationGraph::add_node(std::shared_ptr<OperationNode> node) {
    if (node == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "operation node is null");
    }
    const NodeId id = node->id();
    if (id.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "operation node id is nil");
    }
    if (nodes_.contains(id)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "operation node already exists");
    }
    nodes_.emplace(id, std::move(node));
    insertion_order_.push_back(id);
    return base::Status::success();
}

base::Status OperationGraph::connect(const NodeId& from, const NodeId& to) {
    if (!nodes_.contains(from) || !nodes_.contains(to)) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "operation graph endpoint is missing");
    }
    if (from == to) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "operation graph self edge is invalid");
    }
    edges_[from].push_back(to);
    incoming_[to].push_back(from);
    return base::Status::success();
}

base::Result<std::vector<NodeId>> OperationGraph::topological_order() const {
    std::unordered_map<NodeId, int, UUID128Hash> indegree;
    for (const NodeId& id : insertion_order_) {
        indegree.emplace(id, 0);
    }
    for (const auto& [from, targets] : edges_) {
        (void)from;
        for (const NodeId& target : targets) {
            ++indegree[target];
        }
    }
    auto compare = [this](const NodeId& lhs, const NodeId& rhs) {
        const auto left = std::find(insertion_order_.begin(), insertion_order_.end(), lhs);
        const auto right = std::find(insertion_order_.begin(), insertion_order_.end(), rhs);
        return left > right;
    };
    std::priority_queue<NodeId, std::vector<NodeId>, decltype(compare)> ready(compare);
    for (const NodeId& id : insertion_order_) {
        if (indegree[id] == 0) {
            ready.push(id);
        }
    }
    std::vector<NodeId> order;
    order.reserve(nodes_.size());
    while (!ready.empty()) {
        const NodeId id = ready.top();
        ready.pop();
        order.push_back(id);
        const auto iterator = edges_.find(id);
        if (iterator == edges_.end()) {
            continue;
        }
        for (const NodeId& target : iterator->second) {
            if (--indegree[target] == 0) {
                ready.push(target);
            }
        }
    }
    if (order.size() != nodes_.size()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "operation graph contains a cycle");
    }
    return order;
}

base::Status OperationGraph::validate() const {
    if (nodes_.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "operation graph is empty");
    }
    auto order = topological_order();
    if (!order.ok()) {
        return order.status();
    }
    return base::Status::success();
}

base::Status OperationGraph::run(OperationContext& context) const {
    const base::Status validation = validate();
    if (!validation.ok()) {
        return validation;
    }
    auto order = topological_order();
    if (!order.ok()) {
        return order.status();
    }
    for (const NodeId& id : order.value()) {
        if (context.cancelled()) {
            return base::Status::error(base::ErrorCode::kCancelled,
                                       "operation graph cancelled");
        }
        const auto iterator = nodes_.find(id);
        if (iterator == nodes_.end()) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "operation node disappeared during execution");
        }
        const base::Status status = iterator->second->execute(context);
        if (!status.ok()) {
            return status;
        }
    }
    return base::Status::success();
}

}  // namespace rookie::nle
