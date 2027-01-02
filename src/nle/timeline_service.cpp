#include <algorithm>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "algorithm/algorithm_registry.h"
#include "graph/graph_builder.h"
#include "graph/nodes.h"
#include "nle/services.h"
#include "nle/session_impl.h"
#include "ops/audio_playback_node.h"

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

std::string node_display_name(const NleSessionImpl& session, const Effect& effect) {
    if (session.node_registry != nullptr) {
        const auto descriptor = session.node_registry->descriptor(
            effect.type_id.empty() ? effect_type_id(effect.type) : effect.type_id,
            effect.type_version);
        if (descriptor.ok() && !descriptor.value().display_name.empty()) {
            return descriptor.value().display_name;
        }
    }
    return effect_name(effect.type);
}

EffectSnapshot make_effect_snapshot(const NleSessionImpl& session, const Effect& effect,
                                    FrameRange fallback) {
    EffectSnapshot effect_snapshot;
    effect_snapshot.id = effect.id;
    effect_snapshot.type = effect.type;
    effect_snapshot.type_id = effect.type_id.empty() ? effect_type_id(effect.type) : effect.type_id;
    effect_snapshot.type_version = effect.type_version;
    effect_snapshot.display_name = node_display_name(session, effect);
    effect_snapshot.active_range = effect.active_range.empty() ? fallback : effect.active_range;
    effect_snapshot.params = snapshot_params(effect.params);
    effect_snapshot.enabled = effect.enabled;
    effect_snapshot.node_group_id = effect.node_group_id;
    return effect_snapshot;
}

std::vector<const Track*> sorted_track_children(const Timeline& timeline,
                                                const TrackId& parent_id) {
    std::vector<const Track*> children = timeline.track_children(parent_id);
    std::stable_sort(children.begin(), children.end(),
                     [](const Track* lhs, const Track* rhs) { return lhs->layer > rhs->layer; });
    return children;
}

std::vector<const Track*> sorted_root_tracks(const Timeline& timeline) {
    std::vector<const Track*> roots;
    roots.reserve(timeline.tracks.size());
    for (const Track& track : timeline.tracks) {
        if (track.parent_id.has_value() && timeline.find_track(*track.parent_id) != nullptr) {
            continue;
        }
        roots.push_back(&track);
    }
    std::stable_sort(roots.begin(), roots.end(),
                     [](const Track* lhs, const Track* rhs) { return lhs->layer > rhs->layer; });
    return roots;
}

FrameRange track_effect_fallback(const Timeline& timeline, const Track& track) {
    if (track.parent_id.has_value()) {
        if (const Track* parent = timeline.find_track(*track.parent_id)) {
            return timeline.track_content_range(*parent);
        }
    }
    return timeline.track_content_range(track);
}

TrackSnapshot build_track_snapshot(
    const Timeline& timeline, const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets, const Track& track,
    int& next_index, std::vector<TrackSnapshot>& flat) {
    TrackSnapshot track_snapshot;
    track_snapshot.id = track.id;
    track_snapshot.kind = track.kind;
    track_snapshot.index = next_index++;
    track_snapshot.layer = track.layer;
    track_snapshot.name = track.name;
    track_snapshot.enabled = track.enabled;
    track_snapshot.locked = track.locked;
    track_snapshot.muted = track.muted;
    track_snapshot.solo = track.solo;
    track_snapshot.parent_id = track.parent_id;
    track_snapshot.link_state = track.link_state;
    track_snapshot.linked_track_id = track.linked_track_id;
    const FrameRange effect_fallback = track_effect_fallback(timeline, track);
    for (const Effect& effect : track.effects) {
        track_snapshot.effects.push_back(make_effect_snapshot(session, effect, effect_fallback));
    }
    for (const Clip& clip : track.clips) {
        ClipSnapshot clip_snapshot;
        clip_snapshot.id = clip.id;
        clip_snapshot.track_id = track.id;
        clip_snapshot.name = clip_display_name(clip, session, assets);
        if (const MediaRef* media = clip.media_source()) {
            clip_snapshot.source = MediaClipSource{media_snapshot_id(*media, session, assets)};
        } else if (const NestedTimeline* nested = clip.nested_source()) {
            clip_snapshot.source = NestedClipSource{nested->inner};
        }
        clip_snapshot.source_type_id =
            clip.source_type_id.empty()
                ? (clip.is_nested() ? std::string("rookie.clip.nested_timeline")
                                    : std::string("rookie.clip.media"))
                : clip.source_type_id;
        clip_snapshot.source_params = snapshot_params(clip.source_params);
        clip_snapshot.timeline_range = clip.timeline_range;
        clip_snapshot.source_range = clip.source_range;
        clip_snapshot.speed = clip.speed;
        clip_snapshot.flags = clip.flags;
        clip_snapshot.variant = clip.variant;
        clip_snapshot.color_rgb = clip.color_rgb;
        clip_snapshot.is_composite = clip.is_nested();
        for (const Effect& effect : clip.effects) {
            const EffectSnapshot effect_snapshot =
                make_effect_snapshot(session, effect, clip.timeline_range);
            clip_snapshot.effects.push_back(effect_snapshot);
            ModifierSnapshot modifier;
            modifier.id = effect.id;
            modifier.clip_id = clip.id;
            modifier.name = effect_snapshot.display_name;
            modifier.node_group_id = effect.node_group_id;
            modifier.type = effect.type == EffectType::ModelSegmentation ||
                                    effect.type == EffectType::ModelGeneric
                                ? "algorithm"
                                : "effect";
            modifier.enabled = effect.enabled;
            modifier.active_range = effect_snapshot.active_range;
            modifier.params = effect_snapshot.params;
            modifier.cache_state = ModifierCacheState::Cached;
            for (const NodeGroup& group : timeline.node_groups) {
                if (group.id.to_string() != effect.node_group_id) {
                    continue;
                }
                for (const GraphNode& node : group.nodes) {
                    if (!node.error.empty()) {
                        modifier.cache_state = ModifierCacheState::Error;
                    } else if (node.cache_state == "computing" &&
                               modifier.cache_state != ModifierCacheState::Error) {
                        modifier.cache_state = ModifierCacheState::Computing;
                    } else if (node.cache_state == "invalid" &&
                               modifier.cache_state == ModifierCacheState::Cached) {
                        modifier.cache_state = ModifierCacheState::Invalid;
                    }
                }
            }
            clip_snapshot.modifiers.push_back(std::move(modifier));
        }
        for (const Transition& transition : clip.transitions) {
            TransitionSnapshot transition_snapshot;
            transition_snapshot.id = transition.id;
            transition_snapshot.boundary = transition.boundary;
            transition_snapshot.kind = transition.kind;
            transition_snapshot.type_id = transition.type_id.empty()
                                              ? transition_type_id(transition.kind)
                                              : transition.type_id;
            transition_snapshot.type_version = transition.type_version;
            transition_snapshot.duration = transition.duration;
            transition_snapshot.params = snapshot_params(transition.params);
            clip_snapshot.transitions.push_back(std::move(transition_snapshot));
        }
        track_snapshot.clips.push_back(std::move(clip_snapshot));
    }
    const std::size_t slot = flat.size();
    flat.emplace_back();
    for (const Track* child : sorted_track_children(timeline, track.id)) {
        track_snapshot.children.push_back(
            build_track_snapshot(timeline, session, assets, *child, next_index, flat));
    }
    flat[slot] = track_snapshot;
    return track_snapshot;
}

