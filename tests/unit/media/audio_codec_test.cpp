#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "media/audio_decoder.h"
#include "nle/nle.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_audio_test_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    [[nodiscard]] const std::filesystem::path& path() const {
        return path_;
    }

private:
    std::filesystem::path path_;
};

void write_u16(std::ofstream& stream, std::uint16_t value) {
    const char bytes[2] = {static_cast<char>(value & 0xFF),
                           static_cast<char>((value >> 8) & 0xFF)};
    stream.write(bytes, 2);
}

void write_u32(std::ofstream& stream, std::uint32_t value) {
    const char bytes[4] = {static_cast<char>(value & 0xFF),
                           static_cast<char>((value >> 8) & 0xFF),
                           static_cast<char>((value >> 16) & 0xFF),
                           static_cast<char>((value >> 24) & 0xFF)};
    stream.write(bytes, 4);
}

void write_test_wav(const std::filesystem::path& path, int sample_rate, int channels,
                    std::size_t frames) {
    const std::uint32_t data_bytes =
        static_cast<std::uint32_t>(frames * static_cast<std::size_t>(channels) * 2U);
    std::ofstream stream(path, std::ios::binary);
    ASSERT_TRUE(stream.is_open());
    stream.write("RIFF", 4);
    write_u32(stream, 36U + data_bytes);
    stream.write("WAVE", 4);
    stream.write("fmt ", 4);
    write_u32(stream, 16);
    write_u16(stream, 1);
    write_u16(stream, static_cast<std::uint16_t>(channels));
    write_u32(stream, static_cast<std::uint32_t>(sample_rate));
    write_u32(stream, static_cast<std::uint32_t>(sample_rate * channels * 2));
    write_u16(stream, static_cast<std::uint16_t>(channels * 2));
    write_u16(stream, 16);
    stream.write("data", 4);
    write_u32(stream, data_bytes);
    constexpr double kTwoPi = 6.28318530717958647692;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const double phase = kTwoPi * 440.0 * static_cast<double>(frame) /
                             static_cast<double>(sample_rate);
        for (int channel = 0; channel < channels; ++channel) {
            const double value = std::sin(phase + (channel == 0 ? 0.0 : 0.5)) * 0.4;
            const auto sample = static_cast<std::int16_t>(std::lround(value * 32767.0));
            write_u16(stream, static_cast<std::uint16_t>(sample));
        }
    }
}

template <typename Predicate>
bool wait_until(NleSession& session, Predicate predicate,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        session.events().poll_events();
        session.events().poll_job_events();
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    session.events().poll_events();
    session.events().poll_job_events();
    return predicate();
}

TEST(AudioCodecTest, DecodesWavToFloatPcmAndSeeksBySample) {
    TempDir directory;
    const auto path = directory.path() / "tone.wav";
    write_test_wav(path, 48000, 2, 4800);

    AudioDecodeOptions options;
    options.target_sample_rate = 48000;
    options.target_channels = 2;
    auto decoder = AudioDecoder::open(path, options);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    EXPECT_TRUE(decoder.value().is_open());
    EXPECT_EQ(decoder.value().backend_kind(), AudioCodecBackendKind::FFmpeg);
    EXPECT_EQ(decoder.value().info().sample_rate, 48000);
    EXPECT_EQ(decoder.value().info().channels, 2);
    EXPECT_GE(decoder.value().info().duration_ms, 90);

    auto first = decoder.value().decode_next();
    ASSERT_TRUE(first.ok()) << first.status().message();
    ASSERT_TRUE(first.value().has_value());
    EXPECT_EQ(first.value()->sample_rate, 48000);
    EXPECT_EQ(first.value()->channels, 2);
    EXPECT_FALSE(first.value()->samples.empty());
    float peak = 0.0F;
    for (const float sample : first.value()->samples) {
        peak = std::max(peak, std::abs(sample));
    }
    EXPECT_GT(peak, 0.1F);

    const base::Status seek = decoder.value().seek_sample(2400);
    ASSERT_TRUE(seek.ok()) << seek.message();
    auto after_seek = decoder.value().decode_next();
    ASSERT_TRUE(after_seek.ok()) << after_seek.status().message();
    ASSERT_TRUE(after_seek.value().has_value());
    EXPECT_GE(after_seek.value()->start_sample, 2400);
    EXPECT_LT(after_seek.value()->start_sample, 2400 + 2048);
    EXPECT_FALSE(after_seek.value()->samples.empty());

    const base::Status negative = decoder.value().seek_sample(-1);
    EXPECT_FALSE(negative.ok());
}

