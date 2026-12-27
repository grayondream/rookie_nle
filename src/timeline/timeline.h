#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "core/clip_flags.h"
#include "error/status.h"
#include "timeline/effect.h"
#include "timeline/media.h"

namespace rookie::nle {

struct Clip {
    ClipId id{};
    std::string name{};
    ClipSource source{MediaRef{}};
    Rational source_frame_rate{30, 1};
    FrameRange source_range{0, 0};
    FrameRange timeline_range{0, 0};
    Rational speed{1, 1};
    std::vector<Effect> effects{};
    std::vector<Transition> transitions{};
    ClipFlags flags{};

    [[nodiscard]] const MediaRef* media_source() const {
        return std::get_if<MediaRef>(&source);
    }

    [[nodiscard]] const NestedTimeline* nested_source() const {
        return std::get_if<NestedTimeline>(&source);
    }

    [[nodiscard]] bool is_nested() const {
        return nested_source() != nullptr;
    }

    bool operator==(const Clip&) const noexcept = default;
};

struct Track {
    TrackId id{};
    TrackKind kind{TrackKind::Video};
    int layer{0};
    std::optional<TrackId> parent_id{};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<TrackId> linked_track_id{};
    std::vector<Clip> clips{};
    std::vector<Effect> effects{};
    bool enabled{true};
    bool locked{false};
    bool muted{false};
    bool solo{false};
    std::string name{};

    bool operator==(const Track&) const noexcept = default;
};

struct Timeline {
    TimelineId id{};
    std::string project_name{};
    Rational project_frame_rate{30, 1};
    Resolution resolution{1920, 1080};
    int audio_sample_rate{48000};
    std::vector<Track> tracks{};
    TimelineVersion version{0};

    [[nodiscard]] Track* find_track(const TrackId& id);
    [[nodiscard]] const Track* find_track(const TrackId& id) const;
    [[nodiscard]] Clip* find_clip(const ClipId& id);
    [[nodiscard]] const Clip* find_clip(const ClipId& id) const;
    [[nodiscard]] Track* find_track_of_clip(const ClipId& id);
    [[nodiscard]] const Track* find_track_of_clip(const ClipId& id) const;
    [[nodiscard]] FrameNumber duration() const;
    [[nodiscard]] std::vector<const Track*> track_children(const TrackId& id) const;
    [[nodiscard]] FrameRange track_content_range(const Track& track) const;
    [[nodiscard]] base::Status validate() const;

    base::Status add_track(Track track);
    base::Status remove_track(const TrackId& id);
    base::Status add_clip(const TrackId& track_id, Clip clip);
    base::Status remove_clip(const ClipId& id);
    base::Status validate_clip(const Clip& clip) const;

    [[nodiscard]] std::shared_ptr<Timeline> clone() const {
        return std::make_shared<Timeline>(*this);
    }

    bool operator==(const Timeline&) const noexcept = default;
};

}  // namespace rookie::nle
