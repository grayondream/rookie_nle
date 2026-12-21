#include <gtest/gtest.h>

#include "timeline/effect.h"

namespace rookie::nle {
namespace {

TEST(KeyframeTrackTest, StepAndLinearInterpolationAreDeterministic) {
    KeyframeTrack track;
    track.keys.push_back(Keyframe{0, 1.0F, InterpType::Step});
    track.keys.push_back(Keyframe{10, 3.0F, InterpType::Linear});
    track.keys.push_back(Keyframe{20, 7.0F, InterpType::Linear});

    EXPECT_FLOAT_EQ(track.evaluate(-5), 1.0F);
    EXPECT_FLOAT_EQ(track.evaluate(0), 1.0F);
    EXPECT_FLOAT_EQ(track.evaluate(5), 1.0F);
    EXPECT_FLOAT_EQ(track.evaluate(10), 3.0F);
    EXPECT_FLOAT_EQ(track.evaluate(15), 5.0F);
    EXPECT_FLOAT_EQ(track.evaluate(25), 7.0F);
}

TEST(KeyframeTrackTest, BezierUsesFixedHermiteBasis) {
    KeyframeTrack track;
    track.keys.push_back(Keyframe{0, 0.0F, InterpType::Bezier});
    track.keys.push_back(Keyframe{10, 10.0F, InterpType::Bezier});

    const float quarter = track.evaluate(2);
    const float half = track.evaluate(5);
    EXPECT_GT(quarter, 0.0F);
    EXPECT_LT(quarter, 5.0F);
    EXPECT_FLOAT_EQ(half, 5.0F);
    EXPECT_FLOAT_EQ(track.evaluate(5), half);
}

TEST(ParamSetTest, EvaluatesConstantAndAnimatedParameters) {
    ParamSet params;
    params.set("opacity", 0.5F);
    KeyframeTrack track;
    track.keys.push_back(Keyframe{0, 0.0F, InterpType::Linear});
    track.keys.push_back(Keyframe{10, 1.0F, InterpType::Linear});
    params.set_track("brightness", track);

    EXPECT_TRUE(params.contains("opacity"));
    EXPECT_FALSE(params.is_animated("opacity"));
    EXPECT_TRUE(params.is_animated("brightness"));
    EXPECT_FLOAT_EQ(params.evaluate_number("opacity", 5), 0.5F);
    EXPECT_FLOAT_EQ(params.evaluate_number("brightness", 5), 0.5F);
    EXPECT_FLOAT_EQ(params.evaluate_number("missing", 5, 9.0F), 9.0F);
}

TEST(ParamSetTest, StableSignatureChangesWithValue) {
    ParamSet a;
    a.set("opacity", 1.0F);
    ParamSet b;
    b.set("opacity", 0.5F);
    EXPECT_EQ(a.signature(), a.signature());
    EXPECT_NE(a.signature(), b.signature());
}

}  // namespace
}  // namespace rookie::nle
