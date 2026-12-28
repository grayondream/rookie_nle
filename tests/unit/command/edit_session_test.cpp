#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "command/edit_command.h"
#include "command/edit_session.h"
#include "persist/timeline_store.h"

namespace rookie::nle {
namespace {

Clip sample_clip(FrameNumber start, FrameNumber duration) {
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "media/sample.mp4";
    media.resolution = {1920, 1080};
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, duration};
    clip.timeline_range = FrameRange{start, duration};
    return clip;
}

Track video_track() {
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    track.layer = 0;
    track.name = "V1";
    return track;
}

class FakeStore : public TimelineStore {
public:
    base::Status save_snapshot(const Timeline& timeline) override {
        snapshots.push_back(timeline);
        return base::Status::success();
    }

    base::Status save_recovery_point(const Timeline& timeline) override {
        recovery.push_back(timeline);
        return base::Status::success();
    }

    std::vector<Timeline> snapshots;
    std::vector<Timeline> recovery;
};

TEST(EditSessionTest, AppliesCommandsAndUndoRedoRestoresState) {
    auto store = std::make_shared<FakeStore>();
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial, store);

    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    ASSERT_EQ(session.version(), 1U);
    EXPECT_EQ(store->snapshots.size(), 1U);

    const Clip clip = sample_clip(0, 30);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, clip)).ok());
    ASSERT_EQ(session.version(), 2U);
    ASSERT_EQ(session.snapshot()->tracks.size(), 1U);
    ASSERT_EQ(session.snapshot()->tracks[0].clips.size(), 1U);
    EXPECT_EQ(session.snapshot()->tracks[0].clips[0].id, clip.id);

    ASSERT_TRUE(session.apply(make_move_clip(clip.id, 60)).ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.start, 60);
    EXPECT_EQ(session.version(), 3U);

    ASSERT_TRUE(session.apply(make_trim_clip(clip.id, FrameRange{60, 20}, FrameRange{0, 20})).ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.duration, 20);

    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.duration, 30);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.start, 0);
    ASSERT_TRUE(session.redo().ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.start, 60);
    ASSERT_TRUE(session.redo().ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->timeline_range.duration, 20);
    EXPECT_FALSE(session.can_redo());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->id, clip.id);
}

TEST(EditSessionTest, TransactionPublishesOnceAndUndoesAsOneStep) {
    auto store = std::make_shared<FakeStore>();
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial, store);

    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    const std::uint64_t base_version = session.version();

    session.begin_transaction();
    EXPECT_TRUE(session.in_transaction());
    const Clip first = sample_clip(0, 30);
    const Clip second = sample_clip(30, 30);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, first)).ok());
    ASSERT_TRUE(session.apply(make_add_clip(track.id, second)).ok());
    EXPECT_EQ(session.version(), base_version);
    EXPECT_EQ(session.snapshot()->tracks[0].clips.size(), 0U);
    session.commit_transaction();

    EXPECT_FALSE(session.in_transaction());
    EXPECT_EQ(session.version(), base_version + 1);
    EXPECT_EQ(session.snapshot()->tracks[0].clips.size(), 2U);

    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(session.snapshot()->tracks[0].clips.size(), 0U);
    ASSERT_TRUE(session.redo().ok());
    EXPECT_EQ(session.snapshot()->tracks[0].clips.size(), 2U);
}

TEST(EditSessionTest, RollbackDiscardsPendingChanges) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    const std::uint64_t version = session.version();

    session.begin_transaction();
    ASSERT_TRUE(session.apply(make_add_clip(track.id, sample_clip(0, 30))).ok());
    EXPECT_TRUE(session.dirty());
    session.rollback_transaction();

    EXPECT_FALSE(session.dirty());
    EXPECT_EQ(session.version(), version);
    EXPECT_TRUE(session.snapshot()->tracks[0].clips.empty());
    EXPECT_FALSE(session.can_undo() && session.undo_stack_depth() > 1);
}

