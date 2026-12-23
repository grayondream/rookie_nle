#include "graph/render_graph.h"

#include <algorithm>
#include <set>
#include <unordered_set>
#include <utility>

#include "graph/nodes.h"

namespace rookie::nle {
namespace {

struct UUID128Less {
    bool operator()(const UUID128& lhs, const UUID128& rhs) const noexcept {
        return lhs.hi != rhs.hi ? lhs.hi < rhs.hi : lhs.lo < rhs.lo;
    }
};

struct ResourceSlotLess {
    bool operator()(const ResourceSlot& lhs, const ResourceSlot& rhs) const noexcept {
        if (lhs.node.hi != rhs.node.hi) {
            return lhs.node.hi < rhs.node.hi;
        }
        if (lhs.node.lo != rhs.node.lo) {
            return lhs.node.lo < rhs.node.lo;
        }
        return lhs.port < rhs.port;
    }
};

const char* node_type_name(NodeType type) {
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

RenderResourceState input_state(GpuWorkKind kind) {
    switch (kind) {
        case GpuWorkKind::Compute:
        case GpuWorkKind::Render:
        case GpuWorkKind::DecodeUpload:
            return RenderResourceState::ShaderRead;
        case GpuWorkKind::Copy:
        case GpuWorkKind::EncodeReadback:
            return RenderResourceState::CopySrc;
    }
    return RenderResourceState::ShaderRead;
}

RenderResourceState output_state(GpuWorkKind kind) {
    switch (kind) {
        case GpuWorkKind::Compute:
            return RenderResourceState::ShaderWrite;
        case GpuWorkKind::Render:
            return RenderResourceState::RenderTarget;
        case GpuWorkKind::Copy:
        case GpuWorkKind::DecodeUpload:
        case GpuWorkKind::EncodeReadback:
            return RenderResourceState::CopyDst;
    }
    return RenderResourceState::ShaderWrite;
}

void add_unique_resource(std::vector<ResourceSlot>& order,
                         std::unordered_set<ResourceSlot, ResourceSlotHash>& seen,
                         const ResourceSlot& resource) {
    if (seen.insert(resource).second) {
        order.push_back(resource);
    }
}

struct Placement {
    std::uint64_t offset{0};
    std::uint64_t size{0};
    int first_pass{0};
    int last_pass{0};
};

struct ResourceLifetime {
    ResourceSlot slot{};
    RenderResourceDesc desc{};
    int first_pass{0};
    int last_pass{0};
    bool external{false};
};

}  // namespace

RenderGraph::RenderGraph(RenderGraphOptions options) : options_(options) {}

base::Status RenderGraph::add_resource(RenderResourceDesc resource) {
    if (resource.slot.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render resource slot is nil");
    }
    if (resources_.contains(resource.slot)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "render resource already exists");
    }
    resources_.emplace(resource.slot, std::move(resource));
    return base::Status::success();
}

base::Status RenderGraph::add_pass(RenderPass pass) {
    if (pass.id.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "render pass id is nil");
    }
    if (passes_.contains(pass.id)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "render pass already exists");
    }
    passes_.emplace(pass.id, std::move(pass));
    return base::Status::success();
}

base::Status RenderGraph::add_output(const ResourceSlot& resource) {
    if (resource.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render output resource is nil");
    }
    const auto existing = std::find(outputs_.begin(), outputs_.end(), resource);
    if (existing != outputs_.end()) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "render output resource already exists");
    }
    outputs_.push_back(resource);
    return base::Status::success();
}

void RenderGraph::clear() {
    resources_.clear();
    passes_.clear();
    outputs_.clear();
}

