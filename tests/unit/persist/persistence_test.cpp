#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "persist/migration.h"
#include "persist/sqlite_api.h"
#include "persist/sqlite_store.h"
#include "persist/timeline_serializer.h"

namespace rookie::nle {
namespace {

class TempDir {
   public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_persist_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    const std::filesystem::path& path() const {
        return path_;
    }

   private:
    std::filesystem::path path_;
};

class ByteWriter {
   public:
    void u8(std::uint8_t value) {
        bytes_.push_back(value);
    }
    void u32(std::uint32_t value) {
        for (int index = 0; index < 4; ++index) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
        }
    }
    void u64(std::uint64_t value) {
        for (int index = 0; index < 8; ++index) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
        }
    }
    void i64(std::int64_t value) {
        u64(static_cast<std::uint64_t>(value));
    }
    void boolean(bool value) {
        u8(value ? 1U : 0U);
    }
    void string(const std::string& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    void raw(const std::vector<std::uint8_t>& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    [[nodiscard]] std::vector<std::uint8_t> finish() {
        return std::move(bytes_);
    }

   private:
    std::vector<std::uint8_t> bytes_{};
};

std::vector<std::uint8_t> make_timeline_bytes(std::uint32_t version,
                                              std::vector<std::uint8_t> payload) {
    ByteWriter file;
    file.u8('R');
    file.u8('N');
    file.u8('L');
    file.u8('E');
    file.u32(static_cast<std::uint32_t>(payload.size()));
    file.u32(version);
    file.raw(payload);
    return file.finish();
}

std::vector<std::uint8_t> make_legacy_v1_payload() {
    ByteWriter payload;
    const UUID128 timeline_id = generate_uuid_v7();
    payload.u64(timeline_id.hi);
    payload.u64(timeline_id.lo);
    payload.i64(30);
    payload.i64(1);
    payload.u64(9);
    payload.u32(1);
    const UUID128 track_id = generate_uuid_v7();
    payload.u64(track_id.hi);
    payload.u64(track_id.lo);
    payload.u32(static_cast<std::uint32_t>(TrackKind::Video));
    payload.i64(1);
    payload.boolean(true);
    payload.string("V1");
    payload.u32(0);
    return make_timeline_bytes(1, payload.finish());
}

std::vector<std::uint8_t> make_legacy_v2_payload() {
    ByteWriter payload;
    const UUID128 timeline_id = generate_uuid_v7();
    payload.u64(timeline_id.hi);
    payload.u64(timeline_id.lo);
    payload.string("legacy-project");
    payload.i64(30);
    payload.i64(1);
    payload.u32(1920);
    payload.u32(1080);
    payload.u32(48000);
    payload.u64(9);
    payload.u32(1);
    const UUID128 track_id = generate_uuid_v7();
    payload.u64(track_id.hi);
    payload.u64(track_id.lo);
    payload.u32(static_cast<std::uint32_t>(TrackKind::Video));
    payload.i64(1);
    payload.boolean(true);
    payload.boolean(false);
    payload.boolean(false);
    payload.boolean(false);
    payload.string("V1");
    payload.u32(1);
    const UUID128 clip_id = generate_uuid_v7();
    payload.u64(clip_id.hi);
    payload.u64(clip_id.lo);
    payload.string("legacy clip");
    payload.u8(0);
    const UUID128 media_id = generate_uuid_v7();
    payload.u64(media_id.hi);
    payload.u64(media_id.lo);
    payload.string("media/legacy.mov");
    payload.u64(1024);
    payload.i64(2048);
    payload.u64(0x55ULL);
    payload.u32(0);
    payload.u32(1920);
    payload.u32(1080);
    payload.u32(static_cast<std::uint32_t>(PixelFormat::RGBA8Unorm));
    payload.u32(48000);
    payload.boolean(false);
    payload.i64(30);
    payload.i64(1);
    payload.i64(0);
    payload.i64(60);
    payload.i64(0);
    payload.i64(60);
    payload.i64(1);
    payload.i64(1);
    payload.boolean(false);
    payload.boolean(false);
    payload.boolean(false);
    payload.u32(0);
    payload.u32(0);
    return make_timeline_bytes(2, payload.finish());
}

std::vector<std::uint8_t> make_legacy_v3_payload() {
    ByteWriter payload;
    const UUID128 timeline_id = generate_uuid_v7();
    payload.u64(timeline_id.hi);
    payload.u64(timeline_id.lo);
    payload.string("legacy-v3-project");
    payload.i64(30);
    payload.i64(1);
    payload.u32(1920);
    payload.u32(1080);
    payload.u32(48000);
    payload.u64(9);
    payload.u32(1);
    const UUID128 track_id = generate_uuid_v7();
    payload.u64(track_id.hi);
    payload.u64(track_id.lo);
    payload.u32(static_cast<std::uint32_t>(TrackKind::Video));
    payload.i64(1);
    payload.boolean(true);
    payload.boolean(false);
    payload.boolean(false);
    payload.boolean(false);
    payload.string("V1");
    payload.u8(0);
    payload.u32(static_cast<std::uint32_t>(TrackLinkState::None));
    payload.u8(0);
    payload.u32(0);
    payload.u32(1);
    const UUID128 clip_id = generate_uuid_v7();
    payload.u64(clip_id.hi);
    payload.u64(clip_id.lo);
    payload.string("legacy v3 clip");
    payload.u8(0);
    const UUID128 media_id = generate_uuid_v7();
    payload.u64(media_id.hi);
    payload.u64(media_id.lo);
    payload.string("media/legacy_v3.mov");
    payload.u64(1024);
    payload.i64(2048);
    payload.u64(0x55ULL);
    payload.u32(0);
    payload.u32(1920);
    payload.u32(1080);
    payload.u32(static_cast<std::uint32_t>(PixelFormat::RGBA8Unorm));
    payload.u32(48000);
    payload.boolean(false);
    payload.i64(30);
    payload.i64(1);
    payload.i64(0);
    payload.i64(60);
    payload.i64(0);
    payload.i64(60);
    payload.i64(1);
    payload.i64(1);
    payload.boolean(false);
    payload.boolean(false);
    payload.boolean(false);
    payload.u32(2);
    const UUID128 brightness_id = generate_uuid_v7();
    payload.u64(brightness_id.hi);
    payload.u64(brightness_id.lo);
    payload.u32(static_cast<std::uint32_t>(EffectType::Brightness));
    payload.i64(0);
    payload.i64(0);
    payload.u32(0);
    payload.u32(0);
    const UUID128 scale_id = generate_uuid_v7();
    payload.u64(scale_id.hi);
    payload.u64(scale_id.lo);
    payload.u32(static_cast<std::uint32_t>(EffectType::Scale));
    payload.i64(0);
    payload.i64(0);
    payload.u32(0);
    payload.u32(0);
    payload.u32(0);
    return make_timeline_bytes(3, payload.finish());
}

base::Result<std::int64_t> read_user_version(const std::filesystem::path& path) {
    constexpr int kSqliteRow = 100;
    constexpr int kOpenReadWrite = 0x00000002;
    constexpr int kOpenCreate = 0x00000004;
    constexpr int kOpenFullMutex = 0x00010000;
    auto api_result = sqlite_api();
    if (!api_result.ok()) {
        return api_result.status();
    }
    const SqliteApi* api = api_result.value();
    ::sqlite3* db = nullptr;
    const std::string path_string = path.string();
    if (api->open_v2(path_string.c_str(), &db, kOpenReadWrite | kOpenCreate | kOpenFullMutex,
                     nullptr) != 0 ||
        db == nullptr) {
        if (db != nullptr) {
            api->close(db);
        }
        return base::Status::error(base::ErrorCode::kIoError, "failed to open test database");
    }
    ::sqlite3_stmt* statement = nullptr;
    std::int64_t version = -1;
    if (api->prepare_v2(db, "PRAGMA user_version;", -1, &statement, nullptr) != 0 ||
        statement == nullptr) {
        if (statement != nullptr) {
            api->finalize(statement);
        }
        api->close(db);
        return base::Status::error(base::ErrorCode::kIoError,
                                   "failed to prepare user_version query");
    }
    if (api->step(statement) == kSqliteRow) {
        version = static_cast<std::int64_t>(api->column_int64(statement, 0));
    }
    api->finalize(statement);
    api->close(db);
    return version;
}

Timeline rich_timeline() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{24000, 1001};
    timeline.version = 12;

    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    video.layer = 1;
    video.name = "V1";

    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "media/clip.mov";
    media.file_size = 123456;
    media.mtime_ns = 987654321;
    media.hash_prefix = 0xABCDEFULL;
    media.stream_index = 2;
    media.resolution = {3840, 2160};
    media.pixel_format = PixelFormat::RGBA16Float;
    media.sample_rate = 48000;
    clip.source = media;
    clip.source_frame_rate = Rational{24000, 1001};
    clip.source_range = FrameRange{100, 240};
    clip.timeline_range = FrameRange{10, 200};
    clip.speed = Rational{3, 2};
    clip.flags.locked = true;

    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Brightness;
    effect.active_range = FrameRange{10, 100};
    effect.params.set("brightness", 0.25F);
    effect.params.set("label", std::string("hello"));
    effect.params.set("layer", std::int64_t{4});
    effect.params.set("enabled", true);
    KeyframeTrack track;
    track.keys.push_back(Keyframe{10, 0.0F, InterpType::Linear});
    track.keys.push_back(Keyframe{110, 1.0F, InterpType::Bezier});
    track.keys.push_back(Keyframe{200, 0.5F, InterpType::Step});
    effect.params.set_track("saturation", track);
    clip.effects.push_back(effect);

    Transition transition;
    transition.id = generate_uuid_v7();
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::Wipe;
    transition.duration = 12;
    transition.params.set("feather", 3.5F);
    clip.transitions.push_back(transition);
    video.clips.push_back(clip);
    timeline.tracks.push_back(video);

    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    audio.layer = 0;
    audio.name = "A1";
    audio.parent_id = video.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video.id;
    audio.locked = true;
    audio.enabled = false;
    Clip nested;
    nested.id = generate_uuid_v7();
    nested.source = NestedTimeline{generate_uuid_v7()};
    nested.source_frame_rate = Rational{30, 1};
    nested.source_range = FrameRange{0, 50};
    nested.timeline_range = FrameRange{0, 50};
    audio.clips.push_back(nested);
    timeline.tracks.push_back(audio);

    Track effect_track;
    effect_track.id = generate_uuid_v7();
    effect_track.kind = TrackKind::Effect;
    effect_track.layer = 2;
    effect_track.name = "F1";
    effect_track.parent_id = video.id;
    Effect track_effect;
    track_effect.id = generate_uuid_v7();
    track_effect.type = EffectType::Brightness;
    track_effect.active_range = FrameRange{0, 0};
    track_effect.params.set("brightness", 0.5F);
    effect_track.effects.push_back(track_effect);
    timeline.tracks.push_back(effect_track);

    Track algorithm_track;
    algorithm_track.id = generate_uuid_v7();
    algorithm_track.kind = TrackKind::Algorithm;
    algorithm_track.layer = 3;
    algorithm_track.name = "G1";
    algorithm_track.parent_id = video.id;
    Effect algorithm_effect;
    algorithm_effect.id = generate_uuid_v7();
    algorithm_effect.type = EffectType::ModelSegmentation;
    algorithm_track.effects.push_back(algorithm_effect);
    timeline.tracks.push_back(algorithm_track);
    return timeline;
}

TEST(TimelineSerializerTest, RoundTripsCompleteTimeline) {
    const Timeline original = rich_timeline();
    const auto bytes = serialize_timeline(original);
    ASSERT_TRUE(bytes.ok());
    auto decoded = deserialize_timeline(bytes.value());
    ASSERT_TRUE(decoded.ok());
    EXPECT_EQ(decoded.value(), original);
    const auto again = serialize_timeline(decoded.value());
    ASSERT_TRUE(again.ok());
    EXPECT_EQ(again.value(), bytes.value());
}

TEST(TimelineSerializerTest, RejectsCorruptedOrTruncatedInput) {
    const auto bytes = serialize_timeline(rich_timeline());
    ASSERT_TRUE(bytes.ok());
    auto truncated = bytes.value();
    truncated.resize(truncated.size() / 2);
    auto result = deserialize_timeline(truncated);
    EXPECT_FALSE(result.ok());
    EXPECT_EQ(result.status().code(), base::ErrorCode::kInvalidArgument);

    auto corrupted = bytes.value();
    corrupted[0] = 'X';
    auto bad_magic = deserialize_timeline(corrupted);
    EXPECT_FALSE(bad_magic.ok());

    std::vector<std::uint8_t> garbage(64, 0xFF);
    EXPECT_FALSE(deserialize_timeline(garbage).ok());
}

TEST(TimelineSerializerTest, LoadsLegacySchemaV1WithFlatDefaults) {
    auto decoded = deserialize_timeline(make_legacy_v1_payload());
    ASSERT_TRUE(decoded.ok()) << decoded.status().message();
    ASSERT_EQ(decoded.value().tracks.size(), 1U);
    const Track& track = decoded.value().tracks.front();
    EXPECT_EQ(track.kind, TrackKind::Video);
    EXPECT_EQ(track.name, "V1");
    EXPECT_FALSE(track.parent_id.has_value());
    EXPECT_EQ(track.link_state, TrackLinkState::None);
    EXPECT_FALSE(track.linked_track_id.has_value());
    EXPECT_TRUE(track.effects.empty());
}

TEST(TimelineSerializerTest, LoadsLegacySchemaV2WithoutHierarchyFields) {
    auto decoded = deserialize_timeline(make_legacy_v2_payload());
    ASSERT_TRUE(decoded.ok()) << decoded.status().message();
    ASSERT_EQ(decoded.value().tracks.size(), 1U);
    const Track& track = decoded.value().tracks.front();
    EXPECT_EQ(track.name, "V1");
    EXPECT_FALSE(track.parent_id.has_value());
    EXPECT_EQ(track.link_state, TrackLinkState::None);
    EXPECT_FALSE(track.linked_track_id.has_value());
    EXPECT_TRUE(track.effects.empty());
    ASSERT_EQ(track.clips.size(), 1U);
    EXPECT_EQ(track.clips.front().name, "legacy clip");
}

TEST(TimelineSerializerTest, RoundTripsNewEffectTypes) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};

    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    video.layer = 0;
    video.name = "V1";

    Clip clip;
    clip.id = generate_uuid_v7();
    clip.name = "Effects";
    MediaRef media;
    media.path = "media/effects.mov";
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 30};
    clip.timeline_range = FrameRange{0, 30};
    const std::vector<EffectType> types = {EffectType::Scale, EffectType::Rotate,
                                           EffectType::Grayscale, EffectType::Starlight};
    for (const EffectType type : types) {
        Effect effect;
        effect.id = generate_uuid_v7();
        effect.type = type;
        effect.params.set("amount", 0.5F);
        clip.effects.push_back(effect);
    }
    Effect starlight;
    starlight.id = generate_uuid_v7();
    starlight.type = EffectType::Starlight;
    starlight.params.set("density", 0.25F);
    starlight.params.set("size", 0.1F);
    starlight.params.set("intensity", 2.0F);
    starlight.params.set("twinkle_speed", 3.0F);
    starlight.params.set("color", std::string("#fff4c2"));
    starlight.params.set("seed", std::int64_t{42});
    KeyframeTrack angle;
    angle.keys.push_back(Keyframe{0, -90.0F, InterpType::Linear});
    angle.keys.push_back(Keyframe{30, 90.0F, InterpType::Bezier});
    starlight.params.set_track("angle", angle);
    clip.effects.push_back(starlight);
    video.clips.push_back(clip);
    timeline.tracks.push_back(video);

    Track effect_track;
    effect_track.id = generate_uuid_v7();
    effect_track.kind = TrackKind::Effect;
    effect_track.layer = 1;
    effect_track.name = "F1";
    effect_track.parent_id = video.id;
    for (const EffectType type : types) {
        Effect effect;
        effect.id = generate_uuid_v7();
        effect.type = type;
        effect.params.set("seed", std::int64_t{3});
        effect_track.effects.push_back(effect);
    }
    timeline.tracks.push_back(effect_track);
    ASSERT_TRUE(timeline.validate().ok());

    const auto bytes = serialize_timeline(timeline);
    ASSERT_TRUE(bytes.ok()) << bytes.status().message();
    auto decoded = deserialize_timeline(bytes.value());
    ASSERT_TRUE(decoded.ok()) << decoded.status().message();
    EXPECT_EQ(decoded.value(), timeline);
    const auto again = serialize_timeline(decoded.value());
    ASSERT_TRUE(again.ok());
    EXPECT_EQ(again.value(), bytes.value());

    auto legacy = deserialize_timeline(make_legacy_v3_payload());
    ASSERT_TRUE(legacy.ok()) << legacy.status().message();
    ASSERT_EQ(legacy.value().tracks.size(), 1U);
    const Track& legacy_track = legacy.value().tracks.front();
    ASSERT_EQ(legacy_track.clips.size(), 1U);
    ASSERT_EQ(legacy_track.clips.front().effects.size(), 2U);
    EXPECT_EQ(legacy_track.clips.front().effects[0].type, EffectType::Brightness);
    EXPECT_EQ(legacy_track.clips.front().effects[0].type_id, "rookie.effect.brightness");
    EXPECT_EQ(legacy_track.clips.front().effects[1].type, EffectType::Scale);
    EXPECT_EQ(legacy_track.clips.front().effects[1].type_id, "rookie.effect.scale");
    EXPECT_EQ(legacy_track.clips.front().effects[1].type_version, 1U);
}

