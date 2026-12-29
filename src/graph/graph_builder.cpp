#include "graph/graph_builder.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "graph/nodes.h"

namespace rookie::nle {
namespace {

struct IdScope {
    bool nested{false};
    UUID128 outer_clip{};
};

struct BuildState {
    const GraphBuilderOptions& options;
    std::shared_ptr<EditGraph> graph;
    std::unordered_set<TimelineId, UUID128Hash> active_timelines{};
    int max_depth{4};
};

struct Branch {
    ClipId clip_id{};
    FrameRange timeline_range{0, 0};
    ResourceSlot root{};
};

struct TrackRoot {
    ResourceSlot root{};
    int layer{0};
};

struct ActiveGuard {
    std::unordered_set<TimelineId, UUID128Hash>& active;
    TimelineId id{};
    bool inserted{false};

    ActiveGuard(std::unordered_set<TimelineId, UUID128Hash>& set, TimelineId timeline_id)
        : active(set), id(timeline_id) {
        inserted = active.insert(id).second;
    }
    ~ActiveGuard() {
        if (inserted) {
            active.erase(id);
        }
    }
};

NodeId node_id(const IdScope& scope, const UUID128& owner, const std::string& role,
               std::uint64_t index) {
    if (scope.nested) {
        return derive_uuid(scope.outer_clip, owner.to_string() + ":" + role, index);
    }
    return derive_uuid(owner, role, index);
}

PortDesc desired_desc(const OutputSpec& spec) {
    return PortDesc{spec.media, spec.pixel_format, spec.resolution, Timebase{spec.frame_rate}};
}

base::Status add_node(BuildState& state, int depth, const EditGraph::NodePtr& node) {
    if (depth > 0 && state.graph->node_count() + 1 > state.options.max_inline_nodes) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "nested timeline inline node limit exceeded; use baked proxy fallback");
    }
    return state.graph->add_node(node);
}

ConvertReason convert_reason(const PortDesc& source, const PortDesc& target) {
    const bool scale = source.resolution != target.resolution;
    const bool format = source.media != target.media || source.format != target.format;
    const bool timebase = source.timebase != target.timebase;
    const int differences = static_cast<int>(scale) + static_cast<int>(format) +
                            static_cast<int>(timebase);
    if (differences > 1) {
        return ConvertReason::Combined;
    }
    if (scale) {
        return ConvertReason::Scale;
    }
    if (format) {
        return ConvertReason::Format;
    }
    return ConvertReason::Timebase;
}

base::Result<ResourceSlot> add_convert(BuildState& state, int depth, const IdScope& scope,
                                       const UUID128& owner, const ResourceSlot& input,
                                       const PortDesc& input_desc, const PortDesc& target) {
    const PortDesc dummy_input = input_desc;
    if (input_desc.compatible_with(target)) {
        return input;
    }
    const NodeId id = node_id(scope, owner, "convert", 0);
    auto node = std::make_shared<ConvertNode>(id, dummy_input, target,
                                              convert_reason(input_desc, target));
    base::Status status = add_node(state, depth, node);
    if (!status.ok()) {
        return status;
    }
    status = state.graph->connect(input.node, input.port, id, 0);
    if (!status.ok()) {
        return status;
    }
    return ResourceSlot{id, 0};
}

FrameNumber clamp_to_source(const Clip& clip, FrameNumber frame) {
    if (clip.source_range.empty()) {
        return clip.source_range.start;
    }
    const FrameNumber last = clip.source_range.end() - 1;
    return std::clamp(frame, clip.source_range.start, last);
}

std::vector<const Track*> effect_children_by_layer(const Timeline& timeline,
                                                   const TrackId& parent_id) {
    std::vector<const Track*> children;
    for (const Track* child : timeline.track_children(parent_id)) {
        if (!child->enabled) {
            continue;
        }
        if (child->kind != TrackKind::Effect && child->kind != TrackKind::Algorithm) {
            continue;
        }
        children.push_back(child);
    }
    std::stable_sort(children.begin(), children.end(),
                     [](const Track* lhs, const Track* rhs) {
                         return lhs->layer < rhs->layer;
                     });
    return children;
}

