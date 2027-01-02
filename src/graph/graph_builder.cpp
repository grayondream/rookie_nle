#include "graph/graph_builder.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "algorithm/algorithm_registry.h"
#include "graph/node_group_compiler.h"
#include "graph/nodes.h"
#include "graph/render_node_adapter.h"
#include "plugin/render_builtins.h"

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

struct TransitionBranch {
    int from_port{0};
    int to_port{1};
    FrameRange mix_range{0, 0};
    std::shared_ptr<RenderNodeAdapter> node{};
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
    const int differences =
        static_cast<int>(scale) + static_cast<int>(format) + static_cast<int>(timebase);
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

base::Result<std::shared_ptr<RenderNodeAdapter>> make_render_node(
    const BuildState& state, const NodeId& id, const std::string& type_id,
    std::uint32_t type_version, NodeType node_type, const RenderPrepareContext& prepare) {
    if (!state.options.registry) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node registry is not configured");
    }
    auto render = state.options.registry->create_render(type_id, type_version, prepare);
    if (!render.ok()) {
        return render.status();
    }
    const GpuWorkDesc work = render.value()->gpu_work();
    auto adapter = std::make_shared<RenderNodeAdapter>(id, std::move(render).value(), node_type,
                                                       type_id, type_version, prepare.input_descs,
                                                       prepare.output_desc, work);
    return adapter;
}

