#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "media/video_encoder.h"
#include "nle/nle.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_audio_playback_" + generate_uuid_v7().to_string());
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
        for (int channel = 0; channel < channels; ++channel) {
            const double phase = kTwoPi * 440.0 * static_cast<double>(frame) /
                                 static_cast<double>(sample_rate);
            const auto sample = static_cast<std::int16_t>(
                std::lround(std::sin(phase) * 0.4 * 32767.0));
            write_u16(stream, static_cast<std::uint16_t>(sample));
        }
    }
}

void write_test_video(const std::filesystem::path& path, std::size_t frame_count) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 400000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (std::size_t index = 0; index < frame_count; ++index) {
        FrameData frame;
        frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                              Timebase{Rational{30, 1}}};
        frame.source_frame = static_cast<FrameNumber>(index);
        frame.bytes.assign(16 * 16 * 4, static_cast<std::uint8_t>(40 + index * 30));
        ASSERT_TRUE(encoder.value().write_frame(frame).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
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
    [[nodiscard]] std::vector<PreviewFrame> frames() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_;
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
        buffers_.push_back(buffer);
        for (const float sample : buffer.samples) {
            peak_ = std::max(peak_, std::abs(sample));
        }
        return base::Status::success();
    }

    void flush() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        submitted_frames_ = 0;
        started_ = false;
        buffers_.clear();
    }

    [[nodiscard]] std::int64_t played_samples() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!started_ || sample_rate_ <= 0) {
            return 0;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start_time_;
        const auto microseconds =
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        return elapsed_played_unlocked(microseconds);
    }

    [[nodiscard]] std::int64_t queued_samples() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::clamp<std::int64_t>(submitted_frames_ - played_unlocked(), 0,
                                        submitted_frames_);
    }

    [[nodiscard]] std::size_t buffer_count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return buffers_.size();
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
    [[nodiscard]] std::int64_t elapsed_played_unlocked(std::int64_t microseconds) const {
        using Wide = __int128_t;
        const std::int64_t played = static_cast<std::int64_t>(
            (static_cast<Wide>(microseconds) * sample_rate_) / 1000000);
        return std::clamp<std::int64_t>(played, 0, submitted_frames_);
    }

    [[nodiscard]] std::int64_t played_unlocked() const {
        if (!started_ || sample_rate_ <= 0) {
            return 0;
        }
        const auto elapsed = std::chrono::steady_clock::now() - start_time_;
        const auto microseconds =
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        return elapsed_played_unlocked(microseconds);
    }

    mutable std::mutex mutex_{};
    bool started_{false};
    std::chrono::steady_clock::time_point start_time_{};
    int sample_rate_{0};
    int channels_{0};
    std::int64_t submitted_frames_{0};
    float peak_{0.0F};
    std::vector<AudioBuffer> buffers_{};
};

