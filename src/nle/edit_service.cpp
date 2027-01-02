#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>

#include "algorithm/algorithm_registry.h"
#include "nle/services.h"
#include "nle/session_impl.h"
#include "plugin/builtins.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {
namespace {

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

base::Status not_found(std::string message) {
    return base::Status::error(base::ErrorCode::kNotFound, std::move(message));
}

bool same_settings(const ProjectSettings& lhs, const ProjectSettings& rhs) {
    return lhs.name == rhs.name && lhs.frame_rate == rhs.frame_rate &&
           lhs.resolution == rhs.resolution && lhs.audio_sample_rate == rhs.audio_sample_rate;
}

void emit_project_changed(NleSessionImpl& session, std::string message) {
    Event event;
    event.kind = EventKind::ProjectChanged;
    event.timeline_version = session.edit_session.version();
    event.affected = {session.project_id};
    event.message = std::move(message);
    session.events->emit_event(std::move(event));
}

std::optional<StoredMediaAsset> find_media_asset(const NleSessionImpl& session, MediaId id) {
    const std::lock_guard<std::mutex> lock(session.state_mutex);
    const auto iterator = session.media_library.find(id);
    if (iterator == session.media_library.end()) {
        return std::nullopt;
    }
    return iterator->second;
}

bool param_matches(const ParamDescriptor& descriptor, const ParamValue& value) {
    switch (descriptor.type) {
        case ParamValueType::Int:
            return std::holds_alternative<std::int64_t>(value);
        case ParamValueType::Float:
            return std::holds_alternative<float>(value);
        case ParamValueType::Bool:
            return std::holds_alternative<bool>(value);
        case ParamValueType::String:
            return std::holds_alternative<std::string>(value);
    }
    return false;
}

base::Status validate_param_value(const ParamDescriptor& descriptor, const ParamValue& value) {
    if (!param_matches(descriptor, value)) {
        return invalid("parameter type mismatch: " + descriptor.id);
    }
    double number = 0.0;
    bool has_number = false;
    if (const auto* float_value = std::get_if<float>(&value); float_value != nullptr) {
        number = static_cast<double>(*float_value);
        has_number = true;
    } else if (const auto* int_value = std::get_if<std::int64_t>(&value); int_value != nullptr) {
        number = static_cast<double>(*int_value);
        has_number = true;
    }
    if (has_number) {
        if (descriptor.min.has_value() && number < *descriptor.min) {
            return invalid("parameter value is below minimum: " + descriptor.id);
        }
        if (descriptor.max.has_value() && number > *descriptor.max) {
            return invalid("parameter value is above maximum: " + descriptor.id);
        }
    }
    return base::Status::success();
}

base::Result<ParamDescriptor> find_param(const std::vector<ParamDescriptor>& params,
                                         const std::string& name) {
    const auto iterator =
        std::find_if(params.begin(), params.end(),
                     [&name](const ParamDescriptor& param) { return param.id == name; });
    if (iterator == params.end()) {
        return not_found("parameter is not registered: " + name);
    }
    return *iterator;
}

template <typename Descriptor>
base::Status apply_effect_params(const Descriptor& descriptor, ParamSet& params,
                                 const std::map<std::string, ParamValue>& values) {
    for (const auto& [name, value] : values) {
        auto param = find_param(descriptor.params, name);
        if (!param.ok()) {
            return param.status();
        }
        const base::Status valid = validate_param_value(param.value(), value);
        if (!valid.ok()) {
            return valid;
        }
        params.set(name, value);
    }
    return base::Status::success();
}

bool is_effect_track_kind(TrackKind kind) {
    return kind == TrackKind::Effect || kind == TrackKind::Algorithm;
}

bool track_effect_type_allowed(TrackKind kind, EffectType type) {
    if (kind == TrackKind::Effect) {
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
    }
    if (kind == TrackKind::Algorithm) {
        return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
    }
    return false;
}

void collect_descendant_tracks_postorder(const Timeline& timeline, const TrackId& id,
                                         std::vector<TrackId>& out) {
    const std::vector<const Track*> children = timeline.track_children(id);
    for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator) {
        collect_descendant_tracks_postorder(timeline, (*iterator)->id, out);
        out.push_back((*iterator)->id);
    }
}

void collect_descendant_track_ids(const Timeline& timeline, const TrackId& id,
                                  std::vector<TrackId>& out) {
    for (const Track* child : timeline.track_children(id)) {
        out.push_back(child->id);
        collect_descendant_track_ids(timeline, child->id, out);
    }
}

void append_track_subtree_affected(const Timeline& timeline, const TrackId& id,
                                   std::vector<UUID128>& affected) {
    affected.push_back(id);
    collect_descendant_track_ids(timeline, id, affected);
}

const Track* find_linked_audio_track(const Timeline& timeline, const TrackId& video_track_id) {
    for (const Track& candidate : timeline.tracks) {
        if (candidate.kind == TrackKind::Audio && candidate.parent_id.has_value() &&
            *candidate.parent_id == video_track_id &&
            candidate.link_state == TrackLinkState::Linked) {
            return &candidate;
        }
    }
    return nullptr;
}

bool same_clip_media(const Clip& lhs, const Clip& rhs) {
    const MediaRef* left_media = lhs.media_source();
    const MediaRef* right_media = rhs.media_source();
    if (left_media != nullptr && right_media != nullptr) {
        return *left_media == *right_media;
    }
    if (left_media == nullptr && right_media == nullptr) {
        const NestedTimeline* left_nested = lhs.nested_source();
        const NestedTimeline* right_nested = rhs.nested_source();
        return left_nested != nullptr && right_nested != nullptr && *left_nested == *right_nested;
    }
    return false;
}

struct LinkedAudioMatch {
    const Clip* clip{nullptr};
    const Track* track{nullptr};
};

LinkedAudioMatch find_matching_linked_audio_clip(const Timeline& timeline, const Track& video_track,
                                                 const Clip& video_clip) {
    if (video_track.kind != TrackKind::Video) {
        return {};
    }
    LinkedAudioMatch exact_media{};
    LinkedAudioMatch exact_range{};
    LinkedAudioMatch fallback{};
    for (const Track& candidate_track : timeline.tracks) {
        if (candidate_track.kind != TrackKind::Audio || !candidate_track.parent_id.has_value() ||
            *candidate_track.parent_id != video_track.id ||
            candidate_track.link_state != TrackLinkState::Linked) {
            continue;
        }
        for (const Clip& candidate : candidate_track.clips) {
            const bool media_same = same_clip_media(candidate, video_clip);
            const bool range_same = candidate.timeline_range == video_clip.timeline_range;
            if (range_same && media_same && exact_media.clip == nullptr) {
                exact_media = LinkedAudioMatch{&candidate, &candidate_track};
            } else if (range_same && exact_range.clip == nullptr) {
                exact_range = LinkedAudioMatch{&candidate, &candidate_track};
            } else if (fallback.clip == nullptr && media_same &&
                       candidate.source_range == video_clip.source_range &&
                       candidate.timeline_range.start == video_clip.timeline_range.start) {
                fallback = LinkedAudioMatch{&candidate, &candidate_track};
            }
        }
    }
    if (exact_media.clip != nullptr) {
        return exact_media;
    }
    if (exact_range.clip != nullptr) {
        return exact_range;
    }
    return fallback;
}

Clip copy_clip_with_new_ids(const Clip& source, FrameNumber new_start, bool copy_effects,
                            bool copy_transitions) {
    Clip copied = source;
    copied.id = generate_uuid_v7();
    const FrameNumber delta = new_start - source.timeline_range.start;
    copied.timeline_range.start = new_start;
    if (!copy_effects) {
        copied.effects.clear();
    } else {
        for (Effect& effect : copied.effects) {
            effect.id = generate_uuid_v7();
            if (!effect.active_range.empty()) {
                effect.active_range.start += delta;
            }
            for (auto& entry : effect.params.tracks) {
                for (Keyframe& key : entry.second.keys) {
                    key.time += delta;
                }
            }
        }
    }
    if (!copy_transitions) {
        copied.transitions.clear();
    } else {
        for (Transition& transition : copied.transitions) {
            transition.id = generate_uuid_v7();
        }
    }
    return copied;
}

void append_clip_detail_ids(const Clip& clip, std::vector<UUID128>& out) {
    for (const Effect& effect : clip.effects) {
        out.push_back(effect.id);
    }
    for (const Transition& transition : clip.transitions) {
        out.push_back(transition.id);
    }
}

base::Status validate_split_clip(const Timeline& timeline, const Clip& clip, FrameNumber frame) {
    if (!clip.timeline_range.contains(frame) || frame == clip.timeline_range.start) {
        return invalid("split frame must be strictly inside clip");
    }
    if (!clip.media_source() || clip.speed.num == 0) {
        return invalid("clip cannot be split");
    }
    const FrameNumber source_split = map_clip_frame(clip, timeline.project_frame_rate, frame);
    if (source_split <= clip.source_range.start || source_split >= clip.source_range.end()) {
        return invalid("split source boundary is outside clip source range");
    }
    return base::Status::success();
}

std::string type_code(EffectType type) {
    switch (type) {
        case EffectType::Blur:
            return "blur";
        case EffectType::Brightness:
            return "brightness";
        case EffectType::Contrast:
            return "contrast";
        case EffectType::Saturation:
            return "saturation";
        case EffectType::Invert:
            return "invert";
        case EffectType::ColorConvert:
            return "color_convert";
        case EffectType::Scale:
            return "scale";
        case EffectType::ModelSegmentation:
            return "model_segmentation";
        case EffectType::ModelGeneric:
            return "model_generic";
        case EffectType::Custom:
            return "custom";
        case EffectType::Sticker:
            return "sticker";
        case EffectType::Rotate:
            return "rotate";
        case EffectType::Grayscale:
            return "grayscale";
        case EffectType::Starlight:
            return "starlight";
    }
    return "custom";
}

NodeSocketDescriptor socket_desc(std::string name, SocketType type, bool is_field = false) {
    NodeSocketDescriptor socket;
    socket.name = std::move(name);
    socket.type = type;
    socket.is_field = is_field;
    return socket;
}

ParamDescriptor float_param(std::string id, std::string label, float default_value) {
    ParamDescriptor param;
    param.id = std::move(id);
    param.label = std::move(label);
    param.type = ParamValueType::Float;
    param.default_value = default_value;
    param.animatable = true;
    return param;
}

ParamDescriptor int_param(std::string id, std::string label, std::int64_t default_value) {
    ParamDescriptor param;
    param.id = std::move(id);
    param.label = std::move(label);
    param.type = ParamValueType::Int;
    param.default_value = default_value;
    return param;
}

ParamDescriptor string_param(std::string id, std::string label, std::string default_value) {
    ParamDescriptor param;
    param.id = std::move(id);
    param.label = std::move(label);
    param.type = ParamValueType::String;
    param.default_value = std::move(default_value);
    return param;
}

