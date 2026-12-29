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

bool is_effect_kind(TrackKind kind) {
    return kind == TrackKind::Effect || kind == TrackKind::Algorithm;
}

bool effect_type_allowed(TrackKind kind, EffectType type) {
    switch (kind) {
        case TrackKind::Effect:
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
        case TrackKind::Algorithm:
            return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
        default:
            return false;
    }
}

}  // namespace

Folder* Timeline::find_folder(const FolderId& id) {
    for (Folder& folder : folders) {
        if (folder.id == id) {
            return &folder;
        }
    }
    return nullptr;
}

const Folder* Timeline::find_folder(const FolderId& id) const {
    for (const Folder& folder : folders) {
        if (folder.id == id) {
            return &folder;
        }
    }
    return nullptr;
}

NodeGroup* Timeline::find_node_group(const NodeGroupId& id) {
    for (NodeGroup& group : node_groups) {
        if (group.id == id) {
            return &group;
        }
    }
    return nullptr;
}

const NodeGroup* Timeline::find_node_group(const NodeGroupId& id) const {
    for (const NodeGroup& group : node_groups) {
        if (group.id == id) {
            return &group;
        }
    }
    return nullptr;
}

const Folder* Timeline::folder_of_track(const TrackId& id) const {
    for (const Folder& folder : folders) {
        if (std::find(folder.tracks.begin(), folder.tracks.end(), id) != folder.tracks.end()) {
            return &folder;
        }
    }
    return nullptr;
}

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

std::vector<const Track*> Timeline::track_children(const TrackId& id) const {
    std::vector<const Track*> children;
    for (const Track& track : tracks) {
        if (track.parent_id.has_value() && *track.parent_id == id) {
            children.push_back(&track);
        }
    }
    return children;
}

