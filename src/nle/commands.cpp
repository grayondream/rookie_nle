#include "nle/commands.h"

#include <type_traits>

namespace rookie::nle {

std::string command_label(const EditCommand& command) {
    return std::visit(
        [](const auto& item) -> std::string {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, AddTrackCommand>) {
                return "Add Track";
            } else if constexpr (std::is_same_v<T, RemoveTrackCommand>) {
                return "Remove Track";
            } else if constexpr (std::is_same_v<T, MoveTrackCommand>) {
                return "Move Track";
            } else if constexpr (std::is_same_v<T, SetTrackEnabledCommand>) {
                return "Toggle Track";
            } else if constexpr (std::is_same_v<T, SetTrackLockedCommand>) {
                return "Lock Track";
            } else if constexpr (std::is_same_v<T, SetTrackMutedCommand>) {
                return "Mute Track";
            } else if constexpr (std::is_same_v<T, SetTrackSoloCommand>) {
                return "Solo Track";
            } else if constexpr (std::is_same_v<T, RenameTrackCommand>) {
                return "Rename Track";
            } else if constexpr (std::is_same_v<T, DetachAudioTrackCommand>) {
                return "Detach Audio Track";
            } else if constexpr (std::is_same_v<T, AttachAudioTrackCommand>) {
                return "Attach Audio Track";
            } else if constexpr (std::is_same_v<T, InsertClipCommand>) {
                return "Insert Clip";
            } else if constexpr (std::is_same_v<T, RemoveClipCommand>) {
                return "Remove Clip";
            } else if constexpr (std::is_same_v<T, MoveClipCommand>) {
                return "Move Clip";
            } else if constexpr (std::is_same_v<T, TrimClipCommand>) {
                return "Trim Clip";
            } else if constexpr (std::is_same_v<T, SplitClipCommand>) {
                return "Split Clip";
            } else if constexpr (std::is_same_v<T, CopyClipCommand>) {
                return "Copy Clip";
            } else if constexpr (std::is_same_v<T, SetClipNameCommand>) {
                return "Rename Clip";
            } else if constexpr (std::is_same_v<T, SetClipSpeedCommand>) {
                return "Set Clip Speed";
            } else if constexpr (std::is_same_v<T, ReplaceClipSourceCommand>) {
                return "Replace Clip Source";
            } else if constexpr (std::is_same_v<T, AddEffectCommand>) {
                return "Add Effect";
            } else if constexpr (std::is_same_v<T, RemoveEffectCommand>) {
                return "Remove Effect";
            } else if constexpr (std::is_same_v<T, SetEffectParamCommand>) {
                return "Set Effect Parameter";
            } else if constexpr (std::is_same_v<T, SetEffectKeyframeCommand>) {
                return "Keyframe Effect Parameter";
            } else if constexpr (std::is_same_v<T, RemoveEffectKeyframeCommand>) {
                return "Remove Effect Keyframe";
            } else if constexpr (std::is_same_v<T, ReorderEffectCommand>) {
                return "Reorder Effect";
            } else if constexpr (std::is_same_v<T, SetEffectActiveRangeCommand>) {
                return "Set Effect Range";
            } else if constexpr (std::is_same_v<T, AddTrackEffectCommand>) {
                return "Add Track Effect";
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectCommand>) {
                return "Remove Track Effect";
            } else if constexpr (std::is_same_v<T, SetTrackEffectParamCommand>) {
                return "Set Track Effect Parameter";
            } else if constexpr (std::is_same_v<T, SetTrackEffectKeyframeCommand>) {
                return "Keyframe Track Effect Parameter";
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectKeyframeCommand>) {
                return "Remove Track Effect Keyframe";
            } else if constexpr (std::is_same_v<T, SetTrackEffectActiveRangeCommand>) {
                return "Set Track Effect Range";
            } else if constexpr (std::is_same_v<T, AddTransitionCommand>) {
                return "Add Transition";
            } else if constexpr (std::is_same_v<T, RemoveTransitionCommand>) {
                return "Remove Transition";
            } else if constexpr (std::is_same_v<T, SetTransitionParamCommand>) {
                return "Set Transition Parameter";
            } else if constexpr (std::is_same_v<T, AddModifierCommand>) {
                return "Add Modifier";
            } else if constexpr (std::is_same_v<T, AddTrackModifierCommand>) {
                return "Add Track Modifier";
            } else if constexpr (std::is_same_v<T, AddTransitionNodeCommand>) {
                return "Add Transition Node";
            } else if constexpr (std::is_same_v<T, CreateFolderCommand>) {
                return "Create Folder";
            } else if constexpr (std::is_same_v<T, RenameFolderCommand>) {
                return "Rename Folder";
            } else if constexpr (std::is_same_v<T, RemoveFolderCommand>) {
                return "Remove Folder";
            } else if constexpr (std::is_same_v<T, MoveFolderCommand>) {
                return "Move Folder";
            } else if constexpr (std::is_same_v<T, SetFolderExpandedCommand>) {
                return "Set Folder Expanded";
            } else if constexpr (std::is_same_v<T, MoveTrackToFolderCommand>) {
                return "Move Track To Folder";
            } else if constexpr (std::is_same_v<T, SetModifierEnabledCommand>) {
                return "Toggle Modifier";
            } else if constexpr (std::is_same_v<T, CopyModifierCommand>) {
                return "Copy Modifier";
            } else if constexpr (std::is_same_v<T, CreateNodeGroupCommand>) {
                return "Create Node Group";
            } else if constexpr (std::is_same_v<T, AddNodeCommand>) {
                return "Add Node";
            } else if constexpr (std::is_same_v<T, RemoveNodeCommand>) {
                return "Remove Node";
            } else if constexpr (std::is_same_v<T, MoveNodeCommand>) {
                return "Move Node";
            } else if constexpr (std::is_same_v<T, ConnectSocketsCommand>) {
                return "Connect Sockets";
            } else if constexpr (std::is_same_v<T, DisconnectSocketsCommand>) {
                return "Disconnect Sockets";
            } else if constexpr (std::is_same_v<T, SetNodeParamCommand>) {
                return "Set Node Parameter";
            } else if constexpr (std::is_same_v<T, SetNodeFieldLinkCommand>) {
                return "Set Node Field Link";
            } else if constexpr (std::is_same_v<T, ClearNodeFieldLinkCommand>) {
                return "Clear Node Field Link";
            } else {
                return "Project Settings";
            }
        },
        command);
}

}  // namespace rookie::nle
