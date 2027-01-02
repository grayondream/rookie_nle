#include "graph/node_group_compiler.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "core/uuid.h"
#include "graph/convert_node.h"
#include "graph/graph_builder.h"
#include "graph/render_node_adapter.h"
#include "plugin/builtins.h"
#include "plugin/plugin_loader.h"

namespace rookie::nle {
namespace {

Timeline make_timeline() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    return timeline;
}

Clip make_clip() {
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "missing.mp4";
    media.resolution = {32, 18};
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 10};
    clip.timeline_range = FrameRange{0, 10};
    return clip;
}

Effect add_group_effect(Clip& clip, const NodeGroup& group) {
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Custom;
    effect.type_id = group.asset_id;
    effect.node_group_id = group.id.to_string();
    clip.effects.push_back(effect);
    return effect;
}

NodeGroup make_group(const std::string& type, float amount) {
    NodeGroup group;
    group.id = generate_uuid_v7();
    group.asset_id = type;
    GraphNode input;
    input.id = generate_uuid_v7();
    input.type = "group_input";
    input.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphNode effect;
    effect.id = generate_uuid_v7();
    effect.type = type;
    effect.inputs = {GraphSocket{"In", SocketType::Media, false}};
    effect.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphParam param;
    param.id = "amount";
    param.value = amount;
    effect.params = {param};
    GraphNode output;
    output.id = generate_uuid_v7();
    output.type = "group_output";
    output.inputs = {GraphSocket{"In", SocketType::Media, false}};
    group.nodes = {input, effect, output};
    group.links = {GraphLink{input.id, 0, effect.id, 0, SocketType::Media},
                   GraphLink{effect.id, 0, output.id, 0, SocketType::Media}};
    return group;
}

GraphBuilderOptions options(std::shared_ptr<NodeRegistry> registry) {
    GraphBuilderOptions result;
    result.registry = std::move(registry);
    return result;
}

OutputSpec output_spec() {
    OutputSpec spec;
    spec.resolution = {32, 18};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

std::filesystem::path find_plugin() {
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator
             iterator(std::filesystem::current_path() / "build",
                      std::filesystem::directory_options::skip_permission_denied, error),
         end;
         !error && iterator != end; iterator.increment(error)) {
        if (iterator->is_regular_file(error) && !error &&
            iterator->path().filename() == "librookie_nle_test_plugin.so") {
            return iterator->path();
        }
    }
    return {};
}

TEST(NodeGroupCompilerTest, ExpandsGroupWithGrayscaleNode) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip();
    NodeGroup group = make_group("rookie.render.effect.grayscale", 1.0F);
    add_group_effect(clip, group);
    ASSERT_TRUE(timeline.add_clip(track.id, clip).ok());
    timeline.node_groups.push_back(group);

    GraphBuilder builder(options(default_builtin_node_registry()));
    auto built = builder.build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_TRUE(built.ok()) << built.status().message();
    bool found = false;
    for (const auto& [id, node] : built.value()->nodes()) {
        (void)id;
        auto adapter = std::dynamic_pointer_cast<RenderNodeAdapter>(node);
        if (adapter != nullptr && adapter->render_type_id() == "rookie.render.effect.grayscale") {
            found = true;
        }
    }
    EXPECT_TRUE(found);
    EXPECT_TRUE(built.value()->validate().ok());
}

