#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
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
                ("rookie_nle_public_" + generate_uuid_v7().to_string());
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

void write_dummy_file(const std::filesystem::path& path, const std::string& content) {
    (void)content;
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 400000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (FrameNumber frame = 0; frame < 4; ++frame) {
        FrameData data;
        data.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                             Timebase{Rational{30, 1}}};
        data.source_frame = frame;
        data.bytes.assign(16 * 16 * 4, 0);
        for (std::size_t index = 0; index < data.bytes.size(); index += 4) {
            data.bytes[index] = static_cast<std::uint8_t>(30 + frame * 40);
            data.bytes[index + 1] = static_cast<std::uint8_t>(60 + frame * 20);
            data.bytes[index + 2] = 120;
            data.bytes[index + 3] = 255;
        }
        ASSERT_TRUE(encoder.value().write_frame(data).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
}

void write_wav_u16(std::ofstream& stream, std::uint16_t value) {
    const char bytes[2] = {static_cast<char>(value & 0xFF),
                           static_cast<char>((value >> 8) & 0xFF)};
    stream.write(bytes, 2);
}

void write_wav_u32(std::ofstream& stream, std::uint32_t value) {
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
    write_wav_u32(stream, 36U + data_bytes);
    stream.write("WAVE", 4);
    stream.write("fmt ", 4);
    write_wav_u32(stream, 16);
    write_wav_u16(stream, 1);
    write_wav_u16(stream, static_cast<std::uint16_t>(channels));
    write_wav_u32(stream, static_cast<std::uint32_t>(sample_rate));
    write_wav_u32(stream, static_cast<std::uint32_t>(sample_rate * channels * 2));
    write_wav_u16(stream, static_cast<std::uint16_t>(channels * 2));
    write_wav_u16(stream, 16);
    stream.write("data", 4);
    write_wav_u32(stream, data_bytes);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            (void)channel;
            write_wav_u16(stream, 0);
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

std::unique_ptr<NleSession> open_empty_session() {
    SessionOptions options;
    auto opened = NleSession::open(options);
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    return opened.ok() ? std::move(opened).value() : nullptr;
}

MediaId import_dummy_media(NleSession& session, const std::filesystem::path& path) {
    const base::Status status = session.media().import_media({path});
    EXPECT_TRUE(status.ok()) << status.message();
    MediaId id{};
    const bool done = wait_until(session, [&]() {
        auto assets = session.media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        id = assets.value().front().id;
        return true;
    });
    EXPECT_TRUE(done);
    return id;
}

TEST(PublicApiTest, OpensEmptySessionAndExposesProjectState) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);

    auto project = session->project().snapshot();
    ASSERT_TRUE(project.ok());
    EXPECT_FALSE(project.value().id.is_nil());
    EXPECT_FALSE(project.value().dirty);
    EXPECT_FALSE(project.value().can_undo);

    auto settings = session->project().settings();
    ASSERT_TRUE(settings.ok());
    EXPECT_EQ(settings.value().frame_rate, (Rational{30, 1}));
    EXPECT_EQ(settings.value().resolution, (Resolution{1920, 1080}));

    auto timeline = session->timeline().snapshot();
    ASSERT_TRUE(timeline.ok());
    EXPECT_TRUE(timeline.value().tracks.empty());
    EXPECT_EQ(timeline.value().version, 0U);

    auto state = session->state();
    EXPECT_EQ(state.timeline_version, 0U);
    EXPECT_EQ(state.playhead, 0);
    EXPECT_FALSE(state.playing);
}

TEST(PublicApiTest, ImportsMediaAndPublishesEvents) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);

    const MediaId id = import_dummy_media(*session, media_path);
    EXPECT_FALSE(id.is_nil());
    auto assets = session->media().assets();
    ASSERT_TRUE(assets.ok());
    ASSERT_EQ(assets.value().size(), 1U);
    EXPECT_EQ(assets.value().front().name, "clip");
    EXPECT_FALSE(assets.value().front().offline);

    auto asset = session->media().asset(id);
    ASSERT_TRUE(asset.ok());
    EXPECT_EQ(asset.value().id, id);

    auto project = session->project().snapshot();
    ASSERT_TRUE(project.ok());
    EXPECT_TRUE(project.value().dirty);
}