FolderSnapshot build_folder_snapshot(const Timeline& timeline, const Folder& folder,
                                     const std::vector<std::string>& ui_state) {
    (void)ui_state;
    FolderSnapshot snapshot;
    snapshot.id = folder.id;
    snapshot.name = folder.name;
    snapshot.icon = folder.icon;
    snapshot.expanded = folder.expanded;
    for (const auto& [key, value] : folder.props) {
        snapshot.props[key] = value;
    }
    snapshot.track_ids = folder.tracks;
    for (const FolderId& child_id : folder.children) {
        if (const Folder* child = timeline.find_folder(child_id)) {
            snapshot.children.push_back(build_folder_snapshot(timeline, *child, ui_state));
        }
    }
    return snapshot;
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
    int next_index = 0;
    std::vector<std::string> empty_ui_state;
    for (const Folder& folder : timeline.folders) {
        if (folder.parent_id.has_value() && timeline.find_folder(*folder.parent_id) != nullptr) {
            continue;
        }
        snapshot.folders.push_back(build_folder_snapshot(timeline, folder, empty_ui_state));
    }
    snapshot.ui_state = timeline.ui_state;
    for (const Track* root : sorted_root_tracks(timeline)) {
        build_track_snapshot(timeline, session, assets, *root, next_index, snapshot.tracks);
    }
    return snapshot;
}

void append_layout_clips(const Track& track, const LayoutQuery& query, TrackLayoutRow& row) {
    for (std::size_t clip_index = 0; clip_index < track.clips.size(); ++clip_index) {
        const Clip& clip = track.clips[clip_index];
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
        span.trim_min_range = FrameRange{clip.timeline_range.start,
                                         std::min<FrameNumber>(1, clip.timeline_range.duration)};
        const FrameNumber previous_end =
            clip_index > 0 ? track.clips[clip_index - 1].timeline_range.end() : 0;
        const FrameNumber next_start = clip_index + 1 < track.clips.size()
                                           ? track.clips[clip_index + 1].timeline_range.start
                                           : clip.timeline_range.end();
        const FrameNumber left_handle =
            clip.media_source() != nullptr ? clip.source_range.start : 0;
        const FrameNumber max_start =
            std::max(previous_end, clip.timeline_range.start - left_handle);
        span.trim_max_range = FrameRange{max_start, next_start - max_start};
        for (const Transition& transition : clip.transitions) {
            TransitionLayoutSpan transition_span;
            transition_span.transition_id = transition.id;
            bool active = false;
            if (transition.boundary == Boundary::In) {
                transition_span.timeline_range =
                    FrameRange{clip.timeline_range.start, transition.duration};
                active = clip_index > 0 && track.clips[clip_index - 1].timeline_range.end() ==
                                               clip.timeline_range.start;
            } else {
                transition_span.timeline_range = FrameRange{
                    std::max<FrameNumber>(0, clip.timeline_range.end() - transition.duration),
                    transition.duration};
                active =
                    clip_index + 1 < track.clips.size() &&
                    track.clips[clip_index + 1].timeline_range.start == clip.timeline_range.end();
            }
            transition_span.active = active && transition.duration > 0;
            span.transitions.push_back(transition_span);
        }
        row.clips.push_back(std::move(span));
    }
}

