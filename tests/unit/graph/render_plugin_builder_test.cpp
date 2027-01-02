#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "graph/edit_graph.h"
#include "graph/graph_builder.h"
#include "graph/render_node_adapter.h"
#include "plugin/builtins.h"
#include "timeline/timeline.h"

namespace rookie::nle {
namespace {

base::Result<std::unique_ptr<RenderNode>> make_custom_render(const RenderPrepareContext& context) {
    class CustomNode final : public RenderNode {
       public:
        base::Status prepare(const RenderPrepareContext&) override {
            return base::Status::success();
        }
        base::Status render_batch(RenderBatchContext& batch) override {
            const std::size_t frames = static_cast<std::size_t>(batch.range.duration);
            if (batch.outputs.empty()) {
                batch.outputs.resize(1);
            }
            batch.outputs[0].resize(frames);
            for (std::size_t offset = 0; offset < frames; ++offset) {
                if (!batch.inputs.empty() && offset < batch.inputs[0].size()) {
                    batch.outputs[0][offset] = batch.inputs[0][offset];
                }
            }
            return base::Status::success();
        }
        ContentSignature content_signature() const override {
            return ContentHasher().finish();
        }
        GpuWorkDesc gpu_work() const override {
            GpuWorkDesc work;
            work.kind = GpuWorkKind::Compute;
            return work;
        }
    };
    (void)context;
    return std::unique_ptr<RenderNode>(std::make_unique<CustomNode>());
}

NodeDescriptor custom_descriptor() {
    NodeDescriptor descriptor;
    descriptor.type_id = "test.render.custom";
    descriptor.version = 1;
    descriptor.tier = NodeTier::Render;
    descriptor.display_name = "Custom Render";
    descriptor.category = "Effect";
    descriptor.tags = {"effect"};
    descriptor.inputs = {NodeSocketDescriptor{"In", SocketType::Media, false}};
    descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
    return descriptor;
}

Timeline make_timeline_with_clip(Effect effect) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    timeline.tracks.push_back(track);
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "a.mp4";
    media.resolution = {64, 36};
    media.pixel_format = PixelFormat::RGBA8Unorm;
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 10};
    clip.timeline_range = FrameRange{0, 10};
    effect.id = generate_uuid_v7();
    clip.effects.push_back(std::move(effect));
    timeline.tracks.back().clips.push_back(clip);
    return timeline;
}

OutputSpec output_spec() {
    OutputSpec spec;
    spec.resolution = {64, 36};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

TEST(RenderPluginBuilderTest, GraphBuilderUsesRegistryFactory) {
    auto registry = default_builtin_node_registry();
    ASSERT_TRUE(registry->register_descriptor(custom_descriptor(), "test").ok());
    ASSERT_TRUE(
        registry->register_render_factory("test.render.custom", 1, &make_custom_render).ok());
    Effect effect;
    effect.type_id = "test.render.custom";
    effect.type_version = 1;
    const Timeline timeline = make_timeline_with_clip(effect);
    GraphBuilderOptions options;
    options.registry = registry;
    auto built = GraphBuilder(options).build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_TRUE(built.ok()) << built.status().message();
    bool found = false;
    for (const auto& [id, node] : built.value()->nodes()) {
        (void)id;
        auto adapter = std::dynamic_pointer_cast<RenderNodeAdapter>(node);
        if (adapter != nullptr && adapter->render_type_id() == "test.render.custom") {
            found = true;
            EXPECT_EQ(adapter->type_version(), 1U);
        }
    }
    EXPECT_TRUE(found);
}

TEST(RenderPluginBuilderTest, MissingRenderTypeReturnsNotFound) {
    Effect effect;
    effect.type_id = "com.missing.effect";
    effect.type_version = 1;
    const Timeline timeline = make_timeline_with_clip(effect);
    GraphBuilderOptions options;
    options.registry = default_builtin_node_registry();
    auto built = GraphBuilder(options).build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_FALSE(built.ok());
    EXPECT_EQ(built.status().code(), base::ErrorCode::kNotFound);
    EXPECT_NE(built.status().message().find("com.missing.effect"), std::string::npos);
}

TEST(RenderPluginBuilderTest, MissingRegistryReturnsInvalidArgument) {
    const Timeline timeline = make_timeline_with_clip(Effect{});
    auto built =
        GraphBuilder(GraphBuilderOptions{}).build(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_FALSE(built.ok());
    EXPECT_EQ(built.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(RenderPluginBuilderTest, NestedClipUsesClipCompiler) {
    Timeline outer;
    outer.id = generate_uuid_v7();
    outer.project_frame_rate = Rational{30, 1};
    Track outer_track;
    outer_track.id = generate_uuid_v7();
    outer_track.kind = TrackKind::Video;
    outer.tracks.push_back(outer_track);

    Timeline inner;
    inner.id = generate_uuid_v7();
    inner.project_frame_rate = Rational{30, 1};
    Track inner_track;
    inner_track.id = generate_uuid_v7();
    inner_track.kind = TrackKind::Video;
    const Clip inner_clip = [] {
        Clip clip;
        clip.id = generate_uuid_v7();
        MediaRef media;
        media.path = "inner.mp4";
        media.resolution = {64, 36};
        media.pixel_format = PixelFormat::RGBA8Unorm;
        clip.source = media;
        clip.source_frame_rate = Rational{30, 1};
        clip.source_range = FrameRange{0, 10};
        clip.timeline_range = FrameRange{0, 10};
        return clip;
    }();
    inner_track.clips.push_back(inner_clip);
    inner.tracks.push_back(inner_track);

    Clip nested;
    nested.id = generate_uuid_v7();
    nested.source_type_id = "rookie.clip.nested_timeline";
    nested.source = NestedTimeline{inner.id};
    nested.source_frame_rate = Rational{30, 1};
    nested.source_range = FrameRange{0, 10};
    nested.timeline_range = FrameRange{0, 10};
    outer.tracks.back().clips.push_back(nested);

    GraphBuilderOptions options;
    options.registry = default_builtin_node_registry();
    options.nested_resolver = [&inner](TimelineId id) -> const Timeline* {
        return id == inner.id ? &inner : nullptr;
    };
    auto built = GraphBuilder(options).build(outer, FrameRange{0, 10}, output_spec());
    ASSERT_TRUE(built.ok()) << built.status().message();
    int sources = 0;
    for (const auto& [id, node] : built.value()->nodes()) {
        (void)id;
        if (node->type() == NodeType::ClipSource) {
            ++sources;
        }
    }
    EXPECT_EQ(sources, 1);
}

}  // namespace
}  // namespace rookie::nle
