#include "command/edit_session.h"

#include <algorithm>
#include <utility>

#include "timeline/frame_mapping.h"

namespace rookie::nle {
namespace {

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

base::Status not_found(std::string message) {
    return base::Status::error(base::ErrorCode::kNotFound, std::move(message));
}

bool is_effect_track_kind(TrackKind kind) {
    return kind == TrackKind::Effect || kind == TrackKind::Algorithm;
}

bool clips_overlap(const Clip& lhs, const Clip& rhs) {
    return lhs.timeline_range.start < rhs.timeline_range.end() &&
           rhs.timeline_range.start < lhs.timeline_range.end();
}

base::Status validate_placement(const Timeline& timeline, const Track& track, const Clip& candidate,
                                const ClipId* ignore_id) {
    base::Status status = timeline.validate_clip(candidate);
    if (!status.ok()) {
        return status;
    }
    for (const Clip& existing : track.clips) {
        if (ignore_id != nullptr && existing.id == *ignore_id) {
            continue;
        }
        if (existing.id == candidate.id) {
            return base::Status::error(base::ErrorCode::kAlreadyExists, "clip already exists");
        }
        if (clips_overlap(existing, candidate)) {
            return invalid("clip overlaps existing clip on track");
        }
    }
    return base::Status::success();
}

void trim_effects_to_range(std::vector<Effect>& effects, const FrameRange& range) {
    std::vector<Effect> kept;
    kept.reserve(effects.size());
    for (Effect& effect : effects) {
        if (effect.active_range.empty()) {
            kept.push_back(std::move(effect));
            continue;
        }
        const auto overlap = effect.active_range.intersect(range);
        if (overlap.has_value()) {
            effect.active_range = *overlap;
            kept.push_back(std::move(effect));
        }
    }
    effects = std::move(kept);
}

}  // namespace

PrimitiveEditCommand make_add_track(Track track) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::AddTrack;
    command.target = track.id;
    command.track = std::move(track);
    return command;
}

PrimitiveEditCommand make_remove_track(TrackId track_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveTrack;
    command.target = track_id;
    return command;
}

PrimitiveEditCommand make_set_track_enabled(TrackId track_id, bool enabled) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackEnabled;
    command.target = track_id;
    command.enabled = enabled;
    return command;
}

PrimitiveEditCommand make_set_track_locked(TrackId track_id, bool locked) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackLocked;
    command.target = track_id;
    command.locked = locked;
    return command;
}

PrimitiveEditCommand make_set_track_muted(TrackId track_id, bool muted) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackMuted;
    command.target = track_id;
    command.muted = muted;
    return command;
}

PrimitiveEditCommand make_set_track_solo(TrackId track_id, bool solo) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackSolo;
    command.target = track_id;
    command.solo = solo;
    return command;
}

PrimitiveEditCommand make_set_track_name(TrackId track_id, std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackName;
    command.target = track_id;
    command.text = std::move(name);
    return command;
}

PrimitiveEditCommand make_set_track_layer(TrackId track_id, int layer) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackLayer;
    command.target = track_id;
    command.index = layer;
    return command;
}

PrimitiveEditCommand make_set_track_parent(TrackId track_id, std::optional<TrackId> parent_id,
                                           TrackLinkState link_state,
                                           std::optional<UUID128> linked_track_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackParent;
    command.target = track_id;
    if (parent_id.has_value() && !parent_id->is_nil()) {
        command.parent = *parent_id;
    }
    command.link_state = link_state;
    if (linked_track_id.has_value() && !linked_track_id->is_nil()) {
        command.linked_track_id = *linked_track_id;
    }
    return command;
}

PrimitiveEditCommand make_add_track_effect(TrackId track_id, Effect effect,
                                           std::optional<int> index) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::AddTrackEffect;
    command.parent = track_id;
    command.target = effect.id;
    command.active_range = effect.active_range;
    command.effect = std::move(effect);
    command.index = index.value_or(-1);
    return command;
}

PrimitiveEditCommand make_remove_track_effect(TrackId track_id, EffectId effect_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveTrackEffect;
    command.parent = track_id;
    command.target = effect_id;
    return command;
}

PrimitiveEditCommand make_set_track_effect_param(TrackId track_id, EffectId effect_id,
                                                 std::string name, ParamValue value) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackEffectParam;
    command.parent = track_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    command.value = std::move(value);
    return command;
}

PrimitiveEditCommand make_set_track_effect_keyframe(TrackId track_id, EffectId effect_id,
                                                    std::string name,
                                                    std::vector<Keyframe> keyframes) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackEffectKeyframe;
    command.parent = track_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    command.keyframes = std::move(keyframes);
    return command;
}

PrimitiveEditCommand make_remove_track_effect_keyframe(TrackId track_id, EffectId effect_id,
                                                       std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveTrackEffectKeyframe;
    command.parent = track_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    return command;
}

