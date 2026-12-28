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

Effect make_effect(EffectType type) {
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = type;
    return effect;
}

Track make_track(TrackKind kind, int layer = 0, const char* name = "") {
    Track track;
    track.id = generate_uuid_v7();
    track.kind = kind;
    track.layer = layer;
    track.name = name;
    return track;
}

TEST(TimelineTest, ValidatesHierarchicalTrackParentsAndEffectKinds) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};

    Track video = make_track(TrackKind::Video, 0, "V1");
    ASSERT_TRUE(timeline.add_track(video).ok());

    Track audio = make_track(TrackKind::Audio, 0, "A1");
    audio.parent_id = video.id;
    audio.link_state = TrackLinkState::Linked;
    audio.linked_track_id = video.id;
    ASSERT_TRUE(timeline.add_track(audio).ok());

    Track effect = make_track(TrackKind::Effect, 1);
    effect.parent_id = video.id;
    effect.effects.push_back(make_effect(EffectType::Brightness));
    ASSERT_TRUE(timeline.add_track(effect).ok());
    EXPECT_EQ(timeline.tracks.back().name, "F1");

    Track algorithm = make_track(TrackKind::Algorithm, 2);
    algorithm.parent_id = video.id;
    algorithm.effects.push_back(make_effect(EffectType::ModelSegmentation));
    ASSERT_TRUE(timeline.add_track(algorithm).ok());
    EXPECT_EQ(timeline.tracks.back().name, "G2");

    const auto valid = timeline.validate();
    EXPECT_TRUE(valid.ok()) << valid.message();
    const auto children = timeline.track_children(video.id);
    EXPECT_EQ(children.size(), 3U);

    {
        Timeline broken;
        Track root_effect = make_track(TrackKind::Effect);
        root_effect.effects.push_back(make_effect(EffectType::Brightness));
        ASSERT_TRUE(broken.add_track(root_effect).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline broken;
        Track audio_root = make_track(TrackKind::Audio);
        ASSERT_TRUE(broken.add_track(audio_root).ok());
        Track effect_under_audio = make_track(TrackKind::Effect);
        effect_under_audio.parent_id = audio_root.id;
        effect_under_audio.effects.push_back(make_effect(EffectType::Brightness));
        ASSERT_TRUE(broken.add_track(effect_under_audio).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline broken;
        Track video_root = make_track(TrackKind::Video);
        ASSERT_TRUE(broken.add_track(video_root).ok());
        Track effect = make_track(TrackKind::Effect);
        effect.parent_id = video_root.id;
        effect.effects.push_back(make_effect(EffectType::ModelSegmentation));
        ASSERT_TRUE(broken.add_track(effect).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline broken;
        Track video_root = make_track(TrackKind::Video);
        ASSERT_TRUE(broken.add_track(video_root).ok());
        Track empty_effect = make_track(TrackKind::Effect);
        empty_effect.parent_id = video_root.id;
        ASSERT_TRUE(broken.add_track(empty_effect).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline broken;
        Track video_root = make_track(TrackKind::Video);
        video_root.effects.push_back(make_effect(EffectType::Brightness));
        ASSERT_TRUE(broken.add_track(video_root).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
}

TEST(TimelineTest, ValidatesNewEffectTypesInEffectTracksAndClips) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Track video = make_track(TrackKind::Video, 0, "V1");
    ASSERT_TRUE(timeline.add_track(video).ok());

    Track effect_track = make_track(TrackKind::Effect, 1, "F1");
    effect_track.parent_id = video.id;
    for (const EffectType type :
         {EffectType::Brightness, EffectType::Rotate, EffectType::Scale,
          EffectType::Grayscale, EffectType::Starlight}) {
        effect_track.effects.push_back(make_effect(type));
    }
    ASSERT_TRUE(timeline.add_track(effect_track).ok());

    Clip clip = make_clip(generate_uuid_v7(), 0, 30);
    for (const EffectType type :
         {EffectType::Rotate, EffectType::Scale, EffectType::Grayscale,
          EffectType::Starlight}) {
        clip.effects.push_back(make_effect(type));
    }
    ASSERT_TRUE(timeline.add_clip(video.id, clip).ok());

    const auto valid = timeline.validate();
    EXPECT_TRUE(valid.ok()) << valid.message();

    {
        Timeline broken;
        broken.project_frame_rate = Rational{30, 1};
        Track video_root = make_track(TrackKind::Video, 0, "V1");
        ASSERT_TRUE(broken.add_track(video_root).ok());
        Track algorithm = make_track(TrackKind::Algorithm, 1, "G1");
        algorithm.parent_id = video_root.id;
        algorithm.effects.push_back(make_effect(EffectType::Brightness));
        ASSERT_TRUE(broken.add_track(algorithm).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline broken;
        broken.project_frame_rate = Rational{30, 1};
        Track video_root = make_track(TrackKind::Video, 0, "V1");
        ASSERT_TRUE(broken.add_track(video_root).ok());
        Track algorithm = make_track(TrackKind::Algorithm, 1, "G1");
        algorithm.parent_id = video_root.id;
        algorithm.effects.push_back(make_effect(EffectType::Rotate));
        ASSERT_TRUE(broken.add_track(algorithm).ok());
        const auto status = broken.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
}

TEST(TimelineTest, RejectsParentCyclesAndDanglingParents) {
    {
        Timeline timeline;
        Track video = make_track(TrackKind::Video);
        ASSERT_TRUE(timeline.add_track(video).ok());
        Track audio = make_track(TrackKind::Audio);
        audio.parent_id = generate_uuid_v7();
        ASSERT_TRUE(timeline.add_track(audio).ok());
        const auto status = timeline.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
    }
    {
        Timeline timeline;
        Track first = make_track(TrackKind::Audio);
        Track second = make_track(TrackKind::Audio);
        first.parent_id = second.id;
        second.parent_id = first.id;
        ASSERT_TRUE(timeline.add_track(first).ok());
        ASSERT_TRUE(timeline.add_track(second).ok());
        const auto status = timeline.validate();
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
        EXPECT_NE(status.message().find("cycle"), std::string::npos);
    }
}

TEST(TimelineTest, RemovesOnlyLeafTracksWithoutChildren) {
    Timeline timeline;
    Track video = make_track(TrackKind::Video);
    ASSERT_TRUE(timeline.add_track(video).ok());
    Track audio = make_track(TrackKind::Audio);
    audio.parent_id = video.id;
    ASSERT_TRUE(timeline.add_track(audio).ok());

    const auto rejected = timeline.remove_track(video.id);
    EXPECT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.code(), base::ErrorCode::kInvalidArgument);
    EXPECT_EQ(timeline.tracks.size(), 2U);

    ASSERT_TRUE(timeline.remove_track(audio.id).ok());
    ASSERT_TRUE(timeline.remove_track(video.id).ok());
    EXPECT_TRUE(timeline.tracks.empty());
}

TEST(TimelineTest, ComputesTrackContentRangeFromClips) {
    Timeline timeline;
    timeline.project_frame_rate = Rational{30, 1};
    Track track = make_track(TrackKind::Video);
    ASSERT_TRUE(timeline.add_track(track).ok());

    const auto empty_range = timeline.track_content_range(*timeline.find_track(track.id));
    EXPECT_EQ(empty_range, (FrameRange{0, 0}));

    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 40, 15)).ok());
    ASSERT_TRUE(timeline.add_clip(track.id, make_clip(generate_uuid_v7(), 10, 20)).ok());
    const auto range = timeline.track_content_range(*timeline.find_track(track.id));
    EXPECT_EQ(range.start, 10);
    EXPECT_EQ(range.end(), 55);
    EXPECT_EQ(range.duration, 45);
}

}  // namespace
}  // namespace rookie::nle
