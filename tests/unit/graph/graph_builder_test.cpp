#include <gtest/gtest.h>

#include <filesystem>
#include <memory>

#include "graph/edit_graph.h"
#include "graph/graph_builder.h"
#include "graph/nodes.h"

namespace rookie::nle {
namespace {

MediaRef make_media(const std::string& path, Resolution resolution = {64, 36}) {
    MediaRef media;
    media.path = path;
    media.resolution = resolution;
    media.pixel_format = PixelFormat::RGBA8Unorm;
    return media;
}

Clip make_clip(FrameNumber start, FrameNumber duration, MediaRef media = make_media("a.mp4")) {
    Clip clip;
    clip.id = generate_uuid_v7();
    clip.source = std::move(media);
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, duration};
    clip.timeline_range = FrameRange{start, duration};
    return clip;
}

Timeline make_timeline() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    return timeline;
}

OutputSpec small_output() {
    OutputSpec spec;
    spec.resolution = {64, 36};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

TEST(GraphBuilderTest, BuildsCroppedActiveBranchesOnly) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    const Clip early = make_clip(0, 10);
    const Clip active = make_clip(30, 10);
    ASSERT_TRUE(timeline.add_clip(track.id, early).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, active).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{30, 5}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();
    EXPECT_TRUE(graph->validate().ok());

    int source_nodes = 0;
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() == NodeType::ClipSource) {
            ++source_nodes;
            const auto source = std::dynamic_pointer_cast<ClipSourceNode>(node);
            ASSERT_NE(source, nullptr);
            EXPECT_EQ(source->clip().id, active.id);
            EXPECT_EQ(source->gpu_work().kind, GpuWorkKind::DecodeUpload);
        }
    }
    EXPECT_EQ(source_nodes, 1);
}

TEST(GraphBuilderTest, ChainsEffectsAndInsertsImplicitConvert) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip(0, 10, make_media("a.mp4", {32, 18}));
    Effect brightness;
    brightness.id = generate_uuid_v7();
    brightness.type = EffectType::Brightness;
    brightness.params.set("brightness", 0.2F);
    clip.effects.push_back(brightness);
    ASSERT_TRUE(timeline.add_clip(track.id, clip).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();

    int effect_nodes = 0;
    int convert_nodes = 0;
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() == NodeType::Effect) {
            ++effect_nodes;
            EXPECT_EQ(node->gpu_work().kind, GpuWorkKind::Compute);
        }
        if (node->type() == NodeType::Convert) {
            ++convert_nodes;
            EXPECT_EQ(node->gpu_work().kind, GpuWorkKind::Render);
        }
    }
    EXPECT_EQ(effect_nodes, 1);
    EXPECT_EQ(convert_nodes, 1);
    EXPECT_TRUE(graph->validate().ok());
}

TEST(GraphBuilderTest, InsertsDecoderNodeAndOptionalEncoderNode) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(0, 10)).ok());

    GraphBuilder builder;
    auto decoded = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(decoded.ok());
    int decoder_nodes = 0;
    int encoder_nodes = 0;
    for (const auto& [id, node] : decoded.value()->nodes()) {
        (void)id;
        if (node->type() == NodeType::Decoder) {
            ++decoder_nodes;
            EXPECT_EQ(node->gpu_work().kind, GpuWorkKind::DecodeUpload);
        }
        if (node->type() == NodeType::Encoder) {
            ++encoder_nodes;
        }
    }
    EXPECT_EQ(decoder_nodes, 1);
    EXPECT_EQ(encoder_nodes, 0);

    GraphBuilderOptions encode_options;
    encode_options.encode_output_path =
        std::filesystem::temp_directory_path() / "rookie_nle_builder_encode.mp4";
    encode_options.encode_options.codec = "mpeg4";
    encode_options.encode_options.bitrate = 800000;
    GraphBuilder encoding_builder(encode_options);
    auto encoded = encoding_builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(encoded.ok());
    encoder_nodes = 0;
    for (const auto& [id, node] : encoded.value()->nodes()) {
        (void)id;
        if (node->type() == NodeType::Encoder) {
            ++encoder_nodes;
            EXPECT_EQ(node->gpu_work().kind, GpuWorkKind::EncodeReadback);
        }
    }
    EXPECT_EQ(encoder_nodes, 1);
    EXPECT_TRUE(encoded.value()->validate().ok());
}

TEST(GraphBuilderTest, IgnoresAudioTracksInVideoGraph) {
    Timeline timeline = make_timeline();
    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(video).ok());
    const Clip video_clip = make_clip(0, 10);
    ASSERT_TRUE(timeline.add_clip(video.id, video_clip).ok());

    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    ASSERT_TRUE(timeline.add_track(audio).ok());
    ASSERT_TRUE(timeline.add_clip(audio.id, make_clip(0, 10)).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    int video_sources = 0;
    int audio_sources = 0;
    for (const auto& [id, node] : built.value()->nodes()) {
        (void)id;
        if (node->type() != NodeType::ClipSource) {
            continue;
        }
        const auto source = std::dynamic_pointer_cast<ClipSourceNode>(node);
        ASSERT_NE(source, nullptr);
        if (source->clip().id == video_clip.id) {
            ++video_sources;
        } else {
            ++audio_sources;
        }
    }
    EXPECT_EQ(video_sources, 1);
    EXPECT_EQ(audio_sources, 0);
}

