#include <gtest/gtest.h>

#include "graph/plan_compiler.h"

namespace rookie::nle {
namespace {

Timeline make_timeline() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    timeline.version = 7;
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    timeline.add_track(track);
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "media/a.mp4";
    media.resolution = {64, 36};
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 10};
    clip.timeline_range = FrameRange{0, 10};
    timeline.add_clip(track.id, clip);
    return timeline;
}

OutputSpec output_spec() {
    OutputSpec spec;
    spec.resolution = {64, 36};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

TEST(PlanCompilerTest, CompilesTopologicalOrderAndLeases) {
    const Timeline timeline = make_timeline();
    PlanCompiler compiler;
    auto compiled = compiler.compile(timeline, FrameRange{0, 10}, output_spec());
    ASSERT_TRUE(compiled.ok());
    const ExecutionPlan& plan = compiled.value();
    EXPECT_EQ(plan.timeline_version, 7U);
    EXPECT_EQ(plan.output_range, (FrameRange{0, 10}));
    EXPECT_EQ(plan.leases.size(), 1U);
    EXPECT_EQ(plan.leases[0].media.path, "media/a.mp4");
    ASSERT_FALSE(plan.order.empty());
    const NodeId output_id = plan.order.back();
    EXPECT_EQ(plan.graph->find_node(output_id)->type(), NodeType::Output);
    EXPECT_EQ(plan.graph->find_node(output_id)->gpu_work().kind, GpuWorkKind::EncodeReadback);
}

TEST(PlanCompilerTest, ReusesCachedPlanForSameKeyOnly) {
    const Timeline timeline = make_timeline();
    PlanCompiler compiler;
    auto first = compiler.compile_cached(timeline, FrameRange{0, 10}, output_spec());
    ASSERT_TRUE(first.ok());
    auto second = compiler.compile_cached(timeline, FrameRange{0, 10}, output_spec());
    ASSERT_TRUE(second.ok());
    EXPECT_EQ(first.value().get(), second.value().get());

    auto different_range = compiler.compile_cached(timeline, FrameRange{0, 5}, output_spec());
    ASSERT_TRUE(different_range.ok());
    EXPECT_NE(first.value().get(), different_range.value().get());

    Timeline changed = timeline;
    changed.version = 8;
    auto different_version = compiler.compile_cached(changed, FrameRange{0, 10}, output_spec());
    ASSERT_TRUE(different_version.ok());
    EXPECT_NE(first.value().get(), different_version.value().get());
}

TEST(PlanCompilerTest, RejectsInvalidOutputSpecAndRange) {
    const Timeline timeline = make_timeline();
    PlanCompiler compiler;
    OutputSpec bad;
    bad.resolution = {0, 0};
    auto invalid_spec = compiler.compile(timeline, FrameRange{0, 10}, bad);
    EXPECT_FALSE(invalid_spec.ok());
    EXPECT_EQ(invalid_spec.status().code(), base::ErrorCode::kInvalidArgument);

    auto invalid_range = compiler.compile(timeline, FrameRange{5, 0}, output_spec());
    EXPECT_FALSE(invalid_range.ok());
    EXPECT_EQ(invalid_range.status().code(), base::ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace rookie::nle