base::Result<ResourceSlot> build_timeline_graph(BuildState& state, const Timeline& timeline,
                                                const FrameRange& project_range,
                                                const OutputSpec& spec, const FrameMapper& mapper,
                                                const IdScope& scope, int depth) {
    if (depth > state.max_depth) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "nested timeline depth limit exceeded");
    }
    ActiveGuard guard(state.active_timelines, timeline.id);
    if (!guard.inserted) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "nested timeline cycle detected");
    }
    const base::Status validation = timeline.validate();
    if (!validation.ok()) {
        return validation;
    }
    const PortDesc target_desc = desired_desc(spec);
    std::vector<TrackRoot> track_roots;

    for (const Track& track : timeline.tracks) {
        if (track.parent_id.has_value()) {
            continue;
        }
        if (!track.enabled || track.kind != TrackKind::Video) {
            continue;
        }
        std::vector<Branch> branches;
        std::unordered_map<UUID128, std::size_t, UUID128Hash> port_by_clip;

        for (std::size_t index = 0; index < track.clips.size(); ++index) {
            const Clip& clip = track.clips[index];
            FrameNumber before_extra = 0;
            if (index > 0) {
                const Clip& previous = track.clips[index - 1];
                if (previous.timeline_range.end() == clip.timeline_range.start) {
                    for (const Transition& transition : previous.transitions) {
                        if (transition.boundary == Boundary::Out && transition.duration > 0) {
                            before_extra = std::max(before_extra, transition.duration);
                        }
                    }
                    for (const Transition& transition : clip.transitions) {
                        if (transition.boundary == Boundary::In && transition.duration > 0) {
                            before_extra = std::max(before_extra, transition.duration);
                        }
                    }
                }
            }
            const FrameNumber expanded_start =
                std::max<FrameNumber>(0, clip.timeline_range.start - before_extra);
            const FrameRange expanded{expanded_start,
                                      clip.timeline_range.end() - expanded_start};
            if (!expanded.intersect(project_range).has_value()) {
                continue;
            }

            ResourceSlot root;
            PortDesc root_desc = target_desc;

            if (const NestedTimeline* nested = clip.nested_source()) {
                const Timeline* inner = state.options.nested_resolver
                                            ? state.options.nested_resolver(nested->inner)
                                            : nullptr;
                if (inner == nullptr) {
                    return base::Status::errorf(base::ErrorCode::kNotFound,
                                                "nested timeline not found: {}",
                                                nested->inner.to_string());
                }
                if (depth + 1 > state.max_depth) {
                    return base::Status::error(base::ErrorCode::kNotSupported,
                                               "nested timeline depth limit exceeded");
                }
                const FrameNumber inner_start = clamp_to_source(
                    clip, map_clip_frame(clip, timeline.project_frame_rate, project_range.start,
                                         state.options.mapping_policy));
                const FrameNumber inner_last = clamp_to_source(
                    clip, map_clip_frame(clip, timeline.project_frame_rate,
                                         project_range.start + project_range.duration - 1,
                                         state.options.mapping_policy));
                const FrameNumber inner_duration =
                    inner_last >= inner_start ? inner_last - inner_start + 1 : 1;
                const FrameRange inner_range{inner_start, inner_duration};
                FrameMapper inner_mapper = mapper;
                inner_mapper.append_clip(clip, timeline.project_frame_rate,
                                         state.options.mapping_policy);
                const IdScope inner_scope{true, clip.id};
                auto inner_root = build_timeline_graph(state, *inner, inner_range, spec,
                                                       inner_mapper, inner_scope, depth + 1);
                if (!inner_root.ok()) {
                    return inner_root.status();
                }
                root = inner_root.value();
                const EditGraph::NodePtr inner_node = state.graph->find_node(root.node);
                if (inner_node != nullptr) {
                    root_desc = inner_node->output_desc(root.port);
                }
                auto converted = add_convert(state, depth, scope, clip.id, root, root_desc,
                                             target_desc);
                if (!converted.ok()) {
                    return converted.status();
                }
                root = converted.value();
                root_desc = target_desc;
            } else {
                FrameMapper clip_mapper = mapper;
                clip_mapper.append_clip(clip, timeline.project_frame_rate,
                                        state.options.mapping_policy);
                const NodeId source_id = node_id(scope, clip.id, "source", 0);
                auto source = std::make_shared<ClipSourceNode>(source_id, clip, clip_mapper,
                                                               state.options.proxy_mode);
                base::Status status = add_node(state, depth, source);
                if (!status.ok()) {
                    return status;
                }
                root = ResourceSlot{source_id, 0};
                root_desc = source->output_desc(0);
                if (const MediaRef* media = clip.media_source(); media != nullptr) {
                    const NodeId decoder_id = node_id(scope, clip.id, "decoder", 0);
                    auto decoder = std::make_shared<DecoderNode>(decoder_id, *media, root_desc,
                                                                  state.options.media_root);
                    base::Status decoder_status = add_node(state, depth, decoder);
                    if (!decoder_status.ok()) {
                        return decoder_status;
                    }
                    decoder_status = state.graph->connect(root.node, root.port, decoder_id, 0);
                    if (!decoder_status.ok()) {
                        return decoder_status;
                    }
                    root = ResourceSlot{decoder_id, 0};
                    root_desc = decoder->output_desc(0);
                }
                auto converted = add_convert(state, depth, scope, clip.id, root, root_desc,
                                             target_desc);
                if (!converted.ok()) {
                    return converted.status();
                }
                root = converted.value();
                root_desc = target_desc;
            }

            for (std::size_t effect_index = 0; effect_index < clip.effects.size();
                 ++effect_index) {
                const Effect& effect = clip.effects[effect_index];
                if (!effect.enabled) {
                    continue;
                }
                if (!effect.active_range.empty() &&
                    !effect.active_range.intersect(project_range).has_value()) {
                    continue;
                }
                const NodeId effect_id = node_id(scope, clip.id, "effect", effect_index);
                std::shared_ptr<INode> effect_node;
                if (effect.type == EffectType::Sticker) {
                    effect_node = std::make_shared<StickerNode>(
                        effect_id, effect, clip.timeline_range, target_desc, mapper);
                } else {
                    effect_node = std::make_shared<EffectNode>(
                        effect_id, effect, clip.timeline_range, target_desc, mapper);
                }
                base::Status status = add_node(state, depth, effect_node);
                if (!status.ok()) {
                    return status;
                }
                status = state.graph->connect(root.node, root.port, effect_id, 0);
                if (!status.ok()) {
                    return status;
                }
                root = ResourceSlot{effect_id, 0};
            }

            port_by_clip[clip.id] = branches.size();
            branches.push_back(Branch{clip.id, clip.timeline_range, root});
        }

        if (branches.empty()) {
            continue;
        }

        const NodeId composite_id = node_id(scope, track.id, "composite_track", 0);
        auto composite = std::make_shared<CompositeNode>(
            composite_id, target_desc, mapper, static_cast<int>(branches.size()));
        base::Status status = add_node(state, depth, composite);
        if (!status.ok()) {
            return status;
        }
        for (std::size_t port = 0; port < branches.size(); ++port) {
            status = state.graph->connect(branches[port].root.node, branches[port].root.port,
                                          composite_id, static_cast<int>(port));
            if (!status.ok()) {
                return status;
            }
            composite->set_layer(static_cast<int>(port),
                                 CompositeLayer{branches[port].timeline_range, track.layer, 1.0F});
        }

        for (std::size_t index = 0; index + 1 < track.clips.size(); ++index) {
            const Clip& left = track.clips[index];
            const Clip& right = track.clips[index + 1];
            if (left.timeline_range.end() != right.timeline_range.start) {
                continue;
            }
            const auto left_port = port_by_clip.find(left.id);
            const auto right_port = port_by_clip.find(right.id);
            if (left_port == port_by_clip.end() || right_port == port_by_clip.end()) {
                continue;
            }
            Transition selected{};
            bool found = false;
            for (const Transition& transition : left.transitions) {
                if (transition.boundary == Boundary::Out && transition.duration > 0) {
                    selected = transition;
                    found = true;
                    break;
                }
            }
            if (!found) {
                for (const Transition& transition : right.transitions) {
                    if (transition.boundary == Boundary::In && transition.duration > 0) {
                        selected = transition;
                        found = true;
                        break;
                    }
                }
            }
            if (!found) {
                continue;
            }
            const FrameNumber boundary = left.timeline_range.end();
            const FrameNumber mix_start = std::max<FrameNumber>(0, boundary - selected.duration);
            const FrameRange mix_range{mix_start, selected.duration};
            if (!mix_range.intersect(project_range).has_value()) {
                continue;
            }
            CompositeTransition binding;
            binding.from_port = static_cast<int>(left_port->second);
            binding.to_port = static_cast<int>(right_port->second);
            binding.kind = selected.kind;
            binding.mix_range = mix_range;
            composite->add_transition(binding);
        }

        ResourceSlot track_root{composite_id, 0};
        const FrameRange content_range = timeline.track_content_range(track);
        if (!content_range.empty()) {
            for (const Track* child : effect_children_by_layer(timeline, track.id)) {
                for (std::size_t effect_index = 0; effect_index < child->effects.size();
                     ++effect_index) {
                    Effect effect = child->effects[effect_index];
                    FrameRange active = content_range;
                    if (!effect.active_range.empty()) {
                        const auto overlap = effect.active_range.intersect(content_range);
                        if (!overlap.has_value()) {
                            continue;
                        }
                        active = *overlap;
                        effect.active_range = active;
                    }
                    if (!active.intersect(project_range).has_value()) {
                        continue;
                    }
                    const NodeId effect_id =
                        node_id(scope, child->id, "effect", effect_index);
                    std::shared_ptr<INode> effect_node;
                    if (effect.type == EffectType::Sticker) {
                        effect_node = std::make_shared<StickerNode>(
                            effect_id, effect, content_range, target_desc, mapper);
                    } else {
                        effect_node = std::make_shared<EffectNode>(
                            effect_id, effect, content_range, target_desc, mapper);
                    }
                    base::Status status = add_node(state, depth, effect_node);
                    if (!status.ok()) {
                        return status;
                    }
                    status = state.graph->connect(track_root.node, track_root.port,
                                                  effect_id, 0);
                    if (!status.ok()) {
                        return status;
                    }
                    track_root = ResourceSlot{effect_id, 0};
                }
            }
        }
        track_roots.push_back(TrackRoot{track_root, track.layer});
    }

    std::stable_sort(track_roots.begin(), track_roots.end(),
                     [](const TrackRoot& lhs, const TrackRoot& rhs) {
                         return lhs.layer < rhs.layer;
                     });
    const NodeId final_id = node_id(scope, timeline.id, "composite_final", 0);
    auto final_composite = std::make_shared<CompositeNode>(
        final_id, target_desc, mapper, static_cast<int>(track_roots.size()));
    final_composite->set_layer_stack(true);
    base::Status status = add_node(state, depth, final_composite);
    if (!status.ok()) {
        return status;
    }
    for (std::size_t port = 0; port < track_roots.size(); ++port) {
        status = state.graph->connect(track_roots[port].root.node, track_roots[port].root.port,
                                      final_id, static_cast<int>(port));
        if (!status.ok()) {
            return status;
        }
        final_composite->set_layer(static_cast<int>(port),
                                   CompositeLayer{project_range, track_roots[port].layer, 1.0F});
    }
    return ResourceSlot{final_id, 0};
}

}  // namespace

