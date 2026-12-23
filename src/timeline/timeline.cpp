#include "timeline/timeline.h"

#include <algorithm>

namespace rookie::nle {
namespace {

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

void sort_tracks(std::vector<Track>& tracks) {
    std::stable_sort(tracks.begin(), tracks.end(), [](const Track& lhs, const Track& rhs) {
        return lhs.layer < rhs.layer;
    });
}

void sort_clips(std::vector<Clip>& clips) {
    std::stable_sort(clips.begin(), clips.end(), [](const Clip& lhs, const Clip& rhs) {
        return lhs.timeline_range.start < rhs.timeline_range.start;
    });
}

}  // namespace

Track* Timeline::find_track(const TrackId& id) {
    for (Track& track : tracks) {
        if (track.id == id) {
            return &track;
        }
    }
    return nullptr;
}

const Track* Timeline::find_track(const TrackId& id) const {
    for (const Track& track : tracks) {
        if (track.id == id) {
            return &track;
        }
    }
    return nullptr;
}

Clip* Timeline::find_clip(const ClipId& id) {
    for (Track& track : tracks) {
        for (Clip& clip : track.clips) {
            if (clip.id == id) {
                return &clip;
            }
        }
    }
    return nullptr;
}

const Clip* Timeline::find_clip(const ClipId& id) const {
    for (const Track& track : tracks) {
        for (const Clip& clip : track.clips) {
            if (clip.id == id) {
                return &clip;
            }
        }
    }
    return nullptr;
}

Track* Timeline::find_track_of_clip(const ClipId& id) {
    for (Track& track : tracks) {
        for (const Clip& clip : track.clips) {
            if (clip.id == id) {
                return &track;
            }
        }
    }
    return nullptr;
}

const Track* Timeline::find_track_of_clip(const ClipId& id) const {
    for (const Track& track : tracks) {
        for (const Clip& clip : track.clips) {
            if (clip.id == id) {
                return &track;
            }
        }
    }
    return nullptr;
}

FrameNumber Timeline::duration() const {
    FrameNumber result = 0;
    for (const Track& track : tracks) {
        for (const Clip& clip : track.clips) {
            const FrameNumber finish = clip.timeline_range.end();
            if (finish > result) {
                result = finish;
            }
        }
    }
    return result;
}

base::Status Timeline::validate_clip(const Clip& clip) const {
    if (clip.id.is_nil()) {
        return invalid("clip id is nil");
    }
    if (!clip.timeline_range.valid() || clip.timeline_range.empty()) {
        return invalid("clip timeline range is invalid");
    }
    if (!clip.source_range.valid() || clip.source_range.empty()) {
        return invalid("clip source range is invalid");
    }
    if (!clip.source_frame_rate.valid() || clip.source_frame_rate.num == 0) {
        return invalid("clip source frame rate is invalid");
    }
    if (!clip.speed.valid() || clip.speed.num == 0) {
        return invalid("clip speed is invalid");
    }
    for (const Transition& transition : clip.transitions) {
        if (transition.duration < 0) {
            return invalid("transition duration is negative");
        }
        if (transition.duration > clip.timeline_range.duration) {
            return invalid("transition exceeds clip range");
        }
    }
    for (const Effect& effect : clip.effects) {
        if (effect.id.is_nil()) {
            return invalid("effect id is nil");
        }
        if (!effect.active_range.empty()) {
            if (!effect.active_range.valid()) {
                return invalid("effect active range is invalid");
            }
            if (effect.active_range.start < clip.timeline_range.start ||
                effect.active_range.end() > clip.timeline_range.end()) {
                return invalid("effect active range exceeds clip range");
            }
        }
    }
    return base::Status::success();
}

base::Status Timeline::validate() const {
    if (!project_frame_rate.valid() || project_frame_rate.num == 0) {
        return invalid("project frame rate is invalid");
    }
    if (!resolution.valid()) {
        return invalid("project resolution is invalid");
    }
    if (audio_sample_rate <= 0) {
        return invalid("audio sample rate is invalid");
    }
    for (const Track& track : tracks) {
        if (track.id.is_nil()) {
            return invalid("track id is nil");
        }
        FrameNumber previous_end = -1;
        for (const Clip& clip : track.clips) {
            const base::Status status = validate_clip(clip);
            if (!status.ok()) {
                return status;
            }
            if (previous_end >= 0 && clip.timeline_range.start < previous_end) {
                return invalid("clips overlap on track");
            }
            previous_end = clip.timeline_range.end();
        }
    }
    return base::Status::success();
}

base::Status Timeline::add_track(Track track) {
    if (track.id.is_nil()) {
        return invalid("track id is nil");
    }
    if (find_track(track.id) != nullptr) {
        return base::Status::error(base::ErrorCode::kAlreadyExists, "track already exists");
    }
    if (track.name.empty()) {
        track.name = track.kind == TrackKind::Video
                         ? "V" + std::to_string(track.layer)
                         : (track.kind == TrackKind::Audio ? "A" + std::to_string(track.layer)
                                                           : "S" + std::to_string(track.layer));
    }
    tracks.push_back(std::move(track));
    sort_tracks(tracks);
    return base::Status::success();
}

base::Status Timeline::remove_track(const TrackId& id) {
    const auto iterator = std::find_if(tracks.begin(), tracks.end(),
                                       [&id](const Track& track) { return track.id == id; });
    if (iterator == tracks.end()) {
        return base::Status::error(base::ErrorCode::kNotFound, "track not found");
    }
    tracks.erase(iterator);
    return base::Status::success();
}

base::Status Timeline::add_clip(const TrackId& track_id, Clip clip) {
    Track* track = find_track(track_id);
    if (track == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound, "track not found");
    }
    if (find_clip(clip.id) != nullptr) {
        return base::Status::error(base::ErrorCode::kAlreadyExists, "clip already exists");
    }
    base::Status status = validate_clip(clip);
    if (!status.ok()) {
        return status;
    }
    for (const Clip& existing : track->clips) {
        if (clip.timeline_range.start < existing.timeline_range.end() &&
            existing.timeline_range.start < clip.timeline_range.end()) {
            return invalid("clip overlaps existing clip on track");
        }
    }
    track->clips.push_back(std::move(clip));
    sort_clips(track->clips);
    return base::Status::success();
}

base::Status Timeline::remove_clip(const ClipId& id) {
    for (Track& track : tracks) {
        const auto iterator =
            std::find_if(track.clips.begin(), track.clips.end(),
                         [&id](const Clip& clip) { return clip.id == id; });
        if (iterator != track.clips.end()) {
            track.clips.erase(iterator);
            return base::Status::success();
        }
    }
    return base::Status::error(base::ErrorCode::kNotFound, "clip not found");
}

}  // namespace rookie::nle