TEST(PublicApiTest, EditsTimelineWithLayoutEffectsAndTransactions) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, media_path);

    auto v1 = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(v1.ok()) << v1.status().message();
    ASSERT_EQ(v1.value().affected.size(), 1U);
    const TrackId track_v1 = v1.value().affected[0];
    auto v2 = session->edit().submit(AddTrackCommand{TrackKind::Video, 2, "V2"});
    ASSERT_TRUE(v2.ok());
    const TrackId track_v2 = v2.value().affected[0];

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    EXPECT_EQ(snapshot.value().tracks[0].id, track_v2);
    EXPECT_EQ(snapshot.value().tracks[0].index, 0);
    EXPECT_EQ(snapshot.value().tracks[0].layer, 2);
    EXPECT_EQ(snapshot.value().tracks[1].id, track_v1);
    EXPECT_EQ(snapshot.value().tracks[1].index, 1);
    EXPECT_EQ(snapshot.value().tracks[1].layer, 0);

    InsertClipCommand insert;
    insert.track = track_v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    insert.name = "First";
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    const ClipId first_clip = inserted.value().affected[0];

    insert.timeline_range = FrameRange{10, 10};
    insert.source_range = FrameRange{10, 10};
    insert.name = "Second";
    auto inserted_second = session->edit().submit(insert);
    ASSERT_TRUE(inserted_second.ok()) << inserted_second.status().message();
    const ClipId second_clip = inserted_second.value().affected[0];

    auto effect_catalog = session->edit().effect_catalog();
    ASSERT_FALSE(effect_catalog.empty());
    bool found_brightness = false;
    for (const EffectDescriptor& descriptor : effect_catalog) {
        if (descriptor.type == EffectType::Brightness) {
            found_brightness = true;
            EXPECT_TRUE(descriptor.available);
            ASSERT_FALSE(descriptor.params.empty());
        }
    }
    EXPECT_TRUE(found_brightness);

    AddEffectCommand add_effect;
    add_effect.clip = first_clip;
    add_effect.type = EffectType::Brightness;
    add_effect.params["brightness"] = 0.25F;
    auto effect_result = session->edit().submit(add_effect);
    ASSERT_TRUE(effect_result.ok()) << effect_result.status().message();
    const EffectId effect_id = effect_result.value().affected[0];

    auto updated = session->edit().submit(
        SetEffectParamCommand{first_clip, effect_id, "brightness", 0.75F});
    ASSERT_TRUE(updated.ok()) << updated.status().message();

    SetEffectKeyframeCommand keyframes;
    keyframes.clip = first_clip;
    keyframes.effect = effect_id;
    keyframes.param = "brightness";
    keyframes.keyframes = {{0, 0.0F, InterpType::Linear}, {10, 1.0F, InterpType::Linear}};
    auto keyframe_result = session->edit().submit(keyframes);
    ASSERT_TRUE(keyframe_result.ok()) << keyframe_result.status().message();

    AddTransitionCommand add_transition;
    add_transition.clip = first_clip;
    add_transition.boundary = Boundary::Out;
    add_transition.kind = TransKind::CrossDissolve;
    add_transition.duration = 4;
    auto transition_result = session->edit().submit(add_transition);
    ASSERT_TRUE(transition_result.ok()) << transition_result.status().message();
    const TransitionId transition_id = transition_result.value().affected[0];

    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    const TrackSnapshot& row = snapshot.value().tracks[1];
    ASSERT_EQ(row.clips.size(), 2U);
    const ClipSnapshot& first = row.clips[0];
    EXPECT_EQ(first.name, "First");
    ASSERT_EQ(first.effects.size(), 1U);
    EXPECT_EQ(first.effects[0].display_name, "Brightness");
    ASSERT_EQ(first.effects[0].params.tracks.count("brightness"), 1U);
    ASSERT_EQ(first.transitions.size(), 1U);
    EXPECT_EQ(first.transitions[0].id, transition_id);
    EXPECT_EQ(row.clips[1].id, second_clip);

    LayoutQuery query;
    query.visible_range = FrameRange{5, 7};
    auto layout = session->timeline().layout(query);
    ASSERT_TRUE(layout.ok()) << layout.status().message();
    ASSERT_EQ(layout.value().rows.size(), 2U);
    EXPECT_FALSE(layout.value().preview);
    ASSERT_EQ(layout.value().rows[1].clips.size(), 2U);
    EXPECT_EQ(layout.value().rows[1].clips[0].effective_range, (FrameRange{5, 5}));
    ASSERT_EQ(layout.value().rows[1].clips[0].transitions.size(), 1U);
    EXPECT_TRUE(layout.value().rows[1].clips[0].transitions[0].active);

    auto composition = session->timeline().query_frame(8);
    ASSERT_TRUE(composition.ok());
    ASSERT_EQ(composition.value().video_layers.size(), 2U);
    EXPECT_EQ(composition.value().video_layers[0].clip_id, first_clip);
    EXPECT_EQ(composition.value().video_layers[1].clip_id, second_clip);
    ASSERT_TRUE(composition.value().video_layers[0].transition_id.has_value());
    EXPECT_NEAR(composition.value().video_layers[0].transition_progress, 0.5F, 0.001F);

    auto points = session->timeline().snap_points(FrameRange{0, 20});
    ASSERT_TRUE(points.ok());
    EXPECT_NE(std::find(points.value().begin(), points.value().end(), 6),
              points.value().end());

    const TimelineVersion base_version = session->state().timeline_version;
    const base::Status begin = session->edit().begin_transaction("Multi Edit");
    ASSERT_TRUE(begin.ok());
    ASSERT_TRUE(session->edit().submit(SetClipNameCommand{first_clip, "Renamed"}).ok());
    auto moved = session->edit().submit(MoveClipCommand{second_clip, 14});
    ASSERT_TRUE(moved.ok()) << moved.status().message();
    EXPECT_EQ(session->state().timeline_version, base_version);
    auto committed = session->edit().commit_transaction();
    ASSERT_TRUE(committed.ok()) << committed.status().message();
    EXPECT_EQ(session->state().timeline_version, base_version + 1);

    auto after_commit = session->timeline().snapshot();
    ASSERT_TRUE(after_commit.ok());
    EXPECT_EQ(after_commit.value().tracks[1].clips[0].name, "Renamed");
    EXPECT_EQ(after_commit.value().tracks[1].clips[1].timeline_range.start, 14);

    ASSERT_TRUE(session->edit().undo().ok());
    auto after_undo = session->timeline().snapshot();
    ASSERT_TRUE(after_undo.ok());
    EXPECT_EQ(after_undo.value().tracks[1].clips[0].name, "First");
    EXPECT_EQ(after_undo.value().tracks[1].clips[1].timeline_range.start, 10);
    ASSERT_TRUE(session->edit().redo().ok());
    auto after_redo = session->timeline().snapshot();
    ASSERT_TRUE(after_redo.ok());
    EXPECT_EQ(after_redo.value().tracks[1].clips[0].name, "Renamed");

    ASSERT_TRUE(session->edit().submit(SetClipSpeedCommand{first_clip, Rational{2, 1}}).ok());
    ASSERT_TRUE(session->edit()
                    .submit(SetEffectActiveRangeCommand{first_clip, effect_id,
                                                        FrameRange{0, 4}})
                    .ok());
    AddEffectCommand add_second_effect;
    add_second_effect.clip = first_clip;
    add_second_effect.type = EffectType::Invert;
    auto second_effect = session->edit().submit(add_second_effect);
    ASSERT_TRUE(second_effect.ok()) << second_effect.status().message();
    const EffectId second_effect_id = second_effect.value().affected[0];
    ASSERT_TRUE(session->edit()
                    .submit(ReorderEffectCommand{first_clip, second_effect_id, 0})
                    .ok());
    ASSERT_TRUE(session->edit()
                    .submit(ReplaceClipSourceCommand{first_clip, media_id, std::nullopt,
                                                     FrameRange{2, 8}})
                    .ok());
    auto updated_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(updated_snapshot.ok());
    const ClipSnapshot& updated_clip = updated_snapshot.value().tracks[1].clips[0];
    EXPECT_EQ(updated_clip.speed, (Rational{2, 1}));
    ASSERT_EQ(updated_clip.effects.size(), 2U);
    EXPECT_EQ(updated_clip.effects[0].id, second_effect_id);
    EXPECT_EQ(updated_clip.effects[1].active_range, (FrameRange{0, 4}));
    EXPECT_EQ(updated_clip.source_range, (FrameRange{2, 8}));
}

