#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "media/video_encoder.h"
#include "nle/nle.h"

namespace rookie::nle {
namespace {

class ScopedEnvironmentVariable {
public:
    explicit ScopedEnvironmentVariable(const char* name) : name_(name) {
        const char* current = std::getenv(name_);
        if (current != nullptr) {
            saved_ = std::string(current);
        }
    }
    ~ScopedEnvironmentVariable() { (void)restore(); }
    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;

    [[nodiscard]] bool set(const char* value) const {
        return setenv(name_, value, 1) == 0;
    }

    [[nodiscard]] bool restore() {
        if (restored_) {
            return true;
        }
        restored_ = true;
        if (saved_.has_value()) {
            return setenv(name_, saved_->c_str(), 1) == 0;
        }
        return unsetenv(name_) == 0;
    }

private:
    const char* name_;
    std::optional<std::string> saved_;
    bool restored_{false};
};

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

bool contains_id(const std::vector<UUID128>& ids, const UUID128& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

const TrackSnapshot* find_track_snapshot(const TimelineSnapshot& snapshot,
                                         const TrackId& id) {
    for (const TrackSnapshot& track : snapshot.tracks) {
        if (track.id == id) {
            return &track;
        }
    }
    return nullptr;
}

const ClipSnapshot* find_clip_snapshot(const TimelineSnapshot& snapshot, const ClipId& id) {
    for (const TrackSnapshot& track : snapshot.tracks) {
        for (const ClipSnapshot& clip : track.clips) {
            if (clip.id == id) {
                return &clip;
            }
        }
    }
    return nullptr;
}

struct LinkedClipSession {
    std::unique_ptr<NleSession> session;
    TempDir directory;
    MediaId media{};
    TrackId v1{};
    TrackId audio_track{};
    ClipId video_clip{};
    ClipId audio_clip{};
};

void build_linked_clips(LinkedClipSession& sample, FrameRange range) {
    const auto wav_path = sample.directory.path() / "audio.wav";
    write_test_wav(wav_path, 48000, 2, 4800);
    sample.session = open_empty_session();
    ASSERT_NE(sample.session, nullptr);
    sample.media = import_dummy_media(*sample.session, wav_path);
    auto v1 = sample.session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(v1.ok()) << v1.status().message();
    sample.v1 = v1.value().affected[0];
    InsertClipCommand insert;
    insert.track = sample.v1;
    insert.media = sample.media;
    insert.timeline_range = range;
    insert.source_range = FrameRange{0, range.duration};
    insert.name = "Clip";
    auto inserted = sample.session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    ASSERT_EQ(inserted.value().affected.size(), 3U);
    sample.video_clip = inserted.value().affected[0];
    sample.audio_track = inserted.value().affected[1];
    sample.audio_clip = inserted.value().affected[2];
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

TEST(PublicApiTest, NewEffectCatalogAndParamsValidate) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, media_path);
    auto v1_result =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(v1_result.ok()) << v1_result.status().message();
    const TrackId v1 = v1_result.value().affected[0];

    InsertClipCommand insert;
    insert.track = v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 20};
    insert.source_range = FrameRange{0, 4};
    insert.name = "Clip";
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    const ClipId clip = inserted.value().affected[0];

    auto find_descriptor = [](const std::vector<EffectDescriptor>& catalog,
                              EffectType type) -> const EffectDescriptor* {
        for (const EffectDescriptor& descriptor : catalog) {
            if (descriptor.type == type) {
                return &descriptor;
            }
        }
        return nullptr;
    };
    auto find_param = [](const EffectDescriptor& descriptor,
                         const std::string& id) -> const ParamDescriptor* {
        for (const ParamDescriptor& param : descriptor.params) {
            if (param.id == id) {
                return &param;
            }
        }
        return nullptr;
    };
    auto expect_float_param = [&find_param](const EffectDescriptor& descriptor,
                                            const char* id, float default_value,
                                            double min, double max, double step,
                                            bool animatable) {
        const ParamDescriptor* param = find_param(descriptor, id);
        ASSERT_NE(param, nullptr) << id;
        EXPECT_EQ(param->type, ParamValueType::Float) << id;
        const auto* value = std::get_if<float>(&param->default_value);
        ASSERT_NE(value, nullptr) << id;
        EXPECT_FLOAT_EQ(*value, default_value) << id;
        ASSERT_TRUE(param->min.has_value()) << id;
        ASSERT_TRUE(param->max.has_value()) << id;
        EXPECT_DOUBLE_EQ(*param->min, min) << id;
        EXPECT_DOUBLE_EQ(*param->max, max) << id;
        EXPECT_DOUBLE_EQ(param->step, step) << id;
        EXPECT_EQ(param->animatable, animatable) << id;
    };

    const std::vector<EffectDescriptor> catalog = session->edit().effect_catalog();
    const EffectDescriptor* scale = find_descriptor(catalog, EffectType::Scale);
    const EffectDescriptor* rotate = find_descriptor(catalog, EffectType::Rotate);
    const EffectDescriptor* grayscale = find_descriptor(catalog, EffectType::Grayscale);
    const EffectDescriptor* starlight = find_descriptor(catalog, EffectType::Starlight);
    ASSERT_NE(scale, nullptr);
    ASSERT_NE(rotate, nullptr);
    ASSERT_NE(grayscale, nullptr);
    ASSERT_NE(starlight, nullptr);
    EXPECT_TRUE(scale->available);
    EXPECT_TRUE(rotate->available);
    EXPECT_TRUE(grayscale->available);
    EXPECT_TRUE(starlight->available);

    EXPECT_EQ(scale->name, "Scale");
    EXPECT_EQ(scale->params.size(), 4U);
    expect_float_param(*scale, "scale_x", 1.0F, 0.01, 16.0, 0.01, true);
    expect_float_param(*scale, "scale_y", 1.0F, 0.01, 16.0, 0.01, true);
    expect_float_param(*scale, "center_x", 0.5F, 0.0, 1.0, 0.01, true);
    expect_float_param(*scale, "center_y", 0.5F, 0.0, 1.0, 0.01, true);

    EXPECT_EQ(rotate->name, "Rotate");
    EXPECT_EQ(rotate->params.size(), 3U);
    expect_float_param(*rotate, "angle", 0.0F, -360.0, 360.0, 1.0, true);
    expect_float_param(*rotate, "center_x", 0.5F, 0.0, 1.0, 0.01, true);
    expect_float_param(*rotate, "center_y", 0.5F, 0.0, 1.0, 0.01, true);

    EXPECT_EQ(grayscale->name, "Grayscale");
    EXPECT_EQ(grayscale->params.size(), 1U);
    expect_float_param(*grayscale, "amount", 1.0F, 0.0, 1.0, 0.01, true);

    EXPECT_EQ(starlight->name, "Starlight");
    EXPECT_EQ(starlight->params.size(), 6U);
    expect_float_param(*starlight, "density", 0.12F, 0.0, 1.0, 0.01, true);
    expect_float_param(*starlight, "size", 0.06F, 0.01, 0.5, 0.01, true);
    expect_float_param(*starlight, "intensity", 1.2F, 0.0, 4.0, 0.01, true);
    expect_float_param(*starlight, "twinkle_speed", 1.5F, 0.0, 10.0, 0.01, true);
    const ParamDescriptor* color = find_param(*starlight, "color");
    ASSERT_NE(color, nullptr);
    EXPECT_EQ(color->type, ParamValueType::String);
    const auto* color_default = std::get_if<std::string>(&color->default_value);
    ASSERT_NE(color_default, nullptr);
    EXPECT_EQ(*color_default, "#fff4c2");
    EXPECT_FALSE(color->animatable);
    const ParamDescriptor* seed = find_param(*starlight, "seed");
    ASSERT_NE(seed, nullptr);
    EXPECT_EQ(seed->type, ParamValueType::Int);
    const auto* seed_default = std::get_if<std::int64_t>(&seed->default_value);
    ASSERT_NE(seed_default, nullptr);
    EXPECT_EQ(*seed_default, 0);
    EXPECT_FALSE(seed->animatable);

    AddTrackCommand rotate_track;
    rotate_track.kind = TrackKind::Effect;
    rotate_track.layer = 1;
    rotate_track.name = "Rotate";
    rotate_track.parent = v1;
    rotate_track.effect_type = EffectType::Rotate;
    rotate_track.params["angle"] = 30.0F;
    auto track_result = session->edit().submit(rotate_track);
    ASSERT_TRUE(track_result.ok()) << track_result.status().message();
    ASSERT_GE(track_result.value().affected.size(), 2U);
    const TrackId rotate_track_id = track_result.value().affected[0];
    const EffectId track_effect = track_result.value().affected[1];

    ASSERT_TRUE(session->edit()
                    .submit(SetTrackEffectParamCommand{rotate_track_id, track_effect,
                                                       "angle", -180.0F})
                    .ok());
    auto bad_track_angle = session->edit().submit(
        SetTrackEffectParamCommand{rotate_track_id, track_effect, "angle", 400.0F});
    EXPECT_FALSE(bad_track_angle.ok());
    EXPECT_EQ(bad_track_angle.status().code(), base::ErrorCode::kInvalidArgument);

    AddEffectCommand add_grayscale;
    add_grayscale.clip = clip;
    add_grayscale.type = EffectType::Grayscale;
    add_grayscale.params["amount"] = 0.5F;
    auto grayscale_result = session->edit().submit(add_grayscale);
    ASSERT_TRUE(grayscale_result.ok()) << grayscale_result.status().message();
    const EffectId grayscale_effect = grayscale_result.value().affected[0];

    AddEffectCommand add_starlight;
    add_starlight.clip = clip;
    add_starlight.type = EffectType::Starlight;
    add_starlight.params["density"] = 0.25F;
    add_starlight.params["seed"] = std::int64_t{7};
    add_starlight.params["color"] = std::string("#aabbcc");
    auto starlight_result = session->edit().submit(add_starlight);
    ASSERT_TRUE(starlight_result.ok()) << starlight_result.status().message();
    const EffectId starlight_effect = starlight_result.value().affected[0];

    AddEffectCommand add_rotate;
    add_rotate.clip = clip;
    add_rotate.type = EffectType::Rotate;
    auto rotate_result = session->edit().submit(add_rotate);
    ASSERT_TRUE(rotate_result.ok()) << rotate_result.status().message();
    const EffectId rotate_effect = rotate_result.value().affected[0];

    ASSERT_TRUE(session->edit()
                    .submit(SetEffectParamCommand{clip, rotate_effect, "angle",
                                                  45.0F})
                    .ok());
    auto bad_clip_angle = session->edit().submit(
        SetEffectParamCommand{clip, rotate_effect, "angle", 361.0F});
    EXPECT_FALSE(bad_clip_angle.ok());
    EXPECT_EQ(bad_clip_angle.status().code(), base::ErrorCode::kInvalidArgument);
    auto wrong_angle_type = session->edit().submit(
        SetEffectParamCommand{clip, rotate_effect, "angle", std::int64_t{45}});
    EXPECT_FALSE(wrong_angle_type.ok());
    EXPECT_EQ(wrong_angle_type.status().code(), base::ErrorCode::kInvalidArgument);
    auto bad_center = session->edit().submit(
        SetEffectParamCommand{clip, rotate_effect, "center_x", 1.5F});
    EXPECT_FALSE(bad_center.ok());
    EXPECT_EQ(bad_center.status().code(), base::ErrorCode::kInvalidArgument);
    auto bad_amount = session->edit().submit(
        SetEffectParamCommand{clip, grayscale_effect, "amount", 1.5F});
    EXPECT_FALSE(bad_amount.ok());
    EXPECT_EQ(bad_amount.status().code(), base::ErrorCode::kInvalidArgument);
    auto wrong_seed_type = session->edit().submit(
        SetEffectParamCommand{clip, starlight_effect, "seed", 3.0F});
    EXPECT_FALSE(wrong_seed_type.ok());
    EXPECT_EQ(wrong_seed_type.status().code(), base::ErrorCode::kInvalidArgument);
    ASSERT_TRUE(session->edit()
                    .submit(SetEffectParamCommand{clip, starlight_effect, "seed",
                                                  std::int64_t{9}})
                    .ok());
    auto bad_density = session->edit().submit(
        SetEffectParamCommand{clip, starlight_effect, "density", 2.0F});
    EXPECT_FALSE(bad_density.ok());
    EXPECT_EQ(bad_density.status().code(), base::ErrorCode::kInvalidArgument);