std::vector<NodeCatalogEntry> build_node_catalog() {
    std::vector<NodeCatalogEntry> catalog;
    auto add = [&catalog](std::string type, std::string label, std::string category) -> auto& {
        NodeCatalogEntry entry;
        entry.type = std::move(type);
        entry.label = std::move(label);
        entry.category = std::move(category);
        catalog.push_back(std::move(entry));
        return catalog.back();
    };
    {
        auto& entry = add("group_input", "Group Input", "基础");
        entry.outputs.push_back(socket_desc("Media", SocketType::Media));
    }
    {
        auto& entry = add("group_output", "Group Output", "基础");
        entry.inputs.push_back(socket_desc("Media", SocketType::Media));
    }
    {
        auto& entry = add("effect", "Effect", "基础");
        entry.inputs.push_back(socket_desc("Media", SocketType::Media));
        entry.outputs.push_back(socket_desc("Media", SocketType::Media));
        entry.params.push_back(float_param("amount", "Amount", 0.5F));
    }
    {
        auto& entry = add("transform", "Transform", "基础");
        entry.inputs.push_back(socket_desc("Media", SocketType::Media));
        entry.outputs.push_back(socket_desc("Media", SocketType::Media));
        entry.params.push_back(float_param("position_x", "Position X", 0.0F));
        entry.params.push_back(float_param("position_y", "Position Y", 0.0F));
        entry.params.push_back(float_param("scale", "Scale", 1.0F));
        entry.params.push_back(float_param("rotate", "Rotate", 0.0F));
    }
    {
        auto& entry = add("reroute", "Reroute", "基础");
        entry.inputs.push_back(socket_desc("In", SocketType::Media));
        entry.outputs.push_back(socket_desc("Out", SocketType::Media));
        entry.is_reroute = true;
    }
    {
        auto& entry = add("frame", "Frame", "基础");
        entry.inputs.push_back(socket_desc("In", SocketType::Media));
        entry.outputs.push_back(socket_desc("Out", SocketType::Media));
        entry.is_frame = true;
    }
    {
        auto& entry = add("switch", "Switch", "基础");
        entry.inputs.push_back(socket_desc("Input A", SocketType::Media));
        entry.inputs.push_back(socket_desc("Input B", SocketType::Media));
        entry.inputs.push_back(socket_desc("Condition", SocketType::Bool));
        entry.outputs.push_back(socket_desc("Out", SocketType::Media));
        entry.params.push_back(int_param("index", "Index", 0));
        entry.is_switch = true;
    }
    {
        auto& entry = add("compare", "Compare", "基础");
        entry.inputs.push_back(socket_desc("A", SocketType::Media));
        entry.inputs.push_back(socket_desc("B", SocketType::Media));
        entry.outputs.push_back(socket_desc("Result", SocketType::Mask));
        entry.is_compare = true;
    }
    {
        auto& entry = add("boolean", "Boolean", "基础");
        entry.inputs.push_back(socket_desc("A", SocketType::Bool));
        entry.inputs.push_back(socket_desc("B", SocketType::Bool));
        entry.outputs.push_back(socket_desc("Out", SocketType::Bool));
        entry.params.push_back(string_param("op", "Operator", "and"));
        entry.is_boolean = true;
    }
    struct FieldEntry {
        const char* type;
        const char* label;
        FieldDomain domain;
        std::vector<ParamDescriptor> params;
    };
    const std::vector<FieldEntry> fields = {
        {"field.math", "Math", FieldDomain::Frame, {string_param("op", "Operator", "add")}},
        {"field.map_range",
         "Map Range",
         FieldDomain::Pixel,
         {float_param("in_min", "In Min", 0.0F), float_param("in_max", "In Max", 1.0F),
          float_param("out_min", "Out Min", 0.0F), float_param("out_max", "Out Max", 1.0F)}},
        {"field.clamp",
         "Clamp",
         FieldDomain::Pixel,
         {float_param("min", "Min", 0.0F), float_param("max", "Max", 1.0F)}},
        {"field.mix", "Mix", FieldDomain::Pixel, {float_param("factor", "Factor", 0.5F)}},
        {"field.noise",
         "Noise",
         FieldDomain::Pixel,
         {float_param("scale", "Scale", 1.0F), int_param("seed", "Seed", 0)}},
        {"field.attribute",
         "Attribute",
         FieldDomain::Clip,
         {string_param("name", "Attribute", "name")}},
        {"field.constant", "Constant", FieldDomain::Frame, {float_param("value", "Value", 0.0F)}},
    };
    for (const FieldEntry& field : fields) {
        auto& entry = add(field.type, field.label, "Field");
        entry.inputs.push_back(socket_desc("Input", SocketType::Float));
        entry.outputs.push_back(socket_desc("Field", SocketType::Field, true));
        entry.params = field.params;
    }
    return catalog;
}

const NodeCatalogEntry* find_catalog_entry(const std::vector<NodeCatalogEntry>& catalog,
                                           const std::string& type) {
    for (const NodeCatalogEntry& entry : catalog) {
        if (entry.type == type) {
            return &entry;
        }
    }
    return nullptr;
}

ParamValue default_param_value(const ParamDescriptor& descriptor) {
    if (descriptor.type == ParamValueType::Int) {
        const auto* value = std::get_if<std::int64_t>(&descriptor.default_value);
        return value != nullptr ? *value : std::int64_t{0};
    }
    if (descriptor.type == ParamValueType::Bool) {
        const auto* value = std::get_if<bool>(&descriptor.default_value);
        return value != nullptr ? *value : false;
    }
    if (descriptor.type == ParamValueType::String) {
        const auto* value = std::get_if<std::string>(&descriptor.default_value);
        return value != nullptr ? *value : std::string{};
    }
    const auto* value = std::get_if<float>(&descriptor.default_value);
    return value != nullptr ? *value : 0.0F;
}

GraphNode make_descriptor_node(const NodeDescriptor& descriptor, const NodeId& id) {
    GraphNode node;
    node.id = id;
    node.type = descriptor.type_id;
    node.name = descriptor.display_name.empty() ? descriptor.type_id : descriptor.display_name;
    node.is_frame = descriptor.type_id == "frame";
    node.is_reroute = descriptor.type_id == "reroute";
    node.is_switch = descriptor.type_id == "switch";
    node.is_compare = descriptor.type_id == "compare";
    node.is_boolean = descriptor.type_id == "boolean";
    for (const NodeSocketDescriptor& socket : descriptor.inputs) {
        node.inputs.push_back(GraphSocket{socket.name, socket.type, socket.is_field});
    }
    for (const NodeSocketDescriptor& socket : descriptor.outputs) {
        node.outputs.push_back(GraphSocket{socket.name, socket.type, socket.is_field});
    }
    for (const ParamDescriptor& descriptor_param : descriptor.params) {
        GraphParam param;
        param.id = descriptor_param.id;
        param.label = descriptor_param.label;
        param.mode = "constant";
        param.value = default_param_value(descriptor_param);
        param.accepts_field = descriptor_param.type == ParamValueType::Float;
        if (param.accepts_field) {
            param.domain = FieldDomain::Pixel;
        }
        node.params.push_back(std::move(param));
    }
    return node;
}

GraphNode make_catalog_node(const NodeCatalogEntry& entry, const NodeId& id) {
    GraphNode node;
    node.id = id;
    node.type = entry.type;
    node.name = entry.label;
    node.is_frame = entry.is_frame;
    node.is_reroute = entry.is_reroute;
    node.is_switch = entry.is_switch;
    node.is_compare = entry.is_compare;
    node.is_boolean = entry.is_boolean;
    for (const NodeSocketDescriptor& socket : entry.inputs) {
        node.inputs.push_back(GraphSocket{socket.name, socket.type, socket.is_field});
    }
    for (const NodeSocketDescriptor& socket : entry.outputs) {
        node.outputs.push_back(GraphSocket{socket.name, socket.type, socket.is_field});
    }
    for (const ParamDescriptor& descriptor : entry.params) {
        GraphParam param;
        param.id = descriptor.id;
        param.label = descriptor.label;
        param.mode = "constant";
        param.value = default_param_value(descriptor);
        param.accepts_field = descriptor.type == ParamValueType::Float;
        if (param.accepts_field) {
            param.domain = FieldDomain::Pixel;
        }
        node.params.push_back(std::move(param));
    }
    return node;
}

NodeGroup make_node_group_for_effect(const Effect& effect, const std::string& display_name) {
    NodeGroup group;
    group.id = generate_uuid_v7();
    group.name = display_name;
    group.asset_id = type_code(effect.type);
    const auto catalog = build_node_catalog();
    const auto append_node = [&catalog, &group](const std::string& type) -> std::string {
        const NodeCatalogEntry* entry = find_catalog_entry(catalog, type);
        if (entry == nullptr) {
            return {};
        }
        GraphNode node = make_catalog_node(*entry, generate_uuid_v7());
        const std::string id = node.id.to_string();
        group.nodes.push_back(std::move(node));
        return id;
    };
    const std::string input_id = append_node("group_input");
    const std::string effect_node_id = append_node("effect");
    const std::string output_id = append_node("group_output");
    for (GraphNode& node : group.nodes) {
        if (node.id.to_string() == input_id) {
            node.outputs = {GraphSocket{"Out", SocketType::Media, false}};
        } else if (node.id.to_string() == output_id) {
            node.inputs = {GraphSocket{"In", SocketType::Media, false}};
        }
    }
    if (auto descriptor = effect_descriptor(effect.type); descriptor.ok()) {
        for (GraphNode& node : group.nodes) {
            if (node.id.to_string() != effect_node_id) {
                continue;
            }
            node.name = display_name;
            node.params.clear();
            for (const ParamDescriptor& param : descriptor.value().params) {
                GraphParam graph_param;
                graph_param.id = param.id;
                graph_param.label = param.label;
                graph_param.mode = "constant";
                graph_param.value = default_param_value(param);
                graph_param.accepts_field = param.type == ParamValueType::Float;
                if (graph_param.accepts_field) {
                    graph_param.domain = FieldDomain::Pixel;
                }
                const auto iterator = effect.params.constants.find(param.id);
                if (iterator != effect.params.constants.end()) {
                    graph_param.value = iterator->second;
                }
                node.params.push_back(std::move(graph_param));
            }
        }
    }
    const auto find_id = [&group](const std::string& text) {
        for (const GraphNode& node : group.nodes) {
            if (node.id.to_string() == text) {
                return node.id;
            }
        }
        return NodeId{};
    };
    if (!find_id(input_id).is_nil() && !find_id(effect_node_id).is_nil()) {
        group.links.push_back(
            GraphLink{find_id(input_id), 0, find_id(effect_node_id), 0, SocketType::Media});
    }
    if (!find_id(effect_node_id).is_nil() && !find_id(output_id).is_nil()) {
        group.links.push_back(
            GraphLink{find_id(effect_node_id), 0, find_id(output_id), 0, SocketType::Media});
    }
    return group;
}

NodeGroup make_node_group_for_descriptor(const NodeDescriptor& descriptor, const ParamSet& params,
                                         const std::string& display_name) {
    NodeGroup group;
    group.id = generate_uuid_v7();
    group.name = display_name;
    group.asset_id = descriptor.type_id;
    const auto catalog = build_node_catalog();
    const auto append_node = [&catalog, &group](const std::string& type) -> std::string {
        const NodeCatalogEntry* entry = find_catalog_entry(catalog, type);
        if (entry == nullptr) {
            return {};
        }
        GraphNode node = make_catalog_node(*entry, generate_uuid_v7());
        const std::string id = node.id.to_string();
        group.nodes.push_back(std::move(node));
        return id;
    };
    const std::string input_id = append_node("group_input");
    const std::string effect_node_id = append_node("effect");
    const std::string output_id = append_node("group_output");
    for (GraphNode& node : group.nodes) {
        if (node.id.to_string() == input_id) {
            node.outputs = {GraphSocket{"Out", SocketType::Media, false}};
        } else if (node.id.to_string() == output_id) {
            node.inputs = {GraphSocket{"In", SocketType::Media, false}};
        }
    }
    for (GraphNode& node : group.nodes) {
        if (node.id.to_string() != effect_node_id) {
            continue;
        }
        node.name = display_name;
        std::vector<GraphParam> params_spec;
        for (const ParamDescriptor& param : descriptor.params) {
            GraphParam graph_param;
            graph_param.id = param.id;
            graph_param.label = param.label;
            graph_param.mode = "constant";
            graph_param.value = default_param_value(param);
            graph_param.accepts_field = param.type == ParamValueType::Float;
            if (graph_param.accepts_field) {
                graph_param.domain = FieldDomain::Pixel;
            }
            params_spec.push_back(std::move(graph_param));
        }
        node.params = std::move(params_spec);
        for (GraphParam& param : node.params) {
            const auto iterator = params.constants.find(param.id);
            if (iterator != params.constants.end()) {
                param.value = iterator->second;
            }
        }
    }
    const auto find_group_node_id = [&group](const std::string& text) {
        for (const GraphNode& node : group.nodes) {
            if (node.id.to_string() == text) {
                return node.id;
            }
        }
        return NodeId{};
    };
    if (!find_group_node_id(input_id).is_nil() && !find_group_node_id(effect_node_id).is_nil()) {
        group.links.push_back(GraphLink{find_group_node_id(input_id), 0,
                                        find_group_node_id(effect_node_id), 0, SocketType::Media});
    }
    if (!find_group_node_id(effect_node_id).is_nil() && !find_group_node_id(output_id).is_nil()) {
        group.links.push_back(GraphLink{find_group_node_id(effect_node_id), 0,
                                        find_group_node_id(output_id), 0, SocketType::Media});
    }
    return group;
}