PrimitiveEditCommand make_set_track_effect_active_range(TrackId track_id, EffectId effect_id,
                                                        FrameRange active_range) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTrackEffectActiveRange;
    command.parent = track_id;
    command.target = effect_id;
    command.active_range = active_range;
    return command;
}

PrimitiveEditCommand make_add_clip(TrackId track_id, Clip clip) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::AddClip;
    command.parent = track_id;
    command.target = clip.id;
    command.clip = std::move(clip);
    return command;
}

PrimitiveEditCommand make_remove_clip(ClipId clip_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveClip;
    command.target = clip_id;
    return command;
}

PrimitiveEditCommand make_move_clip(ClipId clip_id, FrameNumber new_start) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::MoveClip;
    command.target = clip_id;
    command.frame = new_start;
    return command;
}

PrimitiveEditCommand make_trim_clip(ClipId clip_id, FrameRange timeline_range,
                                    FrameRange source_range) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::TrimClip;
    command.target = clip_id;
    command.timeline_range = timeline_range;
    command.source_range = source_range;
    return command;
}

PrimitiveEditCommand make_replace_clip(Clip clip) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::ReplaceClip;
    command.target = clip.id;
    command.clip = std::move(clip);
    return command;
}

PrimitiveEditCommand make_split_clip(ClipId clip_id, FrameNumber frame) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SplitClip;
    command.target = clip_id;
    command.frame = frame;
    return command;
}

PrimitiveEditCommand make_split_clip_with_id(ClipId clip_id, FrameNumber frame,
                                             ClipId right_id) {
    PrimitiveEditCommand command = make_split_clip(clip_id, frame);
    command.split_right_id = right_id;
    return command;
}

PrimitiveEditCommand make_set_clip_name(ClipId clip_id, std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetClipName;
    command.target = clip_id;
    command.text = std::move(name);
    return command;
}

PrimitiveEditCommand make_add_effect(ClipId clip_id, Effect effect,
                                     std::optional<int> index) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::AddEffect;
    command.parent = clip_id;
    command.target = effect.id;
    command.effect = std::move(effect);
    command.index = index.value_or(-1);
    return command;
}

PrimitiveEditCommand make_remove_effect(ClipId clip_id, EffectId effect_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveEffect;
    command.parent = clip_id;
    command.target = effect_id;
    return command;
}

PrimitiveEditCommand make_set_effect_enabled(ClipId clip_id, EffectId effect_id, bool enabled) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetEffectEnabled;
    command.parent = clip_id;
    command.target = effect_id;
    command.enabled = enabled;
    return command;
}

PrimitiveEditCommand make_set_effect_param(ClipId clip_id, EffectId effect_id, std::string name,
                                  ParamValue value) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetEffectParam;
    command.parent = clip_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    command.value = std::move(value);
    return command;
}

PrimitiveEditCommand make_set_effect_keyframe(ClipId clip_id, EffectId effect_id,
                                               std::string name,
                                               std::vector<Keyframe> keyframes) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetEffectKeyframe;
    command.parent = clip_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    command.keyframes = std::move(keyframes);
    return command;
}

PrimitiveEditCommand make_remove_effect_keyframe(ClipId clip_id, EffectId effect_id,
                                                  std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveEffectKeyframe;
    command.parent = clip_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    return command;
}

PrimitiveEditCommand make_add_transition(ClipId clip_id, Transition transition) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::AddTransition;
    command.parent = clip_id;
    command.target = transition.id;
    command.transition = std::move(transition);
    return command;
}

PrimitiveEditCommand make_remove_transition(ClipId clip_id, TransitionId transition_id) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveTransition;
    command.parent = clip_id;
    command.target = transition_id;
    return command;
}

PrimitiveEditCommand make_set_transition_param(ClipId clip_id, TransitionId transition_id,
                                               std::string name, ParamValue value) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetTransitionParam;
    command.parent = clip_id;
    command.target = transition_id;
    command.param_name = std::move(name);
    command.value = std::move(value);
    return command;
}

PrimitiveEditCommand make_remove_transition_param(ClipId clip_id, TransitionId transition_id,
                                                   std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::RemoveTransitionParam;
    command.parent = clip_id;
    command.target = transition_id;
    command.param_name = std::move(name);
    return command;
}

PrimitiveEditCommand make_set_project_frame_rate(Rational rate) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetProjectFrameRate;
    command.rate = rate;
    return command;
}

PrimitiveEditCommand make_set_project_name(std::string name) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetProjectName;
    command.text = std::move(name);
    return command;
}

PrimitiveEditCommand make_set_project_resolution(Resolution resolution) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetProjectResolution;
    command.resolution = resolution;
    return command;
}

PrimitiveEditCommand make_set_project_audio_sample_rate(int sample_rate) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::SetProjectAudioSampleRate;
    command.index = sample_rate;
    return command;
}

PrimitiveEditCommand make_replace_folders(std::vector<Folder> folders) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::ReplaceFolders;
    command.folders_snapshot = std::move(folders);
    return command;
}

