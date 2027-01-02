#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>

#include "nle/nle.h"
#include "plugin/builtins.h"
#include "plugin/node_registry.h"

namespace rookie::nle {
std::unique_ptr<ClipCompiler> make_media_clip_compiler();
namespace {

ClipCompileContext make_context(const Timeline& timeline, const Clip& clip) {
    ClipCompileContext context{timeline,
                               clip,
                               FrameRange{0, 10},
                               OutputSpec{},
                               FrameMapper{},
                               ProxyMode::Original,
                               FrameMapping::Policy::Nearest,
                               std::filesystem::path{},
                               {}};
    return context;
}

TEST(ClipCompilerTest, MediaClipCompilesToSourceAndDecoder) {
    auto registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*registry);
    auto compiler = registry->create_clip_compiler("rookie.clip.media");
    ASSERT_TRUE(compiler.ok()) << compiler.status().message();

    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Clip clip;
    clip.id = generate_uuid_v7();
    clip.source_type_id = "rookie.clip.media";
    clip.source_range = FrameRange{12, 30};
    clip.timeline_range = FrameRange{4, 30};
    clip.speed = Rational{3, 2};
    auto context = make_context(timeline, clip);
    auto result = compiler.value()->compile(context);
    ASSERT_TRUE(result.ok()) << result.status().message();
    const ClipCompileResult& compiled = result.value();
    ASSERT_EQ(compiled.nodes.size(), 2U);
    EXPECT_EQ(compiled.nodes[0].type_id, "rookie.render.clip_source");
    EXPECT_EQ(compiled.nodes[1].type_id, "rookie.render.decoder");
    ASSERT_EQ(compiled.nodes[1].inputs.size(), 1U);
    EXPECT_EQ(compiled.nodes[1].inputs[0].node, compiled.nodes[0].id);
    EXPECT_EQ(compiled.nodes[1].inputs[0].port, 0);
    EXPECT_EQ(compiled.root.node, compiled.nodes[1].id);
    EXPECT_EQ(compiled.root.port, 0);
    EXPECT_TRUE(compiled.nodes[0].params.contains("media_path"));
    EXPECT_TRUE(compiled.nodes[0].params.contains("source_start"));
    EXPECT_TRUE(compiled.nodes[1].params.contains("speed_num"));
    ASSERT_TRUE(compiled.nodes[0].active_range.has_value());
    EXPECT_EQ(*compiled.nodes[0].active_range, clip.timeline_range);
}

TEST(ClipCompilerTest, MissingClipCompilerReturnsNotFound) {
    auto registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*registry);
    const auto missing = registry->create_clip_compiler("vendor.missing.clip");
    EXPECT_FALSE(missing.ok());
    EXPECT_EQ(missing.status().code(), base::ErrorCode::kNotFound);

    NodeDescriptor descriptor;
    descriptor.type_id = "vendor.clip.nodecompiler";
    descriptor.version = 1;
    descriptor.tier = NodeTier::Clip;
    descriptor.display_name = "No Compiler";
    ASSERT_TRUE(registry->register_descriptor(descriptor).ok());
    const auto absent = registry->create_clip_compiler("vendor.clip.nodecompiler");
    EXPECT_FALSE(absent.ok());
    EXPECT_EQ(absent.status().code(), base::ErrorCode::kNotFound);
}

TEST(ClipCompilerTest, NestedUsesCompileNestedCallback) {
    auto registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*registry);
    auto compiler = registry->create_clip_compiler("rookie.clip.nested_timeline");
    ASSERT_TRUE(compiler.ok()) << compiler.status().message();

    Timeline timeline;
    Clip clip;
    clip.id = generate_uuid_v7();
    const TimelineId inner = generate_uuid_v7();
    clip.source = NestedTimeline{inner};
    clip.source_type_id = "rookie.clip.nested_timeline";
    auto context = make_context(timeline, clip);
    context.project_range = FrameRange{7, 13};
    context.mapper.append_rate(Rational{24, 1}, Rational{30, 1}, FrameMapping::Policy::Repeat);
    const NodeId root_node = generate_uuid_v7();
    bool called = false;
    TimelineId received_id{};
    FrameRange received_range{};
    std::vector<FrameMapStep> received_steps;
    context.compile_nested = [&](TimelineId id, FrameRange range, FrameMapper mapper) {
        called = true;
        received_id = id;
        received_range = range;
        received_steps = mapper.steps();
        return base::Result<ResourceSlot>(ResourceSlot{root_node, 2});
    };
    auto result = compiler.value()->compile(context);
    ASSERT_TRUE(result.ok()) << result.status().message();
    EXPECT_TRUE(called);
    EXPECT_EQ(received_id, inner);
    EXPECT_EQ(received_range, (FrameRange{7, 13}));
    ASSERT_EQ(received_steps.size(), 1U);
    EXPECT_EQ(received_steps.front().src_rate, (Rational{24, 1}));
    EXPECT_EQ(received_steps.front().dst_rate, (Rational{30, 1}));
    EXPECT_EQ(result.value().root.node, root_node);
    EXPECT_EQ(result.value().root.port, 2);
    EXPECT_TRUE(result.value().nodes.empty());
}

TEST(ClipCompilerTest, RegisterClipFactoryValidatesDescriptorAndDuplicates) {
    NodeRegistry registry;
    NodeDescriptor render;
    render.type_id = "test.render";
    render.version = 1;
    render.tier = NodeTier::Render;
    ASSERT_TRUE(registry.register_descriptor(render).ok());
    EXPECT_FALSE(registry.register_clip_factory("test.render", 1, &make_media_clip_compiler).ok());
    NodeDescriptor clip = render;
    clip.type_id = "test.clip";
    clip.tier = NodeTier::Clip;
    ASSERT_TRUE(registry.register_descriptor(clip).ok());
    ASSERT_TRUE(registry.register_clip_factory("test.clip", 1, &make_media_clip_compiler).ok());
    const auto duplicate =
        registry.register_clip_factory("test.clip", 1, &make_media_clip_compiler);
    EXPECT_FALSE(duplicate.ok());
    EXPECT_EQ(duplicate.code(), base::ErrorCode::kAlreadyExists);
}

}  // namespace
}  // namespace rookie::nle