base::Result<NodeDescriptor> resolve_node_descriptor(const NleSessionImpl& session,
                                                     const std::string& type_id,
                                                     std::uint32_t version) {
    if (session.node_registry == nullptr) {
        return base::Status::error(base::ErrorCode::kNotFound, "node registry is not available");
    }
    return session.node_registry->descriptor(type_id, version == 0
                                                          ? std::optional<std::uint32_t>{}
                                                          : std::optional<std::uint32_t>{version});
}

base::Status populate_node_params(const NodeDescriptor& descriptor, ParamSet& params,
                                  const std::map<std::string, ParamValue>& overrides) {
    for (const ParamDescriptor& param : descriptor.params) {
        params.set(param.id, param.default_value);
    }
    for (const auto& [name, value] : overrides) {
        auto param = find_param(descriptor.params, name);
        if (!param.ok()) {
            return param.status();
        }
        const base::Status valid = validate_param_value(param.value(), value);
        if (!valid.ok()) {
            return valid;
        }
        params.set(name, value);
    }
    return base::Status::success();
}

GraphNode* find_graph_node(NodeGroup& group, const NodeId& id) {
    for (GraphNode& node : group.nodes) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

GraphParam* find_graph_param(GraphNode& node, const std::string& name) {
    for (GraphParam& param : node.params) {
        if (param.id == name) {
            return &param;
        }
    }
    return nullptr;
}

std::vector<Folder> folders_without_tracks(const std::vector<Folder>& folders,
                                           const std::vector<TrackId>& removed) {
    std::vector<Folder> result = folders;
    for (Folder& folder : result) {
        folder.tracks.erase(std::remove_if(folder.tracks.begin(), folder.tracks.end(),
                                           [&removed](const TrackId& id) {
                                               return std::find(removed.begin(), removed.end(),
                                                                id) != removed.end();
                                           }),
                            folder.tracks.end());
    }
    return result;
}

base::Status translate_impl(const NleSessionImpl& session, const Timeline& timeline,
                            const EditCommand& command, std::vector<PrimitiveEditCommand>& out,
                            std::vector<UUID128>& affected) {
    return std::visit(
        [&](const auto& item) -> base::Status {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, AddTrackCommand>) {
                Track track;
                track.id = generate_uuid_v7();
                track.kind = item.kind;
                track.layer = item.layer;
                track.name = item.name;
                if (item.kind == TrackKind::Effect || item.kind == TrackKind::Algorithm) {
                    if (!item.parent.has_value()) {
                        return invalid("effect track requires a video parent");
                    }
                    const Track* parent = timeline.find_track(*item.parent);
                    if (parent == nullptr) {
                        return not_found("parent track not found");
                    }
                    if (parent->kind != TrackKind::Video) {
                        return invalid("effect track parent must be a video track");
                    }
                    if (!item.effect_type.has_value()) {
                        return invalid("effect track requires an effect type");
                    }
                    if (!track_effect_type_allowed(item.kind, *item.effect_type)) {
                        return invalid("effect type is not allowed for track kind");
                    }
                    auto effect = make_default_effect(*item.effect_type, generate_uuid_v7(),
                                                      item.active_range);
                    if (!effect.ok()) {
                        return effect.status();
                    }
                    auto descriptor = effect_descriptor(*item.effect_type);
                    if (!descriptor.ok()) {
                        return descriptor.status();
                    }
                    const base::Status status =
                        apply_effect_params(descriptor.value(), effect.value().params, item.params);
                    if (!status.ok()) {
                        return status;
                    }
                    track.parent_id = *item.parent;
                    track.effects.push_back(effect.value());
                    const EffectId effect_id = effect.value().id;
                    out.push_back(make_add_track(std::move(track)));
                    affected.push_back(out.back().target);
                    affected.push_back(effect_id);
                    return base::Status::success();
                }
                if (item.effect_type.has_value()) {
                    return invalid("effect type requires an effect or algorithm track");
                }
                if (!item.params.empty() || item.active_range != FrameRange{}) {
                    return invalid("effect params require an effect or algorithm track");
                }
                if (item.parent.has_value()) {
                    const Track* parent = timeline.find_track(*item.parent);
                    if (parent == nullptr) {
                        return not_found("parent track not found");
                    }
                    if (item.kind != TrackKind::Audio || parent->kind != TrackKind::Video) {
                        return invalid("track cannot have the requested parent");
                    }
                    track.parent_id = *item.parent;
                    track.link_state = TrackLinkState::Linked;
                    track.linked_track_id = *item.parent;
                }
                const TrackId new_track_id = track.id;
                out.push_back(make_add_track(std::move(track)));
                affected.push_back(new_track_id);
                if (item.folder.has_value() && !item.folder->is_nil()) {
                    if (timeline.find_folder(*item.folder) == nullptr) {
                        return not_found("folder not found");
                    }
                    std::vector<Folder> folders = timeline.folders;
                    for (Folder& folder : folders) {
                        if (folder.id == *item.folder) {
                            folder.tracks.push_back(new_track_id);
                        }
                    }
                    out.push_back(make_replace_folders(std::move(folders)));
                    affected.push_back(*item.folder);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackCommand>) {
                if (timeline.find_track(item.track) == nullptr) {
                    return not_found("track not found");
                }
                std::vector<TrackId> descendants;
                collect_descendant_tracks_postorder(timeline, item.track, descendants);
                std::vector<TrackId> removed_ids = descendants;
                removed_ids.push_back(item.track);
                for (const TrackId& id : descendants) {
                    out.push_back(make_remove_track(id));
                    affected.push_back(id);
                }
                for (const Track& track : timeline.tracks) {
                    if (std::find(removed_ids.begin(), removed_ids.end(), track.id) !=
                        removed_ids.end()) {
                        continue;
                    }
                    if (!track.linked_track_id.has_value()) {
                        continue;
                    }
                    if (std::find(removed_ids.begin(), removed_ids.end(), *track.linked_track_id) ==
                        removed_ids.end()) {
                        continue;
                    }
                    out.push_back(make_set_track_parent(track.id, track.parent_id,
                                                        TrackLinkState::None, std::nullopt));
                    affected.push_back(track.id);
                }
                out.push_back(make_remove_track(item.track));
                affected.push_back(item.track);
                if (!timeline.folders.empty()) {
                    std::vector<Folder> folders =
                        folders_without_tracks(timeline.folders, removed_ids);
                    if (folders != timeline.folders) {
                        out.push_back(make_replace_folders(std::move(folders)));
                    }
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveTrackCommand>) {
                const Track* moving = timeline.find_track(item.track);
                if (moving == nullptr) {
                    return not_found("track not found");
                }
                std::vector<const Track*> siblings;
                for (const Track& track : timeline.tracks) {
                    if (track.parent_id == moving->parent_id) {
                        siblings.push_back(&track);
                    }
                }
                std::stable_sort(
                    siblings.begin(), siblings.end(),
                    [](const Track* lhs, const Track* rhs) { return lhs->layer > rhs->layer; });
                const int count = static_cast<int>(siblings.size());
                if (item.index < 0 || item.index >= count) {
                    return invalid("track index is out of range");
                }
                const auto position =
                    std::find_if(siblings.begin(), siblings.end(),
                                 [&item](const Track* track) { return track->id == item.track; });
                if (position == siblings.end()) {
                    return not_found("track not found");
                }
                siblings.erase(position);
                siblings.insert(siblings.begin() + item.index, moving);
                append_track_subtree_affected(timeline, item.track, affected);
                for (int index = 0; index < count; ++index) {
                    const int layer = count - 1 - index;
                    const Track* sibling = siblings[static_cast<std::size_t>(index)];
                    if (sibling->layer != layer) {
                        out.push_back(make_set_track_layer(sibling->id, layer));
                        if (sibling->id != item.track) {
                            affected.push_back(sibling->id);
                        }
                    }
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEnabledCommand>) {
                out.push_back(make_set_track_enabled(item.track, item.enabled));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackLockedCommand>) {
                out.push_back(make_set_track_locked(item.track, item.locked));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackMutedCommand>) {
                out.push_back(make_set_track_muted(item.track, item.muted));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackSoloCommand>) {
                out.push_back(make_set_track_solo(item.track, item.solo));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RenameTrackCommand>) {
                out.push_back(make_set_track_name(item.track, item.name));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, DetachAudioTrackCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (track->kind != TrackKind::Audio) {
                    return invalid("detach requires an audio track");
                }
                if (!track->parent_id.has_value() || track->link_state != TrackLinkState::Linked) {
                    return invalid("audio track is not linked to a video track");
                }
                const Track* parent = timeline.find_track(*track->parent_id);
                if (parent == nullptr || parent->kind != TrackKind::Video) {
                    return invalid("linked audio parent must be a video track");
                }
                out.push_back(make_set_track_parent(item.track, std::nullopt,
                                                    TrackLinkState::Detached,
                                                    std::optional<UUID128>{*track->parent_id}));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AttachAudioTrackCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (track->kind != TrackKind::Audio) {
                    return invalid("attach requires an audio track");
                }
                const Track* video = timeline.find_track(item.video_track);
                if (video == nullptr) {
                    return not_found("video track not found");
                }
                if (video->kind != TrackKind::Video) {
                    return invalid("attach target must be a video track");
                }
                out.push_back(make_set_track_parent(item.track, item.video_track,
                                                    TrackLinkState::Linked,
                                                    std::optional<UUID128>{item.video_track}));
                append_track_subtree_affected(timeline, item.track, affected);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, InsertClipCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!item.timeline_range.valid() || item.timeline_range.empty()) {
                    return invalid("clip timeline range is invalid or empty");
                }
                Clip clip;
                clip.id = generate_uuid_v7();
                std::string fallback_name = "Clip";
                bool has_audio = false;
                if (item.nested_timeline.has_value()) {
                    clip.source = NestedTimeline{*item.nested_timeline};
                    clip.source_type_id = "rookie.clip.nested_timeline";
                    clip.source_frame_rate = timeline.project_frame_rate;
                } else {
                    if (item.media.is_nil()) {
                        return invalid("clip media id is nil");
                    }
                    const auto asset = find_media_asset(session, item.media);
                    if (!asset.has_value()) {
                        return not_found("media asset not found");
                    }
                    MediaRef media = asset->media;
                    media.media_id = asset->id;
                    clip.source = media;
                    clip.source_frame_rate = asset->frame_rate.valid() && asset->frame_rate.num > 0
                                                 ? asset->frame_rate
                                                 : timeline.project_frame_rate;
                    if (!asset->display_name.empty()) {
                        fallback_name = asset->display_name;
                    }
                    has_audio = asset->sample_rate > 0;
                }
                if (item.name.empty()) {
                    clip.name = fallback_name;
                } else {
                    clip.name = item.name;
                }
                clip.timeline_range = item.timeline_range;
                clip.source_range = item.source_range;
                if (clip.source_range.empty()) {
                    clip.source_range = FrameRange{0, item.timeline_range.duration};
                }
                if (!item.speed.valid() || item.speed.num == 0) {
                    return invalid("clip speed is invalid");
                }
                clip.speed = item.speed;
                const bool create_linked_audio = item.link_audio &&
                                                 track->kind == TrackKind::Video && has_audio &&
                                                 !item.nested_timeline.has_value();
                Clip audio_clip;
                if (create_linked_audio) {
                    audio_clip.id = generate_uuid_v7();
                    audio_clip.name = clip.name;
                    audio_clip.source = clip.source;
                    audio_clip.source_frame_rate = clip.source_frame_rate;
                    audio_clip.source_range = clip.source_range;
                    audio_clip.timeline_range = clip.timeline_range;
                    audio_clip.speed = clip.speed;
                }
                out.push_back(make_add_clip(item.track, std::move(clip)));
                affected.push_back(out.back().target);
                if (create_linked_audio) {
                    const Track* existing_audio = nullptr;
                    for (const Track& candidate : timeline.tracks) {
                        if (candidate.kind == TrackKind::Audio && candidate.parent_id.has_value() &&
                            *candidate.parent_id == item.track &&
                            candidate.link_state == TrackLinkState::Linked) {
                            existing_audio = &candidate;
                            break;
                        }
                    }
                    TrackId audio_track_id{};
                    if (existing_audio != nullptr) {
                        audio_track_id = existing_audio->id;
                    } else {
                        Track audio;
                        audio.id = generate_uuid_v7();
                        audio.kind = TrackKind::Audio;
                        audio.layer = 0;
                        audio.parent_id = item.track;
                        audio.link_state = TrackLinkState::Linked;
                        audio.linked_track_id = item.track;
                        out.push_back(make_add_track(std::move(audio)));
                        audio_track_id = out.back().target;
                        affected.push_back(audio_track_id);
                    }
                    const ClipId audio_clip_id = audio_clip.id;
                    out.push_back(make_add_clip(audio_track_id, std::move(audio_clip)));
                    affected.push_back(audio_clip_id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                const FrameNumber removed_duration = clip->timeline_range.duration;
                const FrameNumber removed_end = clip->timeline_range.end();
                std::vector<std::pair<ClipId, FrameNumber>> later;
                if (item.ripple) {
                    for (const Clip& candidate : track->clips) {
                        if (candidate.id != item.clip &&
                            candidate.timeline_range.start >= removed_end) {
                            later.emplace_back(candidate.id,
                                               candidate.timeline_range.start - removed_duration);
                        }
                    }
                }
                out.push_back(make_remove_clip(item.clip));
                affected.push_back(item.clip);
                for (const auto& [id, start] : later) {
                    out.push_back(make_move_clip(id, start));
                    affected.push_back(id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                if (item.start < 0) {
                    return invalid("move target frame is negative");
                }
                const FrameNumber delta = item.start - clip->timeline_range.start;
                LinkedAudioMatch audio_match{};
                if (track->kind == TrackKind::Video) {
                    audio_match = find_matching_linked_audio_clip(timeline, *track, *clip);
                }
                if (audio_match.clip != nullptr) {
                    const FrameNumber audio_start = audio_match.clip->timeline_range.start + delta;
                    if (audio_start < 0) {
                        return invalid("move target frame is negative");
                    }
                    out.push_back(make_move_clip(item.clip, item.start));
                    out.push_back(make_move_clip(audio_match.clip->id, audio_start));
                    affected.push_back(item.clip);
                    affected.push_back(audio_match.clip->id);
                    return base::Status::success();
                }
                out.push_back(make_move_clip(item.clip, item.start));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, TrimClipCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                out.push_back(make_trim_clip(item.clip, item.timeline_range, item.source_range));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SplitClipCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                const Track* track = timeline.find_track_of_clip(item.clip);
                if (clip == nullptr || track == nullptr) {
                    return not_found("clip not found");
                }
                LinkedAudioMatch audio_match{};
                ClipId audio_right_id{};
                bool split_audio = false;
                if (track->kind == TrackKind::Video) {
                    audio_match = find_matching_linked_audio_clip(timeline, *track, *clip);
                    if (audio_match.clip != nullptr &&
                        audio_match.clip->timeline_range.contains(item.frame) &&
                        item.frame != audio_match.clip->timeline_range.start) {
                        const base::Status valid =
                            validate_split_clip(timeline, *audio_match.clip, item.frame);
                        if (!valid.ok()) {
                            return valid;
                        }
                        audio_right_id = generate_uuid_v7();
                        split_audio = true;
                    }
                }
                const ClipId right_id = generate_uuid_v7();
                out.push_back(make_split_clip_with_id(item.clip, item.frame, right_id));
                affected.push_back(item.clip);
                affected.push_back(right_id);
                if (split_audio) {
                    out.push_back(
                        make_split_clip_with_id(audio_match.clip->id, item.frame, audio_right_id));
                    affected.push_back(audio_match.clip->id);
                    affected.push_back(audio_right_id);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, CopyClipCommand>) {
                const Clip* source_clip = timeline.find_clip(item.clip);
                const Track* source_track = timeline.find_track_of_clip(item.clip);
                if (source_clip == nullptr || source_track == nullptr) {
                    return not_found("clip not found");
                }
                const TrackId target_track_id = item.target_track.value_or(source_track->id);
                const Track* target_track = timeline.find_track(target_track_id);
                if (target_track == nullptr) {
                    return not_found("target track not found");
                }
                if (target_track->kind != source_track->kind) {
                    return invalid("target track kind must match source track kind");
                }
                const FrameNumber new_start =
                    item.start.value_or(source_clip->timeline_range.end());
                if (new_start < 0) {
                    return invalid("copy start frame is negative");
                }
                Clip copied = copy_clip_with_new_ids(*source_clip, new_start, item.copy_effects,
                                                     item.copy_transitions);
                for (const Clip& existing : target_track->clips) {
                    if (existing.timeline_range.start < copied.timeline_range.end() &&
                        copied.timeline_range.start < existing.timeline_range.end()) {
                        return invalid("clip overlaps existing clip on track");
                    }
                }
                LinkedAudioMatch audio_match{};
                if (item.link_audio && source_track->kind == TrackKind::Video) {
                    audio_match =
                        find_matching_linked_audio_clip(timeline, *source_track, *source_clip);
                }
                const bool copy_audio = audio_match.clip != nullptr && audio_match.track != nullptr;
                Clip audio_copy{};
                TrackId audio_track_id{};
                bool create_audio_track = false;
                if (copy_audio) {
                    audio_copy = copy_clip_with_new_ids(*audio_match.clip, new_start,
                                                        item.copy_effects, item.copy_transitions);
                    const Track* existing_audio_track =
                        find_linked_audio_track(timeline, target_track_id);
                    if (existing_audio_track != nullptr) {
                        audio_track_id = existing_audio_track->id;
                        for (const Clip& existing : existing_audio_track->clips) {
                            if (existing.timeline_range.start < audio_copy.timeline_range.end() &&
                                audio_copy.timeline_range.start < existing.timeline_range.end()) {
                                return invalid("clip overlaps existing clip on track");
                            }
                        }
                    } else {
                        audio_track_id = generate_uuid_v7();
                        create_audio_track = true;
                    }
                }
                std::vector<UUID128> detail_ids;
                append_clip_detail_ids(copied, detail_ids);
                std::vector<UUID128> audio_detail_ids;
                append_clip_detail_ids(audio_copy, audio_detail_ids);
                const ClipId new_clip_id = copied.id;
                out.push_back(make_add_clip(target_track_id, std::move(copied)));
                affected.push_back(new_clip_id);
                if (copy_audio) {
                    if (create_audio_track) {
                        Track audio_track;
                        audio_track.id = audio_track_id;
                        audio_track.kind = TrackKind::Audio;
                        audio_track.layer = 0;
                        audio_track.parent_id = target_track_id;
                        audio_track.link_state = TrackLinkState::Linked;
                        audio_track.linked_track_id = target_track_id;
                        out.push_back(make_add_track(std::move(audio_track)));
                        affected.push_back(audio_track_id);
                    }
                    const ClipId audio_clip_id = audio_copy.id;
                    out.push_back(make_add_clip(audio_track_id, std::move(audio_copy)));
                    affected.push_back(audio_clip_id);
                }
                affected.insert(affected.end(), detail_ids.begin(), detail_ids.end());
                affected.insert(affected.end(), audio_detail_ids.begin(), audio_detail_ids.end());
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetClipNameCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                out.push_back(make_set_clip_name(item.clip, item.name));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetClipSpeedCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (!item.speed.valid() || item.speed.num == 0) {
                    return invalid("clip speed is invalid");
                }
                Clip replaced = *clip;
                replaced.speed = item.speed;
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ReplaceClipSourceCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                Clip replaced = *clip;
                if (item.nested_timeline.has_value()) {
                    replaced.source = NestedTimeline{*item.nested_timeline};
                    replaced.source_type_id = "rookie.clip.nested_timeline";
                    replaced.source_frame_rate = timeline.project_frame_rate;
                } else {
                    if (item.media.is_nil()) {
                        return invalid("replacement media id is nil");
                    }
                    const auto asset = find_media_asset(session, item.media);
                    if (!asset.has_value()) {
                        return not_found("media asset not found");
                    }
                    MediaRef media = asset->media;
                    media.media_id = asset->id;
                    replaced.source = media;
                    replaced.source_type_id = "rookie.clip.media";
                    replaced.source_frame_rate =
                        asset->frame_rate.valid() && asset->frame_rate.num > 0
                            ? asset->frame_rate
                            : timeline.project_frame_rate;
                }
                replaced.source_range = item.source_range;
                if (replaced.source_range.empty()) {
                    replaced.source_range = FrameRange{0, clip->timeline_range.duration};
                }
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddEffectCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                const EffectId effect_id = generate_uuid_v7();
                auto effect = make_default_effect(item.type, effect_id, item.active_range);
                if (!effect.ok()) {
                    return effect.status();
                }
                auto descriptor = effect_descriptor(item.type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                const base::Status status =
                    apply_effect_params(descriptor.value(), effect.value().params, item.params);
                if (!status.ok()) {
                    return status;
                }
                Effect created = effect.value();
                const NodeGroup group =
                    make_node_group_for_effect(created, descriptor.value().name);
                created.node_group_id = group.id.to_string();
                out.push_back(make_add_effect(item.clip, created));
                auto groups = timeline.node_groups;
                groups.push_back(group);
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(effect_id);
                affected.push_back(group.id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveEffectCommand>) {
                out.push_back(make_remove_effect(item.clip, item.effect));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectParamCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto effect_it = std::find_if(
                    clip->effects.begin(), clip->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (effect_it == clip->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(
                    make_set_effect_param(item.clip, item.effect, item.param, item.value));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectKeyframeCommand>) {
                if (item.keyframes.empty()) {
                    return invalid("effect keyframe list is empty");
                }
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto effect_it = std::find_if(
                    clip->effects.begin(), clip->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (effect_it == clip->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                if (!param.value().animatable || param.value().type != ParamValueType::Float) {
                    return invalid("effect parameter is not animatable: " + item.param);
                }
                std::vector<Keyframe> keys;
                keys.reserve(item.keyframes.size());
                for (const KeyframeSnapshot& key : item.keyframes) {
                    const base::Status valid =
                        validate_param_value(param.value(), ParamValue{key.value});
                    if (!valid.ok()) {
                        return valid;
                    }
                    keys.push_back(Keyframe{key.frame, key.value, key.interp});
                }
                out.push_back(
                    make_set_effect_keyframe(item.clip, item.effect, item.param, std::move(keys)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveEffectKeyframeCommand>) {
                out.push_back(make_remove_effect_keyframe(item.clip, item.effect, item.param));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ReorderEffectCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (item.index < 0 || item.index >= static_cast<int>(clip->effects.size())) {
                    return invalid("effect index is out of range");
                }
                const auto iterator = std::find_if(
                    clip->effects.begin(), clip->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (iterator == clip->effects.end()) {
                    return not_found("effect not found");
                }
                Clip replaced = *clip;
                const Effect moving = *iterator;
                replaced.effects.erase(replaced.effects.begin() +
                                       (iterator - clip->effects.begin()));
                replaced.effects.insert(replaced.effects.begin() + item.index, moving);
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetEffectActiveRangeCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                Clip replaced = *clip;
                const auto iterator = std::find_if(
                    replaced.effects.begin(), replaced.effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (iterator == replaced.effects.end()) {
                    return not_found("effect not found");
                }
                iterator->active_range = item.active_range;
                out.push_back(make_replace_clip(std::move(replaced)));
                affected.push_back(item.effect);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTrackEffectCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                if (!track_effect_type_allowed(track->kind, item.type)) {
                    return invalid("effect type is not allowed for track kind");
                }
                const EffectId effect_id = generate_uuid_v7();
                auto effect = make_default_effect(item.type, effect_id, item.active_range);
                if (!effect.ok()) {
                    return effect.status();
                }
                auto descriptor = effect_descriptor(item.type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                const base::Status status =
                    apply_effect_params(descriptor.value(), effect.value().params, item.params);
                if (!status.ok()) {
                    return status;
                }
                Effect created = effect.value();
                const NodeGroup group =
                    make_node_group_for_effect(created, descriptor.value().name);
                created.node_group_id = group.id.to_string();
                out.push_back(make_add_track_effect(item.track, created));
                auto groups = timeline.node_groups;
                groups.push_back(group);
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(effect_id);
                affected.push_back(group.id);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectCommand>) {
                out.push_back(make_remove_track_effect(item.track, item.effect));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectParamCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it = std::find_if(
                    track->effects.begin(), track->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                if (effect_it->params.is_animated(item.param)) {
                    return invalid("effect parameter is animated");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(
                    make_set_track_effect_param(item.track, item.effect, item.param, item.value));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectKeyframeCommand>) {
                if (item.keyframes.empty()) {
                    return invalid("effect keyframe list is empty");
                }
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it = std::find_if(
                    track->effects.begin(), track->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                auto descriptor = effect_descriptor(effect_it->type);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                if (!param.value().animatable || param.value().type != ParamValueType::Float) {
                    return invalid("effect parameter is not animatable: " + item.param);
                }
                std::vector<Keyframe> keys;
                keys.reserve(item.keyframes.size());
                for (const KeyframeSnapshot& key : item.keyframes) {
                    const base::Status valid =
                        validate_param_value(param.value(), ParamValue{key.value});
                    if (!valid.ok()) {
                        return valid;
                    }
                    keys.push_back(Keyframe{key.frame, key.value, key.interp});
                }
                out.push_back(make_set_track_effect_keyframe(item.track, item.effect, item.param,
                                                             std::move(keys)));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTrackEffectKeyframeCommand>) {
                out.push_back(
                    make_remove_track_effect_keyframe(item.track, item.effect, item.param));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTrackEffectActiveRangeCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                const auto effect_it = std::find_if(
                    track->effects.begin(), track->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.effect; });
                if (effect_it == track->effects.end()) {
                    return not_found("effect not found");
                }
                if (!item.active_range.empty() && !item.active_range.valid()) {
                    return invalid("effect active range is invalid");
                }
                out.push_back(
                    make_set_track_effect_active_range(item.track, item.effect, item.active_range));
                affected.push_back(item.effect);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTransitionCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (item.duration < 0 || item.duration > clip->timeline_range.duration) {
                    return invalid("transition duration is out of range");
                }
                const TransitionId transition_id = generate_uuid_v7();
                auto transition =
                    make_default_transition(item.kind, transition_id, item.boundary, item.duration);
                if (!transition.ok()) {
                    return transition.status();
                }
                auto descriptor = transition_descriptor(item.kind);
                const base::Status status =
                    apply_effect_params(descriptor.value(), transition.value().params, item.params);
                if (!status.ok()) {
                    return status;
                }
                out.push_back(make_add_transition(item.clip, transition.value()));
                affected.push_back(transition_id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveTransitionCommand>) {
                out.push_back(make_remove_transition(item.clip, item.transition));
                affected.push_back(item.transition);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetTransitionParamCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto transition_it =
                    std::find_if(clip->transitions.begin(), clip->transitions.end(),
                                 [&item](const Transition& transition) {
                                     return transition.id == item.transition;
                                 });
                if (transition_it == clip->transitions.end()) {
                    return not_found("transition not found");
                }
                auto descriptor = transition_descriptor(transition_it->kind);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                auto param = find_param(descriptor.value().params, item.param);
                if (!param.ok()) {
                    return param.status();
                }
                const base::Status valid = validate_param_value(param.value(), item.value);
                if (!valid.ok()) {
                    return valid;
                }
                out.push_back(
                    make_set_transition_param(item.clip, item.transition, item.param, item.value));
                affected.push_back(item.transition);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddModifierCommand>) {
                if (timeline.find_clip(item.clip) == nullptr) {
                    return not_found("clip not found");
                }
                auto descriptor = resolve_node_descriptor(session, item.type_id, item.type_version);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                if (descriptor.value().tier != NodeTier::Render ||
                    descriptor.value().category == "Transition") {
                    return invalid("node type is not a modifier");
                }
                if (!item.active_range.empty() && !item.active_range.valid()) {
                    return invalid("effect active range is invalid");
                }
                Effect created;
                created.id = generate_uuid_v7();
                created.type_id = descriptor.value().type_id;
                created.type_version = descriptor.value().version;
                const auto mapped = effect_type_from_id(created.type_id);
                created.type = mapped.has_value() ? *mapped : EffectType::Custom;
                created.active_range = item.active_range;
                const base::Status params_status =
                    populate_node_params(descriptor.value(), created.params, item.params);
                if (!params_status.ok()) {
                    return params_status;
                }
                NodeGroup group = make_node_group_for_descriptor(descriptor.value(), created.params,
                                                                 descriptor.value().display_name);
                created.node_group_id = group.id.to_string();
                const EffectId effect_id = created.id;
                out.push_back(make_add_effect(item.clip, std::move(created)));
                auto groups = timeline.node_groups;
                groups.push_back(std::move(group));
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(effect_id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTrackModifierCommand>) {
                const Track* track = timeline.find_track(item.track);
                if (track == nullptr) {
                    return not_found("track not found");
                }
                if (!is_effect_track_kind(track->kind)) {
                    return invalid("track does not support effects");
                }
                auto descriptor = resolve_node_descriptor(session, item.type_id, item.type_version);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                if (descriptor.value().tier != NodeTier::Render ||
                    descriptor.value().category == "Transition") {
                    return invalid("node type is not a modifier");
                }
                if (!item.active_range.empty() && !item.active_range.valid()) {
                    return invalid("effect active range is invalid");
                }
                Effect created;
                created.id = generate_uuid_v7();
                created.type_id = descriptor.value().type_id;
                created.type_version = descriptor.value().version;
                const auto mapped = effect_type_from_id(created.type_id);
                created.type = mapped.has_value() ? *mapped : EffectType::Custom;
                if (!track_effect_type_allowed(track->kind, created.type)) {
                    return invalid("effect type is not allowed for track kind");
                }
                created.active_range = item.active_range;
                const base::Status params_status =
                    populate_node_params(descriptor.value(), created.params, item.params);
                if (!params_status.ok()) {
                    return params_status;
                }
                NodeGroup group = make_node_group_for_descriptor(descriptor.value(), created.params,
                                                                 descriptor.value().display_name);
                created.node_group_id = group.id.to_string();
                const EffectId effect_id = created.id;
                out.push_back(make_add_track_effect(item.track, std::move(created)));
                auto groups = timeline.node_groups;
                groups.push_back(std::move(group));
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(effect_id);
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddTransitionNodeCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                if (item.duration < 0 || item.duration > clip->timeline_range.duration) {
                    return invalid("transition duration is out of range");
                }
                auto descriptor = resolve_node_descriptor(session, item.type_id, item.type_version);
                if (!descriptor.ok()) {
                    return descriptor.status();
                }
                if (descriptor.value().category != "Transition") {
                    return invalid("node type is not a transition");
                }
                Transition transition;
                transition.id = generate_uuid_v7();
                transition.boundary = item.boundary;
                transition.type_id = descriptor.value().type_id;
                transition.type_version = descriptor.value().version;
                const auto mapped = transition_kind_from_id(transition.type_id);
                transition.kind = mapped.has_value() ? *mapped : TransKind::Custom;
                transition.duration = item.duration;
                const base::Status params_status =
                    populate_node_params(descriptor.value(), transition.params, item.params);
                if (!params_status.ok()) {
                    return params_status;
                }
                const TransitionId transition_id = transition.id;
                out.push_back(make_add_transition(item.clip, std::move(transition)));
                affected.push_back(transition_id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, CreateFolderCommand>) {
                const FolderId id = item.id.is_nil() ? generate_uuid_v7() : item.id;
                if (timeline.find_folder(id) != nullptr) {
                    return base::Status::error(base::ErrorCode::kAlreadyExists,
                                               "folder already exists");
                }
                std::vector<Folder> folders = timeline.folders;
                Folder folder;
                folder.id = id;
                folder.name = item.name.empty() ? "新建文件夹" : item.name;
                affected.push_back(id);
                if (item.parent.has_value() && !item.parent->is_nil()) {
                    const Folder* parent = timeline.find_folder(*item.parent);
                    if (parent == nullptr) {
                        return not_found("parent folder not found");
                    }
                    folder.parent_id = parent->id;
                    for (Folder& candidate : folders) {
                        if (candidate.id == *item.parent) {
                            candidate.children.push_back(id);
                        }
                    }
                    affected.push_back(*item.parent);
                }
                folders.push_back(std::move(folder));
                out.push_back(make_replace_folders(std::move(folders)));
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RenameFolderCommand>) {
                const Folder* folder = timeline.find_folder(item.folder);
                if (folder == nullptr) {
                    return not_found("folder not found");
                }
                if (item.name.empty()) {
                    return invalid("folder name is empty");
                }
                std::vector<Folder> folders = timeline.folders;
                for (Folder& candidate : folders) {
                    if (candidate.id == item.folder) {
                        candidate.name = item.name;
                    }
                }
                out.push_back(make_replace_folders(std::move(folders)));
                affected.push_back(item.folder);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveFolderCommand>) {
                const Folder* folder = timeline.find_folder(item.folder);
                if (folder == nullptr) {
                    return not_found("folder not found");
                }
                std::vector<FolderId> removed_folders;
                std::vector<TrackId> moved_tracks;
                std::vector<FolderId> stack{item.folder};
                while (!stack.empty()) {
                    const FolderId current = stack.back();
                    stack.pop_back();
                    const Folder* candidate = timeline.find_folder(current);
                    if (candidate == nullptr) {
                        continue;
                    }
                    removed_folders.push_back(current);
                    moved_tracks.insert(moved_tracks.end(), candidate->tracks.begin(),
                                        candidate->tracks.end());
                    for (const FolderId& child : candidate->children) {
                        stack.push_back(child);
                    }
                }
                if (!item.cascade && (removed_folders.size() > 1 || !folder->tracks.empty())) {
                    return invalid("folder is not empty; cascade is disabled");
                }
                std::vector<Folder> folders;
                for (const Folder& candidate : timeline.folders) {
                    if (std::find(removed_folders.begin(), removed_folders.end(), candidate.id) !=
                        removed_folders.end()) {
                        continue;
                    }
                    folders.push_back(candidate);
                }
                for (Folder& candidate : folders) {
                    candidate.children.erase(
                        std::remove_if(candidate.children.begin(), candidate.children.end(),
                                       [&removed_folders](const FolderId& id) {
                                           return std::find(removed_folders.begin(),
                                                            removed_folders.end(),
                                                            id) != removed_folders.end();
                                       }),
                        candidate.children.end());
                }
                if (folder->parent_id.has_value()) {
                    for (Folder& candidate : folders) {
                        if (candidate.id == *folder->parent_id) {
                            for (const TrackId& track_id : moved_tracks) {
                                candidate.tracks.push_back(track_id);
                            }
                        }
                    }
                }
                out.push_back(make_replace_folders(std::move(folders)));
                affected.push_back(item.folder);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveFolderCommand>) {
                const Folder* folder = timeline.find_folder(item.folder);
                if (folder == nullptr) {
                    return not_found("folder not found");
                }
                const std::optional<FolderId> new_parent =
                    item.new_parent.has_value() && !item.new_parent->is_nil() ? item.new_parent
                                                                              : std::nullopt;
                if (new_parent.has_value()) {
                    if (*new_parent == item.folder ||
                        timeline.find_folder(*new_parent) == nullptr) {
                        return invalid("folder move target is invalid");
                    }
                    const Folder* current = timeline.find_folder(*new_parent);
                    std::size_t steps = 0;
                    while (current != nullptr && current->parent_id.has_value() &&
                           steps++ <= timeline.folders.size()) {
                        if (*current->parent_id == item.folder) {
                            return invalid("folder cannot move into its descendant");
                        }
                        current = timeline.find_folder(*current->parent_id);
                    }
                }
                std::vector<Folder> folders = timeline.folders;
                for (Folder& candidate : folders) {
                    candidate.children.erase(std::remove(candidate.children.begin(),
                                                         candidate.children.end(), item.folder),
                                             candidate.children.end());
                }
                for (Folder& candidate : folders) {
                    if (candidate.id == item.folder) {
                        candidate.parent_id = new_parent;
                    }
                }
                if (new_parent.has_value()) {
                    for (Folder& candidate : folders) {
                        if (candidate.id == *new_parent) {
                            candidate.children.push_back(item.folder);
                        }
                    }
                }
                out.push_back(make_replace_folders(std::move(folders)));
                affected.push_back(item.folder);
                if (new_parent.has_value()) {
                    affected.push_back(*new_parent);
                }
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetFolderExpandedCommand>) {
                if (timeline.find_folder(item.folder) == nullptr) {
                    return not_found("folder not found");
                }
                std::vector<Folder> folders = timeline.folders;
                for (Folder& candidate : folders) {
                    if (candidate.id == item.folder) {
                        candidate.expanded = item.expanded;
                    }
                }
                out.push_back(make_replace_folders(std::move(folders)));
                affected.push_back(item.folder);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveTrackToFolderCommand>) {
                if (timeline.find_track(item.track) == nullptr) {
                    return not_found("track not found");
                }
                const std::optional<FolderId> target =
                    item.folder.has_value() && !item.folder->is_nil() ? item.folder : std::nullopt;
                if (target.has_value() && timeline.find_folder(*target) == nullptr) {
                    return not_found("folder not found");
                }
                std::vector<Folder> folders = timeline.folders;
                for (Folder& candidate : folders) {
                    candidate.tracks.erase(
                        std::remove(candidate.tracks.begin(), candidate.tracks.end(), item.track),
                        candidate.tracks.end());
                }
                if (target.has_value()) {
                    for (Folder& candidate : folders) {
                        if (candidate.id != *target) {
                            continue;
                        }
                        const int count = static_cast<int>(candidate.tracks.size());
                        const int index = item.index < 0 ? count : item.index;
                        if (index > count) {
                            return invalid("track folder index is out of range");
                        }
                        candidate.tracks.insert(candidate.tracks.begin() + index, item.track);
                    }
                    affected.push_back(*target);
                }
                out.push_back(make_replace_folders(std::move(folders)));
                affected.push_back(item.track);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetModifierEnabledCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto iterator = std::find_if(
                    clip->effects.begin(), clip->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.modifier; });
                if (iterator == clip->effects.end()) {
                    return not_found("modifier not found");
                }
                out.push_back(make_set_effect_enabled(item.clip, item.modifier, item.enabled));
                affected.push_back(item.modifier);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, CopyModifierCommand>) {
                const Clip* clip = timeline.find_clip(item.clip);
                if (clip == nullptr) {
                    return not_found("clip not found");
                }
                const auto iterator = std::find_if(
                    clip->effects.begin(), clip->effects.end(),
                    [&item](const Effect& effect) { return effect.id == item.modifier; });
                if (iterator == clip->effects.end()) {
                    return not_found("modifier not found");
                }
                const int count = static_cast<int>(clip->effects.size());
                const int index = item.target_index.value_or(count);
                if (index < 0 || index > count) {
                    return invalid("modifier target index is out of range");
                }
                Effect copy = *iterator;
                copy.id = generate_uuid_v7();
                std::vector<NodeGroup> groups = timeline.node_groups;
                NodeGroupId new_group_id{};
                for (const NodeGroup& group : timeline.node_groups) {
                    if (group.id.to_string() == iterator->node_group_id) {
                        NodeGroup cloned = group;
                        cloned.id = generate_uuid_v7();
                        new_group_id = cloned.id;
                        cloned.name = group.name + " Copy";
                        std::unordered_map<UUID128, NodeId, UUID128Hash> remap;
                        for (GraphNode& node : cloned.nodes) {
                            const NodeId old_id = node.id;
                            node.id = generate_uuid_v7();
                            remap[old_id] = node.id;
                        }
                        for (GraphLink& link : cloned.links) {
                            if (remap.contains(link.from_node)) {
                                link.from_node = remap[link.from_node];
                            }
                            if (remap.contains(link.to_node)) {
                                link.to_node = remap[link.to_node];
                            }
                        }
                        for (GraphNode& node : cloned.nodes) {
                            for (GraphParam& param : node.params) {
                                if (param.field_node.has_value() &&
                                    remap.contains(*param.field_node)) {
                                    param.field_node = remap[*param.field_node];
                                }
                            }
                        }
                        groups.push_back(std::move(cloned));
                        break;
                    }
                }
                if (!new_group_id.is_nil()) {
                    copy.node_group_id = new_group_id.to_string();
                }
                out.push_back(make_add_effect(item.clip, copy, index));
                if (!new_group_id.is_nil()) {
                    out.push_back(make_replace_node_groups(std::move(groups)));
                    affected.push_back(new_group_id);
                }
                affected.push_back(copy.id);
                affected.push_back(item.clip);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, CreateNodeGroupCommand>) {
                const NodeGroupId id = item.id.is_nil() ? generate_uuid_v7() : item.id;
                if (timeline.find_node_group(id) != nullptr) {
                    return base::Status::error(base::ErrorCode::kAlreadyExists,
                                               "node group already exists");
                }
                const auto catalog = build_node_catalog();
                NodeGroup group;
                group.id = id;
                group.name = item.name.empty() ? "Node Group" : item.name;
                group.asset_id = item.asset_id;
                for (const std::string type : {"group_input", "group_output"}) {
                    const NodeCatalogEntry* entry = find_catalog_entry(catalog, type);
                    if (entry != nullptr) {
                        group.nodes.push_back(make_catalog_node(*entry, generate_uuid_v7()));
                    }
                }
                auto groups = timeline.node_groups;
                groups.push_back(std::move(group));
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(id);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, AddNodeCommand>) {
                if (timeline.find_node_group(item.group) == nullptr) {
                    return not_found("node group not found");
                }
                const auto catalog = build_node_catalog();
                const NodeCatalogEntry* entry = find_catalog_entry(catalog, item.type);
                std::optional<NodeDescriptor> registry_descriptor;
                if (session.node_registry != nullptr) {
                    auto resolved = session.node_registry->descriptor(item.type);
                    if (resolved.ok()) {
                        registry_descriptor = resolved.value();
                    }
                }
                if (entry == nullptr && !registry_descriptor.has_value()) {
                    return not_found("node type is not registered");
                }
                const NodeId id = item.id.is_nil() ? generate_uuid_v7() : item.id;
                auto groups = timeline.node_groups;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    if (find_graph_node(group, id) != nullptr) {
                        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                                   "node already exists in group");
                    }
                    GraphNode node = registry_descriptor.has_value()
                                         ? make_descriptor_node(*registry_descriptor, id)
                                         : make_catalog_node(*entry, id);
                    node.x = item.x;
                    node.y = item.y;
                    group.nodes.push_back(std::move(node));
                    break;
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(id);
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, RemoveNodeCommand>) {
                auto groups = timeline.node_groups;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    const GraphNode* node = find_graph_node(group, item.node);
                    if (node == nullptr) {
                        return not_found("node not found");
                    }
                    if (node->type == "group_input" || node->type == "group_output") {
                        return invalid("cannot remove group input or output node");
                    }
                    if (node->is_frame) {
                        for (const GraphNode& candidate : group.nodes) {
                            if (candidate.is_frame && candidate.id != item.node) {
                                return invalid("only one frame node is allowed in a group");
                            }
                        }
                    }
                    group.links.erase(std::remove_if(group.links.begin(), group.links.end(),
                                                     [&item](const GraphLink& link) {
                                                         return link.from_node == item.node ||
                                                                link.to_node == item.node;
                                                     }),
                                      group.links.end());
                    group.nodes.erase(std::remove_if(group.nodes.begin(), group.nodes.end(),
                                                     [&item](const GraphNode& candidate) {
                                                         return candidate.id == item.node;
                                                     }),
                                      group.nodes.end());
                    break;
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.node);
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, MoveNodeCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    GraphNode* node = find_graph_node(group, item.node);
                    if (node == nullptr) {
                        return not_found("node not found");
                    }
                    node->x = item.x;
                    node->y = item.y;
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.node);
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ConnectSocketsCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    const GraphNode* from = find_graph_node(group, item.from);
                    const GraphNode* to = find_graph_node(group, item.to);
                    if (from == nullptr || to == nullptr) {
                        return not_found("node not found");
                    }
                    if (item.from_socket < 0 ||
                        item.from_socket >= static_cast<int>(from->outputs.size()) ||
                        item.to_socket < 0 ||
                        item.to_socket >= static_cast<int>(to->inputs.size())) {
                        return invalid("socket index is out of range");
                    }
                    const SocketType type =
                        from->outputs[static_cast<std::size_t>(item.from_socket)].type;
                    if (type != to->inputs[static_cast<std::size_t>(item.to_socket)].type) {
                        return invalid("socket types do not match");
                    }
                    for (const GraphLink& link : group.links) {
                        if (link.from_node == item.from && link.from_socket == item.from_socket &&
                            link.to_node == item.to && link.to_socket == item.to_socket) {
                            return base::Status::error(base::ErrorCode::kAlreadyExists,
                                                       "socket link already exists");
                        }
                    }
                    group.links.push_back(
                        GraphLink{item.from, item.from_socket, item.to, item.to_socket, type});
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, DisconnectSocketsCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    const auto before = group.links.size();
                    group.links.erase(std::remove_if(group.links.begin(), group.links.end(),
                                                     [&item](const GraphLink& link) {
                                                         return link.from_node == item.from &&
                                                                link.from_socket ==
                                                                    item.from_socket &&
                                                                link.to_node == item.to &&
                                                                link.to_socket == item.to_socket;
                                                     }),
                                      group.links.end());
                    if (group.links.size() == before) {
                        return not_found("socket link not found");
                    }
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetNodeParamCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    GraphNode* node = find_graph_node(group, item.node);
                    if (node == nullptr) {
                        return not_found("node not found");
                    }
                    GraphParam* param = find_graph_param(*node, item.param);
                    if (param == nullptr) {
                        return not_found("node parameter not found");
                    }
                    if (session.node_registry != nullptr) {
                        auto descriptor = session.node_registry->descriptor(node->type);
                        if (descriptor.ok()) {
                            auto param_descriptor =
                                find_param(descriptor.value().params, item.param);
                            if (param_descriptor.ok()) {
                                const base::Status valid =
                                    validate_param_value(param_descriptor.value(), item.value);
                                if (!valid.ok()) {
                                    return valid;
                                }
                            }
                        }
                    } else if (param->value.has_value() &&
                               param->value->index() != item.value.index()) {
                        return invalid("node parameter type mismatch");
                    }
                    param->value = item.value;
                    param->mode = "constant";
                    param->field_node.reset();
                    param->field_socket = -1;
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.node);
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, SetNodeFieldLinkCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    GraphNode* node = find_graph_node(group, item.node);
                    if (node == nullptr) {
                        return not_found("node not found");
                    }
                    GraphParam* param = find_graph_param(*node, item.param);
                    if (param == nullptr) {
                        return not_found("node parameter not found");
                    }
                    if (!param->accepts_field) {
                        return invalid("node parameter does not accept a field");
                    }
                    const GraphNode* field_node = find_graph_node(group, item.field);
                    if (field_node == nullptr) {
                        return not_found("field node not found");
                    }
                    if (item.socket < 0 ||
                        item.socket >= static_cast<int>(field_node->outputs.size()) ||
                        field_node->outputs[static_cast<std::size_t>(item.socket)].type !=
                            SocketType::Field) {
                        return invalid("field socket is invalid");
                    }
                    param->mode = "field";
                    param->field_node = item.field;
                    param->field_socket = item.socket;
                    param->domain = item.domain;
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.node);
                affected.push_back(item.group);
                return base::Status::success();
            } else if constexpr (std::is_same_v<T, ClearNodeFieldLinkCommand>) {
                auto groups = timeline.node_groups;
                bool found = false;
                for (NodeGroup& group : groups) {
                    if (group.id != item.group) {
                        continue;
                    }
                    GraphNode* node = find_graph_node(group, item.node);
                    if (node == nullptr) {
                        return not_found("node not found");
                    }
                    GraphParam* param = find_graph_param(*node, item.param);
                    if (param == nullptr) {
                        return not_found("node parameter not found");
                    }
                    param->mode = "constant";
                    param->field_node.reset();
                    param->field_socket = -1;
                    param->domain.reset();
                    found = true;
                    break;
                }
                if (!found) {
                    return not_found("node group not found");
                }
                out.push_back(make_replace_node_groups(std::move(groups)));
                affected.push_back(item.node);
                affected.push_back(item.group);
                return base::Status::success();
            } else {
                return base::Status::error(base::ErrorCode::kNotImplemented,
                                           "command is not handled by edit service");
            }
        },
        command);
}

void prune_selection(TimelineSelection& selection, const Timeline& timeline) {
    selection.tracks.erase(std::remove_if(selection.tracks.begin(), selection.tracks.end(),
                                          [&timeline](const TrackId& id) {
                                              return timeline.find_track(id) == nullptr;
                                          }),
                           selection.tracks.end());
    selection.clips.erase(
        std::remove_if(selection.clips.begin(), selection.clips.end(),
                       [&timeline](const ClipId& id) { return timeline.find_clip(id) == nullptr; }),
        selection.clips.end());
    selection.effects.erase(std::remove_if(selection.effects.begin(), selection.effects.end(),
                                           [&timeline](const EffectId& id) {
                                               bool found = false;
                                               for (const Track& track : timeline.tracks) {
                                                   for (const Effect& effect : track.effects) {
                                                       if (effect.id == id) {
                                                           found = true;
                                                       }
                                                   }
                                                   for (const Clip& clip : track.clips) {
                                                       for (const Effect& effect : clip.effects) {
                                                           if (effect.id == id) {
                                                               found = true;
                                                           }
                                                       }
                                                   }
                                               }
                                               return !found;
                                           }),
                            selection.effects.end());
    selection.transitions.erase(
        std::remove_if(selection.transitions.begin(), selection.transitions.end(),
                       [&timeline](const TransitionId& id) {
                           bool found = false;
                           for (const Track& track : timeline.tracks) {
                               for (const Clip& clip : track.clips) {
                                   for (const Transition& transition : clip.transitions) {
                                       if (transition.id == id) {
                                           found = true;
                                       }
                                   }
                               }
                           }
                           return !found;
                       }),
        selection.transitions.end());
    if (selection.folder.has_value() && timeline.find_folder(*selection.folder) == nullptr) {
        selection.folder.reset();
    }
    if (selection.modifier.has_value()) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Clip& clip : track.clips) {
                for (const Effect& effect : clip.effects) {
                    if (effect.id == *selection.modifier) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            selection.modifier.reset();
        }
    }
    if (selection.node.has_value()) {
        bool found = false;
        for (const NodeGroup& group : timeline.node_groups) {
            for (const GraphNode& node : group.nodes) {
                if (node.id == *selection.node) {
                    found = true;
                }
            }
        }
        if (!found) {
            selection.node.reset();
        }
    }
}

void emit_preview_changed(NleSessionImpl& session, const std::vector<UUID128>& affected) {
    Event event;
    event.kind = EventKind::PreviewTimelineChanged;
    event.timeline_version = session.preview_base_version_;
    event.affected = affected;
    event.message = session.preview_label_;
    session.events->emit_event(std::move(event));
}

void emit_timeline_changed(NleSessionImpl& session, TimelineVersion version,
                           const std::vector<UUID128>& affected, const std::string& message) {
    Event event;
    event.kind = EventKind::TimelineChanged;
    event.timeline_version = version;
    event.affected = affected;
    event.message = message;
    session.events->emit_event(std::move(event));
}

}  // namespace

std::vector<NodeCatalogEntry> builtin_catalog_snapshot() {
    return build_node_catalog();
}

base::Status NleSessionImpl::translate_command(const Timeline& timeline, const EditCommand& command,
                                               std::vector<PrimitiveEditCommand>& out,
                                               std::vector<UUID128>& affected) const {
    return translate_impl(*this, timeline, command, out, affected);
}

EditService::~EditService() = default;

base::Result<CommandResult> EditService::submit(const EditCommand& command) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot submit edit while preview transaction is active");
    }
    if (std::holds_alternative<SetProjectSettingsCommand>(command)) {
        return session_->update_project_settings(
            std::get<SetProjectSettingsCommand>(command).settings);
    }
    std::vector<PrimitiveEditCommand> primitives;
    std::vector<UUID128> affected;
    const base::Status translated =
        session_->translate_command(session_->formal_timeline(), command, primitives, affected);
    if (!translated.ok()) {
        return translated;
    }
    if (primitives.empty()) {
        CommandResult result;
        result.version = session_->edit_session.version();
        return result;
    }
    const std::string label = command_label(command);
    if (session_->edit_session.in_transaction()) {
        EditSession preflight(session_->edit_session.timeline());
        for (const PrimitiveEditCommand& primitive : primitives) {
            const base::Status applied = preflight.apply(primitive, label);
            if (!applied.ok()) {
                return applied;
            }
        }
        for (PrimitiveEditCommand& primitive : primitives) {
            const base::Status applied = session_->edit_session.apply(primitive, label);
            if (!applied.ok()) {
                return applied;
            }
        }
        session_->transaction_affected_.insert(session_->transaction_affected_.end(),
                                               affected.begin(), affected.end());
        CommandResult result;
        result.version = session_->edit_session.version();
        result.affected = std::move(affected);
        return result;
    }
    const Timeline before_timeline = session_->formal_timeline();
    session_->edit_session.begin_transaction(label);
    for (PrimitiveEditCommand& primitive : primitives) {
        const base::Status applied = session_->edit_session.apply(primitive, label);
        if (!applied.ok()) {
            session_->edit_session.rollback_transaction();
            return applied;
        }
    }
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    record_commit(*session_, before_timeline, label);
    const TimelineVersion version = session_->edit_session.version();
    emit_timeline_changed(*session_, version, affected, label);
    CommandResult result;
    result.version = version;
    result.affected = std::move(affected);
    return result;
}

base::Status EditService::begin_transaction(const std::string& label) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot begin transaction while preview is active");
    }
    if (!session_->edit_session.in_transaction()) {
        session_->transaction_affected_.clear();
        session_->transaction_base_version_ = session_->edit_session.version();
        session_->transaction_project_changed_ = false;
        session_->transaction_before_ = session_->formal_timeline();
    }
    session_->edit_session.begin_transaction(label.empty() ? "Edit" : label);
    return base::Status::success();
}

base::Result<CommandResult> EditService::commit_transaction() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->edit_session.in_transaction()) {
        return invalid("no active transaction");
    }
    const TimelineVersion before = session_->edit_session.version();
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    CommandResult result;
    result.version = session_->edit_session.version();
    if (session_->edit_session.in_transaction()) {
        return result;
    }
    if (result.version != before) {
        session_->sync_settings_from_timeline();
        session_->publish_formal_snapshot();
        session_->mark_changed();
        prune_selection(session_->selection_, session_->formal_timeline());
        result.affected = session_->transaction_affected_;
        record_commit(*session_, session_->transaction_before_, "Edit");
        emit_timeline_changed(*session_, result.version, result.affected, "Edit");
        if (session_->transaction_project_changed_) {
            emit_project_changed(*session_, "project settings changed");
        }
    } else {
        session_->sync_settings_from_timeline();
    }
    session_->transaction_affected_.clear();
    session_->transaction_project_changed_ = false;
    return result;
}

base::Status EditService::rollback_transaction() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->edit_session.in_transaction()) {
        return invalid("no active transaction");
    }
    session_->edit_session.rollback_transaction();
    session_->transaction_affected_.clear();
    session_->transaction_project_changed_ = false;
    session_->sync_settings_from_timeline();
    return base::Status::success();
}

base::Result<CommandResult> EditService::begin_preview(const std::string& label) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("preview transaction already active");
    }
    if (session_->edit_session.in_transaction()) {
        return invalid("cannot begin preview inside transaction");
    }
    auto snapshot = session_->formal_snapshot();
    session_->preview_session_ = std::make_unique<EditSession>(*snapshot);
    session_->preview_session_->begin_transaction(label);
    session_->preview_active_ = true;
    session_->preview_label_ = label;
    session_->preview_commands_.clear();
    session_->preview_affected_.clear();
    session_->preview_base_version_ = session_->edit_session.version();
    session_->publish_preview_snapshot();
    emit_preview_changed(*session_, {});
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = session_->preview_base_version_;
    return result;
}

base::Result<CommandResult> EditService::update_preview(const EditCommand& command) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_ || session_->preview_session_ == nullptr) {
        return invalid("no active preview transaction");
    }
    if (std::holds_alternative<SetProjectSettingsCommand>(command)) {
        return invalid("cannot change project settings in preview transaction");
    }
    std::vector<PrimitiveEditCommand> primitives;
    std::vector<UUID128> affected;
    const base::Status translated = session_->translate_command(
        session_->preview_session_->timeline(), command, primitives, affected);
    if (!translated.ok()) {
        return translated;
    }
    const std::string label =
        session_->preview_label_.empty() ? command_label(command) : session_->preview_label_;
    auto candidate = std::make_unique<EditSession>(session_->preview_session_->timeline());
    candidate->begin_transaction(label);
    for (const PrimitiveEditCommand& primitive : primitives) {
        const base::Status applied = candidate->apply(primitive, label);
        if (!applied.ok()) {
            return applied;
        }
    }
    session_->preview_session_ = std::move(candidate);
    session_->preview_commands_.insert(session_->preview_commands_.end(), primitives.begin(),
                                       primitives.end());
    session_->preview_affected_.insert(session_->preview_affected_.end(), affected.begin(),
                                       affected.end());
    session_->publish_preview_snapshot();
    emit_preview_changed(*session_, affected);
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = session_->preview_base_version_;
    result.affected = std::move(affected);
    return result;
}

base::Result<CommandResult> EditService::commit_preview() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_) {
        return invalid("no active preview transaction");
    }
    if (session_->preview_commands_.empty()) {
        session_->preview_active_ = false;
        session_->preview_session_.reset();
        session_->preview_commands_.clear();
        session_->preview_affected_.clear();
        prune_selection(session_->selection_, session_->formal_timeline());
        emit_preview_changed(*session_, {});
        refresh_preview_frame(*session_);
        CommandResult result;
        result.version = session_->edit_session.version();
        return result;
    }
    const std::string label =
        session_->preview_label_.empty() ? "Preview Edit" : session_->preview_label_;
    const Timeline before_preview = session_->formal_timeline();
    session_->edit_session.begin_transaction(label);
    for (const PrimitiveEditCommand& primitive : session_->preview_commands_) {
        const base::Status applied = session_->edit_session.apply(primitive, label);
        if (!applied.ok()) {
            session_->edit_session.rollback_transaction();
            return applied;
        }
    }
    const TimelineVersion before = session_->edit_session.version();
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    const std::vector<UUID128> affected = session_->preview_affected_;
    session_->preview_active_ = false;
    session_->preview_session_.reset();
    session_->preview_commands_.clear();
    session_->preview_affected_.clear();
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    const TimelineVersion version = session_->edit_session.version();
    if (version != before) {
        record_commit(*session_, before_preview, label);
        emit_timeline_changed(*session_, version, affected, label);
    }
    refresh_preview_frame(*session_);
    CommandResult result;
    result.version = version;
    result.affected = affected;
    return result;
}

base::Status EditService::cancel_preview() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (!session_->preview_active_) {
        return invalid("no active preview transaction");
    }
    const TimelineVersion base_version = session_->preview_base_version_;
    session_->preview_active_ = false;
    session_->preview_session_.reset();
    session_->preview_commands_.clear();
    const auto affected = session_->preview_affected_;
    session_->preview_affected_.clear();
    prune_selection(session_->selection_, session_->formal_timeline());
    Event event;
    event.kind = EventKind::PreviewTimelineChanged;
    event.timeline_version = base_version;
    event.affected = affected;
    event.message = "preview cancelled";
    session_->events->emit_event(std::move(event));
    refresh_preview_frame(*session_);
    return base::Status::success();
}

