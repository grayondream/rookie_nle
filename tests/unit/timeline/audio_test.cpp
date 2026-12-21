#include <gtest/gtest.h>

#include "timeline/audio.h"

namespace rookie::nle {
namespace {

TEST(AudioMappingTest, ConvertsFramesToSamplesWithoutFloatingPoint) {
    EXPECT_EQ(audio_sample_for_frame(0, Rational{30, 1}, 48000), 0);
    EXPECT_EQ(audio_sample_for_frame(1, Rational{30, 1}, 48000), 1600);
    EXPECT_EQ(audio_sample_for_frame(1, Rational{24000, 1001}, 48000), 2002);
    EXPECT_EQ(audio_sample_for_frame(24, Rational{24000, 1001}, 48000), 48048);
    EXPECT_EQ(audio_sample_for_frame(1, Rational{0, 1}, 48000), 0);
}

TEST(AudioMappingTest, ConvertsSamplesBackToFrames) {
    EXPECT_EQ(frame_for_audio_sample(1600, Rational{30, 1}, 48000), 1);
    EXPECT_EQ(frame_for_audio_sample(48048, Rational{24000, 1001}, 48000), 24);
    EXPECT_EQ(frame_for_audio_sample(-5, Rational{30, 1}, 48000), 0);
}

TEST(AudioWorkDescTest, ProducesStableBlockAndTimeStretchDescription) {
    const AudioWorkDesc desc = make_audio_work_desc(
        AudioWorkDesc::Kind::TimeStretch, Rational{3, 2}, 48000);
    EXPECT_EQ(desc.kind, AudioWorkDesc::Kind::TimeStretch);
    EXPECT_EQ(desc.ratio, (Rational{3, 2}));
    EXPECT_EQ(desc.sample_rate, 48000);
    EXPECT_EQ(desc.block_samples, kAudioBlockSamples);
    EXPECT_EQ(kAudioBlockSamples, 1024);
}

}  // namespace
}  // namespace rookie::nle
