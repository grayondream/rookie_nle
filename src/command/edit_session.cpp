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

EditCommand make_add_track(Track track) {
    EditCommand command;
    command.kind = EditCommandKind::AddTrack;
    command.target = track.id;
    command.track = std::move(track);
    return command;
}

EditCommand make_remove_track(TrackId track_id) {
    EditCommand command;
    command.kind = EditCommandKind::RemoveTrack;
    command.target = track_id;
    return command;
}

EditCommand make_set_track_enabled(TrackId track_id, bool enabled) {
    EditCommand command;
    command.kind = EditCommandKind::SetTrackEnabled;
    command.target = track_id;
    command.enabled = enabled;
    return command;
}

EditCommand make_add_clip(TrackId track_id, Clip clip) {
    EditCommand command;
    command.kind = EditCommandKind::AddClip;
    command.parent = track_id;
    command.target = clip.id;
    command.clip = std::move(clip);
    return command;
}

EditCommand make_remove_clip(ClipId clip_id) {
    EditCommand command;
    command.kind = EditCommandKind::RemoveClip;
    command.target = clip_id;
    return command;
}

EditCommand make_move_clip(ClipId clip_id, FrameNumber new_start) {
    EditCommand command;
    command.kind = EditCommandKind::MoveClip;
    command.target = clip_id;
    command.frame = new_start;
    return command;
}

EditCommand make_trim_clip(ClipId clip_id, FrameRange timeline_range, FrameRange source_range) {
    EditCommand command;
    command.kind = EditCommandKind::TrimClip;
    command.target = clip_id;
    command.timeline_range = timeline_range;
    command.source_range = source_range;
    return command;
}

EditCommand make_replace_clip(Clip clip) {
    EditCommand command;
    command.kind = EditCommandKind::ReplaceClip;
    command.target = clip.id;
    command.clip = std::move(clip);
    return command;
}

EditCommand make_split_clip(ClipId clip_id, FrameNumber frame) {
    EditCommand command;
    command.kind = EditCommandKind::SplitClip;
    command.target = clip_id;
    command.frame = frame;
    return command;
}

EditCommand make_add_effect(ClipId clip_id, Effect effect) {
    EditCommand command;
    command.kind = EditCommandKind::AddEffect;
    command.parent = clip_id;
    command.target = effect.id;
    command.effect = std::move(effect);
    return command;
}

EditCommand make_remove_effect(ClipId clip_id, EffectId effect_id) {
    EditCommand command;
    command.kind = EditCommandKind::RemoveEffect;
    command.parent = clip_id;
    command.target = effect_id;
    return command;
}

EditCommand make_set_effect_param(ClipId clip_id, EffectId effect_id, std::string name,
                                  ParamValue value) {
    EditCommand command;
    command.kind = EditCommandKind::SetEffectParam;
    command.parent = clip_id;
    command.target = effect_id;
    command.param_name = std::move(name);
    command.value = std::move(value);
    return command;
}

EditCommand make_add_transition(ClipId clip_id, Transition transition) {
    EditCommand command;
    command.kind = EditCommandKind::AddTransition;
    command.parent = clip_id;
    command.target = transition.id;
    command.transition = std::move(transition);
    return command;
}

