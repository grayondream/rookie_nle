#include "plugin/node_registry.h"

#include <gtest/gtest.h>

namespace rookie::nle {
namespace {

NodeDescriptor make_descriptor(std::string type_id, std::uint32_t version,
                               NodeTier tier = NodeTier::Render) {
    NodeDescriptor descriptor;
    descriptor.type_id = std::move(type_id);
    descriptor.version = version;
    descriptor.tier = tier;
    descriptor.display_name = descriptor.type_id;
    NodeSocketDescriptor input;
    input.name = "in";
    input.type = SocketType::Media;
    descriptor.inputs.push_back(input);
    NodeSocketDescriptor output;
    output.name = "out";
    output.type = SocketType::Media;
    descriptor.outputs.push_back(output);
    ParamDescriptor param;
    param.id = "amount";
    param.label = "Amount";
    param.type = ParamValueType::Float;
    param.default_value = 1.0F;
    descriptor.params.push_back(param);
    return descriptor;
}

TEST(NodeRegistryTest, RegistersAndResolvesLatestVersion) {
    NodeRegistry registry;
    EXPECT_TRUE(registry.register_descriptor(make_descriptor("test.node", 1)).ok());
    EXPECT_TRUE(registry.register_descriptor(make_descriptor("test.node", 2)).ok());

    auto latest = registry.descriptor("test.node");
    ASSERT_TRUE(latest.ok());
    EXPECT_EQ(latest.value().version, 2U);

    auto v1 = registry.descriptor("test.node", 1);
    ASSERT_TRUE(v1.ok());
    EXPECT_EQ(v1.value().version, 1U);

    auto v2 = registry.descriptor("test.node", 2);
    ASSERT_TRUE(v2.ok());
    EXPECT_EQ(v2.value().version, 2U);

    EXPECT_EQ(registry.descriptor("test.missing").status().code(),
              base::ErrorCode::kNotFound);
}

TEST(NodeRegistryTest, RejectsDuplicateTypeAndVersion) {
    NodeRegistry registry;
    ASSERT_TRUE(registry.register_descriptor(make_descriptor("test.node", 1)).ok());
    const base::Status duplicate = registry.register_descriptor(make_descriptor("test.node", 1));
    EXPECT_EQ(duplicate.code(), base::ErrorCode::kAlreadyExists);
}

TEST(NodeRegistryTest, RejectsInvalidDescriptor) {
    NodeRegistry registry;

    NodeDescriptor empty_type = make_descriptor("", 1);
    EXPECT_EQ(registry.register_descriptor(empty_type).code(),
              base::ErrorCode::kInvalidArgument);

    NodeDescriptor duplicate_port = make_descriptor("test.ports", 1);
    duplicate_port.inputs.push_back(duplicate_port.inputs.front());
    EXPECT_EQ(registry.register_descriptor(duplicate_port).code(),
              base::ErrorCode::kInvalidArgument);

    NodeDescriptor mismatch = make_descriptor("test.param", 1);
    mismatch.params.front().type = ParamValueType::String;
    EXPECT_EQ(registry.register_descriptor(mismatch).code(),
              base::ErrorCode::kInvalidArgument);
}

TEST(NodeRegistryTest, FiltersByTierAndRemovesPlugin) {
    NodeRegistry registry;
    ASSERT_TRUE(registry.register_descriptor(make_descriptor("builtin.render", 1),
                                             "builtin").ok());
    ASSERT_TRUE(registry.register_descriptor(
        make_descriptor("plugin.clip", 1, NodeTier::Clip), "p1").ok());
    ASSERT_TRUE(registry.register_descriptor(
        make_descriptor("plugin.task", 1, NodeTier::Processing), "p1").ok());

    const std::vector<NodeDescriptor> clips = registry.list(NodeTier::Clip);
    ASSERT_EQ(clips.size(), 1U);
    EXPECT_EQ(clips.front().type_id, "plugin.clip");

    registry.remove_plugin("p1");
    EXPECT_FALSE(registry.descriptor("plugin.clip").ok());
    EXPECT_FALSE(registry.descriptor("plugin.task").ok());
    EXPECT_TRUE(registry.descriptor("builtin.render").ok());
}

}  // namespace
}  // namespace rookie::nle