base::Status EditService::undo() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot undo while preview transaction is active");
    }
    const ProjectSettings before = session_->settings;
    const Timeline before_timeline = session_->formal_timeline();
    const base::Status status = session_->edit_session.undo();
    if (!status.ok()) {
        return status;
    }
    session_->sync_settings_from_timeline();
    if (!same_settings(before, session_->settings)) {
        emit_project_changed(*session_, "project settings restored");
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    record_commit(*session_, before_timeline, "Undo");
    emit_timeline_changed(*session_, session_->edit_session.version(), {}, "Undo");
    refresh_preview_frame(*session_);
    return base::Status::success();
}

base::Status EditService::redo() {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot redo while preview transaction is active");
    }
    const ProjectSettings before = session_->settings;
    const Timeline before_timeline = session_->formal_timeline();
    const base::Status status = session_->edit_session.redo();
    if (!status.ok()) {
        return status;
    }
    session_->sync_settings_from_timeline();
    if (!same_settings(before, session_->settings)) {
        emit_project_changed(*session_, "project settings changed");
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    prune_selection(session_->selection_, session_->formal_timeline());
    record_commit(*session_, before_timeline, "Redo");
    emit_timeline_changed(*session_, session_->edit_session.version(), {}, "Redo");
    refresh_preview_frame(*session_);
    return base::Status::success();
}