TEST(EditSessionTest, ValidationFailureLeavesSessionUnchanged) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    ASSERT_TRUE(session.apply(make_add_clip(track.id, sample_clip(0, 30))).ok());
    const auto before = session.snapshot();
    const std::uint64_t version = session.version();

    const auto status = session.apply(make_add_clip(track.id, sample_clip(20, 30)));
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    EXPECT_EQ(session.version(), version);
    EXPECT_EQ(session.snapshot().get(), before.get());
}

TEST(EditSessionTest, SplitClipRestoresSameRightUuidAfterRedo) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    const Clip clip = sample_clip(0, 30);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, clip)).ok());

    ASSERT_TRUE(session.apply(make_split_clip(clip.id, 10)).ok());
    const auto* track_ptr = session.snapshot()->find_track(track.id);
    ASSERT_NE(track_ptr, nullptr);
    ASSERT_EQ(track_ptr->clips.size(), 2U);
    const ClipId right_id = track_ptr->clips[1].id;
    EXPECT_EQ(track_ptr->clips[0].timeline_range, (FrameRange{0, 10}));
    EXPECT_EQ(track_ptr->clips[1].timeline_range, (FrameRange{10, 20}));
    EXPECT_EQ(track_ptr->clips[1].source_range, (FrameRange{10, 20}));

    ASSERT_TRUE(session.undo().ok());
    ASSERT_EQ(session.snapshot()->tracks[0].clips.size(), 1U);
    EXPECT_EQ(session.snapshot()->tracks[0].clips[0].id, clip.id);
    EXPECT_EQ(session.snapshot()->tracks[0].clips[0].source_range, clip.source_range);

    ASSERT_TRUE(session.redo().ok());
    ASSERT_EQ(session.snapshot()->tracks[0].clips.size(), 2U);
    EXPECT_EQ(session.snapshot()->tracks[0].clips[1].id, right_id);
}

TEST(EditSessionTest, EffectAndTransitionCommandsAreUndoable) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    const Clip clip = sample_clip(0, 30);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, clip)).ok());

    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Brightness;
    effect.params.set("brightness", 0.25F);
    ASSERT_TRUE(session.apply(make_add_effect(clip.id, effect)).ok());
    ASSERT_TRUE(session.apply(make_set_effect_param(clip.id, effect.id, "brightness", 0.75F)).ok());
    EXPECT_FLOAT_EQ(session.snapshot()->find_clip(clip.id)->effects[0].params.evaluate_number(
                        "brightness", 0),
                    0.75F);

    ASSERT_TRUE(session.undo().ok());
    EXPECT_FLOAT_EQ(session.snapshot()->find_clip(clip.id)->effects[0].params.evaluate_number(
                        "brightness", 0),
                    0.25F);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_TRUE(session.snapshot()->find_clip(clip.id)->effects.empty());

    Transition transition;
    transition.id = generate_uuid_v7();
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::CrossDissolve;
    transition.duration = 6;
    ASSERT_TRUE(session.apply(make_add_transition(clip.id, transition)).ok());
    EXPECT_EQ(session.snapshot()->find_clip(clip.id)->transitions.size(), 1U);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_TRUE(session.snapshot()->find_clip(clip.id)->transitions.empty());
}