void append_layout_rows(const Timeline& timeline, const Track& track, int depth,
                        bool parent_visible, const LayoutQuery& query, TimelineLayout& layout,
                        int& next_index) {
    const int row_index = next_index++;
    const bool visible = parent_visible && (track.enabled || query.include_hidden_tracks);
    const std::vector<const Track*> children = sorted_track_children(timeline, track.id);
    if (visible) {
        TrackLayoutRow row;
        row.track_id = track.id;
        row.index = row_index;
        row.parent_track_id = track.parent_id;
        row.depth = depth;
        row.kind = track.kind;
        row.name = track.name;
        row.link_state = track.link_state;
        row.linked_track_id = track.linked_track_id;
        row.expandable = std::any_of(
            children.begin(), children.end(),
            [&query](const Track* child) { return child->enabled || query.include_hidden_tracks; });
        append_layout_clips(track, query, row);
        layout.rows.push_back(std::move(row));
    }
    for (const Track* child : children) {
        append_layout_rows(timeline, *child, depth + 1, visible, query, layout, next_index);
    }
}

TimelineLayout build_layout(const Timeline& timeline, const LayoutQuery& query,
                            TimelineVersion version, bool preview) {
    TimelineLayout layout;
    layout.version = version;
    layout.preview = preview;
    layout.frame_rate = timeline.project_frame_rate;
    int next_index = 0;
    for (const Track* root : sorted_root_tracks(timeline)) {
        append_layout_rows(timeline, *root, 0, true, query, layout, next_index);
    }
    return layout;
}

std::string track_kind_name(TrackKind kind) {
    switch (kind) {
        case TrackKind::Video:
            return "video_track";
        case TrackKind::Audio:
            return "audio_track";
        case TrackKind::Subtitle:
            return "subtitle_track";
        case TrackKind::Effect:
            return "effect_track";
        case TrackKind::Algorithm:
            return "algorithm_track";
    }
    return "track";
}

bool is_algorithm_effect(EffectType type) {
    return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
}

std::string effect_node_kind(EffectType type) {
    return is_algorithm_effect(type) ? "algorithm" : "effect";
}

std::string transition_name(TransKind kind) {
    auto descriptor = transition_descriptor(kind);
    if (descriptor.ok()) {
        return descriptor.value().name;
    }
    return "Transition";
}

TimelineHierarchyNode build_clip_hierarchy_node(
    const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets, const Track& track,
    const Clip& clip, int depth) {
    TimelineHierarchyNode node;
    node.id = clip.id;
    node.parent_id = track.id;
    node.depth = depth;
    if (const NestedTimeline* nested = clip.nested_source()) {
        node.kind = "nested_timeline";
        node.name = nested->inner.to_string();
        return node;
    }
    node.kind = "clip";
    node.name = clip_display_name(clip, session, assets);
    for (const Effect& effect : clip.effects) {
        TimelineHierarchyNode child;
        child.id = effect.id;
        child.kind = effect_node_kind(effect.type);
        child.name = node_display_name(session, effect);
        child.parent_id = node.id;
        child.depth = depth + 1;
        node.children.push_back(std::move(child));
    }
    for (const Transition& transition : clip.transitions) {
        TimelineHierarchyNode child;
        child.id = transition.id;
        child.kind = "transition";
        child.name = transition_name(transition.kind);
        child.parent_id = node.id;
        child.depth = depth + 1;
        node.children.push_back(std::move(child));
    }
    node.has_children = !node.children.empty();
    node.expandable = node.has_children;
    return node;
}

TimelineHierarchyNode build_track_hierarchy_node(
    const Timeline& timeline, const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets, const Track& track,
    int depth, const HierarchyQuery& query) {
    TimelineHierarchyNode node;
    node.id = track.id;
    node.kind = track_kind_name(track.kind);
    node.name = track.name;
    node.parent_id = track.parent_id.value_or(UUID128{});
    node.depth = depth;
    node.link_state = track.link_state;
    node.linked_origin_id = track.linked_track_id;
    for (const Effect& effect : track.effects) {
        TimelineHierarchyNode child;
        child.id = effect.id;
        child.kind = effect_node_kind(effect.type);
        child.name = node_display_name(session, effect);
        child.parent_id = node.id;
        child.depth = depth + 1;
        node.children.push_back(std::move(child));
    }
    for (const Track* child_track : sorted_track_children(timeline, track.id)) {
        if (!child_track->enabled && !query.include_hidden) {
            continue;
        }
        node.children.push_back(
            build_track_hierarchy_node(timeline, session, assets, *child_track, depth + 1, query));
    }
    for (const Clip& clip : track.clips) {
        if (query.visible_range.has_value()) {
            const auto overlap = clip.timeline_range.intersect(*query.visible_range);
            if (!overlap.has_value()) {
                continue;
            }
        }
        node.children.push_back(build_clip_hierarchy_node(session, assets, track, clip, depth + 1));
    }
    node.has_children = !node.children.empty();
    node.expandable = node.has_children;
    return node;
}

void flatten_hierarchy_rows(const std::vector<TimelineHierarchyNode>& nodes,
                            std::vector<TimelineHierarchyRow>& rows) {
    for (const TimelineHierarchyNode& node : nodes) {
        TimelineHierarchyRow row;
        row.id = node.id;
        row.parent_id = node.parent_id;
        row.depth = node.depth;
        row.kind = node.kind;
        row.name = node.name;
        row.expandable = node.expandable;
        row.has_children = node.has_children;
        row.link_state = node.link_state;
        row.linked_origin_id = node.linked_origin_id;
        rows.push_back(std::move(row));
        flatten_hierarchy_rows(node.children, rows);
    }
}

