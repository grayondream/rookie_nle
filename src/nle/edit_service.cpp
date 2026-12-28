#include "nle/services.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

#include "algorithm/algorithm_registry.h"
#include "nle/session_impl.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {
namespace {

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

base::Status not_found(std::string message) {
    return base::Status::error(base::ErrorCode::kNotFound, std::move(message));
}

bool same_settings(const ProjectSettings& lhs, const ProjectSettings& rhs) {
    return lhs.name == rhs.name && lhs.frame_rate == rhs.frame_rate &&
           lhs.resolution == rhs.resolution &&
           lhs.audio_sample_rate == rhs.audio_sample_rate;
}

void emit_project_changed(NleSessionImpl& session, std::string message) {
    Event event;
    event.kind = EventKind::ProjectChanged;
    event.timeline_version = session.edit_session.version();
    event.affected = {session.project_id};
    event.message = std::move(message);
    session.events->emit_event(std::move(event));
}

std::optional<StoredMediaAsset> find_media_asset(const NleSessionImpl& session, MediaId id) {
    const std::lock_guard<std::mutex> lock(session.state_mutex);
    const auto iterator = session.media_library.find(id);
    if (iterator == session.media_library.end()) {
        return std::nullopt;
    }
    return iterator->second;
}

bool param_matches(const ParamDescriptor& descriptor, const ParamValue& value) {
    switch (descriptor.type) {
        case ParamValueType::Int:
            return std::holds_alternative<std::int64_t>(value);
        case ParamValueType::Float:
            return std::holds_alternative<float>(value);
        case ParamValueType::Bool:
            return std::holds_alternative<bool>(value);
        case ParamValueType::String:
            return std::holds_alternative<std::string>(value);
    }
    return false;
}

base::Status validate_param_value(const ParamDescriptor& descriptor, const ParamValue& value) {
    if (!param_matches(descriptor, value)) {
        return invalid("parameter type mismatch: " + descriptor.id);
    }
    double number = 0.0;
    bool has_number = false;
    if (const auto* float_value = std::get_if<float>(&value); float_value != nullptr) {
        number = static_cast<double>(*float_value);
        has_number = true;
    } else if (const auto* int_value = std::get_if<std::int64_t>(&value);
               int_value != nullptr) {
        number = static_cast<double>(*int_value);
        has_number = true;
    }
    if (has_number) {
        if (descriptor.min.has_value() && number < *descriptor.min) {
            return invalid("parameter value is below minimum: " + descriptor.id);
        }
        if (descriptor.max.has_value() && number > *descriptor.max) {
            return invalid("parameter value is above maximum: " + descriptor.id);
        }
    }
    return base::Status::success();
}

base::Result<ParamDescriptor> find_param(const std::vector<ParamDescriptor>& params,
                                          const std::string& name) {
    const auto iterator = std::find_if(
        params.begin(), params.end(),
        [&name](const ParamDescriptor& param) { return param.id == name; });
    if (iterator == params.end()) {
        return not_found("parameter is not registered: " + name);
    }
    return *iterator;
}

template <typename Descriptor>
base::Status apply_effect_params(const Descriptor& descriptor, ParamSet& params,
                                 const std::map<std::string, ParamValue>& values) {
    for (const auto& [name, value] : values) {
        auto param = find_param(descriptor.params, name);
        if (!param.ok()) {
            return param.status();
        }
        const base::Status valid = validate_param_value(param.value(), value);
        if (!valid.ok()) {
            return valid;
        }
        params.set(name, value);
    }
    return base::Status::success();
}

bool is_effect_track_kind(TrackKind kind) {
    return kind == TrackKind::Effect || kind == TrackKind::Algorithm;
}

bool track_effect_type_allowed(TrackKind kind, EffectType type) {
    if (kind == TrackKind::Effect) {
        switch (type) {
            case EffectType::Brightness:
            case EffectType::Contrast:
            case EffectType::Saturation:
            case EffectType::Invert:
            case EffectType::Blur:
            case EffectType::ColorConvert:
            case EffectType::Scale:
            case EffectType::Custom:
            case EffectType::Sticker:
            case EffectType::Rotate:
            case EffectType::Grayscale:
            case EffectType::Starlight:
                return true;
            case EffectType::ModelSegmentation:
            case EffectType::ModelGeneric:
                return false;
        }
        return false;
    }
    if (kind == TrackKind::Algorithm) {
        return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
    }
    return false;
}

void collect_descendant_tracks_postorder(const Timeline& timeline, const TrackId& id,
                                         std::vector<TrackId>& out) {
    const std::vector<const Track*> children = timeline.track_children(id);
    for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator) {
        collect_descendant_tracks_postorder(timeline, (*iterator)->id, out);
        out.push_back((*iterator)->id);
    }
}

void collect_descendant_track_ids(const Timeline& timeline, const TrackId& id,
                                  std::vector<TrackId>& out) {
    for (const Track* child : timeline.track_children(id)) {
        out.push_back(child->id);
        collect_descendant_track_ids(timeline, child->id, out);
    }
}

void append_track_subtree_affected(const Timeline& timeline, const TrackId& id,
                                   std::vector<UUID128>& affected) {
    affected.push_back(id);
    collect_descendant_track_ids(timeline, id, affected);
}

const Track* find_linked_audio_track(const Timeline& timeline, const TrackId& video_track_id) {
    for (const Track& candidate : timeline.tracks) {
        if (candidate.kind == TrackKind::Audio &&
            candidate.parent_id.has_value() &&
            *candidate.parent_id == video_track_id &&
            candidate.link_state == TrackLinkState::Linked) {
            return &candidate;
        }
    }
    return nullptr;
}

bool same_clip_media(const Clip& lhs, const Clip& rhs) {
    const MediaRef* left_media = lhs.media_source();
    const MediaRef* right_media = rhs.media_source();
    if (left_media != nullptr && right_media != nullptr) {
        return *left_media == *right_media;
    }
    if (left_media == nullptr && right_media == nullptr) {
        const NestedTimeline* left_nested = lhs.nested_source();
        const NestedTimeline* right_nested = rhs.nested_source();
        return left_nested != nullptr && right_nested != nullptr &&
               *left_nested == *right_nested;
    }
    return false;
}