bool EditService::in_preview() const {
    return session_ != nullptr && session_->preview_active_;
}

bool EditService::in_transaction() const {
    return session_ != nullptr && session_->edit_session.in_transaction();
}

std::vector<EffectDescriptor> EditService::effect_catalog() const {
    std::vector<EffectDescriptor> catalog = rookie::nle::effect_catalog();
    if (session_ == nullptr || session_->node_registry == nullptr) {
        return catalog;
    }
    std::set<std::string> known;
    for (const EffectDescriptor& descriptor : catalog) {
        known.insert(descriptor.type_id);
    }
    for (const NodeDescriptor& descriptor : session_->node_registry->list()) {
        if (descriptor.category != "Effect" || known.contains(descriptor.type_id)) {
            continue;
        }
        EffectDescriptor extra;
        extra.type = EffectType::Custom;
        extra.name = descriptor.display_name;
        extra.params = descriptor.params;
        extra.tags = descriptor.tags;
        extra.available = true;
        extra.type_id = descriptor.type_id;
        extra.type_version = descriptor.version;
        catalog.push_back(std::move(extra));
    }
    return catalog;
}

std::vector<TransitionDescriptor> EditService::transition_catalog() const {
    std::vector<TransitionDescriptor> catalog = rookie::nle::transition_catalog();
    if (session_ == nullptr || session_->node_registry == nullptr) {
        return catalog;
    }
    std::set<std::string> known;
    for (const TransitionDescriptor& descriptor : catalog) {
        known.insert(descriptor.type_id);
    }
    for (const NodeDescriptor& descriptor : session_->node_registry->list()) {
        if (descriptor.category != "Transition" || known.contains(descriptor.type_id)) {
            continue;
        }
        TransitionDescriptor extra;
        extra.kind = TransKind::Custom;
        extra.name = descriptor.display_name;
        extra.params = descriptor.params;
        extra.tags = descriptor.tags;
        extra.available = true;
        extra.type_id = descriptor.type_id;
        extra.type_version = descriptor.version;
        catalog.push_back(std::move(extra));
    }
    return catalog;
}

