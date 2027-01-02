#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "nle/types.h"

namespace rookie::nle {

struct AddTrackCommand {
    TrackKind kind{TrackKind::Video};
    int layer{0};
    std::string name{};
    std::optional<TrackId> parent{};
    std::optional<EffectType> effect_type{};
    std::map<std::string, ParamValue> params{};
    FrameRange active_range{};
    std::optional<FolderId> folder{};

    bool operator==(const AddTrackCommand&) const noexcept = default;
};

struct RemoveTrackCommand {
    TrackId track{};

    bool operator==(const RemoveTrackCommand&) const noexcept = default;
};

struct MoveTrackCommand {
    TrackId track{};
    int index{0};

    bool operator==(const MoveTrackCommand&) const noexcept = default;
};

struct SetTrackEnabledCommand {
    TrackId track{};
    bool enabled{true};

    bool operator==(const SetTrackEnabledCommand&) const noexcept = default;
};

struct SetTrackLockedCommand {
    TrackId track{};
    bool locked{false};

    bool operator==(const SetTrackLockedCommand&) const noexcept = default;
};

struct SetTrackMutedCommand {
    TrackId track{};
    bool muted{false};

    bool operator==(const SetTrackMutedCommand&) const noexcept = default;
};

struct SetTrackSoloCommand {
    TrackId track{};
    bool solo{false};

    bool operator==(const SetTrackSoloCommand&) const noexcept = default;
};

struct RenameTrackCommand {
    TrackId track{};
    std::string name{};

    bool operator==(const RenameTrackCommand&) const noexcept = default;
};

struct DetachAudioTrackCommand {
    TrackId track{};

    bool operator==(const DetachAudioTrackCommand&) const noexcept = default;
};

struct AttachAudioTrackCommand {
    TrackId track{};
    TrackId video_track{};

    bool operator==(const AttachAudioTrackCommand&) const noexcept = default;
};

struct InsertClipCommand {
    TrackId track{};
    MediaId media{};
    std::optional<TimelineId> nested_timeline{};
    FrameRange timeline_range{};
    FrameRange source_range{};
    Rational speed{1, 1};
    std::string name{};
    bool link_audio{true};

    bool operator==(const InsertClipCommand&) const noexcept = default;
};

struct RemoveClipCommand {
    ClipId clip{};
    bool ripple{false};

    bool operator==(const RemoveClipCommand&) const noexcept = default;
};

struct MoveClipCommand {
    ClipId clip{};
    FrameNumber start{0};

    bool operator==(const MoveClipCommand&) const noexcept = default;
};

struct TrimClipCommand {
    ClipId clip{};
    FrameRange timeline_range{};
    FrameRange source_range{};

    bool operator==(const TrimClipCommand&) const noexcept = default;
};

struct SplitClipCommand {
    ClipId clip{};
    FrameNumber frame{0};

    bool operator==(const SplitClipCommand&) const noexcept = default;
};

struct CopyClipCommand {
    ClipId clip{};
    std::optional<TrackId> target_track{};
    std::optional<FrameNumber> start{};
    bool copy_effects{true};
    bool copy_transitions{true};
    bool link_audio{true};

    bool operator==(const CopyClipCommand&) const noexcept = default;
};

struct SetClipNameCommand {
    ClipId clip{};
    std::string name{};

    bool operator==(const SetClipNameCommand&) const noexcept = default;
};

struct SetClipSpeedCommand {
    ClipId clip{};
    Rational speed{1, 1};

    bool operator==(const SetClipSpeedCommand&) const noexcept = default;
};

struct ReplaceClipSourceCommand {
    ClipId clip{};
    MediaId media{};
    std::optional<TimelineId> nested_timeline{};
    FrameRange source_range{};

    bool operator==(const ReplaceClipSourceCommand&) const noexcept = default;
};

struct AddEffectCommand {
    ClipId clip{};
    EffectType type{EffectType::Brightness};
    std::map<std::string, ParamValue> params{};
    FrameRange active_range{};

    bool operator==(const AddEffectCommand&) const noexcept = default;
};

struct RemoveEffectCommand {
    ClipId clip{};
    EffectId effect{};

    bool operator==(const RemoveEffectCommand&) const noexcept = default;
};

struct SetEffectParamCommand {
    ClipId clip{};
    EffectId effect{};
    std::string param{};
    ParamValue value{std::int64_t{0}};

    bool operator==(const SetEffectParamCommand&) const noexcept = default;
};

struct SetEffectKeyframeCommand {
    ClipId clip{};
    EffectId effect{};
    std::string param{};
    std::vector<KeyframeSnapshot> keyframes{};