struct LinkedAudioMatch {
    const Clip* clip{nullptr};
    const Track* track{nullptr};
};

LinkedAudioMatch find_matching_linked_audio_clip(const Timeline& timeline,
                                                 const Track& video_track,
                                                 const Clip& video_clip) {
    if (video_track.kind != TrackKind::Video) {
        return {};
    }
    LinkedAudioMatch exact_media{};
    LinkedAudioMatch exact_range{};
    LinkedAudioMatch fallback{};
    for (const Track& candidate_track : timeline.tracks) {
        if (candidate_track.kind != TrackKind::Audio ||
            !candidate_track.parent_id.has_value() ||
            *candidate_track.parent_id != video_track.id ||
            candidate_track.link_state != TrackLinkState::Linked) {
            continue;
        }
        for (const Clip& candidate : candidate_track.clips) {
            const bool media_same = same_clip_media(candidate, video_clip);
            const bool range_same = candidate.timeline_range == video_clip.timeline_range;
            if (range_same && media_same && exact_media.clip == nullptr) {
                exact_media = LinkedAudioMatch{&candidate, &candidate_track};
            } else if (range_same && exact_range.clip == nullptr) {
                exact_range = LinkedAudioMatch{&candidate, &candidate_track};
            } else if (fallback.clip == nullptr && media_same &&
                       candidate.source_range == video_clip.source_range &&
                       candidate.timeline_range.start == video_clip.timeline_range.start) {
                fallback = LinkedAudioMatch{&candidate, &candidate_track};
            }
        }
    }
    if (exact_media.clip != nullptr) {
        return exact_media;
    }
    if (exact_range.clip != nullptr) {
        return exact_range;
    }
    return fallback;
}

Clip copy_clip_with_new_ids(const Clip& source, FrameNumber new_start, bool copy_effects,
                            bool copy_transitions) {
    Clip copied = source;
    copied.id = generate_uuid_v7();
    const FrameNumber delta = new_start - source.timeline_range.start;
    copied.timeline_range.start = new_start;
    if (!copy_effects) {
        copied.effects.clear();
    } else {
        for (Effect& effect : copied.effects) {
            effect.id = generate_uuid_v7();
            if (!effect.active_range.empty()) {
                effect.active_range.start += delta;
            }
            for (auto& entry : effect.params.tracks) {
                for (Keyframe& key : entry.second.keys) {
                    key.time += delta;
                }
            }
        }
    }
    if (!copy_transitions) {
        copied.transitions.clear();
    } else {
        for (Transition& transition : copied.transitions) {
            transition.id = generate_uuid_v7();
        }
    }
    return copied;
}

void append_clip_detail_ids(const Clip& clip, std::vector<UUID128>& out) {
    for (const Effect& effect : clip.effects) {
        out.push_back(effect.id);
    }
    for (const Transition& transition : clip.transitions) {
        out.push_back(transition.id);
    }
}

base::Status validate_split_clip(const Timeline& timeline, const Clip& clip,
                                 FrameNumber frame) {
    if (!clip.timeline_range.contains(frame) || frame == clip.timeline_range.start) {
        return invalid("split frame must be strictly inside clip");
    }
    if (!clip.media_source() || clip.speed.num == 0) {
        return invalid("clip cannot be split");
    }
    const FrameNumber source_split = map_clip_frame(clip, timeline.project_frame_rate, frame);
    if (source_split <= clip.source_range.start ||
        source_split >= clip.source_range.end()) {
        return invalid("split source boundary is outside clip source range");
    }
    return base::Status::success();
}

