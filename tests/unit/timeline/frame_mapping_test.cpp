#include <gtest/gtest.h>

#include "timeline/frame_mapping.h"

namespace rookie::nle {
namespace {

TEST(FrameMappingTest, NearestRoundsHalfUpWithIntegerMath) {
    FrameMapping mapping{Rational{30, 1}, Rational{24, 1}, FrameMapping::Policy::Nearest};
    EXPECT_EQ(mapping.to_source(0), 0);
    EXPECT_EQ(mapping.to_source(1), 1);
    EXPECT_EQ(mapping.to_source(2), 3);
    EXPECT_EQ(mapping.to_source(3), 4);
    EXPECT_EQ(mapping.to_source(4), 5);
}

TEST(FrameMappingTest, RepeatAndDropUseExplicitPolicies) {
    FrameMapping repeat{Rational{30, 1}, Rational{24, 1}, FrameMapping::Policy::Repeat};
    EXPECT_EQ(repeat.to_source(1), 1);
    EXPECT_EQ(repeat.to_source(2), 2);
    EXPECT_EQ(repeat.to_source(3), 3);
    EXPECT_EQ(repeat.to_source(4), 5);

    FrameMapping drop{Rational{30, 1}, Rational{24, 1}, FrameMapping::Policy::Drop};
    EXPECT_EQ(drop.to_source(0), 0);
    EXPECT_EQ(drop.to_source(1), 2);
    EXPECT_EQ(drop.to_source(2), 3);
    EXPECT_EQ(drop.to_source(3), 4);
    EXPECT_EQ(drop.to_source(4), 5);
}

TEST(FrameMappingTest, HandlesFractionalRatesWithoutDrift) {
    FrameMapping mapping{Rational{24000, 1001}, Rational{30000, 1001},
                         FrameMapping::Policy::Repeat};
    EXPECT_EQ(mapping.to_source(0), 0);
    EXPECT_EQ(mapping.to_source(5), 4);
    EXPECT_EQ(mapping.to_source(25), 20);
    EXPECT_EQ(mapping.to_source(125), 100);
    EXPECT_EQ(mapping.to_source(250), 200);
}

TEST(FrameMappingTest, RejectsInvalidRates) {
    FrameMapping invalid{Rational{0, 1}, Rational{24, 1}, FrameMapping::Policy::Nearest};
    EXPECT_FALSE(invalid.valid());
}

TEST(ClipFrameMappingTest, AppliesSpeedInIntegerRationalMath) {
    Clip clip;
    clip.id = derive_uuid(UUID128{1, 1}, "clip", 0);
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{100, 100};
    clip.timeline_range = FrameRange{20, 50};
    clip.speed = Rational{2, 1};

    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 20), 100);
    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 21), 102);
    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 22), 104);
}

TEST(ClipFrameMappingTest, MapsAcrossFrameRates) {
    Clip clip;
    clip.id = derive_uuid(UUID128{1, 2}, "clip", 0);
    clip.source_frame_rate = Rational{60, 1};
    clip.source_range = FrameRange{0, 120};
    clip.timeline_range = FrameRange{10, 60};
    clip.speed = Rational{1, 1};

    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 10), 0);
    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 11), 2);
    EXPECT_EQ(map_clip_frame(clip, Rational{30, 1}, 12), 4);
}

}  // namespace
}  // namespace rookie::nle
