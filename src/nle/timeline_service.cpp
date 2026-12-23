#include "nle/services.h"

#include <algorithm>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "algorithm/algorithm_registry.h"
#include "nle/session_impl.h"

namespace rookie::nle {
namespace {

ParamSetSnapshot snapshot_params(const ParamSet& params) {
    ParamSetSnapshot snapshot;
    snapshot.constants = params.constants;
    for (const auto& [name, track] : params.tracks) {
        std::vector<KeyframeSnapshot> keys;
        keys.reserve(track.keys.size());
        for (const Keyframe& key : track.keys) {
            keys.push_back(KeyframeSnapshot{key.time, key.value, key.interp});
        }
        snapshot.tracks.emplace(name, std::move(keys));
    }
    return snapshot;
}

std::string effect_name(EffectType type) {
    auto descriptor = effect_descriptor(type);
    if (descriptor.ok()) {
        return descriptor.value().name;
    }
    return "Effect";
}

std::string clip_display_name(
    const Clip& clip, const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets) {
    if (!clip.name.empty()) {
        return clip.name;
    }
    if (const MediaRef* media = clip.media_source()) {
        const MediaId id = media->media_id.is_nil()
                               ? derive_uuid(session.project_id, "media:" + media->path, 0)
                               : media->media_id;
        const auto iterator = assets.find(id);
        if (iterator != assets.end() && !iterator->second.display_name.empty()) {
            return iterator->second.display_name;
        }
        const std::filesystem::path path(media->path);
        if (!path.filename().empty()) {
            return path.filename().string();
        }
    }
    return "Clip";
}

MediaId media_snapshot_id(
    const MediaRef& media, const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets) {
    if (!media.media_id.is_nil()) {
        return media.media_id;
    }
    for (const auto& [id, asset] : assets) {
        if (asset.media.path == media.path) {
            return id;
        }
    }
    return derive_uuid(session.project_id, "media:" + media.path, 0);
}

TimelineSnapshot build_snapshot(const NleSessionImpl& session, const Timeline& timeline,
                                TimelineVersion version) {
    std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash> assets;
    for (const StoredMediaAsset& asset : session.media_assets_snapshot()) {
        assets[asset.id] = asset;
    }
    TimelineSnapshot snapshot;
    snapshot.id = timeline.id;
    snapshot.version = version;
    snapshot.frame_rate = timeline.project_frame_rate;
    snapshot.duration = timeline.duration();

    std::vector<const Track*> ordered;
    ordered.reserve(timeline.tracks.size());
    for (const Track& track : timeline.tracks) {
        ordered.push_back(&track);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const Track* lhs, const Track* rhs) {
        return lhs->layer > rhs->layer;
    });

