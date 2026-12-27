#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "demo/demo_controller.h"
#include "media/video_encoder.h"

namespace rookie::nle {
namespace {

using demo::DemoController;

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_demo_test_" + generate_uuid_v7().to_string());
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

void encode_test_clip(const std::filesystem::path& path, std::size_t frame_count) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 800000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (std::size_t index = 0; index < frame_count; ++index) {
        FrameData frame;
        frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                              Timebase{Rational{30, 1}}};
        frame.source_frame = static_cast<FrameNumber>(index);
        frame.bytes.resize(16 * 16 * 4);
        for (std::size_t pixel = 0; pixel < frame.bytes.size(); pixel += 4) {
            frame.bytes[pixel] = static_cast<std::uint8_t>((index * 47) % 256);
            frame.bytes[pixel + 1] = static_cast<std::uint8_t>((index * 29) % 256);
            frame.bytes[pixel + 2] = static_cast<std::uint8_t>((index * 71) % 256);
            frame.bytes[pixel + 3] = 255;
        }
        ASSERT_TRUE(encoder.value().write_frame(frame).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
}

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
        for (int channel = 0; channel < channels; ++channel) {
            const double phase = kTwoPi * 440.0 * static_cast<double>(frame) /
                                 static_cast<double>(sample_rate);
            const auto sample = static_cast<std::int16_t>(
                std::lround(std::sin(phase) * 0.4 * 32767.0));
            write_u16(stream, static_cast<std::uint16_t>(sample));
        }
    }
}

bool ffmpeg_available() {
    return std::system("ffmpeg -hide_banner -version >/dev/null 2>&1") == 0;
}

bool mux_audio_video(const std::filesystem::path& video_path,
                     const std::filesystem::path& audio_path,
                     const std::filesystem::path& output_path) {
    const std::string command =
        "ffmpeg -hide_banner -loglevel error -y -i '" + video_path.string() +
        "' -i '" + audio_path.string() + "' -c:v copy -c:a aac -b:a 64k -shortest '" +
        output_path.string() + "'";
    return std::system(command.c_str()) == 0;
}

class RecordingPreviewSink final : public PreviewSink {
public:
    void on_frame(const PreviewFrame& frame) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        frames_.push_back(frame);
    }
    [[nodiscard]] std::size_t count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_.size();
    }

private:
    mutable std::mutex mutex_{};
    std::vector<PreviewFrame> frames_{};
};

class RecordingAudioSink final : public AudioSink {
public:
    base::Status submit(const AudioBuffer& buffer) override {
        if (buffer.sample_rate <= 0 || buffer.channels <= 0 ||
            buffer.samples.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "invalid test audio buffer");
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) {
            start_time_ = std::chrono::steady_clock::now();
            started_ = true;
        }
        sample_rate_ = buffer.sample_rate;
        channels_ = buffer.channels;
        submitted_frames_ += static_cast<std::int64_t>(
            buffer.samples.size() / static_cast<std::size_t>(buffer.channels));
        for (const float sample : buffer.samples) {
            peak_ = std::max(peak_, std::abs(sample));
        }
        ++buffer_count_;
        return base::Status::success();
    }

    void flush() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        started_ = false;
        submitted_frames_ = 0;
        peak_ = 0.0F;
        buffer_count_ = 0;
    }

    [[nodiscard]] std::int64_t played_samples() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!started_ || sample_rate_ <= 0) {
            return 0;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start_time_;
        const auto microseconds =
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        using Wide = __int128_t;
        const std::int64_t played = static_cast<std::int64_t>(
            (static_cast<Wide>(microseconds) * sample_rate_) / 1000000);
        return std::clamp<std::int64_t>(played, 0, submitted_frames_);
    }

    [[nodiscard]] std::int64_t queued_samples() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::clamp<std::int64_t>(submitted_frames_ - played_unlocked(), 0,
                                        submitted_frames_);
    }

    [[nodiscard]] std::size_t buffer_count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffer_count_;
    }
    [[nodiscard]] int sample_rate() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return sample_rate_;
    }
    [[nodiscard]] int channels() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return channels_;
    }
    [[nodiscard]] float peak() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return peak_;
    }