base::Result<std::shared_ptr<EditGraph>> GraphBuilder::build(const Timeline& timeline,
                                                             const FrameRange& output_range,
                                                             const OutputSpec& spec) const {
    if (!spec.valid()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "output spec is invalid");
    }
    if (!output_range.valid() || output_range.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "output frame range is invalid or empty");
    }
    if (!timeline.project_frame_rate.valid() || timeline.project_frame_rate.num == 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "project frame rate is invalid");
    }

    FrameMapper root_mapper;
    if (timeline.project_frame_rate != spec.frame_rate) {
        root_mapper.append_rate(timeline.project_frame_rate, spec.frame_rate,
                                options_.mapping_policy);
    }
    FrameNumber project_start = output_range.start;
    FrameNumber project_last = output_range.end() - 1;
    if (!root_mapper.identity()) {
        project_start = root_mapper.map(output_range.start);
        project_last = root_mapper.map(output_range.end() - 1);
    }
    if (project_last < project_start) {
        project_last = project_start;
    }
    const FrameRange project_range{project_start, project_last - project_start + 1};

    auto graph = std::make_shared<EditGraph>();
    BuildState state{options_, graph, {}, options_.max_nested_depth};
    const IdScope root_scope;
    auto root = build_timeline_graph(state, timeline, project_range, spec, root_mapper,
                                     root_scope, 0);
    if (!root.ok()) {
        return root.status();
    }
    ResourceSlot final_root = root.value();
    if (!options_.encode_output_path.empty()) {
        const NodeId encoder_id = node_id(root_scope, timeline.id, "encoder", 0);
        auto encoder_node = std::make_shared<EncoderNode>(
            encoder_id, spec, options_.encode_output_path, options_.encode_options);
        const base::Status encoder_status = add_node(state, 0, encoder_node);
        if (!encoder_status.ok()) {
            return encoder_status;
        }
        const base::Status connect_status =
            graph->connect(final_root.node, final_root.port, encoder_id, 0);
        if (!connect_status.ok()) {
            return connect_status;
        }
        final_root = ResourceSlot{encoder_id, 0};
    }
    const NodeId output_id = node_id(root_scope, timeline.id, "output", 0);
    auto output_node = std::make_shared<OutputNode>(output_id, spec);
    const base::Status add_status = add_node(state, 0, output_node);
    if (!add_status.ok()) {
        return add_status;
    }
    const base::Status connect_status =
        graph->connect(final_root.node, final_root.port, output_id, 0);
    if (!connect_status.ok()) {
        return connect_status;
    }
    const base::Status validation = graph->validate();
    if (!validation.ok()) {
        return validation;
    }
    return graph;
}

}  // namespace rookie::nle