TEST(AudioCodecTest, ProducesContiguousChunksWhenResampling) {
    TempDir directory;
    const auto path = directory.path() / "tone_44k.wav";
    write_test_wav(path, 44100, 2, 4410);

    AudioDecodeOptions options;
    options.target_sample_rate = 48000;
    options.target_channels = 2;
    auto decoder = AudioDecoder::open(path, options);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();

    std::int64_t expected_start = -1;
    std::int64_t total_frames = 0;
    int chunks = 0;
    while (true) {
        auto chunk = decoder.value().decode_next();
        ASSERT_TRUE(chunk.ok()) << chunk.status().message();
        if (!chunk.value().has_value()) {
            break;
        }
        const AudioPcmChunk& pcm = *chunk.value();
        const std::int64_t frames = static_cast<std::int64_t>(
            pcm.samples.size() / static_cast<std::size_t>(pcm.channels));
        if (expected_start < 0) {
            EXPECT_EQ(pcm.start_sample, 0);
            expected_start = pcm.start_sample;
        }
        EXPECT_EQ(pcm.start_sample, expected_start) << "chunk " << chunks;
        expected_start += frames;
        total_frames += frames;
        ++chunks;
    }
    EXPECT_GT(chunks, 1);
    EXPECT_NEAR(static_cast<double>(total_frames), 4800.0, 2.0);

    ASSERT_TRUE(decoder.value().seek_sample(1200).ok());
    expected_start = -1;
    int post_seek_chunks = 0;
    while (true) {
        auto chunk = decoder.value().decode_next();
        ASSERT_TRUE(chunk.ok()) << chunk.status().message();
        if (!chunk.value().has_value()) {
            break;
        }
        const AudioPcmChunk& pcm = *chunk.value();
        const std::int64_t frames = static_cast<std::int64_t>(
            pcm.samples.size() / static_cast<std::size_t>(pcm.channels));
        if (expected_start < 0) {
            EXPECT_EQ(pcm.start_sample, 1200);
            expected_start = pcm.start_sample;
        }
        EXPECT_EQ(pcm.start_sample, expected_start)
            << "post-seek chunk " << post_seek_chunks;
        expected_start += frames;
        ++post_seek_chunks;
    }
    EXPECT_GT(post_seek_chunks, 1);
    EXPECT_NEAR(static_cast<double>(expected_start), 4800.0, 2.0);
}

TEST(AudioCodecTest, RejectsMissingAudioFile) {
    TempDir directory;
    auto decoder = AudioDecoder::open(directory.path() / "missing.wav");
    ASSERT_FALSE(decoder.ok());
    EXPECT_EQ(decoder.status().code(), base::ErrorCode::kNotFound);
}

TEST(AudioCodecTest, ImportsAudioOnlyMediaAndReportsCapability) {
    TempDir directory;
    const auto path = directory.path() / "tone.wav";
    write_test_wav(path, 48000, 2, 4800);

    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    EXPECT_TRUE(session->capabilities().audio_playback);
    ASSERT_TRUE(session->media().import_media({path}).ok());
    MediaAsset asset;
    const bool imported = wait_until(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        asset = assets.value().front();
        return true;
    });
    ASSERT_TRUE(imported);
    EXPECT_EQ(asset.type, MediaType::Audio);
    EXPECT_EQ(asset.sample_rate, 48000);
    EXPECT_GT(asset.duration, 0);
}

}  // namespace
}  // namespace rookie::nle