    bool operator==(const SetEffectKeyframeCommand&) const noexcept = default;
};

struct RemoveEffectKeyframeCommand {
    ClipId clip{};
    EffectId effect{};
    std::string param{};

    bool operator==(const RemoveEffectKeyframeCommand&) const noexcept = default;
};

struct ReorderEffectCommand {
    ClipId clip{};
    EffectId effect{};
    int index{0};

    bool operator==(const ReorderEffectCommand&) const noexcept = default;
};

struct SetEffectActiveRangeCommand {
    ClipId clip{};
    EffectId effect{};
    FrameRange active_range{};

    bool operator==(const SetEffectActiveRangeCommand&) const noexcept = default;
};

struct AddTrackEffectCommand {
    TrackId track{};
    EffectType type{EffectType::Brightness};
    std::map<std::string, ParamValue> params{};
    FrameRange active_range{};

    bool operator==(const AddTrackEffectCommand&) const noexcept = default;
};

struct RemoveTrackEffectCommand {
    TrackId track{};
    EffectId effect{};

    bool operator==(const RemoveTrackEffectCommand&) const noexcept = default;
};

struct SetTrackEffectParamCommand {
    TrackId track{};
    EffectId effect{};
    std::string param{};
    ParamValue value{std::int64_t{0}};

    bool operator==(const SetTrackEffectParamCommand&) const noexcept = default;
};

struct SetTrackEffectKeyframeCommand {
    TrackId track{};
    EffectId effect{};
    std::string param{};
    std::vector<KeyframeSnapshot> keyframes{};

    bool operator==(const SetTrackEffectKeyframeCommand&) const noexcept = default;
};

struct RemoveTrackEffectKeyframeCommand {
    TrackId track{};
    EffectId effect{};
    std::string param{};

    bool operator==(const RemoveTrackEffectKeyframeCommand&) const noexcept = default;
};

struct SetTrackEffectActiveRangeCommand {
    TrackId track{};
    EffectId effect{};
    FrameRange active_range{};

    bool operator==(const SetTrackEffectActiveRangeCommand&) const noexcept = default;
};

struct AddTransitionCommand {
    ClipId clip{};
    Boundary boundary{Boundary::Out};
    TransKind kind{TransKind::CrossDissolve};
    FrameNumber duration{0};
    std::map<std::string, ParamValue> params{};

    bool operator==(const AddTransitionCommand&) const noexcept = default;
};

struct RemoveTransitionCommand {
    ClipId clip{};
    TransitionId transition{};

    bool operator==(const RemoveTransitionCommand&) const noexcept = default;
};

struct SetTransitionParamCommand {
    ClipId clip{};
    TransitionId transition{};
    std::string param{};
    ParamValue value{std::int64_t{0}};

    bool operator==(const SetTransitionParamCommand&) const noexcept = default;
};

struct AddModifierCommand {
    ClipId clip{};
    std::string type_id{};
    std::uint32_t type_version{0};
    std::map<std::string, ParamValue> params{};
    FrameRange active_range{};

    bool operator==(const AddModifierCommand&) const noexcept = default;
};

struct AddTrackModifierCommand {
    TrackId track{};
    std::string type_id{};
    std::uint32_t type_version{0};
    std::map<std::string, ParamValue> params{};
    FrameRange active_range{};

    bool operator==(const AddTrackModifierCommand&) const noexcept = default;
};

struct AddTransitionNodeCommand {
    ClipId clip{};
    Boundary boundary{Boundary::Out};
    std::string type_id{};
    std::uint32_t type_version{0};
    FrameNumber duration{0};
    std::map<std::string, ParamValue> params{};

    bool operator==(const AddTransitionNodeCommand&) const noexcept = default;
};

struct CreateFolderCommand {
    FolderId id{};
    std::optional<FolderId> parent{};
    std::string name{};

    bool operator==(const CreateFolderCommand&) const noexcept = default;
};

struct RenameFolderCommand {
    FolderId folder{};
    std::string name{};

    bool operator==(const RenameFolderCommand&) const noexcept = default;
};

struct RemoveFolderCommand {
    FolderId folder{};
    bool cascade{true};

    bool operator==(const RemoveFolderCommand&) const noexcept = default;
};

struct MoveFolderCommand {
    FolderId folder{};
    std::optional<FolderId> new_parent{};

    bool operator==(const MoveFolderCommand&) const noexcept = default;
};

struct SetFolderExpandedCommand {
    FolderId folder{};
    bool expanded{true};

    bool operator==(const SetFolderExpandedCommand&) const noexcept = default;
};

struct MoveTrackToFolderCommand {
    TrackId track{};
    std::optional<FolderId> folder{};
    int index{-1};