TEST(EditSessionTest, HierarchicalTrackPrimitivesUndoCascadeAndRejectLastTrackEffect) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);

    Track v1 = video_track();
    Track v2 = video_track();
    v2.layer = 1;
    v2.name = "V2";
    ASSERT_TRUE(session.apply(make_add_track(v1)).ok());
    ASSERT_TRUE(session.apply(make_add_track(v2)).ok());

    Effect brightness;
    brightness.id = generate_uuid_v7();
    brightness.type = EffectType::Brightness;
    brightness.params.set("brightness", 0.25F);

    Track grade;
    grade.id = generate_uuid_v7();
    grade.kind = TrackKind::Effect;
    grade.layer = 0;
    grade.name = "Grade";
    grade.parent_id = v1.id;
    grade.effects.push_back(brightness);
    ASSERT_TRUE(session.apply(make_add_track(grade)).ok());

    const auto reject_root = session.apply(make_set_track_parent(grade.id, std::nullopt));
    ASSERT_FALSE(reject_root.ok());
    EXPECT_EQ(reject_root.code(), base::ErrorCode::kInvalidArgument);
    ASSERT_NE(session.snapshot()->find_track(grade.id)->parent_id, std::nullopt);
    EXPECT_EQ(*session.snapshot()->find_track(grade.id)->parent_id, v1.id);

    ASSERT_TRUE(session.apply(make_set_track_parent(grade.id, v2.id)).ok());
    ASSERT_NE(session.snapshot()->find_track(grade.id)->parent_id, std::nullopt);
    EXPECT_EQ(*session.snapshot()->find_track(grade.id)->parent_id, v2.id);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(*session.snapshot()->find_track(grade.id)->parent_id, v1.id);
    ASSERT_TRUE(session.redo().ok());
    EXPECT_EQ(*session.snapshot()->find_track(grade.id)->parent_id, v2.id);
    ASSERT_TRUE(session.undo().ok());

    const auto remove_parent = session.apply(make_remove_track(v1.id));
    EXPECT_FALSE(remove_parent.ok());
    EXPECT_EQ(remove_parent.code(), base::ErrorCode::kInvalidArgument);
    EXPECT_NE(session.snapshot()->find_track(grade.id), nullptr);

    const auto duplicate_effect = session.apply(make_add_track_effect(grade.id, brightness));
    EXPECT_FALSE(duplicate_effect.ok());
    EXPECT_EQ(duplicate_effect.code(), base::ErrorCode::kAlreadyExists);

    Effect invert;
    invert.id = generate_uuid_v7();
    invert.type = EffectType::Invert;
    invert.params.set("amount", 1.0F);
    ASSERT_TRUE(session.apply(make_add_track_effect(grade.id, invert)).ok());
    ASSERT_EQ(session.snapshot()->find_track(grade.id)->effects.size(), 2U);

    ASSERT_TRUE(session
                    .apply(make_set_track_effect_param(grade.id, brightness.id,
                                                       "brightness", 0.75F))
                    .ok());
    EXPECT_FLOAT_EQ(session.snapshot()
                        ->find_track(grade.id)
                        ->effects[0]
                        .params.evaluate_number("brightness", 0),
                    0.75F);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_FLOAT_EQ(session.snapshot()
                        ->find_track(grade.id)
                        ->effects[0]
                        .params.evaluate_number("brightness", 0),
                    0.25F);
    ASSERT_TRUE(session.redo().ok());

    ASSERT_TRUE(session
                    .apply(make_set_track_effect_keyframe(
                        grade.id, brightness.id, "brightness",
                        {Keyframe{0, 0.0F, InterpType::Linear},
                         Keyframe{20, 1.0F, InterpType::Linear}}))
                    .ok());
    EXPECT_TRUE(session.snapshot()
                    ->find_track(grade.id)
                    ->effects[0]
                    .params.is_animated("brightness"));
    const auto animated_param = session.apply(
        make_set_track_effect_param(grade.id, brightness.id, "brightness", 0.5F));
    EXPECT_FALSE(animated_param.ok());
    EXPECT_EQ(animated_param.code(), base::ErrorCode::kInvalidArgument);
    ASSERT_TRUE(session.undo().ok());
    EXPECT_FALSE(session.snapshot()
                     ->find_track(grade.id)
                     ->effects[0]
                     .params.is_animated("brightness"));
    ASSERT_TRUE(session.redo().ok());

    ASSERT_TRUE(session
                    .apply(make_set_track_effect_active_range(grade.id, brightness.id,
                                                              FrameRange{0, 5}))
                    .ok());
    EXPECT_EQ(session.snapshot()->find_track(grade.id)->effects[0].active_range,
              (FrameRange{0, 5}));
    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(session.snapshot()->find_track(grade.id)->effects[0].active_range,
              (FrameRange{0, 0}));
    ASSERT_TRUE(session.redo().ok());

    ASSERT_TRUE(session
                    .apply(make_remove_track_effect_keyframe(grade.id, brightness.id,
                                                             "brightness"))
                    .ok());
    EXPECT_FALSE(session.snapshot()
                     ->find_track(grade.id)
                     ->effects[0]
                     .params.is_animated("brightness"));
    ASSERT_TRUE(session.undo().ok());
    EXPECT_TRUE(session.snapshot()
                    ->find_track(grade.id)
                    ->effects[0]
                    .params.is_animated("brightness"));

    ASSERT_TRUE(session.apply(make_remove_track_effect(grade.id, invert.id)).ok());
    ASSERT_EQ(session.snapshot()->find_track(grade.id)->effects.size(), 1U);
    const auto remove_last = session.apply(make_remove_track_effect(grade.id, brightness.id));
    EXPECT_FALSE(remove_last.ok());
    EXPECT_EQ(remove_last.code(), base::ErrorCode::kInvalidArgument);
    EXPECT_EQ(session.snapshot()->find_track(grade.id)->effects.size(), 1U);
}