PrimitiveEditCommand make_replace_node_groups(std::vector<NodeGroup> groups) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::ReplaceNodeGroups;
    command.node_groups_snapshot = std::move(groups);
    return command;
}

PrimitiveEditCommand make_replace_ui_state(std::map<std::string, std::string> ui_state) {
    PrimitiveEditCommand command;
    command.kind = PrimitiveEditCommandKind::ReplaceUiState;
    command.ui_state = std::move(ui_state);
    return command;
}

EditSession::EditSession(Timeline timeline, std::shared_ptr<TimelineStore> store)
    : timeline_(std::move(timeline)),
      version_(timeline_.version),
      store_(std::move(store)) {
    if (timeline_.id.is_nil()) {
        timeline_.id = generate_uuid_v7();
    }
    if (!timeline_.project_frame_rate.valid() || timeline_.project_frame_rate.num == 0) {
        timeline_.project_frame_rate = Rational{30, 1};
    }
    snapshot_ = std::make_shared<const Timeline>(timeline_);
}

void EditSession::set_persistence(std::shared_ptr<TimelineStore> store) {
    store_ = std::move(store);
}

void EditSession::set_publish_callback(PublishCallback callback) {
    publish_callback_ = std::move(callback);
}

base::Result<std::vector<PrimitiveEditCommand>> EditSession::normalize(
    const Timeline& timeline, const PrimitiveEditCommand& command) const {
    if (command.kind != PrimitiveEditCommandKind::SplitClip) {
        return std::vector<PrimitiveEditCommand>{command};
    }
    const Clip* clip = timeline.find_clip(command.target);
    if (clip == nullptr) {
        return not_found("clip not found for split");
    }
    if (!clip->timeline_range.contains(command.frame) ||
        command.frame == clip->timeline_range.start) {
        return invalid("split frame must be strictly inside clip");
    }
    if (!clip->media_source() || clip->speed.num == 0) {
        return invalid("clip cannot be split");
    }
    const FrameNumber source_split =
        map_clip_frame(*clip, timeline.project_frame_rate, command.frame);
    if (source_split <= clip->source_range.start ||
        source_split >= clip->source_range.end()) {
        return invalid("split source boundary is outside clip source range");
    }

    Clip left = *clip;
    left.timeline_range.duration = command.frame - clip->timeline_range.start;
    left.source_range.duration = source_split - clip->source_range.start;

    Clip right = *clip;
    const ClipId right_id = command.split_right_id.is_nil()
                                ? generate_uuid_v7()
                                : command.split_right_id;
    if (right_id == clip->id || timeline.find_clip(right_id) != nullptr) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "split right clip id already exists");
    }
    right.id = right_id;
    right.timeline_range = FrameRange{command.frame,
                                      clip->timeline_range.end() - command.frame};
    right.source_range = FrameRange{source_split, clip->source_range.end() - source_split};
    trim_effects_to_range(left.effects, left.timeline_range);
    trim_effects_to_range(right.effects, right.timeline_range);

    std::vector<Transition> left_transitions;
    std::vector<Transition> right_transitions;
    for (const Transition& transition : clip->transitions) {
        if (transition.boundary == Boundary::In) {
            left_transitions.push_back(transition);
        } else {
            right_transitions.push_back(transition);
        }
    }
    left.transitions = std::move(left_transitions);
    right.transitions = std::move(right_transitions);

    const Track* track = timeline.find_track_of_clip(clip->id);
    if (track == nullptr) {
        return not_found("track not found for split");
    }
    std::vector<PrimitiveEditCommand> commands;
    commands.push_back(make_replace_clip(left));
    commands.push_back(make_add_clip(track->id, right));
    return commands;
}

