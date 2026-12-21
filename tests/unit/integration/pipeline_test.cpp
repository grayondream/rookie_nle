#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>

#include "command/edit_session.h"
#include "command/timeline_registry.h"
#include "media/media_validation.h"
#include "persist/sqlite_store.h"
#include "schedule/render_scheduler.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_integration_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(path_ / "media");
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

OutputSpec small_spec() {
    OutputSpec spec;
    spec.resolution = {8, 4};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

TEST(PipelineIntegrationTest, EditCommitPersistUndoAndExport) {
    TempDir directory;
    const auto media_path = directory.path() / "media" / "clip.mp4";
    {
        std::ofstream stream(media_path, std::ios::binary);
        stream << "synthetic-video-bytes";
    }
    auto media_result = make_media_ref(media_path, directory.path(), 0, {8, 4});
    ASSERT_TRUE(media_result.ok());
    MediaRef media = media_result.value();
    media.path = "media/clip.mp4";

    auto store_result = SqliteStore::open(directory.path() / "draft.db");
    ASSERT_TRUE(store_result.ok());
    auto store = std::shared_ptr<SqliteStore>(std::move(store_result).value());

    Timeline initial;
    initial.id = generate_uuid_v7();
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial, store);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(session.snapshot());
    session.set_publish_callback(
        [&registry](std::shared_ptr<const Timeline> snapshot) { registry->publish(snapshot); });

    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());

    Clip first;
    first.id = generate_uuid_v7();
    first.source = media;
    first.source_frame_rate = Rational{30, 1};
    first.source_range = FrameRange{0, 12};
    first.timeline_range = FrameRange{0, 12};
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Brightness;
    effect.params.set("brightness", 0.2F);
    first.effects.push_back(effect);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, first)).ok());

    Clip second;
    second.id = generate_uuid_v7();
    second.source = media;
    second.source_frame_rate = Rational{30, 1};
    second.source_range = FrameRange{0, 12};
    second.timeline_range = FrameRange{12, 12};
    Transition transition;
    transition.id = generate_uuid_v7();
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::CrossDissolve;
    transition.duration = 4;
    first.transitions.push_back(transition);
    ASSERT_TRUE(session.apply(make_replace_clip(first)).ok());

    session.begin_transaction();
    ASSERT_TRUE(session.apply(make_add_clip(track.id, second)).ok());
    session.commit_transaction();
    ASSERT_FALSE(session.dirty());

    auto persisted = store->load_snapshot(initial.id);
    ASSERT_TRUE(persisted.ok());
    EXPECT_EQ(*persisted.value(), *session.snapshot());

    RenderScheduler scheduler(registry);
    RenderRequest request;
    request.timeline_version = session.version();
    request.range = FrameRange{0, 24};
    request.output = small_spec();
    request.mode = RenderMode::Export;

    RenderHandle first_export = scheduler.submit(request);
    first_export.wait();
    ASSERT_EQ(first_export.state(), ProgressState::Completed);
    EXPECT_EQ(first_export.report().completed_frames, 24);
    EXPECT_TRUE(first_export.report().errors.empty());
    const std::uint64_t edited_hash = first_export.report().output_hash;

    ASSERT_TRUE(session.undo().ok());
    request.timeline_version = session.version();
    RenderHandle undo_export = scheduler.submit(request);
    undo_export.wait();
    ASSERT_EQ(undo_export.state(), ProgressState::Completed);
    EXPECT_EQ(undo_export.report().completed_frames, 24);
    EXPECT_NE(undo_export.report().output_hash, edited_hash);

    ASSERT_TRUE(session.redo().ok());
    request.timeline_version = session.version();
    RenderHandle redo_export = scheduler.submit(request);
    redo_export.wait();
    ASSERT_EQ(redo_export.state(), ProgressState::Completed);
    EXPECT_EQ(redo_export.report().output_hash, edited_hash);

    auto points = store->load_recovery_points(initial.id);
    ASSERT_TRUE(points.ok());
    EXPECT_GT(points.value().size(), 0U);
}

}  // namespace
}  // namespace rookie::nle