template <typename Predicate>
bool wait_until(NleSession& session, Predicate predicate,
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

TEST(AudioPlaybackTest, PlaysTimelineAudioDrivenByAudioClock) {
    TempDir directory;
    const auto video_path = directory.path() / "video.mp4";
    const auto audio_path = directory.path() / "audio.wav";
    write_test_video(video_path, 6);
    write_test_wav(audio_path, 48000, 2, 9600);

    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    ASSERT_TRUE(session->media().import_media({video_path, audio_path}).ok());

    MediaAsset video_asset;
    MediaAsset audio_asset;
    const bool imported = wait_until(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().size() < 2) {
            return false;
        }
        for (const MediaAsset& asset : assets.value()) {
            if (asset.type == MediaType::Video) {
                video_asset = asset;
            } else if (asset.type == MediaType::Audio) {
                audio_asset = asset;
            }
        }
        return !video_asset.id.is_nil() && !audio_asset.id.is_nil();
    });
    ASSERT_TRUE(imported);

    ProjectSettings settings;
    settings.resolution = {16, 16};
    settings.frame_rate = Rational{30, 1};
    settings.audio_sample_rate = 48000;
    ASSERT_TRUE(session->project().set_settings(settings).ok());

    const TrackId video_track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand video_insert;
    video_insert.track = video_track;
    video_insert.media = video_asset.id;
    video_insert.timeline_range = FrameRange{0, 6};
    video_insert.source_range = FrameRange{0, 6};
    ASSERT_TRUE(session->edit().submit(video_insert).ok());

    const TrackId audio_track =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "A1"}).value().affected[0];
    InsertClipCommand audio_insert;
    audio_insert.track = audio_track;
    audio_insert.media = audio_asset.id;
    audio_insert.timeline_range = FrameRange{0, 6};
    audio_insert.source_range = FrameRange{0, 6};
    ASSERT_TRUE(session->edit().submit(audio_insert).ok());

    auto pipeline = session->timeline().pipeline(0);
    ASSERT_TRUE(pipeline.ok()) << pipeline.status().message();
    EXPECT_EQ(pipeline.value().frame, 0);
    EXPECT_GT(pipeline.value().timeline_version, 0);
    std::map<std::string, int> kind_counts;
    std::map<std::string, const PipelineNodeSnapshot*> nodes_by_id;
    for (const PipelineNodeSnapshot& node : pipeline.value().nodes) {
        ++kind_counts[node.kind];
        EXPECT_TRUE(nodes_by_id.emplace(node.id, &node).second);
        EXPECT_FALSE(node.label.empty());
        EXPECT_FALSE(node.domain.empty());
        if (node.domain == "render") {
            EXPECT_FALSE(node.work_kind.empty());
        }
    }
    EXPECT_GT(kind_counts["clip_source"], 0);
    EXPECT_GT(kind_counts["decoder"], 0);
    EXPECT_GT(kind_counts["composite"], 0);
    EXPECT_GT(kind_counts["output"], 0);
    EXPECT_GT(kind_counts["audio_playback"], 0);
    EXPECT_GT(kind_counts["audio_sink"], 0);
    EXPECT_EQ(kind_counts["audio_source"], 0);
    EXPECT_EQ(kind_counts["audio_decoder"], 0);
    EXPECT_EQ(kind_counts["audio_mix"], 0);

    const auto clip_it = std::find_if(
        pipeline.value().nodes.begin(), pipeline.value().nodes.end(),
        [](const PipelineNodeSnapshot& node) { return node.kind == "clip_source"; });
    ASSERT_NE(clip_it, pipeline.value().nodes.end());
    EXPECT_EQ(clip_it->domain, "render");
    ASSERT_EQ(clip_it->outputs.size(), 1U);
    EXPECT_EQ(clip_it->outputs.front().data_type, "video");
    EXPECT_EQ(clip_it->outputs.front().format, "RGBA8");
    EXPECT_GT(clip_it->outputs.front().resolution.width, 0);
    EXPECT_TRUE(clip_it->outputs.front().frame_rate.valid());
    EXPECT_TRUE(clip_it->outputs.front().connected);
    EXPECT_FALSE(clip_it->outputs.front().connected_node.empty());
    EXPECT_NE(std::find(clip_it->resources.begin(), clip_it->resources.end(), "cpu"),
              clip_it->resources.end());

    const auto audio_it = std::find_if(
        pipeline.value().nodes.begin(), pipeline.value().nodes.end(),
        [](const PipelineNodeSnapshot& node) { return node.kind == "audio_playback"; });
    ASSERT_NE(audio_it, pipeline.value().nodes.end());
    EXPECT_EQ(audio_it->domain, "operation");
    EXPECT_TRUE(audio_it->stateful);
    ASSERT_EQ(audio_it->inputs.size(), 1U);
    EXPECT_EQ(audio_it->inputs.front().name, "timeline");
    EXPECT_EQ(audio_it->inputs.front().data_type, "timeline_snapshot");
    ASSERT_EQ(audio_it->outputs.size(), 1U);
    EXPECT_EQ(audio_it->outputs.front().name, "audio");
    EXPECT_EQ(audio_it->outputs.front().data_type, "pcm_stream");
    EXPECT_TRUE(audio_it->outputs.front().connected);
    for (const char* resource : {"cpu", "decoder", "io"}) {
        EXPECT_NE(std::find(audio_it->resources.begin(), audio_it->resources.end(), resource),
                  audio_it->resources.end());
    }

    const auto sink_it = std::find_if(
        pipeline.value().nodes.begin(), pipeline.value().nodes.end(),
        [](const PipelineNodeSnapshot& node) { return node.kind == "audio_sink"; });
    ASSERT_NE(sink_it, pipeline.value().nodes.end());
    EXPECT_EQ(sink_it->domain, "endpoint");
    ASSERT_EQ(sink_it->inputs.size(), 1U);
    EXPECT_EQ(sink_it->inputs.front().data_type, "pcm_stream");
    EXPECT_TRUE(sink_it->inputs.front().connected);
    EXPECT_EQ(sink_it->inputs.front().connected_node, audio_it->id);

    EXPECT_FALSE(pipeline.value().edges.empty());
    for (const PipelineEdgeSnapshot& edge : pipeline.value().edges) {
        const auto from = nodes_by_id.find(edge.from);
        const auto to = nodes_by_id.find(edge.to);
        ASSERT_NE(from, nodes_by_id.end());
        ASSERT_NE(to, nodes_by_id.end());
        EXPECT_FALSE(edge.data_type.empty());
        ASSERT_GT(from->second->outputs.size(), static_cast<std::size_t>(edge.from_port));
        ASSERT_GT(to->second->inputs.size(), static_cast<std::size_t>(edge.to_port));
        EXPECT_EQ(from->second->outputs[static_cast<std::size_t>(edge.from_port)].data_type,
                  edge.data_type);
        EXPECT_EQ(from->second->outputs[static_cast<std::size_t>(edge.from_port)].connected_node,
                  edge.to);
        EXPECT_EQ(to->second->inputs[static_cast<std::size_t>(edge.to_port)].connected_node,
                  edge.from);
    }

    auto preview_sink = std::make_shared<RecordingPreviewSink>();
    auto audio_sink = std::make_shared<RecordingAudioSink>();
    ASSERT_TRUE(session->playback().set_preview_sink(preview_sink).ok());
    ASSERT_TRUE(session->playback().set_audio_sink(audio_sink).ok());
    ASSERT_TRUE(session->playback().set_playback_range(FrameRange{0, 6}, false).ok());
    ASSERT_TRUE(session->playback().seek(0).ok());
    ASSERT_TRUE(session->playback().play().ok());
    const bool finished = wait_until(*session, [&]() {
        auto state = session->playback().state();
        return state.ok() && !state.value().playing;
    });
    ASSERT_TRUE(finished);

    EXPECT_GT(audio_sink->buffer_count(), 0U);
    EXPECT_EQ(audio_sink->sample_rate(), 48000);
    EXPECT_EQ(audio_sink->channels(), 2);
    EXPECT_GT(audio_sink->peak(), 0.1F);
    EXPECT_GT(preview_sink->count(), 0U);
    auto frames = preview_sink->frames();
    ASSERT_FALSE(frames.empty());
    EXPECT_GE(frames.back().frame, 0);
}

