#include <gtest/gtest.h>

#include <thread>

#include "schedule/playback_clock.h"

namespace rookie::nle {
namespace {

TEST(AudioPlaybackClockTest, ConvertsSamplesToFramesWithIntegerMath) {
    AudioPlaybackClock clock(Rational{30, 1}, 48000);
    EXPECT_TRUE(clock.is_audio_driven());
    EXPECT_EQ(clock.current_frame(), 0);
    clock.set_played_samples(1599);
    EXPECT_EQ(clock.current_frame(), 0);
    clock.set_played_samples(1600);
    EXPECT_EQ(clock.current_frame(), 1);
    clock.set_played_samples(3200);
    EXPECT_EQ(clock.current_frame(), 2);
}

TEST(AudioPlaybackClockTest, HandlesFractionalFrameRates) {
    AudioPlaybackClock clock(Rational{24000, 1001}, 48000);
    clock.set_played_samples(2002);
    EXPECT_EQ(clock.current_frame(), 1);
    clock.set_played_samples(4004);
    EXPECT_EQ(clock.current_frame(), 2);
    clock.set_played_samples(48048);
    EXPECT_EQ(clock.current_frame(), 24);
}

TEST(AudioPlaybackClockTest, RejectsInvalidConfiguration) {
    AudioPlaybackClock clock(Rational{0, 1}, 0);
    EXPECT_FALSE(clock.valid());
    clock.set_played_samples(1000);
    EXPECT_EQ(clock.current_frame(), 0);
}

TEST(SystemPlaybackClockTest, AdvancesMonotonicallyFromStartFrame) {
    SystemPlaybackClock clock(Rational{30, 1}, 10);
    EXPECT_FALSE(clock.is_audio_driven());
    const FrameNumber first = clock.current_frame();
    EXPECT_GE(first, 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_GE(clock.current_frame(), first);
}

}  // namespace
}  // namespace rookie::nle