TEST(PublicApiTest, PreviewTransactionKeepsFormalVersionUntilCommit) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, media_path);
    const TrackId track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    const ClipId clip = session->edit().submit(insert).value().affected[0];
    AddEffectCommand add;
    add.clip = clip;
    add.type = EffectType::Brightness;
    add.params["brightness"] = 0.2F;
    const EffectId effect = session->edit().submit(add).value().affected[0];
    const TimelineVersion base_version = session->state().timeline_version;
    ASSERT_EQ(base_version, 3U);

    auto begin = session->edit().begin_preview("Drag Brightness");
    ASSERT_TRUE(begin.ok());
    EXPECT_TRUE(session->edit().in_preview());
    auto preview_missing = session->timeline().preview_snapshot();
    EXPECT_TRUE(preview_missing.ok());
    auto update = session->edit().update_preview(
        SetEffectParamCommand{clip, effect, "brightness", 0.9F});
    ASSERT_TRUE(update.ok()) << update.status().message();
    EXPECT_EQ(update.value().version, base_version);

    auto formal = session->timeline().snapshot();
    ASSERT_TRUE(formal.ok());
    const auto& formal_params =
        formal.value().tracks[0].clips[0].effects[0].params.constants;
    EXPECT_FLOAT_EQ(std::get<float>(formal_params.at("brightness")), 0.2F);
    auto preview = session->timeline().preview_snapshot();
    ASSERT_TRUE(preview.ok());
    const auto& preview_params =
        preview.value().tracks[0].clips[0].effects[0].params.constants;
    EXPECT_FLOAT_EQ(std::get<float>(preview_params.at("brightness")), 0.9F);
    EXPECT_EQ(session->state().timeline_version, base_version);

    auto preview_layout = session->timeline().layout();
    ASSERT_TRUE(preview_layout.ok());
    EXPECT_TRUE(preview_layout.value().preview);
    EXPECT_EQ(preview_layout.value().version, base_version);

    auto cancelled_update = session->edit().update_preview(
        SetEffectParamCommand{clip, effect, "brightness", 0.5F});
    ASSERT_TRUE(cancelled_update.ok());
    ASSERT_TRUE(session->edit().cancel_preview().ok());
    EXPECT_FALSE(session->edit().in_preview());
    EXPECT_TRUE(session->timeline().preview_snapshot().status().code() ==
                base::ErrorCode::kNotFound);

    ASSERT_TRUE(session->edit().begin_preview("Drag Brightness").ok());
    ASSERT_TRUE(session->edit()
                    .update_preview(SetEffectParamCommand{clip, effect, "brightness", 0.9F})
                    .ok());
    auto committed = session->edit().commit_preview();
    ASSERT_TRUE(committed.ok()) << committed.status().message();
    EXPECT_EQ(committed.value().version, base_version + 1);
    EXPECT_EQ(session->state().timeline_version, base_version + 1);
    auto final_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(final_snapshot.ok());
    EXPECT_FLOAT_EQ(
        std::get<float>(
            final_snapshot.value().tracks[0].clips[0].effects[0].params.constants["brightness"]),
        0.9F);
    ASSERT_TRUE(session->edit().undo().ok());
    auto undone = session->timeline().snapshot();
    ASSERT_TRUE(undone.ok());
    EXPECT_FLOAT_EQ(
        std::get<float>(
            undone.value().tracks[0].clips[0].effects[0].params.constants["brightness"]),
        0.2F);
}

struct SampleSession {
    std::unique_ptr<NleSession> session;
    TempDir directory;
    TrackId track{};
    ClipId clip{};
    MediaId media{};
};

void build_sample_timeline(SampleSession& sample, FrameNumber duration) {
    const auto media_path = sample.directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    sample.session = open_empty_session();
    ASSERT_NE(sample.session, nullptr);
    ProjectSettings settings;
    settings.resolution = {16, 16};
    settings.frame_rate = Rational{30, 1};
    ASSERT_TRUE(sample.session->project().set_settings(settings).ok());
    sample.media = import_dummy_media(*sample.session, media_path);
    auto track = sample.session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(track.ok());
    sample.track = track.value().affected[0];
    InsertClipCommand insert;
    insert.track = sample.track;
    insert.media = sample.media;
    insert.timeline_range = FrameRange{0, duration};
    insert.source_range = FrameRange{0, duration};
    auto inserted = sample.session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok());
    sample.clip = inserted.value().affected[0];
}

class RecordingPreviewSink : public PreviewSink {
public:
    void on_frame(const PreviewFrame& frame) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        frames_.push_back(frame);
    }

    std::vector<PreviewFrame> frames() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_;
    }

    std::size_t count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return frames_.size();
    }