TEST(TimelineSerializerTest, RoundTripsSchemaV5NodeInstanceTypesAndUnknownTypes) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    video.name = "V1";
    Clip clip;
    clip.id = generate_uuid_v7();
    clip.name = "Generic";
    clip.source = MediaRef{};
    clip.source_type_id = "vendor.clip.procedural";
    clip.source_params.set("seed", std::int64_t{7});
    clip.source_params.set("scale", 1.5F);
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 60};
    clip.timeline_range = FrameRange{0, 60};
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type_id = "vendor.effect.unknown_future";
    effect.type_version = 3;
    effect.type = EffectType::Custom;
    effect.params.set("strength", 0.75F);
    clip.effects.push_back(effect);
    Transition transition;
    transition.id = generate_uuid_v7();
    transition.type_id = "vendor.transition.unknown_future";
    transition.type_version = 2;
    transition.kind = TransKind::Custom;
    transition.duration = 5;
    transition.params.set("softness", 2.0F);
    clip.transitions.push_back(transition);
    video.clips.push_back(clip);
    timeline.tracks.push_back(video);

    const auto bytes = serialize_timeline(timeline);
    ASSERT_TRUE(bytes.ok()) << bytes.status().message();
    auto decoded = deserialize_timeline(bytes.value());
    ASSERT_TRUE(decoded.ok()) << decoded.status().message();
    const Clip& decoded_clip = decoded.value().tracks.front().clips.front();
    EXPECT_EQ(decoded_clip.source_type_id, "vendor.clip.procedural");
    ASSERT_EQ(decoded_clip.source_params.constants.size(), 2U);
    ASSERT_EQ(decoded_clip.effects.size(), 1U);
    EXPECT_EQ(decoded_clip.effects[0].type_id, "vendor.effect.unknown_future");
    EXPECT_EQ(decoded_clip.effects[0].type_version, 3U);
    EXPECT_FLOAT_EQ(std::get<float>(decoded_clip.effects[0].params.constants.at("strength")),
                    0.75F);
    ASSERT_EQ(decoded_clip.transitions.size(), 1U);
    EXPECT_EQ(decoded_clip.transitions[0].type_id, "vendor.transition.unknown_future");
    EXPECT_EQ(decoded_clip.transitions[0].type_version, 2U);
    EXPECT_EQ(decoded.value(), timeline);
}

