#pragma once

#include <optional>
#include <string>
#include <vector>

#include "timeline/timeline.h"

namespace rookie::nle {

enum class EditCommandKind {
    AddClip,
    RemoveClip,
    MoveClip,
    TrimClip,
    ReplaceClip,
    SplitClip,
    AddTrack,
    RemoveTrack,
    SetTrackEnabled,
    AddEffect,
    RemoveEffect,
    SetEffectParam,
    AddTransition,
    RemoveTransition,
};

struct EditCommand {
    using Kind = EditCommandKind;

    EditCommandKind kind{EditCommandKind::AddClip};
    UUID128 target{};
    UUID128 parent{};
    Clip clip{};
    Track track{};
    Effect effect{};
    Transition transition{};
    FrameRange timeline_range{};
    FrameRange source_range{};
    FrameNumber frame{0};
    std::string param_name{};
    std::optional<ParamValue> value{};
    bool enabled{true};
};

[[nodiscard]] EditCommand make_add_track(Track track);
[[nodiscard]] EditCommand make_remove_track(TrackId track_id);
[[nodiscard]] EditCommand make_set_track_enabled(TrackId track_id, bool enabled);
[[nodiscard]] EditCommand make_add_clip(TrackId track_id, Clip clip);
[[nodiscard]] EditCommand make_remove_clip(ClipId clip_id);
[[nodiscard]] EditCommand make_move_clip(ClipId clip_id, FrameNumber new_start);
[[nodiscard]] EditCommand make_trim_clip(ClipId clip_id, FrameRange timeline_range,
                                         FrameRange source_range);
[[nodiscard]] EditCommand make_replace_clip(Clip clip);
[[nodiscard]] EditCommand make_split_clip(ClipId clip_id, FrameNumber frame);
[[nodiscard]] EditCommand make_add_effect(ClipId clip_id, Effect effect);
[[nodiscard]] EditCommand make_remove_effect(ClipId clip_id, EffectId effect_id);
[[nodiscard]] EditCommand make_set_effect_param(ClipId clip_id, EffectId effect_id,
                                                std::string name, ParamValue value);
[[nodiscard]] EditCommand make_add_transition(ClipId clip_id, Transition transition);
[[nodiscard]] EditCommand make_remove_transition(ClipId clip_id, TransitionId transition_id);

}  // namespace rookie::nle