private:
    mutable std::mutex mutex_;
    std::vector<PreviewFrame> frames_;
};

TEST(PublicApiTest, SeekAndPlayDeliverPreviewFramesOnPoll) {
    SampleSession sample;
    build_sample_timeline(sample, 8);
    ASSERT_TRUE(sample.session->playback().set_preview_sink(
        std::make_shared<RecordingPreviewSink>()).ok());
    auto sink = std::make_shared<RecordingPreviewSink>();
    ASSERT_TRUE(sample.session->playback().set_preview_sink(sink).ok());

    ASSERT_TRUE(sample.session->playback().seek(3).ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() { return sink->count() >= 1; }));
    auto frames = sink->frames();
    ASSERT_FALSE(frames.empty());
    EXPECT_EQ(frames.front().frame, 3);
    EXPECT_EQ(frames.front().resolution, (Resolution{16, 16}));
    EXPECT_EQ(frames.front().pixel_format, PixelFormat::RGBA8Unorm);
    ASSERT_NE(frames.front().image, nullptr);
    EXPECT_FALSE(frames.front().image->bytes.empty());
    EXPECT_EQ(sample.session->state().playhead, 3);

    ASSERT_TRUE(sample.session->playback().set_playback_range(FrameRange{0, 4}, false).ok());
    ASSERT_TRUE(sample.session->playback().seek(0).ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() { return sink->count() >= 2; }));
    const std::size_t before_play = sink->count();
    ASSERT_TRUE(sample.session->playback().play().ok());
    ASSERT_TRUE(sample.session->playback().state().ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        auto state = sample.session->playback().state();
        return state.ok() && !state.value().playing && sink->count() >= before_play + 4;
    }));
    auto playback = sample.session->playback().state();
    ASSERT_TRUE(playback.ok());
    EXPECT_FALSE(playback.value().playing);
    EXPECT_EQ(playback.value().playback_range, (FrameRange{0, 4}));
    EXPECT_TRUE(sample.session->playback().pause().ok());

    ASSERT_TRUE(sample.session->playback().set_playback_range(FrameRange{0, 2}, true).ok());
    ASSERT_TRUE(sample.session->playback().seek(0).ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        auto state = sample.session->playback().state();
        return state.ok() && state.value().current_frame == 0 && sink->count() > 0;
    }));
    const std::size_t before_loop = sink->count();
    ASSERT_TRUE(sample.session->playback().play().ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        return sink->count() >= before_loop + 5;
    }));
    ASSERT_TRUE(sample.session->playback().pause().ok());
    auto looped = sample.session->playback().state();
    ASSERT_TRUE(looped.ok());
    EXPECT_FALSE(looped.value().playing);
    EXPECT_TRUE(looped.value().loop);
}

TEST(PublicApiTest, RelinksAndRemovesUnreferencedMedia) {
    TempDir directory;
    const auto first_path = directory.path() / "first.mp4";
    const auto second_path = directory.path() / "second.mp4";
    write_dummy_file(first_path, "dummy-media-bytes");
    write_dummy_file(second_path, "other-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, first_path);
    const TrackId track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    const ClipId clip = session->edit().submit(insert).value().affected[0];

    auto referenced = session->media().remove_media(media_id);
    EXPECT_FALSE(referenced.ok());
    ASSERT_TRUE(session->media().relink_media(media_id, second_path).ok());
    auto asset = session->media().asset(media_id);
    ASSERT_TRUE(asset.ok());
    EXPECT_EQ(std::filesystem::path(asset.value().path).filename(), "second.mp4");
    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks[0].clips.size(), 1U);
    EXPECT_EQ(std::get<MediaClipSource>(snapshot.value().tracks[0].clips[0].source).media_id,
              media_id);
    ASSERT_TRUE(session->edit().submit(RemoveClipCommand{clip, false}).ok());
    ASSERT_TRUE(session->media().remove_media(media_id).ok());
    auto assets = session->media().assets();
    ASSERT_TRUE(assets.ok());
    EXPECT_TRUE(assets.value().empty());
}

class ManualDispatcher : public EventDispatcher {
public:
    void post(std::function<void()> task) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(task));
    }
    bool empty() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return tasks_.empty();
    }
    void run_all() {
        std::vector<std::function<void()>> tasks;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            tasks.swap(tasks_);
        }
        for (std::function<void()>& task : tasks) {
            task();
        }
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::function<void()>> tasks_;
};

TEST(PublicApiTest, DispatchesEventsAndPreviewFramesThroughDispatcher) {
    SampleSession sample;
    build_sample_timeline(sample, 8);
    auto dispatcher = std::make_shared<ManualDispatcher>();
    SessionOptions options;
    options.dispatcher = dispatcher;
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok());
    auto session = std::move(opened).value();
    ProjectSettings settings;
    settings.resolution = {16, 16};
    ASSERT_TRUE(session->project().set_settings(settings).ok());
    const TrackId track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    const auto media_path = sample.directory.path() / "dispatch.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    const MediaId media_id = import_dummy_media(*session, media_path);
    InsertClipCommand insert;
    insert.track = track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 4};
    insert.source_range = FrameRange{0, 4};
    ASSERT_TRUE(session->edit().submit(insert).ok());

    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    ASSERT_TRUE(session->project().set_settings(settings).ok());
    EXPECT_TRUE(events.empty());
    dispatcher->run_all();
    EXPECT_FALSE(events.empty());

    auto sink = std::make_shared<RecordingPreviewSink>();
    ASSERT_TRUE(session->playback().set_preview_sink(sink).ok());
    ASSERT_TRUE(session->playback().seek(1).ok());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (sink->count() == 0 && std::chrono::steady_clock::now() < deadline) {
        dispatcher->run_all();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_GE(sink->count(), 1U);
    EXPECT_EQ(sink->frames().front().frame, 1);
    (void)subscription;
}