FrameRange Timeline::track_content_range(const Track& track) const {
    if (track.clips.empty()) {
        return FrameRange{0, 0};
    }
    FrameNumber min_start = track.clips.front().timeline_range.start;
    FrameNumber max_end = track.clips.front().timeline_range.end();
    for (const Clip& clip : track.clips) {
        if (clip.timeline_range.start < min_start) {
            min_start = clip.timeline_range.start;
        }
        if (clip.timeline_range.end() > max_end) {
            max_end = clip.timeline_range.end();
        }
    }
    return FrameRange{min_start, max_end - min_start};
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
    }
    for (const Track& track : tracks) {
        if (track.parent_id.has_value() && find_track(*track.parent_id) == nullptr) {
            return invalid("track parent does not exist");
        }
    }
    for (const Track& track : tracks) {
        const Track* current = &track;
        std::size_t steps = 0;
        while (current->parent_id.has_value()) {
            ++steps;
            if (steps > tracks.size()) {
                return invalid("track parent cycle detected");
            }
            current = find_track(*current->parent_id);
            if (current == nullptr) {
                return invalid("track parent does not exist");
            }
        }
    }
    for (const Track& track : tracks) {
        if (track.linked_track_id.has_value() &&
            find_track(*track.linked_track_id) == nullptr) {
            return invalid("linked track does not exist");
        }
        if (is_effect_kind(track.kind) && !track.clips.empty()) {
            return invalid("effect track cannot contain clips");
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
        switch (track.kind) {
            case TrackKind::Video:
            case TrackKind::Subtitle:
                if (track.parent_id.has_value()) {
                    return invalid("video or subtitle track must be a root track");
                }
                if (!track.effects.empty()) {
                    return invalid("non-effect track cannot have effects");
                }
                break;
            case TrackKind::Audio:
                if (track.parent_id.has_value()) {
                    const Track* parent = find_track(*track.parent_id);
                    if (parent == nullptr || parent->kind != TrackKind::Video) {
                        return invalid("audio track parent must be a video track");
                    }
                }
                if (!track.effects.empty()) {
                    return invalid("non-effect track cannot have effects");
                }
                break;
            case TrackKind::Effect:
            case TrackKind::Algorithm:
                if (!track.parent_id.has_value()) {
                    return invalid("effect track must have a video parent");
                }
                {
                    const Track* parent = find_track(*track.parent_id);
                    if (parent == nullptr || parent->kind != TrackKind::Video) {
                        return invalid("effect track parent must be a video track");
                    }
                }
                if (track.effects.empty()) {
                    return invalid("effect track requires at least one effect");
                }
                for (const Effect& effect : track.effects) {
                    if (effect.id.is_nil()) {
                        return invalid("effect id is nil");
                    }
                    if (!effect.active_range.empty() && !effect.active_range.valid()) {
                        return invalid("effect active range is invalid");
                    }
                    if (!effect_type_allowed(track.kind, effect.type)) {
                        return invalid("effect type is not allowed for track kind");
                    }
                }
                break;
        }
    }
    for (std::size_t index = 0; index < folders.size(); ++index) {
        const Folder& folder = folders[index];
        if (folder.id.is_nil()) {
            return invalid("folder id is nil");
        }
        for (std::size_t other = index + 1; other < folders.size(); ++other) {
            if (folders[other].id == folder.id) {
                return invalid("duplicate folder id");
            }
        }
        if (folder.parent_id.has_value()) {
            if (*folder.parent_id == folder.id) {
                return invalid("folder cannot be its own parent");
            }
            if (find_folder(*folder.parent_id) == nullptr) {
                return invalid("folder parent does not exist");
            }
        }
        const Folder* current = &folder;
        std::size_t steps = 0;
        while (current->parent_id.has_value()) {
            ++steps;
            if (steps > folders.size()) {
                return invalid("folder parent cycle detected");
            }
            current = find_folder(*current->parent_id);
            if (current == nullptr) {
                return invalid("folder parent does not exist");
            }
        }
        for (const FolderId& child_id : folder.children) {
            const Folder* child = find_folder(child_id);
            if (child == nullptr) {
                return invalid("folder child does not exist");
            }
            if (!child->parent_id.has_value() || *child->parent_id != folder.id) {
                return invalid("folder child parent mismatch");
            }
        }
        for (const TrackId& track_id : folder.tracks) {
            if (find_track(track_id) == nullptr) {
                return invalid("folder track does not exist");
            }
            int owners = 0;
            for (const Folder& candidate : folders) {
                if (std::find(candidate.tracks.begin(), candidate.tracks.end(), track_id) !=
                    candidate.tracks.end()) {
                    ++owners;
                }
            }
            if (owners > 1) {
                return invalid("track belongs to multiple folders");
            }
        }
    }
    for (std::size_t index = 0; index < node_groups.size(); ++index) {
        const NodeGroup& group = node_groups[index];
        if (group.id.is_nil()) {
            return invalid("node group id is nil");
        }
        for (std::size_t other = index + 1; other < node_groups.size(); ++other) {
            if (node_groups[other].id == group.id) {
                return invalid("duplicate node group id");
            }
        }
        bool has_input = false;
        bool has_output = false;
        for (std::size_t node_index = 0; node_index < group.nodes.size(); ++node_index) {
            const GraphNode& node = group.nodes[node_index];
            if (node.id.is_nil()) {
                return invalid("node id is nil");
            }
            for (std::size_t node_other = node_index + 1; node_other < group.nodes.size();
                 ++node_other) {
                if (group.nodes[node_other].id == node.id) {
                    return invalid("duplicate node id in node group");
                }
            }
            if (node.type == "group_input") {
                has_input = true;
            } else if (node.type == "group_output") {
                has_output = true;
            }
        }
        if (!group.nodes.empty() && (!has_input || !has_output)) {
            return invalid("node group requires group_input and group_output nodes");
        }
        for (const GraphLink& link : group.links) {
            const GraphNode* from = nullptr;
            const GraphNode* to = nullptr;
            for (const GraphNode& node : group.nodes) {
                if (node.id == link.from_node) {
                    from = &node;
                }
                if (node.id == link.to_node) {
                    to = &node;
                }
            }
            if (from == nullptr || to == nullptr) {
                return invalid("node link endpoint does not exist");
            }
            if (link.from_socket < 0 ||
                link.from_socket >= static_cast<int>(from->outputs.size()) ||
                link.to_socket < 0 || link.to_socket >= static_cast<int>(to->inputs.size())) {
                return invalid("node link socket index is out of range");
            }
            const GraphSocket& output_socket = from->outputs[static_cast<std::size_t>(link.from_socket)];
            const GraphSocket& input_socket = to->inputs[static_cast<std::size_t>(link.to_socket)];
            if (output_socket.type != input_socket.type) {
                return invalid("node link socket type mismatch");
            }
            if (input_socket.is_field && output_socket.type != SocketType::Field) {
                return invalid("field input requires field output");
            }
        }
        std::vector<NodeId> visiting;
        const auto has_cycle = [&](const auto& self, const NodeId& node_id,
                                   std::vector<NodeId>& stack) -> bool {
            if (std::find(stack.begin(), stack.end(), node_id) != stack.end()) {
                return true;
            }
            stack.push_back(node_id);
            for (const GraphLink& link : group.links) {
                if (link.from_node == node_id && self(self, link.to_node, stack)) {
                    return true;
                }
            }
            stack.pop_back();
            return false;
        };
        for (const GraphNode& node : group.nodes) {
            if (has_cycle(has_cycle, node.id, visiting)) {
                return invalid("node group contains a cycle");
            }
        }
        for (const GraphNode& node : group.nodes) {
            for (const GraphParam& param : node.params) {
                if (param.mode != "constant" && param.mode != "field") {
                    return invalid("node parameter mode is invalid");
                }
                if (param.mode == "field") {
                    if (!param.field_node.has_value() ||
                        std::find_if(group.nodes.begin(), group.nodes.end(),
                                     [&param](const GraphNode& candidate) {
                                         return candidate.id == *param.field_node;
                                     }) == group.nodes.end()) {
                        return invalid("field parameter links to missing node");
                    }
                }
            }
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
        const char* prefix = "S";
        switch (track.kind) {
            case TrackKind::Video:
                prefix = "V";
                break;
            case TrackKind::Audio:
                prefix = "A";
                break;
            case TrackKind::Subtitle:
                prefix = "S";
                break;
            case TrackKind::Effect:
                prefix = "F";
                break;
            case TrackKind::Algorithm:
                prefix = "G";
                break;
        }
        track.name = std::string(prefix) + std::to_string(track.layer);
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
    if (!track_children(id).empty()) {
        return invalid("track still has children");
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