EditCommand make_remove_transition(ClipId clip_id, TransitionId transition_id) {
    EditCommand command;
    command.kind = EditCommandKind::RemoveTransition;
    command.parent = clip_id;
    command.target = transition_id;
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

base::Result<std::vector<EditCommand>> EditSession::normalize(
    const Timeline& timeline, const EditCommand& command) const {
    if (command.kind != EditCommandKind::SplitClip) {
        return std::vector<EditCommand>{command};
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
    right.id = generate_uuid_v7();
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
    std::vector<EditCommand> commands;
    commands.push_back(make_replace_clip(left));
    commands.push_back(make_add_clip(track->id, right));
    return commands;
}

base::Result<EditCommand> EditSession::execute_primitive(Timeline& timeline,
                                                         const EditCommand& command) const {
    switch (command.kind) {
        case EditCommandKind::AddTrack: {
            base::Status status = timeline.add_track(command.track);
            if (!status.ok()) {
                return status;
            }
            return make_remove_track(command.track.id);
        }
        case EditCommandKind::RemoveTrack: {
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
        case EditCommandKind::SetTrackEnabled: {
            Track* track = timeline.find_track(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            EditCommand inverse;
            inverse.kind = EditCommandKind::SetTrackEnabled;
            inverse.target = command.target;
            inverse.enabled = track->enabled;
            track->enabled = command.enabled;
            return inverse;
        }
        case EditCommandKind::AddClip: {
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
        case EditCommandKind::RemoveClip: {
            const Track* track = timeline.find_track_of_clip(command.target);
            const Clip* clip = timeline.find_clip(command.target);
            if (track == nullptr || clip == nullptr) {
                return not_found("clip not found");
            }
            EditCommand inverse = make_add_clip(track->id, *clip);
            base::Status status = timeline.remove_clip(command.target);
            if (!status.ok()) {
                return status;
            }
            return inverse;
        }
        case EditCommandKind::MoveClip: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            Track* track = timeline.find_track_of_clip(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            EditCommand inverse = make_move_clip(command.target, clip->timeline_range.start);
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
        case EditCommandKind::TrimClip: {
            Clip* clip = timeline.find_clip(command.target);
            if (clip == nullptr) {
                return not_found("clip not found");
            }
            Track* track = timeline.find_track_of_clip(command.target);
            if (track == nullptr) {
                return not_found("track not found");
            }
            EditCommand inverse =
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
        case EditCommandKind::ReplaceClip: {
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
            EditCommand inverse = make_replace_clip(*clip);
            *clip = std::move(replacement);
            return inverse;
        }
        case EditCommandKind::AddEffect: {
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
            Clip candidate = *clip;
            candidate.effects.push_back(command.effect);
            base::Status status = timeline.validate_clip(candidate);
            if (!status.ok()) {
                return status;
            }
            clip->effects.push_back(command.effect);
            return make_remove_effect(command.parent, command.effect.id);
        }
        case EditCommandKind::RemoveEffect: {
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
            Effect removed = *iterator;
            clip->effects.erase(iterator);
            return make_add_effect(command.parent, std::move(removed));
        }
        case EditCommandKind::SetEffectParam: {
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
            EditCommand inverse = make_set_effect_param(command.parent, command.target,
                                                        command.param_name, existing->second);
            iterator->params.constants[command.param_name] = *command.value;
            return inverse;
        }
        case EditCommandKind::AddTransition: {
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
        case EditCommandKind::RemoveTransition: {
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
        case EditCommandKind::SplitClip:
            return invalid("split command must be normalized before execution");
    }
    return invalid("unknown edit command kind");
}

base::Result<std::vector<EditCommand>> EditSession::execute_sequence(
    Timeline& timeline, const std::vector<EditCommand>& commands) const {
    std::vector<EditCommand> inverse;
    inverse.reserve(commands.size());
    for (const EditCommand& command : commands) {
        auto result = execute_primitive(timeline, command);
        if (!result.ok()) {
            return result.status();
        }
        inverse.push_back(std::move(result).value());
    }
    return inverse;
}

base::Status EditSession::apply(const EditCommand& command) {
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
    entry.forward = std::move(normalized).value();
    entry.inverse = std::move(inverse).value();
    timeline_ = std::move(working);

    if (in_transaction()) {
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

void EditSession::begin_transaction() {
    if (transaction_depth_ == 0) {
        transaction_start_ = timeline_;
        transaction_entry_ = HistoryEntry{};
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
    dirty_ = false;
    if (!has_changes) {
        return base::Status::success();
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
    std::vector<EditCommand> inverse_reversed(entry.inverse.rbegin(), entry.inverse.rend());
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