private:
    [[nodiscard]] std::int64_t played_unlocked() const {
        if (!started_ || sample_rate_ <= 0) {
            return 0;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start_time_;
        const auto microseconds =
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        using Wide = __int128_t;
        const std::int64_t played = static_cast<std::int64_t>(
            (static_cast<Wide>(microseconds) * sample_rate_) / 1000000);
        return std::clamp<std::int64_t>(played, 0, submitted_frames_);
    }

    mutable std::mutex mutex_{};
    bool started_{false};
    std::chrono::steady_clock::time_point start_time_{};
    int sample_rate_{0};
    int channels_{0};
    std::int64_t submitted_frames_{0};
    float peak_{0.0F};
    std::size_t buffer_count_{0};
};

template <typename Predicate>
bool wait_until(DemoController& controller, Predicate predicate,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        controller.poll();
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    controller.poll();
    return predicate();
}

template <typename Predicate>
bool wait_until_session(NleSession& session, Predicate predicate,
                        std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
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

std::unique_ptr<DemoController> open_ready_controller(
    const std::filesystem::path& path, std::shared_ptr<AudioSink> audio_sink = {}) {
    auto created = DemoController::create(path, std::move(audio_sink));
    EXPECT_TRUE(created.ok()) << created.status().message();
    if (!created.ok()) {
        return nullptr;
    }
    auto controller = std::move(created).value();
    const bool ready = wait_until(*controller, [&]() {
        return controller->failed() ||
               (controller->ready() && controller->latest_frame().has_value());
    });
    EXPECT_TRUE(ready);
    EXPECT_FALSE(controller->failed()) << controller->error();
    return controller;
}

TEST(DemoControllerTest, LoadsMediaAndRendersInitialPreviewFrame) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    encode_test_clip(media_path, 5);

    auto controller = open_ready_controller(media_path);
    ASSERT_NE(controller, nullptr);
    EXPECT_TRUE(controller->ready());
    EXPECT_FALSE(controller->failed());
    EXPECT_EQ(controller->duration(), 5);
    EXPECT_EQ(controller->resolution(), (Resolution{16, 16}));
    EXPECT_EQ(controller->frame_rate(), (Rational{30, 1}));
    EXPECT_EQ(controller->current_frame(), 0);
    EXPECT_FALSE(controller->playing());

    const auto frame = controller->latest_frame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->frame, 0);
    EXPECT_EQ(frame->resolution, (Resolution{16, 16}));
    ASSERT_NE(frame->image, nullptr);
    EXPECT_EQ(frame->image->bytes.size(), 16U * 16U * 4U);

    const auto pipeline = controller->pipeline_snapshot();
    ASSERT_TRUE(pipeline.has_value());
    EXPECT_FALSE(pipeline->nodes.empty());
    EXPECT_FALSE(pipeline->edges.empty());
    EXPECT_EQ(pipeline->frame, 0);
    const bool has_render_ports = std::any_of(
        pipeline->nodes.begin(), pipeline->nodes.end(), [](const PipelineNodeSnapshot& node) {
            return node.domain == "render" && !node.outputs.empty() &&
                   node.outputs.front().data_type == "video";
        });
    EXPECT_TRUE(has_render_ports);
    for (const auto& edge : pipeline->edges) {
        EXPECT_FALSE(edge.data_type.empty());
    }

    const auto snapshot = controller->timeline_snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    ASSERT_EQ(snapshot.value().tracks.size(), 1U);
    EXPECT_EQ(snapshot.value().tracks.front().kind, TrackKind::Video);
    EXPECT_FALSE(snapshot.value().tracks.front().parent_id.has_value());
    EXPECT_TRUE(snapshot.value().tracks.front().children.empty());
}