base::Result<CompiledRenderGraph> RenderGraph::compile() const {
    if (passes_.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render graph has no passes");
    }

    auto resource_table = resources_;
    std::unordered_map<ResourceSlot, NodeId, ResourceSlotHash> producers;
    std::unordered_map<NodeId, std::set<NodeId, UUID128Less>, UUID128Hash> dependencies;
    std::unordered_map<NodeId, std::set<NodeId, UUID128Less>, UUID128Hash> consumers;
    std::unordered_map<NodeId, std::size_t, UUID128Hash> indegree;

    for (const auto& [id, pass] : passes_) {
        (void)pass;
        dependencies[id];
        consumers[id];
        indegree[id] = 0;
    }

    for (const auto& [id, pass] : passes_) {
        std::set<ResourceSlot, ResourceSlotLess> outputs;
        for (const ResourceSlot& slot : pass.work.outputs) {
            if (slot.is_nil()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "pass {} declares a nil output slot",
                                            id.to_string());
            }
            if (!outputs.insert(slot).second) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "pass {} declares duplicate output slot",
                                            id.to_string());
            }
            if (!resource_table.contains(slot)) {
                RenderResourceDesc desc;
                desc.slot = slot;
                resource_table.emplace(slot, desc);
            }
            const auto existing = producers.find(slot);
            if (existing != producers.end()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "resource has multiple producers: {}",
                                            slot.node.to_string());
            }
            producers.emplace(slot, id);
        }
    }

    for (const auto& [id, pass] : passes_) {
        for (const ResourceSlot& slot : pass.work.inputs) {
            if (slot.is_nil()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "pass {} declares a nil input slot", id.to_string());
            }
            const auto resource = resource_table.find(slot);
            if (resource == resource_table.end()) {
                return base::Status::errorf(base::ErrorCode::kNotFound,
                                            "pass {} references unknown resource {}",
                                            id.to_string(), slot.node.to_string());
            }
            const auto producer = producers.find(slot);
            if (producer == producers.end() && !resource->second.imported) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "resource has no producer and is not imported: {}",
                                            slot.node.to_string());
            }
            if (producer != producers.end() && producer->second != id) {
                const NodeId upstream = producer->second;
                if (dependencies[id].insert(upstream).second) {
                    consumers[upstream].insert(id);
                    ++indegree[id];
                }
            }
        }
    }

    std::set<NodeId, UUID128Less> ready;
    for (const auto& [id, pass] : passes_) {
        (void)pass;
        if (indegree[id] == 0) {
            ready.insert(id);
        }
    }
    std::vector<NodeId> topological;
    topological.reserve(passes_.size());
    while (!ready.empty()) {
        const NodeId current = *ready.begin();
        ready.erase(ready.begin());
        topological.push_back(current);
        for (const NodeId& next : consumers[current]) {
            auto& degree = indegree[next];
            if (degree > 0) {
                --degree;
            }
            if (degree == 0) {
                ready.insert(next);
            }
        }
    }
    if (topological.size() != passes_.size()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render graph contains a cycle");
    }

    std::set<ResourceSlot, ResourceSlotLess> output_resources(outputs_.begin(), outputs_.end());
    std::set<NodeId, UUID128Less> roots;
    for (const auto& [id, pass] : passes_) {
        if (pass.side_effect) {
            roots.insert(id);
        }
    }
    for (const ResourceSlot& slot : outputs_) {
        const auto resource = resource_table.find(slot);
        if (resource == resource_table.end()) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "render output resource is not declared");
        }
        const auto producer = producers.find(slot);
        if (producer != producers.end()) {
            roots.insert(producer->second);
            continue;
        }
        if (!resource->second.imported) {
            return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                        "output resource has no producer: {}",
                                        slot.node.to_string());
        }
    }
    if (roots.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render graph has no output or side-effect pass");
    }

    std::set<NodeId, UUID128Less> live;
    if (!options_.enable_culling) {
        live.insert(topological.begin(), topological.end());
    } else {
        std::vector<NodeId> stack(roots.begin(), roots.end());
        while (!stack.empty()) {
            const NodeId current = stack.back();
            stack.pop_back();
            if (!live.insert(current).second) {
                continue;
            }
            for (const NodeId& dependency : dependencies[current]) {
                if (!live.contains(dependency)) {
                    stack.push_back(dependency);
                }
            }
        }
    }

    std::vector<NodeId> live_order;
    live_order.reserve(live.size());
    CompiledRenderGraph compiled;
    for (const NodeId& id : topological) {
        if (live.contains(id)) {
            live_order.push_back(id);
        } else {
            compiled.culled_passes.push_back(id);
        }
    }

    std::unordered_map<ResourceSlot, RenderResourceState, ResourceSlotHash> states;
    for (const NodeId& id : live_order) {
        const RenderPass& pass = passes_.at(id);
        CompiledRenderPass compiled_pass;
        compiled_pass.id = pass.id;
        compiled_pass.name = pass.name;
        compiled_pass.work = pass.work;
        compiled_pass.side_effect = pass.side_effect;

        const std::unordered_set<ResourceSlot, ResourceSlotHash> pass_outputs(
            pass.work.outputs.begin(), pass.work.outputs.end());
        std::vector<ResourceSlot> order;
        std::unordered_set<ResourceSlot, ResourceSlotHash> seen;
        for (const ResourceSlot& slot : pass.work.inputs) {
            add_unique_resource(order, seen, slot);
        }
        for (const ResourceSlot& slot : pass.work.outputs) {
            add_unique_resource(order, seen, slot);
        }

        const RenderResourceState input_required = input_state(pass.work.kind);
        const RenderResourceState output_required = output_state(pass.work.kind);
        for (const ResourceSlot& slot : order) {
            const bool is_output = pass_outputs.contains(slot);
            const RenderResourceState target = is_output ? output_required : input_required;
            const auto current_state = states.find(slot);
            const RenderResourceState current =
                current_state == states.end() ? RenderResourceState::Undefined
                                              : current_state->second;
            if (current != target) {
                compiled_pass.barriers.push_back(RenderBarrier{slot, current, target});
            }
            states[slot] = target;
        }
        compiled.passes.push_back(std::move(compiled_pass));
    }

    std::unordered_map<ResourceSlot, int, ResourceSlotHash> first_use;
    std::unordered_map<ResourceSlot, int, ResourceSlotHash> last_use;
    for (std::size_t index = 0; index < live_order.size(); ++index) {
        const RenderPass& pass = passes_.at(live_order[index]);
        const int pass_index = static_cast<int>(index);
        for (const ResourceSlot& slot : pass.work.inputs) {
            auto inserted = first_use.emplace(slot, pass_index);
            (void)inserted;
            last_use[slot] = pass_index;
        }
        for (const ResourceSlot& slot : pass.work.outputs) {
            first_use.emplace(slot, pass_index);
            last_use[slot] = pass_index;
        }
    }

    std::vector<ResourceLifetime> lifetimes;
    lifetimes.reserve(first_use.size());
    for (const auto& [slot, first] : first_use) {
        const auto resource = resource_table.find(slot);
        if (resource == resource_table.end()) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "compiled resource is missing from declaration table");
        }
        const bool external = resource->second.imported || output_resources.contains(slot);
        lifetimes.push_back(ResourceLifetime{slot, resource->second, first, last_use.at(slot),
                                             external});
    }
    std::sort(lifetimes.begin(), lifetimes.end(),
              [](const ResourceLifetime& lhs, const ResourceLifetime& rhs) {
                  if (lhs.first_pass != rhs.first_pass) {
                      return lhs.first_pass < rhs.first_pass;
                  }
                  if (lhs.desc.size_bytes != rhs.desc.size_bytes) {
                      return lhs.desc.size_bytes > rhs.desc.size_bytes;
                  }
                  return ResourceSlotLess{}(lhs.slot, rhs.slot);
              });

    std::vector<Placement> placements;
    placements.reserve(lifetimes.size());
    std::uint64_t peak = 0;
    for (const ResourceLifetime& lifetime : lifetimes) {
        RenderResourceAllocation allocation;
        allocation.slot = lifetime.slot;
        allocation.size_bytes = lifetime.desc.size_bytes;
        allocation.first_pass = lifetime.first_pass;
        allocation.last_pass = lifetime.last_pass;
        allocation.external = lifetime.external;

        const bool allocatable = !lifetime.external && lifetime.desc.size_bytes > 0;
        if (allocatable) {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> occupied;
            occupied.reserve(placements.size());
            for (const Placement& placement : placements) {
                const bool overlaps = !(placement.last_pass < lifetime.first_pass ||
                                        lifetime.last_pass < placement.first_pass);
                if (!options_.enable_aliasing || overlaps) {
                    occupied.emplace_back(placement.offset, placement.offset + placement.size);
                }
            }
            std::sort(occupied.begin(), occupied.end());
            std::uint64_t offset = 0;
            for (const auto& [start, end] : occupied) {
                if (offset + lifetime.desc.size_bytes <= start) {
                    break;
                }
                if (offset < end) {
                    offset = end;
                }
            }
            allocation.offset = offset;
            placements.push_back(Placement{offset, lifetime.desc.size_bytes, lifetime.first_pass,
                                           lifetime.last_pass});
            peak = std::max(peak, offset + lifetime.desc.size_bytes);
        }
        compiled.allocations.push_back(allocation);
    }
    compiled.peak_memory_bytes = peak;
    return compiled;
}

