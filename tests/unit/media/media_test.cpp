#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "media/keyframe_index.h"
#include "media/media_validation.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_test_" + generate_uuid_v7().to_string());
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

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary);
    stream << text;
}

TEST(MediaValidationTest, MakesRelativeMediaRefAndValidatesFingerprint) {
    TempDir directory;
    const auto file = directory.path() / "sub" / "clip.mp4";
    std::filesystem::create_directories(file.parent_path());
    write_text(file, "hello-video-bytes");

    const auto fingerprint = fingerprint_media_file(file);
    ASSERT_TRUE(fingerprint.ok());
    EXPECT_EQ(fingerprint.value().file_size, 17U);
    EXPECT_NE(fingerprint.value().hash_prefix, 0U);

    auto media = make_media_ref(file, directory.path(), 0);
    ASSERT_TRUE(media.ok());
    EXPECT_FALSE(std::filesystem::path(media.value().path).is_absolute());
    EXPECT_EQ(media.value().path, "sub/clip.mp4");
    EXPECT_EQ(media.value().file_size, fingerprint.value().file_size);

    EXPECT_TRUE(validate_media_ref(media.value(), directory.path()).ok());

    MediaRef tampered = media.value();
    tampered.hash_prefix ^= 0xFFULL;
    const auto invalid = validate_media_ref(tampered, directory.path());
    EXPECT_FALSE(invalid.ok());
    EXPECT_EQ(invalid.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(MediaValidationTest, ReportsMissingMedia) {
    TempDir directory;
    MediaRef media;
    media.path = "missing.mp4";
    media.file_size = 10;
    const auto result = validate_media_ref(media, directory.path());
    EXPECT_FALSE(result.ok());
    EXPECT_EQ(result.status().code(), base::ErrorCode::kNotFound);
    EXPECT_FALSE(fingerprint_media_file(directory.path() / "missing.mp4").ok());
}

TEST(MediaValidationTest, ComparesPathsCaseInsensitively) {
    EXPECT_TRUE(path_equals_case_insensitive("Media/Clip.MP4", "media/clip.mp4"));
    EXPECT_FALSE(path_equals_case_insensitive("media/clip.mp4", "media/other.mp4"));
}

TEST(KeyframeIndexTest, FindsFloorKeyframeAndHandlesExactTargets) {
    KeyframeIndex index;
    index.add(60, 600);
    index.add(0, 0);
    index.add(240, 2400);
    EXPECT_EQ(index.size(), 3U);
    const KeyframeEntry* floor = index.floor_keyframe(70);
    ASSERT_NE(floor, nullptr);
    EXPECT_EQ(floor->frame, 60);
    EXPECT_EQ(floor->byte_offset, 600);
    EXPECT_EQ(index.floor_keyframe(0)->frame, 0);
    EXPECT_EQ(index.floor_keyframe(999)->frame, 240);
    EXPECT_EQ(index.floor_keyframe(-1), nullptr);
}

TEST(KeyframeIndexTest, RejectsExpensiveSeekAndAcceptsCheapSeek) {
    KeyframeIndex index;
    index.add(0, 0);
    index.add(240, 2400);
    auto cheap = index.plan_seek(100);
    ASSERT_TRUE(cheap.ok());
    EXPECT_EQ(cheap.value().frame, 0);
    EXPECT_EQ(index.decode_distance(0, 100), 100);

    auto expensive = index.plan_seek(200);
    EXPECT_FALSE(expensive.ok());
    EXPECT_EQ(expensive.status().code(), base::ErrorCode::kOutOfRange);
    EXPECT_NE(expensive.status().message().find("SeekTooExpensive"), std::string::npos);

    auto from_keyframe = index.plan_seek(250);
    ASSERT_TRUE(from_keyframe.ok());
    EXPECT_EQ(from_keyframe.value().frame, 240);
    EXPECT_EQ(index.coarse_seek(250), 240);
}

TEST(KeyframeIndexTest, HandlesEmptyIndexAndReplacement) {
    KeyframeIndex empty;
    EXPECT_EQ(empty.coarse_seek(42), 42);
    EXPECT_EQ(empty.floor_keyframe(42), nullptr);
    empty.add(10, 100);
    empty.add(10, 200);
    EXPECT_EQ(empty.size(), 1U);
    EXPECT_EQ(empty.floor_keyframe(10)->byte_offset, 200);
}

}  // namespace
}  // namespace rookie::nle
