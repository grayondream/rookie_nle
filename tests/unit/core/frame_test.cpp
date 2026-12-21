#include <gtest/gtest.h>

#include "core/frame.h"

namespace rookie::nle {
namespace {

TEST(FrameRangeTest, ComputesEndAndIntersection) {
    const FrameRange range{10, 20};
    EXPECT_EQ(range.end(), 30);
    EXPECT_TRUE(range.contains(10));
    EXPECT_TRUE(range.contains(29));
    EXPECT_FALSE(range.contains(30));
    EXPECT_FALSE(range.empty());

    const FrameRange other{25, 10};
    const auto overlap = range.intersect(other);
    ASSERT_TRUE(overlap.has_value());
    EXPECT_EQ(overlap->start, 25);
    EXPECT_EQ(overlap->duration, 5);
}

TEST(FrameRangeTest, RejectsOverflowingOrNegativeRange) {
    EXPECT_FALSE((FrameRange{0, -1}.valid()));
    EXPECT_FALSE((FrameRange{-1, 1}.valid()));
    FrameRange huge{0, 0};
    huge.start = std::numeric_limits<FrameNumber>::max();
    huge.duration = 1;
    EXPECT_FALSE(huge.valid());
}

TEST(RationalTest, NormalizesSignAndGcd) {
    const Rational rate{30000, 1001};
    EXPECT_EQ(rate.num, 30000);
    EXPECT_EQ(rate.den, 1001);
    const Rational reduced{60000, 2002};
    EXPECT_EQ(reduced, rate);
    EXPECT_EQ((Rational{-4, -8}), (Rational{1, 2}));
    EXPECT_FALSE((Rational{1, 0}.valid()));
}

}  // namespace
}  // namespace rookie::nle