base::Result<RenderGraph> RenderGraph::from_plan(const ExecutionPlan& plan,
                                                 RenderGraphOptions options) {
    if (!plan.graph) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "execution plan has no graph");
    }
    RenderGraph graph(options);
    for (const NodeId& id : plan.order) {
        const auto node = plan.graph->find_node(id);
        if (!node) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "plan node is missing: {}", id.to_string());
        }
        RenderPass pass;
        pass.id = id;
        pass.name = node_type_name(node->type());
        pass.work = node->gpu_work();
        pass.side_effect = pass.work.kind == GpuWorkKind::EncodeReadback;
        for (const ResourceSlot& slot : pass.work.outputs) {
            if (slot.port < 0 || slot.port >= node->output_count()) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "node {} output port is out of range",
                                            id.to_string());
            }
            const PortDesc desc = node->output_desc(slot.port);
            RenderResourceDesc resource;
            resource.slot = slot;
            resource.kind = RenderResourceKind::Texture;
            resource.format = desc.format;
            resource.resolution = desc.resolution;
            resource.size_bytes = frame_byte_size(desc);
            const base::Status status = graph.add_resource(std::move(resource));
            if (!status.ok()) {
                return status;
            }
        }
        const base::Status status = graph.add_pass(std::move(pass));
        if (!status.ok()) {
            return status;
        }
    }
    return graph;
}

}  // namespace rookie::nle
