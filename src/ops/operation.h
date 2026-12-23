#pragma once

#include <any>
#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/uuid.h"
#include "error/result.h"
#include "graph/node.h"

namespace rookie::nle {

enum class OperationResource : std::uint64_t {
    None = 0,
    Cpu = 1ULL << 0,
    Gpu = 1ULL << 1,
    Decoder = 1ULL << 2,
    Encoder = 1ULL << 3,
    Infer = 1ULL << 4,
    Io = 1ULL << 5,
};

inline constexpr std::uint64_t operation_resources(std::initializer_list<OperationResource> items) {
    std::uint64_t mask = 0;
    for (const OperationResource item : items) {
        mask |= static_cast<std::uint64_t>(item);
    }
    return mask;
}

struct OperationPortDesc {
    std::string name{};
    std::string data_type{};
};

struct OperationNodeDescriptor {
    std::string stable_type{};
    std::vector<OperationPortDesc> inputs{};
    std::vector<OperationPortDesc> outputs{};
    std::uint64_t resources{0};
    std::string cache_key{};
    bool range_analysis{false};
    bool stateful{false};
};

struct OperationContext {
    std::atomic<bool> cancel_requested{false};
    std::function<bool()> cancel_check{};
    ProgressCallback on_progress{};
    std::unordered_map<std::string, std::any> outputs{};

    [[nodiscard]] bool cancelled() const noexcept {
        return cancel_requested.load() || (cancel_check && cancel_check());
    }

    void report(ProgressState state, FrameNumber frame, FrameNumber total,
                std::string message = {}) const {
        if (on_progress) {
            on_progress(Progress{state, frame, total, std::move(message)});
        }
    }
};

class OperationNode {
public:
    explicit OperationNode(NodeId id) : id_(id) {}
    virtual ~OperationNode() = default;

    [[nodiscard]] NodeId id() const noexcept {
        return id_;
    }
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual OperationNodeDescriptor descriptor() const {
        OperationNodeDescriptor result;
        result.stable_type = std::string(type_name());
        return result;
    }
    virtual base::Status execute(OperationContext& context) = 0;

private:
    NodeId id_{};
};

class OperationGraph {
public:
    base::Status add_node(std::shared_ptr<OperationNode> node);
    base::Status connect(const NodeId& from, const NodeId& to);
    [[nodiscard]] base::Result<std::vector<NodeId>> topological_order() const;
    [[nodiscard]] base::Status validate() const;
    base::Status run(OperationContext& context) const;

    [[nodiscard]] std::size_t node_count() const noexcept {
        return nodes_.size();
    }

private:
    std::unordered_map<NodeId, std::shared_ptr<OperationNode>, UUID128Hash> nodes_{};
    std::unordered_map<NodeId, std::vector<NodeId>, UUID128Hash> edges_{};
    std::unordered_map<NodeId, std::vector<NodeId>, UUID128Hash> incoming_{};
    std::vector<NodeId> insertion_order_{};
};

}  // namespace rookie::nle