TimelineHierarchyNode build_folder_hierarchy_node(
    const Timeline& timeline, const NleSessionImpl& session,
    const std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash>& assets, const Folder& folder,
    int depth, const HierarchyQuery& query,
    std::unordered_set<TrackId, UUID128Hash>& grouped_tracks) {
    TimelineHierarchyNode node;
    node.id = folder.id;
    node.kind = "folder";
    node.name = folder.name;
    node.parent_id = folder.parent_id.value_or(UUID128{});
    node.depth = depth;
    for (const FolderId& child_id : folder.children) {
        if (const Folder* child = timeline.find_folder(child_id)) {
            node.children.push_back(build_folder_hierarchy_node(timeline, session, assets, *child,
                                                                depth + 1, query, grouped_tracks));
        }
    }
    for (const TrackId& track_id : folder.tracks) {
        const Track* track = timeline.find_track(track_id);
        if (track == nullptr) {
            continue;
        }
        if (track->parent_id.has_value() && timeline.find_track(*track->parent_id) != nullptr) {
            continue;
        }
        if (!track->enabled && !query.include_hidden) {
            continue;
        }
        TimelineHierarchyNode track_node =
            build_track_hierarchy_node(timeline, session, assets, *track, depth + 1, query);
        track_node.parent_id = folder.id;
        node.children.push_back(std::move(track_node));
        grouped_tracks.insert(track->id);
    }
    node.has_children = !node.children.empty();
    node.expandable = node.has_children;
    return node;
}

TimelineHierarchySnapshot build_hierarchy(const NleSessionImpl& session, const Timeline& timeline,
                                          const HierarchyQuery& query, TimelineVersion version,
                                          bool preview) {
    std::unordered_map<MediaId, StoredMediaAsset, UUID128Hash> assets;
    for (const StoredMediaAsset& asset : session.media_assets_snapshot()) {
        assets[asset.id] = asset;
    }
    TimelineHierarchySnapshot snapshot;
    snapshot.id = timeline.id;
    snapshot.version = version;
    snapshot.preview = preview;
    snapshot.frame_rate = timeline.project_frame_rate;
    snapshot.duration = timeline.duration();
    std::unordered_set<TrackId, UUID128Hash> grouped_tracks;
    for (const Folder& folder : timeline.folders) {
        if (folder.parent_id.has_value() && timeline.find_folder(*folder.parent_id) != nullptr) {
            continue;
        }
        snapshot.roots.push_back(build_folder_hierarchy_node(timeline, session, assets, folder, 0,
                                                             query, grouped_tracks));
    }
    for (const Track* root : sorted_root_tracks(timeline)) {
        if (!root->enabled && !query.include_hidden) {
            continue;
        }
        if (grouped_tracks.contains(root->id)) {
            continue;
        }
        snapshot.roots.push_back(
            build_track_hierarchy_node(timeline, session, assets, *root, 0, query));
    }
    flatten_hierarchy_rows(snapshot.roots, snapshot.rows);
    return snapshot;
}

std::vector<const Track*> audible_audio_tracks(const Timeline& timeline) {
    struct Candidate {
        const Track* track;
        const Track* parent;
    };
    std::vector<Candidate> candidates;
    for (const Track& track : timeline.tracks) {
        if (track.kind != TrackKind::Audio || !track.enabled) {
            continue;
        }
        const Track* parent = nullptr;
        if (track.parent_id.has_value()) {
            parent = timeline.find_track(*track.parent_id);
            if (parent == nullptr || parent->kind != TrackKind::Video || !parent->enabled) {
                continue;
            }
        }
        candidates.push_back(Candidate{&track, parent});
    }
    bool any_audio_solo = false;
    for (const Candidate& candidate : candidates) {
        if (candidate.track->solo || (candidate.parent != nullptr && candidate.parent->solo)) {
            any_audio_solo = true;
            break;
        }
    }
    std::vector<const Track*> audible;
    audible.reserve(candidates.size());
    for (const Candidate& candidate : candidates) {
        if (candidate.track->muted) {
            continue;
        }
        if (candidate.parent != nullptr && candidate.parent->muted) {
            continue;
        }
        const bool soloed =
            candidate.track->solo || (candidate.parent != nullptr && candidate.parent->solo);
        if (any_audio_solo && !soloed) {
            continue;
        }
        audible.push_back(candidate.track);
    }
    return audible;
}

FrameComposition build_frame_composition(const Timeline& timeline, FrameNumber frame) {
    FrameComposition composition;
    composition.frame = frame;

    bool any_video_solo = false;
    for (const Track& track : timeline.tracks) {
        if (!track.enabled || !track.solo) {
            continue;
        }
        if (track.kind == TrackKind::Video && !track.parent_id.has_value()) {
            any_video_solo = true;
        }
    }

    const std::vector<const Track*> audible = audible_audio_tracks(timeline);
    const std::unordered_set<const Track*> audible_set(audible.begin(), audible.end());

    std::vector<const Track*> ordered;
    ordered.reserve(timeline.tracks.size());
    for (const Track& track : timeline.tracks) {
        ordered.push_back(&track);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const Track* lhs, const Track* rhs) { return lhs->layer < rhs->layer; });

    for (const Track* track : ordered) {
        if (!track->enabled) {
            continue;
        }
        if (track->kind == TrackKind::Video) {
            if (track->parent_id.has_value()) {
                continue;
            }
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
                const FrameRange mix{
                    std::max<FrameNumber>(0, left.timeline_range.end() - selected->duration),
                    selected->duration};
                if (!mix.contains(frame)) {
                    continue;
                }
                const float progress = static_cast<float>(frame - mix.start) /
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
            if (audible_set.find(track) == audible_set.end()) {
                continue;
            }
            for (const Clip& clip : track->clips) {
                if (!clip.timeline_range.contains(frame)) {
                    continue;
                }
                AudioInput input;
                input.clip_id = clip.id;
                input.track_id = track->id;
                input.parent_track_id = track->parent_id;
                input.layer = track->layer;
                input.effective_range = clip.timeline_range;
                input.gain = 1.0F;
                composition.audio_layers.push_back(std::move(input));
                break;
            }
        }
    }
    std::stable_sort(
        composition.video_layers.begin(), composition.video_layers.end(),
        [](const LayerInput& lhs, const LayerInput& rhs) { return lhs.layer < rhs.layer; });
    std::stable_sort(
        composition.audio_layers.begin(), composition.audio_layers.end(),
        [](const AudioInput& lhs, const AudioInput& rhs) { return lhs.layer < rhs.layer; });
    return composition;
}