    SetEffectKeyframeCommand rotate_keys;
    rotate_keys.clip = clip;
    rotate_keys.effect = rotate_effect;
    rotate_keys.param = "angle";
    rotate_keys.keyframes = {{0, -360.0F, InterpType::Linear},
                             {10, 360.0F, InterpType::Linear}};
    auto rotate_keys_result = session->edit().submit(rotate_keys);
    ASSERT_TRUE(rotate_keys_result.ok()) << rotate_keys_result.status().message();

    SetEffectKeyframeCommand bad_keys = rotate_keys;
    bad_keys.keyframes = {{0, 0.0F, InterpType::Linear},
                          {10, 400.0F, InterpType::Linear}};
    auto bad_keys_result = session->edit().submit(bad_keys);
    EXPECT_FALSE(bad_keys_result.ok());
    EXPECT_EQ(bad_keys_result.status().code(), base::ErrorCode::kInvalidArgument);

    SetEffectKeyframeCommand color_keys;
    color_keys.clip = clip;
    color_keys.effect = starlight_effect;
    color_keys.param = "color";
    color_keys.keyframes = {{0, 0.0F, InterpType::Linear}};
    auto color_keys_result = session->edit().submit(color_keys);
    EXPECT_FALSE(color_keys_result.ok());
    EXPECT_EQ(color_keys_result.status().code(), base::ErrorCode::kInvalidArgument);

    SetEffectKeyframeCommand seed_keys;
    seed_keys.clip = clip;
    seed_keys.effect = starlight_effect;
    seed_keys.param = "seed";
    seed_keys.keyframes = {{0, 0.0F, InterpType::Linear}};
    auto seed_keys_result = session->edit().submit(seed_keys);
    EXPECT_FALSE(seed_keys_result.ok());
    EXPECT_EQ(seed_keys_result.status().code(), base::ErrorCode::kInvalidArgument);

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    const TrackSnapshot* video_track = nullptr;
    const TrackSnapshot* effect_track = nullptr;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == v1) {
            video_track = &track;
        } else if (track.id == rotate_track_id) {
            effect_track = &track;
        }
    }
    ASSERT_NE(video_track, nullptr);
    ASSERT_NE(effect_track, nullptr);
    EXPECT_EQ(effect_track->kind, TrackKind::Effect);
    ASSERT_EQ(effect_track->effects.size(), 1U);
    EXPECT_EQ(effect_track->effects[0].type, EffectType::Rotate);
    const auto track_angle = effect_track->effects[0].params.constants.find("angle");
    ASSERT_NE(track_angle, effect_track->effects[0].params.constants.end());
    ASSERT_TRUE(std::holds_alternative<float>(track_angle->second));
    EXPECT_FLOAT_EQ(std::get<float>(track_angle->second), -180.0F);

    ASSERT_EQ(video_track->clips.size(), 1U);
    const ClipSnapshot& clip_snapshot = video_track->clips[0];
    ASSERT_EQ(clip_snapshot.effects.size(), 3U);
    const EffectSnapshot* grayscale_snapshot = nullptr;
    const EffectSnapshot* starlight_snapshot = nullptr;
    const EffectSnapshot* rotate_snapshot = nullptr;
    for (const EffectSnapshot& effect : clip_snapshot.effects) {
        if (effect.type == EffectType::Grayscale) {
            grayscale_snapshot = &effect;
        } else if (effect.type == EffectType::Starlight) {
            starlight_snapshot = &effect;
        } else if (effect.type == EffectType::Rotate) {
            rotate_snapshot = &effect;
        }
    }
    ASSERT_NE(grayscale_snapshot, nullptr);
    ASSERT_NE(starlight_snapshot, nullptr);
    ASSERT_NE(rotate_snapshot, nullptr);
    ASSERT_TRUE(starlight_snapshot->params.constants.contains("seed"));
    const auto& seed_value = starlight_snapshot->params.constants.at("seed");
    ASSERT_TRUE(std::holds_alternative<std::int64_t>(seed_value));
    EXPECT_EQ(std::get<std::int64_t>(seed_value), 9);
    ASSERT_TRUE(starlight_snapshot->params.constants.contains("intensity"));
    const auto& intensity = starlight_snapshot->params.constants.at("intensity");
    ASSERT_TRUE(std::holds_alternative<float>(intensity));
    EXPECT_FLOAT_EQ(std::get<float>(intensity), 1.2F);
    const auto& starlight_color = starlight_snapshot->params.constants.at("color");
    ASSERT_TRUE(std::holds_alternative<std::string>(starlight_color));
    EXPECT_EQ(std::get<std::string>(starlight_color), "#aabbcc");
    ASSERT_EQ(rotate_snapshot->params.tracks.count("angle"), 1U);
    EXPECT_EQ(rotate_snapshot->params.tracks.at("angle").size(), 2U);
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

TEST(PublicApiTest, GraphBuilderAndPublicPreviewUseGpuRenderPath) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    ProjectSettings settings;
    settings.resolution = {16, 16};
    settings.frame_rate = Rational{30, 1};
    ASSERT_TRUE(session->project().set_settings(settings).ok());
    if (!session->capabilities().gpu_preview) {
        GTEST_SKIP() << "GPU preview is unavailable";
    }
    const MediaId media = import_dummy_media(*session, media_path);

    auto track_result =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(track_result.ok()) << track_result.status().message();
    const TrackId track_v1 = track_result.value().affected[0];
    auto top_track_result =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 2, "V2"});
    ASSERT_TRUE(top_track_result.ok()) << top_track_result.status().message();
    const TrackId track_v2 = top_track_result.value().affected[0];

    InsertClipCommand insert_first;
    insert_first.track = track_v1;
    insert_first.media = media;
    insert_first.timeline_range = FrameRange{0, 10};
    insert_first.source_range = FrameRange{0, 10};
    insert_first.name = "First";
    auto first_inserted = session->edit().submit(insert_first);
    ASSERT_TRUE(first_inserted.ok()) << first_inserted.status().message();
    const ClipId first_clip = first_inserted.value().affected[0];

    InsertClipCommand insert_second = insert_first;
    insert_second.timeline_range = FrameRange{10, 10};
    insert_second.name = "Second";
    auto second_inserted = session->edit().submit(insert_second);
    ASSERT_TRUE(second_inserted.ok()) << second_inserted.status().message();
    const ClipId second_clip = second_inserted.value().affected[0];

    AddTransitionCommand transition_command;
    transition_command.clip = first_clip;
    transition_command.boundary = Boundary::Out;
    transition_command.kind = TransKind::CrossDissolve;
    transition_command.duration = 4;
    auto transition_result = session->edit().submit(transition_command);
    ASSERT_TRUE(transition_result.ok()) << transition_result.status().message();

    AddEffectCommand grayscale_command;
    grayscale_command.clip = first_clip;
    grayscale_command.type = EffectType::Grayscale;
    grayscale_command.params["amount"] = 0.5F;
    auto grayscale_result = session->edit().submit(grayscale_command);
    ASSERT_TRUE(grayscale_result.ok()) << grayscale_result.status().message();

    AddEffectCommand sticker_command;
    sticker_command.clip = second_clip;
    sticker_command.type = EffectType::Sticker;
    sticker_command.params["x"] = 0.5F;
    sticker_command.params["y"] = 0.5F;
    sticker_command.params["scale"] = 0.5F;
    sticker_command.params["opacity"] = 0.75F;
    sticker_command.params["color"] = std::string("#ff0000");
    auto sticker_result = session->edit().submit(sticker_command);
    ASSERT_TRUE(sticker_result.ok()) << sticker_result.status().message();

    InsertClipCommand insert_top = insert_first;
    insert_top.track = track_v2;
    insert_top.timeline_range = FrameRange{0, 20};
    insert_top.name = "Top";
    auto top_inserted = session->edit().submit(insert_top);
    ASSERT_TRUE(top_inserted.ok()) << top_inserted.status().message();

    const auto sink = std::make_shared<RecordingPreviewSink>();
    ASSERT_TRUE(session->playback().set_preview_sink(sink).ok());
    std::vector<Event> events;
    auto subscription = session->events().subscribe(
        {}, [&events](const Event& event) { events.push_back(event); });
    ASSERT_TRUE(session->playback().seek(8).ok());
    ASSERT_TRUE(wait_until(*session, [&]() { return sink->count() >= 1U; }));
    auto preview_frames = sink->frames();
    ASSERT_FALSE(preview_frames.empty());
    EXPECT_EQ(preview_frames.front().frame, 8);
    EXPECT_EQ(preview_frames.front().resolution, (Resolution{16, 16}));
    ASSERT_NE(preview_frames.front().image, nullptr);
    ASSERT_FALSE(preview_frames.front().image->bytes.empty());
    bool saw_error = false;
    for (const Event& event : events) {
        if (event.kind == EventKind::Error) {
            saw_error = true;
            ADD_FAILURE() << event.message;
        }
    }
    EXPECT_FALSE(saw_error);

    ExportRequest request;
    request.range = FrameRange{0, 12};
    request.output.resolution = {16, 16};
    request.output.frame_rate = Rational{30, 1};
    request.output.pixel_format = PixelFormat::RGBA8Unorm;
    request.output_path = directory.path() / "gpu-path.mp4";
    request.container = "mp4";
    request.video_codec = "mpeg4";
    request.video_bitrate = 800000;
    auto submitted = session->export_jobs().submit(request);
    ASSERT_TRUE(submitted.ok()) << submitted.status().message();
    ASSERT_TRUE(wait_until(*session, [&]() {
        auto job = session->export_jobs().job(submitted.value());
        return job.ok() && job.value().state == ProgressState::Completed;
    }, std::chrono::milliseconds(8000)));
    EXPECT_TRUE(std::filesystem::exists(request.output_path));

    ScopedEnvironmentVariable gpu_env("ROOKIE_NLE_DISABLE_GPU");
    ASSERT_TRUE(gpu_env.set("1"));
    EXPECT_FALSE(session->capabilities().gpu_preview);
    ExportRequest blocked = request;
    blocked.range = FrameRange{0, 4};
    blocked.output_path = directory.path() / "blocked.mp4";
    auto blocked_submitted = session->export_jobs().submit(blocked);
    ASSERT_TRUE(blocked_submitted.ok()) << blocked_submitted.status().message();
    ASSERT_TRUE(wait_until(*session, [&]() {
        auto job = session->export_jobs().job(blocked_submitted.value());
        return job.ok() && job.value().state == ProgressState::Failed;
    }, std::chrono::milliseconds(8000)));
    auto blocked_job = session->export_jobs().job(blocked_submitted.value());
    ASSERT_TRUE(blocked_job.ok());
    EXPECT_EQ(blocked_job.value().state, ProgressState::Failed);
    ASSERT_TRUE(gpu_env.restore());
    EXPECT_TRUE(session->capabilities().gpu_preview);
    (void)subscription;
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
    ASSERT_EQ(invert_result.value().affected.size(), 3U);
    const EffectId invert_effect = invert_result.value().affected[0];
    EXPECT_EQ(invert_result.value().affected[2], grade);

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
            EXPECT_EQ(track.link_state, TrackLinkState::None);
            EXPECT_FALSE(track.linked_track_id.has_value());
        }
    }
    EXPECT_TRUE(detached_survives);

    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 3U);
    bool restored_detached = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == audio_track) {
            restored_detached = true;
            EXPECT_EQ(track.link_state, TrackLinkState::Detached);
            EXPECT_EQ(track.linked_track_id, std::optional<TrackId>{v1});
        }
    }
    EXPECT_TRUE(restored_detached);

    ASSERT_TRUE(session->edit().undo().ok());
    ASSERT_TRUE(session->edit().submit(RemoveTrackCommand{v1}).ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 1U);
    EXPECT_EQ(snapshot.value().tracks[0].id, v2);

    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 3U);
    bool restored_linked_audio = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == audio_track) {
            restored_linked_audio = true;
            EXPECT_EQ(track.parent_id, std::optional<TrackId>{v1});
            EXPECT_EQ(track.link_state, TrackLinkState::Linked);
            EXPECT_EQ(track.linked_track_id, std::optional<TrackId>{v1});
        }
    }
    EXPECT_TRUE(restored_linked_audio);
}