base::Result<PrimitiveEditCommand> EditSession::execute_primitive(
    Timeline& timeline, const PrimitiveEditCommand& command) const {
    switch (command.kind) {
        case PrimitiveEditCommandKind::AddTrack: {
            base::Status status = timeline.add_track(command.track);
            if (!status.ok()) {
                return status;
            }
            return make_remove_track(command.track.id);
        }
        case PrimitiveEditCommandKind::RemoveTrack: {
            const Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            Track removed = *track;
            base::Status status = timeline.remove_track(command.target);
            if (!status.ok()) {
                return status;
            }
            return make_add_track(std::move(removed));
        }
        case PrimitiveEditCommandKind::SetTrackEnabled: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse;
            inverse.kind = PrimitiveEditCommandKind::SetTrackEnabled;
            inverse.target = command.target;
            inverse.enabled = track->enabled;
            track->enabled = command.enabled;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackLocked: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse;
            inverse.kind = PrimitiveEditCommandKind::SetTrackLocked;
            inverse.target = command.target;
            inverse.locked = track->locked;
            track->locked = command.locked;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackMuted: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse;
            inverse.kind = PrimitiveEditCommandKind::SetTrackMuted;
            inverse.target = command.target;
            inverse.muted = track->muted;
            track->muted = command.muted;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackSolo: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse;
            inverse.kind = PrimitiveEditCommandKind::SetTrackSolo;
            inverse.target = command.target;
            inverse.solo = track->solo;
            track->solo = command.solo;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackName: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse = make_set_track_name(command.target, track->name);
            track->name = command.text;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackLayer: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse = make_set_track_layer(command.target, track->layer);
            track->layer = command.index;
            std::stable_sort(timeline.tracks.begin(), timeline.tracks.end(),
                             [](const Track& lhs, const Track& rhs) {
                                 return lhs.layer < rhs.layer;
                             });
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackParent: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            const std::optional<TrackId> new_parent =
                command.parent.is_nil() ? std::nullopt
                                        : std::optional<TrackId>{command.parent};
            const std::optional<UUID128> new_linked =
                command.linked_track_id.has_value() &&
                        !command.linked_track_id->is_nil()
                    ? command.linked_track_id
                    : std::nullopt;
            const std::optional<TrackId> old_parent = track->parent_id;
            const TrackLinkState old_link_state = track->link_state;
            const std::optional<UUID128> old_linked = track->linked_track_id;
            track->parent_id = new_parent;
            track->link_state = command.link_state;
            track->linked_track_id = new_linked;
            base::Status status = timeline.validate();
            if (!status.ok()) {
                track->parent_id = old_parent;
                track->link_state = old_link_state;
                track->linked_track_id = old_linked;
                return status;
            }
            return make_set_track_parent(command.target, old_parent, old_link_state,
                                         old_linked);
        }
        case PrimitiveEditCommandKind::AddTrackEffect: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            if (command.effect.id.is_nil()) {
                return invalid("effect id is nil");
            }
            for (const Effect& existing : track->effects) {
                if (existing.id == command.effect.id) {
                    return base::Status::error(base::ErrorCode::kAlreadyExists,
                                               "effect already exists");
                }
            }
            const int count = static_cast<int>(track->effects.size());
            const int insert_index = command.index < 0 ? count : command.index;
            if (insert_index > count) {
                return invalid("track effect index is out of range");
            }
            track->effects.insert(track->effects.begin() + insert_index, command.effect);
            base::Status status = timeline.validate();
            if (!status.ok()) {
                track->effects.erase(track->effects.begin() + insert_index);
                return status;
            }
            return make_remove_track_effect(command.parent, command.effect.id);
        }
        case PrimitiveEditCommandKind::RemoveTrackEffect: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            const auto iterator =
                std::find_if(track->effects.begin(), track->effects.end(),
                             [&command](const Effect& effect) {
                                 return effect.id == command.target;
                             });
            if (iterator == track->effects.end()) {
                return not_found("effect not found");
            }
            if (track->effects.size() <= 1U) {
                return invalid("cannot remove last effect from effect track");
            }
            const int index = static_cast<int>(iterator - track->effects.begin());
            Effect removed = *iterator;
            track->effects.erase(iterator);
            return make_add_track_effect(command.parent, std::move(removed), index);
        }
        case PrimitiveEditCommandKind::SetTrackEffectParam: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            auto iterator =
                std::find_if(track->effects.begin(), track->effects.end(),
                             [&command](const Effect& effect) {
                                 return effect.id == command.target;
                             });
            if (iterator == track->effects.end()) {
                return not_found("effect not found");
            }
            if (command.param_name.empty() || !command.value.has_value()) {
                return invalid("effect parameter name or value is missing");
            }
            if (iterator->params.is_animated(command.param_name) &&
                !command.replace_animated) {
                return invalid("effect parameter is animated");
            }
            PrimitiveEditCommand inverse;
            const auto existing = iterator->params.constants.find(command.param_name);
            if (existing != iterator->params.constants.end()) {
                inverse = make_set_track_effect_param(command.parent, command.target,
                                                      command.param_name, existing->second);
            } else if (const auto keyed = iterator->params.tracks.find(command.param_name);
                       keyed != iterator->params.tracks.end()) {
                inverse = make_set_track_effect_keyframe(command.parent, command.target,
                                                         command.param_name,
                                                         keyed->second.keys);
            } else {
                return not_found("effect parameter not found");
            }
            iterator->params.set(command.param_name, *command.value);
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackEffectKeyframe: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            auto effect_it = std::find_if(track->effects.begin(), track->effects.end(),
                                          [&command](const Effect& effect) {
                                              return effect.id == command.target;
                                          });
            if (effect_it == track->effects.end()) {
                return not_found("effect not found");
            }
            if (command.param_name.empty()) {
                return invalid("effect parameter name is missing");
            }
            PrimitiveEditCommand inverse;
            if (const auto existing = effect_it->params.tracks.find(command.param_name);
                existing != effect_it->params.tracks.end()) {
                inverse = make_set_track_effect_keyframe(
                    command.parent, command.target, command.param_name,
                    existing->second.keys);
            } else if (const auto constant =
                           effect_it->params.constants.find(command.param_name);
                       constant != effect_it->params.constants.end()) {
                inverse = make_set_track_effect_param(command.parent, command.target,
                                                      command.param_name, constant->second);
                inverse.replace_animated = true;
            } else {
                inverse = make_remove_track_effect_keyframe(command.parent, command.target,
                                                            command.param_name);
            }
            KeyframeTrack keyframe_track;
            keyframe_track.keys = command.keyframes;
            effect_it->params.set_track(command.param_name, std::move(keyframe_track));
            return inverse;
        }
        case PrimitiveEditCommandKind::RemoveTrackEffectKeyframe: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            auto effect_it = std::find_if(track->effects.begin(), track->effects.end(),
                                          [&command](const Effect& effect) {
                                              return effect.id == command.target;
                                          });
            if (effect_it == track->effects.end()) {
                return not_found("effect not found");
            }
            const auto existing = effect_it->params.tracks.find(command.param_name);
            if (existing == effect_it->params.tracks.end()) {
                return not_found("effect keyframe track not found");
            }
            PrimitiveEditCommand inverse = make_set_track_effect_keyframe(
                command.parent, command.target, command.param_name, existing->second.keys);
            effect_it->params.tracks.erase(existing);
            return inverse;
        }
        case PrimitiveEditCommandKind::SetTrackEffectActiveRange: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (!is_effect_track_kind(track->kind)) {
                return invalid("track does not support effects");
            }
            auto iterator =
                std::find_if(track->effects.begin(), track->effects.end(),
                             [&command](const Effect& effect) {
                                 return effect.id == command.target;
                             });
            if (iterator == track->effects.end()) {
                return not_found("effect not found");
            }
            if (!command.active_range.empty() && !command.active_range.valid()) {
                return invalid("effect active range is invalid");
            }
            PrimitiveEditCommand inverse = make_set_track_effect_active_range(
                command.parent, command.target, iterator->active_range);
            iterator->active_range = command.active_range;
            return inverse;
        }
        case PrimitiveEditCommandKind::AddClip: {
            Track* track = timeline.find_track(command.parent);
            if (track == nullptr) {
                return not_found("track not found");
            }
            base::Status status = validate_placement(timeline, *track, command.clip, nullptr);
            if (!status.ok()) {
                return status;
            }
            status = timeline.add_clip(command.parent, command.clip);
            if (!status.ok()) {
                return status;
            }
            return make_remove_clip(command.clip.id);
        }
        case PrimitiveEditCommandKind::RemoveClip: {
            const Track* track = timeline.find_track_of_clip(command.target);
            const Clip* clip = timeline.find_clip(command.target);
            if (track == nullptr || clip == nullptr) {
                return not_found("clip not found");
            }
            PrimitiveEditCommand inverse = make_add_clip(track->id, *clip);
            base::Status status = timeline.remove_clip(command.target);
            if (!status.ok()) {
                return status;
            }
            return inverse;
        }
        case PrimitiveEditCommandKind::MoveClip: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            Track* track = timeline.find_track_of_clip(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse =
                make_move_clip(command.target, clip->timeline_range.start);
            Clip moved = *clip;
            if (command.frame < 0) {
                return invalid("move target frame is negative");
            }
            moved.timeline_range.start = command.frame;
            base::Status status = validate_placement(timeline, *track, moved, &moved.id);
            if (!status.ok()) {
                return status;
            }
            *clip = moved;
            std::stable_sort(track->clips.begin(), track->clips.end(),
                             [](const Clip& lhs, const Clip& rhs) {
                                 return lhs.timeline_range.start < rhs.timeline_range.start;
                             });
            return inverse;
        }
        case PrimitiveEditCommandKind::TrimClip: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            Track* track = timeline.find_track_of_clip(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            PrimitiveEditCommand inverse =
                make_trim_clip(command.target, clip->timeline_range, clip->source_range);
            Clip trimmed = *clip;
            trimmed.timeline_range = command.timeline_range;
            trimmed.source_range = command.source_range;
            base::Status status = validate_placement(timeline, *track, trimmed, &trimmed.id);
            if (!status.ok()) {
                return status;
            }
            *clip = trimmed;
            std::stable_sort(track->clips.begin(), track->clips.end(),
                             [](const Clip& lhs, const Clip& rhs) {
                                 return lhs.timeline_range.start < rhs.timeline_range.start;
                             });
            return inverse;
        }
        case PrimitiveEditCommandKind::SetClipName: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            PrimitiveEditCommand inverse = make_set_clip_name(command.target, clip->name);
            clip->name = command.text;
            return inverse;
        }
        case PrimitiveEditCommandKind::ReplaceClip: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            Track* track = timeline.find_track_of_clip(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            if (command.clip.id != command.target) {
                return invalid("replacement clip id mismatch");
            }
            Clip replacement = command.clip;
            base::Status status =
                validate_placement(timeline, *track, replacement, &replacement.id);
            if (!status.ok()) {
                return status;
            }
            PrimitiveEditCommand inverse = make_replace_clip(*clip);
            *clip = std::move(replacement);
            return inverse;
        }
        case PrimitiveEditCommandKind::AddEffect: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            if (command.effect.id.is_nil()) {
                return invalid("effect id is nil");
            }
            for (const Effect& existing : clip->effects) {
                if (existing.id == command.effect.id) {
                    return base::Status::error(base::ErrorCode::kAlreadyExists,
                                               "effect already exists");
                }
            }
            const int count = static_cast<int>(clip->effects.size());
            const int insert_index = command.index < 0 ? count : command.index;
            if (insert_index > count) {
                return invalid("effect index is out of range");
            }
            Clip candidate = *clip;
            candidate.effects.insert(candidate.effects.begin() + insert_index,
                                     command.effect);
            base::Status status = timeline.validate_clip(candidate);
            if (!status.ok()) {
                return status;
            }
            clip->effects.insert(clip->effects.begin() + insert_index, command.effect);
            return make_remove_effect(command.parent, command.effect.id);
        }
        case PrimitiveEditCommandKind::RemoveEffect: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            const auto iterator =
                std::find_if(clip->effects.begin(), clip->effects.end(),
                             [&command](const Effect& effect) {
                                 return effect.id == command.target;
                             });
            if (iterator == clip->effects.end()) {
                return not_found("effect not found");
            }
            const int index = static_cast<int>(iterator - clip->effects.begin());
            Effect removed = *iterator;
            clip->effects.erase(iterator);
            return make_add_effect(command.parent, std::move(removed), index);
        }
        case PrimitiveEditCommandKind::SetEffectParam: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto iterator = std::find_if(clip->effects.begin(), clip->effects.end(),
                                         [&command](const Effect& effect) {
                                             return effect.id == command.target;
                                         });
            if (iterator == clip->effects.end()) {
                return not_found("effect not found");
            }
            if (command.param_name.empty() || !command.value.has_value()) {
                return invalid("effect parameter name or value is missing");
            }
            if (iterator->params.is_animated(command.param_name)) {
                return invalid("effect parameter is animated");
            }
            const auto existing = iterator->params.constants.find(command.param_name);
            if (existing == iterator->params.constants.end()) {
                return not_found("effect parameter not found");
            }
            PrimitiveEditCommand inverse = make_set_effect_param(command.parent, command.target,
                                                        command.param_name, existing->second);
            iterator->params.constants[command.param_name] = *command.value;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetEffectKeyframe: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto effect_it = std::find_if(clip->effects.begin(), clip->effects.end(),
                                          [&command](const Effect& effect) {
                                              return effect.id == command.target;
                                          });
            if (effect_it == clip->effects.end()) {
                return not_found("effect not found");
            }
            if (command.param_name.empty()) {
                return invalid("effect parameter name is missing");
            }
            PrimitiveEditCommand inverse;
            if (const auto existing = effect_it->params.tracks.find(command.param_name);
                existing != effect_it->params.tracks.end()) {
                inverse = make_set_effect_keyframe(command.parent, command.target,
                                                   command.param_name, existing->second.keys);
            } else if (const auto constant = effect_it->params.constants.find(command.param_name);
                       constant != effect_it->params.constants.end()) {
                inverse = make_set_effect_param(command.parent, command.target,
                                                command.param_name, constant->second);
            } else {
                inverse = make_remove_effect_keyframe(command.parent, command.target,
                                                      command.param_name);
            }
            KeyframeTrack track;
            track.keys = command.keyframes;
            effect_it->params.set_track(command.param_name, std::move(track));
            return inverse;
        }
        case PrimitiveEditCommandKind::RemoveEffectKeyframe: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto effect_it = std::find_if(clip->effects.begin(), clip->effects.end(),
                                          [&command](const Effect& effect) {
                                              return effect.id == command.target;
                                          });
            if (effect_it == clip->effects.end()) {
                return not_found("effect not found");
            }
            const auto existing = effect_it->params.tracks.find(command.param_name);
            if (existing == effect_it->params.tracks.end()) {
                return not_found("effect keyframe track not found");
            }
            PrimitiveEditCommand inverse = make_set_effect_keyframe(
                command.parent, command.target, command.param_name, existing->second.keys);
            effect_it->params.tracks.erase(existing);
            return inverse;
        }
        case PrimitiveEditCommandKind::SetEffectEnabled: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto iterator = std::find_if(clip->effects.begin(), clip->effects.end(),
                                         [&command](const Effect& effect) {
                                             return effect.id == command.target;
                                         });
            if (iterator == clip->effects.end()) {
                return not_found("effect not found");
            }
            PrimitiveEditCommand inverse =
                make_set_effect_enabled(command.parent, command.target, iterator->enabled);
            iterator->enabled = command.enabled;
            return inverse;
        }
        case PrimitiveEditCommandKind::ReplaceFolders: {
            std::vector<Folder> previous = std::move(timeline.folders);
            timeline.folders = command.folders_snapshot;
            base::Status status = timeline.validate();
            if (!status.ok()) {
                timeline.folders = std::move(previous);
                return status;
            }
            return make_replace_folders(std::move(previous));
        }
        case PrimitiveEditCommandKind::ReplaceNodeGroups: {
            std::vector<NodeGroup> previous = std::move(timeline.node_groups);
            timeline.node_groups = command.node_groups_snapshot;
            base::Status status = timeline.validate();
            if (!status.ok()) {
                timeline.node_groups = std::move(previous);
                return status;
            }
            return make_replace_node_groups(std::move(previous));
        }
        case PrimitiveEditCommandKind::ReplaceUiState: {
            std::map<std::string, std::string> previous = std::move(timeline.ui_state);
            timeline.ui_state = command.ui_state;
            return make_replace_ui_state(std::move(previous));
        }
        case PrimitiveEditCommandKind::AddTransition: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            if (command.transition.id.is_nil()) {
                return invalid("transition id is nil");
            }
            for (const Transition& existing : clip->transitions) {
                if (existing.id == command.transition.id) {
                    return base::Status::error(base::ErrorCode::kAlreadyExists,
                                               "transition already exists");
                }
            }
            Clip candidate = *clip;
            candidate.transitions.push_back(command.transition);
            base::Status status = timeline.validate_clip(candidate);
            if (!status.ok()) {
                return status;
            }
            clip->transitions.push_back(command.transition);
            return make_remove_transition(command.parent, command.transition.id);
        }
        case PrimitiveEditCommandKind::RemoveTransition: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            const auto iterator =
                std::find_if(clip->transitions.begin(), clip->transitions.end(),
                             [&command](const Transition& transition) {
                                 return transition.id == command.target;
                             });
            if (iterator == clip->transitions.end()) {
                return not_found("transition not found");
            }
            Transition removed = *iterator;
            clip->transitions.erase(iterator);
            return make_add_transition(command.parent, std::move(removed));
        }
        case PrimitiveEditCommandKind::SetTransitionParam: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto iterator = std::find_if(clip->transitions.begin(), clip->transitions.end(),
                                         [&command](const Transition& transition) {
                                             return transition.id == command.target;
                                         });
            if (iterator == clip->transitions.end()) {
                return not_found("transition not found");
            }
            if (command.param_name.empty() || !command.value.has_value()) {
                return invalid("transition parameter name or value is missing");
            }
            if (iterator->params.is_animated(command.param_name)) {
                return invalid("transition parameter is animated");
            }
            PrimitiveEditCommand inverse;
            const auto existing = iterator->params.constants.find(command.param_name);
            if (existing == iterator->params.constants.end()) {
                inverse =
                    make_remove_transition_param(command.parent, command.target,
                                                 command.param_name);
            } else {
                inverse = make_set_transition_param(command.parent, command.target,
                                                    command.param_name, existing->second);
            }
            iterator->params.set(command.param_name, *command.value);
            return inverse;
        }
        case PrimitiveEditCommandKind::RemoveTransitionParam: {
            Clip* clip = timeline.find_clip(command.parent);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            auto iterator = std::find_if(clip->transitions.begin(), clip->transitions.end(),
                                         [&command](const Transition& transition) {
                                             return transition.id == command.target;
                                         });
            if (iterator == clip->transitions.end()) {
                return not_found("transition not found");
            }
            const auto existing = iterator->params.constants.find(command.param_name);
            if (existing == iterator->params.constants.end()) {
                return not_found("transition parameter not found");
            }
            PrimitiveEditCommand inverse = make_set_transition_param(
                command.parent, command.target, command.param_name, existing->second);
            iterator->params.erase(command.param_name);
            return inverse;
        }
        case PrimitiveEditCommandKind::SetProjectFrameRate: {
            if (!command.rate.valid() || command.rate.num == 0) {
                return invalid("project frame rate is invalid");
            }
            PrimitiveEditCommand inverse =
                make_set_project_frame_rate(timeline.project_frame_rate);
            timeline.project_frame_rate = command.rate;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetProjectName: {
            PrimitiveEditCommand inverse = make_set_project_name(timeline.project_name);
            timeline.project_name = command.text;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetProjectResolution: {
            if (!command.resolution.valid()) {
                return invalid("project resolution is invalid");
            }
            PrimitiveEditCommand inverse =
                make_set_project_resolution(timeline.resolution);
            timeline.resolution = command.resolution;
            return inverse;
        }
        case PrimitiveEditCommandKind::SetProjectAudioSampleRate: {
            if (command.index <= 0) {
                return invalid("audio sample rate is invalid");
            }
            PrimitiveEditCommand inverse =
                make_set_project_audio_sample_rate(timeline.audio_sample_rate);
            timeline.audio_sample_rate = command.index;
            return inverse;
        }
        case PrimitiveEditCommandKind::SplitClip:
            return invalid("split command must be normalized before execution");
    }
    return invalid("unknown edit command kind");
}