std::string filename_of(std::string_view path) {
    if (path.empty()) {
        return {};
    }
    const std::filesystem::path file_path(path);
    return file_path.filename().string();
}

std::string describe_resolution(const Resolution& resolution) {
    if (!resolution.valid()) {
        return "unset";
    }
    return std::to_string(resolution.width) + "x" + std::to_string(resolution.height);
}

std::string describe_rational(const Rational& rate) {
    if (!rate.valid() || rate.num <= 0 || rate.den <= 0) {
        return "?";
    }
    return std::to_string(rate.num) + "/" + std::to_string(rate.den);
}

std::string describe_pixel_format(PixelFormat format) {
    switch (format) {
        case PixelFormat::Unknown:
            return "Unknown";
        case PixelFormat::RGBA8Unorm:
            return "RGBA8";
        case PixelFormat::RGBA16Float:
            return "RGBA16F";
        case PixelFormat::NV12:
            return "NV12";
        case PixelFormat::YUV420P:
            return "YUV420P";
        case PixelFormat::Float32:
            return "F32";
    }
    return "Unknown";
}

std::string describe_port(const PortDesc& desc) {
    return describe_resolution(desc.resolution) + " " + describe_pixel_format(desc.format) + " @" +
           describe_rational(desc.timebase.rate);
}

std::string video_node_kind(NodeType type) {
    switch (type) {
        case NodeType::ClipSource:
            return "clip_source";
        case NodeType::Decoder:
            return "decoder";
        case NodeType::Encoder:
            return "encoder";
        case NodeType::Effect:
            return "effect";
        case NodeType::Sticker:
            return "sticker";
        case NodeType::Composite:
            return "composite";
        case NodeType::Convert:
            return "convert";
        case NodeType::Output:
            return "output";
    }
    return "unknown";
}

std::pair<std::string, std::string> describe_video_node(const INode& node) {
    if (const auto* source = dynamic_cast<const ClipSourceNode*>(&node)) {
        std::string name = source->clip().name;
        if (name.empty()) {
            if (const MediaRef* media = source->clip().media_source()) {
                name = filename_of(media->path);
            } else if (source->clip().nested_source() != nullptr) {
                name = "Nested Timeline";
            }
        }
        if (name.empty()) {
            name = "Clip";
        }
        return {"Clip Source", name};
    }
    if (const auto* decoder = dynamic_cast<const DecoderNode*>(&node)) {
        return {"Video Decoder", filename_of(decoder->media().path) + " -> " +
                                     describe_port(decoder->output_desc(0))};
    }
    if (const auto* effect = dynamic_cast<const EffectNode*>(&node)) {
        return {effect_name(effect->effect().type), "algorithm effect layer"};
    }
    if (const auto* sticker = dynamic_cast<const StickerNode*>(&node)) {
        return {effect_name(sticker->effect().type), "sticker layer"};
    }
    if (const auto* composite = dynamic_cast<const CompositeNode*>(&node)) {
        const std::string detail = "inputs " + std::to_string(composite->input_count()) +
                                   " · transitions " +
                                   std::to_string(composite->transitions().size());
        return {composite->is_layer_stack() ? "Final Composite" : "Track Composite", detail};
    }
    if (const auto* convert = dynamic_cast<const ConvertNode*>(&node)) {
        std::string reason = "Combined";
        switch (convert->reason()) {
            case ConvertReason::Format:
                reason = "Format";
                break;
            case ConvertReason::Scale:
                reason = "Scale";
                break;
            case ConvertReason::Timebase:
                reason = "Timebase";
                break;
            case ConvertReason::Combined:
                reason = "Combined";
                break;
        }
        return {"Convert (" + reason + ")", describe_port(convert->output_desc(0))};
    }
    if (const auto* encoder = dynamic_cast<const EncoderNode*>(&node)) {
        return {"Encoder", filename_of(encoder->output_path().string())};
    }
    if (dynamic_cast<const OutputNode*>(&node) != nullptr) {
        const PortDesc desc = node.output_count() > 0 ? node.output_desc(0) : PortDesc{};
        return {"Output", describe_port(desc)};
    }
    return {"Node", "unknown"};
}

std::string work_kind_name(GpuWorkKind kind) {
    switch (kind) {
        case GpuWorkKind::Compute:
            return "compute";
        case GpuWorkKind::Render:
            return "render";
        case GpuWorkKind::Copy:
            return "copy";
        case GpuWorkKind::DecodeUpload:
            return "decode_upload";
        case GpuWorkKind::EncodeReadback:
            return "encode_readback";
    }
    return "unknown";
}

