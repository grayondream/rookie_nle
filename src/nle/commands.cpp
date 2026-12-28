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
            } else {
                return "Project Settings";
            }
        },
        command);
}

}  // namespace rookie::nle
