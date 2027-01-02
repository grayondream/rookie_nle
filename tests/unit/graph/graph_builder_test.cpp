#include "graph/graph_builder.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "algorithm/gpu/rhi_gpu_runtime.h"
#include "graph/composite_node.h"
#include "graph/edit_graph.h"
#include "graph/nodes.h"
#include "graph/render_node_adapter.h"
#include "plugin/builtins.h"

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

GraphBuilderOptions builder_options() {
    GraphBuilderOptions options;
    options.registry = default_builtin_node_registry();
    return options;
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

Effect make_effect(EffectType type, FrameRange active_range = FrameRange{0, 0}) {
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = type;
    effect.active_range = active_range;
    return effect;
}

Track make_effect_child(const TrackId& parent, int layer, Effect effect) {
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Effect;
    track.layer = layer;
    track.parent_id = parent;
    track.effects.push_back(std::move(effect));
    return track;
}

std::shared_ptr<EffectNode> find_effect(const std::shared_ptr<EditGraph>& graph, EffectType type) {
    for (const auto& [id, node] : graph->nodes()) {
        (void)id;
        if (node->type() != NodeType::Effect) {
            continue;
        }
        auto effect = std::dynamic_pointer_cast<EffectNode>(node);
        if (effect != nullptr && effect->effect().type == type) {
            return effect;
        }
    }
    return nullptr;
}

class ScopedEnvironmentVariable {
   public:
    explicit ScopedEnvironmentVariable(const char* name) : name_(name) {
        const char* current = std::getenv(name_);
        if (current != nullptr) {
            saved_ = std::string(current);
        }
    }
    ~ScopedEnvironmentVariable() {
        (void)restore();
    }
    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;

    [[nodiscard]] bool set(const char* value) const {
        return setenv(name_, value, 1) == 0;
    }

    [[nodiscard]] bool restore() {
        if (restored_) {
            return true;
        }
        restored_ = true;
        if (saved_.has_value()) {
            return setenv(name_, saved_->c_str(), 1) == 0;
        }
        return unsetenv(name_) == 0;
    }

   private:
    const char* name_;
    std::optional<std::string> saved_;
    bool restored_{false};
};

FrameData solid_frame(const PortDesc& desc, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    FrameData frame;
    frame.desc = desc;
    const std::size_t pixels = static_cast<std::size_t>(desc.resolution.width) *
                               static_cast<std::size_t>(desc.resolution.height);
    frame.bytes.resize(pixels * 4U);
    for (std::size_t index = 0; index < frame.bytes.size(); index += 4U) {
        frame.bytes[index] = r;
        frame.bytes[index + 1] = g;
        frame.bytes[index + 2] = b;
        frame.bytes[index + 3] = 255U;
    }
    return frame;
}

struct CompositeRunResult {
    FrameData output{};
    RenderReport report{};
};

CompositeRunResult run_composite(CompositeNode& node, const FrameData& first,
                                 const FrameData& second, FrameNumber frame) {
    const ResourceSlot first_slot{generate_uuid_v7(), 0};
    const ResourceSlot second_slot{generate_uuid_v7(), 0};
    EXPECT_TRUE(node.bind_input(0, first_slot).ok());
    EXPECT_TRUE(node.bind_input(1, second_slot).ok());
    FrameContext context;
    context.frame = frame;
    context.timebase = Rational{30, 1};
    context.slots[first_slot] = first;
    context.slots[second_slot] = second;
    RenderReport report;
    context.report = &report;
    node.execute(context);
    CompositeRunResult result;
    result.report = report;
    const auto iterator = context.slots.find(ResourceSlot{node.id(), 0});
    if (iterator != context.slots.end()) {
        result.output = iterator->second;
    }
    return result;
}

std::shared_ptr<RenderNodeAdapter> find_transition_node(const std::shared_ptr<EditGraph>& graph) {
    for (const auto& [id, node] : graph->nodes()) {
        (void)id;
        if (node->type() != NodeType::Effect) {
            continue;
        }
        auto adapter = std::dynamic_pointer_cast<RenderNodeAdapter>(node);
        if (adapter != nullptr &&
            adapter->render_type_id().starts_with("rookie.render.transition.")) {
            return adapter;
        }
    }
    return nullptr;
}

CompositeRunResult run_transition(RenderNodeAdapter& node, const FrameData& first,
                                  const FrameData& second, FrameNumber frame) {
    const ResourceSlot first_slot{generate_uuid_v7(), 0};
    const ResourceSlot second_slot{generate_uuid_v7(), 0};
    EXPECT_TRUE(node.bind_input(0, first_slot).ok());
    EXPECT_TRUE(node.bind_input(1, second_slot).ok());
    FrameContext context;
    context.frame = frame;
    context.timebase = Rational{30, 1};
    context.slots[first_slot] = first;
    context.slots[second_slot] = second;
    RenderReport report;
    context.report = &report;
    node.execute(context);
    CompositeRunResult result;
    result.report = report;
    const auto iterator = context.slots.find(ResourceSlot{node.id(), 0});
    if (iterator != context.slots.end()) {
        result.output = iterator->second;
    }
    return result;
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

    GraphBuilder builder(builder_options());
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

    GraphBuilder builder(builder_options());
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

    GraphBuilder builder(builder_options());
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

    GraphBuilderOptions encode_options = builder_options();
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

    GraphBuilder builder(builder_options());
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

    GraphBuilder builder(builder_options());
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

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{14, 12}, small_output());
    ASSERT_TRUE(built.ok());
    const auto graph = built.value();
    bool found_transition = false;
    for (const auto& [id, node] : graph->nodes()) {
        (void)id;
        if (node->type() == NodeType::Composite) {
            const auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
            ASSERT_NE(composite, nullptr);
            EXPECT_TRUE(composite->transitions().empty());
        }
    }
    const auto transition_node = find_transition_node(graph);
    ASSERT_NE(transition_node, nullptr);
    EXPECT_EQ(transition_node->render_type_id(), "rookie.render.transition.cross_dissolve");
    EXPECT_EQ(transition_node->input_count(), 2);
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

    GraphBuilder builder(builder_options());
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

    GraphBuilderOptions options = builder_options();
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

    GraphBuilderOptions options = builder_options();
    options.nested_resolver = [&outer](TimelineId id) -> const Timeline* {
        return id == outer.id ? &outer : nullptr;
    };
    GraphBuilder builder(options);
    auto built = builder.build(outer, FrameRange{0, 10}, small_output());
    EXPECT_FALSE(built.ok());
    EXPECT_EQ(built.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(GraphBuilderTest, AppliesTrackEffectChildrenAfterTrackComposite) {
    Timeline timeline = make_timeline();
    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(video).ok());
    ASSERT_TRUE(timeline.add_clip(video.id, make_clip(0, 10)).ok());
    Track grade =
        make_effect_child(video.id, 0, make_effect(EffectType::Brightness, FrameRange{2, 6}));
    ASSERT_TRUE(timeline.add_track(grade).ok());

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    const auto graph = built.value();
    ASSERT_TRUE(graph->validate().ok());

    NodeId track_composite_id{};
    NodeId final_composite_id{};
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() != NodeType::Composite) {
            continue;
        }
        auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
        ASSERT_NE(composite, nullptr);
        if (composite->is_layer_stack()) {
            final_composite_id = id;
        } else {
            track_composite_id = id;
        }
    }
    ASSERT_FALSE(track_composite_id.is_nil());
    ASSERT_FALSE(final_composite_id.is_nil());

    const auto effect = find_effect(graph, EffectType::Brightness);
    ASSERT_NE(effect, nullptr);
    ASSERT_EQ(effect->input_slots().size(), 1U);
    EXPECT_EQ(effect->input_slots()[0].node, track_composite_id);
    const auto input_node = graph->find_node(effect->input_slots()[0].node);
    ASSERT_NE(input_node, nullptr);
    EXPECT_EQ(input_node->type(), NodeType::Composite);
    const FrameRange content = timeline.track_content_range(video);
    EXPECT_TRUE(effect->effect().active_at(2, content));
    EXPECT_FALSE(effect->effect().active_at(1, content));
    const auto final_node = graph->find_node(final_composite_id);
    ASSERT_NE(final_node, nullptr);
    ASSERT_EQ(final_node->input_slots().size(), 1U);
    EXPECT_EQ(final_node->input_slots()[0].node, effect->id());

    Track* grade_track = timeline.find_track(grade.id);
    ASSERT_NE(grade_track, nullptr);
    grade_track->effects[0].active_range = FrameRange{0, 5};
    auto outside_range = builder.build(timeline, FrameRange{5, 5}, small_output());
    ASSERT_TRUE(outside_range.ok()) << outside_range.status().message();
    EXPECT_EQ(find_effect(outside_range.value(), EffectType::Brightness), nullptr);

    timeline.find_track(video.id)->enabled = false;
    grade_track->effects[0].active_range = FrameRange{0, 10};
    auto disabled_parent = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(disabled_parent.ok()) << disabled_parent.status().message();
    EXPECT_EQ(find_effect(disabled_parent.value(), EffectType::Brightness), nullptr);
}