TEST(PublicApiTest, TimelineServiceHierarchySnapshotReflectsTreeAndLinks) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, media_path);

    auto v1_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 5, "V1"});
    ASSERT_TRUE(v1_result.ok()) << v1_result.status().message();
    const TrackId v1 = v1_result.value().affected[0];
    auto v2_result = session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V2"});
    ASSERT_TRUE(v2_result.ok()) << v2_result.status().message();
    const TrackId v2 = v2_result.value().affected[0];

    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 2;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    ASSERT_GE(grade_result.value().affected.size(), 2U);
    const TrackId grade = grade_result.value().affected[0];
    const EffectId initial_effect = grade_result.value().affected[1];

    auto linked_result =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 1, "Linked Audio", v1});
    ASSERT_TRUE(linked_result.ok()) << linked_result.status().message();
    const TrackId linked_audio = linked_result.value().affected[0];

    auto detached_result =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 3, "Detached Audio", v1});
    ASSERT_TRUE(detached_result.ok()) << detached_result.status().message();
    const TrackId detached_audio = detached_result.value().affected[0];
    ASSERT_TRUE(session->edit().submit(DetachAudioTrackCommand{detached_audio}).ok());

    InsertClipCommand insert;
    insert.track = v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    insert.name = "First";
    auto first = session->edit().submit(insert);
    ASSERT_TRUE(first.ok()) << first.status().message();
    const ClipId first_clip = first.value().affected[0];

    AddEffectCommand clip_effect_command;
    clip_effect_command.clip = first_clip;
    clip_effect_command.type = EffectType::Brightness;
    clip_effect_command.params["brightness"] = 0.25F;
    auto clip_effect_result = session->edit().submit(clip_effect_command);
    ASSERT_TRUE(clip_effect_result.ok()) << clip_effect_result.status().message();
    const EffectId clip_effect = clip_effect_result.value().affected[0];

    AddTransitionCommand transition_command;
    transition_command.clip = first_clip;
    transition_command.boundary = Boundary::Out;
    transition_command.kind = TransKind::CrossDissolve;
    transition_command.duration = 4;
    auto transition_result = session->edit().submit(transition_command);
    ASSERT_TRUE(transition_result.ok()) << transition_result.status().message();
    const TransitionId transition_id = transition_result.value().affected[0];

    const TimelineId inner_id = generate_uuid_v7();
    InsertClipCommand nested_insert;
    nested_insert.track = v1;
    nested_insert.nested_timeline = inner_id;
    nested_insert.timeline_range = FrameRange{20, 10};
    nested_insert.source_range = FrameRange{0, 10};
    nested_insert.name = "Nested Clip";
    nested_insert.link_audio = false;
    auto nested_result = session->edit().submit(nested_insert);
    ASSERT_TRUE(nested_result.ok()) << nested_result.status().message();
    ASSERT_EQ(nested_result.value().affected.size(), 1U);
    const ClipId nested_clip = nested_result.value().affected[0];

    AddTrackEffectCommand add_invert;
    add_invert.track = grade;
    add_invert.type = EffectType::Invert;
    add_invert.active_range = FrameRange{2, 3};
    auto invert_result = session->edit().submit(add_invert);
    ASSERT_TRUE(invert_result.ok()) << invert_result.status().message();
    ASSERT_EQ(invert_result.value().affected.size(), 3U);
    const EffectId invert_effect = invert_result.value().affected[0];

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    const TimelineSnapshot& flat = snapshot.value();
    ASSERT_EQ(flat.tracks.size(), 5U);
    EXPECT_EQ(flat.tracks[0].id, v1);
    EXPECT_EQ(flat.tracks[0].index, 0);
    EXPECT_FALSE(flat.tracks[0].parent_id.has_value());
    EXPECT_EQ(flat.tracks[0].name, "V1");
    ASSERT_EQ(flat.tracks[0].children.size(), 2U);
    EXPECT_EQ(flat.tracks[0].children[0].id, grade);
    EXPECT_EQ(flat.tracks[0].children[0].index, 1);
    EXPECT_EQ(flat.tracks[0].children[0].parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(flat.tracks[0].children[0].kind, TrackKind::Effect);
    ASSERT_EQ(flat.tracks[0].children[0].effects.size(), 2U);
    EXPECT_EQ(flat.tracks[0].children[0].effects[0].id, initial_effect);
    EXPECT_EQ(flat.tracks[0].children[0].effects[0].display_name, "Brightness");
    EXPECT_EQ(flat.tracks[0].children[0].effects[0].active_range, (FrameRange{0, 30}));
    EXPECT_EQ(flat.tracks[0].children[0].effects[1].id, invert_effect);
    EXPECT_EQ(flat.tracks[0].children[0].effects[1].display_name, "Invert");
    EXPECT_EQ(flat.tracks[0].children[0].effects[1].active_range, (FrameRange{2, 3}));
    EXPECT_EQ(flat.tracks[0].children[1].id, linked_audio);
    EXPECT_EQ(flat.tracks[0].children[1].index, 2);
    EXPECT_EQ(flat.tracks[0].children[1].parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(flat.tracks[0].children[1].link_state, TrackLinkState::Linked);
    EXPECT_EQ(flat.tracks[0].children[1].linked_track_id, std::optional<TrackId>{v1});
    EXPECT_TRUE(flat.tracks[0].children[1].children.empty());

    EXPECT_EQ(flat.tracks[1].id, grade);
    EXPECT_EQ(flat.tracks[1].index, 1);
    EXPECT_EQ(flat.tracks[1].parent_id, std::optional<TrackId>{v1});
    ASSERT_EQ(flat.tracks[1].effects.size(), 2U);
    EXPECT_EQ(flat.tracks[1].effects[0].active_range, (FrameRange{0, 30}));
    EXPECT_EQ(flat.tracks[2].id, linked_audio);
    EXPECT_EQ(flat.tracks[2].index, 2);
    EXPECT_EQ(flat.tracks[2].link_state, TrackLinkState::Linked);
    EXPECT_EQ(flat.tracks[2].linked_track_id, std::optional<TrackId>{v1});
    EXPECT_EQ(flat.tracks[3].id, detached_audio);
    EXPECT_EQ(flat.tracks[3].index, 3);
    EXPECT_FALSE(flat.tracks[3].parent_id.has_value());
    EXPECT_EQ(flat.tracks[3].link_state, TrackLinkState::Detached);
    EXPECT_EQ(flat.tracks[3].linked_track_id, std::optional<TrackId>{v1});
    EXPECT_EQ(flat.tracks[4].id, v2);
    EXPECT_EQ(flat.tracks[4].index, 4);
    EXPECT_TRUE(flat.tracks[4].children.empty());

    ASSERT_EQ(flat.tracks[0].clips.size(), 2U);
    EXPECT_EQ(flat.tracks[0].clips[0].id, first_clip);
    ASSERT_EQ(flat.tracks[0].clips[0].effects.size(), 1U);
    EXPECT_EQ(flat.tracks[0].clips[0].effects[0].id, clip_effect);
    EXPECT_EQ(flat.tracks[0].clips[0].effects[0].display_name, "Brightness");
    EXPECT_EQ(flat.tracks[0].clips[0].effects[0].active_range, (FrameRange{0, 10}));
    ASSERT_EQ(flat.tracks[0].clips[0].transitions.size(), 1U);
    EXPECT_EQ(flat.tracks[0].clips[0].transitions[0].id, transition_id);
    EXPECT_EQ(flat.tracks[0].clips[1].id, nested_clip);

    auto hierarchy = session->timeline().hierarchy();
    ASSERT_TRUE(hierarchy.ok()) << hierarchy.status().message();
    const TimelineHierarchySnapshot& tree = hierarchy.value();
    EXPECT_EQ(tree.id, flat.id);
    EXPECT_EQ(tree.version, flat.version);
    EXPECT_FALSE(tree.preview);
    EXPECT_EQ(tree.frame_rate, flat.frame_rate);
    EXPECT_EQ(tree.duration, flat.duration);
    ASSERT_EQ(tree.roots.size(), 3U);
    const TimelineHierarchyNode& v1_root = tree.roots[0];
    EXPECT_EQ(v1_root.id, v1);
    EXPECT_EQ(v1_root.kind, "video_track");
    EXPECT_EQ(v1_root.name, "V1");
    EXPECT_TRUE(v1_root.parent_id.is_nil());
    EXPECT_EQ(v1_root.depth, 0);
    EXPECT_TRUE(v1_root.expandable);
    EXPECT_TRUE(v1_root.has_children);
    EXPECT_EQ(v1_root.link_state, TrackLinkState::None);
    EXPECT_FALSE(v1_root.linked_origin_id.has_value());

    auto find_child = [](const TimelineHierarchyNode& parent,
                         const UUID128& id) -> const TimelineHierarchyNode* {
        for (const TimelineHierarchyNode& child : parent.children) {
            if (child.id == id) {
                return &child;
            }
        }
        return nullptr;
    };

    const TimelineHierarchyNode* grade_node = find_child(v1_root, grade);
    ASSERT_NE(grade_node, nullptr);
    EXPECT_EQ(grade_node->kind, "effect_track");
    EXPECT_EQ(grade_node->name, "Grade");
    EXPECT_EQ(grade_node->parent_id, v1);
    EXPECT_EQ(grade_node->depth, 1);
    EXPECT_TRUE(grade_node->expandable);
    EXPECT_TRUE(grade_node->has_children);
    ASSERT_EQ(grade_node->children.size(), 2U);
    EXPECT_EQ(grade_node->children[0].id, initial_effect);
    EXPECT_EQ(grade_node->children[0].kind, "effect");
    EXPECT_EQ(grade_node->children[0].name, "Brightness");
    EXPECT_EQ(grade_node->children[0].parent_id, grade);
    EXPECT_EQ(grade_node->children[0].depth, 2);
    EXPECT_FALSE(grade_node->children[0].expandable);
    EXPECT_EQ(grade_node->children[1].id, invert_effect);
    EXPECT_EQ(grade_node->children[1].kind, "effect");
    EXPECT_EQ(grade_node->children[1].name, "Invert");
    EXPECT_EQ(grade_node->children[1].parent_id, grade);
    EXPECT_EQ(grade_node->children[1].depth, 2);

    const TimelineHierarchyNode* audio_node = find_child(v1_root, linked_audio);
    ASSERT_NE(audio_node, nullptr);
    EXPECT_EQ(audio_node->kind, "audio_track");
    EXPECT_EQ(audio_node->parent_id, v1);
    EXPECT_EQ(audio_node->depth, 1);
    EXPECT_EQ(audio_node->link_state, TrackLinkState::Linked);
    EXPECT_EQ(audio_node->linked_origin_id, std::optional<UUID128>{v1});
    EXPECT_FALSE(audio_node->expandable);
    EXPECT_FALSE(audio_node->has_children);

    const TimelineHierarchyNode* clip_node = find_child(v1_root, first_clip);
    ASSERT_NE(clip_node, nullptr);
    EXPECT_EQ(clip_node->kind, "clip");
    EXPECT_EQ(clip_node->name, "First");
    EXPECT_EQ(clip_node->parent_id, v1);
    EXPECT_EQ(clip_node->depth, 1);
    EXPECT_TRUE(clip_node->expandable);
    EXPECT_TRUE(clip_node->has_children);
    const TimelineHierarchyNode* clip_effect_node =
        find_child(*clip_node, clip_effect);
    ASSERT_NE(clip_effect_node, nullptr);
    EXPECT_EQ(clip_effect_node->kind, "effect");
    EXPECT_EQ(clip_effect_node->name, "Brightness");
    EXPECT_EQ(clip_effect_node->parent_id, first_clip);
    EXPECT_EQ(clip_effect_node->depth, 2);
    EXPECT_FALSE(clip_effect_node->has_children);
    const TimelineHierarchyNode* transition_node =
        find_child(*clip_node, transition_id);
    ASSERT_NE(transition_node, nullptr);
    EXPECT_EQ(transition_node->kind, "transition");
    EXPECT_EQ(transition_node->name, "Cross Dissolve");
    EXPECT_EQ(transition_node->parent_id, first_clip);
    EXPECT_EQ(transition_node->depth, 2);
    EXPECT_FALSE(transition_node->expandable);

    const TimelineHierarchyNode* nested_node = find_child(v1_root, nested_clip);
    ASSERT_NE(nested_node, nullptr);
    EXPECT_EQ(nested_node->kind, "nested_timeline");
    EXPECT_EQ(nested_node->name, inner_id.to_string());
    EXPECT_EQ(nested_node->parent_id, v1);
    EXPECT_EQ(nested_node->depth, 1);
    EXPECT_FALSE(nested_node->expandable);
    EXPECT_FALSE(nested_node->has_children);
    EXPECT_TRUE(nested_node->children.empty());

    const TimelineHierarchyNode& detached_root = tree.roots[1];
    EXPECT_EQ(detached_root.id, detached_audio);
    EXPECT_EQ(detached_root.kind, "audio_track");
    EXPECT_EQ(detached_root.name, "Detached Audio");
    EXPECT_EQ(detached_root.depth, 0);
    EXPECT_EQ(detached_root.link_state, TrackLinkState::Detached);
    EXPECT_EQ(detached_root.linked_origin_id, std::optional<UUID128>{v1});
    EXPECT_FALSE(detached_root.expandable);
    const TimelineHierarchyNode& v2_root = tree.roots[2];
    EXPECT_EQ(v2_root.id, v2);
    EXPECT_EQ(v2_root.kind, "video_track");
    EXPECT_EQ(v2_root.depth, 0);
    EXPECT_FALSE(v2_root.expandable);
    EXPECT_FALSE(v2_root.has_children);

    std::vector<TimelineHierarchyRow> flattened;
    auto flatten = [](auto&& self, const std::vector<TimelineHierarchyNode>& nodes,
                      std::vector<TimelineHierarchyRow>& out) -> void {
        for (const TimelineHierarchyNode& node : nodes) {
            TimelineHierarchyRow row;
            row.id = node.id;
            row.parent_id = node.parent_id;
            row.depth = node.depth;
            row.kind = node.kind;
            row.name = node.name;
            row.expandable = node.expandable;
            row.has_children = node.has_children;
            row.link_state = node.link_state;
            row.linked_origin_id = node.linked_origin_id;
            out.push_back(std::move(row));
            self(self, node.children, out);
        }
    };
    flatten(flatten, tree.roots, flattened);
    ASSERT_EQ(tree.rows.size(), flattened.size());
    for (std::size_t index = 0; index < flattened.size(); ++index) {
        EXPECT_EQ(tree.rows[index].id, flattened[index].id);
        EXPECT_EQ(tree.rows[index].parent_id, flattened[index].parent_id);
        EXPECT_EQ(tree.rows[index].depth, flattened[index].depth);
        EXPECT_EQ(tree.rows[index].kind, flattened[index].kind);
        EXPECT_EQ(tree.rows[index].name, flattened[index].name);
        EXPECT_EQ(tree.rows[index].expandable, flattened[index].expandable);
        EXPECT_EQ(tree.rows[index].has_children, flattened[index].has_children);
        EXPECT_EQ(tree.rows[index].link_state, flattened[index].link_state);
        EXPECT_EQ(tree.rows[index].linked_origin_id, flattened[index].linked_origin_id);
    }
    EXPECT_EQ(tree.rows[0].id, v1);
    EXPECT_EQ(tree.rows[0].depth, 0);
    EXPECT_TRUE(tree.rows[0].parent_id.is_nil());

    HierarchyQuery range_query;
    range_query.visible_range = FrameRange{0, 5};
    auto filtered_hierarchy = session->timeline().hierarchy(range_query);
    ASSERT_TRUE(filtered_hierarchy.ok()) << filtered_hierarchy.status().message();
    ASSERT_FALSE(filtered_hierarchy.value().roots.empty());
    const TimelineHierarchyNode& filtered_v1 = filtered_hierarchy.value().roots[0];
    EXPECT_EQ(filtered_v1.id, v1);
    EXPECT_NE(find_child(filtered_v1, first_clip), nullptr);
    EXPECT_EQ(find_child(filtered_v1, nested_clip), nullptr);

    auto layout = session->timeline().layout();
    ASSERT_TRUE(layout.ok()) << layout.status().message();
    const TimelineLayout& rows = layout.value();
    ASSERT_EQ(rows.rows.size(), 5U);
    EXPECT_EQ(rows.rows[0].track_id, v1);
    EXPECT_EQ(rows.rows[0].index, 0);
    EXPECT_FALSE(rows.rows[0].parent_track_id.has_value());
    EXPECT_EQ(rows.rows[0].depth, 0);
    EXPECT_EQ(rows.rows[0].kind, TrackKind::Video);
    EXPECT_EQ(rows.rows[0].name, "V1");
    EXPECT_EQ(rows.rows[0].link_state, TrackLinkState::None);
    EXPECT_FALSE(rows.rows[0].linked_track_id.has_value());
    EXPECT_TRUE(rows.rows[0].expandable);
    EXPECT_EQ(rows.rows[1].track_id, grade);
    EXPECT_EQ(rows.rows[1].index, 1);
    EXPECT_EQ(rows.rows[1].parent_track_id, std::optional<TrackId>{v1});
    EXPECT_EQ(rows.rows[1].depth, 1);
    EXPECT_EQ(rows.rows[1].kind, TrackKind::Effect);
    EXPECT_EQ(rows.rows[1].name, "Grade");
    EXPECT_FALSE(rows.rows[1].expandable);
    EXPECT_EQ(rows.rows[2].track_id, linked_audio);
    EXPECT_EQ(rows.rows[2].index, 2);
    EXPECT_EQ(rows.rows[2].parent_track_id, std::optional<TrackId>{v1});
    EXPECT_EQ(rows.rows[2].depth, 1);
    EXPECT_EQ(rows.rows[2].kind, TrackKind::Audio);
    EXPECT_EQ(rows.rows[2].name, "Linked Audio");
    EXPECT_EQ(rows.rows[2].link_state, TrackLinkState::Linked);
    EXPECT_EQ(rows.rows[2].linked_track_id, std::optional<TrackId>{v1});
    EXPECT_FALSE(rows.rows[2].expandable);
    EXPECT_EQ(rows.rows[3].track_id, detached_audio);
    EXPECT_EQ(rows.rows[3].index, 3);
    EXPECT_FALSE(rows.rows[3].parent_track_id.has_value());
    EXPECT_EQ(rows.rows[3].depth, 0);
    EXPECT_EQ(rows.rows[3].kind, TrackKind::Audio);
    EXPECT_EQ(rows.rows[3].name, "Detached Audio");
    EXPECT_EQ(rows.rows[3].link_state, TrackLinkState::Detached);
    EXPECT_EQ(rows.rows[3].linked_track_id, std::optional<TrackId>{v1});
    EXPECT_EQ(rows.rows[4].track_id, v2);
    EXPECT_EQ(rows.rows[4].index, 4);
    EXPECT_EQ(rows.rows[4].depth, 0);
    EXPECT_EQ(rows.rows[4].kind, TrackKind::Video);
    EXPECT_EQ(rows.rows[4].name, "V2");
    EXPECT_FALSE(rows.rows[4].expandable);

    LayoutQuery layout_query;
    layout_query.visible_range = FrameRange{0, 5};
    auto filtered_layout = session->timeline().layout(layout_query);
    ASSERT_TRUE(filtered_layout.ok()) << filtered_layout.status().message();
    ASSERT_EQ(filtered_layout.value().rows.size(), 5U);
    ASSERT_EQ(filtered_layout.value().rows[0].clips.size(), 1U);
    EXPECT_EQ(filtered_layout.value().rows[0].clips[0].clip_id, first_clip);
    EXPECT_EQ(filtered_layout.value().rows[0].clips[0].effective_range,
              (FrameRange{0, 5}));

    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{v2, false}).ok());
    auto hidden_hierarchy = session->timeline().hierarchy();
    ASSERT_TRUE(hidden_hierarchy.ok()) << hidden_hierarchy.status().message();
    ASSERT_EQ(hidden_hierarchy.value().roots.size(), 2U);
    EXPECT_EQ(hidden_hierarchy.value().roots[0].id, v1);
    EXPECT_EQ(hidden_hierarchy.value().roots[1].id, detached_audio);
    HierarchyQuery hidden_query;
    hidden_query.include_hidden = true;
    auto visible_hierarchy = session->timeline().hierarchy(hidden_query);
    ASSERT_TRUE(visible_hierarchy.ok()) << visible_hierarchy.status().message();
    ASSERT_EQ(visible_hierarchy.value().roots.size(), 3U);
    EXPECT_EQ(visible_hierarchy.value().roots[2].id, v2);
    auto hidden_layout = session->timeline().layout();
    ASSERT_TRUE(hidden_layout.ok()) << hidden_layout.status().message();
    ASSERT_EQ(hidden_layout.value().rows.size(), 4U);
    LayoutQuery all_layout_query;
    all_layout_query.include_hidden_tracks = true;
    auto all_layout = session->timeline().layout(all_layout_query);
    ASSERT_TRUE(all_layout.ok()) << all_layout.status().message();
    ASSERT_EQ(all_layout.value().rows.size(), 5U);
    EXPECT_EQ(all_layout.value().rows[4].track_id, v2);
}