base::Status translate_impl(const NleSessionImpl& session, const Timeline& timeline,
                            const EditCommand& command, std::vector<PrimitiveEditCommand>& out,
                            std::vector<UUID128>& affected) {
    return std::visit(
        [&](const auto& item) -> base::Status {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, AddTrackCommand>) {
                Track track;
                track.id = generate_uuid_v7();
                track.kind = item.kind;
                track.layer = item.layer;
                track.name = item.name;
                if (item.kind == TrackKind::Effect ||
                    item.kind == TrackKind::Algorithm) {
                    if (!item.parent.has_value()) {
                        return invalid("effect track requires a video parent");
                    }
                    const Track* parent = timeline.find_track(*item.parent);
                    if (parent == nullptr) {
                        return not_found("parent track not found");
                    }
                    if (parent->kind != TrackKind::Video) {
                        return invalid("effect track parent must be a video track");
                    }
                    if (!item.effect_type.has_value()) {
                        return invalid("effect track requires an effect type");
                    }
                    if (!track_effect_type_allowed(item.kind, *item.effect_type)) {
                        return invalid("effect type is not allowed for track kind");
                    }
                    auto effect = make_default_effect(*item.effect_type, generate_uuid_v7(),
                                                      item.active_range);
                    if (!effect.ok()) {
                        return effect.status();
                    }
                    auto descriptor = effect_descriptor(*item.effect_type);
                    if (!descriptor.ok()) {
                        return descriptor.status();
                    }
                    const base::Status status = apply_effect_params(
                        descriptor.value(), effect.value().params, item.params);
                    if (!status.ok()) {
                        return status;
                    }
                    track.parent_id = *item.parent;
                    track.effects.push_back(effect.value());
                    const EffectId effect_id = effect.value().id;
                    out.push_back(make_add_track(std::move(track)));
                    affected.push_back(out.back().target);
                    affected.push_back(effect_id);
                    return base::Status::success();
                }
                if (item.effect_type.has_value()) {
                    return invalid("effect type requires an effect or algorithm track");
                }
                if (!item.params.empty() || item.active_range != FrameRange{}) {
                    return invalid("effect params require an effect or algorithm track");
                }
                if (item.parent.has_value()) {
                    const Track* parent = timeline.find_track(*item.parent);
                    if (parent == nullptr) {
                        return not_found("parent track not found");
                    }
                    if (item.kind != TrackKind::Audio ||
                        parent->kind != TrackKind::Video) {
                        return invalid("track cannot have the requested parent");
                    }
                    track.parent_id = *item.parent;
                    track.link_state = TrackLinkState::Linked;
                    track.linked_track_id = *item.parent;
                }
                out.push_back(make_add_track(std::move(track)));
                affected.push_back(out.back().target);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackCommand>) {
                if (timeline.find_track(item.track) == nullptr) {
                    return not_found("track not found");
                }
                std::vector<TrackId> descendants;
                collect_descendant_tracks_postorder(timeline, item.track, descendants);
                std::vector<TrackId> removed_ids = descendants;
                removed_ids.push_back(item.track);
                for (const TrackId& id : descendants) {
                    out.push_back(make_remove_track(id));
                    affected.push_back(id);
                }
                for (const Track& track : timeline.tracks) {
                    if (std::find(removed_ids.begin(), removed_ids.end(), track.id) !=
                        removed_ids.end()) {
                        continue;
                    }
                    if (!track.linked_track_id.has_value()) {
                        continue;
                    }
                    if (std::find(removed_ids.begin(), removed_ids.end(),
                                  *track.linked_track_id) == removed_ids.end()) {
                        continue;
                    }
                    out.push_back(make_set_track_parent(track.id, track.parent_id,
                                                        TrackLinkState::None,
                                                        std::nullopt));
                    affected.push_back(track.id);
                }
                out.push_back(make_remove_track(item.track));
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveTrackCommand>) {
                const Track* moving = timeline.find_track(item.track);
                if (moving == nullptr) {
                    return not_found("track not found");
                }
                std::vector<const Track*> siblings;
                for (const Track& track : timeline.tracks) {
                    if (track.parent_id == moving->parent_id) {
                        siblings.push_back(&track);
                    }
                }
                std::stable_sort(siblings.begin(), siblings.end(),
                                 [](const Track* lhs, const Track* rhs) {
                                     return lhs->layer > rhs->layer;
                                 });
                const int count = static_cast<int>(siblings.size());
                if (item.index < 0 || item.index >= count) {
                    return invalid("track index is out of range");
                }
                const auto position =
                    std::find_if(siblings.begin(), siblings.end(),
                                 [&item](const Track* track) {
                                     return track->id == item.track;
                                 });
                if (position == siblings.end()) {
                    return not_found("track not found");
                }
                siblings.erase(position);
                siblings.insert(siblings.begin() + item.index, moving);
                append_track_subtree_affected(timeline, item.track, affected);
                for (int index = 0; index < count; ++index) {
                    const int layer = count - 1 - index;
                    const Track* sibling = siblings[static_cast<std::size_t>(index)];
                    if (sibling->layer != layer) {
                        out.push_back(make_set_track_layer(sibling->id, layer));
                        if (sibling->id != item.track) {
                            affected.push_back(sibling->id);
                        }
                    }
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEnabledCommand>) {
                out.push_back(make_set_track_enabled(item.track, item.enabled));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackLockedCommand>) {
                out.push_back(make_set_track_locked(item.track, item.locked));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackMutedCommand>) {
                out.push_back(make_set_track_muted(item.track, item.muted));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackSoloCommand>) {
                out.push_back(make_set_track_solo(item.track, item.solo));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RenameTrackCommand>) {
                out.push_back(make_set_track_name(item.track, item.name));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, DetachAudioTrackCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (track->kind != TrackKind::Audio) {
                    return invalid("detach requires an audio track");
                }
                if (!track->parent_id.has_value() ||
                    track->link_state != TrackLinkState::Linked) {
                    return invalid("audio track is not linked to a video track");
                }
                const Track* parent = timeline.find_track(*track->parent_id);
                if (parent == nullptr || parent->kind != TrackKind::Video) {
                    return invalid("linked audio parent must be a video track");
                }
                out.push_back(make_set_track_parent(
                    item.track, std::nullopt, TrackLinkState::Detached,
                    std::optional<UUID128>{*track->parent_id}));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AttachAudioTrackCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (track->kind != TrackKind::Audio) {
                    return invalid("attach requires an audio track");
                }
                const Track* video = timeline.find_track(item.video_track);
                if (video == nullptr) {
                    return not_found("video track not found");
                }
                if (video->kind != TrackKind::Video) {
                    return invalid("attach target must be a video track");
                }
                out.push_back(make_set_track_parent(
                    item.track, item.video_track, TrackLinkState::Linked,
                    std::optional<UUID128>{item.video_track}));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, InsertClipCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!item.timeline_range.valid() || item.timeline_range.empty()) {
                    return invalid("clip timeline range is invalid or empty");
                }
                Clip clip;
                clip.id = generate_uuid_v7();
                std::string fallback_name = "Clip";
                bool has_audio = false;
                if (item.nested_timeline.has_value()) {
                    clip.source = NestedTimeline{*item.nested_timeline};
                    clip.source_frame_rate = timeline.project_frame_rate;
                } else {
                    if (item.media.is_nil()) {
                        return invalid("clip media id is nil");
                    }
                    const auto asset = find_media_asset(session, item.media);
                    if (!asset.has_value()) {
                        return not_found("media asset not found");
                    }
                    MediaRef media = asset->media;
                    media.media_id = asset->id;
                    clip.source = media;
                    clip.source_frame_rate = asset->frame_rate.valid() &&
                                                     asset->frame_rate.num > 0
                                                 ? asset->frame_rate
                                                 : timeline.project_frame_rate;
                    if (!asset->display_name.empty()) {
                        fallback_name = asset->display_name;
                    }
                    has_audio = asset->sample_rate > 0;
                }
                if (item.name.empty()) {
                    clip.name = fallback_name;
                } else {
                    clip.name = item.name;
                }
                clip.timeline_range = item.timeline_range;
                clip.source_range = item.source_range;
                if (clip.source_range.empty()) {
                    clip.source_range = FrameRange{0, item.timeline_range.duration};
                }
                if (!item.speed.valid() || item.speed.num == 0) {
                    return invalid("clip speed is invalid");
                }
                clip.speed = item.speed;
                const bool create_linked_audio =
                    item.link_audio && track->kind == TrackKind::Video && has_audio &&
                    !item.nested_timeline.has_value();
                Clip audio_clip;
                if (create_linked_audio) {
                    audio_clip.id = generate_uuid_v7();
                    audio_clip.name = clip.name;
                    audio_clip.source = clip.source;
                    audio_clip.source_frame_rate = clip.source_frame_rate;
                    audio_clip.source_range = clip.source_range;
                    audio_clip.timeline_range = clip.timeline_range;
                    audio_clip.speed = clip.speed;
                }
                out.push_back(make_add_clip(item.track, std::move(clip)));
                affected.push_back(out.back().target);
                if (create_linked_audio) {
                    const Track* existing_audio = nullptr;
                    for (const Track& candidate : timeline.tracks) {
                        if (candidate.kind == TrackKind::Audio &&
                            candidate.parent_id.has_value() &&
                            *candidate.parent_id == item.track &&
                            candidate.link_state == TrackLinkState::Linked) {
                            existing_audio = &candidate;
                            break;
                        }
                    }
                    TrackId audio_track_id{};
                    if (existing_audio != nullptr) {
                        audio_track_id = existing_audio->id;
                    } else {
                        Track audio;
                        audio.id = generate_uuid_v7();
                        audio.kind = TrackKind::Audio;
                        audio.layer = 0;
                        audio.parent_id = item.track;
                        audio.link_state = TrackLinkState::Linked;
                        audio.linked_track_id = item.track;
                        out.push_back(make_add_track(std::move(audio)));
                        audio_track_id = out.back().target;
                        affected.push_back(audio_track_id);
                    }
                    const ClipId audio_clip_id = audio_clip.id;
                    out.push_back(make_add_clip(audio_track_id, std::move(audio_clip)));
                    affected.push_back(audio_clip_id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                const FrameNumber removed_duration = clip->timeline_range.duration;
                const FrameNumber removed_end = clip->timeline_range.end();
                std::vector<std::pair<ClipId, FrameNumber>> later;
                if (item.ripple) {
                    for (const Clip& candidate : track->clips) {
                        if (candidate.id != item.clip &&
                            candidate.timeline_range.start >= removed_end) {
                            later.emplace_back(
                                candidate.id,
                                candidate.timeline_range.start - removed_duration);
                        }
                    }
                }
                out.push_back(make_remove_clip(item.clip));
                affected.push_back(item.clip);
                for (const auto& [id, start] : later) {
                    out.push_back(make_move_clip(id, start));
                    affected.push_back(id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                if (item.start < 0) {
                    return invalid("move target frame is negative");
                }
                const FrameNumber delta = item.start - clip->timeline_range.start;
                LinkedAudioMatch audio_match{};
                if (track->kind == TrackKind::Video) {
                    audio_match = find_matching_linked_audio_clip(timeline, *track, *clip);
                }
                if (audio_match.clip != nullptr) {
                    const FrameNumber audio_start =
                        audio_match.clip->timeline_range.start + delta;
                    if (audio_start < 0) {
                        return invalid("move target frame is negative");
                    }
                    out.push_back(make_move_clip(item.clip, item.start));
                    out.push_back(make_move_clip(audio_match.clip->id, audio_start));
                    affected.push_back(item.clip);
                    affected.push_back(audio_match.clip->id);
                    return base::Status::success();
                }
                out.push_back(make_move_clip(item.clip, item.start));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, TrimClipCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                out.push_back(
                    make_trim_clip(item.clip, item.timeline_range, item.source_range));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SplitClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                LinkedAudioMatch audio_match{};
                ClipId audio_right_id{};
                bool split_audio = false;
                if (track->kind == TrackKind::Video) {
                    audio_match = find_matching_linked_audio_clip(timeline, *track, *clip);
                    if (audio_match.clip != nullptr &&
                        audio_match.clip->timeline_range.contains(item.frame) &&
                        item.frame != audio_match.clip->timeline_range.start) {
                        const base::Status valid =
                            validate_split_clip(timeline, *audio_match.clip, item.frame);
                        if (!valid.ok()) {
                            return valid;
                        }
                        audio_right_id = generate_uuid_v7();
                        split_audio = true;
                    }
                }
                const ClipId right_id = generate_uuid_v7();
                out.push_back(make_split_clip_with_id(item.clip, item.frame, right_id));
                affected.push_back(item.clip);
                affected.push_back(right_id);
                if (split_audio) {
                    out.push_back(make_split_clip_with_id(
                        audio_match.clip->id, item.frame, audio_right_id));
                    affected.push_back(audio_match.clip->id);
                    affected.push_back(audio_right_id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, CopyClipCommand>) {
                const Clip* source_clip = timeline.find_clip(item.clip);
                const Track* source_track = timeline.find_track_of_clip(item.clip);
                if (source_clip == nullptr || source_track == nullptr) {
                    return not_found("clip not found");
                }
                const TrackId target_track_id = item.target_track.value_or(source_track->id);
                const Track* target_track = timeline.find_track(target_track_id);
                if (target_track == nullptr) {
                    return not_found("target track not found");
                }
                if (target_track->kind != source_track->kind) {
                    return invalid("target track kind must match source track kind");
                }
                const FrameNumber new_start =
                    item.start.value_or(source_clip->timeline_range.end());
                if (new_start < 0) {
                    return invalid("copy start frame is negative");
                }
                Clip copied = copy_clip_with_new_ids(
                    *source_clip, new_start, item.copy_effects, item.copy_transitions);
                for (const Clip& existing : target_track->clips) {
                    if (existing.timeline_range.start < copied.timeline_range.end() &&
                        copied.timeline_range.start < existing.timeline_range.end()) {
                        return invalid("clip overlaps existing clip on track");
                    }
                }
                LinkedAudioMatch audio_match{};
                if (item.link_audio && source_track->kind == TrackKind::Video) {
                    audio_match = find_matching_linked_audio_clip(
                        timeline, *source_track, *source_clip);
                }
                const bool copy_audio =
                    audio_match.clip != nullptr && audio_match.track != nullptr;
                Clip audio_copy{};
                TrackId audio_track_id{};
                bool create_audio_track = false;
                if (copy_audio) {
                    audio_copy = copy_clip_with_new_ids(
                        *audio_match.clip, new_start, item.copy_effects,
                        item.copy_transitions);
                    const Track* existing_audio_track =
                        find_linked_audio_track(timeline, target_track_id);
                    if (existing_audio_track != nullptr) {
                        audio_track_id = existing_audio_track->id;
                        for (const Clip& existing : existing_audio_track->clips) {
                            if (existing.timeline_range.start <
                                    audio_copy.timeline_range.end() &&
                                audio_copy.timeline_range.start <
                                    existing.timeline_range.end()) {
                                return invalid("clip overlaps existing clip on track");
                            }
                        }
                    } else {
                        audio_track_id = generate_uuid_v7();
                        create_audio_track = true;
                    }
                }
                std::vector<UUID128> detail_ids;
                append_clip_detail_ids(copied, detail_ids);
                std::vector<UUID128> audio_detail_ids;
                append_clip_detail_ids(audio_copy, audio_detail_ids);
                const ClipId new_clip_id = copied.id;
                out.push_back(make_add_clip(target_track_id, std::move(copied)));
                affected.push_back(new_clip_id);
                if (copy_audio) {
                    if (create_audio_track) {
                        Track audio_track;
                        audio_track.id = audio_track_id;
                        audio_track.kind = TrackKind::Audio;
                        audio_track.layer = 0;
                        audio_track.parent_id = target_track_id;
                        audio_track.link_state = TrackLinkState::Linked;
                        audio_track.linked_track_id = target_track_id;
                        out.push_back(make_add_track(std::move(audio_track)));
                        affected.push_back(audio_track_id);
                    }
                    const ClipId audio_clip_id = audio_copy.id;
                    out.push_back(make_add_clip(audio_track_id, std::move(audio_copy)));
                    affected.push_back(audio_clip_id);
                }
                affected.insert(affected.end(), detail_ids.begin(), detail_ids.end());
                affected.insert(affected.end(), audio_detail_ids.begin(),
                                audio_detail_ids.end());
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetClipNameCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                out.push_back(make_set_clip_name(item.clip, item.name));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetClipSpeedCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (!item.speed.valid() || item.speed.num == 0) {
                    return invalid("clip speed is invalid");
                }
                Clip replaced = *clip;
                replaced.speed = item.speed;
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ReplaceClipSourceCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                Clip replaced = *clip;
                if (item.nested_timeline.has_value()) {
                    replaced.source = NestedTimeline{*item.nested_timeline};
                    replaced.source_frame_rate = timeline.project_frame_rate;
                } else {
                    if (item.media.is_nil()) {
                        return invalid("replacement media id is nil");
                    }
                    const auto asset = find_media_asset(session, item.media);
                    if (!asset.has_value()) {
                        return not_found("media asset not found");
                    }
                    MediaRef media = asset->media;
                    media.media_id = asset->id;
                    replaced.source = media;
                    replaced.source_frame_rate = asset->frame_rate.valid() &&
                                                         asset->frame_rate.num > 0
                                                     ? asset->frame_rate
                                                     : timeline.project_frame_rate;
                }
                replaced.source_range = item.source_range;
                if (replaced.source_range.empty()) {
                    replaced.source_range = FrameRange{0, clip->timeline_range.duration};
                }
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddEffectCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                const EffectId effect_id = generate_uuid_v7();
                auto effect = make_default_effect(item.type, effect_id, item.active_range);
                if (!effect.ok()) {
                    return effect.status();
                }
                auto descriptor = effect_descriptor(item.type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                const base::Status status =
                    apply_effect_params(descriptor.value(), effect.value().params, item.params);
                if (!status.ok()) {
                    return status;
                }
                out.push_back(make_add_effect(item.clip, effect.value()));
                affected.push_back(effect_id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveEffectCommand>) {
                out.push_back(make_remove_effect(item.clip, item.effect));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectParamCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto effect_it =
                    std::find_if(clip->effects.begin(), clip->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (effect_it == clip->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(
                    make_set_effect_param(item.clip, item.effect, item.param, item.value));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectKeyframeCommand>) {
                if (item.keyframes.empty()) {
                    return invalid("effect keyframe list is empty");
                }
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto effect_it =
                    std::find_if(clip->effects.begin(), clip->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (effect_it == clip->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                if (!param.value().animatable || param.value().type != ParamValueType::Float) {
                    return invalid("effect parameter is not animatable: " + item.param);
                }
                std::vector<Keyframe> keys;
                keys.reserve(item.keyframes.size());
                for (const KeyframeSnapshot& key : item.keyframes) {
                    const base::Status valid =
                        validate_param_value(param.value(), ParamValue{key.value});
                    if (!valid.ok()) {
                        return valid;
                    }
                    keys.push_back(Keyframe{key.frame, key.value, key.interp});
                }
                out.push_back(
                    make_set_effect_keyframe(item.clip, item.effect, item.param,
                                             std::move(keys)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveEffectKeyframeCommand>) {
                out.push_back(make_remove_effect_keyframe(item.clip, item.effect, item.param));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ReorderEffectCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (item.index < 0 ||
                    item.index >= static_cast<int>(clip->effects.size())) {
                    return invalid("effect index is out of range");
                }
                const auto iterator =
                    std::find_if(clip->effects.begin(), clip->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (iterator == clip->effects.end()) {
                    return not_found("effect not found");
                }
                Clip replaced = *clip;
                const Effect moving = *iterator;
                replaced.effects.erase(replaced.effects.begin() +
                                       (iterator - clip->effects.begin()));
                replaced.effects.insert(replaced.effects.begin() + item.index, moving);
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectActiveRangeCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                Clip replaced = *clip;
                const auto iterator =
                    std::find_if(replaced.effects.begin(), replaced.effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (iterator == replaced.effects.end()) {
                    return not_found("effect not found");
                }
                iterator->active_range = item.active_range;
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTrackEffectCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                if (!track_effect_type_allowed(track->kind, item.type)) {
                    return invalid("effect type is not allowed for track kind");
                }
                const EffectId effect_id = generate_uuid_v7();
                auto effect = make_default_effect(item.type, effect_id, item.active_range);
                if (!effect.ok()) {
                    return effect.status();
                }
                auto descriptor = effect_descriptor(item.type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                const base::Status status = apply_effect_params(
                    descriptor.value(), effect.value().params, item.params);
                if (!status.ok()) {
                    return status;
                }
                out.push_back(make_add_track_effect(item.track, effect.value()));
                affected.push_back(effect_id);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectCommand>) {
                out.push_back(make_remove_track_effect(item.track, item.effect));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectParamCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it =
                    std::find_if(track->effects.begin(), track->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                if (effect_it->params.is_animated(item.param)) {
                    return invalid("effect parameter is animated");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(make_set_track_effect_param(item.track, item.effect, item.param,
                                                           item.value));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectKeyframeCommand>) {
                if (item.keyframes.empty()) {
                    return invalid("effect keyframe list is empty");
                }
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it =
                    std::find_if(track->effects.begin(), track->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                if (!param.value().animatable ||
                    param.value().type != ParamValueType::Float) {
                    return invalid("effect parameter is not animatable: " + item.param);
                }
                std::vector<Keyframe> keys;
                keys.reserve(item.keyframes.size());
                for (const KeyframeSnapshot& key : item.keyframes) {
                    const base::Status valid =
                        validate_param_value(param.value(), ParamValue{key.value});
                    if (!valid.ok()) {
                        return valid;
                    }
                    keys.push_back(Keyframe{key.frame, key.value, key.interp});
                }
                out.push_back(make_set_track_effect_keyframe(
                    item.track, item.effect, item.param, std::move(keys)));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectKeyframeCommand>) {
                out.push_back(make_remove_track_effect_keyframe(
                    item.track, item.effect, item.param));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectActiveRangeCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it =
                    std::find_if(track->effects.begin(), track->effects.end(),
                                 [&item](const Effect& effect) {
                                     return effect.id == item.effect;
                                 });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                if (!item.active_range.empty() && !item.active_range.valid()) {
                    return invalid("effect active range is invalid");
                }
                out.push_back(make_set_track_effect_active_range(
                    item.track, item.effect, item.active_range));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTransitionCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (item.duration < 0 || item.duration > clip->timeline_range.duration) {
                    return invalid("transition duration is out of range");
                }
                const TransitionId transition_id = generate_uuid_v7();
                auto transition = make_default_transition(item.kind, transition_id,
                                                          item.boundary, item.duration);
                if (!transition.ok()) {
                    return transition.status();
                }
                auto descriptor = transition_descriptor(item.kind);
                const base::Status status =
                    apply_effect_params(descriptor.value(), transition.value().params,
                                        item.params);
                if (!status.ok()) {
                    return status;
                }
                out.push_back(make_add_transition(item.clip, transition.value()));
                affected.push_back(transition_id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTransitionCommand>) {
                out.push_back(make_remove_transition(item.clip, item.transition));
                affected.push_back(item.transition);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTransitionParamCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto transition_it =
                    std::find_if(clip->transitions.begin(), clip->transitions.end(),
                                 [&item](const Transition& transition) {
                                     return transition.id == item.transition;
                                 });
                if (transition_it == clip->transitions.end()) {
                    return not_found("transition not found");
                }
                auto descriptor = transition_descriptor(transition_it->kind);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(make_set_transition_param(item.clip, item.transition, item.param,
                                                        item.value));
                affected.push_back(item.transition);
                affected.push_back(item.clip);
                return base::Status::success();
            } else {
                return base::Status::error(base::ErrorCode::kNotImplemented,
                                           "command is not handled by edit service");
            }
        },
        command);
}

void prune_selection(TimelineSelection& selection, const Timeline& timeline) {
    selection.tracks.erase(
        std::remove_if(selection.tracks.begin(), selection.tracks.end(),
                       [&timeline](const TrackId& id) {
                           return timeline.find_track(id) == nullptr;
                       }),
        selection.tracks.end());
    selection.clips.erase(
        std::remove_if(selection.clips.begin(), selection.clips.end(),
                       [&timeline](const ClipId& id) {
                           return timeline.find_clip(id) == nullptr;
                       }),
        selection.clips.end());
    selection.effects.erase(
        std::remove_if(selection.effects.begin(), selection.effects.end(),
                       [&timeline](const EffectId& id) {
                           bool found = false;
                           for (const Track& track : timeline.tracks) {
                               for (const Effect& effect : track.effects) {
                                   if (effect.id == id) {
                                       found = true;
                                   }
                               }
                               for (const Clip& clip : track.clips) {
                                   for (const Effect& effect : clip.effects) {
                                       if (effect.id == id) {
                                           found = true;
                                       }
                                   }
                               }
                           }
                           return !found;
                       }),
        selection.effects.end());
    selection.transitions.erase(
        std::remove_if(selection.transitions.begin(), selection.transitions.end(),
                       [&timeline](const TransitionId& id) {
                           bool found = false;
                           for (const Track& track : timeline.tracks) {
                               for (const Clip& clip : track.clips) {
                                   for (const Transition& transition : clip.transitions) {
                                       if (transition.id == id) {
                                           found = true;
                                       }
                                   }
                               }
                           }
                           return !found;
                       }),
        selection.transitions.end());
}

void emit_preview_changed(NleSessionImpl& session, const std::vector<UUID128>& affected) {
    Event event;
    event.kind = EventKind::PreviewTimelineChanged;
    event.timeline_version = session.preview_base_version_;
    event.affected = affected;
    event.message = session.preview_label_;
    session.events->emit_event(std::move(event));
}

void emit_timeline_changed(NleSessionImpl& session, TimelineVersion version,
                           const std::vector<UUID128>& affected, const std::string& message) {
    Event event;
    event.kind = EventKind::TimelineChanged;
    event.timeline_version = version;
    event.affected = affected;
    event.message = message;
    session.events->emit_event(std::move(event));
}

}  // namespace

base::Status NleSessionImpl::translate_command(const Timeline& timeline,
                                               const EditCommand& command,
                                               std::vector<PrimitiveEditCommand>& out,
                                               std::vector<UUID128>& affected) const {
    return translate_impl(*this, timeline, command, out, affected);
}

EditService::~EditService() = default;

base::Result<CommandResult> EditService::submit(const EditCommand& command) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot submit edit while preview transaction is active");
    }
    if (std::holds_alternative<SetProjectSettingsCommand>(command)) {
        return session_->update_project_settings(
            std::get<SetProjectSettingsCommand>(command).settings);
    }
    std::vector<PrimitiveEditCommand> primitives;
    std::vector<UUID128> affected;
    const base::Status translated = session_->translate_command(
        session_->formal_timeline(), command, primitives, affected);
    if (!translated.ok()) {
        return translated;
    }
    if (primitives.empty()) {
        CommandResult result;
        result.version = session_->edit_session.version();
        return result;
    }
    const std::string label = command_label(command);
    if (session_->edit_session.in_transaction()) {
        EditSession preflight(session_->edit_session.timeline());
        for (const PrimitiveEditCommand& primitive : primitives) {
            const base::Status applied = preflight.apply(primitive, label);
            if (!applied.ok()) {
                return applied;
            }
        }
        for (PrimitiveEditCommand& primitive : primitives) {
            const base::Status applied = session_->edit_session.apply(primitive, label);
            if (!applied.ok()) {
                return applied;
            }
        }
        session_->transaction_affected_.insert(session_->transaction_affected_.end(),
                                               affected.begin(), affected.end());
        CommandResult result;
        result.version = session_->edit_session.version();
        result.affected = std::move(affected);
        return result;
    }
    session_->edit_session.begin_transaction(label);
    for (PrimitiveEditCommand& primitive : primitives) {
        const base::Status applied = session_->edit_session.apply(primitive, label);
        if (!applied.ok()) {
            session_->edit_session.rollback_transaction();
            return applied;
        }
    }
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    const TimelineVersion version = session_->edit_session.version();
    emit_timeline_changed(*session_, version, affected, label);
    CommandResult result;
    result.version = version;
    result.affected = std::move(affected);
    return result;
}

base::Status EditService::begin_transaction(const std::string& label) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot begin transaction while preview is active");
    }
    if (!session_->edit_session.in_transaction()) {
        session_->transaction_affected_.clear();
        session_->transaction_base_version_ = session_->edit_session.version();
        session_->transaction_project_changed_ = false;
    }
    session_->edit_session.begin_transaction(label.empty() ? "Edit" : label);
    return base::Status::success();
}

base::Result<CommandResult> EditService::commit_transaction() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->edit_session.in_transaction()) {
        return invalid("no active transaction");
    }
    const TimelineVersion before = session_->edit_session.version();
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    CommandResult result;
    result.version = session_->edit_session.version();
    if (session_->edit_session.in_transaction()) {
        return result;
    }
    if (result.version != before) {
        session_->sync_settings_from_timeline();
        session_->publish_formal_snapshot();
        session_->mark_changed();
        prune_selection(session_->selection_, session_->formal_timeline());
        result.affected = session_->transaction_affected_;
        emit_timeline_changed(*session_, result.version, result.affected, "Edit");
        if (session_->transaction_project_changed_) {
            emit_project_changed(*session_, "project settings changed");
        }
    } else {
        session_->sync_settings_from_timeline();
    }
    session_->transaction_affected_.clear();
    session_->transaction_project_changed_ = false;
    return result;
}

base::Status EditService::rollback_transaction() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->edit_session.in_transaction()) {
        return invalid("no active transaction");
    }
    session_->edit_session.rollback_transaction();
    session_->transaction_affected_.clear();
    session_->transaction_project_changed_ = false;
    session_->sync_settings_from_timeline();
    return base::Status::success();
}

base::Result<CommandResult> EditService::begin_preview(const std::string& label) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("preview transaction already active");
    }
    if (session_->edit_session.in_transaction()) {
        return invalid("cannot begin preview inside transaction");
    }
    auto snapshot = session_->formal_snapshot();
    session_->preview_session_ = std::make_unique<EditSession>(*snapshot);
    session_->preview_session_->begin_transaction(label);
    session_->preview_active_ = true;
    session_->preview_label_ = label;
    session_->preview_commands_.clear();
    session_->preview_affected_.clear();
    session_->preview_base_version_ = session_->edit_session.version();
    session_->publish_preview_snapshot();
    emit_preview_changed(*session_, {});
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = session_->preview_base_version_;
    return result;
}

base::Result<CommandResult> EditService::update_preview(const EditCommand& command) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_ || session_->preview_session_ == nullptr) {
        return invalid("no active preview transaction");
    }
    if (std::holds_alternative<SetProjectSettingsCommand>(command)) {
        return invalid("cannot change project settings in preview transaction");
    }
    std::vector<PrimitiveEditCommand> primitives;
    std::vector<UUID128> affected;
    const base::Status translated = session_->translate_command(
        session_->preview_session_->timeline(), command, primitives, affected);
    if (!translated.ok()) {
        return translated;
    }
    const std::string label = session_->preview_label_.empty()
                                  ? command_label(command)
                                  : session_->preview_label_;
    auto candidate =
        std::make_unique<EditSession>(session_->preview_session_->timeline());
    candidate->begin_transaction(label);
    for (const PrimitiveEditCommand& primitive : primitives) {
        const base::Status applied = candidate->apply(primitive, label);
        if (!applied.ok()) {
            return applied;
        }
    }
    session_->preview_session_ = std::move(candidate);
    session_->preview_commands_.insert(session_->preview_commands_.end(),
                                       primitives.begin(), primitives.end());
    session_->preview_affected_.insert(session_->preview_affected_.end(), affected.begin(),
                                       affected.end());
    session_->publish_preview_snapshot();
    emit_preview_changed(*session_, affected);
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = session_->preview_base_version_;
    result.affected = std::move(affected);
    return result;
}

base::Result<CommandResult> EditService::commit_preview() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_) {
        return invalid("no active preview transaction");
    }
    if (session_->preview_commands_.empty()) {
        session_->preview_active_ = false;
        session_->preview_session_.reset();
        session_->preview_commands_.clear();
        session_->preview_affected_.clear();
        prune_selection(session_->selection_, session_->formal_timeline());
        emit_preview_changed(*session_, {});
        refresh_preview_frame(*session_);
        CommandResult result;
        result.version = session_->edit_session.version();
        return result;
    }
    const std::string label = session_->preview_label_.empty() ? "Preview Edit"
                                                                : session_->preview_label_;
    session_->edit_session.begin_transaction(label);
    for (const PrimitiveEditCommand& primitive : session_->preview_commands_) {
        const base::Status applied = session_->edit_session.apply(primitive, label);
        if (!applied.ok()) {
            session_->edit_session.rollback_transaction();
            return applied;
        }
    }
    const TimelineVersion before = session_->edit_session.version();
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    const std::vector<UUID128> affected = session_->preview_affected_;
    session_->preview_active_ = false;
    session_->preview_session_.reset();
    session_->preview_commands_.clear();
    session_->preview_affected_.clear();
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    const TimelineVersion version = session_->edit_session.version();
    if (version != before) {
        emit_timeline_changed(*session_, version, affected, label);
    }
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = version;
    result.affected = affected;
    return result;
}

base::Status EditService::cancel_preview() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_) {
        return invalid("no active preview transaction");
    }
    const TimelineVersion base_version = session_->preview_base_version_;
    session_->preview_active_ = false;
    session_->preview_session_.reset();
    session_->preview_commands_.clear();
    const auto affected = session_->preview_affected_;
    session_->preview_affected_.clear();
    prune_selection(session_->selection_, session_->formal_timeline());
    Event event;
    event.kind = EventKind::PreviewTimelineChanged;
    event.timeline_version = base_version;
    event.affected = affected;
    event.message = "preview cancelled";
    session_->events->emit_event(std::move(event));
    refresh_preview_frame(*session_);
    return base::Status::success();
}

base::Status EditService::undo() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot undo while preview transaction is active");
    }
    const ProjectSettings before = session_->settings;
    const base::Status status = session_->edit_session.undo();
    if (!status.ok()) {
        return status;
    }
    session_->sync_settings_from_timeline();
    if (!same_settings(before, session_->settings)) {
        emit_project_changed(*session_, "project settings restored");
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    emit_timeline_changed(*session_, session_->edit_session.version(), {},
                          "Undo");
    refresh_preview_frame(*session_);
    return base::Status::success();
}

base::Status EditService::redo() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot redo while preview transaction is active");
    }
    const ProjectSettings before = session_->settings;
    const base::Status status = session_->edit_session.redo();
    if (!status.ok()) {
        return status;
    }
    session_->sync_settings_from_timeline();
    if (!same_settings(before, session_->settings)) {
        emit_project_changed(*session_, "project settings changed");
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    emit_timeline_changed(*session_, session_->edit_session.version(), {},
                          "Redo");
    refresh_preview_frame(*session_);
    return base::Status::success();
}

bool EditService::in_preview() const {
    return session_ != nullptr && session_->preview_active_;
}

bool EditService::in_transaction() const {
    return session_ != nullptr && session_->edit_session.in_transaction();
}

std::vector<EffectDescriptor> EditService::effect_catalog() const {
    return rookie::nle::effect_catalog();
}

std::vector<TransitionDescriptor> EditService::transition_catalog() const {
    return rookie::nle::transition_catalog();
}

base::Result<TimelineSelection> EditService::selection() const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    return session_->selection_;
}