base::Result<std::vector<PrimitiveEditCommand>> EditSession::execute_sequence(
    Timeline& timeline, const std::vector<PrimitiveEditCommand>& commands) const {
    std::vector<PrimitiveEditCommand> inverse;
    inverse.reserve(commands.size());
    for (const PrimitiveEditCommand& command : commands) {
        auto result = execute_primitive(timeline, command);
        if (!result.ok()) {
            return result.status();
        }
        inverse.push_back(std::move(result).value());
    }
    return inverse;
}

base::Status EditSession::apply(const PrimitiveEditCommand& command, std::string label) {
    auto normalized = normalize(timeline_, command);
    if (!normalized.ok()) {
        return normalized.status();
    }
    Timeline working = timeline_;
    auto inverse = execute_sequence(working, normalized.value());
    if (!inverse.ok()) {
        return inverse.status();
    }
    const base::Status validation = working.validate();
    if (!validation.ok()) {
        return validation;
    }

    HistoryEntry entry;
    entry.label = label.empty() ? "Edit" : std::move(label);
    entry.forward = std::move(normalized).value();
    entry.inverse = std::move(inverse).value();
    timeline_ = std::move(working);

    if (in_transaction()) {
        if (transaction_entry_.forward.empty() && !entry.label.empty()) {
            transaction_entry_.label = entry.label;
        }
        transaction_entry_.forward.insert(transaction_entry_.forward.end(), entry.forward.begin(),
                                          entry.forward.end());
        transaction_entry_.inverse.insert(transaction_entry_.inverse.end(), entry.inverse.begin(),
                                          entry.inverse.end());
        dirty_ = true;
        return base::Status::success();
    }

    redo_stack_.clear();
    undo_stack_.push_back(std::move(entry));
    return commit_and_publish();
}