TEST(PublicApiTest, MoveTrackReordersOnlyRootSiblings) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 2, "V1"}).value().affected[0];
    const TrackId v2 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V2"}).value().affected[0];
    const TrackId v3 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V3"}).value().affected[0];
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 2;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    const TrackId grade = grade_result.value().affected[0];

    auto moved = session->edit().submit(MoveTrackCommand{v3, 0});
    ASSERT_TRUE(moved.ok()) << moved.status().message();
    auto layout = session->timeline().layout();
    ASSERT_TRUE(layout.ok()) << layout.status().message();
    const auto& rows = layout.value().rows;
    ASSERT_EQ(rows.size(), 4U);
    EXPECT_EQ(rows[0].track_id, v3);
    EXPECT_EQ(rows[1].track_id, v1);
    EXPECT_EQ(rows[2].track_id, grade);
    EXPECT_EQ(rows[3].track_id, v2);

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    auto layer_of = [&snapshot](const TrackId& id) {
        for (const TrackSnapshot& track : snapshot.value().tracks) {
            if (track.id == id) {
                return track.layer;
            }
        }
        return -1;
    };
    EXPECT_EQ(layer_of(v3), 2);
    EXPECT_EQ(layer_of(v1), 1);
    EXPECT_EQ(layer_of(v2), 0);
    EXPECT_EQ(layer_of(grade), 2);
}