std::vector<std::string> resources_for_mask(std::uint64_t mask) {
    std::vector<std::string> resources;
    if ((mask & static_cast<std::uint64_t>(OperationResource::Cpu)) != 0) {
        resources.emplace_back("cpu");
    }
    if ((mask & static_cast<std::uint64_t>(OperationResource::Gpu)) != 0) {
        resources.emplace_back("gpu");
    }
    if ((mask & static_cast<std::uint64_t>(OperationResource::Decoder)) != 0) {
        resources.emplace_back("decoder");
    }
    if ((mask & static_cast<std::uint64_t>(OperationResource::Encoder)) != 0) {
        resources.emplace_back("encoder");
    }
    if ((mask & static_cast<std::uint64_t>(OperationResource::Infer)) != 0) {
        resources.emplace_back("infer");
    }
    if ((mask & static_cast<std::uint64_t>(OperationResource::Io)) != 0) {
        resources.emplace_back("io");
    }
    return resources;
}

std::string video_input_port_name(const INode& node, int port) {
    switch (node.type()) {
        case NodeType::Composite:
            return "layer " + std::to_string(port);
        case NodeType::Convert:
        case NodeType::Decoder:
            return "source";
        case NodeType::Output:
            return "frame";
        default:
            return "in " + std::to_string(port);
    }
}

std::string video_output_port_name(const INode& node, int port) {
    (void)port;
    switch (node.type()) {
        case NodeType::Output:
            return "frame";
        default:
            return "video";
    }
}

PipelinePortSnapshot make_video_port(const INode& node, int port, bool input) {
    const PortDesc desc = input ? node.input_desc(port) : node.output_desc(port);
    PipelinePortSnapshot item;
    item.index = port;
    item.name = input ? video_input_port_name(node, port) : video_output_port_name(node, port);
    item.data_type = "video";
    item.format = describe_pixel_format(desc.format);
    item.resolution = desc.resolution;
    item.frame_rate = desc.timebase.rate;
    if (input) {
        const std::vector<ResourceSlot> slots = node.input_slots();
        if (port >= 0 && static_cast<std::size_t>(port) < slots.size() &&
            !slots[static_cast<std::size_t>(port)].is_nil()) {
            const ResourceSlot& slot = slots[static_cast<std::size_t>(port)];
            item.connected = true;
            item.connected_node = slot.node.to_string();
            item.connected_port = slot.port;
        }
    }
    return item;
}

std::vector<std::string> video_node_resources(const INode& node, const GpuWorkDesc& work) {
    std::vector<std::string> resources{"cpu"};
    if (node.type() == NodeType::Decoder) {
        resources.emplace_back("decoder");
    } else if (node.type() == NodeType::Encoder) {
        resources.emplace_back("encoder");
    }
    if (work.required_caps != 0) {
        resources.emplace_back("gpu");
    }
    return resources;
}

void populate_video_node(const INode& node, PipelineNodeSnapshot& item) {
    item.kind = video_node_kind(node.type());
    const auto [label, detail] = describe_video_node(node);
    item.label = label;
    item.detail = detail;
    item.lane = "video";
    item.domain = "render";
    const GpuWorkDesc work = node.gpu_work();
    item.work_kind = work_kind_name(work.kind);
    item.required_caps = work.required_caps;
    item.resources = video_node_resources(node, work);
    for (int port = 0; port < node.input_count(); ++port) {
        item.inputs.push_back(make_video_port(node, port, true));
    }
    for (int port = 0; port < node.output_count(); ++port) {
        item.outputs.push_back(make_video_port(node, port, false));
    }
}

PipelineNodeSnapshot make_operation_node(const std::string& id,
                                         const OperationNodeDescriptor& descriptor,
                                         std::string label, std::string detail, std::string lane,
                                         std::string domain) {
    PipelineNodeSnapshot item;
    item.id = id;
    item.kind = descriptor.stable_type;
    item.label = std::move(label);
    item.detail = std::move(detail);
    item.lane = std::move(lane);
    item.domain = std::move(domain);
    item.resources = resources_for_mask(descriptor.resources);
    item.cache_key = descriptor.cache_key;
    item.range_analysis = descriptor.range_analysis;
    item.stateful = descriptor.stateful;
    for (std::size_t index = 0; index < descriptor.inputs.size(); ++index) {
        PipelinePortSnapshot port;
        port.index = static_cast<int>(index);
        port.name = descriptor.inputs[index].name;
        port.data_type = descriptor.inputs[index].data_type;
        item.inputs.push_back(std::move(port));
    }
    for (std::size_t index = 0; index < descriptor.outputs.size(); ++index) {
        PipelinePortSnapshot port;
        port.index = static_cast<int>(index);
        port.name = descriptor.outputs[index].name;
        port.data_type = descriptor.outputs[index].data_type;
        item.outputs.push_back(std::move(port));
    }
    return item;
}