TEST(TimelineSerializerTest, RejectsNewerSchemaVersion) {
    const auto bytes = serialize_timeline(rich_timeline());
    ASSERT_TRUE(bytes.ok());
    std::vector<std::uint8_t> newer = bytes.value();
    newer[8] = static_cast<std::uint8_t>(kCurrentTimelineSchemaVersion + 5);
    auto result = deserialize_timeline(newer);
    EXPECT_FALSE(result.ok());
    EXPECT_EQ(result.status().code(), base::ErrorCode::kNotSupported);
}

TEST(MigrationChainTest, MigratesPayloadToCurrentVersion) {
    MigrationChain chain;
    chain.add(Migration{0, 1, [](std::vector<std::uint8_t> payload) {
                            payload.push_back(0x01);
                            return base::Result<std::vector<std::uint8_t>>(std::move(payload));
                        }});
    chain.add(Migration{1, 2, [](std::vector<std::uint8_t> payload) {
                            payload.push_back(0x02);
                            return base::Result<std::vector<std::uint8_t>>(std::move(payload));
                        }});
    chain.add(Migration{2, 3, [](std::vector<std::uint8_t> payload) {
                            payload.push_back(0x03);
                            return base::Result<std::vector<std::uint8_t>>(std::move(payload));
                        }});
    chain.add(Migration{3, 4, [](std::vector<std::uint8_t> payload) {
                            payload.push_back(0x04);
                            return base::Result<std::vector<std::uint8_t>>(std::move(payload));
                        }});
    chain.add(Migration{4, 5, [](std::vector<std::uint8_t> payload) {
                            payload.push_back(0x05);
                            return base::Result<std::vector<std::uint8_t>>(std::move(payload));
                        }});
    auto migrated = chain.migrate(0, {0xAA});
    ASSERT_TRUE(migrated.ok());
    EXPECT_EQ(migrated.value(), (std::vector<std::uint8_t>{0xAA, 0x01, 0x02, 0x03, 0x04, 0x05}));
    EXPECT_EQ(chain.current_version(), kCurrentTimelineSchemaVersion);
    EXPECT_EQ(chain.current_version(), 5);

    auto current = chain.migrate(5, {0xAA});
    ASSERT_TRUE(current.ok());
    EXPECT_EQ(current.value(), (std::vector<std::uint8_t>{0xAA}));

    auto newer = chain.migrate(6, {0xAA});
    EXPECT_FALSE(newer.ok());
    EXPECT_EQ(newer.status().code(), base::ErrorCode::kNotSupported);

    MigrationChain incomplete;
    auto missing = incomplete.migrate(0, {0xAA});
    EXPECT_FALSE(missing.ok());
    EXPECT_EQ(missing.status().code(), base::ErrorCode::kNotImplemented);
}

