#include "graph/edit_graph.h"

#include <algorithm>
#include <set>

namespace rookie::nle {
namespace {

struct UUID128Less {
    bool operator()(const UUID128& lhs, const UUID128& rhs) const noexcept {
        return lhs.hi != rhs.hi ? lhs.hi < rhs.hi : lhs.lo < rhs.lo;
    }
};

}  // namespace

base::Status EditGraph::add_node(NodePtr node) {
    if (!node) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "node is null");
    }
    const NodeId id = node->id();
    if (id.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "node id is nil");
    }
    if (nodes_.contains(id)) {
        return base::Status::errorf(base::ErrorCode::kAlreadyExists, "node already exists: {}",
                                    id.to_string());
    }
    nodes_.emplace(id, std::move(node));
    return base::Status::success();
}

base::Status EditGraph::connect(const NodeId& from_node, int from_port, const NodeId& to_node,
                                int to_port) {
    const auto from = nodes_.find(from_node);
    const auto to = nodes_.find(to_node);
    if (from == nodes_.end() || to == nodes_.end()) {
        return base::Status::error(base::ErrorCode::kNotFound, "connect endpoint not found");
    }
    if (from_port < 0 || from_port >= from->second->output_count()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "source port out of range");
    }
    if (to_port < 0 || to_port >= to->second->input_count()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "target port out of range");
    }
    if (from_node == to_node) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "self connection is invalid");
    }
    const PortDesc source_desc = from->second->output_desc(from_port);
    const PortDesc target_desc = to->second->input_desc(to_port);
    if (!source_desc.compatible_with(target_desc)) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "port format mismatch between {} and {}", from_node.to_string(),
                                    to_node.to_string());
    }
    base::Status status = to->second->bind_input(to_port, ResourceSlot{from_node, from_port});
    if (!status.ok()) {
        return status;
    }
    out_edges_[from_node].push_back(to_node);
    in_edges_[to_node].push_back(from_node);
    return base::Status::success();
}

base::Result<std::vector<NodeId>> EditGraph::topological_order() const {
    std::unordered_map<NodeId, std::size_t, UUID128Hash> indegree;
    indegree.reserve(nodes_.size());
    for (const auto& [id, node] : nodes_) {
        (void)node;
        indegree[id] = in_edges_.contains(id) ? in_edges_.at(id).size() : 0;
    }
    std::set<NodeId, UUID128Less> ready;
    for (const auto& [id, degree] : indegree) {
        if (degree == 0) {
            ready.insert(id);
        }
    }
    std::vector<NodeId> order;
    order.reserve(nodes_.size());
    while (!ready.empty()) {
        const NodeId current = *ready.begin();
        ready.erase(ready.begin());
        order.push_back(current);
        const auto edges = out_edges_.find(current);
        if (edges == out_edges_.end()) {
            continue;
        }
        for (const NodeId& next : edges->second) {
            auto& degree = indegree[next];
            if (degree > 0) {
                --degree;
            }
            if (degree == 0) {
                ready.insert(next);
            }
        }
    }
    if (order.size() != nodes_.size()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render graph contains a cycle");
    }
    return order;
}

base::Status EditGraph::validate() const {
    for (const auto& [id, node] : nodes_) {
        (void)id;
        const std::vector<ResourceSlot> slots = node->input_slots();
        for (int port = 0; port < node->input_count(); ++port) {
            const ResourceSlot slot = slots[static_cast<std::size_t>(port)];
            if (slot.is_nil()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "node {} input {} is not connected",
                                            node->id().to_string(), port);
            }
            const auto upstream = nodes_.find(slot.node);
            if (upstream == nodes_.end()) {
                return base::Status::errorf(base::ErrorCode::kNotFound,
                                            "node {} input {} references missing node {}",
                                            node->id().to_string(), port,
                                            slot.node.to_string());
            }
            if (slot.port < 0 || slot.port >= upstream->second->output_count()) {
                return base::Status::error(base::ErrorCode::kInvalidArgument,
                                           "upstream output port out of range");
            }
            if (!upstream->second->output_desc(slot.port)
                     .compatible_with(node->input_desc(port))) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "incompatible port format on node {} port {}",
                                            node->id().to_string(), port);
            }
        }
    }
    auto order = topological_order();
    if (!order.ok()) {
        return order.status();
    }
    return base::Status::success();
}

void EditGraph::reset_all() {
    for (auto& [id, node] : nodes_) {
        (void)id;
        node->reset();
    }
}

EditGraph::NodePtr EditGraph::find_node(const NodeId& id) const {
    const auto iterator = nodes_.find(id);
    if (iterator == nodes_.end()) {
        return nullptr;
    }
    return iterator->second;
}

const std::vector<NodeId>& EditGraph::out_edges(const NodeId& id) const {
    const auto iterator = out_edges_.find(id);
    return iterator == out_edges_.end() ? empty_edges_ : iterator->second;
}

const std::vector<NodeId>& EditGraph::in_edges(const NodeId& id) const {
    const auto iterator = in_edges_.find(id);
    return iterator == in_edges_.end() ? empty_edges_ : iterator->second;
}

}  // namespace rookie::nle