void EditSession::begin_transaction(const std::string& label) {
    if (transaction_depth_ == 0) {
        transaction_start_ = timeline_;
        transaction_entry_ = HistoryEntry{};
        transaction_entry_.label = label;
        transaction_label_ = label;
        dirty_ = false;
    }
    ++transaction_depth_;
}

base::Status EditSession::commit_transaction() {
    if (transaction_depth_ == 0) {
        return invalid("no active transaction");
    }
    --transaction_depth_;
    if (transaction_depth_ > 0) {
        return base::Status::success();
    }
    const bool has_changes = !transaction_entry_.forward.empty();
    HistoryEntry entry = std::move(transaction_entry_);
    transaction_entry_ = HistoryEntry{};
    transaction_label_.clear();
    dirty_ = false;
    if (!has_changes) {
        return base::Status::success();
    }
    if (entry.label.empty()) {
        entry.label = "Edit";
    }
    redo_stack_.clear();
    undo_stack_.push_back(std::move(entry));
    return commit_and_publish();
}

void EditSession::rollback_transaction() {
    if (transaction_depth_ == 0) {
        return;
    }
    timeline_ = transaction_start_;
    timeline_.version = version_;
    transaction_depth_ = 0;
    transaction_label_.clear();
    dirty_ = false;
    transaction_entry_ = HistoryEntry{};
}