TEST(GraphBuilderTest, IgnoresChildAudioAndEffectTracksAsRootVideo) {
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
    audio.layer = 1;
    audio.parent_id = video.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video.id;
    ASSERT_TRUE(timeline.add_track(audio).ok());
    ASSERT_TRUE(timeline.add_clip(audio.id, make_clip(0, 10)).ok());

    Track effect = make_effect_child(video.id, 0, make_effect(EffectType::Brightness));
    ASSERT_TRUE(timeline.add_track(effect).ok());

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    const auto graph = built.value();
    ASSERT_TRUE(graph->validate().ok());
    int source_count = 0;
    int track_composites = 0;
    int final_inputs = 0;
    for (const auto& [id, node] : graph->nodes()) {
        (void)id;
        if (node->type() == NodeType::ClipSource) {
            ++source_count;
            const auto source = std::dynamic_pointer_cast<ClipSourceNode>(node);
            ASSERT_NE(source, nullptr);
            EXPECT_EQ(source->clip().id, video_clip.id);
        } else if (node->type() == NodeType::Composite) {
            const auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
            ASSERT_NE(composite, nullptr);
            if (composite->is_layer_stack()) {
                final_inputs = composite->input_count();
            } else {
                ++track_composites;
            }
        }
    }
    EXPECT_EQ(source_count, 1);
    EXPECT_EQ(track_composites, 1);
    EXPECT_EQ(final_inputs, 1);
}