TEST(PublicApiTest, MoveTrackReordersChildSiblingsAndLeavesRootsUntouched) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 2, "V1"}).value().affected[0];
    const TrackId v2 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V2"}).value().affected[0];
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 1;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    const TrackId grade = grade_result.value().affected[0];
    auto linked_result =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "Linked", v1});
    ASSERT_TRUE(linked_result.ok()) << linked_result.status().message();
    const TrackId linked_audio = linked_result.value().affected[0];

    auto moved = session->edit().submit(MoveTrackCommand{linked_audio, 0});
    ASSERT_TRUE(moved.ok()) << moved.status().message();
    auto layout = session->timeline().layout();
    ASSERT_TRUE(layout.ok()) << layout.status().message();
    const auto& rows = layout.value().rows;
    ASSERT_EQ(rows.size(), 4U);
    EXPECT_EQ(rows[0].track_id, v1);
    EXPECT_EQ(rows[1].track_id, linked_audio);
    EXPECT_EQ(rows[2].track_id, grade);
    EXPECT_EQ(rows[3].track_id, v2);

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    auto layer_of = [&snapshot](const TrackId& id) {
        for (const TrackSnapshot& track : snapshot.value().tracks) {
            if (track.id == id) {
                return track.layer;
            }
        }
        return -1;
    };
    EXPECT_EQ(layer_of(linked_audio), 1);
    EXPECT_EQ(layer_of(grade), 0);
    EXPECT_EQ(layer_of(v1), 2);
    EXPECT_EQ(layer_of(v2), 1);
}

TEST(PublicApiTest, MoveTrackRejectsOutOfRangeSiblingIndex) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V1"}).value().affected[0];
    ASSERT_TRUE(
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V2"}).ok());
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 0;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    ASSERT_TRUE(session->edit().submit(grade_command).ok());

    auto too_high = session->edit().submit(MoveTrackCommand{v1, 2});
    EXPECT_FALSE(too_high.ok());
    EXPECT_EQ(too_high.status().code(), base::ErrorCode::kInvalidArgument);
    auto negative = session->edit().submit(MoveTrackCommand{v1, -1});
    EXPECT_FALSE(negative.ok());
    EXPECT_EQ(negative.status().code(), base::ErrorCode::kInvalidArgument);
    auto missing = session->edit().submit(MoveTrackCommand{generate_uuid_v7(), 0});
    EXPECT_FALSE(missing.ok());
    EXPECT_EQ(missing.status().code(), base::ErrorCode::kNotFound);
}

TEST(PublicApiTest, RemoveTrackEffectUndoRestoresOriginalOrder) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 0;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    const TrackId grade = grade_result.value().affected[0];
    const EffectId first = grade_result.value().affected[1];
    AddTrackEffectCommand add_second;
    add_second.track = grade;
    add_second.type = EffectType::Invert;
    auto second_result = session->edit().submit(add_second);
    ASSERT_TRUE(second_result.ok()) << second_result.status().message();
    const EffectId second = second_result.value().affected[0];
    AddTrackEffectCommand add_third;
    add_third.track = grade;
    add_third.type = EffectType::Contrast;
    auto third_result = session->edit().submit(add_third);
    ASSERT_TRUE(third_result.ok()) << third_result.status().message();
    const EffectId third = third_result.value().affected[0];

    auto effect_ids = [&session]() {
        std::vector<EffectId> ids;
        auto snapshot = session->timeline().snapshot();
        if (!snapshot.ok()) {
            return ids;
        }
        for (const TrackSnapshot& track : snapshot.value().tracks) {
            for (const EffectSnapshot& effect : track.effects) {
                ids.push_back(effect.id);
            }
        }
        return ids;
    };
    const std::vector<EffectId> original{first, second, third};
    ASSERT_EQ(effect_ids(), original);
    ASSERT_TRUE(session->edit().submit(RemoveTrackEffectCommand{grade, first}).ok());
    EXPECT_EQ(effect_ids(), (std::vector<EffectId>{second, third}));
    ASSERT_TRUE(session->edit().undo().ok());
    EXPECT_EQ(effect_ids(), original);
    ASSERT_TRUE(session->edit().redo().ok());
    EXPECT_EQ(effect_ids(), (std::vector<EffectId>{second, third}));
}

TEST(PublicApiTest, RemoveClipEffectUndoRestoresOriginalOrder) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path, "dummy-media-bytes");
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, media_path);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    insert.link_audio = false;
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    const ClipId clip = inserted.value().affected[0];
    auto add_effect = [&session, &clip](EffectType type) {
        AddEffectCommand command;
        command.clip = clip;
        command.type = type;
        auto result = session->edit().submit(command);
        EXPECT_TRUE(result.ok()) << result.status().message();
        return result.ok() ? result.value().affected[0] : EffectId{};
    };
    const EffectId first = add_effect(EffectType::Brightness);
    const EffectId second = add_effect(EffectType::Invert);
    const EffectId third = add_effect(EffectType::Contrast);

    auto effect_ids = [&session, &clip]() {
        std::vector<EffectId> ids;
        auto snapshot = session->timeline().snapshot();
        if (!snapshot.ok()) {
            return ids;
        }
        for (const TrackSnapshot& track : snapshot.value().tracks) {
            for (const ClipSnapshot& candidate : track.clips) {
                if (candidate.id == clip) {
                    for (const EffectSnapshot& effect : candidate.effects) {
                        ids.push_back(effect.id);
                    }
                }
            }
        }
        return ids;
    };
    const std::vector<EffectId> original{first, second, third};
    ASSERT_EQ(effect_ids(), original);
    ASSERT_TRUE(session->edit().submit(RemoveEffectCommand{clip, first}).ok());
    EXPECT_EQ(effect_ids(), (std::vector<EffectId>{second, third}));
    ASSERT_TRUE(session->edit().undo().ok());
    EXPECT_EQ(effect_ids(), original);
    ASSERT_TRUE(session->edit().redo().ok());
    EXPECT_EQ(effect_ids(), (std::vector<EffectId>{second, third}));
}

TEST(PublicApiTest, AddTrackRejectsEffectPayloadForNonEffectTracks) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    AddTrackCommand with_params;
    with_params.kind = TrackKind::Video;
    with_params.layer = 0;
    with_params.name = "Bad Video";
    with_params.params["brightness"] = 0.5F;
    auto rejected_params = session->edit().submit(with_params);
    EXPECT_FALSE(rejected_params.ok());
    EXPECT_EQ(rejected_params.status().code(), base::ErrorCode::kInvalidArgument);

    AddTrackCommand with_range;
    with_range.kind = TrackKind::Video;
    with_range.layer = 0;
    with_range.name = "Bad Range";
    with_range.active_range = FrameRange{0, 4};
    auto rejected_range = session->edit().submit(with_range);
    EXPECT_FALSE(rejected_range.ok());
    EXPECT_EQ(rejected_range.status().code(), base::ErrorCode::kInvalidArgument);

    AddTrackCommand audio_with_params;
    audio_with_params.kind = TrackKind::Audio;
    audio_with_params.layer = 0;
    audio_with_params.name = "Bad Audio";
    audio_with_params.params["amount"] = 1.0F;
    auto rejected_audio = session->edit().submit(audio_with_params);
    EXPECT_FALSE(rejected_audio.ok());
    EXPECT_EQ(rejected_audio.status().code(), base::ErrorCode::kInvalidArgument);

    auto valid = session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"});
    ASSERT_TRUE(valid.ok()) << valid.status().message();
}

TEST(PublicApiTest, SnapPointsIncludeTrackEffectActiveRanges) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 0;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    const TrackId grade = grade_result.value().affected[0];
    AddTrackEffectCommand add_invert;
    add_invert.track = grade;
    add_invert.type = EffectType::Invert;
    add_invert.active_range = FrameRange{4, 3};
    auto added = session->edit().submit(add_invert);
    ASSERT_TRUE(added.ok()) << added.status().message();

    auto points = session->timeline().snap_points(FrameRange{0, 20});
    ASSERT_TRUE(points.ok()) << points.status().message();
    EXPECT_NE(std::find(points.value().begin(), points.value().end(), 4),
              points.value().end());
    EXPECT_NE(std::find(points.value().begin(), points.value().end(), 7),
              points.value().end());
}

TEST(PublicApiTest, AutoLinkedInsertUndoRedoRestoresChildAudioTrackAndClip) {
    TempDir directory;
    const auto wav_path = directory.path() / "audio.wav";
    write_test_wav(wav_path, 48000, 2, 4800);
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const MediaId media_id = import_dummy_media(*session, wav_path);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    InsertClipCommand insert;
    insert.track = v1;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 10};
    insert.source_range = FrameRange{0, 10};
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    ASSERT_EQ(inserted.value().affected.size(), 3U);
    const ClipId video_clip = inserted.value().affected[0];
    const TrackId audio_track = inserted.value().affected[1];
    const ClipId audio_clip = inserted.value().affected[2];

    ASSERT_TRUE(session->edit().undo().ok());
    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 1U);
    EXPECT_EQ(snapshot.value().tracks[0].id, v1);
    EXPECT_TRUE(snapshot.value().tracks[0].clips.empty());

    ASSERT_TRUE(session->edit().redo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    bool restored_video = false;
    bool restored_audio = false;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.id == v1) {
            restored_video = true;
            ASSERT_EQ(track.clips.size(), 1U);
            EXPECT_EQ(track.clips[0].id, video_clip);
        } else if (track.id == audio_track) {
            restored_audio = true;
            EXPECT_EQ(track.parent_id, std::optional<TrackId>{v1});
            EXPECT_EQ(track.link_state, TrackLinkState::Linked);
            EXPECT_EQ(track.linked_track_id, std::optional<TrackId>{v1});
            ASSERT_EQ(track.clips.size(), 1U);
            EXPECT_EQ(track.clips[0].id, audio_clip);
        }
    }
    EXPECT_TRUE(restored_video);
    EXPECT_TRUE(restored_audio);
}

TEST(PublicApiTest, LayoutExpandableReflectsVisibleChildrenOnly) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    auto child_result =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "A1", v1});
    ASSERT_TRUE(child_result.ok()) << child_result.status().message();
    const TrackId child = child_result.value().affected[0];
    ASSERT_TRUE(session->edit().submit(SetTrackEnabledCommand{child, false}).ok());

    auto layout = session->timeline().layout();
    ASSERT_TRUE(layout.ok()) << layout.status().message();
    ASSERT_EQ(layout.value().rows.size(), 1U);
    EXPECT_EQ(layout.value().rows[0].track_id, v1);
    EXPECT_FALSE(layout.value().rows[0].expandable);

    LayoutQuery query;
    query.include_hidden_tracks = true;
    auto all_layout = session->timeline().layout(query);
    ASSERT_TRUE(all_layout.ok()) << all_layout.status().message();
    ASSERT_EQ(all_layout.value().rows.size(), 2U);
    EXPECT_TRUE(all_layout.value().rows[0].expandable);
}