TEST(EditSessionTest, LinkedMovePrimitiveConflictRollsBackTransaction) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    Track video_track_value = video_track();
    ASSERT_TRUE(session.apply(make_add_track(video_track_value)).ok());
    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    audio.layer = 0;
    audio.name = "A1";
    audio.parent_id = video_track_value.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video_track_value.id;
    ASSERT_TRUE(session.apply(make_add_track(audio)).ok());

    const Clip video = sample_clip(0, 10);
    const Clip linked_audio = sample_clip(0, 10);
    const Clip extra_audio = sample_clip(20, 5);
    ASSERT_TRUE(session.apply(make_add_clip(video_track_value.id, video)).ok());
    ASSERT_TRUE(session.apply(make_add_clip(audio.id, linked_audio)).ok());
    ASSERT_TRUE(session.apply(make_add_clip(audio.id, extra_audio)).ok());
    const std::uint64_t version = session.version();

    session.begin_transaction("Linked Move");
    ASSERT_TRUE(session.apply(make_move_clip(video.id, 20)).ok());
    const auto conflict = session.apply(make_move_clip(linked_audio.id, 20));
    EXPECT_FALSE(conflict.ok());
    EXPECT_EQ(conflict.code(), base::ErrorCode::kInvalidArgument);
    session.rollback_transaction();
    EXPECT_EQ(session.version(), version);
    EXPECT_EQ(session.snapshot()->find_clip(video.id)->timeline_range.start, 0);
    EXPECT_EQ(session.snapshot()->find_clip(linked_audio.id)->timeline_range.start, 0);
    EXPECT_EQ(session.snapshot()->find_clip(extra_audio.id)->timeline_range.start, 20);
}

