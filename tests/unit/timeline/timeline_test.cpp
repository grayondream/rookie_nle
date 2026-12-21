#include <gtest/gtest.h>

#include "timeline/timeline.h"

namespace rookie::nle {
namespace {

Clip make_clip(ClipId id, FrameNumber start, FrameNumber duration) {
    Clip clip;
    clip.id = id;
    clip.source = MediaRef{};
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, duration};
    clip.timeline_range = FrameRange{start, duration};
    return clip;
}

TEST(TimelineTest, AddsTracksAndFindsClips) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};

    Track video;
    video.id = generate_uuid_v7();
    video.kind = TrackKind::Video;
    video.layer = 2;
    video.name = "V1";

    Track audio;
    audio.id = generate_uuid_v7();
    audio.kind = TrackKind::Audio;
    audio.layer = 0;

    ASSERT_TRUE(timeline.add_track(std::move(video)).ok());
    ASSERT_TRUE(timeline.add_track(std::move(audio)).ok());
    ASSERT_EQ(timeline.tracks.size(), 2U);
    EXPECT_EQ(timeline.tracks.front().layer, 0);

    const ClipId clip_id = generate_uuid_v7();
    EXPECT_TRUE(timeline.add_clip(timeline.tracks[1].id, make_clip(clip_id, 10, 20)).ok());
    EXPECT_NE(timeline.find_clip(clip_id), nullptr);
    EXPECT_EQ(timeline.find_clip(clip_id)->timeline_range.start, 10);
}

TEST(TimelineTest, RejectsOverlappingClipsOnSameTrack) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());

    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 0, 30)).ok());
    const auto status = timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 20, 20));
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
}

TEST(TimelineTest, AllowsAdjacentClipsAndReportsDuration) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 0, 30)).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 30, 30)).ok());
    EXPECT_EQ(timeline.duration(), 60);
}

TEST(TimelineTest, RejectsInvalidTransitions) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    ASSERT_TRUE(timeline.add_track(track).ok());
    Clip clip = make_clip(generate_uuid_v7(), 0, 10);
    Transition transition;
    transition.boundary = Boundary::Out;
    transition.kind = TransKind::CrossDissolve;
    transition.duration = 20;
    clip.transitions.push_back(transition);
    const auto status = timeline.add_clip(track.id, clip);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace rookie::nle
