#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "timeline/timeline.h"

namespace rookie::nle {

enum class PrimitiveEditCommandKind {
    AddClip,
    RemoveClip,
    MoveClip,
    TrimClip,
    ReplaceClip,
    SplitClip,
    AddTrack,
    RemoveTrack,
    SetTrackEnabled,
    SetTrackLocked,
    SetTrackMuted,
    SetTrackSolo,
    SetTrackName,
    SetTrackLayer,
    SetTrackParent,
    AddTrackEffect,
    RemoveTrackEffect,
    SetTrackEffectParam,
    SetTrackEffectKeyframe,
    RemoveTrackEffectKeyframe,
    SetTrackEffectActiveRange,
    SetClipName,
    AddEffect,
    RemoveEffect,
    SetEffectParam,
    SetEffectKeyframe,
    RemoveEffectKeyframe,
    AddTransition,
    RemoveTransition,
    SetTransitionParam,
    RemoveTransitionParam,
    SetProjectFrameRate,
    SetProjectName,
    SetProjectResolution,
    SetProjectAudioSampleRate,
    SetEffectEnabled,
    ReplaceFolders,
    ReplaceNodeGroups,
    ReplaceUiState,
};

struct PrimitiveEditCommand {
    using Kind = PrimitiveEditCommandKind;

    PrimitiveEditCommandKind kind{PrimitiveEditCommandKind::AddClip};
    UUID128 target{};
    UUID128 parent{};
    UUID128 split_right_id{};
    Clip clip{};
    Track track{};
    Effect effect{};
    Transition transition{};
    FrameRange timeline_range{};
    FrameRange source_range{};
    FrameNumber frame{0};
    std::string param_name{};
    std::optional<ParamValue> value{};
    std::string text{};
    std::vector<Keyframe> keyframes{};
    Rational rate{30, 1};
    Resolution resolution{1920, 1080};
    int index{0};
    bool enabled{true};
    bool locked{false};
    bool muted{false};
    bool solo{false};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<UUID128> linked_track_id{};
    FrameRange active_range{};
    bool replace_animated{false};
    std::vector<Track> tracks_snapshot{};
    std::vector<Folder> folders_snapshot{};
    std::vector<NodeGroup> node_groups_snapshot{};
    std::map<std::string, std::string> ui_state{};
    std::vector<Clip> clips_snapshot{};
};

[[nodiscard]] PrimitiveEditCommand make_add_track(Track track);
[[nodiscard]] PrimitiveEditCommand make_remove_track(TrackId track_id);
[[nodiscard]] PrimitiveEditCommand make_set_track_enabled(TrackId track_id, bool enabled);
[[nodiscard]] PrimitiveEditCommand make_set_track_locked(TrackId track_id, bool locked);
[[nodiscard]] PrimitiveEditCommand make_set_track_muted(TrackId track_id, bool muted);
[[nodiscard]] PrimitiveEditCommand make_set_track_solo(TrackId track_id, bool solo);
[[nodiscard]] PrimitiveEditCommand make_set_track_name(TrackId track_id, std::string name);
[[nodiscard]] PrimitiveEditCommand make_set_track_layer(TrackId track_id, int layer);
[[nodiscard]] PrimitiveEditCommand make_set_track_parent(
    TrackId track_id, std::optional<TrackId> parent_id,
    TrackLinkState link_state = TrackLinkState::None,
    std::optional<UUID128> linked_track_id = std::nullopt);
[[nodiscard]] PrimitiveEditCommand make_add_track_effect(
    TrackId track_id, Effect effect, std::optional<int> index = std::nullopt);
[[nodiscard]] PrimitiveEditCommand make_remove_track_effect(TrackId track_id,
                                                            EffectId effect_id);
[[nodiscard]] PrimitiveEditCommand make_set_track_effect_param(TrackId track_id,
                                                               EffectId effect_id,
                                                               std::string name,
                                                               ParamValue value);
[[nodiscard]] PrimitiveEditCommand make_set_track_effect_keyframe(
    TrackId track_id, EffectId effect_id, std::string name, std::vector<Keyframe> keyframes);
[[nodiscard]] PrimitiveEditCommand make_remove_track_effect_keyframe(TrackId track_id,
                                                                      EffectId effect_id,
                                                                      std::string name);
[[nodiscard]] PrimitiveEditCommand make_set_track_effect_active_range(
    TrackId track_id, EffectId effect_id, FrameRange active_range);
[[nodiscard]] PrimitiveEditCommand make_add_clip(TrackId track_id, Clip clip);
[[nodiscard]] PrimitiveEditCommand make_remove_clip(ClipId clip_id);
[[nodiscard]] PrimitiveEditCommand make_move_clip(ClipId clip_id, FrameNumber new_start);
[[nodiscard]] PrimitiveEditCommand make_trim_clip(ClipId clip_id, FrameRange timeline_range,
                                                  FrameRange source_range);
[[nodiscard]] PrimitiveEditCommand make_replace_clip(Clip clip);
[[nodiscard]] PrimitiveEditCommand make_split_clip(ClipId clip_id, FrameNumber frame);
[[nodiscard]] PrimitiveEditCommand make_split_clip_with_id(ClipId clip_id, FrameNumber frame,
                                                           ClipId right_id);
[[nodiscard]] PrimitiveEditCommand make_set_clip_name(ClipId clip_id, std::string name);
[[nodiscard]] PrimitiveEditCommand make_add_effect(ClipId clip_id, Effect effect,
                                                   std::optional<int> index = std::nullopt);
[[nodiscard]] PrimitiveEditCommand make_remove_effect(ClipId clip_id, EffectId effect_id);
[[nodiscard]] PrimitiveEditCommand make_set_effect_enabled(ClipId clip_id, EffectId effect_id,
                                                           bool enabled);
[[nodiscard]] PrimitiveEditCommand make_set_effect_param(ClipId clip_id, EffectId effect_id,
                                                          std::string name, ParamValue value);
[[nodiscard]] PrimitiveEditCommand make_set_effect_keyframe(ClipId clip_id, EffectId effect_id,
                                                             std::string name,
                                                             std::vector<Keyframe> keyframes);
[[nodiscard]] PrimitiveEditCommand make_remove_effect_keyframe(ClipId clip_id,
                                                                EffectId effect_id,
                                                                std::string name);
[[nodiscard]] PrimitiveEditCommand make_add_transition(ClipId clip_id, Transition transition);
[[nodiscard]] PrimitiveEditCommand make_remove_transition(ClipId clip_id,
                                                           TransitionId transition_id);
[[nodiscard]] PrimitiveEditCommand make_set_transition_param(ClipId clip_id,
                                                             TransitionId transition_id,
                                                             std::string name, ParamValue value);
[[nodiscard]] PrimitiveEditCommand make_remove_transition_param(ClipId clip_id,
                                                                TransitionId transition_id,
                                                                std::string name);
[[nodiscard]] PrimitiveEditCommand make_set_project_frame_rate(Rational rate);
[[nodiscard]] PrimitiveEditCommand make_set_project_name(std::string name);
[[nodiscard]] PrimitiveEditCommand make_set_project_resolution(Resolution resolution);
[[nodiscard]] PrimitiveEditCommand make_set_project_audio_sample_rate(int sample_rate);
[[nodiscard]] PrimitiveEditCommand make_replace_folders(std::vector<Folder> folders);
[[nodiscard]] PrimitiveEditCommand make_replace_node_groups(std::vector<NodeGroup> groups);
[[nodiscard]] PrimitiveEditCommand make_replace_ui_state(
    std::map<std::string, std::string> ui_state);

}  // namespace rookie::nle
