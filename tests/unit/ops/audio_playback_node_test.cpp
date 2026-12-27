#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <vector>

#include "ops/audio_playback_node.h"
#include "schedule/playback_clock.h"
#include "timeline/timeline.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_audio_node_" + generate_uuid_v7().to_string());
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

void write_constant_wav(const std::filesystem::path& path, int sample_rate, int channels,
                        std::size_t frames, std::int16_t value) {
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
    for (std::size_t frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            write_u16(stream, static_cast<std::uint16_t>(value));
        }
    }
}

class ImmediateRecordingSink final : public AudioSink {
public:
    base::Status submit(const AudioBuffer& buffer) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        sample_rate_ = buffer.sample_rate;
        channels_ = buffer.channels;
        submitted_frames_ += static_cast<std::int64_t>(
            buffer.samples.size() / static_cast<std::size_t>(buffer.channels));
        samples_.insert(samples_.end(), buffer.samples.begin(), buffer.samples.end());
        return base::Status::success();
    }
    void flush() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        submitted_frames_ = 0;
        samples_.clear();
    }
    [[nodiscard]] std::int64_t played_samples() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return submitted_frames_;
    }
    [[nodiscard]] std::int64_t queued_samples() const override {
        return 0;
    }
    [[nodiscard]] std::vector<float> samples() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return samples_;
    }

private:
    mutable std::mutex mutex_{};
    int sample_rate_{0};
    int channels_{0};
    std::int64_t submitted_frames_{0};
    std::vector<float> samples_{};
};

TEST(AudioPlaybackNodeTest, PreservesContinuousPcmAcrossChunkAndResampleBoundaries) {
    TempDir directory;
    const auto path = directory.path() / "constant_44k.wav";
    write_constant_wav(path, 44100, 2, 4410, 8192);

    MediaRef media;
    media.media_id = generate_uuid_v7();
    media.path = path.string();
    media.sample_rate = 44100;

    Clip clip;
    clip.id = generate_uuid_v7();
    clip.name = "constant";
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 3};
    clip.timeline_range = FrameRange{0, 3};
    clip.speed = Rational{1, 1};

    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Audio;
    track.name = "A1";
    track.clips.push_back(clip);

    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    timeline.audio_sample_rate = 48000;
    timeline.tracks.push_back(track);

    auto sink = std::make_shared<ImmediateRecordingSink>();
    auto clock = std::make_shared<AudioPlaybackClock>(Rational{30, 1}, 48000, 0);
    AudioPlaybackNode node(generate_uuid_v7(), timeline, {}, FrameRange{0, 3},
                           Rational{30, 1}, 48000, sink, clock, nullptr, 0);
    OperationContext context;
    const base::Status status = node.execute(context);
    ASSERT_TRUE(status.ok()) << status.message();
    EXPECT_EQ(clock->current_frame(), 3);

    const std::vector<float> samples = sink->samples();
    ASSERT_GE(samples.size(), static_cast<std::size_t>(4800 * 2));
    EXPECT_EQ(samples.size() % 2U, 0U);
    const std::size_t total_frames = samples.size() / 2U;
    EXPECT_GE(total_frames, 4790U);
    float min_value = 1.0F;
    float max_value = -1.0F;
    for (std::size_t frame = 256; frame < total_frames - 256; ++frame) {
        for (int channel = 0; channel < 2; ++channel) {
            const float value = samples[frame * 2U + static_cast<std::size_t>(channel)];
            min_value = std::min(min_value, value);
            max_value = std::max(max_value, value);
        }
    }
    EXPECT_NEAR(min_value, 0.25F, 0.03F);
    EXPECT_NEAR(max_value, 0.25F, 0.03F);
}

TEST(AudioPlaybackNodeTest, PlaysLinkedChildAudioAndHonorsParentMuteDisableSolo) {
    TempDir directory;
    const auto root_path = directory.path() / "root.wav";
    const auto child_path = directory.path() / "child.wav";
    write_constant_wav(root_path, 48000, 2, 9600, 16384);
    write_constant_wav(child_path, 48000, 2, 9600, 8192);

    auto make_media = [](const std::filesystem::path& path) {
        MediaRef media;
        media.media_id = generate_uuid_v7();
        media.path = path.string();
        media.sample_rate = 48000;
        return media;
    };
    auto make_clip = [](const MediaRef& media) {
        Clip clip;
        clip.id = generate_uuid_v7();
        clip.source = media;
        clip.source_frame_rate = Rational{30, 1};
        clip.source_range = FrameRange{0, 6};
        clip.timeline_range = FrameRange{0, 6};
        clip.speed = Rational{1, 1};
        return clip;
    };

    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    video.name = "V1";
    video.layer = 0;

    Track child;
    child.id = generate_uuid_v7();
    child.kind = TrackKind::Audio;
    child.name = "Linked";
    child.layer = 0;
    child.parent_id = video.id;
    child.link_state = TrackLinkState::Linked;
    child.linked_track_id = video.id;
    child.clips.push_back(make_clip(make_media(child_path)));

    Track detached;
    detached.id = generate_uuid_v7();
    detached.kind = TrackKind::Audio;
    detached.name = "Detached";
    detached.layer = 1;
    detached.link_state = TrackLinkState::Detached;
    detached.linked_track_id = video.id;
    detached.clips.push_back(make_clip(make_media(root_path)));

    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    timeline.audio_sample_rate = 48000;
    timeline.tracks = {video, child, detached};

    auto render_peak = [](const Timeline& input) {
        auto sink = std::make_shared<ImmediateRecordingSink>();
        auto clock = std::make_shared<AudioPlaybackClock>(Rational{30, 1}, 48000, 0);
        AudioPlaybackNode node(generate_uuid_v7(), input, {}, FrameRange{0, 6},
                               Rational{30, 1}, 48000, sink, clock, nullptr, 0);
        OperationContext context;
        const base::Status status = node.execute(context);
        EXPECT_TRUE(status.ok()) << status.message();
        float peak = 0.0F;
        for (const float sample : sink->samples()) {
            peak = std::max(peak, std::abs(sample));
        }
        return peak;
    };

    EXPECT_NEAR(render_peak(timeline), 0.75F, 0.06F);

    timeline.find_track(video.id)->enabled = false;
    EXPECT_NEAR(render_peak(timeline), 0.5F, 0.06F);
    timeline.find_track(video.id)->enabled = true;

    timeline.find_track(video.id)->muted = true;
    EXPECT_NEAR(render_peak(timeline), 0.5F, 0.06F);
    timeline.find_track(video.id)->muted = false;

    timeline.find_track(child.id)->solo = true;
    EXPECT_NEAR(render_peak(timeline), 0.25F, 0.05F);
    timeline.find_track(child.id)->solo = false;

    timeline.find_track(video.id)->solo = true;
    EXPECT_NEAR(render_peak(timeline), 0.25F, 0.05F);
    timeline.find_track(video.id)->solo = false;

    timeline.find_track(child.id)->enabled = false;
    EXPECT_NEAR(render_peak(timeline), 0.5F, 0.06F);
}

}  // namespace
}  // namespace rookie::nle