TEST(PublicApiTest, ReopenedProjectRendersMediaFromProjectDirectory) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "valid");
    const auto project_path = directory.path() / "project.db";
    SessionOptions options;
    options.project_path = project_path;
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok());
    auto session = std::move(opened).value();
    ProjectSettings settings;
    settings.resolution = {16, 16};
    ASSERT_TRUE(session->project().set_settings(settings).ok());
    const MediaId media_id = import_dummy_media(*session, media_path);
    const TrackId track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 4};
    insert.source_range = FrameRange{0, 4};
    ASSERT_TRUE(session->edit().submit(insert).ok());
    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    ASSERT_TRUE(session->project().save().ok());
    ASSERT_TRUE(wait_until(*session, [&]() {
        return std::any_of(events.begin(), events.end(), [](const Event& event) {
            return event.kind == EventKind::ProjectSaved;
        });
    }));
    (void)subscription;

    auto reopened = NleSession::open(options);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    auto restored = std::move(reopened).value();
    auto sink = std::make_shared<RecordingPreviewSink>();
    ASSERT_TRUE(restored->playback().set_preview_sink(sink).ok());
    ASSERT_TRUE(restored->playback().seek(0).ok())
        << restored->playback().state().status().message();
    ASSERT_TRUE(wait_until(*restored, [&]() { return sink->count() >= 1; }));
    const PreviewFrame frame = sink->frames().front();
    ASSERT_NE(frame.image, nullptr);
    ASSERT_GE(frame.image->bytes.size(), 4U * 16U * 16U);
    const std::size_t top_left = 0;
    const std::size_t center = (8U * 16U + 8U) * 4U;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        EXPECT_LT(std::abs(static_cast<int>(frame.image->bytes[top_left + channel]) -
                           static_cast<int>(frame.image->bytes[center + channel])),
                  40);
    }
}

TEST(PublicApiTest, PreviewTransactionRendersPreviewState) {
    SampleSession sample;
    build_sample_timeline(sample, 4);
    auto add = sample.session->edit().submit([&]() {
        AddEffectCommand command;
        command.clip = sample.clip;
        command.type = EffectType::Brightness;
        command.params["brightness"] = 0.0F;
        return command;
    }());
    ASSERT_TRUE(add.ok());
    const EffectId effect = add.value().affected[0];
    auto sink = std::make_shared<RecordingPreviewSink>();
    ASSERT_TRUE(sample.session->playback().set_preview_sink(sink).ok());
    ASSERT_TRUE(sample.session->playback().seek(0).ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() { return sink->count() >= 1; }));
    auto frame_bytes = [&](std::size_t index) {
        const auto frames = sink->frames();
        return frames.at(index).image->bytes;
    };
    const std::size_t first_count = sink->count();
    const auto initial_bytes = frame_bytes(first_count - 1);
    ASSERT_TRUE(sample.session->edit().begin_preview("Brightness").ok());
    ASSERT_TRUE(sample.session->edit()
                    .update_preview(SetEffectParamCommand{sample.clip, effect,
                                                          "brightness", 0.8F})
                    .ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        return sink->count() > first_count;
    }));
    const auto bright_bytes = frame_bytes(sink->count() - 1);
    ASSERT_GE(bright_bytes.size(), 4U);
    EXPECT_GT(static_cast<int>(bright_bytes[0]) + static_cast<int>(bright_bytes[1]) +
                  static_cast<int>(bright_bytes[2]),
              static_cast<int>(initial_bytes[0]) + static_cast<int>(initial_bytes[1]) +
                  static_cast<int>(initial_bytes[2]));
    ASSERT_TRUE(sample.session->edit().cancel_preview().ok());
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        return sink->count() > first_count + 1;
    }));
    EXPECT_EQ(sink->frames().back().timeline_version,
              sample.session->state().timeline_version);
}

TEST(PublicApiTest, PreviewSplitReportsStableRightClipId) {
    SampleSession sample;
    build_sample_timeline(sample, 10);
    ASSERT_TRUE(sample.session->edit().begin_preview("Split").ok());
    auto split = sample.session->edit().update_preview(
        SplitClipCommand{sample.clip, 5});
    ASSERT_TRUE(split.ok()) << split.status().message();
    ASSERT_EQ(split.value().affected.size(), 2U);
    const ClipId right_id = split.value().affected[1];
    EXPECT_FALSE(right_id.is_nil());
    auto preview = sample.session->timeline().preview_snapshot();
    ASSERT_TRUE(preview.ok());
    ASSERT_EQ(preview.value().tracks[0].clips.size(), 2U);
    EXPECT_EQ(preview.value().tracks[0].clips[1].id, right_id);
    auto committed = sample.session->edit().commit_preview();
    ASSERT_TRUE(committed.ok()) << committed.status().message();
    auto formal = sample.session->timeline().snapshot();
    ASSERT_TRUE(formal.ok());
    ASSERT_EQ(formal.value().tracks[0].clips.size(), 2U);
    EXPECT_EQ(formal.value().tracks[0].clips[1].id, right_id);
}