base::Status EditSession::undo() {
    if (in_transaction()) {
        return invalid("cannot undo inside transaction");
    }
    if (undo_stack_.empty()) {
        return not_found("undo stack is empty");
    }
    HistoryEntry entry = undo_stack_.back();
    Timeline working = timeline_;
    std::vector<PrimitiveEditCommand> inverse_reversed(entry.inverse.rbegin(),
                                                       entry.inverse.rend());
    auto result = execute_sequence(working, inverse_reversed);
    if (!result.ok()) {
        return result.status();
    }
    if (const base::Status validation = working.validate(); !validation.ok()) {
        return validation;
    }
    timeline_ = std::move(working);
    undo_stack_.pop_back();
    redo_stack_.push_back(std::move(entry));
    return commit_and_publish();
}

base::Status EditSession::redo() {
    if (in_transaction()) {
        return invalid("cannot redo inside transaction");
    }
    if (redo_stack_.empty()) {
        return not_found("redo stack is empty");
    }
    HistoryEntry entry = redo_stack_.back();
    Timeline working = timeline_;
    auto result = execute_sequence(working, entry.forward);
    if (!result.ok()) {
        return result.status();
    }
    if (const base::Status validation = working.validate(); !validation.ok()) {
        return validation;
    }
    timeline_ = std::move(working);
    redo_stack_.pop_back();
    undo_stack_.push_back(std::move(entry));
    return commit_and_publish();
}

base::Status EditSession::commit_and_publish() {
    ++version_;
    timeline_.version = version_;
    publish();
    return persist(timeline_);
}

void EditSession::publish() {
    snapshot_ = std::make_shared<const Timeline>(timeline_);
    if (publish_callback_) {
        publish_callback_(snapshot_);
    }
}

base::Status EditSession::persist(const Timeline& timeline) {
    if (!store_) {
        return base::Status::success();
    }
    base::Status status = store_->save_snapshot(timeline);
    if (!status.ok()) {
        return status;
    }
    return store_->save_recovery_point(timeline);
}

}  // namespace rookie::nle