base::Result<ResourceSlot> add_convert(BuildState& state, int depth, const IdScope& scope,
                                       const UUID128& owner, const ResourceSlot& input,
                                       const PortDesc& input_desc, const PortDesc& target) {
    const PortDesc dummy_input = input_desc;
    if (input_desc.compatible_with(target)) {
        return input;
    }
    const NodeId id = node_id(scope, owner, "convert", 0);
    auto node =
        std::make_shared<ConvertNode>(id, dummy_input, target, convert_reason(input_desc, target));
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
                     [](const Track* lhs, const Track* rhs) { return lhs->layer < rhs->layer; });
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
            const FrameRange expanded{expanded_start, clip.timeline_range.end() - expanded_start};
            if (!expanded.intersect(project_range).has_value()) {
                continue;
            }

            ResourceSlot root;
            PortDesc root_desc = target_desc;

            if (clip.nested_source() != nullptr) {
                const std::string clip_type_id =
                    clip.source_type_id.empty() || (clip.source_type_id == "rookie.clip.media" &&
                                                    clip.nested_source() != nullptr)
                        ? std::string("rookie.clip.nested_timeline")
                        : clip.source_type_id;
                auto compiler = state.options.registry->create_clip_compiler(clip_type_id);
                if (!compiler.ok()) {
                    return compiler.status();
                }
                ClipCompileContext compile_context{timeline,
                                                   clip,
                                                   project_range,
                                                   spec,
                                                   mapper,
                                                   state.options.proxy_mode,
                                                   state.options.mapping_policy,
                                                   state.options.media_root,
                                                   {}};
                compile_context.compile_nested =
                    [&](TimelineId inner_id, FrameRange requested_range,
                        FrameMapper passed_mapper) -> base::Result<ResourceSlot> {
                    const Timeline* inner = state.options.nested_resolver
                                                ? state.options.nested_resolver(inner_id)
                                                : nullptr;
                    if (inner == nullptr) {
                        return base::Status::errorf(base::ErrorCode::kNotFound,
                                                    "nested timeline not found: {}",
                                                    inner_id.to_string());
                    }
                    if (depth + 1 > state.max_depth) {
                        return base::Status::error(base::ErrorCode::kNotSupported,
                                                   "nested timeline depth limit exceeded");
                    }
                    const FrameNumber inner_start = clamp_to_source(
                        clip, map_clip_frame(clip, timeline.project_frame_rate,
                                             requested_range.start, state.options.mapping_policy));
                    const FrameNumber inner_last = clamp_to_source(
                        clip, map_clip_frame(clip, timeline.project_frame_rate,
                                             requested_range.start + requested_range.duration - 1,
                                             state.options.mapping_policy));
                    const FrameNumber inner_duration =
                        inner_last >= inner_start ? inner_last - inner_start + 1 : 1;
                    const FrameRange inner_range{inner_start, inner_duration};
                    FrameMapper inner_mapper = passed_mapper;
                    inner_mapper.append_clip(clip, timeline.project_frame_rate,
                                             state.options.mapping_policy);
                    const IdScope inner_scope{true, clip.id};
                    return build_timeline_graph(state, *inner, inner_range, spec, inner_mapper,
                                                inner_scope, depth + 1);
                };
                auto compiled = compiler.value()->compile(compile_context);
                if (!compiled.ok()) {
                    return compiled.status();
                }
                root = compiled.value().root;
                const EditGraph::NodePtr inner_node = state.graph->find_node(root.node);
                if (inner_node != nullptr) {
                    root_desc = inner_node->output_desc(root.port);
                }
                auto converted =
                    add_convert(state, depth, scope, clip.id, root, root_desc, target_desc);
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
                auto converted =
                    add_convert(state, depth, scope, clip.id, root, root_desc, target_desc);
                if (!converted.ok()) {
                    return converted.status();
                }
                root = converted.value();
                root_desc = target_desc;
            }

            for (std::size_t effect_index = 0; effect_index < clip.effects.size(); ++effect_index) {
                const Effect& effect = clip.effects[effect_index];
                if (!effect.enabled) {
                    continue;
                }
                if (!effect.active_range.empty() &&
                    !effect.active_range.intersect(project_range).has_value()) {
                    continue;
                }
                if (!effect.node_group_id.empty()) {
                    if (!state.options.registry) {
                        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                                   "node registry is not configured");
                    }
                    const auto group_id = UUID128::from_string(effect.node_group_id);
                    const NodeGroup* group =
                        group_id.has_value() ? timeline.find_node_group(*group_id) : nullptr;
                    if (group == nullptr) {
                        return base::Status::errorf(base::ErrorCode::kNotFound,
                                                    "node group not found: {}",
                                                    effect.node_group_id);
                    }
                    const NodeGroupCompiler compiler(state.options.registry);
                    RenderPrepareFactory prepare_factory(
                        [&state, &mapper, &spec, &clip, &effect, &target_desc](
                            NodeId id, const std::string& type_id, std::uint32_t version,
                            const RenderPrepareContext& context)
                            -> base::Result<std::shared_ptr<INode>> {
                            RenderPrepareContext prepare = context;
                            prepare.id = id;
                            prepare.type_id = type_id;
                            prepare.type_version = version;
                            prepare.clip_range = clip.timeline_range;
                            prepare.active_range = effect.active_range;
                            prepare.output_desc = target_desc;
                            prepare.mapper = mapper;
                            prepare.output_spec = spec;
                            for (const auto& [name, value] : effect.params.constants) {
                                prepare.params.constants[name] = value;
                            }
                            for (const auto& [name, track] : effect.params.tracks) {
                                prepare.params.tracks[name] = track;
                            }
                            prepare.proxy_mode = state.options.proxy_mode;
                            prepare.media_root = state.options.media_root;
                            auto made = make_render_node(state, id, type_id, version,
                                                         NodeType::Effect, prepare);
                            if (!made.ok()) {
                                return made.status();
                            }
                            return std::shared_ptr<INode>(made.value());
                        });
                    auto compiled = compiler.compile_effect(*group, root, target_desc, target_desc,
                                                            prepare_factory, *state.graph);
                    if (!compiled.ok()) {
                        return compiled.status();
                    }
                    root = compiled.value();
                    continue;
                }
                const NodeId effect_id = node_id(scope, clip.id, "effect", effect_index);
                const std::string effect_type_id = effect.effective_type_id();
                const bool builtin_effect = effect_type_from_id(effect_type_id).has_value() &&
                                            effect_type_id.starts_with("rookie.effect.");
                std::shared_ptr<INode> effect_node;
                if (builtin_effect) {
                    if (effect.type == EffectType::Sticker) {
                        effect_node = std::make_shared<StickerNode>(
                            effect_id, effect, clip.timeline_range, target_desc, mapper);
                    } else {
                        effect_node = std::make_shared<EffectNode>(
                            effect_id, effect, clip.timeline_range, target_desc, mapper);
                    }
                    const base::Status status = add_node(state, depth, effect_node);
                    if (!status.ok()) {
                        return status;
                    }
                } else {
                    if (!state.options.registry) {
                        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                                   "node registry is not configured");
                    }
                    if (!state.options.registry->descriptor(effect_type_id, effect.type_version)
                             .ok()) {
                        return base::Status::errorf(base::ErrorCode::kNotFound,
                                                    "missing render node type: {}", effect_type_id);
                    }
                    RenderPrepareContext prepare;
                    prepare.id = effect_id;
                    prepare.type_id = effect_type_id;
                    prepare.type_version = effect.type_version;
                    prepare.clip_range = clip.timeline_range;
                    prepare.active_range = effect.active_range;
                    prepare.output_desc = target_desc;
                    prepare.input_descs = {target_desc};
                    prepare.mapper = mapper;
                    prepare.output_spec = spec;
                    prepare.params = effect.params;
                    prepare.proxy_mode = state.options.proxy_mode;
                    prepare.media_root = state.options.media_root;
                    auto made = make_render_node(state, effect_id, effect_type_id,
                                                 effect.type_version, NodeType::Effect, prepare);
                    if (!made.ok()) {
                        return made.status();
                    }
                    effect_node = made.value();
                    const base::Status status = add_node(state, depth, effect_node);
                    if (!status.ok()) {
                        return status;
                    }
                }
                base::Status status = base::Status::success();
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

        std::vector<TransitionBranch> transition_branches;
        std::vector<FrameRange> branch_layers;
        branch_layers.reserve(branches.size());
        for (const Branch& branch : branches) {
            branch_layers.push_back(branch.timeline_range);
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
            const NodeId transition_id =
                node_id(scope, track.id, "transition", transition_branches.size());
            const std::string base_type_id = selected.type_id.empty()
                                                 ? legacy_transition_type_id(selected.kind)
                                                 : selected.type_id;
            const std::string render_type_id = builtin_render_transition_type_id(base_type_id);
            if (!state.options.registry) {
                return base::Status::error(base::ErrorCode::kInvalidArgument,
                                           "node registry is not configured");
            }
            if (!state.options.registry->descriptor(render_type_id, selected.type_version).ok()) {
                return base::Status::errorf(base::ErrorCode::kNotFound,
                                            "missing render node type: {}", render_type_id);
            }
            RenderPrepareContext prepare;
            prepare.id = transition_id;
            prepare.type_id = render_type_id;
            prepare.type_version = selected.type_version;
            prepare.clip_range = mix_range;
            prepare.active_range = mix_range;
            prepare.output_desc = target_desc;
            prepare.input_descs = {target_desc, target_desc};
            prepare.mapper = mapper;
            prepare.output_spec = spec;
            prepare.params = selected.params;
            prepare.params.set("transition_kind", static_cast<std::int64_t>(selected.kind));
            prepare.params.set("mix_start", static_cast<std::int64_t>(mix_start));
            prepare.params.set("mix_duration", static_cast<std::int64_t>(mix_range.duration));
            prepare.proxy_mode = state.options.proxy_mode;
            prepare.media_root = state.options.media_root;
            auto made = make_render_node(state, transition_id, render_type_id,
                                         selected.type_version, NodeType::Effect, prepare);
            if (!made.ok()) {
                return made.status();
            }
            const base::Status add_status = add_node(state, depth, made.value());
            if (!add_status.ok()) {
                return add_status;
            }
            const ResourceSlot from_root = branches[left_port->second].root;
            const ResourceSlot to_root = branches[right_port->second].root;
            base::Status connect_status =
                state.graph->connect(from_root.node, from_root.port, transition_id, 0);
            if (!connect_status.ok()) {
                return connect_status;
            }
            connect_status = state.graph->connect(to_root.node, to_root.port, transition_id, 1);
            if (!connect_status.ok()) {
                return connect_status;
            }
            const FrameRange left_range = branch_layers[left_port->second];
            const FrameRange before_mix{left_range.start,
                                        std::max<FrameNumber>(0, mix_start - left_range.start)};
            branch_layers[left_port->second] =
                before_mix.duration > 0 ? before_mix : FrameRange{-1, 0};
            TransitionBranch binding{static_cast<int>(left_port->second),
                                     static_cast<int>(right_port->second), mix_range, made.value()};
            transition_branches.push_back(std::move(binding));
        }

        const NodeId composite_id = node_id(scope, track.id, "composite_track", 0);
        auto composite = std::make_shared<CompositeNode>(
            composite_id, target_desc, mapper,
            static_cast<int>(branches.size() + transition_branches.size()));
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
                                 CompositeLayer{branch_layers[port], track.layer, 1.0F});
        }
        for (std::size_t index = 0; index < transition_branches.size(); ++index) {
            const int port = static_cast<int>(branches.size() + index);
            const TransitionBranch& transition = transition_branches[index];
            status = state.graph->connect(transition.node->id(), 0, composite_id, port);
            if (!status.ok()) {
                return status;
            }
            composite->set_layer(port, CompositeLayer{transition.mix_range, track.layer, 1.0F});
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
                    if (!effect.node_group_id.empty()) {
                        if (!state.options.registry) {
                            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                                       "node registry is not configured");
                        }
                        const auto group_id = UUID128::from_string(effect.node_group_id);
                        const NodeGroup* group =
                            group_id.has_value() ? timeline.find_node_group(*group_id) : nullptr;
                        if (group == nullptr) {
                            return base::Status::errorf(base::ErrorCode::kNotFound,
                                                        "node group not found: {}",
                                                        effect.node_group_id);
                        }
                        const NodeGroupCompiler compiler(state.options.registry);
                        RenderPrepareFactory prepare_factory(
                            [&state, &mapper, &spec, &content_range, &effect, &target_desc](
                                NodeId id, const std::string& type_id, std::uint32_t version,
                                const RenderPrepareContext& context)
                                -> base::Result<std::shared_ptr<INode>> {
                                RenderPrepareContext prepare = context;
                                prepare.id = id;
                                prepare.type_id = type_id;
                                prepare.type_version = version;
                                prepare.clip_range = content_range;
                                prepare.active_range = effect.active_range;
                                prepare.output_desc = target_desc;
                                prepare.mapper = mapper;
                                prepare.output_spec = spec;
                                for (const auto& [name, value] : effect.params.constants) {
                                    prepare.params.constants[name] = value;
                                }
                                for (const auto& [name, track] : effect.params.tracks) {
                                    prepare.params.tracks[name] = track;
                                }
                                prepare.proxy_mode = state.options.proxy_mode;
                                prepare.media_root = state.options.media_root;
                                auto made = make_render_node(state, id, type_id, version,
                                                             NodeType::Effect, prepare);
                                if (!made.ok()) {
                                    return made.status();
                                }
                                return std::shared_ptr<INode>(made.value());
                            });
                        auto compiled =
                            compiler.compile_effect(*group, track_root, target_desc, target_desc,
                                                    prepare_factory, *state.graph);
                        if (!compiled.ok()) {
                            return compiled.status();
                        }
                        track_root = compiled.value();
                        continue;
                    }
                    const NodeId effect_id = node_id(scope, child->id, "effect", effect_index);
                    const std::string effect_type_id = effect.effective_type_id();
                    const bool builtin_effect = effect_type_from_id(effect_type_id).has_value() &&
                                                effect_type_id.starts_with("rookie.effect.");
                    std::shared_ptr<INode> effect_node;
                    if (builtin_effect) {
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
                    } else {
                        if (!state.options.registry) {
                            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                                       "node registry is not configured");
                        }
                        if (!state.options.registry->descriptor(effect_type_id, effect.type_version)
                                 .ok()) {
                            return base::Status::errorf(base::ErrorCode::kNotFound,
                                                        "missing render node type: {}",
                                                        effect_type_id);
                        }
                        RenderPrepareContext prepare;
                        prepare.id = effect_id;
                        prepare.type_id = effect_type_id;
                        prepare.type_version = effect.type_version;
                        prepare.clip_range = content_range;
                        prepare.active_range = effect.active_range;
                        prepare.output_desc = target_desc;
                        prepare.input_descs = {target_desc};
                        prepare.mapper = mapper;
                        prepare.output_spec = spec;
                        prepare.params = effect.params;
                        prepare.proxy_mode = state.options.proxy_mode;
                        prepare.media_root = state.options.media_root;
                        auto made =
                            make_render_node(state, effect_id, effect_type_id, effect.type_version,
                                             NodeType::Effect, prepare);
                        if (!made.ok()) {
                            return made.status();
                        }
                        effect_node = made.value();
                        const base::Status status = add_node(state, depth, effect_node);
                        if (!status.ok()) {
                            return status;
                        }
                    }
                    base::Status status = base::Status::success();
                    status = state.graph->connect(track_root.node, track_root.port, effect_id, 0);
                    if (!status.ok()) {
                        return status;
                    }
                    track_root = ResourceSlot{effect_id, 0};
                }
            }
        }
        track_roots.push_back(TrackRoot{track_root, track.layer});
    }

    std::stable_sort(
        track_roots.begin(), track_roots.end(),
        [](const TrackRoot& lhs, const TrackRoot& rhs) { return lhs.layer < rhs.layer; });
    const NodeId final_id = node_id(scope, timeline.id, "composite_final", 0);
    auto final_composite = std::make_shared<CompositeNode>(final_id, target_desc, mapper,
                                                           static_cast<int>(track_roots.size()));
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
    if (!options_.registry) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node registry is not configured");
    }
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
    auto root =
        build_timeline_graph(state, timeline, project_range, spec, root_mapper, root_scope, 0);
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