    int index = 0;
    for (const Track* track : ordered) {
        TrackSnapshot track_snapshot;
        track_snapshot.id = track->id;
        track_snapshot.kind = track->kind;
        track_snapshot.index = index++;
        track_snapshot.layer = track->layer;
        track_snapshot.name = track->name;
        track_snapshot.enabled = track->enabled;
        track_snapshot.locked = track->locked;
        track_snapshot.muted = track->muted;
        track_snapshot.solo = track->solo;
        for (const Clip& clip : track->clips) {
            ClipSnapshot clip_snapshot;
            clip_snapshot.id = clip.id;
            clip_snapshot.track_id = track->id;
            clip_snapshot.name = clip_display_name(clip, session, assets);
            if (const MediaRef* media = clip.media_source()) {
                clip_snapshot.source = MediaClipSource{media_snapshot_id(*media, session, assets)};
            } else if (const NestedTimeline* nested = clip.nested_source()) {
                clip_snapshot.source = NestedClipSource{nested->inner};
            }
            clip_snapshot.timeline_range = clip.timeline_range;
            clip_snapshot.source_range = clip.source_range;
            clip_snapshot.speed = clip.speed;
            clip_snapshot.flags = clip.flags;
            for (const Effect& effect : clip.effects) {
                EffectSnapshot effect_snapshot;
                effect_snapshot.id = effect.id;
                effect_snapshot.type = effect.type;
                effect_snapshot.display_name = effect_name(effect.type);
                effect_snapshot.active_range = effect.active_range.empty()
                                                   ? clip.timeline_range
                                                   : effect.active_range;
                effect_snapshot.params = snapshot_params(effect.params);
                clip_snapshot.effects.push_back(std::move(effect_snapshot));
            }
            for (const Transition& transition : clip.transitions) {
                TransitionSnapshot transition_snapshot;
                transition_snapshot.id = transition.id;
                transition_snapshot.boundary = transition.boundary;
                transition_snapshot.kind = transition.kind;
                transition_snapshot.duration = transition.duration;
                transition_snapshot.params = snapshot_params(transition.params);
                clip_snapshot.transitions.push_back(std::move(transition_snapshot));
            }
            track_snapshot.clips.push_back(std::move(clip_snapshot));
        }
        snapshot.tracks.push_back(std::move(track_snapshot));
    }
    return snapshot;
}

TimelineLayout build_layout(const Timeline& timeline, const LayoutQuery& query,
                            TimelineVersion version, bool preview) {
    TimelineLayout layout;
    layout.version = version;
    layout.preview = preview;
    layout.frame_rate = timeline.project_frame_rate;

    std::vector<const Track*> ordered;
    ordered.reserve(timeline.tracks.size());
    for (const Track& track : timeline.tracks) {
        ordered.push_back(&track);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const Track* lhs, const Track* rhs) {
        return lhs->layer > rhs->layer;
    });
    int index = 0;
    for (const Track* track : ordered) {
        const int row_index = index++;
        if (!track->enabled && !query.include_hidden_tracks) {
            continue;
        }
        TrackLayoutRow row;
        row.track_id = track->id;
        row.index = row_index;
        for (std::size_t clip_index = 0; clip_index < track->clips.size(); ++clip_index) {
            const Clip& clip = track->clips[clip_index];
            FrameRange effective = clip.timeline_range;
            if (query.visible_range.has_value()) {
                const auto overlap = clip.timeline_range.intersect(*query.visible_range);
                if (!overlap.has_value()) {
                    continue;
                }
                effective = *overlap;
            }
            ClipLayoutSpan span;
            span.clip_id = clip.id;
            span.timeline_range = clip.timeline_range;
            span.effective_range = effective;
            span.trim_min_range =
                FrameRange{clip.timeline_range.start,
                           std::min<FrameNumber>(1, clip.timeline_range.duration)};
            const FrameNumber previous_end =
                clip_index > 0 ? track->clips[clip_index - 1].timeline_range.end() : 0;
            const FrameNumber next_start =
                clip_index + 1 < track->clips.size()
                    ? track->clips[clip_index + 1].timeline_range.start
                    : clip.timeline_range.end();
            const FrameNumber left_handle =
                clip.media_source() != nullptr ? clip.source_range.start : 0;
            const FrameNumber max_start =
                std::max(previous_end, clip.timeline_range.start - left_handle);
            span.trim_max_range =
                FrameRange{max_start, next_start - max_start};
            for (const Transition& transition : clip.transitions) {
                TransitionLayoutSpan transition_span;
                transition_span.transition_id = transition.id;
                bool active = false;
                if (transition.boundary == Boundary::In) {
                    transition_span.timeline_range =
                        FrameRange{clip.timeline_range.start, transition.duration};
                    active = clip_index > 0 &&
                             track->clips[clip_index - 1].timeline_range.end() ==
                                 clip.timeline_range.start;
                } else {
                    transition_span.timeline_range =
                        FrameRange{std::max<FrameNumber>(
                                       0, clip.timeline_range.end() - transition.duration),
                                   transition.duration};
                    active = clip_index + 1 < track->clips.size() &&
                             track->clips[clip_index + 1].timeline_range.start ==
                                 clip.timeline_range.end();
                }
                transition_span.active = active && transition.duration > 0;
                span.transitions.push_back(transition_span);
            }
            row.clips.push_back(std::move(span));
        }
        layout.rows.push_back(std::move(row));
    }
    return layout;
}

