#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "ops/operation.h"

namespace rookie::nle {
namespace {

class RecordingNode : public OperationNode {
public:
    RecordingNode(NodeId id, std::shared_ptr<std::vector<std::string>> log, std::string label,
                  bool fail = false)
        : OperationNode(id), log_(std::move(log)), label_(std::move(label)), fail_(fail) {}

    std::string_view type_name() const noexcept override {
        return "recording";
    }

    base::Status execute(OperationContext&) override {
        log_->push_back(label_);
        if (fail_) {
            return base::Status::error(base::ErrorCode::kInternal, "node failed");
        }
        return base::Status::success();
    }

private:
    std::shared_ptr<std::vector<std::string>> log_;
    std::string label_;
    bool fail_{false};
};

TEST(OperationGraphTest, ExecutesNodesInDependencyOrder) {
    auto log = std::make_shared<std::vector<std::string>>();
    const NodeId a = generate_uuid_v7();
    const NodeId b = generate_uuid_v7();
    const NodeId c = generate_uuid_v7();
    OperationGraph graph;
    ASSERT_TRUE(graph.add_node(std::make_shared<RecordingNode>(a, log, "a")).ok());
    ASSERT_TRUE(graph.add_node(std::make_shared<RecordingNode>(b, log, "b")).ok());
    ASSERT_TRUE(graph.add_node(std::make_shared<RecordingNode>(c, log, "c")).ok());
    ASSERT_TRUE(graph.connect(a, c).ok());
    ASSERT_TRUE(graph.connect(b, c).ok());
    OperationContext context;
    ASSERT_TRUE(graph.run(context).ok());
    ASSERT_EQ(log->size(), 3U);
    EXPECT_EQ((*log)[2], "c");
}

TEST(OperationGraphTest, PropagatesFailureAndCancellation) {
    auto log = std::make_shared<std::vector<std::string>>();
    const NodeId a = generate_uuid_v7();
    const NodeId b = generate_uuid_v7();
    OperationGraph graph;
    ASSERT_TRUE(graph.add_node(std::make_shared<RecordingNode>(a, log, "a", true)).ok());
    ASSERT_TRUE(graph.add_node(std::make_shared<RecordingNode>(b, log, "b")).ok());
    ASSERT_TRUE(graph.connect(a, b).ok());
    OperationContext context;
    const auto failed = graph.run(context);
    ASSERT_FALSE(failed.ok());
    ASSERT_EQ(log->size(), 1U);

    OperationContext cancelled;
    cancelled.cancel_requested.store(true);
    const auto status = graph.run(cancelled);
    EXPECT_EQ(status.code(), base::ErrorCode::kCancelled);
}

}  // namespace
}  // namespace rookie::nle