void add_pipeline_edge(PipelineSnapshot& snapshot, const std::string& from, const std::string& to,
                       int from_port, int to_port, const std::string& data_type) {
    PipelineEdgeSnapshot edge;
    edge.from = from;
    edge.to = to;
    edge.from_port = from_port;
    edge.to_port = to_port;
    edge.data_type = data_type;
    snapshot.edges.push_back(std::move(edge));
    auto find = [&snapshot](const std::string& id) -> PipelineNodeSnapshot* {
        for (PipelineNodeSnapshot& node : snapshot.nodes) {
            if (node.id == id) {
                return &node;
            }
        }
        return nullptr;
    };
    if (PipelineNodeSnapshot* source = find(from)) {
        if (from_port >= 0 && static_cast<std::size_t>(from_port) < source->outputs.size()) {
            PipelinePortSnapshot& port = source->outputs[static_cast<std::size_t>(from_port)];
            port.connected = true;
            port.connected_node = to;
            port.connected_port = to_port;
        }
    }
    if (PipelineNodeSnapshot* target = find(to)) {
        if (to_port >= 0 && static_cast<std::size_t>(to_port) < target->inputs.size()) {
            PipelinePortSnapshot& port = target->inputs[static_cast<std::size_t>(to_port)];
            port.connected = true;
            port.connected_node = from;
            port.connected_port = from_port;
        }
    }
}

void append_audio_pipeline(const NleSessionImpl& session, const Timeline& timeline,
                           FrameNumber frame, PipelineSnapshot& snapshot) {
    const FrameComposition composition = build_frame_composition(timeline, frame);
    if (composition.audio_layers.empty()) {
        return;
    }
    const int mix_rate = timeline.audio_sample_rate > 0 ? timeline.audio_sample_rate : 48000;
    const std::uint64_t generation =
        session.preview_generation_ != nullptr ? session.preview_generation_->load() : 0;
    const NodeId operation_id = !session.audio_node_id_.is_nil()
                                    ? session.audio_node_id_
                                    : derive_uuid(session.project_id, "audio_playback", generation);
    std::string status = session.playing_ ? "running" : "idle";
    if (!session.audio_sink_) {
        status = "no audio sink";
    }
    const std::string detail = std::to_string(composition.audio_layers.size()) + " clip(s) · " +
                               std::to_string(mix_rate) + " Hz stereo · " + status;
    snapshot.nodes.push_back(make_operation_node(operation_id.to_string(),
                                                 AudioPlaybackNode::describe(), "AudioPlaybackNode",
                                                 detail, "audio", "operation"));

    const bool connected = session.audio_sink_ != nullptr;
    const bool audio_clock = session.playing_ && connected && session.playback_clock_ != nullptr &&
                             session.playback_clock_->is_audio_driven();
    const std::string sink_id = derive_uuid(timeline.id, "audio_sink", 0).to_string();
    PipelineNodeSnapshot sink;
    sink.id = sink_id;
    sink.kind = "audio_sink";
    sink.label = "AudioSink";
    sink.lane = "audio";
    sink.domain = "endpoint";
    if (!connected) {
        sink.detail = "not configured";
    } else if (session.playing_) {
        sink.detail = audio_clock ? "playing · audio clock" : "playing";
    } else {
        sink.detail = "connected";
    }
    PipelinePortSnapshot pcm;
    pcm.index = 0;
    pcm.name = "pcm";
    pcm.data_type = "pcm_stream";
    sink.inputs.push_back(std::move(pcm));
    snapshot.nodes.push_back(std::move(sink));
    add_pipeline_edge(snapshot, operation_id.to_string(), sink_id, 0, 0, "pcm_stream");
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
        return base::Status::error(base::ErrorCode::kNotFound, "no active preview transaction");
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

base::Result<TimelineHierarchySnapshot> TimelineService::hierarchy(
    const HierarchyQuery& query) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (query.visible_range.has_value() &&
        (!query.visible_range->valid() || query.visible_range->empty())) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "hierarchy visible range is invalid");
    }
    const Timeline* timeline = session_->displayed_timeline();
    const bool preview = session_->preview_active_;
    const TimelineVersion version =
        preview ? session_->preview_base_version_ : session_->edit_session.version();
    return build_hierarchy(*session_, *timeline, query, version, preview);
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

base::Result<PipelineSnapshot> TimelineService::pipeline(FrameNumber frame) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    if (frame < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "pipeline frame cannot be negative");
    }
    const Timeline* timeline = session_->displayed_timeline();
    if (timeline == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "timeline has no renderable content");
    }
    const OutputSpec spec = session_->preview_output_spec();
    GraphBuilderOptions options;
    options.media_root = session_->media_root();
    options.registry = session_->node_registry;
    auto built = GraphBuilder(options).build(*timeline, FrameRange{frame, 1}, spec);
    if (!built.ok()) {
        return built.status();
    }
    const auto& graph = built.value();
    auto order = graph->topological_order();
    if (!order.ok()) {
        return order.status();
    }

    PipelineSnapshot snapshot;
    snapshot.timeline_version = session_->displayed_version();
    snapshot.frame = frame;
    snapshot.preview = session_->preview_active_;
    for (const NodeId& id : order.value()) {
        const auto node = graph->find_node(id);
        if (node == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "pipeline node disappeared during snapshot");
        }
        PipelineNodeSnapshot item;
        item.id = id.to_string();
        populate_video_node(*node, item);
        snapshot.nodes.push_back(std::move(item));
    }
    for (const NodeId& id : order.value()) {
        const auto node = graph->find_node(id);
        if (node == nullptr) {
            continue;
        }
        const std::vector<ResourceSlot> slots = node->input_slots();
        const int inputs = std::min<int>(node->input_count(), static_cast<int>(slots.size()));
        for (int port = 0; port < inputs; ++port) {
            const ResourceSlot& slot = slots[static_cast<std::size_t>(port)];
            if (slot.is_nil()) {
                continue;
            }
            add_pipeline_edge(snapshot, slot.node.to_string(), id.to_string(), slot.port, port,
                              "video");
        }
    }
    append_audio_pipeline(*session_, *timeline, frame, snapshot);
    snapshot.audio_driven = session_->playing_ && session_->audio_sink_ != nullptr &&
                            session_->playback_clock_ != nullptr &&
                            session_->playback_clock_->is_audio_driven();
    return snapshot;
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
                    add(std::max<FrameNumber>(0, clip.timeline_range.end() - transition.duration));
                }
            }
            for (const Effect& effect : clip.effects) {
                if (!effect.active_range.empty()) {
                    add(effect.active_range.start);
                    add(effect.active_range.end());
                }
            }
        }
        for (const Effect& effect : track.effects) {
            if (!effect.active_range.empty()) {
                add(effect.active_range.start);
                add(effect.active_range.end());
            }
        }
    }
    return std::vector<FrameNumber>(points.begin(), points.end());
}