TEST(GraphBuilderTest, OrdersMultipleTrackEffectChildrenByLayer) {
    Timeline timeline = make_timeline();
    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(video).ok());
    ASSERT_TRUE(timeline.add_clip(video.id, make_clip(0, 10)).ok());
    Track layer_one = make_effect_child(video.id, 1, make_effect(EffectType::Invert));
    ASSERT_TRUE(timeline.add_track(layer_one).ok());
    Track layer_zero = make_effect_child(video.id, 0, make_effect(EffectType::Brightness));
    ASSERT_TRUE(timeline.add_track(layer_zero).ok());

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{0, 10}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    const auto graph = built.value();
    NodeId track_composite_id{};
    NodeId final_composite_id{};
    for (const auto& [id, node] : graph->nodes()) {
        if (node->type() != NodeType::Composite) {
            continue;
        }
        const auto composite = std::dynamic_pointer_cast<CompositeNode>(node);
        ASSERT_NE(composite, nullptr);
        if (composite->is_layer_stack()) {
            final_composite_id = id;
        } else {
            track_composite_id = id;
        }
    }
    const auto brightness = find_effect(graph, EffectType::Brightness);
    const auto invert = find_effect(graph, EffectType::Invert);
    ASSERT_NE(brightness, nullptr);
    ASSERT_NE(invert, nullptr);
    EXPECT_EQ(brightness->input_slots()[0].node, track_composite_id);
    EXPECT_EQ(invert->input_slots()[0].node, brightness->id());
    const auto final_node = graph->find_node(final_composite_id);
    ASSERT_NE(final_node, nullptr);
    EXPECT_EQ(final_node->input_slots()[0].node, invert->id());
}