TEST(SqliteStoreTest, SavesLoadsSnapshotsAndPrunesRecoveryPoints) {
    TempDir directory;
    const auto db_path = directory.path() / "draft.db";
    auto store_result = SqliteStore::open(db_path);
    ASSERT_TRUE(store_result.ok());
    auto store = std::move(store_result).value();
    ASSERT_TRUE(store->journal_mode().ok());

    Timeline timeline = rich_timeline();
    ASSERT_TRUE(store->save_snapshot(timeline).ok());
    auto loaded = store->load_snapshot(timeline.id);
    ASSERT_TRUE(loaded.ok());
    EXPECT_EQ(*loaded.value(), timeline);

    timeline.version = 13;
    ASSERT_TRUE(store->save_snapshot(timeline).ok());
    loaded = store->load_snapshot(timeline.id);
    ASSERT_TRUE(loaded.ok());
    EXPECT_EQ(loaded.value()->version, 13U);

    for (int index = 0; index < 60; ++index) {
        timeline.version = 100 + static_cast<TimelineVersion>(index);
        ASSERT_TRUE(store->save_recovery_point(timeline).ok());
    }
    auto points = store->load_recovery_points(timeline.id);
    ASSERT_TRUE(points.ok());
    EXPECT_EQ(points.value().size(), 50U);
    EXPECT_EQ(points.value().back().version, 159U);

    const auto backup = directory.path() / "backup.db";
    ASSERT_TRUE(store->backup_to(backup).ok());
    EXPECT_TRUE(std::filesystem::exists(backup));
    auto backup_store = SqliteStore::open(backup);
    ASSERT_TRUE(backup_store.ok());
    auto backup_loaded = backup_store.value()->load_snapshot(timeline.id);
    ASSERT_TRUE(backup_loaded.ok());
    EXPECT_EQ(backup_loaded.value()->version, 13U);
}

