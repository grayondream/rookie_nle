#include <gtest/gtest.h>

#include "graph/gpu_work_batch.h"
#include "graph/plan_compiler.h"

namespace rookie::nle {
namespace {

ExecutionPlan sample_plan() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    timeline.version = 3;
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    timeline.add_track(track);
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "media/a.mp4";
    media.resolution = {16, 8};
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 4};
    clip.timeline_range = FrameRange{0, 4};
    timeline.add_clip(track.id, clip);
    OutputSpec spec;
    spec.resolution = {16, 8};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    PlanCompiler compiler;
    auto compiled = compiler.compile(timeline, FrameRange{0, 4}, spec);
    EXPECT_TRUE(compiled.ok());
    return compiled.value();
}

TEST(GpuWorkBatchTest, AggregatesNodeDeclarationsInPlanOrder) {
    const ExecutionPlan plan = sample_plan();
    auto batch = aggregate_gpu_work(plan);
    ASSERT_TRUE(batch.ok());
    ASSERT_EQ(batch.value().passes.size(), plan.order.size());
    EXPECT_EQ(batch.value().passes.front().kind, GpuWorkKind::DecodeUpload);
    EXPECT_EQ(batch.value().passes.back().kind, GpuWorkKind::EncodeReadback);
    EXPECT_EQ(batch.value().passes.front().outputs.size(), 1U);
    EXPECT_EQ(batch.value().passes.back().inputs.size(), 1U);
    EXPECT_NE(batch.value().passes.back().required_caps & kGpuCapHardwareEncode, 0U);
}

}  // namespace
}  // namespace rookie::nle
