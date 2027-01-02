#include "graph/node_group_compiler.h"

#include <algorithm>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "graph/render_node_adapter.h"
#include "plugin/render_builtins.h"

namespace rookie::nle {
namespace {

bool is_input_node(const GraphNode& node) {
    return node.type == "group_input";
}
bool is_output_node(const GraphNode& node) {
    return node.type == "group_output";
}
bool is_reroute_node(const GraphNode& node) {
    return node.type == "reroute" || node.is_reroute || node.is_frame;
}
bool is_switch_node(const GraphNode& node) {
    return node.type == "switch" || node.is_switch;
}

base::Status invalid(std::string message) {
    return base::Status::error(base::ErrorCode::kInvalidArgument, std::move(message));
}

base::Status not_found(std::string message) {
    return base::Status::error(base::ErrorCode::kNotFound, std::move(message));
}

std::string render_type_alias(const std::string& type_id) {
    if (type_id.starts_with("rookie.effect.")) {
        return builtin_render_effect_type_id(type_id);
    }
    if (type_id.starts_with("rookie.transition.")) {
        return builtin_render_transition_type_id(type_id);
    }
    return type_id;
}

base::Result<NodeDescriptor> resolve_descriptor(const NodeRegistry& registry, const GraphNode& node,
                                                const NodeGroup& group) {
    std::vector<std::string> candidates;
    auto add = [&candidates](const std::string& value) {
        if (!value.empty() &&
            std::find(candidates.begin(), candidates.end(), value) == candidates.end()) {
            candidates.push_back(value);
        }
    };
    const auto add_with_aliases = [&add](const std::string& value) {
        add(value);
        add(render_type_alias(value));
        if (!value.empty() && value.find('.') == std::string::npos) {
            add(builtin_render_effect_type_id("rookie.effect." + value));
            add("rookie.effect." + value);
        }
    };
    if (node.type == "effect" || node.type == "modifier") {
        add_with_aliases(group.asset_id);
    } else {
        add_with_aliases(node.type);
    }
    for (const std::string& candidate : candidates) {
        auto descriptor = registry.descriptor(candidate);
        if (descriptor.ok()) {
            return descriptor;
        }
    }
    return not_found("node group references unknown node type: " + node.type);
}

ParamSet params_for(const GraphNode& node, const NodeDescriptor& descriptor) {
    ParamSet params;
    for (const ParamDescriptor& param : descriptor.params) {
        if (!param.id.empty()) {
            params.constants[param.id] = param.default_value;
        }
    }
    for (const GraphParam& param : node.params) {
        if (param.value.has_value()) {
            params.constants[param.id] = *param.value;
        }
    }
    return params;
}

int output_count_of(const GraphNode& node, const NodeDescriptor& descriptor) {
    return static_cast<int>(!node.outputs.empty() ? node.outputs.size()
                                                  : descriptor.outputs.size());
}

int input_count_of(const GraphNode& node, const NodeDescriptor& descriptor) {
    return static_cast<int>(!node.inputs.empty() ? node.inputs.size() : descriptor.inputs.size());
}

SocketType output_socket_type(const GraphNode& node, const NodeDescriptor& descriptor, int port) {
    if (!node.outputs.empty() && port >= 0 && port < static_cast<int>(node.outputs.size())) {
        return node.outputs[static_cast<std::size_t>(port)].type;
    }
    if (port >= 0 && port < static_cast<int>(descriptor.outputs.size())) {
        return descriptor.outputs[static_cast<std::size_t>(port)].type;
    }
    return SocketType::Media;
}

SocketType input_socket_type(const GraphNode& node, const NodeDescriptor& descriptor, int port) {
    if (!node.inputs.empty() && port >= 0 && port < static_cast<int>(node.inputs.size())) {
        return node.inputs[static_cast<std::size_t>(port)].type;
    }
    if (port >= 0 && port < static_cast<int>(descriptor.inputs.size())) {
        return descriptor.inputs[static_cast<std::size_t>(port)].type;
    }
    return SocketType::Media;
}

}  // namespace

NodeGroupCompiler::NodeGroupCompiler(std::shared_ptr<NodeRegistry> registry)
    : registry_(std::move(registry)) {}

base::Result<ResourceSlot> NodeGroupCompiler::compile_effect(
    const NodeGroup& group, const ResourceSlot& input, const PortDesc& input_desc,
    const PortDesc& output_desc, const RenderPrepareFactory& prepare_factory,
    EditGraph& graph) const {
    if (registry_ == nullptr) {
        return invalid("node registry is not configured");
    }
    const GraphNode* group_input = nullptr;
    const GraphNode* group_output = nullptr;
    for (const GraphNode& node : group.nodes) {
        if (is_input_node(node)) {
            if (group_input != nullptr) {
                return invalid("node group has multiple group_input nodes");
            }
            group_input = &node;
        }
        if (is_output_node(node)) {
            if (group_output != nullptr) {
                return invalid("node group has multiple group_output nodes");
            }
            group_output = &node;
        }
    }
    if (group_input == nullptr || group_output == nullptr) {
        return invalid("node group requires exactly one group_input and one group_output");
    }

    std::unordered_map<NodeId, const GraphNode*, UUID128Hash> nodes;
    for (const GraphNode& node : group.nodes) {
        if (!nodes.emplace(node.id, &node).second) {
            return invalid("node group contains duplicate node ids");
        }
    }

    std::unordered_map<NodeId, std::vector<GraphLink>, UUID128Hash> outgoing;
    std::unordered_map<NodeId, std::vector<GraphLink>, UUID128Hash> incoming;
    for (const GraphLink& link : group.links) {
        if (nodes.find(link.from_node) == nodes.end() || nodes.find(link.to_node) == nodes.end()) {
            return invalid("node group link references a missing node");
        }
        outgoing[link.from_node].push_back(link);
        incoming[link.to_node].push_back(link);
    }

    // Only the subgraph that reaches group_output participates in the compiled graph;
    // dangling editor nodes must not fail validation or instantiate render nodes.
    std::unordered_set<NodeId, UUID128Hash> needed;
    std::vector<NodeId> pending{group_output->id};
    needed.insert(group_output->id);
    while (!pending.empty()) {
        const NodeId current = pending.back();
        pending.pop_back();
        const auto it = incoming.find(current);
        if (it == incoming.end()) {
            continue;
        }
        for (const GraphLink& link : it->second) {
            if (needed.insert(link.from_node).second) {
                pending.push_back(link.from_node);
            }
        }
    }
    needed.insert(group_input->id);

    std::unordered_map<NodeId, int, UUID128Hash> indegree;
    for (const NodeId& id : needed) {
        indegree[id] = 0;
    }
    for (const GraphLink& link : group.links) {
        if (!needed.contains(link.from_node) || !needed.contains(link.to_node)) {
            continue;
        }
        const GraphNode& from_node = *nodes.at(link.from_node);
        const GraphNode& to_node = *nodes.at(link.to_node);
        auto from_desc = resolve_descriptor(*registry_, from_node, group);
        auto to_desc = resolve_descriptor(*registry_, to_node, group);
        SocketType from_type = SocketType::Media;
        SocketType to_type = SocketType::Media;
        int from_count = 1;
        int to_count = 1;
        if (is_input_node(from_node)) {
            from_type =
                !from_node.outputs.empty() ? from_node.outputs.front().type : SocketType::Media;
        } else if (from_desc.ok()) {
            from_count = output_count_of(from_node, from_desc.value());
            from_type = output_socket_type(from_node, from_desc.value(), link.from_socket);
        } else if (!from_node.outputs.empty()) {
            from_count = static_cast<int>(from_node.outputs.size());
            if (link.from_socket >= 0 && link.from_socket < from_count) {
                from_type = from_node.outputs[static_cast<std::size_t>(link.from_socket)].type;
            }
        }
        if (is_output_node(to_node)) {
            to_type = !to_node.inputs.empty() ? to_node.inputs.front().type : SocketType::Media;
        } else if (to_desc.ok()) {
            to_count = input_count_of(to_node, to_desc.value());
            to_type = input_socket_type(to_node, to_desc.value(), link.to_socket);
        } else if (!to_node.inputs.empty()) {
            to_count = static_cast<int>(to_node.inputs.size());
            if (link.to_socket >= 0 && link.to_socket < to_count) {
                to_type = to_node.inputs[static_cast<std::size_t>(link.to_socket)].type;
            }
        }
        if (link.from_socket < 0 || link.from_socket >= from_count || link.to_socket < 0 ||
            link.to_socket >= to_count) {
            return invalid("node group link socket index is out of range");
        }
        if (from_type != to_type || link.type != from_type) {
            return invalid("node group link port types do not match");
        }
        ++indegree[link.to_node];
    }

    std::vector<NodeId> order;
    order.reserve(needed.size());
    std::deque<NodeId> ready;
    for (const NodeId& id : needed) {
        if (indegree[id] == 0) {
            ready.push_back(id);
        }
    }
    while (!ready.empty()) {
        const NodeId id = ready.front();
        ready.pop_front();
        order.push_back(id);
        for (const GraphLink& link : outgoing[id]) {
            if (!needed.contains(link.to_node)) {
                continue;
            }
            if (--indegree[link.to_node] == 0) {
                ready.push_back(link.to_node);
            }
        }
    }
    if (order.size() != needed.size()) {
        return invalid("node group contains a cycle");
    }

    struct SlotValue {
        ResourceSlot slot{};
        PortDesc desc{};
    };
    std::unordered_map<NodeId, std::vector<SlotValue>, UUID128Hash> outputs;
    std::optional<ResourceSlot> result;

    for (const NodeId& id : order) {
        const GraphNode& node = *nodes.at(id);
        if (is_input_node(node)) {
            if (node.id != group_input->id) {
                return invalid("node group contains duplicate group_input");
            }
            outputs[node.id].push_back(SlotValue{input, input_desc});
            continue;
        }
        if (is_output_node(node)) {
            const auto it = incoming.find(node.id);
            if (it == incoming.end() || it->second.empty()) {
                return invalid("group_output is not connected");
            }
            const GraphLink& link = it->second.front();
            const auto source = outputs.find(link.from_node);
            if (source == outputs.end() ||
                link.from_socket >= static_cast<int>(source->second.size())) {
                return invalid("group_output source is missing");
            }
            outputs[node.id].push_back(source->second[static_cast<std::size_t>(link.from_socket)]);
            result = source->second[static_cast<std::size_t>(link.from_socket)].slot;
            continue;
        }
        if (is_reroute_node(node)) {
            const auto it = incoming.find(node.id);
            if (it == incoming.end() || it->second.empty()) {
                return invalid("reroute node is not connected");
            }
            const GraphLink& link = it->second.front();
            const auto source = outputs.find(link.from_node);
            if (source == outputs.end() ||
                link.from_socket >= static_cast<int>(source->second.size())) {
                return invalid("reroute node source is missing");
            }
            const SlotValue value = source->second[static_cast<std::size_t>(link.from_socket)];
            outputs[node.id] = {value};
            continue;
        }
        if (is_switch_node(node)) {
            int index = 0;
            for (const GraphParam& param : node.params) {
                if (param.id != "index" || !param.value.has_value()) {
                    continue;
                }
                if (const auto* value = std::get_if<std::int64_t>(&*param.value)) {
                    index = static_cast<int>(*value);
                } else if (const auto* value = std::get_if<float>(&*param.value)) {
                    index = static_cast<int>(*value);
                } else if (const auto* value = std::get_if<bool>(&*param.value)) {
                    index = *value ? 1 : 0;
                }
            }
            const auto it = incoming.find(node.id);
            const GraphLink* selected = nullptr;
            if (it != incoming.end()) {
                for (const GraphLink& link : it->second) {
                    if (link.to_socket == index) {
                        selected = &link;
                        break;
                    }
                }
            }
            if (selected == nullptr) {
                return invalid("switch input port is not connected: " + std::to_string(index));
            }
            const auto source = outputs.find(selected->from_node);
            if (source == outputs.end() ||
                selected->from_socket >= static_cast<int>(source->second.size())) {
                return invalid("switch source is missing");
            }
            outputs[node.id] = {source->second[static_cast<std::size_t>(selected->from_socket)]};
            continue;
        }

        auto descriptor = resolve_descriptor(*registry_, node, group);
        if (!descriptor.ok()) {
            return not_found("node group references unknown node type: " +
                             (node.type == "effect" ? group.asset_id : node.type));
        }
        if (descriptor.value().tier != NodeTier::Render) {
            return invalid("node group node type is not a Render node: " +
                           descriptor.value().type_id);
        }
        const int input_count = input_count_of(node, descriptor.value());
        std::vector<SlotValue> inputs;
        inputs.reserve(static_cast<std::size_t>(std::max(0, input_count)));
        const auto incoming_it = incoming.find(node.id);
        for (int port = 0; port < input_count; ++port) {
            const GraphLink* link = nullptr;
            if (incoming_it != incoming.end()) {
                for (const GraphLink& candidate : incoming_it->second) {
                    if (candidate.to_socket == port) {
                        link = &candidate;
                        break;
                    }
                }
            }
            if (link == nullptr) {
                const bool field_port =
                    port >= 0 && port < static_cast<int>(descriptor.value().inputs.size()) &&
                    descriptor.value().inputs[static_cast<std::size_t>(port)].is_field;
                if (field_port) {
                    inputs.push_back(SlotValue{ResourceSlot{}, input_desc});
                    continue;
                }
                return invalid("node group node input port is not connected: " +
                               descriptor.value().type_id);
            }
            const auto source = outputs.find(link->from_node);
            if (source == outputs.end() ||
                link->from_socket >= static_cast<int>(source->second.size())) {
                return invalid("node group node input source is missing");
            }
            inputs.push_back(source->second[static_cast<std::size_t>(link->from_socket)]);
        }

        const NodeId graph_node_id = derive_uuid(group.id, node.id.to_string(), 0);
        const std::string& type_id = descriptor.value().type_id;
        const std::uint32_t version = descriptor.value().version;
        RenderPrepareContext prepare;
        prepare.id = graph_node_id;
        prepare.type_id = type_id;
        prepare.type_version = version;
        prepare.clip_range = FrameRange{0, 0};
        prepare.active_range = FrameRange{0, 0};
        prepare.output_desc = output_desc;
        for (const SlotValue& value : inputs) {
            prepare.input_descs.push_back(value.desc);
        }
        prepare.params = params_for(node, descriptor.value());
        prepare.proxy_mode = ProxyMode::Original;

        base::Result<std::shared_ptr<INode>> created =
            base::Status::error(base::ErrorCode::kInternal, "render prepare is missing");
        bool built = false;
        if (prepare_factory) {
            created = prepare_factory(graph_node_id, type_id, version, prepare);
            if (!created.ok()) {
                return created.status();
            }
            built = true;
        }
        if (!built) {
            auto render = registry_->create_render(type_id, version, prepare);
            if (!render.ok()) {
                return render.status();
            }
            const GpuWorkDesc work = render.value()->gpu_work();
            created = base::Result<std::shared_ptr<INode>>(
                std::shared_ptr<INode>(std::make_shared<RenderNodeAdapter>(
                    graph_node_id, std::move(render).value(), NodeType::Effect, type_id, version,
                    prepare.input_descs, output_desc, work)));
        }
        if (!created.ok()) {
            return created.status();
        }
        if (!created.value()) {
            return invalid("render prepare factory returned null node");
        }
        base::Status added = graph.add_node(created.value());
        if (!added.ok()) {
            return added;
        }
        for (int port = 0; port < input_count; ++port) {
            if (inputs[static_cast<std::size_t>(port)].slot.node.is_nil()) {
                continue;
            }
            added = graph.connect(inputs[static_cast<std::size_t>(port)].slot.node,
                                  inputs[static_cast<std::size_t>(port)].slot.port, graph_node_id,
                                  port);
            if (!added.ok()) {
                return added;
            }
        }
        outputs[node.id].push_back(SlotValue{ResourceSlot{graph_node_id, 0}, output_desc});
    }

    if (!result.has_value()) {
        return invalid("node group did not produce an output");
    }
    return *result;
}

}  // namespace rookie::nle