TEST(DemoControllerTest, SeeksStepsClampsAndTogglesPlayback) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    encode_test_clip(media_path, 8);

    auto controller = open_ready_controller(media_path);
    ASSERT_NE(controller, nullptr);

    ASSERT_TRUE(controller->seek(3).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 3;
    }));
    EXPECT_EQ(controller->current_frame(), 3);

    ASSERT_TRUE(controller->step(1).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 4;
    }));
    EXPECT_EQ(controller->current_frame(), 4);

    ASSERT_TRUE(controller->step(-10).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 0;
    }));
    EXPECT_EQ(controller->current_frame(), 0);

    ASSERT_TRUE(controller->seek(1000).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 7;
    }));
    EXPECT_EQ(controller->current_frame(), 7);

    ASSERT_TRUE(controller->set_loop(true).ok());
    EXPECT_TRUE(controller->loop());
    ASSERT_TRUE(controller->play().ok());
    EXPECT_TRUE(controller->playing());
    ASSERT_TRUE(controller->pause().ok());
    EXPECT_FALSE(controller->playing());
}

TEST(DemoControllerTest, AudioAssetOnVideoTrackAutoLinksChildAudioAndPlays) {
    TempDir directory;
    const auto audio_path = directory.path() / "tone.wav";
    write_test_wav(audio_path, 48000, 2, 9600);

    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    ASSERT_TRUE(session->media().import_media({audio_path}).ok());

    MediaAsset audio_asset;
    const bool imported = wait_until_session(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        audio_asset = assets.value().front();
        return !audio_asset.id.is_nil();
    });
    ASSERT_TRUE(imported);
    ASSERT_EQ(audio_asset.type, MediaType::Audio);
    ASSERT_GT(audio_asset.sample_rate, 0);
    ASSERT_GT(audio_asset.duration, 0);

    ProjectSettings settings;
    settings.resolution = {16, 16};
    settings.frame_rate = Rational{30, 1};
    settings.audio_sample_rate = 48000;
    ASSERT_TRUE(session->project().set_settings(settings).ok());

    auto track_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(track_result.ok()) << track_result.status().message();
    ASSERT_FALSE(track_result.value().affected.empty());
    const TrackId v1 = track_result.value().affected.front();

    InsertClipCommand insert;
    insert.track = v1;
    insert.media = audio_asset.id;
    insert.timeline_range = FrameRange{0, audio_asset.duration};
    insert.source_range = FrameRange{0, audio_asset.duration};
    insert.name = "Tone";
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    const TrackSnapshot* video_track = nullptr;
    const TrackSnapshot* audio_track = nullptr;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.kind == TrackKind::Video) {
            video_track = &track;
        } else if (track.kind == TrackKind::Audio) {
            audio_track = &track;
        }
    }
    ASSERT_NE(video_track, nullptr);
    ASSERT_NE(audio_track, nullptr);
    EXPECT_EQ(video_track->id, v1);
    EXPECT_FALSE(video_track->parent_id.has_value());
    ASSERT_EQ(video_track->children.size(), 1U);
    EXPECT_EQ(video_track->children.front().id, audio_track->id);
    EXPECT_EQ(audio_track->parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(audio_track->link_state, TrackLinkState::Linked);
    EXPECT_EQ(audio_track->linked_track_id, std::optional<TrackId>{v1});
    ASSERT_EQ(video_track->clips.size(), 1U);
    ASSERT_EQ(audio_track->clips.size(), 1U);
    EXPECT_EQ(audio_track->clips.front().timeline_range,
              video_track->clips.front().timeline_range);

    auto preview_sink = std::make_shared<RecordingPreviewSink>();
    auto audio_sink = std::make_shared<RecordingAudioSink>();
    ASSERT_TRUE(session->playback().set_preview_sink(preview_sink).ok());
    ASSERT_TRUE(session->playback().set_audio_sink(audio_sink).ok());
    ASSERT_TRUE(session->playback()
                    .set_playback_range(FrameRange{0, audio_asset.duration}, false)
                    .ok());
    ASSERT_TRUE(session->playback().seek(0).ok());
    ASSERT_TRUE(session->playback().play().ok());
    const bool finished = wait_until_session(*session, [&]() {
        auto state = session->playback().state();
        return state.ok() && !state.value().playing;
    });
    ASSERT_TRUE(finished);
    EXPECT_GT(preview_sink->count(), 0U);
    EXPECT_GT(audio_sink->buffer_count(), 0U);
    EXPECT_EQ(audio_sink->sample_rate(), 48000);
    EXPECT_EQ(audio_sink->channels(), 2);
    EXPECT_GT(audio_sink->peak(), 0.1F);
}