TEST(PublicApiTest, CopiesClipWithNewIdsEffectsTransitionsAndLinkedAudio) {
    LinkedClipSession sample;
    build_linked_clips(sample, FrameRange{0, 10});
    auto& session = sample.session;
    const TrackId v2 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V2"}).value().affected[0];

    AddEffectCommand video_effect;
    video_effect.clip = sample.video_clip;
    video_effect.type = EffectType::Brightness;
    video_effect.params["brightness"] = 0.4F;
    video_effect.active_range = FrameRange{2, 4};
    auto video_effect_result = session->edit().submit(video_effect);
    ASSERT_TRUE(video_effect_result.ok()) << video_effect_result.status().message();
    const EffectId video_effect_id = video_effect_result.value().affected[0];
    SetEffectKeyframeCommand video_keys;
    video_keys.clip = sample.video_clip;
    video_keys.effect = video_effect_id;
    video_keys.param = "brightness";
    video_keys.keyframes = {{2, 0.2F, InterpType::Linear}, {5, 0.8F, InterpType::Linear}};
    ASSERT_TRUE(session->edit().submit(video_keys).ok());
    AddTransitionCommand video_transition;
    video_transition.clip = sample.video_clip;
    video_transition.duration = 3;
    auto video_transition_result = session->edit().submit(video_transition);
    ASSERT_TRUE(video_transition_result.ok());
    const TransitionId video_transition_id = video_transition_result.value().affected[0];

    AddEffectCommand audio_effect;
    audio_effect.clip = sample.audio_clip;
    audio_effect.type = EffectType::Invert;
    audio_effect.active_range = FrameRange{1, 5};
    auto audio_effect_result = session->edit().submit(audio_effect);
    ASSERT_TRUE(audio_effect_result.ok()) << audio_effect_result.status().message();
    const EffectId audio_effect_id = audio_effect_result.value().affected[0];
    SetEffectKeyframeCommand audio_keys;
    audio_keys.clip = sample.audio_clip;
    audio_keys.effect = audio_effect_id;
    audio_keys.param = "amount";
    audio_keys.keyframes = {{1, 0.2F, InterpType::Linear}, {4, 0.9F, InterpType::Linear}};
    ASSERT_TRUE(session->edit().submit(audio_keys).ok());
    AddTransitionCommand audio_transition;
    audio_transition.clip = sample.audio_clip;
    audio_transition.duration = 2;
    auto audio_transition_result = session->edit().submit(audio_transition);
    ASSERT_TRUE(audio_transition_result.ok());
    const TransitionId audio_transition_id = audio_transition_result.value().affected[0];

    auto copied = session->edit().submit(CopyClipCommand{sample.video_clip});
    ASSERT_TRUE(copied.ok()) << copied.status().message();
    ASSERT_EQ(copied.value().affected.size(), 6U);
    const ClipId video_copy = copied.value().affected[0];
    const ClipId audio_copy = copied.value().affected[1];
    const EffectId video_effect_copy = copied.value().affected[2];
    const TransitionId video_transition_copy = copied.value().affected[3];
    const EffectId audio_effect_copy = copied.value().affected[4];
    const TransitionId audio_transition_copy = copied.value().affected[5];
    EXPECT_NE(video_copy, sample.video_clip);
    EXPECT_NE(audio_copy, sample.audio_clip);
    EXPECT_NE(video_effect_copy, video_effect_id);
    EXPECT_NE(video_transition_copy, video_transition_id);
    EXPECT_NE(audio_effect_copy, audio_effect_id);
    EXPECT_NE(audio_transition_copy, audio_transition_id);

    auto copied_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(copied_snapshot.ok());
    const ClipSnapshot* video_copy_snapshot =
        find_clip_snapshot(copied_snapshot.value(), video_copy);
    ASSERT_NE(video_copy_snapshot, nullptr);
    EXPECT_EQ(video_copy_snapshot->track_id, sample.v1);
    EXPECT_EQ(video_copy_snapshot->name, "Clip");
    EXPECT_EQ(video_copy_snapshot->timeline_range, (FrameRange{10, 10}));
    EXPECT_EQ(video_copy_snapshot->source_range, (FrameRange{0, 10}));
    EXPECT_EQ(video_copy_snapshot->speed, (Rational{1, 1}));
    ASSERT_EQ(video_copy_snapshot->effects.size(), 1U);
    EXPECT_EQ(video_copy_snapshot->effects[0].id, video_effect_copy);
    EXPECT_EQ(video_copy_snapshot->effects[0].type, EffectType::Brightness);
    EXPECT_EQ(video_copy_snapshot->effects[0].active_range, (FrameRange{12, 4}));
    ASSERT_EQ(video_copy_snapshot->effects[0].params.tracks.count("brightness"), 1U);
    const auto& copied_video_keys =
        video_copy_snapshot->effects[0].params.tracks.at("brightness");
    ASSERT_EQ(copied_video_keys.size(), 2U);
    EXPECT_EQ(copied_video_keys[0].frame, 12);
    EXPECT_EQ(copied_video_keys[1].frame, 15);
    ASSERT_EQ(video_copy_snapshot->transitions.size(), 1U);
    EXPECT_EQ(video_copy_snapshot->transitions[0].id, video_transition_copy);
    EXPECT_EQ(video_copy_snapshot->transitions[0].duration, 3);

    const ClipSnapshot* source_video_snapshot =
        find_clip_snapshot(copied_snapshot.value(), sample.video_clip);
    ASSERT_NE(source_video_snapshot, nullptr);
    ASSERT_EQ(source_video_snapshot->effects.size(), 1U);
    EXPECT_EQ(source_video_snapshot->effects[0].active_range, (FrameRange{2, 4}));
    const auto& source_video_keys =
        source_video_snapshot->effects[0].params.tracks.at("brightness");
    ASSERT_EQ(source_video_keys.size(), 2U);
    EXPECT_EQ(source_video_keys[0].frame, 2);
    EXPECT_EQ(source_video_keys[1].frame, 5);

    const ClipSnapshot* audio_copy_snapshot =
        find_clip_snapshot(copied_snapshot.value(), audio_copy);
    ASSERT_NE(audio_copy_snapshot, nullptr);
    EXPECT_EQ(audio_copy_snapshot->track_id, sample.audio_track);
    EXPECT_EQ(audio_copy_snapshot->name, "Clip");
    EXPECT_EQ(audio_copy_snapshot->timeline_range, (FrameRange{10, 10}));
    EXPECT_EQ(audio_copy_snapshot->source_range, (FrameRange{0, 10}));
    EXPECT_EQ(audio_copy_snapshot->speed, (Rational{1, 1}));
    ASSERT_EQ(audio_copy_snapshot->effects.size(), 1U);
    EXPECT_EQ(audio_copy_snapshot->effects[0].id, audio_effect_copy);
    EXPECT_EQ(audio_copy_snapshot->effects[0].type, EffectType::Invert);
    EXPECT_EQ(audio_copy_snapshot->effects[0].active_range, (FrameRange{11, 5}));
    ASSERT_EQ(audio_copy_snapshot->effects[0].params.tracks.count("amount"), 1U);
    const auto& copied_audio_keys =
        audio_copy_snapshot->effects[0].params.tracks.at("amount");
    ASSERT_EQ(copied_audio_keys.size(), 2U);
    EXPECT_EQ(copied_audio_keys[0].frame, 11);
    EXPECT_EQ(copied_audio_keys[1].frame, 14);
    ASSERT_EQ(audio_copy_snapshot->transitions.size(), 1U);
    EXPECT_EQ(audio_copy_snapshot->transitions[0].id, audio_transition_copy);
    EXPECT_EQ(audio_copy_snapshot->transitions[0].duration, 2);

    const TimelineVersion before_conflict = session->state().timeline_version;
    auto conflict = session->edit().submit(CopyClipCommand{sample.video_clip, sample.v1, 5});
    EXPECT_FALSE(conflict.ok());
    EXPECT_EQ(conflict.status().code(), base::ErrorCode::kInvalidArgument);
    auto wrong_kind =
        session->edit().submit(CopyClipCommand{sample.video_clip, sample.audio_track, 40});
    EXPECT_FALSE(wrong_kind.ok());
    EXPECT_EQ(wrong_kind.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_EQ(session->state().timeline_version, before_conflict);

    CopyClipCommand to_v2{sample.video_clip, v2, 40};
    auto copied_v2 = session->edit().submit(to_v2);
    ASSERT_TRUE(copied_v2.ok()) << copied_v2.status().message();
    ASSERT_EQ(copied_v2.value().affected.size(), 7U);
    const ClipId video_copy_v2 = copied_v2.value().affected[0];
    const TrackId audio_track_v2 = copied_v2.value().affected[1];
    const ClipId audio_copy_v2 = copied_v2.value().affected[2];
    EXPECT_NE(audio_track_v2, sample.audio_track);
    EXPECT_NE(copied_v2.value().affected[3], video_effect_id);
    EXPECT_NE(copied_v2.value().affected[4], video_transition_id);
    EXPECT_NE(copied_v2.value().affected[5], audio_effect_id);
    EXPECT_NE(copied_v2.value().affected[6], audio_transition_id);
    auto v2_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(v2_snapshot.ok());
    const TrackSnapshot* v2_track = find_track_snapshot(v2_snapshot.value(), v2);
    ASSERT_NE(v2_track, nullptr);
    const TrackSnapshot* v2_audio_track =
        find_track_snapshot(v2_snapshot.value(), audio_track_v2);
    ASSERT_NE(v2_audio_track, nullptr);
    EXPECT_EQ(v2_audio_track->kind, TrackKind::Audio);
    EXPECT_EQ(v2_audio_track->parent_id, std::optional<TrackId>{v2});
    EXPECT_EQ(v2_audio_track->link_state, TrackLinkState::Linked);
    EXPECT_EQ(v2_audio_track->linked_track_id, std::optional<TrackId>{v2});
    const ClipSnapshot* video_copy_v2_snapshot =
        find_clip_snapshot(v2_snapshot.value(), video_copy_v2);
    ASSERT_NE(video_copy_v2_snapshot, nullptr);
    EXPECT_EQ(video_copy_v2_snapshot->track_id, v2);
    EXPECT_EQ(video_copy_v2_snapshot->timeline_range, (FrameRange{40, 10}));
    ASSERT_EQ(video_copy_v2_snapshot->effects.size(), 1U);
    EXPECT_EQ(video_copy_v2_snapshot->effects[0].active_range, (FrameRange{42, 4}));
    const ClipSnapshot* audio_copy_v2_snapshot =
        find_clip_snapshot(v2_snapshot.value(), audio_copy_v2);
    ASSERT_NE(audio_copy_v2_snapshot, nullptr);
    EXPECT_EQ(audio_copy_v2_snapshot->track_id, audio_track_v2);
    EXPECT_EQ(audio_copy_v2_snapshot->timeline_range, (FrameRange{40, 10}));
    ASSERT_EQ(audio_copy_v2_snapshot->effects.size(), 1U);
    EXPECT_EQ(audio_copy_v2_snapshot->effects[0].active_range, (FrameRange{41, 5}));

    ASSERT_TRUE(session->edit().undo().ok());
    auto undone = session->timeline().snapshot();
    ASSERT_TRUE(undone.ok());
    EXPECT_EQ(find_clip_snapshot(undone.value(), video_copy_v2), nullptr);
    EXPECT_EQ(find_clip_snapshot(undone.value(), audio_copy_v2), nullptr);
    EXPECT_EQ(find_track_snapshot(undone.value(), audio_track_v2), nullptr);
    EXPECT_NE(find_track_snapshot(undone.value(), v2), nullptr);
    ASSERT_TRUE(session->edit().redo().ok());
    auto redone = session->timeline().snapshot();
    ASSERT_TRUE(redone.ok());
    EXPECT_NE(find_clip_snapshot(redone.value(), video_copy_v2), nullptr);
    EXPECT_NE(find_clip_snapshot(redone.value(), audio_copy_v2), nullptr);
    const TrackSnapshot* redone_audio_track =
        find_track_snapshot(redone.value(), audio_track_v2);
    ASSERT_NE(redone_audio_track, nullptr);
    EXPECT_EQ(redone_audio_track->parent_id, std::optional<TrackId>{v2});
    EXPECT_EQ(redone_audio_track->link_state, TrackLinkState::Linked);
    EXPECT_EQ(redone_audio_track->linked_track_id, std::optional<TrackId>{v2});

    CopyClipCommand flags_command{sample.video_clip, v2, 60, false, false, false};
    auto flags_copied = session->edit().submit(flags_command);
    ASSERT_TRUE(flags_copied.ok()) << flags_copied.status().message();
    ASSERT_EQ(flags_copied.value().affected.size(), 1U);
    const ClipId plain_video_copy = flags_copied.value().affected[0];
    auto flags_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(flags_snapshot.ok());
    const ClipSnapshot* plain_snapshot =
        find_clip_snapshot(flags_snapshot.value(), plain_video_copy);
    ASSERT_NE(plain_snapshot, nullptr);
    EXPECT_TRUE(plain_snapshot->effects.empty());
    EXPECT_TRUE(plain_snapshot->transitions.empty());
    const TrackSnapshot* v2_audio_after_flags =
        find_track_snapshot(flags_snapshot.value(), audio_track_v2);
    ASSERT_NE(v2_audio_after_flags, nullptr);
    EXPECT_EQ(v2_audio_after_flags->clips.size(), 1U);

    CopyClipCommand partial_command{sample.video_clip, v2, 80, false, true, false};
    auto partial_copied = session->edit().submit(partial_command);
    ASSERT_TRUE(partial_copied.ok()) << partial_copied.status().message();
    ASSERT_EQ(partial_copied.value().affected.size(), 2U);
    const ClipId partial_copy = partial_copied.value().affected[0];
    auto partial_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(partial_snapshot.ok());
    const ClipSnapshot* partial_clip =
        find_clip_snapshot(partial_snapshot.value(), partial_copy);
    ASSERT_NE(partial_clip, nullptr);
    EXPECT_TRUE(partial_clip->effects.empty());
    ASSERT_EQ(partial_clip->transitions.size(), 1U);
    EXPECT_EQ(partial_clip->transitions[0].id, partial_copied.value().affected[1]);
    EXPECT_EQ(partial_clip->transitions[0].duration, 3);
    const TrackSnapshot* v2_audio_after_partial =
        find_track_snapshot(partial_snapshot.value(), audio_track_v2);
    ASSERT_NE(v2_audio_after_partial, nullptr);
    EXPECT_EQ(v2_audio_after_partial->clips.size(), 1U);

    CopyClipCommand linked_plain_command{sample.video_clip, v2, 100, false, false, true};
    auto linked_plain_copied = session->edit().submit(linked_plain_command);
    ASSERT_TRUE(linked_plain_copied.ok()) << linked_plain_copied.status().message();
    ASSERT_EQ(linked_plain_copied.value().affected.size(), 2U);
    const ClipId linked_plain_video = linked_plain_copied.value().affected[0];
    const ClipId linked_plain_audio = linked_plain_copied.value().affected[1];
    auto linked_plain_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(linked_plain_snapshot.ok());
    const ClipSnapshot* linked_plain_video_clip =
        find_clip_snapshot(linked_plain_snapshot.value(), linked_plain_video);
    ASSERT_NE(linked_plain_video_clip, nullptr);
    EXPECT_EQ(linked_plain_video_clip->track_id, v2);
    EXPECT_EQ(linked_plain_video_clip->timeline_range, (FrameRange{100, 10}));
    EXPECT_TRUE(linked_plain_video_clip->effects.empty());
    EXPECT_TRUE(linked_plain_video_clip->transitions.empty());
    const ClipSnapshot* linked_plain_audio_clip =
        find_clip_snapshot(linked_plain_snapshot.value(), linked_plain_audio);
    ASSERT_NE(linked_plain_audio_clip, nullptr);
    EXPECT_EQ(linked_plain_audio_clip->track_id, audio_track_v2);
    EXPECT_EQ(linked_plain_audio_clip->timeline_range, (FrameRange{100, 10}));
    EXPECT_TRUE(linked_plain_audio_clip->effects.empty());
    EXPECT_TRUE(linked_plain_audio_clip->transitions.empty());
}

TEST(PublicApiTest, SplitsAndMovesClipWithLinkedAudioAtomically) {
    LinkedClipSession sample;
    build_linked_clips(sample, FrameRange{0, 10});
    auto& session = sample.session;

    InsertClipCommand extra_audio;
    extra_audio.track = sample.audio_track;
    extra_audio.media = sample.media;
    extra_audio.timeline_range = FrameRange{20, 5};
    extra_audio.source_range = FrameRange{0, 5};
    extra_audio.link_audio = false;
    auto extra = session->edit().submit(extra_audio);
    ASSERT_TRUE(extra.ok()) << extra.status().message();
    const ClipId extra_audio_clip = extra.value().affected[0];

    const TimelineVersion before_conflict = session->state().timeline_version;
    auto audio_conflict = session->edit().submit(MoveClipCommand{sample.video_clip, 20});
    EXPECT_FALSE(audio_conflict.ok());
    EXPECT_EQ(audio_conflict.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_EQ(session->state().timeline_version, before_conflict);
    auto unchanged = session->timeline().snapshot();
    ASSERT_TRUE(unchanged.ok());
    const ClipSnapshot* video_unchanged =
        find_clip_snapshot(unchanged.value(), sample.video_clip);
    ASSERT_NE(video_unchanged, nullptr);
    EXPECT_EQ(video_unchanged->timeline_range, (FrameRange{0, 10}));
    const ClipSnapshot* audio_unchanged =
        find_clip_snapshot(unchanged.value(), sample.audio_clip);
    ASSERT_NE(audio_unchanged, nullptr);
    EXPECT_EQ(audio_unchanged->timeline_range, (FrameRange{0, 10}));
    const ClipSnapshot* extra_unchanged =
        find_clip_snapshot(unchanged.value(), extra_audio_clip);
    ASSERT_NE(extra_unchanged, nullptr);
    EXPECT_EQ(extra_unchanged->timeline_range, (FrameRange{20, 5}));

    auto split = session->edit().submit(SplitClipCommand{sample.video_clip, 4});
    ASSERT_TRUE(split.ok()) << split.status().message();
    ASSERT_EQ(split.value().affected.size(), 4U);
    EXPECT_EQ(split.value().affected[0], sample.video_clip);
    const ClipId video_right = split.value().affected[1];
    EXPECT_EQ(split.value().affected[2], sample.audio_clip);
    const ClipId audio_right = split.value().affected[3];
    EXPECT_FALSE(video_right.is_nil());
    EXPECT_FALSE(audio_right.is_nil());
    auto split_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(split_snapshot.ok());
    const ClipSnapshot* video_left =
        find_clip_snapshot(split_snapshot.value(), sample.video_clip);
    const ClipSnapshot* video_right_clip =
        find_clip_snapshot(split_snapshot.value(), video_right);
    ASSERT_NE(video_left, nullptr);
    ASSERT_NE(video_right_clip, nullptr);
    EXPECT_EQ(video_left->timeline_range, (FrameRange{0, 4}));
    EXPECT_EQ(video_right_clip->timeline_range, (FrameRange{4, 6}));
    const ClipSnapshot* audio_left =
        find_clip_snapshot(split_snapshot.value(), sample.audio_clip);
    const ClipSnapshot* audio_right_clip =
        find_clip_snapshot(split_snapshot.value(), audio_right);
    ASSERT_NE(audio_left, nullptr);
    ASSERT_NE(audio_right_clip, nullptr);
    EXPECT_EQ(audio_left->timeline_range, (FrameRange{0, 4}));
    EXPECT_EQ(audio_right_clip->timeline_range, (FrameRange{4, 6}));

    ASSERT_TRUE(session->edit().undo().ok());
    auto undone = session->timeline().snapshot();
    ASSERT_TRUE(undone.ok());
    EXPECT_EQ(find_clip_snapshot(undone.value(), video_right), nullptr);
    EXPECT_EQ(find_clip_snapshot(undone.value(), audio_right), nullptr);
    ASSERT_NE(find_clip_snapshot(undone.value(), sample.video_clip), nullptr);
    ASSERT_NE(find_clip_snapshot(undone.value(), sample.audio_clip), nullptr);
    ASSERT_TRUE(session->edit().redo().ok());
    auto redone = session->timeline().snapshot();
    ASSERT_TRUE(redone.ok());
    const ClipSnapshot* redone_video_right =
        find_clip_snapshot(redone.value(), video_right);
    const ClipSnapshot* redone_audio_right =
        find_clip_snapshot(redone.value(), audio_right);
    ASSERT_NE(redone_video_right, nullptr);
    ASSERT_NE(redone_audio_right, nullptr);
    EXPECT_EQ(redone_video_right->timeline_range, (FrameRange{4, 6}));
    EXPECT_EQ(redone_audio_right->timeline_range, (FrameRange{4, 6}));

    auto moved = session->edit().submit(MoveClipCommand{video_right, 30});
    ASSERT_TRUE(moved.ok()) << moved.status().message();
    ASSERT_EQ(moved.value().affected.size(), 2U);
    EXPECT_EQ(moved.value().affected[0], video_right);
    EXPECT_EQ(moved.value().affected[1], audio_right);
    auto moved_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(moved_snapshot.ok());
    const ClipSnapshot* moved_video =
        find_clip_snapshot(moved_snapshot.value(), video_right);
    const ClipSnapshot* moved_audio =
        find_clip_snapshot(moved_snapshot.value(), audio_right);
    ASSERT_NE(moved_video, nullptr);
    ASSERT_NE(moved_audio, nullptr);
    EXPECT_EQ(moved_video->timeline_range, (FrameRange{30, 6}));
    EXPECT_EQ(moved_audio->timeline_range, (FrameRange{30, 6}));
    ASSERT_TRUE(session->edit().undo().ok());
    auto unmoved = session->timeline().snapshot();
    ASSERT_TRUE(unmoved.ok());
    const ClipSnapshot* unmoved_video =
        find_clip_snapshot(unmoved.value(), video_right);
    const ClipSnapshot* unmoved_audio =
        find_clip_snapshot(unmoved.value(), audio_right);
    ASSERT_NE(unmoved_video, nullptr);
    ASSERT_NE(unmoved_audio, nullptr);
    EXPECT_EQ(unmoved_video->timeline_range, (FrameRange{4, 6}));
    EXPECT_EQ(unmoved_audio->timeline_range, (FrameRange{4, 6}));

    ASSERT_TRUE(session->edit().undo().ok());
    auto audio_split = session->edit().submit(SplitClipCommand{sample.audio_clip, 3});
    ASSERT_TRUE(audio_split.ok()) << audio_split.status().message();
    ASSERT_EQ(audio_split.value().affected.size(), 2U);
    EXPECT_EQ(audio_split.value().affected[0], sample.audio_clip);
    auto audio_split_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(audio_split_snapshot.ok());
    const TrackSnapshot* video_track_snapshot =
        find_track_snapshot(audio_split_snapshot.value(), sample.v1);
    ASSERT_NE(video_track_snapshot, nullptr);
    ASSERT_EQ(video_track_snapshot->clips.size(), 1U);
    EXPECT_EQ(video_track_snapshot->clips[0].id, sample.video_clip);
    ASSERT_TRUE(session->edit().undo().ok());
    auto audio_move = session->edit().submit(MoveClipCommand{sample.audio_clip, 40});
    ASSERT_TRUE(audio_move.ok()) << audio_move.status().message();
    ASSERT_EQ(audio_move.value().affected.size(), 1U);
    EXPECT_EQ(audio_move.value().affected[0], sample.audio_clip);
    auto audio_move_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(audio_move_snapshot.ok());
    const ClipSnapshot* video_after_audio_move =
        find_clip_snapshot(audio_move_snapshot.value(), sample.video_clip);
    ASSERT_NE(video_after_audio_move, nullptr);
    EXPECT_EQ(video_after_audio_move->timeline_range, (FrameRange{0, 10}));
    const ClipSnapshot* moved_audio_only =
        find_clip_snapshot(audio_move_snapshot.value(), sample.audio_clip);
    ASSERT_NE(moved_audio_only, nullptr);
    EXPECT_EQ(moved_audio_only->timeline_range, (FrameRange{40, 10}));
}

TEST(PublicApiTest, TreeMutationAffectedIncludesDescendants) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId v1 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 0, "V1"}).value().affected[0];
    const TrackId v2 =
        session->edit().submit(AddTrackCommand{TrackKind::Video, 1, "V2"}).value().affected[0];
    auto audio_child_result =
        session->edit().submit(AddTrackCommand{TrackKind::Audio, 0, "A1", v1});
    ASSERT_TRUE(audio_child_result.ok()) << audio_child_result.status().message();
    const TrackId audio_child = audio_child_result.value().affected[0];
    AddTrackCommand grade_command;
    grade_command.kind = TrackKind::Effect;
    grade_command.layer = 1;
    grade_command.name = "Grade";
    grade_command.parent = v1;
    grade_command.effect_type = EffectType::Brightness;
    auto grade_result = session->edit().submit(grade_command);
    ASSERT_TRUE(grade_result.ok()) << grade_result.status().message();
    const TrackId grade = grade_result.value().affected[0];
    const EffectId grade_effect = grade_result.value().affected[1];
    session->events().poll_events();

    auto last_event_affected = [&session](EventKind kind) {
        std::vector<UUID128> affected;
        for (const Event& event : session->events().poll_events()) {
            if (event.kind == kind) {
                affected = event.affected;
            }
        }
        return affected;
    };
    const std::vector<TrackId> subtree{v1, audio_child, grade};
    auto expect_subtree = [&subtree](const std::vector<UUID128>& ids) {
        for (const TrackId& id : subtree) {
            EXPECT_TRUE(contains_id(ids, id));
        }
    };
    auto expect_propagated = [&](const EditCommand& command) {
        auto result = session->edit().submit(command);
        ASSERT_TRUE(result.ok()) << result.status().message();
        expect_subtree(result.value().affected);
        expect_subtree(last_event_affected(EventKind::TimelineChanged));
    };

    expect_propagated(SetTrackEnabledCommand{v1, false});
    expect_propagated(SetTrackMutedCommand{v1, true});
    expect_propagated(SetTrackSoloCommand{v1, true});
    expect_propagated(SetTrackLockedCommand{v1, true});
    expect_propagated(RenameTrackCommand{v1, "Renamed"});

    ASSERT_TRUE(session->edit().begin_preview("Tree").ok());
    auto preview = session->edit().update_preview(SetTrackEnabledCommand{v1, true});
    ASSERT_TRUE(preview.ok()) << preview.status().message();
    expect_subtree(preview.value().affected);
    expect_subtree(last_event_affected(EventKind::PreviewTimelineChanged));
    ASSERT_TRUE(session->edit().cancel_preview().ok());
    session->events().poll_events();

    auto moved = session->edit().submit(MoveTrackCommand{v1, 0});
    ASSERT_TRUE(moved.ok()) << moved.status().message();
    expect_subtree(moved.value().affected);
    expect_subtree(last_event_affected(EventKind::TimelineChanged));
    auto moved_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(moved_snapshot.ok());
    const TrackSnapshot* moved_audio =
        find_track_snapshot(moved_snapshot.value(), audio_child);
    const TrackSnapshot* moved_grade = find_track_snapshot(moved_snapshot.value(), grade);
    ASSERT_NE(moved_audio, nullptr);
    ASSERT_NE(moved_grade, nullptr);
    EXPECT_EQ(moved_audio->layer, 0);
    EXPECT_EQ(moved_audio->parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(moved_grade->layer, 1);
    EXPECT_EQ(moved_grade->parent_id, std::optional<TrackId>{v1});
    ASSERT_TRUE(session->edit().undo().ok());
    session->events().poll_events();

    auto detached = session->edit().submit(DetachAudioTrackCommand{audio_child});
    ASSERT_TRUE(detached.ok()) << detached.status().message();
    EXPECT_TRUE(contains_id(detached.value().affected, audio_child));
    EXPECT_TRUE(contains_id(last_event_affected(EventKind::TimelineChanged), audio_child));
    auto detached_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(detached_snapshot.ok());
    const TrackSnapshot* detached_track =
        find_track_snapshot(detached_snapshot.value(), audio_child);
    ASSERT_NE(detached_track, nullptr);
    EXPECT_EQ(detached_track->link_state, TrackLinkState::Detached);
    EXPECT_EQ(detached_track->linked_track_id, std::optional<TrackId>{v1});
    ASSERT_TRUE(session->edit().undo().ok());
    session->events().poll_events();
    auto restored_detach = session->timeline().snapshot();
    ASSERT_TRUE(restored_detach.ok());
    const TrackSnapshot* restored_audio =
        find_track_snapshot(restored_detach.value(), audio_child);
    ASSERT_NE(restored_audio, nullptr);
    EXPECT_EQ(restored_audio->parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(restored_audio->link_state, TrackLinkState::Linked);
    EXPECT_EQ(restored_audio->linked_track_id, std::optional<TrackId>{v1});

    auto attached = session->edit().submit(AttachAudioTrackCommand{audio_child, v2});
    ASSERT_TRUE(attached.ok()) << attached.status().message();
    EXPECT_TRUE(contains_id(attached.value().affected, audio_child));
    EXPECT_TRUE(contains_id(last_event_affected(EventKind::TimelineChanged), audio_child));
    auto attached_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(attached_snapshot.ok());
    const TrackSnapshot* attached_track =
        find_track_snapshot(attached_snapshot.value(), audio_child);
    ASSERT_NE(attached_track, nullptr);
    EXPECT_EQ(attached_track->parent_id, std::optional<TrackId>{v2});
    EXPECT_EQ(attached_track->link_state, TrackLinkState::Linked);
    EXPECT_EQ(attached_track->linked_track_id, std::optional<TrackId>{v2});
    ASSERT_TRUE(session->edit().undo().ok());
    session->events().poll_events();

    auto renamed_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(renamed_snapshot.ok());
    const TrackSnapshot* renamed_track =
        find_track_snapshot(renamed_snapshot.value(), v1);
    ASSERT_NE(renamed_track, nullptr);
    EXPECT_EQ(renamed_track->name, "Renamed");
    ASSERT_TRUE(session->edit().undo().ok());
    session->events().poll_events();
    auto unrenamed = session->timeline().snapshot();
    ASSERT_TRUE(unrenamed.ok());
    const TrackSnapshot* unrenamed_track =
        find_track_snapshot(unrenamed.value(), v1);
    ASSERT_NE(unrenamed_track, nullptr);
    EXPECT_EQ(unrenamed_track->name, "V1");
    ASSERT_TRUE(session->edit().redo().ok());
    session->events().poll_events();

    auto removed = session->edit().submit(RemoveTrackCommand{v1});
    ASSERT_TRUE(removed.ok()) << removed.status().message();
    expect_subtree(removed.value().affected);
    expect_subtree(last_event_affected(EventKind::TimelineChanged));
    auto removed_snapshot = session->timeline().snapshot();
    ASSERT_TRUE(removed_snapshot.ok());
    EXPECT_EQ(find_track_snapshot(removed_snapshot.value(), v1), nullptr);
    EXPECT_EQ(find_track_snapshot(removed_snapshot.value(), audio_child), nullptr);
    EXPECT_EQ(find_track_snapshot(removed_snapshot.value(), grade), nullptr);
    EXPECT_NE(find_track_snapshot(removed_snapshot.value(), v2), nullptr);
    ASSERT_TRUE(session->edit().undo().ok());
    session->events().poll_events();
    auto restored_remove = session->timeline().snapshot();
    ASSERT_TRUE(restored_remove.ok());
    ASSERT_NE(find_track_snapshot(restored_remove.value(), v1), nullptr);
    const TrackSnapshot* restored_audio_after_remove =
        find_track_snapshot(restored_remove.value(), audio_child);
    ASSERT_NE(restored_audio_after_remove, nullptr);
    EXPECT_EQ(restored_audio_after_remove->parent_id, std::optional<TrackId>{v1});
    EXPECT_EQ(restored_audio_after_remove->link_state, TrackLinkState::Linked);
    EXPECT_EQ(restored_audio_after_remove->linked_track_id,
              std::optional<TrackId>{v1});
    const TrackSnapshot* restored_grade =
        find_track_snapshot(restored_remove.value(), grade);
    ASSERT_NE(restored_grade, nullptr);
    EXPECT_EQ(restored_grade->parent_id, std::optional<TrackId>{v1});
    ASSERT_EQ(restored_grade->effects.size(), 1U);
    EXPECT_EQ(restored_grade->effects[0].id, grade_effect);
    ASSERT_TRUE(session->edit().redo().ok());
    session->events().poll_events();
    auto redo_removed = session->timeline().snapshot();
    ASSERT_TRUE(redo_removed.ok());
    EXPECT_EQ(find_track_snapshot(redo_removed.value(), v1), nullptr);
    EXPECT_EQ(find_track_snapshot(redo_removed.value(), audio_child), nullptr);
    EXPECT_EQ(find_track_snapshot(redo_removed.value(), grade), nullptr);
}

TEST(PublicApiTest, AudioInputKeepsPositionalAggregateFieldOrder) {
    const ClipId clip = generate_uuid_v7();
    const TrackId track = generate_uuid_v7();
    const TrackId parent = generate_uuid_v7();
    const AudioInput input{clip, track, 3, FrameRange{0, 10}, 48000, 0.5F,
                           std::optional<TrackId>{parent}};
    EXPECT_EQ(input.clip_id, clip);
    EXPECT_EQ(input.track_id, track);
    EXPECT_EQ(input.layer, 3);
    EXPECT_EQ(input.effective_range, (FrameRange{0, 10}));
    EXPECT_EQ(input.sample_rate, 48000);
    EXPECT_FLOAT_EQ(input.gain, 0.5F);
    ASSERT_TRUE(input.parent_track_id.has_value());
    EXPECT_EQ(*input.parent_track_id, parent);
}

}  // namespace
}  // namespace rookie::nle