TEST(GraphBuilderTest, SkipsDisabledTrack) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    track.enabled = false;
    ASSERT_TRUE(timeline.add_track(track).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(0, 10)).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok());
    for (const auto& [id, node] : built.value()->nodes()) {
        EXPECT_NE(node->type(), NodeType::ClipSource);
    }
    EXPECT_TRUE(built.value()->validate().ok());
}

TEST(GraphBuilderTest, ExpandsBoundaryTransitionInsideComposite) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());

    Clip first = make_clip(0, 20, make_media("first.mp4"));
    Clip second = make_clip(20, 20, make_media("second.mp4"));
    Transition transition;
    transition.id = generate_uuid_v7();
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::CrossDissolve;
    transition.duration = 6;
    first.transitions.push_back(transition);
    ASSERT_TRUE(timeline.add_clip(track.id, first).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, second).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{14, 12}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();
    bool found_transition = false;
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() != NodeType::Composite) {
            continue;
        }
        const auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
        ASSERT_NE(composite, nullptr);
        if (!composite->transitions().empty()) {
            found_transition = true;
            EXPECT_EQ(composite->transitions()[0].kind, TransKind::CrossDissolve);
            EXPECT_EQ(composite->transitions()[0].mix_range, (FrameRange{14, 6}));
        }
    }
    EXPECT_TRUE(found_transition);
    EXPECT_TRUE(graph->validate().ok());
}

TEST(GraphBuilderTest, LayeringOrdersTracksByLayer) {
    Timeline timeline = make_timeline();
    Track top;
    top.id = generate_uuid_v7();
    top.kind = TrackKind::Video;
    top.layer = 2;
    ASSERT_TRUE(timeline.add_track(top).ok());
    ASSERT_TRUE(timeline.add_clip(top.id, make_clip(0, 10)).ok());

    Track bottom;
    bottom.id = generate_uuid_v7();
    bottom.kind = TrackKind::Video;
    bottom.layer = 0;
    ASSERT_TRUE(timeline.add_track(bottom).ok());
    ASSERT_TRUE(timeline.add_clip(bottom.id, make_clip(0, 10)).ok());

    GraphBuilder builder;
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() != NodeType::Composite) {
            continue;
        }
        const auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
        if (composite->is_layer_stack()) {
            ASSERT_EQ(composite->layers().size(), 2U);
            EXPECT_EQ(composite->layers()[0].layer, 0);
            EXPECT_EQ(composite->layers()[1].layer, 2);
            EXPECT_EQ(node->gpu_work().kind, GpuWorkKind::Render);
        }
    }
}

TEST(GraphBuilderTest, InlinesNestedTimelineIntoFlatDag) {
    Timeline outer = make_timeline();
    Track outer_track;
    outer_track.id = generate_uuid_v7();
    outer_track.kind = TrackKind::Video;
    ASSERT_TRUE(outer.add_track(outer_track).ok());

    Timeline inner = make_timeline();
    Track inner_track;
    inner_track.id = generate_uuid_v7();
    inner_track.kind = TrackKind::Video;
    ASSERT_TRUE(inner.add_track(inner_track).ok());
    const Clip inner_clip = make_clip(0, 10, make_media("nested.mp4"));
    ASSERT_TRUE(inner.add_clip(inner_track.id, inner_clip).ok());

    Clip nested = make_clip(0, 10);
    nested.source = NestedTimeline{inner.id};
    nested.source_frame_rate = inner.project_frame_rate;
    ASSERT_TRUE(outer.add_clip(outer_track.id, nested).ok());

    GraphBuilderOptions options;
    options.nested_resolver = [&inner](TimelineId id) -> const Timeline* {
        return id == inner.id ? &inner : nullptr;
    };
    GraphBuilder builder(options);
    auto built = builder.build(outer, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();
    int source_nodes = 0;
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() == NodeType::ClipSource) {
            ++source_nodes;
        }
    }
    EXPECT_EQ(source_nodes, 1);
    EXPECT_TRUE(graph->validate().ok());

    options.max_inline_nodes = 1;
    GraphBuilder limited(options);
    auto too_large = limited.build(outer, FrameRange{0, 10}, small_output());
    EXPECT_FALSE(too_large.ok());
    EXPECT_EQ(too_large.status().code(), base::ErrorCode::kNotSupported);
}

TEST(GraphBuilderTest, DetectsNestedCycle) {
    Timeline outer = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(outer.add_track(track).ok());
    Clip nested = make_clip(0, 10);
    nested.source = NestedTimeline{outer.id};
    ASSERT_TRUE(outer.add_clip(track.id, nested).ok());

    GraphBuilderOptions options;
    options.nested_resolver = [&outer](TimelineId id) -> const Timeline* {
        return id == outer.id ? &outer : nullptr;
    };
    GraphBuilder builder(options);
    auto built = builder.build(outer, FrameRange{0, 10}, small_output());
    EXPECT_FALSE(built.ok());
    EXPECT_EQ(built.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(GraphBuilderTest, DetectsInvalidCyclicGraphConnections) {
    auto graph = std::make_shared<EditGraph>();
    Clip clip = make_clip(0, 10);
    auto source = std::make_shared<ClipSourceNode>(
        derive_uuid(clip.id, "source", 0), clip, FrameMapper{});
    const NodeId id = source->id();
    ASSERT_TRUE(graph->add_node(source).ok());
    EXPECT_FALSE(graph->connect(id, 0, id, 0).ok());
    EXPECT_FALSE(graph->connect(generate_uuid_v7(), 0, id, 0).ok());
}

}  // namespace
}  // namespace rookie::nle