base::Status EditService::set_selection(TimelineSelection selection) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const Timeline& timeline = *session_->displayed_timeline();
    for (const TrackId& id : selection.tracks) {
        if (timeline.find_track(id) == nullptr) {
            return not_found("selected track not found");
        }
    }
    for (const ClipId& id : selection.clips) {
        if (timeline.find_clip(id) == nullptr) {
            return not_found("selected clip not found");
        }
    }
    for (const EffectId& id : selection.effects) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Effect& effect : track.effects) {
                if (effect.id == id) {
                    found = true;
                }
            }
            for (const Clip& clip : track.clips) {
                for (const Effect& effect : clip.effects) {
                    if (effect.id == id) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            return not_found("selected effect not found");
        }
    }
    for (const TransitionId& id : selection.transitions) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Clip& clip : track.clips) {
                for (const Transition& transition : clip.transitions) {
                    if (transition.id == id) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            return not_found("selected transition not found");
        }
    }
    session_->selection_ = std::move(selection);
    Event event;
    event.kind = EventKind::SelectionChanged;
    event.timeline_version = session_->displayed_version();
    event.affected = session_->selection_.tracks;
    event.affected.insert(event.affected.end(), session_->selection_.clips.begin(),
                          session_->selection_.clips.end());
    event.affected.insert(event.affected.end(), session_->selection_.effects.begin(),
                          session_->selection_.effects.end());
    event.affected.insert(event.affected.end(), session_->selection_.transitions.begin(),
                          session_->selection_.transitions.end());
    session_->events->emit_event(std::move(event));
    return base::Status::success();
}

}  // namespace rookie::nle