TEST(DemoControllerTest, AudioBearingMediaCreatesLinkedChildAudioTrack) {
    if (!ffmpeg_available()) {
        GTEST_SKIP() << "ffmpeg CLI is required to mux the audio-bearing fixture";
    }
    TempDir directory;
    const auto video_path = directory.path() / "video.mp4";
    const auto audio_path = directory.path() / "audio.wav";
    const auto media_path = directory.path() / "clip.mp4";
    encode_test_clip(video_path, 6);
    write_test_wav(audio_path, 48000, 2, 9600);
    ASSERT_TRUE(mux_audio_video(video_path, audio_path, media_path));

    auto audio_sink = std::make_shared<RecordingAudioSink>();
    auto controller = open_ready_controller(media_path, audio_sink);
    ASSERT_NE(controller, nullptr);
    ASSERT_TRUE(controller->ready());
    ASSERT_FALSE(controller->failed()) << controller->error();

    const auto snapshot = controller->timeline_snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    const TrackSnapshot* video_track = nullptr;
    const TrackSnapshot* audio_track = nullptr;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.kind == TrackKind::Video) {
            video_track = &track;
        } else if (track.kind == TrackKind::Audio) {
            audio_track = &track;
        }
    }
    ASSERT_NE(video_track, nullptr);
    ASSERT_NE(audio_track, nullptr);
    EXPECT_FALSE(video_track->parent_id.has_value());
    ASSERT_EQ(video_track->children.size(), 1U);
    EXPECT_EQ(video_track->children.front().id, audio_track->id);
    EXPECT_EQ(audio_track->parent_id, std::optional<TrackId>{video_track->id});
    EXPECT_EQ(audio_track->link_state, TrackLinkState::Linked);
    EXPECT_EQ(audio_track->linked_track_id,
              std::optional<TrackId>{video_track->id});
    ASSERT_EQ(video_track->clips.size(), 1U);
    ASSERT_EQ(audio_track->clips.size(), 1U);
    EXPECT_EQ(audio_track->clips.front().timeline_range,
              video_track->clips.front().timeline_range);

    ASSERT_TRUE(controller->play().ok());
    const bool played = wait_until(*controller, [&]() {
        return audio_sink->buffer_count() > 0 && !controller->playing();
    });
    ASSERT_TRUE(played);
    EXPECT_FALSE(controller->failed()) << controller->error();
    EXPECT_EQ(audio_sink->sample_rate(), 48000);
    EXPECT_EQ(audio_sink->channels(), 2);
    EXPECT_GT(audio_sink->peak(), 0.1F);
}

TEST(DemoControllerTest, RejectsMissingMediaFile) {
    TempDir directory;
    const auto missing = directory.path() / "missing.mp4";
    const auto created = DemoController::create(missing);
    ASSERT_FALSE(created.ok());
    EXPECT_EQ(created.status().code(), base::ErrorCode::kNotFound);
}

}  // namespace
}  // namespace rookie::nle