FrameComposition build_frame_composition(const Timeline& timeline, FrameNumber frame) {
    FrameComposition composition;
    composition.frame = frame;

    bool any_video_solo = false;
    bool any_audio_solo = false;
    for (const Track& track : timeline.tracks) {
        if (!track.enabled || !track.solo) {
            continue;
        }
        if (track.kind == TrackKind::Video) {
            any_video_solo = true;
        } else if (track.kind == TrackKind::Audio) {
            any_audio_solo = true;
        }
    }

    std::vector<const Track*> ordered;
    ordered.reserve(timeline.tracks.size());
    for (const Track& track : timeline.tracks) {
        ordered.push_back(&track);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const Track* lhs, const Track* rhs) {
        return lhs->layer < rhs->layer;
    });

    for (const Track* track : ordered) {
        if (!track->enabled) {
            continue;
        }
        if (track->kind == TrackKind::Video) {
            if (any_video_solo && !track->solo) {
                continue;
            }
            const std::vector<Clip>& clips = track->clips;
            bool handled = false;
            for (std::size_t index = 0; index + 1 < clips.size(); ++index) {
                const Clip& left = clips[index];
                const Clip& right = clips[index + 1];
                if (left.timeline_range.end() != right.timeline_range.start) {
                    continue;
                }
                const Transition* selected = nullptr;
                for (const Transition& transition : left.transitions) {
                    if (transition.boundary == Boundary::Out && transition.duration > 0) {
                        selected = &transition;
                        break;
                    }
                }
                if (selected == nullptr) {
                    for (const Transition& transition : right.transitions) {
                        if (transition.boundary == Boundary::In && transition.duration > 0) {
                            selected = &transition;
                            break;
                        }
                    }
                }
                if (selected == nullptr) {
                    continue;
                }
                const FrameRange mix{std::max<FrameNumber>(0,
                                                           left.timeline_range.end() -
                                                               selected->duration),
                                     selected->duration};
                if (!mix.contains(frame)) {
                    continue;
                }
                const float progress =
                    static_cast<float>(frame - mix.start) /
                    static_cast<float>(std::max<FrameNumber>(1, mix.duration));
                LayerInput left_input;
                left_input.clip_id = left.id;
                left_input.track_id = track->id;
                left_input.layer = track->layer;
                left_input.effective_range = left.timeline_range;
                left_input.transition_id = selected->id;
                left_input.other_clip_id = right.id;
                left_input.transition_progress = progress;
                LayerInput right_input;
                right_input.clip_id = right.id;
                right_input.track_id = track->id;
                right_input.layer = track->layer;
                right_input.effective_range = right.timeline_range;
                right_input.transition_id = selected->id;
                right_input.other_clip_id = left.id;
                right_input.transition_progress = progress;
                composition.video_layers.push_back(std::move(left_input));
                composition.video_layers.push_back(std::move(right_input));
                handled = true;
                break;
            }
            if (!handled) {
                for (const Clip& clip : clips) {
                    if (!clip.timeline_range.contains(frame)) {
                        continue;
                    }
                    LayerInput input;
                    input.clip_id = clip.id;
                    input.track_id = track->id;
                    input.layer = track->layer;
                    input.effective_range = clip.timeline_range;
                    composition.video_layers.push_back(std::move(input));
                    break;
                }
            }
        } else if (track->kind == TrackKind::Audio) {
            if (any_audio_solo && !track->solo) {
                continue;
            }
            if (track->muted) {
                continue;
            }
            for (const Clip& clip : track->clips) {
                if (!clip.timeline_range.contains(frame)) {
                    continue;
                }
                AudioInput input;
                input.clip_id = clip.id;
                input.track_id = track->id;
                input.layer = track->layer;
                input.effective_range = clip.timeline_range;
                input.gain = 1.0F;
                composition.audio_layers.push_back(std::move(input));
                break;
            }
        }
    }
    std::stable_sort(composition.video_layers.begin(), composition.video_layers.end(),
                     [](const LayerInput& lhs, const LayerInput& rhs) {
                         return lhs.layer < rhs.layer;
                     });
    std::stable_sort(composition.audio_layers.begin(), composition.audio_layers.end(),
                     [](const AudioInput& lhs, const AudioInput& rhs) {
                         return lhs.layer < rhs.layer;
                     });
    return composition;
}

}  // namespace

TimelineService::~TimelineService() = default;

base::Result<TimelineSnapshot> TimelineService::snapshot() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    auto snapshot = session_->formal_snapshot();
    return build_snapshot(*session_, *snapshot, snapshot->version);
}

base::Result<TimelineSnapshot> TimelineService::preview_snapshot() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (!session_->preview_active_ || session_->preview_session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "no active preview transaction");
    }
    return build_snapshot(*session_, session_->preview_session_->timeline(),
                          session_->preview_base_version_);
}

base::Result<TimelineLayout> TimelineService::layout(const LayoutQuery& query) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (query.visible_range.has_value() &&
        (!query.visible_range->valid() || query.visible_range->empty())) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "layout visible range is invalid");
    }
    const Timeline* timeline = session_->displayed_timeline();
    const bool preview = session_->preview_active_;
    const TimelineVersion version =
        preview ? session_->preview_base_version_ : session_->edit_session.version();
    return build_layout(*timeline, query, version, preview);
}

base::Result<FrameComposition> TimelineService::query_frame(FrameNumber frame) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (frame < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "frame number cannot be negative");
    }
    return build_frame_composition(*session_->displayed_timeline(), frame);
}

base::Result<std::vector<FrameNumber>> TimelineService::snap_points(FrameRange range) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (!range.valid()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "snap point range is invalid");
    }
    if (range.empty()) {
        return std::vector<FrameNumber>{};
    }
    const Timeline& timeline = *session_->displayed_timeline();
    std::set<FrameNumber> points;
    const auto add = [&points, &range](FrameNumber point) {
        if (point >= range.start && point <= range.end()) {
            points.insert(point);
        }
    };
    for (const Track& track : timeline.tracks) {
        for (const Clip& clip : track.clips) {
            add(clip.timeline_range.start);
            add(clip.timeline_range.end());
            for (const Transition& transition : clip.transitions) {
                if (transition.boundary == Boundary::In) {
                    add(clip.timeline_range.start + transition.duration);
                } else {
                    add(std::max<FrameNumber>(
                        0, clip.timeline_range.end() - transition.duration));
                }
            }
            for (const Effect& effect : clip.effects) {
                if (!effect.active_range.empty()) {
                    add(effect.active_range.start);
                    add(effect.active_range.end());
                }
            }
        }
    }
    return std::vector<FrameNumber>(points.begin(), points.end());
}

}  // namespace rookie::nle
