#pragma once

#include <memory>
#include <unordered_map>
#include <vector>

#include "error/status.h"
#include "graph/node.h"

namespace rookie::nle {

class EditGraph {
public:
    using NodePtr = std::shared_ptr<INode>;
    using NodeMap = std::unordered_map<NodeId, NodePtr, UUID128Hash>;

    base::Status add_node(NodePtr node);
    base::Status connect(const NodeId& from_node, int from_port, const NodeId& to_node,
                         int to_port);
    [[nodiscard]] base::Result<std::vector<NodeId>> topological_order() const;
    [[nodiscard]] base::Status validate() const;
    void reset_all();

    [[nodiscard]] NodePtr find_node(const NodeId& id) const;
    [[nodiscard]] std::size_t node_count() const noexcept {
        return nodes_.size();
    }
    [[nodiscard]] const NodeMap& nodes() const noexcept {
        return nodes_;
    }
    [[nodiscard]] const std::vector<NodeId>& out_edges(const NodeId& id) const;
    [[nodiscard]] const std::vector<NodeId>& in_edges(const NodeId& id) const;

private:
    NodeMap nodes_{};
    std::unordered_map<NodeId, std::vector<NodeId>, UUID128Hash> out_edges_{};
    std::unordered_map<NodeId, std::vector<NodeId>, UUID128Hash> in_edges_{};
    std::vector<NodeId> empty_edges_{};
};

}  // namespace rookie::nle