TEST(NodeGroupCompilerTest, MissingGroupAndUnknownNodeTypeFail) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip();
    Effect missing;
    missing.id = generate_uuid_v7();
    missing.type = EffectType::Custom;
    missing.node_group_id = generate_uuid_v7().to_string();
    clip.effects.push_back(missing);
    ASSERT_TRUE(timeline.add_clip(track.id, clip).ok());
    GraphBuilder builder(options(default_builtin_node_registry()));
    auto built = builder.build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_FALSE(built.ok());
    EXPECT_EQ(built.status().code(), base::ErrorCode::kNotFound);

    Timeline unknown_timeline = make_timeline();
    Track unknown_track;
    unknown_track.id = generate_uuid_v7();
    unknown_track.kind = TrackKind::Video;
    ASSERT_TRUE(unknown_timeline.add_track(unknown_track).ok());
    Clip unknown_clip = make_clip();
    NodeGroup group = make_group("vendor.unknown.effect", 1.0F);
    add_group_effect(unknown_clip, group);
    ASSERT_TRUE(unknown_timeline.add_clip(unknown_track.id, unknown_clip).ok());
    unknown_timeline.node_groups.push_back(group);
    auto failed = builder.build(unknown_timeline, FrameRange{0, 5}, output_spec());
    ASSERT_FALSE(failed.ok());
    EXPECT_EQ(failed.status().code(), base::ErrorCode::kNotFound);
    EXPECT_NE(failed.status().message().find("vendor.unknown.effect"), std::string::npos);
}