    bool operator==(const MoveTrackToFolderCommand&) const noexcept = default;
};

struct SetModifierEnabledCommand {
    ClipId clip{};
    ModifierId modifier{};
    bool enabled{true};

    bool operator==(const SetModifierEnabledCommand&) const noexcept = default;
};

struct CopyModifierCommand {
    ClipId clip{};
    ModifierId modifier{};
    std::optional<int> target_index{};

    bool operator==(const CopyModifierCommand&) const noexcept = default;
};

struct CreateNodeGroupCommand {
    NodeGroupId id{};
    std::string name{};
    std::string asset_id{};

    bool operator==(const CreateNodeGroupCommand&) const noexcept = default;
};

struct AddNodeCommand {
    NodeGroupId group{};
    std::string type{};
    float x{0.0F};
    float y{0.0F};
    NodeId id{};

    bool operator==(const AddNodeCommand&) const noexcept = default;
};

struct RemoveNodeCommand {
    NodeGroupId group{};
    NodeId node{};

    bool operator==(const RemoveNodeCommand&) const noexcept = default;
};

struct MoveNodeCommand {
    NodeGroupId group{};
    NodeId node{};
    float x{0.0F};
    float y{0.0F};

    bool operator==(const MoveNodeCommand&) const noexcept = default;
};

struct ConnectSocketsCommand {
    NodeGroupId group{};
    NodeId from{};
    int from_socket{0};
    NodeId to{};
    int to_socket{0};

    bool operator==(const ConnectSocketsCommand&) const noexcept = default;
};

struct DisconnectSocketsCommand {
    NodeGroupId group{};
    NodeId from{};
    int from_socket{0};
    NodeId to{};
    int to_socket{0};

    bool operator==(const DisconnectSocketsCommand&) const noexcept = default;
};

struct SetNodeParamCommand {
    NodeGroupId group{};
    NodeId node{};
    std::string param{};
    ParamValue value{std::int64_t{0}};

    bool operator==(const SetNodeParamCommand&) const noexcept = default;
};

struct SetNodeFieldLinkCommand {
    NodeGroupId group{};
    NodeId node{};
    std::string param{};
    NodeId field{};
    int socket{0};
    FieldDomain domain{FieldDomain::Frame};

    bool operator==(const SetNodeFieldLinkCommand&) const noexcept = default;
};

struct ClearNodeFieldLinkCommand {
    NodeGroupId group{};
    NodeId node{};
    std::string param{};

    bool operator==(const ClearNodeFieldLinkCommand&) const noexcept = default;
};

struct SetProjectSettingsCommand {
    ProjectSettings settings{};

    bool operator==(const SetProjectSettingsCommand&) const noexcept = default;
};

using EditCommand = std::variant<
    AddTrackCommand, RemoveTrackCommand, MoveTrackCommand, SetTrackEnabledCommand,
    SetTrackLockedCommand, SetTrackMutedCommand, SetTrackSoloCommand, RenameTrackCommand,
    DetachAudioTrackCommand, AttachAudioTrackCommand, InsertClipCommand, RemoveClipCommand,
    MoveClipCommand, TrimClipCommand, SplitClipCommand, CopyClipCommand, SetClipNameCommand,
    SetClipSpeedCommand, ReplaceClipSourceCommand, AddEffectCommand, RemoveEffectCommand,
    SetEffectParamCommand, SetEffectKeyframeCommand, RemoveEffectKeyframeCommand,
    ReorderEffectCommand, SetEffectActiveRangeCommand, AddTrackEffectCommand,
    RemoveTrackEffectCommand, SetTrackEffectParamCommand, SetTrackEffectKeyframeCommand,
    RemoveTrackEffectKeyframeCommand, SetTrackEffectActiveRangeCommand, AddTransitionCommand,
    RemoveTransitionCommand, SetTransitionParamCommand, AddModifierCommand, AddTrackModifierCommand,
    AddTransitionNodeCommand, CreateFolderCommand, RenameFolderCommand, RemoveFolderCommand,
    MoveFolderCommand, SetFolderExpandedCommand, MoveTrackToFolderCommand,
    SetModifierEnabledCommand, CopyModifierCommand, CreateNodeGroupCommand, AddNodeCommand,
    RemoveNodeCommand, MoveNodeCommand, ConnectSocketsCommand, DisconnectSocketsCommand,
    SetNodeParamCommand, SetNodeFieldLinkCommand, ClearNodeFieldLinkCommand,
    SetProjectSettingsCommand>;

[[nodiscard]] std::string command_label(const EditCommand& command);

}  // namespace rookie::nle