base::Result<TimelineSelection> EditService::selection() const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    return session_->selection_;
}

base::Status EditService::set_selection(TimelineSelection selection) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    const Timeline& timeline = *session_->displayed_timeline();
    for (const TrackId& id : selection.tracks) {
        if (timeline.find_track(id) == nullptr) {
            return not_found("selected track not found");
        }
    }
    for (const ClipId& id : selection.clips) {
        if (timeline.find_clip(id) == nullptr) {
            return not_found("selected clip not found");
        }
    }
    for (const EffectId& id : selection.effects) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Effect& effect : track.effects) {
                if (effect.id == id) {
                    found = true;
                }
            }
            for (const Clip& clip : track.clips) {
                for (const Effect& effect : clip.effects) {
                    if (effect.id == id) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            return not_found("selected effect not found");
        }
    }
    for (const TransitionId& id : selection.transitions) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Clip& clip : track.clips) {
                for (const Transition& transition : clip.transitions) {
                    if (transition.id == id) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            return not_found("selected transition not found");
        }
    }
    if (selection.folder.has_value() && timeline.find_folder(*selection.folder) == nullptr) {
        return not_found("selected folder not found");
    }
    if (selection.modifier.has_value()) {
        bool found = false;
        for (const Track& track : timeline.tracks) {
            for (const Clip& clip : track.clips) {
                for (const Effect& effect : clip.effects) {
                    if (effect.id == *selection.modifier) {
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            return not_found("selected modifier not found");
        }
    }
    if (selection.node.has_value()) {
        bool found = false;
        for (const NodeGroup& group : timeline.node_groups) {
            for (const GraphNode& node : group.nodes) {
                if (node.id == *selection.node) {
                    found = true;
                }
            }
        }
        if (!found) {
            return not_found("selected node not found");
        }
    }
    session_->selection_ = std::move(selection);
    Event event;
    event.kind = EventKind::SelectionChanged;
    event.timeline_version = session_->displayed_version();
    event.affected = session_->selection_.tracks;
    event.affected.insert(event.affected.end(), session_->selection_.clips.begin(),
                          session_->selection_.clips.end());
    event.affected.insert(event.affected.end(), session_->selection_.effects.begin(),
                          session_->selection_.effects.end());
    event.affected.insert(event.affected.end(), session_->selection_.transitions.begin(),
                          session_->selection_.transitions.end());
    session_->events->emit_event(std::move(event));
    return base::Status::success();
}

std::vector<NodeCatalogEntry> EditService::node_catalog() const {
    std::vector<NodeCatalogEntry> catalog = build_node_catalog();
    if (session_ == nullptr || session_->node_registry == nullptr) {
        return catalog;
    }
    std::set<std::string> known;
    for (const NodeCatalogEntry& entry : catalog) {
        known.insert(entry.type);
    }
    for (const EffectDescriptor& effect : rookie::nle::effect_catalog()) {
        known.insert(effect.type_id);
    }
    for (const TransitionDescriptor& transition : rookie::nle::transition_catalog()) {
        known.insert(transition.type_id);
    }
    for (const NodeDescriptor& descriptor : session_->node_registry->list()) {
        if (known.contains(descriptor.type_id)) {
            continue;
        }
        NodeCatalogEntry entry;
        entry.type = descriptor.type_id;
        entry.label = descriptor.display_name;
        entry.category = descriptor.category;
        entry.inputs = descriptor.inputs;
        entry.outputs = descriptor.outputs;
        entry.params = descriptor.params;
        entry.type_version = descriptor.version;
        entry.tier = descriptor.tier;
        catalog.push_back(std::move(entry));
    }
    return catalog;
}

std::vector<PluginDiagnostic> EditService::plugin_diagnostics() const {
    if (session_ == nullptr || session_->plugin_host == nullptr) {
        return {};
    }
    return session_->plugin_host->diagnostics();
}

std::vector<FieldNodeDescriptor> EditService::field_catalog() const {
    std::vector<FieldNodeDescriptor> result;
    for (const NodeCatalogEntry& entry : build_node_catalog()) {
        if (entry.category != "Field") {
            continue;
        }
        FieldNodeDescriptor descriptor;
        descriptor.type = entry.type;
        descriptor.name = entry.label;
        descriptor.domain = entry.type == "field.attribute" ? FieldDomain::Clip
                            : entry.type == "field.math" || entry.type == "field.constant"
                                ? FieldDomain::Frame
                                : FieldDomain::Pixel;
        descriptor.params = entry.params;
        result.push_back(std::move(descriptor));
    }
    return result;
}

base::Result<std::map<std::string, std::string>> EditService::ui_state() const {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    return session_->formal_timeline().ui_state;
}

base::Status EditService::set_ui_state(std::map<std::string, std::string> state) {
    if (session_ == nullptr) {
        return invalid("service is not bound");
    }
    if (session_->preview_active_) {
        return invalid("cannot change ui state during preview");
    }
    const Timeline before = session_->formal_timeline();
    session_->edit_session.begin_transaction("UI State");
    const base::Status applied =
        session_->edit_session.apply(make_replace_ui_state(std::move(state)), "UI State");
    if (!applied.ok()) {
        session_->edit_session.rollback_transaction();
        return applied;
    }
    const base::Status committed = session_->edit_session.commit_transaction();
    if (!committed.ok()) {
        return committed;
    }
    session_->publish_formal_snapshot();
    session_->mark_changed();
    record_commit(*session_, before, "UI State");
    return base::Status::success();
}

}  // namespace rookie::nle