TEST(NodeGroupCompilerTest, RejectsCycleAndPortMismatch) {
    auto registry = default_builtin_node_registry();
    NodeGroupCompiler compiler(registry);
    EditGraph graph;
    const PortDesc desc{};

    NodeGroup cycle;
    cycle.id = generate_uuid_v7();
    GraphNode a;
    a.id = generate_uuid_v7();
    a.type = "rookie.render.effect.grayscale";
    a.inputs = {GraphSocket{"In", SocketType::Media, false}};
    a.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphNode b = a;
    b.id = generate_uuid_v7();
    cycle.nodes = {a, b};
    cycle.links = {GraphLink{a.id, 0, b.id, 0, SocketType::Media},
                   GraphLink{b.id, 0, a.id, 0, SocketType::Media}};
    const ResourceSlot input{generate_uuid_v7(), 0};
    auto cyclic = compiler.compile_effect(cycle, input, desc, desc, {}, graph);
    ASSERT_FALSE(cyclic.ok());
    EXPECT_EQ(cyclic.status().code(), base::ErrorCode::kInvalidArgument);

    NodeGroup mismatch;
    mismatch.id = generate_uuid_v7();
    GraphNode input_node;
    input_node.id = generate_uuid_v7();
    input_node.type = "group_input";
    input_node.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphNode bad;
    bad.id = generate_uuid_v7();
    bad.type = "rookie.render.effect.grayscale";
    bad.inputs = {GraphSocket{"In", SocketType::Float, false}};
    bad.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphNode output_node;
    output_node.id = generate_uuid_v7();
    output_node.type = "group_output";
    output_node.inputs = {GraphSocket{"In", SocketType::Media, false}};
    mismatch.nodes = {input_node, bad, output_node};
    mismatch.links = {GraphLink{input_node.id, 0, bad.id, 0, SocketType::Media},
                      GraphLink{bad.id, 0, output_node.id, 0, SocketType::Media}};
    auto mismatched = compiler.compile_effect(mismatch, input, desc, desc, {}, graph);
    ASSERT_FALSE(mismatched.ok());
    EXPECT_EQ(mismatched.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(NodeGroupCompilerTest, IgnoresDanglingUnreachableNodes) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip();
    NodeGroup group = make_group("rookie.render.effect.grayscale", 1.0F);
    GraphNode dangling;
    dangling.id = generate_uuid_v7();
    dangling.type = "vendor.dead.unknown";
    dangling.inputs = {GraphSocket{"In", SocketType::Media, false}};
    dangling.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    group.nodes.push_back(dangling);
    group.links.push_back(GraphLink{group.nodes[1].id, 0, dangling.id, 0, SocketType::Media});
    add_group_effect(clip, group);
    ASSERT_TRUE(timeline.add_clip(track.id, clip).ok());
    timeline.node_groups.push_back(group);

    GraphBuilder builder(options(default_builtin_node_registry()));
    auto built = builder.build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_TRUE(built.ok()) << built.status().message();
    EXPECT_TRUE(built.value()->validate().ok());
}

TEST(NodeGroupCompilerTest, SwitchSelectsConnectedPortByIndex) {
    auto registry = default_builtin_node_registry();
    NodeGroupCompiler compiler(registry);
    EditGraph graph;
    const PortDesc desc{};

    NodeGroup group;
    group.id = generate_uuid_v7();
    group.asset_id = "rookie.render.effect.grayscale";
    GraphNode input;
    input.id = generate_uuid_v7();
    input.type = "group_input";
    input.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    auto make_effect = [](NodeId id) {
        GraphNode node;
        node.id = id;
        node.type = "rookie.render.effect.grayscale";
        node.inputs = {GraphSocket{"In", SocketType::Media, false}};
        node.outputs = {GraphSocket{"Out", SocketType::Media, false}};
        return node;
    };
    GraphNode first = make_effect(generate_uuid_v7());
    GraphNode second = make_effect(generate_uuid_v7());
    GraphNode toggle;
    toggle.id = generate_uuid_v7();
    toggle.type = "switch";
    toggle.is_switch = true;
    toggle.inputs = {GraphSocket{"Input A", SocketType::Media, false},
                     GraphSocket{"Input B", SocketType::Media, false},
                     GraphSocket{"Condition", SocketType::Bool, false}};
    toggle.outputs = {GraphSocket{"Out", SocketType::Media, false}};
    GraphParam index;
    index.id = "index";
    index.value = std::int64_t{1};
    toggle.params = {index};
    GraphNode output;
    output.id = generate_uuid_v7();
    output.type = "group_output";
    output.inputs = {GraphSocket{"In", SocketType::Media, false}};
    group.nodes = {input, first, second, toggle, output};
    group.links = {GraphLink{input.id, 0, first.id, 0, SocketType::Media},
                   GraphLink{input.id, 0, second.id, 0, SocketType::Media},
                   GraphLink{first.id, 0, toggle.id, 0, SocketType::Media},
                   GraphLink{second.id, 0, toggle.id, 1, SocketType::Media},
                   GraphLink{toggle.id, 0, output.id, 0, SocketType::Media}};

    const NodeId source_id = generate_uuid_v7();
    ASSERT_TRUE(
        graph.add_node(std::make_shared<ConvertNode>(source_id, desc, desc, ConvertReason::Format))
            .ok());
    const ResourceSlot input_slot{source_id, 0};
    auto compiled = compiler.compile_effect(group, input_slot, desc, desc, {}, graph);
    ASSERT_TRUE(compiled.ok()) << compiled.status().message();
    EXPECT_EQ(compiled.value().node, derive_uuid(group.id, second.id.to_string(), 0));
    EXPECT_EQ(compiled.value().port, 0);
}

TEST(NodeGroupCompilerTest, GroupUsesRegisteredPluginRenderNode) {
    const std::filesystem::path plugin = find_plugin();
    ASSERT_FALSE(plugin.empty());
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("rookie_group_plugin_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(directory);
    std::error_code error;
    std::filesystem::copy_file(plugin, directory / plugin.filename(), error);
    ASSERT_FALSE(error);
    auto registry = default_builtin_node_registry();
    PluginHost host(registry);
    ASSERT_TRUE(host.load_directories({directory}).ok());

    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip();
    NodeGroup group = make_group("test.render.invert", 1.0F);
    add_group_effect(clip, group);
    ASSERT_TRUE(timeline.add_clip(track.id, clip).ok());
    timeline.node_groups.push_back(group);
    GraphBuilder builder(options(registry));
    auto built = builder.build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_TRUE(built.ok()) << built.status().message();
    bool found = false;
    for (const auto& [id, node] : built.value()->nodes()) {
        (void)id;
        auto adapter = std::dynamic_pointer_cast<RenderNodeAdapter>(node);
        if (adapter != nullptr && adapter->render_type_id() == "test.render.invert") {
            found = true;
        }
    }
    EXPECT_TRUE(found);
    std::filesystem::remove_all(directory, error);
}

}  // namespace
}  // namespace rookie::nle