TEST(PublicApiTest, ProjectSettingsUndoAndRollbackRestoreState) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    ProjectSettings settings;
    settings.name = "Changed";
    settings.frame_rate = Rational{24, 1};
    settings.resolution = {640, 360};
    settings.audio_sample_rate = 44100;
    auto updated = session->project().set_settings(settings);
    ASSERT_TRUE(updated.ok()) << updated.status().message();
    auto snapshot = session->project().settings();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().name, "Changed");
    EXPECT_EQ(snapshot.value().resolution, (Resolution{640, 360}));
    EXPECT_EQ(snapshot.value().frame_rate, (Rational{24, 1}));
    ASSERT_TRUE(session->edit().undo().ok());
    auto undone = session->project().settings();
    ASSERT_TRUE(undone.ok());
    EXPECT_EQ(undone.value().name, "Untitled");
    EXPECT_EQ(undone.value().resolution, (Resolution{1920, 1080}));
    EXPECT_EQ(undone.value().frame_rate, (Rational{30, 1}));
    auto timeline = session->timeline().snapshot();
    ASSERT_TRUE(timeline.ok());
    EXPECT_EQ(timeline.value().frame_rate, (Rational{30, 1}));

    ASSERT_TRUE(session->edit().begin_transaction("Settings").ok());
    ASSERT_TRUE(session->project().set_settings(settings).ok());
    EXPECT_TRUE(session->edit().in_transaction());
    ASSERT_TRUE(session->edit().rollback_transaction().ok());
    auto rolled_back = session->project().settings();
    ASSERT_TRUE(rolled_back.ok());
    EXPECT_EQ(rolled_back.value().resolution, (Resolution{1920, 1080}));
}

TEST(PublicApiTest, ImportWithFailedPathDoesNotAddUnprobedAssets) {
    TempDir directory;
    const auto missing_path = directory.path() / "missing.mp4";
    const auto valid_path = directory.path() / "valid.mp4";
    write_dummy_file(valid_path, "valid");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    ASSERT_TRUE(session->media().import_media({missing_path, valid_path}).ok());
    ASSERT_TRUE(wait_until(*session, [&]() {
        return std::any_of(events.begin(), events.end(), [](const Event& event) {
            return event.kind == EventKind::MediaImportProgress;
        });
    }));
    auto assets = session->media().assets();
    ASSERT_TRUE(assets.ok());
    EXPECT_TRUE(assets.value().empty());
    (void)subscription;
}

TEST(PublicApiTest, ExportsTimelineAndReportsJobProgress) {
    SampleSession sample;
    build_sample_timeline(sample, 6);

    auto formats = sample.session->export_jobs().formats();
    ASSERT_FALSE(formats.empty());
    EXPECT_EQ(formats.front().container, "mp4");

    std::vector<Event> events;
    auto subscription = sample.session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.active());

    ExportRequest request;
    request.range = FrameRange{0, 4};
    request.output.resolution = {16, 16};
    request.output.frame_rate = Rational{30, 1};
    request.output.pixel_format = PixelFormat::RGBA8Unorm;
    request.output_path = sample.directory.path() / "out.mp4";
    request.container = "mp4";
    request.video_codec = "mpeg4";
    request.video_bitrate = 800000;
    auto submitted = sample.session->export_jobs().submit(request);
    ASSERT_TRUE(submitted.ok()) << submitted.status().message();
    const JobId job_id = submitted.value();

    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        auto job = sample.session->export_jobs().job(job_id);
        return job.ok() && job.value().state == ProgressState::Completed;
    }, std::chrono::milliseconds(8000)));
    auto job = sample.session->export_jobs().job(job_id);
    ASSERT_TRUE(job.ok());
    EXPECT_EQ(job.value().state, ProgressState::Completed);
    EXPECT_EQ(job.value().total, 4);
    EXPECT_EQ(job.value().completed, 4);
    EXPECT_TRUE(std::filesystem::exists(request.output_path));
    EXPECT_GT(std::filesystem::file_size(request.output_path), 0U);
    bool finished = false;
    for (const Event& event : events) {
        if (event.kind == EventKind::ExportFinished) {
            finished = true;
        }
    }
    EXPECT_TRUE(finished);

    ExportRequest bad = request;
    bad.range = FrameRange{0, 0};
    auto invalid = sample.session->export_jobs().submit(bad);
    EXPECT_FALSE(invalid.ok());
}

TEST(PublicApiTest, SaveAsStagesProjectPathAfterSuccess) {
    TempDir directory;
    const auto project_path = directory.path() / "new-project.db";
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    ASSERT_TRUE(session->edit()
                    .submit(AddTrackCommand{TrackKind::Video, 0, "V1"})
                    .ok());
    auto missing_path = session->project().save();
    EXPECT_FALSE(missing_path.ok());
    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    auto saved = session->project().save_as(project_path);
    ASSERT_TRUE(saved.ok()) << saved.status().message();
    ASSERT_TRUE(wait_until(*session, [&]() {
        return std::any_of(events.begin(), events.end(), [](const Event& event) {
            return event.kind == EventKind::ProjectSaved;
        });
    }));
    auto snapshot = session->project().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_FALSE(snapshot.value().dirty);
    EXPECT_TRUE(std::filesystem::exists(project_path));

    SessionOptions options;
    options.project_path = project_path;
    auto reopened = NleSession::open(options);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    auto timeline = reopened.value()->timeline().snapshot();
    ASSERT_TRUE(timeline.ok());
    EXPECT_EQ(timeline.value().tracks.size(), 1U);
    (void)subscription;
}

TEST(PublicApiTest, ExportFailureMarksJobFailed) {
    SampleSession sample;
    build_sample_timeline(sample, 4);
    ExportRequest request;
    request.range = FrameRange{0, 4};
    request.output.resolution = {16, 16};
    request.output.frame_rate = Rational{30, 1};
    request.output.pixel_format = PixelFormat::RGBA8Unorm;
    request.output_path = sample.directory.path();
    request.container = "mp4";
    request.video_codec = "mpeg4";
    auto submitted = sample.session->export_jobs().submit(request);
    ASSERT_TRUE(submitted.ok()) << submitted.status().message();
    const JobId job_id = submitted.value();
    ASSERT_TRUE(wait_until(*sample.session, [&]() {
        auto job = sample.session->export_jobs().job(job_id);
        return job.ok() && (job.value().state == ProgressState::Failed ||
                            job.value().state == ProgressState::Completed);
    }, std::chrono::milliseconds(8000)));
    auto job = sample.session->export_jobs().job(job_id);
    ASSERT_TRUE(job.ok());
    EXPECT_EQ(job.value().state, ProgressState::Failed);
}