TEST(EditSessionTest, SplitSequenceRestoresLinkedRightIdsAfterRedo) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    Track video_track_value = video_track();
    ASSERT_TRUE(session.apply(make_add_track(video_track_value)).ok());
    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    audio.layer = 0;
    audio.name = "A1";
    audio.parent_id = video_track_value.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video_track_value.id;
    ASSERT_TRUE(session.apply(make_add_track(audio)).ok());
    const Clip video = sample_clip(0, 10);
    const Clip linked_audio = sample_clip(0, 10);
    ASSERT_TRUE(session.apply(make_add_clip(video_track_value.id, video)).ok());
    ASSERT_TRUE(session.apply(make_add_clip(audio.id, linked_audio)).ok());
    const ClipId video_right = generate_uuid_v7();
    const ClipId audio_right = generate_uuid_v7();

    session.begin_transaction("Linked Split");
    ASSERT_TRUE(session.apply(make_split_clip_with_id(video.id, 4, video_right)).ok());
    ASSERT_TRUE(session.apply(make_split_clip_with_id(linked_audio.id, 4, audio_right)).ok());
    ASSERT_TRUE(session.commit_transaction().ok());
    auto snapshot = session.snapshot();
    ASSERT_NE(snapshot->find_clip(video_right), nullptr);
    ASSERT_NE(snapshot->find_clip(audio_right), nullptr);
    EXPECT_EQ(snapshot->find_clip(video_right)->timeline_range, (FrameRange{4, 6}));
    EXPECT_EQ(snapshot->find_clip(audio_right)->timeline_range, (FrameRange{4, 6}));
    ASSERT_TRUE(session.undo().ok());
    EXPECT_EQ(session.snapshot()->find_clip(video_right), nullptr);
    EXPECT_EQ(session.snapshot()->find_clip(audio_right), nullptr);
    ASSERT_TRUE(session.redo().ok());
    snapshot = session.snapshot();
    ASSERT_NE(snapshot->find_clip(video_right), nullptr);
    ASSERT_NE(snapshot->find_clip(audio_right), nullptr);
    EXPECT_EQ(snapshot->find_clip(video_right)->timeline_range, (FrameRange{4, 6}));
    EXPECT_EQ(snapshot->find_clip(audio_right)->timeline_range, (FrameRange{4, 6}));
}

TEST(EditSessionTest, SetTrackParentRejectsInvalidParentCycle) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    Track video = video_track();
    ASSERT_TRUE(session.apply(make_add_track(video)).ok());
    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    audio.layer = 0;
    audio.name = "A1";
    audio.parent_id = video.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video.id;
    ASSERT_TRUE(session.apply(make_add_track(audio)).ok());

    const auto self_parent = session.apply(make_set_track_parent(audio.id, audio.id));
    EXPECT_FALSE(self_parent.ok());
    EXPECT_EQ(self_parent.code(), base::ErrorCode::kInvalidArgument);
    const auto child_parent = session.apply(make_set_track_parent(video.id, audio.id));
    EXPECT_FALSE(child_parent.ok());
    EXPECT_EQ(child_parent.code(), base::ErrorCode::kInvalidArgument);
    const auto snapshot = session.snapshot();
    EXPECT_FALSE(snapshot->find_track(video.id)->parent_id.has_value());
    ASSERT_NE(snapshot->find_track(audio.id)->parent_id, std::nullopt);
    EXPECT_EQ(*snapshot->find_track(audio.id)->parent_id, video.id);
    EXPECT_EQ(snapshot->find_track(audio.id)->link_state, TrackLinkState::Linked);
    EXPECT_EQ(snapshot->find_track(audio.id)->linked_track_id,
              std::optional<UUID128>{video.id});
}

TEST(EditSessionTest, NewEditAfterUndoClearsRedo) {
    Timeline initial;
    initial.project_frame_rate = Rational{30, 1};
    EditSession session(initial);
    const Track track = video_track();
    ASSERT_TRUE(session.apply(make_add_track(track)).ok());
    const Clip clip = sample_clip(0, 30);
    ASSERT_TRUE(session.apply(make_add_clip(track.id, clip)).ok());
    ASSERT_TRUE(session.apply(make_move_clip(clip.id, 100)).ok());
    ASSERT_TRUE(session.undo().ok());
    EXPECT_TRUE(session.can_redo());
    ASSERT_TRUE(session.apply(make_move_clip(clip.id, 50)).ok());
    EXPECT_FALSE(session.can_redo());
}

}  // namespace
}  // namespace rookie::nle
