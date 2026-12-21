#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>

#include "persist/migration.h"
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
    audio.enabled = false;
    Clip nested;
    nested.id = generate_uuid_v7();
    nested.source = NestedTimeline{generate_uuid_v7()};
    nested.source_frame_rate = Rational{30, 1};
    nested.source_range = FrameRange{0, 50};
    nested.timeline_range = FrameRange{0, 50};
    audio.clips.push_back(nested);
    timeline.tracks.push_back(audio);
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

TEST(TimelineSerializerTest, RejectsNewerSchemaVersion) {
    const auto bytes = serialize_timeline(rich_timeline());
    ASSERT_TRUE(bytes.ok());
    std::vector<std::uint8_t> newer = bytes.value();
    newer[8] = static_cast<std::uint8_t>(kCurrentSchemaVersion + 5);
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
    auto migrated = chain.migrate(0, {0xAA});
    ASSERT_TRUE(migrated.ok());
    EXPECT_EQ(migrated.value(), (std::vector<std::uint8_t>{0xAA, 0x01, 0x02}));
    EXPECT_EQ(chain.current_version(), 2);

    auto current = chain.migrate(2, {0xAA});
    ASSERT_TRUE(current.ok());
    EXPECT_EQ(current.value(), (std::vector<std::uint8_t>{0xAA}));

    auto newer = chain.migrate(3, {0xAA});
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