TEST(PublicApiTest, SavesAndReopensProjectContainer) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    const auto project_path = directory.path() / "project.db";

    SessionOptions options;
    options.project_path = project_path;
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    ProjectSettings settings;
    settings.name = "Saved Project";
    settings.resolution = {32, 18};
    settings.frame_rate = Rational{24, 1};
    auto set = session->project().set_settings(settings);
    ASSERT_TRUE(set.ok()) << set.status().message();
    const MediaId media_id = import_dummy_media(*session, media_path);
    const TrackId track =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "Video"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 12};
    insert.source_range = FrameRange{0, 12};
    insert.name = "Saved Clip";
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    const ClipId clip = inserted.value().affected[0];
    AddEffectCommand add_effect;
    add_effect.clip = clip;
    add_effect.type = EffectType::Contrast;
    add_effect.params["contrast"] = 1.5F;
    ASSERT_TRUE(session->edit().submit(add_effect).ok());

    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    auto saved = session->project().save();
    ASSERT_TRUE(saved.ok()) << saved.status().message();
    ASSERT_TRUE(wait_until(*session, [&]() {
        for (const Event& event : events) {
            if (event.kind == EventKind::ProjectSaved) {
                return true;
            }
        }
        return false;
    }));
    auto project_snapshot = session->project().snapshot();
    ASSERT_TRUE(project_snapshot.ok());
    EXPECT_FALSE(project_snapshot.value().dirty);
    ASSERT_TRUE(session->project().close().ok());
    const ProjectId project_id = project_snapshot.value().id;

    auto reopened = NleSession::open(options);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    auto restored = std::move(reopened).value();
    auto restored_project = restored->project().snapshot();
    ASSERT_TRUE(restored_project.ok());
    EXPECT_EQ(restored_project.value().id, project_id);
    EXPECT_EQ(restored_project.value().name, "Saved Project");
    EXPECT_FALSE(restored_project.value().dirty);
    auto restored_settings = restored->project().settings();
    ASSERT_TRUE(restored_settings.ok());
    EXPECT_EQ(restored_settings.value().resolution, (Resolution{32, 18}));
    EXPECT_EQ(restored_settings.value().frame_rate, (Rational{24, 1}));
    auto restored_timeline = restored->timeline().snapshot();
    ASSERT_TRUE(restored_timeline.ok());
    ASSERT_EQ(restored_timeline.value().tracks.size(), 1U);
    ASSERT_EQ(restored_timeline.value().tracks[0].clips.size(), 1U);
    EXPECT_EQ(restored_timeline.value().tracks[0].clips[0].name, "Saved Clip");
    ASSERT_EQ(restored_timeline.value().tracks[0].clips[0].effects.size(), 1U);
    auto restored_assets = restored->media().assets();
    ASSERT_TRUE(restored_assets.ok());
    ASSERT_EQ(restored_assets.value().size(), 1U);
    EXPECT_EQ(restored_assets.value().front().id, media_id);
}

TEST(PublicApiTest, AddsHierarchicalTracksAndTrackEffects) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    auto v1_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(v1_result.ok()) << v1_result.status().message();
    const TrackId v1 = v1_result.value().affected[0];

    auto missing_type = session->edit().submit(
        AddTrackCommand{TrackKind::Effect, 0, "Bad", v1});
    EXPECT_FALSE(missing_type.ok());
    EXPECT_EQ(missing_type.status().code(), base::ErrorCode::kInvalidArgument);

    auto wrong_matrix = session->edit().submit(
        AddTrackCommand{TrackKind::Algorithm, 0, "Bad", v1, EffectType::Brightness, {}, {}});
    EXPECT_FALSE(wrong_matrix.ok());
    EXPECT_EQ(wrong_matrix.status().code(), base::ErrorCode::kInvalidArgument);

    auto unavailable_model = session->edit().submit(
        AddTrackCommand{TrackKind::Algorithm, 0, "Seg", v1, EffectType::ModelSegmentation,
                        {}, {}});
    EXPECT_FALSE(unavailable_model.ok());

    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 0;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    grade_command.params["brightness"] = 0.4F;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    ASSERT_GE(grade_result.value().affected.size(), 2U);
    const TrackId grade = grade_result.value().affected[0];
    const EffectId initial_effect = grade_result.value().affected[1];

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    bool found_effect_track = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == grade) {
            found_effect_track = true;
            EXPECT_EQ(track.kind, TrackKind::Effect);
        }
    }
    EXPECT_TRUE(found_effect_track);

    auto remove_last =
        session->edit().submit(RemoveTrackEffectCommand{grade, initial_effect});
    EXPECT_FALSE(remove_last.ok());
    EXPECT_EQ(remove_last.status().code(), base::ErrorCode::kInvalidArgument);

    AddTrackEffectCommand add_invert;
    add_invert.track = grade;
    add_invert.type = EffectType::Invert;
    auto invert_result = session->edit().submit(add_invert);
    ASSERT_TRUE(invert_result.ok()) << invert_result.status().message();
    ASSERT_EQ(invert_result.value().affected.size(), 2U);
    const EffectId invert_effect = invert_result.value().affected[0];
    EXPECT_EQ(invert_result.value().affected[1], grade);

    auto set_param = session->edit().submit(
        SetTrackEffectParamCommand{grade, invert_effect, "amount", 0.5F});
    ASSERT_TRUE(set_param.ok()) << set_param.status().message();
    auto bad_param = session->edit().submit(
        SetTrackEffectParamCommand{grade, invert_effect, "amount", 2.0F});
    EXPECT_FALSE(bad_param.ok());
    EXPECT_EQ(bad_param.status().code(), base::ErrorCode::kInvalidArgument);

    SetTrackEffectKeyframeCommand keyframes;
    keyframes.track = grade;
    keyframes.effect = invert_effect;
    keyframes.param = "amount";
    keyframes.keyframes = {{0, 0.0F, InterpType::Linear},
                           {10, 1.0F, InterpType::Linear}};
    auto keyframe_result = session->edit().submit(keyframes);
    ASSERT_TRUE(keyframe_result.ok()) << keyframe_result.status().message();
    auto empty_keyframes = session->edit().submit(
        SetTrackEffectKeyframeCommand{grade, invert_effect, "amount", {}});
    EXPECT_FALSE(empty_keyframes.ok());

    auto active_range = session->edit().submit(
        SetTrackEffectActiveRangeCommand{grade, invert_effect, FrameRange{0, 4}});
    ASSERT_TRUE(active_range.ok()) << active_range.status().message();

    auto remove_keyframes = session->edit().submit(
        RemoveTrackEffectKeyframeCommand{grade, invert_effect, "amount"});
    ASSERT_TRUE(remove_keyframes.ok()) << remove_keyframes.status().message();
    ASSERT_TRUE(session->edit().undo().ok());
    ASSERT_TRUE(session->edit().redo().ok());

    ASSERT_TRUE(session->edit().submit(RemoveTrackEffectCommand{grade, invert_effect}).ok());
    auto remove_remaining =
        session->edit().submit(RemoveTrackEffectCommand{grade, initial_effect});
    EXPECT_FALSE(remove_remaining.ok());
    EXPECT_EQ(remove_remaining.status().code(), base::ErrorCode::kInvalidArgument);

    auto removed = session->edit().submit(RemoveTrackCommand{v1});
    ASSERT_TRUE(removed.ok()) << removed.status().message();
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_TRUE(snapshot.value().tracks.empty());
    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().tracks.size(), 2U);
}