namespace {

NodeGroupSnapshot make_node_group_snapshot(const NodeGroup& group) {
    NodeGroupSnapshot snapshot;
    snapshot.id = group.id;
    snapshot.name = group.name;
    snapshot.asset_id = group.asset_id;
    for (const GraphNode& node : group.nodes) {
        NodeGroupNodeSnapshot node_snapshot;
        node_snapshot.id = node.id;
        node_snapshot.type = node.type;
        node_snapshot.name = node.name;
        node_snapshot.x = node.x;
        node_snapshot.y = node.y;
        node_snapshot.cache_state = node.cache_state;
        node_snapshot.error = node.error;
        node_snapshot.is_frame = node.is_frame;
        node_snapshot.is_reroute = node.is_reroute;
        node_snapshot.is_switch = node.is_switch;
        node_snapshot.is_compare = node.is_compare;
        node_snapshot.is_boolean = node.is_boolean;
        for (std::size_t index = 0; index < node.inputs.size(); ++index) {
            const GraphSocket& socket = node.inputs[index];
            NodeSocketSnapshot socket_snapshot;
            socket_snapshot.index = static_cast<int>(index);
            socket_snapshot.name = socket.name;
            socket_snapshot.type = socket.type;
            socket_snapshot.is_field = socket.is_field;
            for (const GraphLink& link : group.links) {
                if (link.to_node == node.id && link.to_socket == static_cast<int>(index)) {
                    socket_snapshot.connected = true;
                    socket_snapshot.connected_node = link.from_node.to_string();
                    socket_snapshot.connected_socket = link.from_socket;
                }
            }
            node_snapshot.inputs.push_back(std::move(socket_snapshot));
        }
        for (std::size_t index = 0; index < node.outputs.size(); ++index) {
            const GraphSocket& socket = node.outputs[index];
            NodeSocketSnapshot socket_snapshot;
            socket_snapshot.index = static_cast<int>(index);
            socket_snapshot.name = socket.name;
            socket_snapshot.type = socket.type;
            socket_snapshot.is_field = socket.is_field;
            for (const GraphLink& link : group.links) {
                if (link.from_node == node.id && link.from_socket == static_cast<int>(index)) {
                    socket_snapshot.connected = true;
                    socket_snapshot.connected_node = link.to_node.to_string();
                    socket_snapshot.connected_socket = link.to_socket;
                }
            }
            node_snapshot.outputs.push_back(std::move(socket_snapshot));
        }
        for (const GraphParam& param : node.params) {
            NodeParamSnapshot param_snapshot;
            param_snapshot.id = param.id;
            param_snapshot.label = param.label;
            param_snapshot.mode = param.mode;
            param_snapshot.value = param.value;
            param_snapshot.field_node = param.field_node;
            param_snapshot.field_socket = param.field_socket;
            param_snapshot.domain = param.domain;
            param_snapshot.accepts_field = param.accepts_field;
            node_snapshot.params.push_back(std::move(param_snapshot));
        }
        snapshot.nodes.push_back(std::move(node_snapshot));
    }
    for (const GraphLink& link : group.links) {
        NodeGroupEdgeSnapshot edge;
        edge.from_node = link.from_node;
        edge.from_socket = link.from_socket;
        edge.to_node = link.to_node;
        edge.to_socket = link.to_socket;
        edge.type = link.type;
        snapshot.links.push_back(edge);
    }
    return snapshot;
}

}  // namespace

base::Result<NodeGroupSnapshot> TimelineService::node_group(NodeGroupId id) const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    const Timeline& timeline = *session_->displayed_timeline();
    const NodeGroup* group = timeline.find_node_group(id);
    if (group == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound, "node group not found");
    }
    return make_node_group_snapshot(*group);
}

base::Result<std::vector<NodeGroupSnapshot>> TimelineService::node_groups() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    const Timeline& timeline = *session_->displayed_timeline();
    std::vector<NodeGroupSnapshot> result;
    result.reserve(timeline.node_groups.size());
    for (const NodeGroup& group : timeline.node_groups) {
        result.push_back(make_node_group_snapshot(group));
    }
    return result;
}

base::Result<std::vector<MediaAttributeDescriptor>> TimelineService::attributes() const {
    if (session_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "service is not bound");
    }
    std::vector<MediaAttributeDescriptor> result;
    result.push_back(MediaAttributeDescriptor{"name", "string", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"filename", "string", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"path", "string", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"duration", "float", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"width", "int", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"height", "int", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"fps", "float", FieldDomain::Clip});
    result.push_back(MediaAttributeDescriptor{"track_name", "string", FieldDomain::Track});
    result.push_back(MediaAttributeDescriptor{"semantic_label", "string", FieldDomain::Event});
    return result;
}

}  // namespace rookie::nle