TEST(AudioPlaybackTest, PlaysLinkedChildAudioAndHonorsParentMuteDisableSolo) {
    TempDir directory;
    const auto video_path = directory.path() / "video.mp4";
    const auto audio_path = directory.path() / "audio.wav";
    write_test_video(video_path, 6);
    write_test_wav(audio_path, 48000, 2, 9600);

    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    ASSERT_TRUE(session->media().import_media({video_path, audio_path}).ok());

    MediaAsset video_asset;
    MediaAsset audio_asset;
    const bool imported = wait_until(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().size() < 2) {
            return false;
        }
        for (const MediaAsset& asset : assets.value()) {
            if (asset.type == MediaType::Video) {
                video_asset = asset;
            } else if (asset.type == MediaType::Audio) {
                audio_asset = asset;
            }
        }
        return !video_asset.id.is_nil() && !audio_asset.id.is_nil();
    });
    ASSERT_TRUE(imported);

    ProjectSettings settings;
    settings.resolution = {16, 16};
    settings.frame_rate = Rational{30, 1};
    settings.audio_sample_rate = 48000;
    ASSERT_TRUE(session->project().set_settings(settings).ok());

    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand video_insert;
    video_insert.track = v1;
    video_insert.media = video_asset.id;
    video_insert.timeline_range = FrameRange{0, 6};
    video_insert.source_range = FrameRange{0, 6};
    video_insert.link_audio = false;
    ASSERT_TRUE(session->edit().submit(video_insert).ok());

    const TrackId child_audio =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "Linked", v1})
            .value().affected[0];
    InsertClipCommand child_insert;
    child_insert.track = child_audio;
    child_insert.media = audio_asset.id;
    child_insert.timeline_range = FrameRange{0, 6};
    child_insert.source_range = FrameRange{0, 6};
    child_insert.link_audio = false;
    ASSERT_TRUE(session->edit().submit(child_insert).ok());

    const TrackId detached_audio =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 1, "Detached", v1})
            .value().affected[0];
    ASSERT_TRUE(session->edit().submit(DetachAudioTrackCommand{detached_audio}).ok());
    InsertClipCommand detached_insert;
    detached_insert.track = detached_audio;
    detached_insert.media = audio_asset.id;
    detached_insert.timeline_range = FrameRange{0, 6};
    detached_insert.source_range = FrameRange{0, 6};
    detached_insert.link_audio = false;
    ASSERT_TRUE(session->edit().submit(detached_insert).ok());

    auto audio_layers = [&](FrameNumber frame) {
        auto composition = session->timeline().query_frame(frame);
        EXPECT_TRUE(composition.ok()) << composition.status().message();
        std::vector<TrackId> ids;
        if (composition.ok()) {
            for (const AudioInput& input : composition.value().audio_layers) {
                ids.push_back(input.track_id);
            }
        }
        return ids;
    };

    auto initial = session->timeline().query_frame(0);
    ASSERT_TRUE(initial.ok()) << initial.status().message();
    ASSERT_EQ(initial.value().audio_layers.size(), 2U);
    bool found_child = false;
    bool found_detached = false;
    for (const AudioInput& input : initial.value().audio_layers) {
        if (input.track_id == child_audio) {
            found_child = true;
            EXPECT_EQ(input.parent_track_id, std::optional<TrackId>{v1});
        } else if (input.track_id == detached_audio) {
            found_detached = true;
            EXPECT_FALSE(input.parent_track_id.has_value());
        }
    }
    EXPECT_TRUE(found_child);
    EXPECT_TRUE(found_detached);

    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{v1, false}).ok());
    auto parent_disabled = audio_layers(0);
    ASSERT_EQ(parent_disabled.size(), 1U);
    EXPECT_EQ(parent_disabled[0], detached_audio);

    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{v1, true}).ok());
    ASSERT_TRUE(session->edit().submit(SetTrackMutedCommand{v1, true}).ok());
    auto parent_muted = audio_layers(0);
    ASSERT_EQ(parent_muted.size(), 1U);
    EXPECT_EQ(parent_muted[0], detached_audio);

    ASSERT_TRUE(session->edit().submit(SetTrackMutedCommand{v1, false}).ok());
    ASSERT_TRUE(session->edit().submit(SetTrackSoloCommand{child_audio, true}).ok());
    auto child_solo = audio_layers(0);
    ASSERT_EQ(child_solo.size(), 1U);
    EXPECT_EQ(child_solo[0], child_audio);

    ASSERT_TRUE(session->edit().submit(SetTrackSoloCommand{child_audio, false}).ok());
    ASSERT_TRUE(session->edit().submit(SetTrackSoloCommand{v1, true}).ok());
    auto video_solo = audio_layers(0);
    ASSERT_EQ(video_solo.size(), 1U);
    EXPECT_EQ(video_solo[0], child_audio);

    ASSERT_TRUE(session->edit().submit(SetTrackSoloCommand{v1, false}).ok());
    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{child_audio, false}).ok());
    auto child_disabled = audio_layers(0);
    ASSERT_EQ(child_disabled.size(), 1U);
    EXPECT_EQ(child_disabled[0], detached_audio);

    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{child_audio, true}).ok());
    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{detached_audio, false}).ok());

    auto preview_sink = std::make_shared<RecordingPreviewSink>();
    auto audio_sink = std::make_shared<RecordingAudioSink>();
    ASSERT_TRUE(session->playback().set_preview_sink(preview_sink).ok());
    ASSERT_TRUE(session->playback().set_audio_sink(audio_sink).ok());
    ASSERT_TRUE(session->playback().set_playback_range(FrameRange{0, 6}, false).ok());
    ASSERT_TRUE(session->playback().seek(0).ok());
    ASSERT_TRUE(session->playback().play().ok());
    auto finished = wait_until(*session, [&]() {
        auto state = session->playback().state();
        return state.ok() && !state.value().playing;
    });
    ASSERT_TRUE(finished);
    EXPECT_GT(audio_sink->buffer_count(), 0U);
    EXPECT_GT(audio_sink->peak(), 0.1F);
    EXPECT_GT(preview_sink->count(), 0U);

    ASSERT_TRUE(session->playback().pause().ok());
    audio_sink->flush();
    ASSERT_TRUE(session->edit().submit(SetTrackMutedCommand{v1, true}).ok());
    EXPECT_TRUE(audio_layers(0).empty());
    ASSERT_TRUE(session->playback().seek(0).ok());
    ASSERT_TRUE(session->playback().play().ok());
    auto muted_finished = wait_until(*session, [&]() {
        auto state = session->playback().state();
        return state.ok() && !state.value().playing;
    });
    ASSERT_TRUE(muted_finished);
    EXPECT_EQ(audio_sink->buffer_count(), 0U);
}

}  // namespace
}  // namespace rookie::nle