TEST(PublicApiTest, InsertClipCreatesLinkedChildAudioTrackAndDetaches) {
    TempDir directory;
    const auto wav_path = directory.path() / "audio.wav";
    write_test_wav(wav_path, 48000, 2, 4800);
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, wav_path);

    auto v1_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V1"});
    ASSERT_TRUE(v1_result.ok());
    const TrackId v1 = v1_result.value().affected[0];
    auto v2_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V2"});
    ASSERT_TRUE(v2_result.ok());
    const TrackId v2 = v2_result.value().affected[0];

    InsertClipCommand insert;
    insert.track = v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    auto first = session->edit().submit(insert);
    ASSERT_TRUE(first.ok()) << first.status().message();
    ASSERT_EQ(first.value().affected.size(), 3U);
    const ClipId video_clip = first.value().affected[0];
    const TrackId audio_track = first.value().affected[1];
    const ClipId audio_clip = first.value().affected[2];

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 3U);
    bool found_audio = false;
    bool found_video_clip = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == v1) {
            ASSERT_EQ(track.clips.size(), 1U);
            EXPECT_EQ(track.clips[0].id, video_clip);
            found_video_clip = true;
        } else if (track.id == audio_track) {
            found_audio = true;
            EXPECT_EQ(track.kind, TrackKind::Audio);
            ASSERT_EQ(track.clips.size(), 1U);
            EXPECT_EQ(track.clips[0].id, audio_clip);
            EXPECT_EQ(track.clips[0].timeline_range, (FrameRange{0, 10}));
            EXPECT_EQ(track.clips[0].speed, (Rational{1, 1}));
        }
    }
    EXPECT_TRUE(found_audio);
    EXPECT_TRUE(found_video_clip);

    insert.timeline_range = FrameRange{10, 10};
    insert.source_range = FrameRange{10, 10};
    insert.speed = Rational{2, 1};
    auto second = session->edit().submit(insert);
    ASSERT_TRUE(second.ok()) << second.status().message();
    ASSERT_EQ(second.value().affected.size(), 2U);
    const ClipId second_audio_clip = second.value().affected[1];
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 3U);
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == audio_track) {
            ASSERT_EQ(track.clips.size(), 2U);
            EXPECT_EQ(track.clips[1].id, second_audio_clip);
            EXPECT_EQ(track.clips[1].timeline_range, (FrameRange{10, 10}));
            EXPECT_EQ(track.clips[1].speed, (Rational{2, 1}));
        }
    }

    insert.timeline_range = FrameRange{20, 10};
    insert.source_range = FrameRange{20, 10};
    insert.speed = Rational{1, 1};
    insert.link_audio = false;
    auto third = session->edit().submit(insert);
    ASSERT_TRUE(third.ok()) << third.status().message();
    ASSERT_EQ(third.value().affected.size(), 1U);
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 3U);
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == audio_track) {
            EXPECT_EQ(track.clips.size(), 2U);
        }
    }

    ASSERT_TRUE(session->edit().submit(DetachAudioTrackCommand{audio_track}).ok());
    EXPECT_FALSE(session->edit().submit(DetachAudioTrackCommand{audio_track}).ok());
    EXPECT_FALSE(
        session->edit().submit(AttachAudioTrackCommand{audio_track, audio_track}).ok());
    ASSERT_TRUE(session->edit().submit(AttachAudioTrackCommand{audio_track, v2}).ok());
    ASSERT_TRUE(session->edit().undo().ok());

    ASSERT_TRUE(session->edit().submit(RemoveTrackCommand{v1}).ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    bool detached_survives = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == audio_track) {
            detached_survives = true;
            EXPECT_EQ(track.clips.size(), 2U);
        }
    }
    EXPECT_TRUE(detached_survives);

    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().tracks.size(), 3U);

    ASSERT_TRUE(session->edit().undo().ok());
    ASSERT_TRUE(session->edit().submit(RemoveTrackCommand{v1}).ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 1U);
    EXPECT_EQ(snapshot.value().tracks[0].id, v2);

    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().tracks.size(), 3U);
}

}  // namespace
}  // namespace rookie::nle