TEST(SqliteStoreTest, RoundTripsMediaKeyframes) {
    TempDir directory;
    auto store_result = SqliteStore::open(directory.path() / "keyframes.db");
    ASSERT_TRUE(store_result.ok());
    auto store = std::move(store_result).value();

    KeyframeIndex index;
    index.add(0, 0);
    index.add(48, 4096);
    index.add(96, 8192);
    ASSERT_TRUE(store->save_media_keyframes("media-1", index).ok());
    auto loaded = store->load_media_keyframes("media-1");
    ASSERT_TRUE(loaded.ok());
    ASSERT_EQ(loaded.value().size(), 3U);
    EXPECT_EQ(loaded.value().entries(), index.entries());

    auto missing = store->load_media_keyframes("media-missing");
    ASSERT_TRUE(missing.ok());
    EXPECT_EQ(missing.value().size(), 0U);
}

TEST(SqliteStoreTest, KeepsSqliteContainerVersionTwoForTimelineSchemaV5) {
    EXPECT_EQ(kCurrentDatabaseSchemaVersion, 2);
    EXPECT_EQ(kCurrentTimelineSchemaVersion, 5);
    TempDir directory;
    const auto db_path = directory.path() / "container.db";
    auto store_result = SqliteStore::open(db_path);
    ASSERT_TRUE(store_result.ok());
    auto store = std::move(store_result).value();
    auto version = read_user_version(db_path);
    ASSERT_TRUE(version.ok()) << version.status().message();
    EXPECT_EQ(version.value(), 2);

    Timeline timeline = rich_timeline();
    ASSERT_TRUE(store->save_snapshot(timeline).ok());
    auto loaded = store->load_snapshot(timeline.id);
    ASSERT_TRUE(loaded.ok()) << loaded.status().message();
    EXPECT_EQ(*loaded.value(), timeline);

    store.reset();
    auto reopened = SqliteStore::open(db_path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    version = read_user_version(db_path);
    ASSERT_TRUE(version.ok());
    EXPECT_EQ(version.value(), 2);

    ASSERT_TRUE(reopened.value()->execute_for_tests("PRAGMA user_version = 3;").ok());
    reopened.value().reset();
    auto rejected = SqliteStore::open(db_path);
    EXPECT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.status().code(), base::ErrorCode::kNotSupported);
}

TEST(SqliteStoreTest, RejectsNewerDatabaseSchemaVersion) {
    TempDir directory;
    const auto db_path = directory.path() / "future.db";
    auto store = SqliteStore::open(db_path);
    ASSERT_TRUE(store.ok());
    store.value().reset();

    auto raw = SqliteStore::open_raw_for_tests(db_path);
    ASSERT_TRUE(raw.ok());
    ASSERT_TRUE(raw.value()->execute_for_tests("PRAGMA user_version = 999;").ok());

    auto reopened = SqliteStore::open(db_path);
    EXPECT_FALSE(reopened.ok());
    EXPECT_EQ(reopened.status().code(), base::ErrorCode::kNotSupported);
}

TEST(SqliteStoreTest, LoadMissingSnapshotReturnsNotFound) {
    TempDir directory;
    auto store = SqliteStore::open(directory.path() / "empty.db");
    ASSERT_TRUE(store.ok());
    auto loaded = store.value()->load_snapshot(generate_uuid_v7());
    EXPECT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.status().code(), base::ErrorCode::kNotFound);
}

}  // namespace
}  // namespace rookie::nle