TEST(GraphBuilderTest, AppliesTrackEffectContentRangeAcrossGaps) {
    Timeline timeline = make_timeline();
    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(video).ok());
    ASSERT_TRUE(timeline.add_clip(video.id, make_clip(0, 10)).ok());
    ASSERT_TRUE(timeline.add_clip(video.id, make_clip(20, 10)).ok());
    Track grade = make_effect_child(video.id, 0, make_effect(EffectType::Brightness));
    ASSERT_TRUE(timeline.add_track(grade).ok());

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{0, 30}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    const auto effect = find_effect(built.value(), EffectType::Brightness);
    ASSERT_NE(effect, nullptr);
    const Track& video_track = *timeline.find_track(video.id);
    const FrameRange content = timeline.track_content_range(video_track);
    EXPECT_EQ(content, (FrameRange{0, 30}));
    EXPECT_TRUE(effect->effect().active_range.empty());
    EXPECT_TRUE(effect->effect().active_at(5, content));
    EXPECT_TRUE(effect->effect().active_at(25, content));
    EXPECT_TRUE(effect->effect().active_at(15, content));
    EXPECT_FALSE(effect->effect().active_at(30, content));

    Track* grade_track = timeline.find_track(grade.id);
    ASSERT_NE(grade_track, nullptr);
    grade_track->effects[0].active_range = FrameRange{25, 10};
    auto clipped = builder.build(timeline, FrameRange{0, 30}, small_output());
    ASSERT_TRUE(clipped.ok()) << clipped.status().message();
    const auto clipped_effect = find_effect(clipped.value(), EffectType::Brightness);
    ASSERT_NE(clipped_effect, nullptr);
    EXPECT_EQ(clipped_effect->effect().active_range, (FrameRange{25, 5}));

    grade_track->effects[0].active_range = FrameRange{40, 5};
    auto beyond = builder.build(timeline, FrameRange{0, 30}, small_output());
    ASSERT_TRUE(beyond.ok()) << beyond.status().message();
    EXPECT_EQ(find_effect(beyond.value(), EffectType::Brightness), nullptr);
}

TEST(GraphBuilderTest, GraphCompositeTransitionUsesGpuBackend) {
    Timeline timeline = make_timeline();
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());

    Clip first = make_clip(0, 20, make_media("first.mp4", {64, 36}));
    Clip second = make_clip(20, 20, make_media("second.mp4", {64, 36}));
    Transition transition;
    transition.id = generate_uuid_v7();
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::CrossDissolve;
    transition.duration = 6;
    first.transitions.push_back(transition);
    ASSERT_TRUE(timeline.add_clip(track.id, first).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, second).ok());

    GraphBuilder builder(builder_options());
    auto built = builder.build(timeline, FrameRange{14, 12}, small_output());
    ASSERT_TRUE(built.ok()) << built.status().message();
    auto transition_node = find_transition_node(built.value());
    ASSERT_NE(transition_node, nullptr);
    ASSERT_EQ(transition_node->input_count(), 2);
    const PortDesc desc = transition_node->output_desc(0);
    const FrameData first_frame = solid_frame(desc, 200, 100, 50);
    const FrameData second_frame = solid_frame(desc, 40, 20, 10);

    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }
    const CompositeRunResult gpu_result =
        run_transition(*transition_node, first_frame, second_frame, 17);
    EXPECT_TRUE(gpu_result.report.errors.empty());
    ASSERT_EQ(gpu_result.output.bytes.size(), static_cast<std::size_t>(desc.resolution.width) *
                                                  static_cast<std::size_t>(desc.resolution.height) *
                                                  4U);
    EXPECT_EQ(gpu_result.output.bytes[0], 120U);
    EXPECT_EQ(gpu_result.output.bytes[1], 60U);
    EXPECT_EQ(gpu_result.output.bytes[2], 30U);
    EXPECT_EQ(gpu_result.output.bytes[3], 255U);
    EXPECT_FALSE(gpu_result.output.transparent);

    ScopedEnvironmentVariable gpu_env("ROOKIE_NLE_DISABLE_GPU");
    ASSERT_TRUE(gpu_env.set("1"));
    auto disabled_built = builder.build(timeline, FrameRange{14, 12}, small_output());
    ASSERT_TRUE(disabled_built.ok()) << disabled_built.status().message();
    auto disabled_transition = find_transition_node(disabled_built.value());
    ASSERT_NE(disabled_transition, nullptr);
    const CompositeRunResult disabled_result =
        run_transition(*disabled_transition, first_frame, second_frame, 17);
    EXPECT_FALSE(disabled_result.report.errors.empty());
    EXPECT_TRUE(disabled_result.output.bytes.empty());
    ASSERT_TRUE(gpu_env.restore());
}

TEST(GraphBuilderTest, DetectsInvalidCyclicGraphConnections) {
    auto graph = std::make_shared<EditGraph>();
    Clip clip = make_clip(0, 10);
    auto source =
        std::make_shared<ClipSourceNode>(derive_uuid(clip.id, "source", 0), clip, FrameMapper{});
    const NodeId id = source->id();
    ASSERT_TRUE(graph->add_node(source).ok());
    EXPECT_FALSE(graph->connect(id, 0, id, 0).ok());
    EXPECT_FALSE(graph->connect(generate_uuid_v7(), 0, id, 0).ok());
}

}  // namespace
}  // namespace rookie::nle
